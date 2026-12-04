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
#include <chrono>
#include <charconv>
#include <cstdio>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#include <unistd.h>
#endif

struct replay_memory
{
	size_t resident, peak;
	std::optional<size_t> footprint, compressed;
};

static std::optional<replay_memory> replay_profile_memory()
{
#if defined(__APPLE__)
	mach_task_basic_info_data_t info{};
	mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
	task_vm_info_data_t vm{};
	mach_msg_type_number_t vm_count = TASK_VM_INFO_COUNT;
	rusage usage{};
	if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS ||
		task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &vm_count) != KERN_SUCCESS ||
		getrusage(RUSAGE_SELF, &usage)) return {};
	return replay_memory{size_t(info.resident_size), size_t(usage.ru_maxrss), size_t(vm.phys_footprint), size_t(vm.compressed)};
#elif defined(__linux__)
	std::ifstream status("/proc/self/statm");
	size_t total = 0, resident = 0;
	rusage usage{};
	const long page = sysconf(_SC_PAGESIZE);
	if (!(status >> total >> resident) || page <= 0 || getrusage(RUSAGE_SELF, &usage)) return {};
	return replay_memory{resident * size_t(page), size_t(usage.ru_maxrss) * 1024, {}, {}};
#else
	return {};
#endif
}

static size_t replay_snapshot_bytes(const model1::simulation_state &s, const game::vr::gameplay_state &g)
{
	size_t bytes = sizeof(s) + sizeof(g) + s.ram_a.capacity() + s.ram_b.capacity();
	for (const auto *v : {&s.display_list0, &s.display_list1, &s.palette, &s.colour_xlat,
		&s.tgp_ram, &s.tile_memory.chars, &s.tile_memory.tiles}) bytes += v->capacity() * sizeof(uint16_t);
	for (const auto *v : {&s.poly_ram, &s.copro_ram, &s.render_owners[0], &s.render_owners[1]})
		bytes += v->capacity() * sizeof(uint32_t);
	for (const auto &v : s.render_camera_follow) bytes += v.capacity();
	bytes += (g.prop_gates.capacity() + g.gated_props.capacity()) * sizeof(std::pair<uint32_t, bool>);
	return bytes;
}

