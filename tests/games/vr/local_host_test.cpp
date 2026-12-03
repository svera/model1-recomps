#include "../../../src/host/game_host.h"
#include "../../../src/games/vr/profile.h"
#include "../../../src/games/vr/controls.h"
#include "../../../src/games/vr/gameplay.h"
#include "../../../src/games/vr/link.h"
#include "../../../src/host/race_replay.h"
#include "../../../src/games/script.h"
#include "../../../src/host/regions.h"
#include "../../../src/rt/native.h"
#include "../../../src/host/cabinet_display.h"
#include "../../../src/host/png.h"
#include "../../../src/machine/linked_pair.h"
#include <algorithm>
#include <cassert>
#include <cstdio>

static void replay_playback_timing()
{
	constexpr double hz = 16000000.0 / (656.0 * 424.0);
	race_replay::playback_clock clock(hz);
	uint64_t now = 1000000000;
	auto run = [&](int loops) {
		int frames = 0;
		for (int i = 0; i < loops; i++) {
			now += 10000000;
			clock.update(now, false);
			while (clock.due()) {
				clock.advance();
				++frames;
			}
		}
		return frames;
	};
	clock.start(now);
	assert(run(101) == int(hz * 1.01));
	assert(clock.speed() == 1);
	clock.change_speed(-1, now);
	assert(clock.speed() == 0.5 && run(101) == int(hz * 1.01 * 0.5));
	clock.change_speed(-1, now);
	assert(clock.speed() == 0.25 && run(101) == int(hz * 1.01 * 0.25));
	clock.change_speed(-1, now);
	assert(clock.speed() == 0.25);
	clock.change_speed(1, now);
	clock.change_speed(1, now);
	clock.change_speed(1, now);
	assert(clock.speed() == 2 && run(101) == int(hz * 1.01 * 2));
	clock.change_speed(1, now);
	assert(clock.speed() == 4 && run(101) == int(hz * 1.01 * 4));
	clock.change_speed(1, now);
	assert(clock.speed() == 4);
	clock.start(now);
	clock.toggle_speed(now);
	assert(run(101) == int(hz * 1.01 * 0.5));
	clock.start(now);
	now += 50000000;
	clock.update(now, false);
	int caught_up = 0;
	while (clock.due()) {
		clock.advance();
		++caught_up;
	}
	assert(caught_up == int(hz * 0.05));
	clock.reset(now);
	now += 250000000;
	clock.update(now, false);
	caught_up = 0;
	while (clock.due()) {
		clock.advance();
		++caught_up;
	}
	assert(caught_up == int(hz * 0.25));
	now += 5000000000;
	clock.update(now, true);
	assert(!clock.due());
	assert(run(101) == int(hz * 1.01));
	clock.toggle_speed(now);
	clock.update(now += 5000000000, true);
	assert(run(101) == int(hz * 1.01 * 0.5));
	clock.toggle_speed(now);
	assert(run(101) == int(hz * 1.01));
	puts("VR replay timing: normal/half speed, delayed loops and pause/resume passed");
}

static void replay_checkpoint_retention()
{
	race_replay::race_recording recording;
	for (size_t i = 1; i <= 30; ++i) {
		recording.add_checkpoint({i * race_replay::race_recording::CHECKPOINT_INTERVAL, {}});
		assert(recording.checkpoints.size() <= race_replay::race_recording::MAX_CHECKPOINTS);
		assert(recording.checkpoints.back().position == i * race_replay::race_recording::CHECKPOINT_INTERVAL);
		for (size_t j = 1; j < recording.checkpoints.size(); ++j)
			assert(recording.checkpoints[j - 1].position < recording.checkpoints[j].position);
	}
	assert(recording.checkpoints.front().position < recording.checkpoints.back().position / 2);
}