static int profile_race_replay(const char *dir, const std::string &mode, int requested, const std::string &scenario)
{
	const bool drawn = mode.ends_with("-drawn");
	const std::string recording_mode = drawn ? mode.substr(0, mode.size() - 6) : mode;
	if (recording_mode != "off" && recording_mode != "inputs" && recording_mode != "scenes") {
		fprintf(stderr, "Replay profile mode must be off, inputs or scenes, optionally suffixed with -drawn\n");
		return 2;
	}
	if (scenario != "views" && scenario != "qualifying") {
		fprintf(stderr, "Replay profile scenario must be views or qualifying\n");
		return 2;
	}
	if (!replay_profile_memory()) {
		fprintf(stderr, "Replay profile cannot read resident memory on this platform\n");
		return 1;
	}
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	machine.set_smooth(true);
	machine.set_raytrace_shadows(false);
	machine.set_raytrace_reflections(false);
	machine.enable_sound();
	auto host = make_game_host();
	bool pc_mode = scenario != "qualifying";
	host_context context{.machine = machine, .pc_mode = pc_mode};
	host->start(context);
	machine.reset();
	rec::context runtime;
	rec::hints map;
	runtime.attach(machine.cpu(), "vr");
	if (!map.read("assets/games/vr/vr_map.txt") || !rec::build_native(machine.maincpu_rom(), map)) {
		fprintf(stderr, "Replay profile could not build the native runtime\n");
		return 1;
	}
	machine.run_cpu = [&](int cycles) { runtime.run(cycles); };
	auto play = game::make_auto_play(game::vr::ID, scenario, 12345, false);
	if (!play) {
		fprintf(stderr, "Replay profile scenario is unavailable: %s\n", scenario.c_str());
		return 2;
	}
	int script_frame = 0;
	while (machine.work_ram()[0x1138] != 0x14 && script_frame < 10000) {
		if (const auto error = input_replay::apply(machine, play->frame(++script_frame, machine)); !error.empty()) {
			fprintf(stderr, "Replay profile bootstrap: %s\n", error.c_str());
			return 1;
		}
		host->before_frame();
		machine.run_frame();
		host->after_frame();
		machine.m_audio_out.clear();
	}
	if (machine.work_ram()[0x1138] != 0x14) {
		fprintf(stderr, "Replay profile scenario did not reach a race\n");
		return 1;
	}
	std::unique_ptr<race_replay::race_recorder> recorder;
	std::vector<std::pair<std::weak_ptr<model1::simulation_state>, size_t>> snapshots;
	auto capture_checkpoint = [&]() -> std::function<bool(model1 &)> {
		auto snapshot = std::make_shared<model1::simulation_state>();
		auto state = std::dynamic_pointer_cast<game::vr::gameplay_state>(machine.game_state());
		if (!state || !machine.save_simulation_state(*snapshot, true)) return {};
		auto gameplay = std::make_shared<game::vr::gameplay_state>(*state);
		snapshots.emplace_back(snapshot, replay_snapshot_bytes(*snapshot, *gameplay));
		return [snapshot, gameplay](model1 &target) {
			auto state = std::dynamic_pointer_cast<game::vr::gameplay_state>(target.game_state());
			if (!state || !target.load_simulation_state(*snapshot, true)) return false;
			*state = *gameplay;
			return true;
		};
	};
	const auto initial_started = model1::trace_ns();
	if (recording_mode != "off") {
		auto restore = capture_checkpoint();
		if (!restore) {
			fprintf(stderr, "Replay profile could not capture the initial checkpoint\n");
			return 1;
		}
		recorder = std::make_unique<race_replay::race_recorder>(machine,
			race_replay::race_recording::MAX_BYTES, recording_mode == "scenes");
		if (const auto error = recorder->start(); !error.empty()) {
			fprintf(stderr, "Replay profile recording: %s\n", error.c_str());
			return 1;
		}
		recorder->set_restore(std::move(restore));
	}
	const double initial_ms = double(model1::trace_ns() - initial_started) / 1e6;
	machine.set_drawing(drawn);
	std::vector<double> work, simulation, recording, rendering, checkpoints;
	uint64_t digest = 1469598103934665603ull;
	int racing = 0, first_results = 0, completed = 0;
	std::string error;
	constexpr double hz = 16000000.0 / (656.0 * 424.0), mib = 1024.0 * 1024.0;
	auto optional_mib = [](std::optional<size_t> bytes) {
		return bytes ? std::to_string(*bytes / mib) : std::string("null");
	};
	auto print_memory = [&](const char *kind, int frame) {
		size_t snapshot_bytes = 0, input_bytes = 0;
		size_t scene_records = 0;
		for (const auto &[snapshot, bytes] : snapshots) if (!snapshot.expired()) snapshot_bytes += bytes;
		if (recorder) {
			input_bytes = recorder->data().frames.capacity() * sizeof(race_replay::replay_frame);
			for (const auto &f : recorder->data().frames)
				input_bytes += f.sound.capacity() * sizeof(race_replay::replay_sound_event) +
					(f.link ? sizeof(m1comm::state) : 0);
			if (recording_mode == "scenes") {
				const auto &scene = frame ? recorder->data().frames[size_t(frame) - 1].scene : recorder->data().initial_scene;
				if (!scene) {
					fprintf(stderr, "Replay profile retained scene is unavailable\n");
					return false;
				}
				scene_records = model1::render_scene_3d_records(*scene);
			}
		}
		const auto memory = replay_profile_memory();
		if (!memory) {
			fprintf(stderr, "Replay profile memory sampling failed\n");
			return false;
		}
		printf("{\"type\":\"%s\",\"mode\":\"%s\",\"scenario\":\"%s\",\"frames\":%d,"
			"\"seconds\":%.3f,\"racing_frames\":%d,\"first_results\":%d,\"scene_mib\":%.3f,"
			"\"scene_3d_records\":%zu,"
			"\"checkpoint_mib\":%.3f,\"input_mib\":%.3f,\"rss_mib\":%.3f,\"peak_rss_mib\":%.3f,"
			"\"footprint_mib\":%s,\"compressed_mib\":%s,"
			"\"digest\":\"%016llx\"}\n",
			kind, mode.c_str(), scenario.c_str(), frame, frame / hz, racing, first_results,
			recorder ? recorder->data().scene_bytes / mib : 0, scene_records, snapshot_bytes / mib, input_bytes / mib,
			memory->resident / mib, memory->peak / mib,
			optional_mib(memory->footprint).c_str(), optional_mib(memory->compressed).c_str(), (unsigned long long)digest);
		fflush(stdout);
		return true;
	};
	if (!print_memory("start", 0)) return 1;
	for (int frame = 1; frame <= requested; ++frame) {
		if (const auto bad = input_replay::apply(machine, play->frame(++script_frame, machine)); !bad.empty()) {
			error = bad;
			break;
		}
		const auto began = model1::trace_ns();
		host->before_frame();
		if (recorder) error = recorder->begin_frame();
		if (!error.empty()) break;
		const auto sim_started = model1::trace_ns();
		machine.run_frame();
		const auto record_started = model1::trace_ns();
		if (recorder) error = recorder->end_frame();
		const auto record_ended = model1::trace_ns();
		if (recorder && error.empty() && recorder->checkpoint_due()) {
			auto restore = capture_checkpoint();
			if (!restore) error = "Replay profile could not capture a periodic checkpoint";
			else recorder->add_checkpoint(std::move(restore));
			checkpoints.push_back(double(model1::trace_ns() - record_ended) / 1e6);
		}
		host->after_frame();
		const auto render_started = model1::trace_ns();
		if (drawn) machine.render_smooth(double(machine.frame_number()) - 1);
		const auto ended = model1::trace_ns();
		simulation.push_back(double(record_started - sim_started) / 1e6);
		recording.push_back(double(record_ended - record_started) / 1e6);
		rendering.push_back(double(ended - render_started) / 1e6);
		work.push_back(double(ended - began) / 1e6);
		const auto phase = machine.work_ram()[0x1138];
		machine.m_audio_out.clear();
		if (error.empty()) {
			digest = (digest ^ input_replay::ram_hash(machine)) * 1099511628211ull;
			racing += phase == 0x14;
			if (!first_results && phase == 0x1c) first_results = frame;
			completed = frame;
		}
		if (frame % 600 == 0 && error.empty() && !print_memory("sample", completed)) return 1;
		if (!error.empty()) break;
	}
	auto stats = [](std::vector<double> values) {
		std::array<double, 5> result{};
		if (values.empty()) return result;
		for (double value : values) result[0] += value / values.size();
		std::sort(values.begin(), values.end());
		for (size_t i = 1; i < result.size(); ++i)
			result[i] = values[size_t((values.size() - 1) * (i == 1 ? 0.5 : i == 2 ? 0.95 : i == 3 ? 0.99 : 1.0))];
		return result;
	};
	const auto w = stats(work), s = stats(simulation), r = stats(recording), v = stats(rendering), c = stats(checkpoints);
	const auto late = std::count_if(work.begin(), work.end(), [](double ms) { return ms > 1000 / hz; });
	printf("{\"type\":\"timing\",\"mode\":\"%s\",\"scenario\":\"%s\",\"completed_frames\":%d,"
		"\"attempted_frames\":%zu,\"requested_frames\":%d,\"status\":\"%s\",\"initial_ms\":%.3f,\"budget_ms\":%.3f,"
		"\"work_mean_ms\":%.3f,\"work_p50_ms\":%.3f,\"work_p95_ms\":%.3f,\"work_p99_ms\":%.3f,\"work_max_ms\":%.3f,"
		"\"over_budget\":%td,\"simulation_mean_ms\":%.3f,\"record_mean_ms\":%.3f,\"record_p95_ms\":%.3f,"
		"\"render_mean_ms\":%.3f,\"checkpoint_mean_ms\":%.3f,\"checkpoint_max_ms\":%.3f}\n",
		mode.c_str(), scenario.c_str(), completed, work.size(), requested, error.empty() ? "complete" : error.c_str(),
		initial_ms, 1000 / hz, w[0], w[1], w[2], w[3], w[4], late, s[0], r[0], r[2], v[0], c[0], c[4]);
	if (!print_memory("end", completed)) return 1;
	if (recording_mode == "scenes" && completed) {
		auto regions = load_regions(dir, game::vr::ID);
		regions.replay_presentation = true;
		model1 presentation(std::move(regions));
		presentation.set_drawing(false);
		presentation.set_smooth(true);
		int cpu_calls = 0;
		presentation.run_cpu = [&](int) { ++cpu_calls; };
		race_replay::race_player player(presentation, recorder->share(), race_replay::race_player::mode::scenes);
		if (const auto bad = player.start(completed); !bad.empty()) {
			fprintf(stderr, "Replay profile playback: %s\n", bad.c_str());
			return 1;
		}
		std::vector<double> seeks, reverse;
		auto seek = [&](size_t target, std::vector<double> &times) {
			const auto began = model1::trace_ns();
			const auto bad = player.seek(target);
			times.push_back(double(model1::trace_ns() - began) / 1e6);
			if (!bad.empty()) {
				fprintf(stderr, "Replay profile playback: %s\n", bad.c_str());
				return false;
			}
			return true;
		};
		for (size_t trial = 0; trial < 128; ++trial)
			if (!seek(trial * 4051 % (completed + 1), seeks)) return 1;
		if (!seek(completed, seeks)) return 1;
		for (size_t target = completed; target-- > 0;)
			if (!seek(target, reverse)) return 1;
		if (cpu_calls) {
			fprintf(stderr, "Replay profile scene playback unexpectedly ran the CPU\n");
			return 1;
		}
		const auto seek_stats = stats(seeks), reverse_stats = stats(reverse);
		const auto memory = replay_profile_memory();
		if (!memory) {
			fprintf(stderr, "Replay profile playback memory sampling failed\n");
			return 1;
		}
		printf("{\"type\":\"playback\",\"mode\":\"%s\",\"scenario\":\"%s\",\"recorded_frames\":%d,"
			"\"seek_samples\":%zu,\"seek_mean_ms\":%.3f,\"seek_p95_ms\":%.3f,\"seek_max_ms\":%.3f,"
			"\"reverse_samples\":%zu,\"reverse_mean_ms\":%.3f,\"reverse_p95_ms\":%.3f,\"reverse_max_ms\":%.3f,"
			"\"cpu_calls\":%d,\"rss_mib\":%.3f,\"peak_rss_mib\":%.3f,\"footprint_mib\":%s,\"compressed_mib\":%s}\n",
			mode.c_str(), scenario.c_str(), completed, seeks.size(), seek_stats[0], seek_stats[2], seek_stats[4],
			reverse.size(), reverse_stats[0], reverse_stats[2], reverse_stats[4], cpu_calls,
			memory->resident / mib, memory->peak / mib,
			optional_mib(memory->footprint).c_str(), optional_mib(memory->compressed).c_str());
	}
	if (!error.empty()) {
		fprintf(stderr, "Replay profile stopped: %s\n", error.c_str());
		return error == "replay scene recording memory limit reached" ? 3 : 1;
	}
	return 0;
}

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
	const auto initial_hash = input_replay::ram_hash(live);
	race_replay::race_recorder recorder(live, race_replay::race_recording::MAX_BYTES, true);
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
	{
		const auto run_cpu = replay.run_cpu;
		const auto selected = replay.replay_camera_override()->view;
		int cpu_calls = 0;
		replay.run_cpu = [&](int) { ++cpu_calls; };
		race_replay::race_player scenes(replay, recorder.share(), [] {
			assert(false && "scene playback must not reconstruct simulation");
			return std::string("unexpected reconstruction");
		}, {}, race_replay::race_player::mode::scenes);
		replay_game->extended_draw_distance = !live_game->extended_draw_distance;
		replay_game->standalone_car_color = !live_game->standalone_car_color;
		const auto began = std::chrono::steady_clock::now();
		assert(scenes.start(1800).empty() && !scenes.seeking());
		assert(replay_game->extended_draw_distance == live_game->extended_draw_distance);
		assert(replay_game->standalone_car_color == live_game->standalone_car_color);
		for (size_t position : {1, 1799, 300, 1600, 0, 900, 179, 1800}) {
			assert(scenes.seek(position).empty() && !scenes.seeking());
			assert(scenes.position() == position && scenes.target() == position);
			assert(replay.frame_number() == checkpoint.frame + position);
			assert(input_replay::ram_hash(replay) == (position ? recorder.data().frames[position - 1].ram_hash : initial_hash));
			assert(replay.replay_camera_override()->view == selected);
		}
		assert(scenes.seek(0).empty());
		assert(scenes.step().empty() && scenes.position() == 1);
		assert(input_replay::ram_hash(replay) == recorder.data().frames.front().ram_hash);
		assert(cpu_calls == 0);
		const double elapsed = std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - began).count();
		assert(live.load_render_scene(*recorder.data().initial_scene) ==
			"replay scene requires a matching presentation machine");
		auto missing = std::make_shared<race_replay::race_recording>();
		missing->frames.resize(1);
		race_replay::race_player unavailable(replay, missing, race_replay::race_player::mode::scenes);
		assert(unavailable.start(1) == "replay scene is unavailable");
		auto mismatched = std::make_shared<race_replay::race_recording>();
		mismatched->frames.resize(1);
		mismatched->frames[0].number = recorder.data().frames[0].number;
		mismatched->frames[0].ram_hash = recorder.data().frames[0].ram_hash ^ 1;
		mismatched->frames[0].scene = recorder.data().frames[0].scene;
		race_replay::race_player invalid(replay, mismatched, race_replay::race_player::mode::scenes);
		assert(invalid.start(1) == "replay scene differs from the recording");
		assert(!invalid.step().empty());
		race_replay::playback_clock scene_clock(16000000.0 / (656.0 * 424.0));
		scene_clock.start(0);
		scene_clock.change_speed(1, 0);
		scene_clock.change_speed(1, 0);
		scene_clock.update(1000000000, false);
		assert(race_replay::forward(scenes, replay, scene_clock).empty());
		assert(scenes.position() == 231 && !scenes.seeking());
		bool scene_paused = false;
		scene_clock.set_direction(-1, 1000000000);
		scene_clock.update(2000000000, false);
		assert(race_replay::rewind(scenes, replay, scene_clock, scene_paused).empty());
		assert(scenes.position() == 1 && !scenes.seeking());
		assert(cpu_calls == 0);
		assert(scenes.seek(900).empty());
		const auto original_camera = replay.replay_camera_override();
		const auto targets = replay.replay_camera_targets();
		size_t active_cars = 0;
		for (uint32_t owner = 0x400d00; owner <= 0x403280; owner += 0x280)
			active_cars += (replay.read32(owner) & 0x80000000) != 0;
		printf("VR replay spectator coverage: %zu captured targets / %zu active cars (%s)\n",
			targets.size(), active_cars, native ? "native" : "interpreter");
		assert(targets.size() == active_cars && targets.size() == 16);
		assert(!host->cycle_replay_target(live, 1) && input_replay::ram_hash(live) == live_hash);
		for (int view = 0; view < 4 && !replay.replay_camera_override()->cockpit; ++view)
			assert(host->cycle_replay_camera(replay));
		assert(replay.replay_camera_override()->cockpit);
		assert(host->cycle_replay_target(replay, 1));
		assert(replay.replay_camera_override()->view == 0 && !replay.replay_camera_override()->cockpit);
		const uint32_t followed = replay.replay_camera_override()->owner;
		assert(followed && followed != replay.read32(0x501320));
		replay.set_drawing(true);
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (size_t position : {900, 300, 1500, 600, 900}) {
				assert(scenes.seek(position).empty());
				assert(replay.replay_camera_override()->owner == followed);
				for (int view = 0; view < 3; ++view) {
					assert(host->cycle_replay_camera(replay));
					assert(!replay.replay_camera_override()->cockpit);
					const auto hash = input_replay::ram_hash(replay);
					if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
					else replay.redraw();
					assert(input_replay::ram_hash(replay) == hash);
				}
			}
		}
		for (size_t target = 1; target < targets.size(); ++target)
			assert(host->cycle_replay_target(replay, 1));
		assert(replay.replay_camera_override()->owner == 0);
		bool player_cockpit = false;
		for (int view = 0; view < 4; ++view) {
			assert(host->cycle_replay_camera(replay));
			player_cockpit |= replay.replay_camera_override()->cockpit;
		}
		assert(player_cockpit);
		assert(host->cycle_replay_target(replay, -1));
		assert(replay.replay_camera_override()->owner == targets.back());
		assert(replay.set_replay_camera(original_camera));
		replay.set_drawing(false);
		assert(cpu_calls == 0 && input_replay::ram_hash(live) == live_hash);
		if (camera_pictures) {
			replay.set_drawing(true);
			for (int camera = 0; camera < 4; ++camera) {
				assert(host->cycle_replay_camera(replay));
				assert(scenes.seek(900).empty());
				replay.render_smooth(double(replay.frame_number()) - 1);
				const std::string path = std::string(dir) + "/replay-scene-" + std::to_string(camera) + ".png";
				assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			}
			const auto player_camera = replay.replay_camera_override();
			for (int direction : {1, -1}) {
				assert(replay.set_replay_camera(player_camera));
				assert(host->cycle_replay_target(replay, direction));
				const auto car = (replay.replay_camera_override()->owner - 0x400d00) / 0x280 + 1;
				for (int view = 0; view < 3; ++view) {
					assert(host->cycle_replay_camera(replay));
					assert(scenes.seek(900).empty());
					replay.render_smooth(double(replay.frame_number()) - 1);
					const std::string path = std::string(dir) + "/replay-follow-car-" + std::to_string(car) +
						"-view-" + std::to_string(replay.replay_camera_override()->view) + ".png";
					assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				}
				replay.set_smooth(false);
				assert(scenes.seek(900).empty());
				replay.redraw();
				const std::string arcade = std::string(dir) + "/replay-follow-car-" + std::to_string(car) + "-arcade.png";
				assert(write_png(arcade.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				replay.set_smooth(true);
				assert(scenes.seek(900).empty());
			}
			replay.set_raytrace_shadows(true);
			replay.set_raytrace_reflections(true);
			replay.render_smooth(double(replay.frame_number()) - 1);
			const std::string follow_traced = std::string(dir) + "/replay-follow-raytrace.png";
			assert(write_png(follow_traced.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			assert(replay.set_replay_camera(player_camera));
			replay.set_raytrace_shadows(true);
			replay.set_raytrace_reflections(true);
			assert(scenes.seek(900).empty());
			replay.render_smooth(double(replay.frame_number()) - 1);
			const std::string traced = std::string(dir) + "/replay-scene-raytrace.png";
			assert(write_png(traced.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			replay.set_raytrace_shadows(false);
			replay.set_raytrace_reflections(false);
			replay.set_drawing(false);
		}
		assert(input_replay::ram_hash(live) == live_hash);
		printf("VR replay scenes: 1800 frames, %.2f MiB, 11 direct accesses %.2f ms, zero CPU calls (%s)\n",
			recorder.data().scene_bytes / (1024.0 * 1024.0), elapsed, native ? "native" : "interpreter");
		replay.run_cpu = run_cpu;
	}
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
			assert(recording->initial_scene && recording->frames.back().scene);
			printf("VR replay full-race scenes: %zu frames, %.2f MiB (%s)\n",
				recording->frames.size(), recording->scene_bytes / (1024.0 * 1024.0),
				native ? "native" : "interpreter");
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
	if ((argc == 5 || argc == 6) && std::string(argv[2]) == "--profile-replay") {
		int frames = 0;
		const std::string value = argv[4];
		const auto parsed = std::from_chars(value.data(), value.data() + value.size(), frames);
		if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || frames <= 0 || frames > 120000) {
			fprintf(stderr, "Replay profile frame count must be between 1 and 120000\n");
			return 2;
		}
		return profile_race_replay(argv[1], argv[3], frames, argc == 6 ? argv[5] : "views");
	}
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
		fprintf(stderr, "Usage: %s [regions-directory [--native [--camera-pictures]]]\n"
			"       %s regions-directory --profile-replay mode frames [scenario]\n", argv[0], argv[0]);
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
	auto raytracing = std::find_if(quality.begin(), quality.end(), [](const menu_item &item) { return item.label == "Ray tracing"; });
	assert(std::none_of(quality.begin(), quality.end(), [](const menu_item &item) {
		return item.label == "Ray-traced shadows" || item.label == "Ray-traced reflections" ||
			item.label == "Shadow resolution" || item.label == "Reflection resolution" || item.label == "Adaptive ray sampling";
	}));
	assert(host->shared_display_settings().count("raytrace_adaptive") == 0);
	assert(raytracing != quality.end() && raytracing->value() == "Off" &&
		!machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
	raytracing->change(1);
	assert(raytracing->value() == "Half" && machine.rt_shadows_enabled() && machine.rt_reflections_enabled() &&
		machine.rt_shadows_half() && machine.rt_reflections_half() && settings_changes == 1);
	assert(host->shared_display_settings().at("raytracing") == "half");
	raytracing->change(1);
	assert(raytracing->value() == "Full" && !machine.rt_shadows_half() && !machine.rt_reflections_half());
	raytracing->change(1);
	assert(raytracing->value() == "Off" && !machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
	raytracing->change(-1);
	assert(raytracing->value() == "Full" && machine.rt_shadows_enabled() && machine.rt_reflections_enabled());
	raytracing->change(-1);
	assert(raytracing->value() == "Half" && machine.rt_shadows_half() && machine.rt_reflections_half());
	raytracing->change(-1);
	assert(raytracing->value() == "Off" && settings_changes == 6);
	host->load_settings({{"raytrace_shadows", "on"}, {"shadow_resolution", "half"},
		{"raytrace_reflections", "on"}, {"reflection_resolution", "full"}});
	assert(raytracing->value() == "Half" && machine.rt_shadows_enabled() && machine.rt_reflections_enabled() &&
		machine.rt_shadows_half() && machine.rt_reflections_half());
	host->load_settings({{"raytrace_shadows", "off"}, {"raytrace_reflections", "on"}, {"reflection_resolution", "full"}});
	assert(raytracing->value() == "Full" && machine.rt_shadows_enabled() && machine.rt_reflections_enabled());
	host->load_settings({{"raytrace_shadows", "on"}, {"shadow_resolution", "half"}, {"raytrace_reflections", "off"}});
	assert(raytracing->value() == "Half" && machine.rt_shadows_half() && machine.rt_reflections_half());
	host->load_settings({{"raytrace_shadows", "off"}, {"shadow_resolution", "half"},
		{"raytrace_reflections", "on"}, {"reflection_resolution", "full"}});
	assert(raytracing->value() == "Full");
	host->load_settings({{"raytracing", "half"}, {"raytrace_shadows", "off"}, {"raytrace_reflections", "off"}});
	assert(raytracing->value() == "Half");
	host->load_settings({{"raytracing", "invalid"}});
	assert(raytracing->value() == "Half");
	host->load_settings({{"raytracing", "off"}});
	assert(raytracing->value() == "Off" && !machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
	host->load_settings({{"raytracing", "half"}});
	FILE *saved = tmpfile();
	assert(saved);
	host->save_settings(saved);
	rewind(saved);
	bool saved_half = false;
	char line[128];
	while (fgets(line, sizeof line, saved))
		if (std::string(line) == "raytracing = half\n") saved_half = true;
	fclose(saved);
	assert(saved_half);
	auto restored = make_game_host();
	restored->load_settings({{"raytrace_shadows", "on"}, {"raytrace_reflections", "on"}});
	auto old_quality = restored->display_quality_menu_items();
	auto old_raytracing = std::find_if(old_quality.begin(), old_quality.end(), [](const menu_item &item) { return item.label == "Ray tracing"; });
	assert(old_raytracing != old_quality.end() && old_raytracing->value() == "Full");
	restored->load_settings({{"raytrace_shadows", "off"}, {"raytrace_reflections", "off"}});
	assert(old_raytracing->value() == "Off");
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