static void race_replay_with_roms(const char *dir, bool native, bool camera_pictures)
{
	model1 live(load_regions(dir, game::vr::ID));
	live.set_drawing(false);
	live.enable_sound();
	auto host = make_game_host();
	bool pc_mode = true;
	host_context context{.machine = live, .pc_mode = pc_mode};
	host->start(context);
	live.reset();
	rec::context live_runtime, replay_runtime;
	rec::hints map;
	if (native) {
		assert(map.read("assets/games/vr/vr_map.txt"));
		live_runtime.attach(live.cpu(), "vr");
		assert(rec::build_native(live.maincpu_rom(), map));
		live.run_cpu = [&](int cycles) { live_runtime.run(cycles); };
	}
	auto play = game::make_auto_play(game::vr::ID, "views", 12345, false);
	assert(play);
	int frame = 0;
	while (live.work_ram()[0x1138] != 0x14 && frame < 6500) {
		assert(input_replay::apply(live, play->frame(++frame, live)).empty());
		host->before_frame();
		live.run_frame();
		host->after_frame();
		live.m_audio_out.clear();
	}
	assert(live.work_ram()[0x1138] == 0x14);
	live.read16(0xc40000);
	live.audio()->reset();
	model1::simulation_state checkpoint;
	assert(live.save_simulation_state(checkpoint));
	if (camera_pictures) {
		live.redraw();
		const std::string path = std::string(dir) + "/replay-recorded-camera.png";
		assert(write_png(path.c_str(), live.frame().data(), live.frame_w(), live.frame_h()));
	}
	auto live_game = std::dynamic_pointer_cast<game::vr::gameplay_state>(live.game_state());
	assert(live_game);
	const auto gameplay = *live_game;
	race_replay::race_recorder recorder(live);
	assert(recorder.start().empty());
	const auto initial_view = live.read8(0x501d02);
	bool changed_view = false;
	for (int i = 0; i < 1800; i++) {
		assert(input_replay::apply(live, play->frame(++frame, live)).empty());
		host->before_frame();
		assert(recorder.begin_frame().empty());
		if (!i) live.audio()->write8(0xc20001, 0xa5);
		live.run_frame();
		changed_view |= live.read8(0x501d02) != initial_view;
		assert(recorder.end_frame().empty());
		host->after_frame();
		live.m_audio_out.clear();
	}
	recorder.stop();
	assert(changed_view);
	bool captured_reply = false;
	for (const auto &recorded : recorder.data().frames)
		for (const auto &event : recorded.sound) captured_reply |= event.value == 0xa5;
	assert(captured_reply);
	auto replay_regions = load_regions(dir, game::vr::ID);
	replay_regions.replay_presentation = true;
	model1 replay(std::move(replay_regions));
	replay.set_drawing(false);
	if (native) {
		replay_runtime.attach(replay.cpu(), "vr");
		assert(rec::build_native(replay.maincpu_rom(), map));
		replay.run_cpu = [&](int cycles) { replay_runtime.run(cycles); };
	}
	auto replay_game = std::dynamic_pointer_cast<game::vr::gameplay_state>(replay.game_state());
	assert(replay_game);
	const auto live_hash = input_replay::ram_hash(live);
	const auto live_inputs = input_replay::capture(live);
	for (int pass = 0; pass < 3; pass++) {
		replay.set_smooth(pass == 2);
		assert(replay.set_replay_camera(std::nullopt));
		assert(replay.load_simulation_state(checkpoint));
		*replay_game = gameplay;
		if (native) replay_runtime.reset_run_state();
		size_t index = 0;
		for (const auto &recorded : recorder.data().frames) {
			if (pass && index % 240 == 0) {
				const auto ram = input_replay::ram_hash(replay);
				const auto inputs = input_replay::capture(replay);
				assert(host->cycle_replay_camera(replay));
				assert(input_replay::ram_hash(replay) == ram);
				assert(input_replay::capture(replay).pressed == inputs.pressed);
			}
			replay.set_drawing(pass && (replay.smooth() || index % 240 < 4));
			const auto error = race_replay::replay_race_frame(replay, recorded);
			if (!error.empty()) fprintf(stderr, "VR replay: %s\n", error.c_str());
			assert(error.empty());
			if (pass && index % 240 == 2) {
				const auto ram = input_replay::ram_hash(replay);
				if (replay.smooth()) replay.render_smooth(double(replay.frame_number() - 1), false);
				else replay.redraw();
				assert(input_replay::ram_hash(replay) == ram);
				if (camera_pictures && index < 960) {
					const std::string path = std::string(dir) + "/replay-camera-" +
						std::to_string(replay.replay_camera_override()->view) + (replay.smooth() ? "-smooth.png" : "-arcade.png");
					assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
					if (pass == 1 && index == 2) {
						const auto selected = replay.replay_camera_override();
						assert(replay.set_replay_camera(std::nullopt));
						replay.redraw();
						const std::string original = std::string(dir) + "/replay-recorded-camera-after-start.png";
						assert(write_png(original.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						assert(replay.set_replay_camera(selected));
					}
				}
			}
			assert(input_replay::capture(replay).pressed == recorded.input.pressed);
			++index;
		}
	}
	replay.set_drawing(false);
	assert(replay.load_simulation_state(checkpoint));
	*replay_game = gameplay;
	if (native) replay_runtime.reset_run_state();
	const auto &first = recorder.data().frames.front();
	assert(!first.link);
	race_replay::replay_frame corrupted{
		.number = first.number, .input = first.input, .rear_view = first.rear_view,
		.sound = first.sound, .ram_hash = first.ram_hash ^ 1
	};
	assert(race_replay::replay_race_frame(replay, corrupted) == "replay simulation diverged");
	assert(input_replay::ram_hash(live) == live_hash);
	assert(input_replay::capture(live).pressed == live_inputs.pressed);
	race_replay::race_player player(replay, recorder.share(), [&] {
		if (!replay.load_simulation_state(checkpoint)) return std::string("checkpoint restore failed");
		*replay_game = gameplay;
		if (native) replay_runtime.reset_run_state();
		return std::string();
	});
	assert(!player.step().empty());
	assert(player.start(120).empty());
	const auto selected_camera = replay.replay_camera_override()->view;
	assert(player.advance(30).empty() && player.position() == 30 && player.seeking());
	assert(player.advance(90).empty() && player.position() == 120 && !player.seeking());
	assert(player.seek(40).empty());
	assert(player.advance(40).empty() && player.position() == 40);
	assert(replay.replay_camera_override()->view == selected_camera);
	assert(player.step().empty() && player.position() == 41);
	assert(!player.seek(player.length() + 1).empty());
	assert(player.seek(150).empty() && player.advance(150).empty());
	race_replay::playback_clock reverse_clock(16000000.0 / (656.0 * 424.0));
	reverse_clock.start(0);
	bool reverse_paused = true;
	assert(race_replay::set_direction(player, reverse_clock, reverse_paused, -1, 0).empty());
	assert(!reverse_paused);
	reverse_clock.update(100000000, false);
	assert(race_replay::rewind(player, replay, reverse_clock, reverse_paused).empty());
	assert(player.position() == 145 && !reverse_paused);
	assert(input_replay::ram_hash(replay) == recorder.data().frames[144].ram_hash);
	assert(replay.replay_camera_override()->view == selected_camera);
	assert(race_replay::set_direction(player, reverse_clock, reverse_paused, -1, 100000000).empty());
	assert(reverse_paused && player.position() == 0);
	assert(recorder.start().empty());
	recorder.stop();
	assert(player.seek(30).empty());
	assert(player.advance(30).empty() && player.position() == 30);
	auto corrupt_recording = std::make_shared<race_replay::race_recording>();
	corrupt_recording->frames.push_back(std::move(corrupted));
	race_replay::race_player corrupt_player(replay, corrupt_recording, [&] {
		if (!replay.load_simulation_state(checkpoint)) return std::string("checkpoint restore failed");
		*replay_game = gameplay;
		if (native) replay_runtime.reset_run_state();
		return std::string();
	});
	assert(corrupt_player.start(0).empty());
	assert(replay.replay_camera_override());
	assert(corrupt_player.step() == "replay simulation diverged");
	assert(corrupt_player.step() == "replay has not started");
	printf("VR replay: 1800 frames with arcade/smooth camera overrides, unchanged live state, corrupted-hash rejection and seeking passed (%s)\n",
		native ? "native" : "interpreter");
}

static void linked_replay_with_roms(const char *dir, bool native)
{
	std::array<std::unique_ptr<model1>, 2> machines;
	std::array<rec::context, 2> runtimes;
	rec::hints map;
	if (native) assert(map.read("assets/games/vr/vr_map.txt"));
	for (int p = 0; p < 2; p++) {
		machines[p] = std::make_unique<model1>(load_regions(dir, game::vr::ID));
		auto &machine = *machines[p];
		machine.set_drawing(false);
		machine.enable_sound();
		machine.reset();
		if (native) {
			runtimes[p].attach(machine.cpu(), "vr");
			assert(rec::build_native(machine.maincpu_rom(), map));
			machine.run_cpu = [&, p](int cycles) { runtimes[p].run(cycles); };
		}
		for (int f = 0; f < 900; f++) {
			machine.run_frame();
			machine.m_audio_out.clear();
		}
		assert(game::vr::set_coin_setting(machine, game::vr::FREE_PLAY));
		assert(game::vr::set_link_player(machine, p + 1));
		machine.reset();
		if (native) runtimes[p].attach(machine.cpu(), "vr");
	}
	linked_pair pair(*machines[0], *machines[1]);
	auto inputs = [&] {
		const auto tick = machines[0]->link()->ticks();
		const bool start = (tick >= 1000 && tick < 1006) || (tick >= 1120 && tick < 1126);
		for (auto &machine : machines) {
			machine->m_inputs[0] = uint8_t(~(start ? 0x10 : 0));
			assert(machine->set_analog_input(0, 0x80));
			assert(machine->set_analog_input(1, 0xff));
			assert(machine->set_analog_input(2, 0x30));
		}
	};
	int frame = 0;
	while (machines[0]->work_ram()[0x1138] != 0x14 && frame++ < 7000) {
		inputs();
		pair.run_frame();
		for (auto &machine : machines) machine->m_audio_out.clear();
	}
	assert(machines[0]->work_ram()[0x1138] == 0x14);
	model1::simulation_state checkpoint;
	assert(machines[0]->save_simulation_state(checkpoint, true));
	auto live_game = std::dynamic_pointer_cast<game::vr::gameplay_state>(machines[0]->game_state());
	assert(live_game);
	const auto gameplay = *live_game;
	race_replay::race_recorder recorder(*machines[0]);
	assert(recorder.start().empty());
	for (int i = 0; i < 180; i++) {
		if (i == 90) assert(pair.retire(*machines[1], game::vr::retire_local_snapshot));
		inputs();
		assert(recorder.begin_frame().empty());
		pair.run_frame();
		assert(recorder.end_frame().empty());
		if (i == 89) {
			auto snapshot = std::make_shared<model1::simulation_state>();
			assert(machines[0]->save_simulation_state(*snapshot, true));
			auto saved_gameplay = std::make_shared<game::vr::gameplay_state>(*live_game);
			recorder.add_checkpoint([snapshot, saved_gameplay](model1 &machine) {
				auto state = std::dynamic_pointer_cast<game::vr::gameplay_state>(machine.game_state());
				if (!state || !machine.load_simulation_state(*snapshot, true)) return false;
				*state = *saved_gameplay;
				return true;
			});
		}
		for (auto &machine : machines) machine->m_audio_out.clear();
	}
	recorder.stop();
	const auto live_hash = input_replay::ram_hash(*machines[0]);
	const auto peer_hash = input_replay::ram_hash(*machines[1]);
	const auto live_ticks = machines[0]->link()->ticks();
	const auto peer_ticks = machines[1]->link()->ticks();
	auto replay_regions = load_regions(dir, game::vr::ID);
	replay_regions.replay_presentation = true;
	model1 replay(std::move(replay_regions));
	replay.set_drawing(false);
	replay.enable_link({}, true);
	rec::context replay_runtime;
	if (native) {
		replay_runtime.attach(replay.cpu(), "vr");
		assert(rec::build_native(replay.maincpu_rom(), map));
		replay.run_cpu = [&](int cycles) { replay_runtime.run(cycles); };
	}
	assert(replay.load_simulation_state(checkpoint, true));
	auto replay_game = std::dynamic_pointer_cast<game::vr::gameplay_state>(replay.game_state());
	assert(replay_game);
	*replay_game = gameplay;
	if (native) replay_runtime.reset_run_state();
	size_t index = 0;
	for (const auto &recorded : recorder.data().frames) {
		if (index % 45 == 0) assert(game::vr::cycle_replay_camera(replay));
		replay.set_drawing(index % 45 < 3);
		const auto error = race_replay::replay_race_frame(replay, recorded);
		if (!error.empty()) fprintf(stderr, "VR linked replay: %s\n", error.c_str());
		assert(error.empty());
		++index;
	}
	race_replay::race_player player(replay, recorder.share(), [&] {
		if (!replay.load_simulation_state(checkpoint, true)) return std::string("checkpoint restore failed");
		*replay_game = gameplay;
		if (native) replay_runtime.reset_run_state();
		return std::string();
	}, [&] { if (native) replay_runtime.reset_run_state(); });
	assert(player.start(91).empty() && player.position() == 90);
	assert(player.advance(90).empty() && player.position() == 91);
	assert(player.seek(180).empty());
	assert(player.advance(90).empty() && player.position() == 180);
	assert(input_replay::ram_hash(*machines[0]) == live_hash && machines[0]->link()->ticks() == live_ticks);
	assert(input_replay::ram_hash(*machines[1]) == peer_hash && machines[1]->link()->ticks() == peer_ticks);
	assert(machines[0]->copy_picture_from(replay));
	assert(input_replay::ram_hash(*machines[0]) == live_hash && machines[0]->link()->ticks() == live_ticks);
	printf("VR replay: 180 linked race frames with peer retirement passed (%s)\n", native ? "native" : "interpreter");
}

static void race_restart_with_roms(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::vr::ID));
	rec::context runtime;
	machine.set_drawing(false);
	auto host = make_game_host();
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	context.race_replay_enabled = true;
	host->start(context);
	machine.reset();
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		runtime.attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.maincpu_rom(), map));
		machine.run_cpu = [&](int cycles) { runtime.run(cycles); };
		context.restart_cpu_runtime = [&] { runtime.reset_run_state(); };
	}
	auto play = game::make_auto_play(game::vr::ID, "", 12345, false);
	assert(play);
	int racing = 0, restarts = 0;
	bool saw_transition = false, completed = false, retained = false, next_race = false;
	std::shared_ptr<const race_replay::race_recording> completed_recording;
	size_t frozen_frames = 0;
	for (int frame = 1; frame <= 20000; frame++) {
		const auto input = play->frame(frame, machine);
		for (size_t port = 0; port < input.pressed.size(); port++)
			machine.m_inputs[port] = uint8_t(~input.pressed[port]);
		for (size_t channel = 0; channel < input.analog.size(); channel++)
			if (input.analog[channel] >= 0)
				assert(machine.set_analog_input(int(channel), uint8_t(input.analog[channel])));
		host->before_frame();
		host->begin_race_record_frame();
		machine.run_frame();
		host->after_frame();
		const int phase = machine.work_ram()[0x1138];
		if (phase == 0x13) saw_transition = true;
		if (restarts < 2 && phase == 0x14 && ++racing == 60) {
			assert(saw_transition);
			const auto recording = host->race_recording(false);
			assert(recording && !recording->frames.empty());
			if (!restarts) {
				model1 shadow(load_regions(dir, game::vr::ID));
				shadow.set_drawing(false);
				rec::context shadow_runtime;
				if (native) {
					rec::hints map;
					assert(map.read("assets/games/vr/vr_map.txt"));
					shadow_runtime.attach(shadow.cpu(), "vr");
					assert(rec::build_native(shadow.maincpu_rom(), map));
					shadow.run_cpu = [&](int cycles) { shadow_runtime.run(cycles); };
				}
				assert(host->restore_race_recording(shadow));
				if (native) shadow_runtime.reset_run_state();
				for (const auto &recorded : recording->frames) {
					const auto error = race_replay::replay_race_frame(shadow, recorded);
					if (!error.empty()) fprintf(stderr, "VR host replay: %s\n", error.c_str());
					assert(error.empty());
				}
			}
			assert(host->quick_restart_race());
			assert(!host->race_recording(false));
			assert(machine.work_ram()[0x1138] == 0x12);
			if (++restarts == 2) {
				printf("VR real-ROM countdown and repeated race restart passed (%s)\n",
					native ? "native" : "interpreter");
			}
			racing = 0;
			saw_transition = false;
		}
		if (!restarts && phase == 0x14 && racing == 30) {
			const auto recording = host->race_recording(false);
			assert(recording && !recording->frames.empty());
			frozen_frames = recording->frames.size();
			const auto hash = input_replay::ram_hash(machine);
			const auto frame_number = machine.frame_number();
			host->freeze_race_recording();
			host->resume_race_recording();
			assert(input_replay::ram_hash(machine) == hash && machine.frame_number() == frame_number);
		} else if (!restarts && phase == 0x14 && racing == 31) {
			const auto recording = host->race_recording(false);
			assert(frozen_frames && recording && recording->frames.size() == frozen_frames + 1);
		}
		if (restarts == 2 && !completed && phase == 0x1c) {
			const auto recording = host->race_recording(true);
			assert(recording && !recording->frames.empty());
			completed_recording = recording;
			assert(!host->race_recording(false));
			auto regions = load_regions(dir, game::vr::ID);
			regions.replay_presentation = true;
			model1 shadow(std::move(regions));
			shadow.set_drawing(false);
			rec::context shadow_runtime;
			if (native) {
				rec::hints map;
				assert(map.read("assets/games/vr/vr_map.txt"));
				shadow_runtime.attach(shadow.cpu(), "vr");
				assert(rec::build_native(shadow.maincpu_rom(), map));
				shadow.run_cpu = [&](int cycles) { shadow_runtime.run(cycles); };
			}
			assert(host->restore_race_recording(shadow));
			if (native) shadow_runtime.reset_run_state();
			for (const auto &recorded : recording->frames) {
				const auto error = race_replay::replay_race_frame(shadow, recorded);
				if (!error.empty()) fprintf(stderr, "VR completed replay: %s\n", error.c_str());
				assert(error.empty());
			}
			assert(!recording->checkpoints.empty());
			assert(recording->checkpoints.size() <= race_replay::race_recording::MAX_CHECKPOINTS);
			assert(recording->checkpoints.back().position < recording->frames.size() ||
				recording->checkpoints.size() > 1);
			const size_t last_index = recording->checkpoints.size() - 1 -
				(recording->checkpoints.back().position == recording->frames.size() ? 1 : 0);
			const size_t latest = recording->checkpoints[last_index].position;
			assert(recording->frames.size() - latest <= race_replay::race_recording::CHECKPOINT_INTERVAL);
			auto restore = [&] {
				if (!recording->restore(shadow)) return std::string("checkpoint restore failed");
				if (native) shadow_runtime.reset_run_state();
				return std::string();
			};
			auto reset_runtime = [&] { if (native) shadow_runtime.reset_run_state(); };
			race_replay::race_player player(shadow, recording, restore, reset_runtime);
			assert(game::vr::cycle_replay_camera(shadow));
			const int selected = shadow.replay_camera_override()->view;
			for (const auto &point : recording->checkpoints) {
				if (point.position == recording->frames.size()) continue;
				assert(player.start(point.position + 1).empty());
				assert(player.position() == point.position);
				assert(player.advance(1).empty());
				assert(shadow.replay_camera_override()->view == selected);
			}
			assert(player.start(latest + 1).empty());
			assert(player.position() == latest);
			assert(player.advance(1).empty() && player.position() == latest + 1);
			assert(player.seek(0).empty() && player.position() == 0);
			assert(player.seek(latest + 1).empty() && player.position() == latest);
			assert(player.advance(1).empty());
			assert(player.seek(recording->frames.size()).empty());
			assert(player.advance(race_replay::race_recording::CHECKPOINT_INTERVAL).empty());
			assert(player.position() == recording->frames.size() && !player.seeking());
			auto corrupted = std::make_shared<race_replay::race_recording>();
			corrupted->frames.resize(latest + 1);
			corrupted->checkpoints.push_back(recording->checkpoints[last_index]);
			corrupted->frames[latest - 1].number = recording->frames[latest - 1].number;
			corrupted->frames[latest - 1].ram_hash = recording->frames[latest - 1].ram_hash ^ 1;
			race_replay::race_player bad(shadow, corrupted, restore, reset_runtime);
			assert(bad.start(latest + 1) == "replay checkpoint diverged");
			assert(bad.step() == "replay has not started");
			completed = true;
		} else if (completed && phase == 0x10) {
			assert(host->race_recording(true));
			retained = true;
		} else if (completed && phase == 0x12) {
			assert(retained);
			assert(!host->race_recording(true));
			if (next_race) {
				assert(host->race_recording(false));
				model1 shadow(load_regions(dir, game::vr::ID));
				shadow.set_drawing(false);
				rec::context shadow_runtime;
				if (native) {
					rec::hints map;
					assert(map.read("assets/games/vr/vr_map.txt"));
					shadow_runtime.attach(shadow.cpu(), "vr");
					assert(rec::build_native(shadow.maincpu_rom(), map));
					shadow.run_cpu = [&](int cycles) { shadow_runtime.run(cycles); };
				}
				assert(completed_recording->restore && completed_recording->restore(shadow));
				if (native) shadow_runtime.reset_run_state();
				assert(race_replay::replay_race_frame(shadow, completed_recording->frames.front()).empty());
				printf("VR replay: completed race retained until the next race (%s)\n",
					native ? "native" : "interpreter");
				return;
			}
			next_race = true;
		}
	}
	assert(false && "script did not complete two races");
}

int main(int argc, char **argv)
{
	replay_playback_timing();
	replay_checkpoint_retention();
	if (argc == 2 || ((argc == 3 || (argc == 4 && std::string(argv[3]) == "--camera-pictures")) &&
		std::string(argv[2]) == "--native")) {
		const bool native = argc >= 3;
		race_restart_with_roms(argv[1], native);
		race_replay_with_roms(argv[1], native, argc == 4);
		linked_replay_with_roms(argv[1], native);
		return 0;
	}
	if (argc != 1) {
		fprintf(stderr, "Usage: %s [regions-directory [--native [--camera-pictures]]]\n", argv[0]);
		return 1;
	}
	for (auto size : {SDL_Point{800, 600}, SDL_Point{801, 601}})
		for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom}) {
			const int w = size.x, h = size.y, half_w = w / 2, half_h = h / 2;
			auto check = [&](int player, int count, bool monitor, SDL_Rect expected) {
				const auto actual = cabinet_composition_viewport(layout, w, h, player, float(w) / h, count, monitor);
				assert(actual.x == expected.x && actual.y == expected.y &&
					actual.w == expected.w && actual.h == expected.h);
			};
			check(0, 3, false, {0, 0, w, half_h});
			check(1, 3, false, {0, half_h, half_w, h - half_h});
			check(2, 3, false, {half_w, half_h, w - half_w, h - half_h});
			for (int slot = 0; slot < 4; slot++) {
				const SDL_Rect quadrant{slot % 2 ? half_w : 0, slot / 2 ? half_h : 0,
					slot % 2 ? w - half_w : half_w, slot / 2 ? h - half_h : half_h};
				check(slot, 4, false, quadrant);
				check(slot ? slot - 1 : 3, 3, true, quadrant);
			}
		}
	auto host = make_game_host();
	const auto *local = host->local_multiplayer();
	assert(local && local->live_monitor && local->max_players == 4 && host->supports_lan());
	const auto lan = host->local_lan_config();
	assert(lan.game[0] == 'M' && lan.game[1] == '1' && lan.game[2] == 'V' && lan.game[3] == 'R');
	assert(lan.version == 3 && lan.beacon_port == 19794 && lan.mode == LAN_LINK && lan.max_devices == 4);

	model1::regions regions;
	regions.title = game::vr::ID;
	regions.maincpu.resize(0x1000000);
	model1 machine(std::move(regions));
	machine.work_ram()[0x1138] = 0x14;
	machine.write8(0x40dc8c, 2);
	machine.write8(0x40d826, 3);
	const auto status = host->local_status(machine);
	assert(status.phase == 0x14 && status.role == 2 && status.participants == 3);
	assert(host->local_boot_complete(machine) == machine.past_boot());
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	bool runtime_reset = false;
	int settings_changes = 0;
	context.settings_changed = [&] { ++settings_changes; };
	context.restart_cpu_runtime = [&] { runtime_reset = true; };
	host->start(context);
	{
		race_replay::race_recorder limited(machine, sizeof(race_replay::replay_frame) +
			sizeof(race_replay::replay_sound_event));
		assert(limited.start().empty());
		assert(limited.begin_frame().empty());
		machine.replay_sound_observer(machine.frame_number(), 0, 0x11);
		assert(limited.error().empty());
		machine.replay_sound_observer(machine.frame_number(), 1, 0x22);
		assert(limited.error() == "replay recording memory limit reached");
		limited.stop();
		assert(!machine.replay_sound_observer && !machine.replay_link_observer);
		assert(limited.start().empty());
		assert(limited.begin_frame().empty());
		assert(limited.error().empty());
		limited.stop();
	}
	auto quality = host->display_quality_menu_items();
	auto shadow = std::find_if(quality.begin(), quality.end(), [](const menu_item &item) { return item.label == "Ray-traced shadows"; });
	auto reflection = std::find_if(quality.begin(), quality.end(), [](const menu_item &item) { return item.label == "Ray-traced reflections"; });
	assert(std::none_of(quality.begin(), quality.end(), [](const menu_item &item) {
		return item.label == "Shadow resolution" || item.label == "Reflection resolution" || item.label == "Adaptive ray sampling";
	}));
	assert(host->shared_display_settings().count("raytrace_adaptive") == 0);
	assert(shadow != quality.end() && shadow->value() == "Off" && !machine.rt_shadows_enabled());
	assert(reflection != quality.end() && reflection->value() == "Off" && !machine.rt_reflections_enabled());
	shadow->change(1);
	assert(shadow->value() == "Half" && machine.rt_shadows_enabled() && machine.rt_shadows_half() &&
		!machine.rt_reflections_enabled() && settings_changes == 1);
	assert(host->shared_display_settings().at("raytrace_shadows") == "on");
	assert(host->shared_display_settings().at("shadow_resolution") == "half");
	shadow->change(1);
	assert(shadow->value() == "Full" && machine.rt_shadows_enabled() && !machine.rt_shadows_half());
	shadow->change(1);
	assert(shadow->value() == "Off" && !machine.rt_shadows_enabled());
	shadow->change(-1);
	assert(shadow->value() == "Full" && machine.rt_shadows_enabled() && !machine.rt_shadows_half());
	shadow->change(-1);
	assert(shadow->value() == "Half" && machine.rt_shadows_enabled() && machine.rt_shadows_half());
	shadow->change(-1);
	assert(shadow->value() == "Off" && !machine.rt_shadows_enabled() && settings_changes == 6);
	reflection->change(-1);
	assert(reflection->value() == "Full" && machine.rt_reflections_enabled() && !machine.rt_reflections_half());
	reflection->change(-1);
	assert(reflection->value() == "Half" && machine.rt_reflections_enabled() && machine.rt_reflections_half() &&
		!machine.rt_shadows_enabled() && settings_changes == 8);
	reflection->change(-1);
	assert(reflection->value() == "Off" && !machine.rt_reflections_enabled());
	reflection->change(1);
	assert(reflection->value() == "Half" && machine.rt_reflections_enabled() && machine.rt_reflections_half());
	reflection->change(1);
	assert(reflection->value() == "Full" && machine.rt_reflections_enabled() && !machine.rt_reflections_half());
	reflection->change(1);
	assert(reflection->value() == "Off" && !machine.rt_reflections_enabled() && settings_changes == 12);
	host->load_settings({{"raytrace_shadows", "on"}, {"shadow_resolution", "half"},
		{"raytrace_reflections", "on"}, {"reflection_resolution", "full"}});
	assert(shadow->value() == "Half" && machine.rt_shadows_enabled() && machine.rt_shadows_half());
	assert(reflection->value() == "Full" && machine.rt_reflections_enabled() && !machine.rt_reflections_half());
	host->load_settings({{"shadow_resolution", "invalid"}, {"reflection_resolution", "invalid"}});
	assert(shadow->value() == "Half" && reflection->value() == "Full");
	reflection->change(-1);
	assert(reflection->value() == "Half" && machine.rt_reflections_half() && machine.rt_shadows_half());
	assert(host->shared_display_settings().at("raytrace_reflections") == "on");
	assert(host->shared_display_settings().at("reflection_resolution") == "half");
	FILE *saved = tmpfile();
	assert(saved);
	host->save_settings(saved);
	rewind(saved);
	bool shadow_saved_on = false, reflection_saved_on = false;
	bool resolution_saved_half = false, shadow_resolution_saved_half = false;
	char line[128];
	while (fgets(line, sizeof line, saved))
		if (std::string(line) == "raytrace_shadows = on\n") shadow_saved_on = true;
		else if (std::string(line) == "raytrace_reflections = on\n") reflection_saved_on = true;
		else if (std::string(line) == "reflection_resolution = half\n") resolution_saved_half = true;
		else if (std::string(line) == "shadow_resolution = half\n") shadow_resolution_saved_half = true;
	fclose(saved);
	assert(shadow_saved_on && reflection_saved_on && resolution_saved_half && shadow_resolution_saved_half);
	host->load_settings({{"raytrace_shadows", "off"}});
	assert(shadow->value() == "Off" && !machine.rt_shadows_enabled());
	host->load_settings({{"raytrace_shadows", "on"}});
	assert(shadow->value() == "Half" && machine.rt_shadows_enabled());
	host->load_settings({{"raytrace_reflections", "off"}});
	assert(reflection->value() == "Off" && !machine.rt_reflections_enabled());
	host->load_settings({{"raytrace_reflections", "on"}});
	assert(reflection->value() == "Half" && machine.rt_reflections_enabled());
	auto restored = make_game_host();
	restored->load_settings({{"raytrace_shadows", "on"}, {"raytrace_reflections", "on"}});
	auto old_quality = restored->display_quality_menu_items();
	auto old_shadow = std::find_if(old_quality.begin(), old_quality.end(), [](const menu_item &item) { return item.label == "Ray-traced shadows"; });
	auto old_reflection = std::find_if(old_quality.begin(), old_quality.end(), [](const menu_item &item) { return item.label == "Ray-traced reflections"; });
	assert(old_shadow != old_quality.end() && old_shadow->value() == "Full");
	assert(old_reflection != old_quality.end() && old_reflection->value() == "Full");
	restored->load_settings(host->shared_display_settings());
	model1::regions restored_regions;
	restored_regions.title = game::vr::ID;
	restored_regions.maincpu.resize(0x1000000);
	model1 restored_machine(std::move(restored_regions));
	host_context restored_context{.machine = restored_machine, .pc_mode = pc_mode};
	restored->start(restored_context);
	assert(restored_machine.rt_shadows_enabled() && restored_machine.rt_reflections_enabled() &&
		restored_machine.rt_reflections_half() && restored_machine.rt_shadows_half());
	for (int port : {1, 2}) {
		std::fill(std::begin(machine.m_inputs), std::end(machine.m_inputs), uint8_t(0xff));
		machine.m_inputs[port] &= uint8_t(~game::vr::CAMERA_REAR_INPUT);
		host->before_frame();
		assert(machine.rear_view());
		assert((machine.m_inputs[port] & game::vr::CAMERA_REAR_INPUT) != 0);
		assert(!machine.free_cam());
		machine.m_inputs[port] = 0xff;
		host->before_frame();
		assert(!machine.rear_view());
	}
	machine.work_ram()[0x1138] = 0x10;
	machine.m_inputs[1] &= uint8_t(~game::vr::CAMERA_REAR_INPUT);
	host->before_frame();
	assert(!machine.rear_view());
	machine.work_ram()[0x1138] = 0x14;
	assert(host->supports_quick_restart_race());
	machine.work_ram()[0x1138] = 0x12;
	machine.cpu().set_reg(0, 0x12345678);
	*machine.cpu().m_cycles = 73;
	machine.work_ram()[0x200] = 0x5a;
	host->before_frame();
	host->after_frame();
	machine.work_ram()[0x1138] = 0x13;
	host->before_frame();
	host->after_frame();
	machine.work_ram()[0x1138] = 0x14;
	host->after_frame();
	for (int frame = 0; frame < 3; frame++) {
		host->before_frame();
		host->after_frame();
	}
	machine.cpu().set_reg(0, 0x87654321);
	*machine.cpu().m_cycles = 99;
	machine.work_ram()[0x200] = 0xa5;
	assert(host->quick_restart_race());
	assert(machine.cpu().reg(0) == 0x12345678 && *machine.cpu().m_cycles == 73 &&
		machine.work_ram()[0x200] == 0x5a && machine.work_ram()[0x1138] == 0x12);
	assert(runtime_reset);
	host->before_frame();
	host->after_frame();
	machine.work_ram()[0x1138] = 0x14;
	host->before_frame();
	host->after_frame();
	machine.work_ram()[0x200] = 0xff;
	assert(host->quick_restart_race());
	assert(machine.work_ram()[0x1138] == 0x12 && machine.work_ram()[0x200] == 0x5a);
	machine.work_ram()[0x1138] = 0x10;
	host->after_frame();
	assert(!host->quick_restart_race());
	machine.work_ram()[0x1138] = 0x14;
	context.link_player = 3;
	machine.m_inputs[1] &= uint8_t(~game::vr::CAMERA_REAR_INPUT);
	host->before_frame();
	assert(!machine.rear_view());
	host->after_frame();
	assert(!host->quick_restart_race());
	machine.enable_link({}, true);
	auto *board = machine.link();
	board->write(1, 1);
	board->write(4, 1);
	board->write(0x10, 0x42);
	board->set_cn(1);
	board->set_fg(1);
	board->tick(true);
	model1::simulation_state linked;
	assert(!machine.save_simulation_state(linked));
	assert(machine.save_simulation_state(linked, true));
	const auto original = board->save_state();
	board->reset();
	machine.work_ram()[0x200] = 0x11;
	assert(!machine.load_simulation_state(linked));
	assert(machine.load_simulation_state(linked, true));
	assert(board->snapshot() == original.shared && board->cn() == 0xff &&
		board->fg() == 0x7f && board->ticks() == 1);
	assert(machine.work_ram()[0x200] == 0x5a);
	model1::regions replay_regions;
	replay_regions.title = game::vr::ID;
	model1 replay_machine(std::move(replay_regions));
	replay_machine.enable_link({}, true);
	assert(replay_machine.load_simulation_state(linked, true));
	replay_machine.link()->write(0x10, 0x99);
	replay_machine.link()->tick(true);
	assert(replay_machine.link()->read(0x1d4) == 0x99);
	assert(board->read(0x10) == 0x42 && board->ticks() == 1);
	board->tick(true);
	assert(board->ticks() == 2 && board->read(0x1d4) == 0x42);
	machine.enable_link({}, false);
	machine.work_ram()[0x200] = 0x21;
	assert(!machine.load_simulation_state(linked, true));
	assert(machine.work_ram()[0x200] == 0x21);
	machine.disable_link();
	assert(!machine.load_simulation_state(linked, true));
	context.link_player = 0;
	context.race_replay_enabled = true;
	machine.replay_sound_observer = [](uint64_t, int, uint8_t) {};
	machine.work_ram()[0x1138] = 0x12;
	host->begin_race_record_frame();
	assert(host->race_recording_error() == "replay recording hooks are already in use");
	assert(machine.replay_sound_observer && !host->race_recording(false));
	assert(!host->restore_race_recording(replay_machine));
	machine.replay_sound_observer = {};
	machine.work_ram()[0x1138] = 0x10;
	host->begin_race_record_frame();
	machine.work_ram()[0x1138] = 0x12;
	host->begin_race_record_frame();
	assert(host->race_recording_error().empty());
	assert(host->race_recording(false));
	host.reset();
	puts("VR local multiplayer host capabilities and diagnostics passed");
}
