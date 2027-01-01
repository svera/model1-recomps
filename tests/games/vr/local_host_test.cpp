#include "../../../src/host/game_host.h"
#include "../../../src/games/vr/profile.h"
#include "../../../src/games/vr/controls.h"
#include "../../../src/games/vr/gameplay.h"
#include "../../../src/games/vr/link.h"
#include "../../../src/games/vr/replay.h"
#include "../../../src/games/vr/rankings.h"
#include "../../../src/host/race_replay.h"
#include "../../../src/host/race_replay_file.h"
#include "../../../src/host/replay_fields.h"
#include "../../../src/host/replay_pages.h"
#include "../../../src/games/script.h"
#include "../../../src/host/regions.h"
#include "../../../src/rt/native.h"
#include "../../../src/host/cabinet_display.h"
#include "../../../src/host/png.h"
#include "../../../src/machine/linked_pair.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <charconv>
#include <cstdio>
#include <filesystem>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#include <unistd.h>
#endif

struct offline_replay_support final : replay_support
{
	bool replay_available() const override { return false; }
	bool instant_replay_available() const override { return false; }
	bool replay_enabled() const override { return false; }
	std::unique_ptr<replay_session> create_replay_session(model1 &machine) override
		{ return game::vr::make_replay_session(machine, *this); }
	void begin_race_record_frame() override {}
	std::shared_ptr<const race_replay::race_recording> race_recording(bool) const override { return {}; }
	void freeze_race_recording() override {}
	void resume_race_recording() override {}
	bool restore_race_recording(model1 &) const override { return false; }
	const std::string &race_recording_error() const override { return error; }
	std::string error;
};

struct model1_video_test
{
	static void disable_gpu_checks(model1 &machine)
	{
		machine.m_gpu3d_check = 0;
		machine.m_gpu3d_verify = 0;
	}

	static void ready_replay_scene(model1 &machine)
	{
		machine.m_listctl[0] = 0;
		machine.m_listctl[1] = 0x1f;
		machine.m_list_replay_camera_target[0] = 0;
		machine.m_list_replay_camera_rigs[0] = {game::replay_camera_rig{0x400d00, {}}};
	}

	static void staged_host_failure(const char *dir)
	{
		model1 machine(load_regions(dir, game::vr::ID));
		machine.set_drawing(false);
		auto host = make_game_host();
		bool pc_mode = true;
		host_context context{.machine = machine, .data_dir = "/dev/null", .pc_mode = pc_mode};
		context.race_replay_enabled = true;
		host->start(context);
		machine.reset();
		machine.work_ram()[0x1138] = 0x12;
		ready_replay_scene(machine);
		auto &replay = *host->replay();
		for (int i = 0; i < 5000 && replay.race_recording_error().empty(); ++i) {
			replay.begin_race_record_frame();
			++machine.m_frame;
			host->after_frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		assert(!replay.race_recording_error().empty());
#if !M1_REPLAY_STAGING_SUPPORTED
		assert(replay.race_recording_error() == "Experimental replay staging is unavailable on this platform.");
#endif
		assert(!replay.race_recording(false));
		puts("VR staged replay: storage creation failure stops recording");
	}

	static void staged_host_cancel(const char *dir)
	{
		const char *data_dir = std::getenv("M1_STAGED_TEST_DIR");
		const char *marker = std::getenv("M1_STAGE_TEST_NOTIFY_PATH");
		assert(data_dir && marker);
		model1 machine(load_regions(dir, game::vr::ID));
		machine.set_drawing(false);
		auto host = make_game_host();
		bool pc_mode = true;
		host_context context{.machine = machine, .data_dir = data_dir, .pc_mode = pc_mode};
		context.race_replay_enabled = true;
		host->start(context);
		machine.reset();
		machine.work_ram()[0x1138] = 0x12;
		ready_replay_scene(machine);
		host->replay()->begin_race_record_frame();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!std::filesystem::exists(marker) && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		assert(std::filesystem::exists(marker));
		const auto before = std::chrono::steady_clock::now();
		host.reset();
		assert(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
		puts("VR staged replay: host retirement cancels blocked storage creation");
	}

	static void replay_reset_retention(const char *dir, bool grand_prix = false)
	{
		model1 machine(load_regions(dir, game::vr::ID));
		machine.set_drawing(false);
		auto host = make_game_host();
		bool pc_mode = true;
		host_context context{.machine = machine, .pc_mode = pc_mode};
		if (const char *directory = std::getenv("M1_STAGED_TEST_DIR")) context.data_dir = directory;
		context.race_replay_enabled = true;
		context.race_replay_verify_simulation = grand_prix;
		context.settings_changed = [] {};
		host->start(context);
		const auto boot = [&] {
			for (int attempt = 0; attempt < 3; ++attempt) {
				machine.reset();
				machine.forget_camera();
				for (int i = 0; i < 900 && !machine.past_boot(); ++i) machine.run_frame();
				assert(machine.past_boot());
				if (!host->booted()) return;
			}
			assert(false && "VR settings did not settle after boot");
		};
		boot();
		if (grand_prix) {
			assert(game::vr::set_machine_setting(machine, game::vr::machine_setting::race_type, 1));
			boot();
			assert(machine.link_single_racer());
		}
		auto &source = *host->replay();
		menu_page cheats;
		context.push_page = [&](menu_page page) { cheats = std::move(page); };
		context.back_item = [] { return menu_item{"Back"}; };
		auto items = host->menu_items_after_controls();
		const auto cheat_menu = std::find_if(items.begin(), items.end(),
			[](const menu_item &item) { return item.label == "Cheats"; });
		assert(cheat_menu != items.end());
		cheat_menu->activate();
		assert(machine.set_cheats(game::vr::PASS_THROUGH_RIVALS));
		machine.work_ram()[0x1138] = 0x12;
		machine.m_listctl[1] = 0;
		source.begin_race_record_frame();
		assert(!source.race_recording(false));
		cheats.items[0].change(1);
		ready_replay_scene(machine);
		source.begin_race_record_frame();
		if (grand_prix) machine.replay_link_observer(machine.frame_number(), *machine.link());
		++machine.m_frame;
		host->after_frame();
		assert(source.race_recording(false) && source.race_recording(false)->frames.size() == 1);
		assert(source.race_recording(false)->cheats_used == game::vr::PASS_THROUGH_RIVALS);
		const bool staged_test = std::getenv("M1_EXPERIMENTAL_STAGED_REPLAY") &&
			std::getenv("M1_STAGED_TEST_DIR") && !grand_prix;
		if (staged_test) {
			for (int i = 0; i < 350; ++i) {
				source.begin_race_record_frame();
				++machine.m_frame;
				host->after_frame();
				assert(source.race_recording_error().empty());
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			const auto recording = source.race_recording(false);
			assert(recording && recording->frames.size() == 351 && !recording->frames[0].scene &&
				recording->loading_scenes);
			if (std::getenv("M1_STAGED_TEST_READ_FAILURE")) {
				std::shared_ptr<const model1::render_scene> scene;
				std::string error;
				for (int i = 0; i < 5000 && error.empty(); ++i) {
					error = recording->loading_scenes->get(0, scene);
					if (error.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				assert(!error.empty() && !scene);
				puts("VR staged replay: asynchronous storage read failure reported");
				return;
			}
		}
		source.freeze_race_recording();
		cheats.items[1].change(1);
		cheats.items[1].change(1);
		source.resume_race_recording();
		assert(machine.cheats() == 0);
		assert(source.race_recording(false)->cheats_used ==
			(game::vr::PASS_THROUGH_RIVALS | game::vr::EXTEND_TIME));
		machine.work_ram()[0x1138] = 0x19;
		machine.write32(0x501320, 0x400d00);
		machine.write8(0x400d70, 3);
		machine.write8(0x501934, 2);
		machine.write8(0x5011a4, 3);
		machine.write32(0x501168, 91);
		machine.write32(0x501b80, 31);
		machine.write32(0x501b84, 30);
		machine.write32(0x501b88, 29);
		source.begin_race_record_frame();
		if (grand_prix) machine.replay_link_observer(machine.frame_number(), *machine.link());
		machine.m_logic[1].slots.emplace_back().polys.push_back(0x100ede);
		++machine.m_frame;
		host->after_frame();
		const auto completed = source.race_recording(true);
		assert(completed && completed->frames.size() == (staged_test ? 351 : 1) && source.replay_available());
		assert(completed->cheats_used == (game::vr::PASS_THROUGH_RIVALS | game::vr::EXTEND_TIME));
		assert(completed->metadata && completed->metadata->started_unix_seconds > 0 &&
			completed->metadata->difficulty == game::vr::machine_setting_value(machine, game::vr::machine_setting::difficulty) &&
			completed->metadata->course == 2 && completed->metadata->laps == 3 &&
			completed->metadata->best_lap_ticks == 29 && completed->metadata->total_ticks == 91);
		cheats.items[0].change(1);
		assert(completed->cheats_used == (game::vr::PASS_THROUGH_RIVALS | game::vr::EXTEND_TIME));
		cheats.items[0].change(1);
		if (grand_prix) {
			model1 restored(load_regions(dir, game::vr::ID));
			restored.set_drawing(false);
			restored.reset();
			assert(source.restore_race_recording(restored));
			assert(restored.link_single_racer() &&
				restored.link()->snapshot() == machine.link()->snapshot());
		}

		const int old_color = game::vr::machine_setting_value(machine, game::vr::machine_setting::car_color);
		items = host->game_menu_items();
		const auto color = std::find_if(items.begin(), items.end(),
			[](const menu_item &item) { return item.label == "Car color"; });
		assert(color != items.end() && old_color >= 0);
		color->change(1);
		assert(host->menu_closed() == game_host::restart::game);
		boot();
		assert(game::vr::machine_setting_value(machine, game::vr::machine_setting::car_color) == (old_color + 1) % 8);
		assert(source.race_recording(true) == completed && source.replay_available());
		boot();
		assert(source.race_recording(true) == completed && source.replay_available());
		auto regions = load_regions(dir, game::vr::ID);
		regions.replay_presentation = true;
		model1 viewer(std::move(regions));
		viewer.set_drawing(false);
		viewer.run_cpu = [](int) { assert(false && "scene replay must not run the CPU"); };
		if (!grand_prix) {
			std::vector<uint8_t> saved_file;
			const auto directory = std::filesystem::temp_directory_path() /
				("m1-vr-race-file-test-" +
					std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
			if (const char *marker = std::getenv("M1_STAGED_TEST_SAVE_SHUTDOWN_MARKER")) {
				assert(staged_test);
				const auto output = std::filesystem::path(std::getenv("M1_STAGED_TEST_DIR")) / "shutdown-output";
				race_replay_file::background_save background;
				assert(background.start(machine, completed, output).empty());
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				while (!std::filesystem::exists(marker) && std::chrono::steady_clock::now() < deadline)
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				assert(std::filesystem::exists(marker));
				const auto before = std::chrono::steady_clock::now();
				background.finish();
				const auto elapsed = std::chrono::steady_clock::now() - before;
				assert(elapsed >= std::chrono::milliseconds(1800) && elapsed < std::chrono::seconds(5));
				const bool after_link = std::string(std::getenv("M1_STAGE_TEST_OP")) == "output-publish-after-link";
				if (after_link) {
					size_t published = 0;
					for (const auto &entry : std::filesystem::directory_iterator(output))
						if (entry.path().extension() == ".m1r") ++published;
					assert(published == 1);
				}
				puts("VR staged replay: shutdown cancels blocked background save");
				return;
			}
			if (const char *failure = std::getenv("M1_STAGED_TEST_SAVE_FAILURE")) {
				assert(staged_test);
				const auto output = std::filesystem::path(std::getenv("M1_STAGED_TEST_DIR")) / "failure-output";
				std::filesystem::path published;
				const auto error = race_replay_file::save_file(machine, *completed, output, published);
				assert(!error.empty());
				if (std::string(failure) == "publish") {
					assert(!published.empty() && std::filesystem::exists(published));
					assert(error.find(published.string()) != std::string::npos);
					assert(std::filesystem::remove(published));
				} else assert(published.empty());
				assert(std::filesystem::is_empty(output));
				puts("VR staged replay: save error and cleanup reported");
				return;
			}
			std::filesystem::path saved_path;
			const uint64_t live_frame_before_save = machine.frame_number();
			const uint8_t live_ram_before_save = machine.work_ram()[0x1138];
			assert(race_replay_file::save_file(machine, *completed, directory, saved_path).empty());
			{
				race_replay_file::background_save background;
				auto failed = std::make_shared<race_replay::race_recording>();
				failed->metadata = completed->metadata;
				failed->staged_save = [](const auto &, const auto &, auto &) { return "test save failure"; };
				std::string message;
				const auto wait_save = [&] {
					message.clear();
					for (int i = 0; i < 10000 && !background.poll(message); ++i)
						std::this_thread::sleep_for(std::chrono::milliseconds(1));
					assert(!message.empty());
				};
				bool already_saved = true;
				assert(background.start(machine, failed, directory).empty());
				wait_save();
				assert(message == "Could not save replay: test save failure");
				assert(background.saved(failed, already_saved).empty() && !already_saved);
				failed->staged_save = [saved_path](const auto &, const auto &, auto &published) {
					published = saved_path;
					return "test post-publication failure";
				};
				assert(background.start(machine, failed, directory).empty());
				wait_save();
				assert(message == "Could not save replay: test post-publication failure");
				assert(background.saved(failed, already_saved).empty() && already_saved);
				assert(background.start(machine, failed, directory) == "this replay has already been saved");

				assert(background.start(machine, completed, directory).empty());
				assert(background.start(machine, completed, directory) == "a replay save is already in progress");
				wait_save();
				assert(message.rfind("Replay saved: ", 0) == 0);
				auto background_path = directory / message.substr(14);
				assert(background.saved(completed, already_saved).empty() && already_saved);
				assert(background.saved(failed, already_saved).empty() && already_saved);
				assert(background.start(machine, completed, directory) == "this replay has already been saved");
				assert(replay_file_store::remove(background_path).empty());
				assert(background.saved(completed, already_saved).empty() && !already_saved);
				assert(background.start(machine, completed, directory).empty());
				wait_save();
				assert(message.rfind("Replay saved: ", 0) == 0);
				background_path = directory / message.substr(14);
				assert(replay_file_store::remove(background_path).empty());
			}
			assert(machine.frame_number() == live_frame_before_save &&
				machine.work_ram()[0x1138] == live_ram_before_save);
			std::vector<race_replay_file::catalog_entry> catalog;
			std::vector<std::string> catalog_errors;
			assert(race_replay_file::list_files(directory, catalog, catalog_errors).empty());
			assert(catalog.size() == 1 && catalog_errors.empty() &&
				catalog[0].path == saved_path && catalog[0].metadata.race == *completed->metadata &&
				catalog[0].metadata.cheats_used == completed->cheats_used);
			std::shared_ptr<race_replay::race_recording> loaded;
			assert(race_replay_file::load_file(machine, saved_path, loaded).empty());
			assert(machine.frame_number() == live_frame_before_save &&
				machine.work_ram()[0x1138] == live_ram_before_save);
			assert(replay_file_store::load(saved_path, saved_file).empty());
			size_t version_offset = 8;
			uint32_t archive_version = 0;
			assert(replay_blocks::detail::get32(saved_file, version_offset, archive_version) &&
				archive_version == replay_blocks::GROUPED_VERSION);
			assert(loaded && loaded->metadata == completed->metadata &&
				loaded->cheats_used == completed->cheats_used &&
				loaded->frames.size() == completed->frames.size() &&
				loaded->frames[0].number == completed->frames[0].number &&
				loaded->frames[0].ram_hash == completed->frames[0].ram_hash &&
				loaded->frames[0].analog_input == completed->frames[0].analog_input &&
				loaded->frames[0].sound_commands == completed->frames[0].sound_commands);
			offline_replay_support offline;
			auto saved_session = offline.create_replay_session(viewer);
			assert(!offline.replay_enabled());
			assert(!saved_session->start(false, false, 0, false, true).empty());
			assert(saved_session->start_recording(loaded, false, 0, false, true).empty());
			assert(!saved_session->instant() && saved_session->player() &&
				saved_session->player()->recording() == loaded.get() &&
				saved_session->player()->recording()->metadata == completed->metadata &&
				saved_session->player()->recording()->cheats_used == completed->cheats_used &&
				saved_session->player()->length() == loaded->frames.size() &&
				saved_session->player()->position() == 0);
			saved_session->machine()->run_cpu = [](int) { assert(false && "saved replay must not run the CPU"); };
			saved_session->pause(0);
			assert(saved_session->step(1, 0).empty() && saved_session->player()->position() == 1);
			saved_session->stop();
			race_replay::race_player saved_player(viewer, loaded, race_replay::race_player::mode::scenes);
			assert(saved_player.start(0).empty() && saved_player.step().empty());
			auto corrupt_file = saved_file;
			corrupt_file[12] ^= 0x40;
			const auto old_loaded = loaded;
			assert(!race_replay_file::decode(viewer, corrupt_file, loaded).empty());
			assert(loaded == old_loaded);
			std::filesystem::path corrupt_path;
			assert(replay_file_store::save(directory, completed->metadata->started_unix_seconds + 1,
				corrupt_file, corrupt_path).empty());
			assert(race_replay_file::list_files(directory, catalog, catalog_errors).empty());
			assert(catalog.size() == 1 && catalog_errors.size() == 1 &&
				catalog_errors[0].find(corrupt_path.filename().string()) != std::string::npos);
			assert(replay_file_store::remove(corrupt_path).empty());
			assert(race_replay_file::list_files(directory, catalog, catalog_errors).empty());
			assert(catalog.size() == 1 && catalog_errors.empty());
			assert(replay_file_store::remove(saved_path).empty());
			assert(!replay_file_store::remove(saved_path).empty());
			assert(race_replay_file::list_files(directory, catalog, catalog_errors).empty());
			assert(catalog.empty() && catalog_errors.empty());
			std::error_code cleanup;
			std::filesystem::remove_all(directory, cleanup);
			assert(!cleanup);
		}
		race_replay::race_player player(viewer, source.race_recording(true), race_replay::race_player::mode::scenes);
		assert(player.start(0).empty() && player.step().empty());
		if (staged_test) {
			for (int i = 0; i < 5000 && player.position() == 0; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				assert(player.advance(1).empty());
			}
		}
		assert(player.position() == 1);

		machine.work_ram()[0x1138] = 0x12;
		ready_replay_scene(machine);
		source.begin_race_record_frame();
		assert(!source.race_recording(true) && source.race_recording(false) != completed);
		assert(source.race_recording(false)->cheats_used == 0);
		assert(!source.race_recording(false)->metadata);
		if (staged_test) {
			std::shared_ptr<const model1::render_scene> scene;
			for (int i = 0; i < 5000 && !scene; ++i) {
				assert(completed->loading_scenes->get(4, scene).empty());
				if (!scene) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			assert(scene);
		}
		if (grand_prix) machine.replay_link_observer(machine.frame_number(), *machine.link());
		++machine.m_frame;
		host->after_frame();
		assert(source.race_recording(false));
		boot();
		assert(!source.race_recording(false) && !source.race_recording(true));
		printf("VR %s replay retention: settings restart and manual reset preserve completed races; next race replaces them\n",
			grand_prix ? "Grand Prix" : "Normal");
	}

	static void replay_filter_sync()
	{
		model1::regions live_regions;
		live_regions.title = game::vr::ID;
		model1 live(std::move(live_regions));
		model1::regions viewer_regions;
		viewer_regions.title = game::vr::ID;
		viewer_regions.replay_presentation = true;
		model1 viewer(std::move(viewer_regions));
		live.set_render_scale(2);
		viewer.set_render_scale(2);
		live.set_sky_filter(true);
		assert(viewer.sync_replay_render_settings(live));
		assert(viewer.sky_filter());
		assert(!viewer.sync_replay_render_settings(live));
		live.set_sky_filter(false);
		assert(viewer.sync_replay_render_settings(live));
		assert(!viewer.sky_filter());
	}

	static bool game_over_rotation(model1 &machine, const char *pictures, int &samples, int &last_frame)
	{
		const auto &a = machine.m_logic[0], &b = machine.m_logic[1];
		if (b.frame == last_frame) return false;
		for (size_t i = 0; i < b.slots.size(); ++i) {
			const auto &slot = b.slots[i];
			if (slot.polys.empty() || slot.polys[0] != 0x100ede) continue;
			machine.blend_slots(a, b, 0.5);
			if (!machine.m_blend_ok[i]) continue;
			last_frame = b.frame;
			++samples;
			const auto &from = machine.m_blend_from[i];
			const auto old = std::find_if(a.slots.begin(), a.slots.end(), [](const auto &part) {
				return !part.polys.empty() && part.polys[0] == 0x100ede;
			});
			if (old != a.slots.end()) {
				for (int axis = 0; axis < 9; ++axis) assert(std::fabs(from[axis] - old->mat[axis]) < 1e-5f);
				for (int sample = 1; sample <= 3; ++sample) {
					const float fraction = float(sample) / 4;
					machine.blend_slots(a, b, fraction);
					assert(machine.m_blend_ok[i]);
					for (int axis = 0; axis < 9; ++axis)
						assert(std::fabs(machine.m_blend[i][axis] -
							(old->mat[axis] + (slot.mat[axis] - old->mat[axis]) * fraction)) < 1e-5f);
				}
			}
			if (pictures && (samples <= 3 || samples % 20 == 0)) {
				machine.set_drawing(true);
				machine.render_smooth(machine.frame_number(), false);
				const auto path = std::string(pictures) + "/game-over-" + std::to_string(b.frame) + ".png";
				assert(write_png(path.c_str(), machine.frame().data(), machine.frame_w(), machine.frame_h()));
			}
			return true;
		}
		return false;
	}

	static std::array<int, 2> boat_submissions(model1 &machine)
	{
		std::array<int, 2> counts{};
		const auto boat = [&](uint32_t owner) {
			return owner >= 0x407900 && owner < 0x410000 && machine.read32(owner + 0xa) == 0xffbf6c;
		};
		for (const auto &slot : machine.m_logic[1].slots) {
			if (boat(slot.owner)) counts[0] += int(slot.polys.size());
			for (const auto &object : slot.extra)
				if (boat(object.owner)) ++counts[1];
		}
		return counts;
	}

	static std::map<uint32_t, float> boat_separations(model1 &machine, double fraction)
	{
		std::map<uint32_t, std::vector<glm::vec3>> positions;
		const auto &a = machine.m_logic[0], &b = machine.m_logic[1];
		machine.blend_slots(a, b, fraction);
		assert(!machine.m_blend_cut);
		for (size_t i = 0; i < b.slots.size(); ++i) {
			const auto &slot = b.slots[i];
			const uint32_t owner = slot.owner;
			if (owner < 0x407900 || owner >= 0x410000 || machine.read32(owner + 0xa) != 0xffbf6c) continue;
			if (slot.polys.empty()) continue;
			const float *matrix = machine.m_blend_ok[i] ? machine.m_blend[i].data() : slot.mat;
			positions[slot.polys[0]].push_back({matrix[9], matrix[10], matrix[11]});
		}
		std::map<uint32_t, float> distances;
		for (const auto &[polygon, copies] : positions) {
			assert(copies.size() == 2);
			distances[polygon] = glm::length(copies[0] - copies[1]);
		}
		assert(distances.size() == 5);
		return distances;
	}

	// Cars the draw-distance supplement added this picture: {one-piece A8 models, AC bodies}
	static std::array<int, 2> distant_cars(model1 &machine)
	{
		std::array<int, 2> found{};
		for (const auto &list : machine.m_list_extra)
			for (const auto &[offset, objects] : list)
				for (const auto &object : objects) {
					if (object.owner < 0x400d00 || object.owner > 0x403280 || (object.owner - 0x400d00) % 0x280) continue;
					found[0] += object.polygon == machine.read32(machine.read32(object.owner + 0xa8));
					found[1] += object.polygon == machine.read32(machine.read32(object.owner + 0xac));
				}
		return found;
	}

	// The car bodies each record submits to a replay picture (the arcade's or the draw-distance supplement's)
	static std::map<uint32_t, int> car_bodies(model1 &replay, double now)
	{
		const auto select = replay.m_gameplay.replay_camera_model;
		std::map<uint32_t, int> bodies;
		replay.m_gameplay.replay_camera_model = [&](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			if (replay.m_gameplay.replay_camera_anchor_model(owner, polygon)) ++bodies[owner];
			return select(owner, texture, polygon, size);
		};
		replay.render_smooth(now, false);
		replay.m_gameplay.replay_camera_model = select;
		return bodies;
	}

	// Where the last replay picture drew a car, in the world (its body's blended matrix taken back by
	// the scenery's), and whether the draw-distance supplement drew it. False: no body or scenery.
	static bool drawn_car(model1 &replay, uint32_t owner, std::array<float, 3> &at, bool &supplement)
	{
		const auto &slots = replay.m_logic[1].slots;
		const auto body = [&](uint32_t polygon) { return replay.m_gameplay.replay_camera_anchor_model(owner, polygon); };
		supplement = std::none_of(slots.begin(), slots.end(), [&](const auto &part) {
			return part.owner == owner && std::any_of(part.polys.begin(), part.polys.end(), body);
		});
		const int saved = replay.m_replay_slot;
		replay.m_replaying = true;
		std::array<float, 12> anchor, scenery;
		const bool found = replay.replay_camera_anchor(owner, anchor, true);
		bool parent = false;
		for (size_t i = 0; i < slots.size() && !parent; ++i) {
			if (slots[i].owner != 1 || slots[i].screen_space ||
				std::none_of(slots[i].extra.begin(), slots[i].extra.end(), [](const auto &object) { return object.key && object.transform; })) continue;
			replay.m_replay_slot = int(i);
			if (!replay.smooth_matrix(0, scenery.data())) std::copy_n(slots[i].mat, 12, scenery.begin());
			parent = true;
		}
		replay.m_replaying = false;
		replay.m_replay_slot = saved;
		replay.m_shade_from = replay.m_shade_to = replay.m_shade_light = nullptr;
		if (!found || !parent) return false;
		const glm::mat3 turn(scenery[0], scenery[1], scenery[2], scenery[3], scenery[4], scenery[5], scenery[6], scenery[7], scenery[8]);
		const glm::vec3 world = glm::inverse(turn) * (glm::vec3(anchor[9], anchor[10], anchor[11]) - glm::vec3(scenery[9], scenery[10], scenery[11]));
		at = { world.x, world.y, world.z };
		return true;
	}

	static std::array<float, 2> native_sky_scroll(model1 &machine)
	{
		const bool replaying = machine.m_replaying;
		machine.m_replaying = true;
		float dx = 0, dy = 0;
		machine.smooth_sky_shift(dx, dy);
		machine.m_replaying = replaying;
		return {float(machine.m_tiles.tile_r(0x5002) & 0x1ff) - dx,
			float(machine.m_tiles.tile_r(0x5006) & 0x3ff) + dy};
	}

	static void check_replay_overlay_visibility(model1 &machine)
	{
		bitmap_rgb32 image;
		uint64_t key = ~0ull, generation = 0;
		assert(machine.replay_overlay_visible());
		assert(machine.replay_overlay_image(image, key, generation));
		machine.set_replay_overlay_visible(false);
		assert(!machine.replay_overlay_image(image, key, generation));
		machine.set_replay_overlay_visible(true);
		assert(machine.replay_overlay_image(image, key, generation));
	}

	static void check_hidden_replay_hud(model1 &machine)
	{
		model1::gpu_parts parts;
		machine.m_parts = &parts;
		if (machine.smooth()) machine.render_smooth(double(machine.frame_number()) - 1);
		else machine.redraw();
		machine.m_parts = nullptr;
		assert(!machine.replay_recorded_hud_visible());
		assert(std::none_of(parts.ops.begin(), parts.ops.end(), [](const auto &op) {
			return op.tex == model1::TEX_MID || op.tex == model1::TEX_TOP || op.tex == model1::TEX_OVERLAY;
		}));
	}

	static void check_replay_sky(model1 &machine, bool enabled = true)
	{
		model1::gpu_parts parts;
		machine.m_parts = &parts;
		if (machine.smooth()) machine.render_smooth(double(machine.frame_number()) - 1);
		else machine.redraw();
		machine.m_parts = nullptr;
		const bool recorded_hud = machine.replay_recorded_hud_visible();
		const bool overlay = machine.replay_overlay_visible() && !recorded_hud &&
			!game::vr::replay_caption_tiles(machine).empty();
		if (recorded_hud) {
			assert(std::any_of(parts.ops.begin(), parts.ops.end(),
				[](const auto &op) { return op.tex == model1::TEX_MID; }));
			assert(std::any_of(parts.ops.begin(), parts.ops.end(),
				[](const auto &op) { return op.tex == model1::TEX_TOP; }));
		} else {
			assert(std::none_of(parts.ops.begin(), parts.ops.end(), [overlay](const auto &op) {
				return op.tex == model1::TEX_MID || (op.tex == model1::TEX_TOP && !overlay) || op.tex == model1::TEX_OVERLAY;
			}));
			assert(!overlay || std::count_if(parts.ops.begin(), parts.ops.end(),
				[](const auto &op) { return op.tex == model1::TEX_TOP; }) == 1);
			assert(!machine.m_above_hud_seen);
		}
		if (!enabled) {
			assert(!machine.replay_camera_available());
			assert(std::none_of(parts.ops.begin(), parts.ops.end(),
				[](const auto &op) { return op.tex == model1::TEX_SKY; }));
			return;
		}

		assert(machine.replay_camera_available());
		assert(machine.m_sky_now && machine.m_replay_camera_sky_scroll);
		const auto &scroll = *machine.m_replay_camera_sky_scroll;
		const bool stretch = machine.sky_stretched();
		const float out_w = float(machine.m_tile_tmp.width() * machine.m_scale);
		// output columns per panorama column: stretched as play stretches its 4:3 tile sky
		const float k = stretch ? out_w / float(model1::SCREEN_W * machine.m_scale) : 1.0f;
		assert(stretch == (machine.m_ext > 0 && machine.m_wide_frame));
		int copies = 0;
		for (const auto &op : parts.ops) {
			if (op.tex != model1::TEX_SKY) continue;
			assert(std::fabs(op.dw - op.sw * k) <= 0.01f);
			float x = (op.sx - op.dx / k) / machine.m_scale + (stretch ? 0 : machine.m_ext) + scroll[0];
			x -= 2048 * std::round(x / 2048);
			float y = (op.sy - op.dy) / machine.m_scale + machine.m_video->sky_first_row * 8 - scroll[1];
			y -= 1024 * std::round(y / 1024);
			assert(std::fabs(x) <= 1.001f / machine.m_scale);
			assert(std::fabs(y) <= 1.001f / machine.m_scale);
			++copies;
		}
		assert(copies > 0 || machine.replay_camera_override()->view >= 4);
	}

	static std::array<float, 2> rival_cockpit_motion(model1 &machine)
	{
		const uint32_t owner = machine.replay_camera_override()->owner;
		assert(owner && machine.replay_camera_override()->cockpit);
		assert(machine.read32(owner + 0x10d) == 0);
		const auto parts = machine.m_gameplay.replay_camera_parts(owner, machine.read32(machine.read32(owner + 0x18)));
		assert(parts.size() >= 9 && parts.front().polygon == machine.read32(0x2e0740));
		for (uint32_t descriptor : {0x2e0780u, 0x2e0790u, 0x2e07b0u})
			assert(std::count_if(parts.begin(), parts.end(), [&](const auto &part) {
				return part.polygon == machine.read32(descriptor);
			}) == 1);
		const auto &wheel = *parts.front().transform;
		assert((*parts[2].transform)[0] == wheel[0] && (*parts[2].transform)[1] == wheel[1]);
		assert((*parts[4].transform)[0] == wheel[0] && (*parts[4].transform)[1] == wheel[1]);
		return {wheel[1], (*parts[8].transform)[0]};
	}

	static void check_followed_car(model1 &machine)
	{
		const auto select = machine.m_gameplay.replay_camera_model;
		const uint32_t followed = machine.replay_camera_override()->owner;
		int bodies = 0;
		machine.m_gameplay.replay_camera_model = [&](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			if (owner == followed && machine.m_gameplay.replay_camera_anchor_model(owner, polygon)) ++bodies;
			return select(owner, texture, polygon, size);
		};
		if (machine.smooth()) machine.render_smooth(double(machine.frame_number()) - 1);
		else machine.redraw();
		machine.m_gameplay.replay_camera_model = select;
		assert(bodies == 1 && machine.replay_camera_available());
	}

	static bool check_followed_interpolation(model1 &machine, const char *pictures)
	{
		const auto &a = machine.m_logic[0], &b = machine.m_logic[1];
		if (!a.has_camera || !b.has_camera || a.still || b.still || b.frame <= a.frame) return false;
		machine.blend_slots(a, b, 0.5);
		if (machine.m_blend_cut) return false;
		const uint32_t owner = machine.replay_camera_override()->owner;
		for (size_t i = 0; i < b.slots.size(); ++i)
			for (size_t n = 0; n < b.slots[i].extra.size(); ++n) {
				const auto &object = b.slots[i].extra[n];
				if (object.owner != owner || !object.transform) continue;
				const game::render_object *previous = nullptr;
				for (const auto &slot : a.slots)
					for (const auto &old : slot.extra)
						if (old.owner == owner && old.transform && old.key == object.key) previous = &old;
				if (!previous) continue;
				const auto &from = *previous->transform, &to = *object.transform;
				float motion = 0, turn = 0;
				for (int k = 9; k < 12; ++k) motion = std::max(motion, std::fabs(to[k] - from[k]));
				for (int k = 0; k < 9; ++k) turn = std::max(turn, std::fabs(to[k] - from[k]));
				if (motion < 0.01f || turn > 0.05f) continue;
				for (int sample = 0; sample < 3; ++sample) {
					const float alpha = float(sample + 1) / 4;
					const double now = a.frame + std::max(b.frame - a.frame, 2) + alpha * (b.frame - a.frame);
					machine.render_smooth(now);
					assert(machine.replay_camera_available() && std::fabs(machine.m_last_alpha - alpha) < 0.001f);
					assert(i < machine.m_extra_pair.size() && n < machine.m_extra_pair[i].size());
					assert(machine.m_extra_pair[i][n] >= 0);
					const auto &paired = (*machine.m_extra_from[i])[machine.m_extra_pair[i][n]];
					assert(paired.owner == owner);
					const bool replaying = machine.m_replaying;
					const int slot = machine.m_replay_slot;
					machine.m_replaying = true;
					machine.m_replay_slot = int(i);
					std::array<float, 12> blended;
					machine.smooth_extra(n, to, blended.data());
					machine.m_replaying = replaying;
					machine.m_replay_slot = slot;
					for (int k = 9; k < 12; ++k)
						assert(std::fabs(blended[k] - (from[k] + alpha * (to[k] - from[k]))) < 0.001f);
					if (pictures) {
						const auto path = std::string(pictures) + "/replay-rival-interpolation-" +
							std::to_string(sample) + ".png";
						assert(write_png(path.c_str(), machine.frame().data(), machine.frame_w(), machine.frame_h()));
					}
				}
				return true;
			}
		return false;
	}

	static bool has_reverse_pair(model1 &machine)
	{
		const auto &p = machine.m_logic_prev, &a = machine.m_logic[0], &b = machine.m_logic[1];
		if (!p.has_camera || !a.has_camera || !b.has_camera || p.still || a.still || b.still ||
			p.frame >= a.frame || a.frame >= b.frame) return false;
		machine.blend_slots(p, a, 0.5);
		if (machine.m_blend_cut) return false;
		machine.blend_slots(a, b, 0.5);
		return !machine.m_blend_cut;
	}

	static std::array<float, 19> replay_motion(model1 &machine, double now)
	{
		const std::array<int, 3> frames{machine.m_logic_prev.frame, machine.m_logic[0].frame, machine.m_logic[1].frame};
		machine.render_smooth(now, false);
		assert((frames == std::array<int, 3>{machine.m_logic_prev.frame, machine.m_logic[0].frame, machine.m_logic[1].frame}));
		assert(machine.replay_camera_available() && machine.m_replay_camera_sky_scroll);
		std::array<float, 19> result{};
		std::copy(machine.m_replay_camera_matrix.begin(), machine.m_replay_camera_matrix.end(), result.begin());
		std::copy_n(machine.m_pic_place, 3, result.begin() + 12);
		std::copy_n(machine.m_replay_camera_sky_scroll->begin(), 2, result.begin() + 15);
		if (machine.m_replay_camera_zoom)
			std::copy_n(machine.m_replay_camera_zoom->begin(), 2, result.begin() + 17);
		return result;
	}

	struct replay_geometry
	{
		std::array<float, 12> camera;
		std::optional<std::array<float, 2>> sky;
		std::optional<std::array<float, 2>> zoom;
		std::vector<std::array<uint32_t, 16>> models;
		bool operator==(const replay_geometry &) const = default;
	};

	static replay_geometry capture_replay_geometry(model1 &machine, double now)
	{
		replay_geometry result;
		const auto object_model = machine.m_gameplay.object_model;
		machine.m_gameplay.object_model = [&](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			if (object_model) object_model(owner, texture, polygon, size);
			if (machine.m_replay_camera_zoom) {
				assert(std::fabs(machine.m_view->zoomx - (*machine.m_replay_camera_zoom)[0] * 4) < 0.003f);
				assert(std::fabs(machine.m_view->zoomy - (*machine.m_replay_camera_zoom)[1] * 4) < 0.003f);
			}
			std::array<uint32_t, 16> object{owner, texture, polygon, size};
			for (int i = 0; i < 12; ++i)
				object[4 + i] = std::bit_cast<uint32_t>(machine.m_view->translation[i]);
			result.models.push_back(object);
		};
		if (machine.smooth()) machine.render_smooth(now, false);
		else machine.redraw();
		machine.m_gameplay.object_model = object_model;
		assert(machine.replay_camera_available() && !result.models.empty());
		result.camera = machine.m_replay_camera_matrix;
		if (machine.smooth() && machine.m_replay_world_turn && machine.m_replay_camera->native_view) {
			const auto &m = result.camera;
			const glm::mat3 turn(m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]);
			const glm::mat3 metric = glm::transpose(turn) * turn;
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r)
					assert(std::fabs(metric[c][r] - (c == r ? 1.0f : 0.0f)) < 1e-4f);
		}
		result.sky = machine.m_replay_camera_sky_scroll;
		result.zoom = machine.m_replay_camera_zoom;
		return result;
	}

	struct shadow_light_sample
	{
		uint32_t polygon;
		glm::vec3 local_light;
		bool cut;
	};

	static shadow_light_sample capture_replay_shadow_light(model1 &machine, double now)
	{
		std::optional<shadow_light_sample> result;
		const auto object_model = machine.m_gameplay.object_model;
		machine.m_gameplay.object_model = [&](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			if (object_model) object_model(owner, texture, polygon, size);
			if (result || owner != 1 || !machine.m_replay_camera_active) return;
			const auto &slot = machine.m_logic[machine.m_replay_older ? 0 : 1].slots[machine.m_replay_slot];
			if (slot.screen_space) return;
			const auto &view = *machine.m_view;
			const auto &m = machine.m_replay_camera_matrix;
			const glm::mat3 turn(m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]);
			const glm::mat3 viewport(view.ayyc, 0, view.ayys, 0, 1, 0, -view.ayys, 0, view.ayyc);
			const auto *t = view.translation;
			const glm::mat3 model(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8]);
			const glm::vec3 local = glm::inverse(viewport * turn * model) * machine.rt_light(machine.m_view.get());
			result = shadow_light_sample{polygon, glm::normalize(local), machine.m_blend_cut};
		};
		machine.render_smooth(now, false);
		machine.m_gameplay.object_model = object_model;
		assert(result);
		return *result;
	}

	static void same_camera_rigs(const std::vector<game::replay_camera_rig> &a,
		const std::vector<game::replay_camera_rig> &b)
	{
		assert(a.size() == b.size());
		for (size_t i = 0; i < a.size(); ++i) {
			assert(a[i].owner == b[i].owner && a[i].views == b[i].views && a[i].eye_turns == b[i].eye_turns);
			assert(a[i].sky_scroll == b[i].sky_scroll && a[i].zoom == b[i].zoom && a[i].cut == b[i].cut);
			assert(a[i].anchor == b[i].anchor && a[i].texture == b[i].texture && a[i].polygon == b[i].polygon);
		}
	}

	static void check_camera_inputs(model1 &machine, const model1 &live)
	{
		std::shared_ptr<const model1::render_scene> saved;
		size_t bytes = 0;
		assert(machine.capture_render_scene(saved, bytes).empty());
		assert(!machine.m_logic[1].replay_camera_inputs.empty());
		const std::array expected_history{
			machine.m_logic[0].replay_camera_rigs, machine.m_logic[1].replay_camera_rigs,
			machine.m_logic_prev.replay_camera_rigs, machine.m_list_replay_camera_rigs[0],
			machine.m_list_replay_camera_rigs[1]};
		const uint32_t car = machine.read32(0x501320);
		const auto inputs = machine.m_gameplay.capture_replay_camera_inputs();
		const auto expected = machine.m_gameplay.replay_camera_rigs();
		assert(!expected.empty());
		std::vector<uint8_t> encoded;
		replay_fields::writer writer(encoded);
		writer(inputs, expected_history);
		assert(writer.valid);
		std::vector<uint8_t> decoded_inputs;
		std::remove_cv_t<decltype(expected_history)> decoded_history{};
		replay_fields::reader reader(encoded);
		reader(decoded_inputs, decoded_history);
		assert(reader.finished() && decoded_inputs == inputs);
		for (size_t i = 0; i < expected_history.size(); ++i)
			same_camera_rigs(expected_history[i], decoded_history[i]);
		std::vector<uint8_t> fields;
		assert(machine.encode_replay_fields(fields).empty());
		auto unsupported_fields = fields;
		unsupported_fields[0] = 0xff;
		assert(machine.decode_replay_fields(unsupported_fields) == "unsupported replay scene field version");
		auto invalid_fields = fields;
		invalid_fields[12] ^= 1;
		assert(!machine.decode_replay_fields(invalid_fields).empty());
		assert(machine.load_render_scene(*saved).empty());
		invalid_fields.assign(fields.begin(), fields.end() - 1);
		assert(!machine.decode_replay_fields(invalid_fields).empty());
		assert(machine.load_render_scene(*saved).empty());
		assert(machine.decode_replay_fields(fields).empty());
		std::vector<uint8_t> roundtrip;
		assert(machine.encode_replay_fields(roundtrip).empty() && roundtrip == fields);
		assert(machine.load_render_scene(*saved).empty());
		{
			const auto nvram = machine.m_ram_a, workram = machine.m_ram_b;
			const uint32_t polygon = machine.m_poly_ram[0x5ff];
			const uint16_t texture = machine.m_tgp_ram[0x9ff];
			const uint16_t character = machine.m_tiles.char_r(0x5ff);
			machine.m_ram_a[0] ^= 0x5a;
			machine.m_ram_b[0x1000] ^= 0xa5;
			machine.m_poly_ram[0x5ff] ^= 0x12345678;
			machine.m_tgp_ram[0x9ff] ^= 0xabcd;
			machine.m_tiles.char_w(0x5ff, character ^ 0x34ab, 0xffff);
			++machine.m_frame;
			auto changed = saved;
			assert(machine.capture_render_scene(changed, bytes).empty());
			std::vector<uint8_t> changed_fields;
			assert(machine.encode_replay_fields(changed_fields).empty());

			replay_blocks::builder builder;
			size_t first, second, repeated;
			assert(machine.encode_replay_scene(*saved, builder, first).empty());
			assert(machine.encode_replay_scene(*changed, builder, second).empty());
			const size_t blocks = builder.data().blocks.size();
			assert(machine.encode_replay_scene(*saved, builder, repeated).empty());
			assert(builder.data().blocks.size() == blocks &&
				builder.data().records[first] == builder.data().records[repeated]);
			std::vector<uint8_t> file;
			assert(replay_blocks::encode(builder.data(), file).empty());
			replay_blocks::archive portable;
			assert(replay_blocks::decode(file, portable).empty());
			std::shared_ptr<const model1::render_scene> decoded;
			auto wrong_game = portable;
			size_t cursor = 32;
			uint32_t title_table, title_page;
			assert(replay_blocks::detail::get32(wrong_game.blocks[wrong_game.records[first][0]], cursor, title_table));
			cursor = 0;
			assert(replay_blocks::detail::get32(wrong_game.blocks[title_table], cursor, title_page));
			replay_blocks::builder title_blocks;
			replay_pages::encoder title_encoder(title_blocks);
			const std::array<uint8_t, 2> wrong_title{'v', 'f'};
			uint32_t wrong_title_page;
			assert(title_encoder.add_page(0, 0, wrong_title, wrong_title_page).empty());
			wrong_game.blocks[title_page] = title_blocks.data().blocks[wrong_title_page];
			assert(machine.decode_replay_scene(wrong_game, first, decoded, bytes) == "replay scene game differs");
			assert(!decoded);
			for (const size_t index : {second, first, second}) {
				assert(machine.decode_replay_scene(portable, index, decoded, bytes).empty());
				assert(machine.load_render_scene(*decoded).empty());
				auto expected_nvram = nvram, expected_workram = workram;
				if (index == second) {
					expected_nvram[0] ^= 0x5a;
					expected_workram[0x1000] ^= 0xa5;
				}
				assert(machine.m_ram_a == expected_nvram && machine.m_ram_b == expected_workram);
				assert(machine.m_poly_ram[0x5ff] == (polygon ^ (index == second ? 0x12345678 : 0)));
				assert(machine.m_tgp_ram[0x9ff] == (texture ^ (index == second ? 0xabcd : 0)));
				assert(machine.m_tiles.char_r(0x5ff) == (character ^ (index == second ? 0x34ab : 0)));
				assert(machine.encode_replay_fields(roundtrip).empty());
				assert(roundtrip == (index == second ? changed_fields : fields));
			}
			replay_blocks::builder shared_builder;
			auto exporter = machine.make_shared_scene_encoder(shared_builder);
			size_t shared_first, shared_second;
			assert(machine.encode_shared_scene(*saved, *exporter, shared_first).empty());
			assert(machine.encode_shared_scene(*changed, *exporter, shared_second).empty());
			auto importer = machine.make_shared_scene_decoder(shared_builder.data());
			for (const size_t index : {shared_second, shared_first, shared_second}) {
				assert(machine.decode_shared_scene(*importer, index, decoded, bytes).empty());
				assert(machine.load_render_scene(*decoded).empty());
				auto expected_nvram = nvram, expected_workram = workram;
				if (index == shared_second) {
					expected_nvram[0] ^= 0x5a;
					expected_workram[0x1000] ^= 0xa5;
				}
				assert(machine.m_ram_a == expected_nvram && machine.m_ram_b == expected_workram);
				assert(machine.m_poly_ram[0x5ff] == (polygon ^ (index == shared_second ? 0x12345678 : 0)));
				assert(machine.m_tgp_ram[0x9ff] == (texture ^ (index == shared_second ? 0xabcd : 0)));
				assert(machine.m_tiles.char_r(0x5ff) == (character ^ (index == shared_second ? 0x34ab : 0)));
				assert(machine.encode_replay_fields(roundtrip).empty());
				assert(roundtrip == (index == shared_second ? changed_fields : fields));
			}
			importer.reset();
			assert(machine.load_render_scene(*decoded).empty());
			replay_blocks::builder resaved;
			auto reexporter = machine.make_shared_scene_encoder(resaved);
			size_t resaved_record;
			assert(machine.encode_shared_scene(*decoded, *reexporter, resaved_record).empty());
			auto reimporter = machine.make_shared_scene_decoder(resaved.data());
			std::shared_ptr<const model1::render_scene> resaved_scene;
			assert(machine.decode_shared_scene(*reimporter, resaved_record, resaved_scene, bytes).empty());
			assert(machine.load_render_scene(*resaved_scene).empty());
			assert(machine.encode_replay_fields(roundtrip).empty() && roundtrip == changed_fields);

			size_t offset = 8;
			uint32_t packet_record, table_index, page_index;
			const auto &archive = shared_builder.data();
			assert(replay_blocks::detail::get32(archive.blocks[archive.records[shared_first][0]],
				offset, packet_record));
			offset = 32;
			assert(replay_blocks::detail::get32(archive.blocks[archive.records[packet_record][0]],
				offset, table_index));
			offset = 0;
			assert(replay_blocks::detail::get32(archive.blocks[table_index], offset, page_index));
			for (bool invalid_base : {false, true}) {
				auto corrupt = archive;
				auto &page = corrupt.blocks[page_index];
				if (invalid_base) {
					for (size_t i = 0; i < 4; ++i) page[i] = uint8_t(page_index >> (8 * i));
				} else page.push_back(0);
				auto bad_importer = machine.make_shared_scene_decoder(corrupt);
				auto unchanged = decoded;
				assert(!machine.decode_shared_scene(*bad_importer, shared_first, unchanged, bytes).empty());
				assert(unchanged == decoded);
			}
			assert(machine.load_render_scene(*saved).empty());
		}
		for (int b = 0; b < 2; ++b) {
			same_camera_rigs(live.m_list_replay_camera_rigs[b], machine.m_list_replay_camera_rigs[b]);
			same_camera_rigs(live.m_logic[b].replay_camera_rigs, machine.m_logic[b].replay_camera_rigs);
		}
		same_camera_rigs(live.m_logic_prev.replay_camera_rigs, machine.m_logic_prev.replay_camera_rigs);
		machine.write32(car + 0x1e, 0);
		machine.write8(0x501934, (machine.read8(0x501934) + 1) % 3);
		const auto restored = machine.m_gameplay.replay_camera_rigs_from_inputs(inputs);
		assert(restored);
		same_camera_rigs(expected, *restored);
		auto invalid_inputs = inputs;
		invalid_inputs.pop_back();
		assert(!machine.m_gameplay.replay_camera_rigs_from_inputs(invalid_inputs));
		assert(machine.load_render_scene(*saved).empty());
		const std::array actual_history{
			machine.m_logic[0].replay_camera_rigs, machine.m_logic[1].replay_camera_rigs,
			machine.m_logic_prev.replay_camera_rigs, machine.m_list_replay_camera_rigs[0],
			machine.m_list_replay_camera_rigs[1]};
		for (size_t i = 0; i < expected_history.size(); ++i) same_camera_rigs(expected_history[i], actual_history[i]);
	}

	static void check_broadcast_rigs(model1 &machine)
	{
		std::shared_ptr<const model1::render_scene> saved;
		size_t bytes = 0;
		assert(machine.capture_render_scene(saved, bytes).empty());
		const uint32_t car = machine.read32(0x501320);
		for (uint32_t offset : {0x2au, 0x2cu, 0x2eu, 0x4cu, 0x4eu, 0x50u, 0x6eu})
			machine.write16(car + offset, 0);
		machine.write8(car + 0x6c, 0);
		machine.write32(car + 0x52, 0);
		auto number = [&](uint32_t at) { return std::bit_cast<float>(machine.read32(at)); };
		for (int course = 0; course < 3; ++course) {
			machine.write8(0x501934, course);
			const uint32_t table = machine.read32(0xfd59ad + course * 4);
			for (int camera = 0; camera < machine.read8(table); ++camera) {
				const uint32_t entry = table + 1 + camera * 16;
				const std::array<float, 3> eye{number(entry), number(entry + 4), number(entry + 8)};
				for (int axis = 0; axis < 3; ++axis)
					machine.write32(car + 0x1e + axis * 4,
						std::bit_cast<uint32_t>(eye[axis] + (axis == 1 ? -5.0f : axis == 2 ? 20.0f : 0.0f)));
				machine.write16(car + 0xa6, machine.read16(entry + 12));
				const auto rigs = machine.m_gameplay.replay_camera_rigs();
				const auto rig = std::find_if(rigs.begin(), rigs.end(), [&](const auto &r) { return r.owner == car; });
				assert(rig != rigs.end() && rig->cut[5] == entry);
				static const std::array<std::array<const char *, 7>, 3> captions{ {
					{ "BAY BRIDGE", "TUNNEL", "BACK STRAIGHT", "COW EYES", "2ND BRANCH", "BEACH SIDE", "UNDERPASS" },
					{ "HOME STRAIGHT", "S CURVE", "ACROPOLIS", "24 R", "HAIR PIN", "CASTLE", "CANYON" },
					{ "HOME STRAIGHT", "1ST CORNER", "BRIDGE", "BANK", "LAST CORNER" },
				} };
				assert(game::vr::broadcast_caption(machine, rig->cut[5]) == captions[course][camera]);
				assert(game::vr::broadcast_caption(machine, 0) == "HELICOPTER");
				const auto &matrix = rig->views[5];
				for (int axis = 0; axis < 3; ++axis) {
					float recovered = number(car + 0x1e + axis * 4);
					for (int row = 0; row < 3; ++row)
						recovered -= matrix[axis * 3 + row] * matrix[9 + row];
					const float expected_eye = eye[axis] + (axis == 1 ? std::hypot(5.0f, 20.0f) / 30 : 0);
					assert(std::fabs(recovered - expected_eye) < 0.001f);
				}
				const float expected_zoom = 70 * 0.09f * std::hypot(5.0f, 20.0f);
				assert(std::fabs(rig->zoom[5][1] - expected_zoom) < 0.001f);
				const auto &helicopter = rig->views[4];
				assert(std::fabs(helicopter[9]) < 0.001f && std::fabs(helicopter[10]) < 0.001f);
				assert(std::fabs(helicopter[11] - 32) < 0.001f && helicopter[5] == -1);
				machine.write16(car + 0x2c, 0x4000);
				const auto turning = machine.m_gameplay.replay_camera_rigs();
				const auto heading = std::find_if(turning.begin(), turning.end(), [&](const auto &r) { return r.owner == car; });
				assert(heading != turning.end() && heading->views[4][1] == -1 && heading->views[4][6] == 1);
				assert(heading->sky_scroll[4][0] == 512 && heading->sky_scroll[4][1] > 250);
				machine.write16(car + 0x2c, 0);
				machine.write16(car + 0xa6, machine.read16(entry + 14));
				const auto endpoint = machine.m_gameplay.replay_camera_rigs();
				const auto last = std::find_if(endpoint.begin(), endpoint.end(), [&](const auto &r) { return r.owner == car; });
				assert(last != endpoint.end() && last->cut[5] == entry);
				if (camera == 0)
					for (float distance : {0.0f, 1000.0f}) {
						for (int axis = 0; axis < 3; ++axis)
							machine.write32(car + 0x1e + axis * 4,
								std::bit_cast<uint32_t>(eye[axis] + (axis == 2 ? distance : 0)));
						const auto clamped = machine.m_gameplay.replay_camera_rigs();
						const auto limit = std::find_if(clamped.begin(), clamped.end(), [&](const auto &r) { return r.owner == car; });
						assert(limit != clamped.end() && limit->cut[5] == entry);
						assert(std::fabs(limit->zoom[5][1] - (distance == 0 ? 7.0f : 1400.0f)) < 0.001f);
						const auto &pose = limit->views[5];
						float recovered_y = number(car + 0x22);
						for (int row = 0; row < 3; ++row) recovered_y -= pose[3 + row] * pose[9 + row];
						assert(std::fabs(recovered_y - eye[1] - (distance == 0 ? 0.0f : 5.0f)) < 0.001f);
					}
				machine.write16(car + 0xa6, 0xffff);
				const auto outside = machine.m_gameplay.replay_camera_rigs();
				const auto fallback = std::find_if(outside.begin(), outside.end(), [&](const auto &r) { return r.owner == car; });
				assert(fallback != outside.end() && fallback->cut[5] == 0);
				assert(fallback->views[4] == fallback->views[5] && fallback->zoom[4] == fallback->zoom[5]);
			}
		}
		assert(machine.load_render_scene(*saved).empty());
	}

	static void remove_replay_rigs(model1 &machine, uint32_t owner, bool older_only = false)
	{
		auto remove = [&](auto &rigs) {
			rigs.erase(std::remove_if(rigs.begin(), rigs.end(),
				[&](const auto &rig) { return rig.owner == owner; }), rigs.end());
		};
		remove(machine.m_logic[0].replay_camera_rigs);
		machine.m_logic[0].replay_camera_inputs.clear();
		if (older_only) return;
		remove(machine.m_logic[1].replay_camera_rigs);
		machine.m_logic[1].replay_camera_inputs.clear();
		remove(machine.m_logic_prev.replay_camera_rigs);
		machine.m_logic_prev.replay_camera_inputs.clear();
		for (int b = 0; b < 2; ++b) {
			remove(machine.m_list_replay_camera_rigs[b]);
			machine.m_list_replay_camera_inputs[b].clear();
		}
	}

	static void check_player_wheels(model1 &machine)
	{
		const uint32_t owner = machine.read32(0x501320);
		std::array<uint32_t, 4> wheels{};
		constexpr uint32_t descriptors[]{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};
		for (size_t i = 0; i < wheels.size(); ++i) wheels[i] = machine.read32(descriptors[i]);
		std::array<bool, 4> seen{};
		const auto select = machine.m_gameplay.replay_camera_model;
		machine.m_gameplay.replay_camera_model = [&](uint32_t car, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			const auto wheel = std::find(wheels.begin(), wheels.end(), polygon);
			const bool retained = select(car, texture, polygon, size);
			if (car == owner && wheel != wheels.end()) {
				assert(retained);
				seen[size_t(wheel - wheels.begin())] = true;
			}
			return retained;
		};
		if (machine.smooth()) machine.render_smooth(double(machine.frame_number()) - 1);
		else machine.redraw();
		machine.m_gameplay.replay_camera_model = select;
		assert(std::all_of(seen.begin(), seen.end(), [](bool wheel) { return wheel; }));
	}

	static void check_rival_wheels(model1 &machine, uint32_t owner, double now, bool player_model)
	{
		constexpr uint32_t descriptors[]{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};
		std::array<uint32_t, 4> wheels{};
		std::array<uint32_t, 8> arcade{};
		for (size_t i = 0; i < wheels.size(); ++i) wheels[i] = machine.read32(descriptors[i]);
		for (size_t i = 0; i < arcade.size(); ++i)
			arcade[i] = machine.read32(machine.read32(0xff13b9 + uint32_t(i) * 4));
		std::array<int, 4> seen{};
		int groups = 0;
		std::map<uint32_t, int> other_groups;
		std::map<uint32_t, std::array<int, 4>> other_wheels;
		const auto object_model = machine.m_gameplay.object_model;
		machine.m_gameplay.object_model = [&](uint32_t car, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			const bool arcade_group = std::find(arcade.begin(), arcade.end(), polygon) != arcade.end();
			if (car == owner) {
				const auto wheel = std::find(wheels.begin(), wheels.end(), polygon);
				if (wheel != wheels.end()) ++seen[size_t(wheel - wheels.begin())];
				groups += arcade_group;
			} else {
				if (arcade_group) ++other_groups[car];
				const auto wheel = std::find(wheels.begin(), wheels.end(), polygon);
				if (wheel != wheels.end()) ++other_wheels[car][size_t(wheel - wheels.begin())];
			}
			object_model(car, texture, polygon, size);
		};
		machine.render_smooth(now, false);
		machine.m_gameplay.object_model = object_model;
		if (groups != (player_model ? 0 : 1))
			fprintf(stderr, "VR replay rival %06x: %d arcade wheel groups with player model %d\n",
				owner, groups, player_model);
		assert(groups == (player_model ? 0 : 1));
		assert(std::all_of(seen.begin(), seen.end(), [&](int count) { return count == (player_model ? 1 : 0); }));
		for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280) {
			if (car != owner && car != machine.read32(0x501320) && (machine.read32(car) & 0x80000000)) {
				if (player_model) {
					assert(other_groups[car] == 0);
					for (int count : other_wheels[car]) assert(count == 1);
				} else assert(other_groups[car] == 1);
			}
		}
	}

	static int check_all_rival_wheels(model1 &machine, bool player_model, bool require_human = false)
	{
		const uint32_t player = machine.read32(0x501320);
		std::array<uint32_t, 4> wheels{};
		std::array<uint32_t, 8> groups{};
		constexpr uint32_t descriptors[]{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};
		for (size_t i = 0; i < wheels.size(); ++i) wheels[i] = machine.read32(descriptors[i]);
		for (size_t i = 0; i < groups.size(); ++i)
			groups[i] = machine.read32(machine.read32(0xff13b9 + uint32_t(i) * 4));
		struct counts { int bodies = 0, far_bodies = 0, groups = 0; std::array<int, 4> wheels{}; };
		std::map<uint32_t, counts> cars;
		const auto object_model = machine.m_gameplay.object_model;
		machine.m_gameplay.object_model = [&](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			if (owner >= 0x400d00 && owner <= 0x403280 && (owner - 0x400d00) % 0x280 == 0 && owner != player) {
				auto &car = cars[owner];
				if (machine.m_gameplay.replay_camera_anchor_model(owner, polygon)) {
					++car.bodies;
					if (polygon == machine.read32(machine.read32(owner + 0xa8))) ++car.far_bodies;
				}
				if (std::find(groups.begin(), groups.end(), polygon) != groups.end()) ++car.groups;
				if (const auto wheel = std::find(wheels.begin(), wheels.end(), polygon); wheel != wheels.end())
					++car.wheels[size_t(wheel - wheels.begin())];
			}
			object_model(owner, texture, polygon, size);
		};
		if (machine.smooth()) machine.render_smooth(double(machine.frame_number()) - 0.25);
		else machine.redraw();
		machine.m_gameplay.object_model = object_model;
		int bodies = 0, far_bodies = 0, arcade_groups = 0, human_bodies = 0;
		for (const auto &[owner, car] : cars) {
			bodies += car.bodies;
			far_bodies += car.far_bodies;
			arcade_groups += car.groups;
			const unsigned driver = machine.read8(owner + 4);
			if (driver < 8 && (machine.read8(0x40d833) & (1u << driver))) human_bodies += car.bodies;
			if (!player_model && car.groups) assert(car.bodies > 0);
			if (!car.bodies) continue;
			if (player_model) {
				if (car.groups || std::any_of(car.wheels.begin(), car.wheels.end(), [&](int n) { return n != car.bodies; }))
					fprintf(stderr, "VR rival %06x: %d bodies, %d groups, wheels %d/%d/%d/%d\n",
						owner, car.bodies, car.groups, car.wheels[0], car.wheels[1], car.wheels[2], car.wheels[3]);
				assert(car.groups == 0);
				for (int count : car.wheels) assert(count == car.bodies);
			} else for (int count : car.wheels) assert(count == 0);
		}
		if (!bodies)
			fprintf(stderr, "VR rivals: no bodies (player %06x, %zu rival owners, frame %llu, smooth %d)\n",
				player, cars.size(), (unsigned long long)machine.frame_number(), machine.smooth());
		assert(bodies > 0);
		if (!player_model) assert(arcade_groups > 0);
		if (require_human) assert(human_bodies > 0);
		return far_bodies;
	}

	static void check_native_camera(model1 &machine, int view)
	{
		const uint32_t owner = machine.read32(0x501320);
		assert(machine.read8(0x501d02) == view);
		int bodies = 0;
		for (const auto &slot : machine.m_logic[1].slots) {
			if (slot.owner != owner) continue;
			if (std::none_of(slot.polys.begin(), slot.polys.end(), [&](uint32_t polygon) {
				return machine.m_gameplay.replay_camera_anchor_model(owner, polygon);
			})) continue;
			const auto &rigs = machine.m_logic[1].replay_camera_rigs;
			const auto rig = std::find_if(rigs.begin(), rigs.end(), [&](const auto &r) { return r.owner == owner; });
			assert(rig != rigs.end());
			const auto &native = rig->views[view];
			const auto &sky = rig->sky_scroll[view];
			float sky_x = sky[0] - machine.read16(0x501a2c) / 32.0f;
			sky_x -= 2048 * std::round(sky_x / 2048);
			float sky_y = sky[1] - (machine.read16(0x50140a) & 0x3ff);
			sky_y -= 1024 * std::round(sky_y / 1024);
			if (std::fabs(sky_x) > 1.1f || std::fabs(sky_y) > 1.1f)
				fprintf(stderr, "VR replay sky view %d: scroll error %g, %g\n", view, sky_x, sky_y);
			assert(std::fabs(sky_x) <= 1.1f && std::fabs(sky_y) <= 1.1f);
			for (int i = 0; i < 12; ++i) {
				if (std::fabs(native[i] - slot.mat[i]) >= 0.003f)
					fprintf(stderr, "VR replay camera view %d component %d: %g vs live %g\n",
						view, i, native[i], slot.mat[i]);
				assert(std::fabs(native[i] - slot.mat[i]) < 0.003f);
			}
			++bodies;
		}
		if (!bodies)
			fprintf(stderr, "VR replay camera view %d: phase %x owner %x slots %zu rigs %zu frame %llu\n",
				view, machine.work_ram()[0x1138], owner, machine.m_logic[1].slots.size(),
				machine.m_logic[1].replay_camera_rigs.size(), static_cast<unsigned long long>(machine.frame_number()));
		assert(bodies > 0);
	}
};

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
	for (const auto &v : s.render_camera_rigs) bytes += v.capacity() * sizeof(game::replay_camera_rig);
	for (const auto &v : s.render_camera_inputs) bytes += v.capacity();
	bytes += (g.prop_gates.capacity() + g.gated_props.capacity()) * sizeof(std::pair<uint32_t, bool>);
	return bytes;
}

static int profile_race_replay(const char *dir, const std::string &mode, int requested, const std::string &scenario)
{
	const bool drawn = mode.ends_with("-drawn");
	const std::string recording_mode = drawn ? mode.substr(0, mode.size() - 6) : mode;
	if (recording_mode != "off" && recording_mode != "inputs" && recording_mode != "scenes" &&
		recording_mode != "scenes-only") {
		fprintf(stderr, "Replay profile mode must be off, inputs, scenes or scenes-only, optionally suffixed with -drawn\n");
		return 2;
	}
	const bool scenes = recording_mode == "scenes" || recording_mode == "scenes-only";
	const bool capture_simulation = recording_mode != "scenes-only";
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
		std::function<bool(model1 &)> restore;
		if (capture_simulation) {
			restore = capture_checkpoint();
			if (!restore) {
				fprintf(stderr, "Replay profile could not capture the initial checkpoint\n");
				return 1;
			}
		}
		recorder = std::make_unique<race_replay::race_recorder>(machine,
			race_replay::race_recording::MAX_BYTES, !scenes ? race_replay::recording_mode::simulation :
				capture_simulation ? race_replay::recording_mode::scenes_and_simulation : race_replay::recording_mode::scenes);
		if (const auto error = recorder->start(); !error.empty()) {
			fprintf(stderr, "Replay profile recording: %s\n", error.c_str());
			return 1;
		}
		if (restore) recorder->set_restore(std::move(restore));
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
			for (const auto &f : recorder->data().frames) {
				input_bytes += f.sound_commands.capacity() * sizeof(race_replay::sound_command);
				if (f.simulation)
					input_bytes += sizeof(race_replay::replay_simulation_frame) +
						f.simulation->sound.capacity() * sizeof(race_replay::replay_sound_event) +
						(f.simulation->link ? sizeof(m1comm::state) : 0);
			}
			if (scenes) {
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
	if (scenes && completed) {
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
	const double held_fraction = clock.fraction();
	now += 5000000000;
	clock.update(now, true);
	assert(!clock.due() && clock.fraction() == held_fraction);
	assert(run(101) == int(held_fraction + hz * 1.01));
	clock.toggle_speed(now);
	clock.update(now += 5000000000, true);
	assert(run(101) == int(hz * 1.01 * 0.5));
	clock.toggle_speed(now);
	assert(run(101) == int(hz * 1.01));
	// Passes a refresh apart that wake 3 ms early or late: the moments shown stay a refresh apart
	// (raw, they lurched by a third of a frame), and the clock still keeps to real time.
	auto paced_steps = [&](double refresh_hz, double &total) {
		clock.start(now);
		const uint64_t start = now;
		double done = 0, last = clock.fraction(), worst = 0;
		for (int i = 1; i <= 600; i++) {
			const int64_t jitter = (i * 7919 % 7 - 3) * 1000000;
			clock.update(start + uint64_t(i * 1e9 / 60) + jitter, false, refresh_hz);
			while (clock.due()) {
				clock.advance();
				++done;
			}
			const double moment = done + clock.fraction();
			if (i > 1) worst = std::max(worst, std::fabs(moment - last - hz / 60));
			last = moment;
		}
		now = start + 10000000000ull;
		total = last;
		return worst;
	};
	double paced_total = 0, raw_total = 0;
	assert(paced_steps(60, paced_total) < 0.03 && std::fabs(paced_total - hz * 10) < 0.5);
	assert(paced_steps(0, raw_total) > 0.25);
	puts("VR replay timing: normal/half speed, delayed loops, pause/resume and refresh pacing passed");
}

static void replay_unchanged_controls()
{
	constexpr double hz = 16000000.0 / (656.0 * 424.0);
	for (int direction : {-1, 1}) {
		for (int limit : {-1, 1}) {
			race_replay::playback_clock reference(hz), controlled(hz);
			for (auto *clock : {&reference, &controlled}) {
				clock->start(1000000000);
				clock->set_direction(direction, 1000000000);
				clock->change_speed(limit * 2, 1000000000);
			}
			int reference_frames = 0, controlled_frames = 0;
			for (int i = 1; i <= 180; ++i) {
				const uint64_t now = 1000000000ull + uint64_t(i) * 16666667;
				if (i % 3 == 0) {
					controlled.set_direction(direction, now - 8000000);
					controlled.change_speed(limit, now - 7000000);
				}
				reference.update(now, false, 60);
				controlled.update(now, false, 60);
				assert(reference.defer_picture() == controlled.defer_picture());
				while (reference.due()) { reference.advance(); ++reference_frames; }
				while (controlled.due()) { controlled.advance(); ++controlled_frames; }
				assert(reference_frames == controlled_frames);
				assert(std::fabs(reference.presentation_offset() - controlled.presentation_offset()) < 1e-12);
			}
		}
	}
	model1::regions regions;
	regions.title = game::vr::ID;
	model1 machine(std::move(regions));
	auto recording = std::make_shared<race_replay::race_recording>();
	recording->frames.resize(2);
	recording->frames[0].simulation = std::make_unique<race_replay::replay_simulation_frame>();
	race_replay::race_player player(machine, recording, [] { return std::string(); });
	assert(player.start(0).empty());
	race_replay::playback_clock clock(60);
	clock.start(0);
	clock.update(5000000, false);
	bool paused = true;
	assert(race_replay::set_direction(player, clock, paused, 1, 6000000).empty());
	assert(!paused && clock.fraction() == 0);
	clock.update(11000000, false);
	assert(race_replay::step_forward(player, clock, 12000000).empty());
	assert(player.target() == 1 && clock.fraction() == 0);
	clock.update(17000000, false);
	assert(race_replay::restart(player, clock, paused, 18000000).empty());
	assert(!paused && player.target() == 0 && clock.fraction() == 0);
	assert(race_replay::set_direction(player, clock, paused, -1, 18000000).empty());
	assert(paused);
	assert(player.seek(player.length()).empty());
	clock.set_direction(1, 18000000);
	clock.update(23000000, false);
	assert(race_replay::toggle_pause(player, clock, paused, 24000000).empty());
	assert(!paused && player.target() == 0 && clock.fraction() == 0);
	puts("VR replay timing: unchanged direction and speed preserve playback pacing");
}

static void replay_audio_capture_and_gate()
{
	constexpr uint64_t now = 1000000000;
	race_replay::playback_clock clock(60);
	clock.start(now);
	assert(race_replay::audio_enabled(clock, false));
	assert(!race_replay::audio_enabled(clock, true));
	clock.set_direction(-1, now);
	assert(race_replay::audio_enabled(clock, false));
	clock.set_direction(1, now);
	clock.change_speed(-1, now);
	assert(clock.speed() == 0.5 && race_replay::audio_enabled(clock, false));
	clock.change_speed(-1, now);
	assert(clock.speed() == 0.25 && race_replay::audio_enabled(clock, false));
	clock.change_speed(1, now);
	clock.change_speed(1, now);
	clock.change_speed(1, now);
	assert(clock.speed() == 2 && race_replay::audio_enabled(clock, false));
	clock.change_speed(1, now);
	assert(clock.speed() == 4 && race_replay::audio_enabled(clock, false));
	assert(!race_replay::audio_enabled(clock, true));
	clock.set_direction(-1, now);
	assert(race_replay::audio_enabled(clock, false));
	assert(!race_replay::audio_enabled(clock, true));
	clock.set_direction(1, now);
	clock.change_speed(-1, now);
	clock.change_speed(-1, now);
	assert(race_replay::audio_enabled(clock, false));

	model1::regions regions;
	regions.title = game::vr::ID;
	model1 machine(std::move(regions));
	machine.set_drawing(false);
	machine.run_cpu = [](int) {};
	auto host = make_game_host();
	auto session = host->replay()->create_replay_session(machine);
	const auto neutral = session->input_indicators({-1, -1, -1, -1, -1, -1, -1, -1});
	assert((neutral == std::array<float, 3>{0, 0, 0}));
	const auto full = session->input_indicators({0, 255, 255, -1, -1, -1, -1, -1});
	assert((full == std::array<float, 3>{-1, 1, 1}));
	// The accelerator's calibrated range is 0x38-0xc0: port 151 reads as host 178, and its rest (0x30) as 0.
	const auto partial = session->input_indicators({255, 151, 48, -1, -1, -1, -1, -1});
	assert(partial && (*partial)[0] == 1 && std::abs((*partial)[1] - 178.0f / 255.0f) < 0.0001f && (*partial)[2] == 0);
	race_replay::race_recorder recorder(machine, race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::simulation);
	assert(recorder.start().empty());
	assert(recorder.begin_frame().empty());
	machine.run_frame();
	machine.m_audio_out = {1000, 2000, 3000, 4000};
	assert(recorder.end_frame().empty());
	assert(machine.m_audio_out == std::vector<int16_t>({1000, 2000, 3000, 4000}));
	assert(recorder.data().frames.size() == 1);
	assert(recorder.data().frames[0].sound_commands.empty() && recorder.data().sound_checkpoints.empty());
	assert(recorder.begin_frame().empty());
	machine.run_frame();
	assert(recorder.end_frame().empty());
	assert(recorder.begin_frame().empty());
	machine.run_frame();
	assert(recorder.end_frame().empty());
	race_replay::race_player player(machine, recorder.share(), race_replay::race_player::mode::scenes);
	std::vector<int16_t> forward, reverse, split, empty;
	assert(race_replay::append_audio(player, 0, 3, forward).empty());
	assert(forward.empty());
	assert(race_replay::append_audio(player, 3, 0, reverse).empty());
	assert(reverse.empty());
	assert(race_replay::append_audio(player, 3, 1, split).empty());
	assert(race_replay::append_audio(player, 1, 0, split).empty());
	assert(split == reverse);
	assert(race_replay::append_audio(player, 1, 1, empty).empty() && empty.empty());
	assert(!race_replay::append_audio(player, 4, 0, empty).empty());
	recorder.stop();
	assert(machine.m_audio_effects_out.empty());
	puts("VR replay audio: recordings without sound, chunk continuity and pause gate passed");
}

static void replay_sound_commands_with_roms(const char *dir)
{
	model1 live(load_regions(dir, game::vr::ID));
	live.set_drawing(false);
	live.enable_sound();
	live.reset();
	live.set_effects_recording(true);
	live.run_cpu = [&](int) {
		const auto frame = live.frame_number();
		const auto line = live.scanline();
		if (frame == 8 || frame == 24 || frame % 3 == 0) {
			if (line == 0) live.write16(0xc40000, frame == 8 || frame == 24 ? 0xb0 : 0xc0);
			if (line == 12) live.write16(0xc40000, frame == 8 ? 1 : frame == 24 ? 0x47 : 0x30 + frame % 48);
		}
		if (live.read16(0xc40002) & 2) live.read16(0xc40000);
	};
	for (int i = 0; i < 50; ++i) {
		live.run_frame();
		live.m_audio_out.clear();
		live.m_audio_effects_out.clear();
	}
	race_replay::race_recorder recorder(live, race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::scenes);
	assert(recorder.start().empty());
	std::vector<int16_t> expected;
	bool music_excluded = false;
	for (int i = 0; i < 133; ++i) {
		live.set_volumes(i < 70 ? 1 : 0.4f, i < 35 ? 1 : i < 90 ? 0.5f : 0.8f);
		assert(recorder.begin_frame().empty());
		live.run_frame();
		assert(recorder.end_frame().empty());
		expected.insert(expected.end(), live.m_audio_effects_out.begin(), live.m_audio_effects_out.end());
		music_excluded |= live.m_audio_out != live.m_audio_effects_out;
		live.m_audio_out.clear();
		live.m_audio_effects_out.clear();
		if (i == 59) {
			recorder.stop();
			assert(live.replay_sound_command_observers.empty());
			assert(recorder.resume().empty());
		}
	}
	recorder.stop();
	recorder.set_metadata({1700000000, 100, 300, 0, 1, 3});
	assert(music_excluded && std::any_of(expected.begin(), expected.end(), [](int16_t v) { return v != 0; }));
	assert(recorder.data().sound_checkpoints.size() == 3);
	size_t commands = 0;
	for (const auto &frame : recorder.data().frames) {
		commands += frame.sound_commands.size();
		for (const auto &command : frame.sound_commands)
			assert(command.scanline == 7 || command.scanline == 19);
	}
	assert(commands > 50);
	std::vector<uint8_t> live_before, live_after;
	assert(live.audio()->save_replay_state(live_before).empty());
	auto regions = live.copy_regions();
	regions.replay_presentation = true;
	model1 viewer(std::move(regions));
	viewer.set_drawing(false);
	viewer.run_cpu = [](int) { assert(false && "sound replay must not run the main CPU"); };
	auto check = [&](std::shared_ptr<const race_replay::race_recording> recording) {
		race_replay::race_player player(viewer, std::move(recording), race_replay::race_player::mode::scenes);
		assert(player.start(0).empty());
		auto finish_seek = [&] {
			while (player.seeking()) {
				assert(player.advance(1).empty());
				if (player.seeking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		};
		for (size_t position : {size_t(132), size_t(7), size_t(130), size_t(0)}) {
			assert(player.seek(position).empty());
			finish_seek();
			assert(player.position() == position);
		}
		std::vector<int16_t> forward, reverse, split, backwards;
		auto error = race_replay::append_audio(player, 0, 133, forward);
		if (!error.empty()) fprintf(stderr, "Replay sound regeneration: %s\n", error.c_str());
		assert(error.empty() && forward == expected);
		for (size_t sample = expected.size(); sample; sample -= 2) {
			backwards.push_back(expected[sample - 2]);
			backwards.push_back(expected[sample - 1]);
		}
		assert(race_replay::append_audio(player, 133, 0, reverse).empty() && reverse == backwards);
		assert(race_replay::append_audio(player, 133, 61, split).empty());
		assert(race_replay::append_audio(player, 61, 0, split).empty() && split == backwards);
		size_t offset = 0;
		for (size_t frame = 0; frame < 133; ++frame) {
			std::vector<int16_t> samples;
			assert(player.seek(frame).empty());
			finish_seek();
			assert(race_replay::append_audio(player, frame, frame, samples).empty() && samples.empty());
			assert(player.step().empty());
			finish_seek();
			assert(player.position() == frame + 1);
			assert(race_replay::append_audio(player, frame, frame + 1, samples).empty());
			assert(std::equal(samples.begin(), samples.end(), expected.begin() + offset));
			offset += samples.size();
		}
		assert(offset == expected.size());
	};
	check(recorder.share());
	std::vector<uint8_t> file;
	assert(race_replay_file::encode(live, recorder.data(), file).empty());
	std::shared_ptr<race_replay::race_recording> loaded;
	assert(race_replay_file::decode(viewer, file, loaded).empty());
	check(loaded);
	std::shared_ptr<race_replay::race_recording> progressive;
	assert(race_replay_file::decode_progressive(race_replay_file::make_presentation_machine(live),
		file, progressive).empty());
	check(progressive);
	{
		std::shared_ptr<const model1::render_scene> retained;
		while (!retained) {
			assert(progressive->loading_scenes->get(progressive->frames.size() - 1, retained).empty());
			if (!retained) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		const auto hash = progressive->frames.back().ram_hash;
		progressive.reset();
		auto retained_viewer = race_replay_file::make_presentation_machine(live);
		assert(retained_viewer->load_render_scene(*retained).empty());
		assert(input_replay::ram_hash(*retained_viewer) == hash);
	}
	struct delayed_scenes final : race_replay::scene_source {
		std::shared_ptr<const race_replay::race_recording> recording;
		bool ready = false;
		std::string failure;
		std::string get(size_t frame, std::shared_ptr<const model1::render_scene> &scene) const override
		{
			if (!failure.empty()) return failure;
			scene = ready ? recording->frames.at(frame).scene : nullptr;
			return {};
		}
		std::string error() const override { return failure; }
	};
	{
		auto delayed = std::make_shared<delayed_scenes>();
		delayed->recording = loaded;
		auto partial = std::make_shared<race_replay::race_recording>();
		partial->initial_scene = loaded->initial_scene;
		partial->frames.resize(loaded->frames.size());
		for (size_t i = 0; i < loaded->frames.size(); ++i) {
			partial->frames[i].number = loaded->frames[i].number;
			partial->frames[i].ram_hash = loaded->frames[i].ram_hash;
		}
		partial->loading_scenes = delayed;
		race_replay::race_player player(viewer, partial, race_replay::race_player::mode::scenes);
		assert(player.start(0).empty());
		assert(player.seek(100).empty() && player.seeking() && player.position() == 0);
		assert(race_replay::advance_seek(player, viewer, 1).empty() && player.seeking());
		assert(player.seek(0).empty() && !player.seeking());
		assert(player.seek(100).empty() && player.seeking());
		delayed->ready = true;
		assert(race_replay::advance_seek(player, viewer, 1).empty() && player.position() == 100);
		assert(player.seek(5).empty() && player.position() == 5);
		delayed->failure = "late replay corruption";
		assert(player.loading_error() == delayed->failure);
		assert(player.seek(10) == delayed->failure);
	}
	race_replay_file::recording_data manifest;
	assert(race_replay_file::detail::decode_manifest(file, manifest).empty());
	for (size_t ref : {size_t(0), size_t(4), size_t(6)}) {
		auto corrupt = manifest.blocks;
		auto &descriptor = corrupt.blocks[corrupt.records[manifest.initial_scene_record][0]];
		std::fill_n(descriptor.begin() + 8 + ref * 4, 4, 0xff);
		std::vector<uint8_t> bad_file;
		assert(replay_blocks::encode(corrupt, bad_file).empty());
		auto bad_regions = live.copy_regions();
		bad_regions.replay_presentation = true;
		model1 bad_viewer(std::move(bad_regions));
		auto unchanged = loaded;
		assert(!race_replay_file::decode(bad_viewer, bad_file, unchanged).empty() && unchanged == loaded);
	}
	{
		auto corrupt = manifest.blocks;
		auto &descriptor = corrupt.blocks[corrupt.records[manifest.frames.back().scene_record][0]];
		std::fill_n(descriptor.begin() + 8, 4, 0xff);
		std::vector<uint8_t> bad_file;
		assert(replay_blocks::encode(corrupt, bad_file).empty());
		std::shared_ptr<race_replay::race_recording> bad;
		assert(race_replay_file::decode_progressive(race_replay_file::make_presentation_machine(live),
			bad_file, bad).empty());
		std::shared_ptr<const model1::render_scene> scene;
		std::string error;
		while ((error = bad->loading_scenes->get(bad->frames.size() - 1, scene)).empty() && !scene)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		assert(!error.empty());
	}
	{
		auto corrupt = file;
		size_t offset = 12;
		uint32_t blocks;
		assert(replay_blocks::detail::get32(corrupt, offset, blocks));
		offset = 20;
		std::vector<replay_blocks::detail::group_header> groups;
		assert(replay_blocks::detail::read_groups(corrupt, offset, blocks, groups).empty());
		assert(groups.size() > 1);
		corrupt[groups.back().offset] ^= 0x80;
		const uint32_t checksum = uint32_t(crc32(0, corrupt.data(), corrupt.size() - 4));
		for (int i = 0; i < 4; ++i) corrupt[corrupt.size() - 4 + i] = uint8_t(checksum >> (i * 8));
		std::shared_ptr<race_replay::race_recording> bad;
		assert(race_replay_file::decode_progressive(race_replay_file::make_presentation_machine(live),
			corrupt, bad).empty());
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (bad->loading_scenes->error().empty()) {
			assert(std::chrono::steady_clock::now() < deadline);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}
	auto valid_state = loaded->sound_checkpoints[0].state;
	loaded->sound_checkpoints[0].state.resize(1);
	{
		race_replay::race_player bad(viewer, loaded, race_replay::race_player::mode::scenes);
		std::vector<int16_t> samples;
		assert(!race_replay::append_audio(bad, 0, 1, samples).empty() && samples.empty());
		loaded->sound_checkpoints[0].state = std::move(valid_state);
		const auto timing = loaded->frames[0].sound_commands;
		loaded->frames[0].sound_commands = {{424, 0xb0}};
		assert(!race_replay::append_audio(bad, 0, 1, samples).empty() && samples.empty());
		loaded->frames[0].sound_commands = timing;
		assert(race_replay::append_audio(bad, 0, 1, samples).empty() && !samples.empty());
		assert(std::equal(samples.begin(), samples.end(), expected.begin()));
	}
	assert(live.audio()->save_replay_state(live_after).empty() && live_after == live_before);
	assert(file.size() < expected.size() * sizeof(int16_t));
	printf("VR timestamped sound: %zu commands, %zu PCM bytes replaced by %zu archive bytes; "
		"exact effects, volume changes, seek, reverse, pause, disk and live-board isolation passed\n",
		commands, expected.size() * sizeof(int16_t), file.size());
}

static void replay_pad_layout()
{
	model1::regions regions;
	regions.title = game::vr::ID;
	model1 machine(std::move(regions));
	auto host = make_game_host();
	auto session = host->replay()->create_replay_session(machine);
	using action = replay_control_action;
	const auto replay_pad_action_for = [&](SDL_GamepadButton button, SDL_GamepadButtonLabel label, bool view_held) {
		return session->button_action(button, label, false, view_held);
	};
	// Nintendo labels: A is the east button.
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LABEL_A, false) == action::pause);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_B, false) == action::none);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LABEL_X, false) == action::toggle_inputs);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_LABEL_Y, false) == action::restart);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_CROSS, false) == action::pause);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LABEL_CIRCLE, false) == action::none);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_LABEL_SQUARE, false) == action::toggle_inputs);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE, false) == action::restart);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::pause);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::none);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::toggle_inputs);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::restart);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::slower);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::faster);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true) == action::none);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true) == action::none);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::rewind);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::forward);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::previous_car);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::next_car);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::end);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true) == action::menu);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::none);
	assert(replay_pad_action_for(SDL_GAMEPAD_BUTTON_MISC1, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, false) == action::none);
	assert(session->global_button_action(SDL_GAMEPAD_BUTTON_MISC2) == action::pause);
	assert(session->global_button_action(SDL_GAMEPAD_BUTTON_MISC5) == action::toggle_speed);
	assert(session->global_button_action(SDL_GAMEPAD_BUTTON_SOUTH) == action::none);
	assert(session->button_action(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true, false) ==
		action::forward_direction);
	assert(session->button_action(SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true, true) ==
		action::rewind);
	assert(session->button_action(SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true, false) ==
		action::faster);
	assert(session->button_action(SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_B, true, false) == action::pause);
	assert(session->button_action(SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN, true, false) == action::end);
	auto bindings = player_controls::defaults(0, game::vr::CONTROLS);
	const auto key = [&](SDL_Scancode code, SDL_Keymod mod = SDL_KMOD_NONE, bool menu_open = false) {
		return session->key_action(game::vr::CONTROLS, bindings, code, mod, menu_open);
	};
	assert(key(SDL_SCANCODE_C) == action::camera_key);
	assert(key(SDL_SCANCODE_H) == action::toggle_inputs && key(SDL_SCANCODE_H, SDL_KMOD_CTRL) == action::none);
	assert(key(SDL_SCANCODE_RETURN, SDL_KMOD_ALT) == action::none);
	assert(key(SDL_SCANCODE_RETURN, SDL_KMOD_NONE, true) == action::none);
	assert(key(SDL_SCANCODE_SPACE, SDL_KMOD_NONE, true) == action::pause);
	assert(key(SDL_SCANCODE_RIGHT) == action::forward && key(SDL_SCANCODE_UP) == action::faster);
	bindings.key[game::vr::C_CAMERA] = SDL_SCANCODE_R;
	assert(key(SDL_SCANCODE_R) == action::camera_key);
	assert(key(SDL_SCANCODE_R, SDL_KMOD_NONE, true) == action::toggle_speed);
	bindings.key[game::vr::C_CAMERA] = SDL_SCANCODE_H;
	assert(key(SDL_SCANCODE_H) == action::toggle_inputs);
	assert(key(SDL_SCANCODE_H, SDL_KMOD_CTRL) == action::camera_key);
	race_replay::playback_clock clock(60);
	assert(race_replay::speed_label(clock.speed()) == "1x");
	clock.change_speed(1, 0);
	clock.set_direction(-1, 0);
	assert(race_replay::speed_label(clock.speed()) == "2x");
	puts("VR replay controller layout passed");
}

static void replay_progress_display()
{
	race_replay::playback_clock clock(60);
	clock.start(0, 0.5);
	assert(race_replay::elapsed_label(59, 120, clock, 60) == "0:00");
	assert(race_replay::elapsed_label(60, 120, clock, 60) == "0:01");
	assert(race_replay::progress_fraction(10, 20, clock) == 0.525);
	assert(race_replay::progress_fraction(20, 20, clock) == 1);
	clock.set_direction(-1, 0);
	clock.update(8333333, false);
	assert(race_replay::elapsed_label(60, 120, clock, 60) == "0:00");
	assert(race_replay::elapsed_label(0, 120, clock, 60) == "0:00");
	assert(std::fabs(race_replay::progress_fraction(10, 20, clock) - 0.475) < 1e-6);
	assert(race_replay::progress_fraction(0, 20, clock) == 0);
	clock.reset(0);
	assert(race_replay::elapsed_label(120, 120, clock, 60) == "0:02");
	assert(race_replay::elapsed_label(0, 0, clock, 60) == "0:00");
	assert(race_replay::elapsed_label(223380, 223380, clock, 60) == "1:02:03");
	clock.change_speed(1, 0);
	assert(race_replay::elapsed_label(60, 120, clock, 60) == "0:01");
	assert(race_replay::progress_fraction(0, 20, clock) == 0);
	assert(race_replay::progress_fraction(0, 0, clock) == 0);
	assert(race_replay::duration_label(115, 16000000.0 / (656.0 * 424.0)) == "0:02");
	assert(race_replay::duration_label(116, 16000000.0 / (656.0 * 424.0)) == "0:03");
	assert(race_replay::duration_label(7260, 60) == "2:01");
	assert(race_replay::duration_label(223380, 60) == "1:02:03");
	puts("VR replay progress: forward/rewind fractions, boundary clamping and recording-rate duration passed");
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

static void game_over_rotation_with_roms(const char *dir, const char *pictures)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_smooth(true);
	machine.set_drawing(true);
	machine.reset();
	rec::context runtime;
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	runtime.attach(machine.cpu(), "vr");
	assert(rec::build_native(machine.maincpu_rom(), map));
	machine.run_cpu = [&](int cycles) { runtime.run(cycles); };
	auto play = game::make_auto_play(game::vr::ID, "", 12345, false);
	assert(play);
	int samples = 0;
	int last_frame = -1;
	for (int frame = 1; frame <= 22000 && samples < 400; ++frame) {
		assert(input_replay::apply(machine, play->frame(frame, machine)).empty());
		machine.run_frame();
		machine.m_audio_out.clear();
		model1_video_test::game_over_rotation(machine, pictures, samples, last_frame);
	}
	assert(samples == 400);
	printf("Game Over gameplay rotation: %d live list pairs retain their own quarter/half/three-quarter turns\n", samples);
}

static void replay_boats_with_roms(const char *dir, const char *pictures)
{
	model1 live(load_regions(dir, game::vr::ID));
	live.set_drawing(false);
	live.enable_sound();
	auto host = make_game_host();
	bool pc_mode = true;
	host_context context{.machine = live, .pc_mode = pc_mode};
	host->start(context);
	live.reset();
	game::vr::set_extended_draw_distance(live, true);
	game::vr::set_lod(live, false);
	rec::context runtime;
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	runtime.attach(live.cpu(), "vr");
	assert(rec::build_native(live.maincpu_rom(), map));
	live.run_cpu = [&](int cycles) { runtime.run(cycles); };
	auto play = game::make_auto_play(game::vr::ID, "alternate", 12345, false);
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
	auto driver = game::make_auto_play(game::vr::ID, "qualifying", 12345, false);
	assert(driver);
	race_replay::race_recorder recorder(live, race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::scenes_and_simulation);
	assert(recorder.start().empty());
	for (int i = 0; i < 3000; ++i) {
		assert(input_replay::apply(live, driver->frame(6130 + i, live)).empty());
		host->before_frame();
		assert(recorder.begin_frame().empty());
		live.run_frame();
		assert(recorder.end_frame().empty());
		host->after_frame();
		live.m_audio_out.clear();
	}
	recorder.stop();
	const auto live_hash = input_replay::ram_hash(live);
	auto regions = load_regions(dir, game::vr::ID);
	regions.replay_presentation = true;
	model1 replay(std::move(regions));
	replay.set_smooth(true);
	int cpu_calls = 0;
	replay.run_cpu = [&](int) { ++cpu_calls; };
	race_replay::race_player player(replay, recorder.share(), [] {
		assert(false && "scene playback must not reconstruct simulation");
		return std::string("unexpected reconstruction");
	}, {}, race_replay::race_player::mode::scenes);
	assert(player.start(player.length()).empty());
	assert(game::vr::initialize_replay_camera(replay));
	auto selected = *replay.replay_camera_override();
	selected.owner = replay.read32(0x501320);
	assert(replay.set_replay_camera(selected));
	replay.set_aspect(2.4f);
	std::map<std::array<int, 2>, int> counts;
	std::array<int, 2> previous{};
	int transitions = 0;
	int samples = 0;
	for (size_t position = 0; position <= player.length(); ++position) {
		assert(player.seek(position).empty());
		const auto boats = model1_video_test::boat_submissions(replay);
		++counts[boats];
		if (position) assert(boats[0] + boats[1] == 10);
		if (position > 1 && boats != previous) {
			++transitions;
			const auto hash = input_replay::ram_hash(replay);
			replay.set_drawing(true);
			if (boats[0] == 10) {
				const auto expected = model1_video_test::boat_separations(replay, 1);
				for (int sample = 1; sample <= 3; ++sample) {
					const auto actual = model1_video_test::boat_separations(replay, double(sample) / 4);
					for (const auto &[polygon, distance] : expected) {
						assert(actual.at(polygon) > 0.95f * distance);
						++samples;
					}
				}
			}
			if (pictures)
				for (size_t at : {position - 1, position}) {
					assert(player.seek(at).empty());
					const auto captured_hash = input_replay::ram_hash(replay);
					for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT; ++view) {
						auto camera = *replay.replay_camera_override();
						camera.view = view;
						camera.cockpit = view == 1;
						assert(replay.set_replay_camera(camera));
						replay.render_smooth(replay.frame_number(), false);
						assert(replay.replay_camera_available());
						const auto path = std::string(pictures) + "/boat-" + std::to_string(at) + "-view-" + std::to_string(view) + ".png";
						assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
					}
					assert(input_replay::ram_hash(replay) == captured_hash);
				}
			assert(input_replay::ram_hash(replay) == hash);
		}
		previous = boats;
	}
	for (const auto &[boats, count] : counts)
		printf("Boat scenes: arcade %d, supplement %d, %d frames\n", boats[0], boats[1], count);
	assert(samples >= 30 && transitions >= 4 && cpu_calls == 0);
	assert(input_replay::ram_hash(live) == live_hash);
	puts("VR replay boats: repeated models retain separate poses at visibility transitions; unchanged RAM and zero CPU calls");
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
	race_replay::race_recorder recorder(live, race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::scenes_and_simulation);
	assert(recorder.start().empty());
	const auto initial_view = live.read8(0x501d02);
	bool changed_view = false;
	int previous_view = initial_view, view_age = 0;
	std::array<int, 2> distant{};
	for (int i = 0; i < 1800; i++) {
		assert(input_replay::apply(live, play->frame(++frame, live)).empty());
		host->before_frame();
		assert(recorder.begin_frame().empty());
		if (!i) live.audio()->write8(0xc20001, 0xa5);
		live.run_frame();
		const auto cars = model1_video_test::distant_cars(live);
		distant[0] += cars[0];
		distant[1] += cars[1];
		changed_view |= live.read8(0x501d02) != initial_view;
		assert(recorder.end_frame().empty());
		const int view = live.read8(0x501d02);
		view_age = view == previous_view ? view_age + 1 : 0;
		previous_view = view;
		if (view_age >= 384 && i % 30 == 0) model1_video_test::check_native_camera(live, view);
		host->after_frame();
		live.m_audio_out.clear();
	}
	recorder.stop();
	assert(changed_view);
	// Car LOD off: cars beyond the arcade's cells are drawn at full detail too, so a replay camera
	// beside one never sees it switch to the one-piece distant model.
	if (distant[0] || !distant[1])
		fprintf(stderr, "VR distant cars: %d one-piece, %d full-detail\n", distant[0], distant[1]);
	assert(!distant[0] && distant[1]);
	printf("VR distant cars: %d full-detail supplement bodies, no one-piece models with LOD off (%s)\n",
		distant[1], native ? "native" : "interpreter");
	std::array<std::shared_ptr<const model1::render_scene>, 4> camera_scenes;
	std::array<double, 4> camera_shown_times;
	std::array<std::array<float, 2>, 4> camera_sky_scrolls;
	live.set_smooth(true);
	live.set_scene_recording(true);
	for (int view = 0; view < 4; ++view) {
		for (int tick = 0; tick < 384; ++tick) {
			auto input = play->frame(++frame, live);
			input.pressed[0] &= ~0xe0;
			input.pressed[1] &= ~0x41;
			if (tick < 6) {
				constexpr uint8_t buttons[]{0x40, 0x20, 0, 0x80};
				input.pressed[0] |= buttons[view];
				if (view == 2) input.pressed[1] |= 1;
			}
			assert(input_replay::apply(live, input).empty());
			host->before_frame();
			live.run_frame();
			host->after_frame();
			live.m_audio_out.clear();
		}
		model1_video_test::check_native_camera(live, view);
		const auto hash = input_replay::ram_hash(live);
		live.render_smooth(double(live.frame_number()) - 0.25);
		assert(input_replay::ram_hash(live) == hash && live.shown_time());
		camera_shown_times[view] = *live.shown_time();
		camera_sky_scrolls[view] = model1_video_test::native_sky_scroll(live);
		size_t allocated = 0;
		assert(live.capture_render_scene(camera_scenes[view], allocated).empty());
		if (camera_pictures) {
			const auto path = std::string(dir) + "/replay-pause-entry-live-" + std::to_string(view) + ".png";
			assert(write_png(path.c_str(), live.frame().data(), live.frame_w(), live.frame_h()));
			live.set_aspect(2.4f);
			live.render_smooth(camera_shown_times[view]);
			const auto wide = std::string(dir) + "/replay-pause-entry-wide-live-" + std::to_string(view) + ".png";
			assert(write_png(wide.c_str(), live.frame().data(), live.frame_w(), live.frame_h()));
			live.set_aspect(4.0f / 3);
			assert(input_replay::ram_hash(live) == hash);
		}
	}
	live.set_scene_recording(false);
	printf("VR replay cameras: all four native view matrices match live framing (%s)\n",
		native ? "native" : "interpreter");
	bool captured_reply = false;
	for (const auto &recorded : recorder.data().frames)
		for (const auto &event : recorded.simulation->sound) captured_reply |= event.value == 0xa5;
	assert(captured_reply);
	auto replay_regions = load_regions(dir, game::vr::ID);
	replay_regions.replay_presentation = true;
	model1 replay(std::move(replay_regions));
	replay.set_drawing(false);
	replay.set_smooth(true);
	for (int view = 0; view < 4; ++view) {
		assert(replay.load_render_scene(*camera_scenes[view]).empty());
		assert(game::vr::initialize_replay_camera(replay));
		const auto hash = input_replay::ram_hash(replay);
		const double frame = double(replay.frame_number()) - 1;
		race_replay::playback_clock clock(60);
		clock.start(0, camera_shown_times[view] - frame);
		clock.update(5000000000, true);
		assert(frame + clock.presentation_offset() == camera_shown_times[view]);
		const auto picture = model1_video_test::replay_motion(replay, frame + clock.presentation_offset());
		float sky_error = picture[16] - camera_sky_scrolls[view][1];
		sky_error -= 1024 * std::round(sky_error / 1024);
		if (std::fabs(sky_error) >= 0.003f)
			fprintf(stderr, "VR pause entry view %d: native sky height %g, replay %g\n",
				view, camera_sky_scrolls[view][1], picture[16]);
		assert(std::fabs(sky_error) < 0.003f);
		float sky_x_error = picture[15] - camera_sky_scrolls[view][0];
		sky_x_error -= 512 * std::round(sky_x_error / 512);
		if (std::fabs(sky_x_error) >= 0.003f)
			fprintf(stderr, "VR pause entry view %d: native sky x %g, replay %g, delta %g\n",
				view, camera_sky_scrolls[view][0], picture[15], sky_x_error);
		assert(std::fabs(sky_x_error) < 0.003f);
		assert(replay.replay_camera_available() && input_replay::ram_hash(replay) == hash);
		if (camera_pictures) {
			const auto path = std::string(dir) + "/replay-pause-entry-paused-" + std::to_string(view) + ".png";
			assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			replay.set_aspect(2.4f);
			model1_video_test::replay_motion(replay, frame + clock.presentation_offset());
			const auto wide = std::string(dir) + "/replay-pause-entry-wide-paused-" + std::to_string(view) + ".png";
			assert(write_png(wide.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			replay.set_aspect(4.0f / 3);
		}
	}
	printf("VR replay pause entry: all four native views retain the live fractional presentation time (%s)\n",
		native ? "native" : "interpreter");
	if (camera_pictures) {
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (int view = 0; view < 4; ++view) {
				assert(replay.set_replay_camera(std::nullopt));
				assert(replay.load_render_scene(*camera_scenes[view]).empty());
				auto draw = [&] {
					if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
					else replay.redraw();
				};
				auto picture = [&](const char *kind) {
					const auto path = std::string(dir) + "/replay-native-camera-" + std::to_string(view) +
						(smooth ? "-smooth-" : "-arcade-") + kind + ".png";
					assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				};
				draw();
				picture("live");
				for (int i = 0; i < game::replay_camera_rig::VIEW_COUNT; ++i) assert(game::vr::cycle_replay_camera(replay));
				assert(replay.replay_camera_override()->view == view);
				const auto hash = input_replay::ram_hash(replay);
				draw();
				assert(input_replay::ram_hash(replay) == hash);
				picture("replay");
			}
		}
	}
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
				assert(game::vr::cycle_replay_camera(replay));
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
			assert(input_replay::capture(replay).pressed == recorded.simulation->input.pressed);
			++index;
		}
	}
	replay.set_drawing(false);
	assert(replay.load_simulation_state(checkpoint));
	*replay_game = gameplay;
	if (native) replay_runtime.reset_run_state();
	const auto &first = recorder.data().frames.front();
	assert(first.simulation && !first.simulation->link);
	race_replay::replay_frame corrupted{
		.number = first.number, .ram_hash = first.ram_hash ^ 1,
		.simulation = std::make_unique<race_replay::replay_simulation_frame>()
	};
	corrupted.simulation->input = first.simulation->input;
	corrupted.simulation->rear_view = first.simulation->rear_view;
	corrupted.simulation->sound = first.simulation->sound;
	assert(race_replay::replay_race_frame(replay, corrupted) == "replay simulation diverged");
	assert(input_replay::ram_hash(live) == live_hash);
	assert(input_replay::capture(live).pressed == live_inputs.pressed);
	{
		const auto run_cpu = replay.run_cpu;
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
		assert(replay.set_replay_camera(std::nullopt));
		const auto entry_hash = input_replay::ram_hash(replay);
		assert(game::vr::initialize_replay_camera(replay));
		assert(input_replay::ram_hash(replay) == entry_hash);
		const auto selected = replay.replay_camera_override()->view;
		assert(selected == (replay.read8(0x501d02) & 3));
		assert(!replay.replay_camera_override()->owner);
		assert(replay_game->extended_draw_distance == live_game->extended_draw_distance);
		assert(replay_game->standalone_car_color == live_game->standalone_car_color);
		bool crossed_view_change = false;
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (size_t position : {1, 1799, 300, 1600, 0, 900, 179, 1800}) {
				assert(scenes.seek(position).empty() && !scenes.seeking());
				assert(scenes.position() == position && scenes.target() == position);
				assert(replay.frame_number() == checkpoint.frame + position);
				const auto hash = position ? recorder.data().frames[position - 1].ram_hash : initial_hash;
				assert(input_replay::ram_hash(replay) == hash);
				assert(replay.replay_camera_override()->view == selected);
				crossed_view_change |= (replay.read8(0x501d02) & 3) != selected;
				if (position) {
					if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
					else replay.redraw();
					assert(replay.replay_camera_available());
				}
				assert(cpu_calls == 0);
				assert(input_replay::ram_hash(replay) == hash);
				if (camera_pictures && (position == 300 || position == 900)) {
					const auto path = std::string(dir) + "/replay-independent-camera-" +
						std::to_string(position) + (smooth ? "-smooth.png" : "-arcade.png");
					assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				}
			}
		}
		assert(crossed_view_change);
		{
			struct fake_gpu : gpu3d {
				int targets = 0, downloads = 0;
				const char *name() const override { return "test"; }
				bool make_targets(int, int, int) override { return true; }
				bool draw_target(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
					int, int, int, int, int) override { ++targets; return true; }
				bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
					uint32_t *, size_t, int, int, int, int, double *) override { ++downloads; return true; }
			} gpu;
			replay.set_smooth(true);
			replay.set_render_scale(2);
			replay.set_gpu3d(&gpu);
			replay.set_gpu3d_on(true);
			replay.set_gpu3d_target(true);
			model1_video_test::disable_gpu_checks(replay);
			const auto original = replay.replay_camera_override();
			int composed = 0, overlays = 0;
			for (size_t position : {300, 900, 1600}) {
				assert(scenes.seek(position).empty());
				const auto hash = input_replay::ram_hash(replay);
				for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT; ++view) {
					auto camera = *original;
					camera.view = view;
					camera.cockpit = view == 1;
					assert(replay.set_replay_camera(camera));
					model1::gpu_parts parts;
					const int result = replay.render_parts(double(replay.frame_number()) - 0.5, parts, false);
					if (result == 1) {
						++composed;
						overlays += std::any_of(parts.ops.begin(), parts.ops.end(),
							[](const auto &op) { return op.tex == model1::TEX_TOP; });
					}
					assert(result != 0 && input_replay::ram_hash(replay) == hash && cpu_calls == 0);
				}
			}
			fprintf(stderr, "VR replay GPU parts: %d composed, %d overlays, %d direct targets, %d downloads\n",
				composed, overlays, gpu.targets, gpu.downloads);
			assert(composed && overlays && gpu.targets && !gpu.downloads);
			assert(replay.set_replay_camera(original));
			replay.set_gpu3d_target(false);
			replay.set_gpu3d_on(false);
			replay.set_gpu3d(nullptr);
			replay.set_render_scale(1);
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
		for (int speed_delta : {-2, -1, 0, 1, 2}) {
			scene_clock.start(0);
			scene_clock.change_speed(speed_delta, 0);
			const double speed = scene_clock.speed();
			scene_clock.set_direction(-1, 0);
			scene_paused = false;
			const auto hash = input_replay::ram_hash(replay);
			assert(race_replay::toggle_pause(scenes, scene_clock, scene_paused, 100000000).empty());
			assert(scene_paused && scene_clock.direction() == -1);
			scene_clock.update(5000000000, true);
			assert(race_replay::toggle_pause(scenes, scene_clock, scene_paused, 5000000000).empty());
			assert(!scene_paused && scene_clock.direction() == 1 && scene_clock.speed() == speed);
			assert(!scene_clock.due() && scenes.position() == 900 && input_replay::ram_hash(replay) == hash);
			scene_clock.update(6000000000, false);
			int due = 0;
			while (scene_clock.due()) { scene_clock.advance(); ++due; }
			assert(due == int((16000000.0 / (656.0 * 424.0)) * speed));
		}
		assert(scenes.seek(scenes.length()).empty());
		scene_clock.set_direction(-1, 0);
		scene_paused = true;
		assert(race_replay::toggle_pause(scenes, scene_clock, scene_paused, 0).empty());
		assert(!scene_paused && scene_clock.direction() == 1 && scene_clock.speed() == 4);
		assert(scenes.target() == 0 && scenes.position() == 0);
		assert(scenes.seek(900).empty());
		{
			const bool was_paused = scene_paused;
			const double speed = scene_clock.speed();
			scene_paused = true;
			scene_clock.set_direction(-1, 0);
			assert(race_replay::step_forward(scenes, scene_clock, 0).empty());
			assert(scene_paused && scenes.position() == 901 && scene_clock.direction() == 1 && !scene_clock.due());
			assert(race_replay::step_backward(scenes, replay, scene_clock, 0).empty());
			assert(scene_paused && scenes.position() == 900 && scene_clock.direction() == -1 && !scene_clock.due());
			assert(race_replay::restart(scenes, scene_clock, scene_paused, 0).empty());
			assert(!scene_paused && scenes.position() == 0 && scene_clock.direction() == 1 && scene_clock.speed() == speed);
			assert(race_replay::step_backward(scenes, replay, scene_clock, 0).empty() && scenes.position() == 0);
			assert(scenes.seek(scenes.length()).empty());
			assert(race_replay::step_forward(scenes, scene_clock, 0).empty() && scenes.position() == scenes.length());
			assert(scenes.seek(900).empty());
			scene_paused = was_paused;

			const auto camera_before = replay.replay_camera_override();
			const auto hash = input_replay::ram_hash(replay);
			auto view = [&] { return replay.replay_camera_override()->view; };
			assert(game::vr::initialize_replay_camera(replay));
			const int initial = view();
			assert(initial >= 0 && initial < 4);
			assert(game::vr::toggle_replay_live_camera(replay) && view() == 5);
			assert(game::vr::cycle_replay_vr_view(replay) && view() == 4);
			assert(game::vr::toggle_replay_live_camera(replay) && view() == initial);
			assert(game::vr::toggle_replay_live_camera(replay) && view() == 4);
			assert(game::vr::toggle_replay_live_camera(replay) && view() == initial);
			constexpr int next_game_view[]{3, 0, 1, 2};
			for (int i = 0, expected = initial; i < 4; i++) {
				expected = next_game_view[expected];
				assert(game::vr::cycle_replay_vr_view(replay) && view() == expected);
				assert(replay.replay_camera_override()->cockpit == (expected == 1));
			}
			assert(view() == initial && input_replay::ram_hash(replay) == hash);
			assert(replay.set_replay_camera(camera_before));
		}
		const auto original_camera = replay.replay_camera_override();
		const auto targets = replay.replay_camera_targets();
		size_t active_cars = 0;
		for (uint32_t owner = 0x400d00; owner <= 0x403280; owner += 0x280)
			active_cars += (replay.read32(owner) & 0x80000000) != 0;
		printf("VR replay spectator coverage: %zu captured targets / %zu active cars (%s)\n",
			targets.size(), active_cars, native ? "native" : "interpreter");
		assert(targets.size() == active_cars && targets.size() == 16);
		assert(!game::vr::cycle_replay_target(live, 1) && input_replay::ram_hash(live) == live_hash);
		for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT && !replay.replay_camera_override()->cockpit; ++view)
			assert(game::vr::cycle_replay_camera(replay));
		assert(replay.replay_camera_override()->cockpit);
		assert(game::vr::cycle_replay_target(replay, 1));
		assert(replay.replay_camera_override()->view == 0 && !replay.replay_camera_override()->cockpit);
		const uint32_t followed = replay.replay_camera_override()->owner;
		assert(followed && followed != replay.read32(0x501320));
		replay.set_drawing(true);
		const auto restart_camera = replay.replay_camera_override();
		for (bool player_models : {false, true}) {
			game::vr::set_player_model_rivals(live, player_models);
			replay.sync_replay_render_settings(live);
			for (bool smooth : {false, true}) {
				replay.set_smooth(smooth);
				for (int view : {0, 1, 3}) {
					if (view == 1 && !player_models) continue;
					assert(scenes.seek(scenes.length()).empty());
					auto camera = *restart_camera;
					camera.view = view;
					camera.cockpit = view == 1;
					assert(replay.set_replay_camera(camera));
					scene_clock.start(0);
					scene_paused = true;
					assert(race_replay::toggle_pause(scenes, scene_clock, scene_paused, 0).empty());
					assert(!scene_paused && scenes.position() == 0);
					for (int step = 0; step < 8; ++step) {
						assert(replay.replay_camera_override()->owner == followed);
						assert(replay.replay_camera_override()->view == camera.view);
						const auto hash = input_replay::ram_hash(replay);
						model1_video_test::check_followed_car(replay);
						assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
						if (camera_pictures && view < 2 && (step == 0 || step == 2)) {
							const auto path = std::string(dir) + "/replay-restart-rival-" +
								std::to_string(player_models) + "-view-" + std::to_string(view) +
								"-step-" + std::to_string(step) + (smooth ? "-smooth.png" : "-arcade.png");
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
						assert(scenes.step().empty());
					}
				}
			}
		}
		game::vr::set_player_model_rivals(live, false);
		replay.sync_replay_render_settings(live);
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (uint32_t owner : targets) {
				if (owner == replay.read32(0x501320)) continue;
				assert(scenes.seek(scenes.length()).empty());
				auto camera = *restart_camera;
				camera.owner = owner;
				assert(replay.set_replay_camera(camera));
				scene_paused = true;
				assert(race_replay::toggle_pause(scenes, scene_clock, scene_paused, 0).empty());
				model1_video_test::check_followed_car(replay);
				assert(scenes.position() == 0 && cpu_calls == 0 && input_replay::ram_hash(replay) == initial_hash);
			}
		}
		assert(replay.set_replay_camera(restart_camera));
		printf("VR replay restart: rival camera and model retained from the first frame in arcade/smooth motion (%s)\n",
			native ? "native" : "interpreter");
		for (bool player_models : {false, true}) {
			game::vr::set_player_model_rivals(live, player_models);
			replay.sync_replay_render_settings(live);
			for (bool smooth : {false, true}) {
				replay.set_smooth(smooth);
				for (uint32_t owner : targets) {
					if (owner == replay.read32(0x501320)) continue;
					assert(scenes.seek(900).empty());
					auto camera = *restart_camera;
					camera.owner = owner;
					for (int view : {0, 1, 5}) {
						if (view == 1 && !player_models) continue;
						camera.view = view;
						camera.cockpit = view == 1;
						assert(replay.set_replay_camera(camera));
						const auto hash = input_replay::ram_hash(replay);
						for (double fraction : {0.25, 0.5, 0.75})
							model1_video_test::check_rival_wheels(replay, owner,
								double(replay.frame_number()) - 2 + fraction, player_models);
						assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
					}
				}
			}
		}
		assert(replay.set_replay_camera(restart_camera));
		printf("VR replay rival wheels: one wheel set per followed car in arcade/smooth chase, cockpit and trackside views (%s)\n",
			native ? "native" : "interpreter");
		game::vr::set_player_model_rivals(live, true);
		replay.sync_replay_render_settings(live);
		assert(scenes.seek(900).empty());
		for (int view : {4, 5}) {
			auto camera = *restart_camera;
			camera.owner = 0;
			camera.view = view;
			camera.cockpit = false;
			camera.native_view = true;
			assert(replay.set_replay_camera(camera));
			if (replay.smooth()) replay.render_smooth(double(replay.frame_number()) - 1);
			else replay.redraw();
			const auto *rig = replay.replay_camera_rig(replay.read32(0x501320));
			assert(rig);
			const std::string caption = game::vr::broadcast_caption(replay, view == 5 ? rig->cut[5] : 0);
			assert(!caption.empty() && game::vr::replay_target_label(replay) == "Player car");
			const auto hash = input_replay::ram_hash(replay);
			const auto tiles = game::vr::replay_caption_tiles(replay);
			assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
			assert(tiles.size() > 2 && tiles[0].entries == std::vector<uint16_t>({ 0x8046, 0x8052, 0x804f, 0x804d }));
			const uint32_t player = replay.read32(0x501320);
			assert(std::vector(tiles.begin() + 2, tiles.end()) == game::vr::replay_car_panel_tiles(replay, player));
			const auto &art = tiles[1];
			assert(art.col == 4 && art.row == 11 && art.w == 13 && art.h == 2 && art.entries.size() == 26);
			std::string drawn;
			for (int i = 0; i < 13; i++) {
				drawn += char(((art.entries[i] & 0x7fff) - 0x4140) / 2);
				assert(art.entries[13 + i] == art.entries[i] + 1);
			}
			assert(drawn.find(caption) != std::string::npos);
		}
		{
			// The monitor's car panel: FF8F88's right-aligned 2x3 digits (0x8460 + 6d, blank 0x8400).
			auto digits = [](const game::replay_tiles &t) {
				int value = 0;
				for (int place = 0; place < t.w / 2; place++) {
					const uint16_t entry = t.entries[size_t(place * 2)];
					if (entry == 0x8400) continue;
					assert(entry >= 0x8460 && entry < 0x849c && (entry - 0x8460) % 6 == 0);
					value = value * 10 + (entry - 0x8460) / 6;
				}
				return value;
			};
			auto find = [](const std::vector<game::replay_tiles> &panel, int col, int row) {
				const auto it = std::find_if(panel.begin(), panel.end(), [&](const auto &t) { return t.col == col && t.row == row; });
				return it == panel.end() ? nullptr : &*it;
			};
			const uint32_t player = replay.read32(0x501320);
			const auto panel = game::vr::replay_car_panel_tiles(replay, player);
			const auto *speed = find(panel, 50, 43), *lap = find(panel, 52, 40), *number = find(panel, 54, 34), *name = find(panel, 44, 31);
			assert(speed && lap && number && name && !find(panel, 54, 37));   // a standalone race has no rank
			assert(digits(*speed) == replay.read16(player + 0x14) && digits(*lap) == 1 && digits(*number) == 1);
			// RED (FD49A1[0]) over the blank 12x3 name field.
			assert(name->entries[0] == 0xadd8 && name->entries[1] == 0xadd9 && name->entries[6] == 0x8400 &&
				name->entries[12] == 0xaddb && name->entries[24] == 0xade0 && name->entries[35] == 0x8405);
			for (uint32_t owner : targets) {
				if (owner == player) continue;
				// AI cars: lap and speed only (lap 1 while their signed lap is still -1).
				const auto ai = game::vr::replay_car_panel_tiles(replay, owner);
				assert(ai.size() == 5 && !find(ai, 44, 31) && !find(ai, 54, 34));
				assert(digits(*find(ai, 50, 43)) == replay.read16(owner + 0x14) && digits(*find(ai, 52, 40)) == 1);
			}
			for (uint32_t owner : targets) {
				for (int view : {0, 3, 4, 5}) {
					auto camera = *restart_camera;
					camera.owner = owner == player ? 0 : owner;
					camera.view = view;
					camera.cockpit = false;
					camera.native_view = view >= 4;
					assert(replay.set_replay_camera(camera));
					if (replay.smooth()) replay.render_smooth(double(replay.frame_number()) - 1);
					else replay.redraw();
					assert(replay.replay_camera_available());
					assert(replay.replay_recorded_hud_visible() == (owner == player && view < 4));
					if (owner == player && view == 0) {
						replay.set_replay_overlay_visible(false);
						model1_video_test::check_hidden_replay_hud(replay);
						replay.set_replay_overlay_visible(true);
					}
					if (view >= 4) {
						const auto overlay = game::vr::replay_caption_tiles(replay);
						const auto *shown_speed = find(overlay, 50, 43);
						assert(shown_speed && digits(*shown_speed) == replay.read16(owner + 0x14));
					}
				}
			}
			model1_video_test::check_replay_overlay_visibility(replay);
			assert(cpu_calls == 0);
		}
		assert(replay.set_replay_camera(restart_camera));
		assert(game::vr::replay_caption_tiles(replay).empty());
		const auto broadcast_hash = input_replay::ram_hash(replay);
		model1_video_test::check_broadcast_rigs(replay);
		assert(cpu_calls == 0 && input_replay::ram_hash(replay) == broadcast_hash);
		printf("VR replay broadcast cameras: native helicopter and all 19 trackside positions/zooms across three courses; zero CPU calls (%s)\n",
			native ? "native" : "interpreter");
		replay.set_smooth(true);
		size_t bridge_pairs = 0;
		float worst_shadow_drift = 0;
		for (uint32_t owner : targets) {
			if (owner == replay.read32(0x501320) || bridge_pairs >= 8) continue;
			auto camera = *original_camera;
			camera.owner = owner;
			camera.view = 5;
			camera.cockpit = false;
			camera.native_view = true;
			size_t owner_pairs = 0;
			for (size_t position = 20; position < scenes.length() && owner_pairs < 2 && bridge_pairs < 8; position += 20) {
				assert(scenes.seek(position).empty());
				const auto *rig = replay.replay_camera_rig(owner);
				if (!rig || game::vr::broadcast_caption(replay, rig->cut[5]).find("BRIDGE") == std::string::npos) continue;
				assert(replay.set_replay_camera(camera));
				const auto hash = input_replay::ram_hash(replay);
				std::vector<model1_video_test::shadow_light_sample> samples;
				for (double fraction : {0.0, 0.25, 0.5, 0.75, 1.0})
					samples.push_back(model1_video_test::capture_replay_shadow_light(
						replay, double(replay.frame_number()) - 2 + fraction));
				assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
				if (std::any_of(samples.begin(), samples.end(), [&](const auto &sample) {
					return sample.cut || sample.polygon != samples.front().polygon;
				})) continue;
				for (const auto &sample : samples) {
					const float drift = glm::length(sample.local_light - samples.front().local_light);
					worst_shadow_drift = std::max(worst_shadow_drift, drift);
					assert(drift < 2e-4f);
				}
				++bridge_pairs;
				++owner_pairs;
			}
		}
		assert(bridge_pairs == 8);
		printf("VR replay bridge shadows: %zu rival trackside pairs, worst local ray drift %.6f; zero CPU calls (%s)\n",
			bridge_pairs, worst_shadow_drift, native ? "native" : "interpreter");
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (size_t position : {300, 1500}) {
				assert(scenes.seek(position).empty());
				const auto hash = input_replay::ram_hash(replay);
				const double now = double(replay.frame_number()) - 0.75;
				for (int view : {0, 1, 4, 5}) {
					auto camera = *original_camera;
					camera.view = view;
					camera.cockpit = view == 1;
					assert(replay.set_replay_camera(camera));
					for (size_t target = 0; target < targets.size(); ++target) {
						auto picture = [&](const char *kind) {
							if (!camera_pictures || !smooth || position != 1500 || target != 1) return;
							const auto path = std::string(dir) + "/replay-car-switch-view-" +
								std::to_string(view) + "-" + kind + ".png";
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						};
						const auto selected = replay.replay_camera_override();
						const auto baseline = model1_video_test::capture_replay_geometry(replay, now);
						picture("before");
						assert(game::vr::cycle_replay_target(replay, 1));
						model1_video_test::capture_replay_geometry(replay, now);
						picture("other");
						assert(game::vr::cycle_replay_target(replay, -1));
						const auto returned = model1_video_test::capture_replay_geometry(replay, now);
						picture("returned");
						assert(replay.replay_camera_override()->owner == selected->owner);
						assert(replay.replay_camera_override()->view == view);
						assert(returned == baseline);
						assert(input_replay::ram_hash(replay) == hash && cpu_calls == 0);
						assert(game::vr::cycle_replay_target(replay, 1));
						const auto direct = model1_video_test::capture_replay_geometry(replay, now);
						const auto fresh = replay.replay_camera_override();
						assert(replay.set_replay_camera(std::nullopt));
						assert(scenes.seek(position).empty());
						assert(replay.set_replay_camera(fresh));
						assert(model1_video_test::capture_replay_geometry(replay, now) == direct);
					}
				}
			}
		}
		game::vr::set_player_model_rivals(live, false);
		replay.sync_replay_render_settings(live);
		assert(replay.set_replay_camera(restart_camera));
		printf("VR replay car switching: camera, sky and model submissions match fresh scenes in arcade/smooth cockpit/external views (%s)\n",
			native ? "native" : "interpreter");
		{
			// FF7C40 rebuilds the cell mask between the arcade's car pass and its scenery: the
			// supplement must add exactly the cars the pass didn't draw, never a second or no body.
			replay.set_smooth(true);
			assert(replay.set_replay_camera(restart_camera));
			int lists = 0;
			for (size_t position = 2; position < scenes.length(); ++position) {
				assert(scenes.seek(position).empty());
				const uint8_t phase = replay.read8(0x501138);
				if (phase != 0x03 && phase != 0x14) continue;
				const auto bodies = model1_video_test::car_bodies(replay, double(replay.frame_number()) - 2);
				for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280) {
					if (!(replay.read32(car) & 0x80000000) || car == replay.read32(0x501320)) continue;
					const auto found = bodies.find(car);
					if (found == bodies.end() || found->second != 1)
						fprintf(stderr, "VR replay car bodies: record %06x has %d at position %zu\n",
							car, found == bodies.end() ? 0 : found->second, position);
					assert(found != bodies.end() && found->second == 1);
				}
				++lists;
			}
			assert(lists > 0 && cpu_calls == 0);
			printf("VR replay distant cars: one body per active rival in %d race lists (%s)\n", lists, native ? "native" : "interpreter");
		}
		{
			// A rival passes between the arcade's car pass and the draw-distance supplement: the
			// picture across it blends the one's place into the other's, not a jump to the newer.
			replay.set_smooth(true);
			int switches = 0;
			float worst = 0;
			for (uint32_t owner : targets) {
				auto camera = *restart_camera;
				camera.owner = owner;
				camera.view = 3;
				camera.cockpit = false;
				std::vector<std::array<float, 3>> at;
				std::vector<char> supplement;
				for (size_t position = 2; position < scenes.length(); ++position) {
					assert(scenes.seek(position).empty());
					assert(replay.set_replay_camera(camera));
					const uint8_t phase = replay.read8(0x501138);
					std::array<float, 3> car;
					bool copy = false;
					if (phase == 0x03 || phase == 0x14) replay.render_smooth(double(replay.frame_number()) - 1, false);
					if ((phase != 0x03 && phase != 0x14) || !model1_video_test::drawn_car(replay, owner, car, copy)) {
						at.clear();
						supplement.clear();
						continue;
					}
					at.push_back(car);
					supplement.push_back(copy);
					const size_t n = at.size();
					if (n < 3 || (supplement[n - 3] == supplement[n - 2] && supplement[n - 2] == supplement[n - 1])) continue;
					float bend = 0, step = 0;
					for (int k = 0; k < 3; k++) {
						bend += std::pow(at[n - 1][k] - 2 * at[n - 2][k] + at[n - 3][k], 2.0f);
						step += std::pow(at[n - 1][k] - at[n - 3][k], 2.0f);
					}
					if (std::sqrt(step) > 10) continue;   // (a car put back on the track)
					worst = std::max(worst, std::sqrt(bend));
					if (std::sqrt(bend) > 0.3f)
						fprintf(stderr, "VR replay rival switch: record %06x jumps %.2f at position %zu\n", owner, std::sqrt(bend), position);
					++switches;
				}
			}
			assert(switches > 0 && worst <= 0.3f && cpu_calls == 0);
			assert(replay.set_replay_camera(restart_camera));
			printf("VR replay rival switches: %d pictures across arcade/supplement switches, worst bend %.2f (%s)\n",
				switches, worst, native ? "native" : "interpreter");
		}
		int interpolated_rivals = 0;
		replay.set_smooth(true);
		for (size_t position : {300, 600, 900, 1200, 1500}) {
			assert(scenes.seek(position).empty());
			const auto hash = input_replay::ram_hash(replay);
			for (uint32_t owner : targets) {
				if (owner == replay.read32(0x501320)) continue;
				auto camera = *restart_camera;
				camera.owner = owner;
				assert(replay.set_replay_camera(camera));
				if (model1_video_test::check_followed_interpolation(replay,
					camera_pictures && !interpolated_rivals ? dir : nullptr)) ++interpolated_rivals;
				assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
			}
		}
		assert(interpolated_rivals > 0);
		assert(replay.set_replay_camera(restart_camera));
		printf("VR replay rival interpolation: %d moving samples at quarter/half/three-quarter frames (%s)\n",
			interpolated_rivals, native ? "native" : "interpreter");
		int reverse_samples = 0;
		game::vr::set_player_model_rivals(live, true);
		replay.sync_replay_render_settings(live);
		for (uint32_t owner : {0u, targets.back()})
			for (int view : {0, 1, 4, 5}) {
				const int previous_samples = reverse_samples;
				auto camera = *restart_camera;
				camera.owner = owner;
				camera.view = view;
				camera.cockpit = view == 1;
				assert(replay.set_replay_camera(camera));
				for (size_t position = 300; position < 308; ++position) {
					assert(scenes.seek(position).empty());
					if (!model1_video_test::has_reverse_pair(replay)) continue;
					const double frame = double(replay.frame_number()) - 1;
					for (double fraction : {0.25, 0.5, 0.75}) {
						const double now = frame - 1 + fraction;
						assert(scenes.seek(position - 1).empty());
						const auto forward_hash = input_replay::ram_hash(replay);
						const auto forward = model1_video_test::replay_motion(replay, now);
						assert(input_replay::ram_hash(replay) == forward_hash);
						const bool pictures = camera_pictures && owner && view == 0 && position == 301;
						if (pictures) {
							const auto path = std::string(dir) + "/replay-forward-fraction-" +
								std::to_string(int(fraction * 100)) + ".png";
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
						assert(scenes.seek(position).empty());
						const auto reverse_hash = input_replay::ram_hash(replay);
						const auto reverse = model1_video_test::replay_motion(replay, frame - (1 - fraction));
						for (size_t i = 0; i < forward.size(); ++i) {
							if (std::fabs(forward[i] - reverse[i]) >= 0.003f)
								fprintf(stderr, "VR reverse interpolation position %zu fraction %g component %zu: %g vs %g\n",
									position, fraction, i, forward[i], reverse[i]);
							assert(std::fabs(forward[i] - reverse[i]) < 0.003f);
						}
						assert(cpu_calls == 0 && input_replay::ram_hash(replay) == reverse_hash);
						if (pictures) {
							const auto path = std::string(dir) + "/replay-reverse-fraction-" +
								std::to_string(int(fraction * 100)) + ".png";
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
						++reverse_samples;
					}
				}
				assert(reverse_samples > previous_samples);
			}
		assert(reverse_samples > 0);
		assert(replay.set_replay_camera(restart_camera));
		game::vr::set_player_model_rivals(live, false);
		replay.sync_replay_render_settings(live);
		printf("VR replay reverse interpolation: %d fractional player/rival cockpit/external samples match forward motion (%s)\n",
			reverse_samples, native ? "native" : "interpreter");
		{
			const auto selected = replay.replay_camera_override();
			game::vr::set_player_model_rivals(live, true);
			replay.sync_replay_render_settings(live);
			for (uint32_t owner : {0u, targets.back()})
				for (int view : {0, 1, 4, 5})
					for (int direction : {-1, 1}) {
						auto camera = *selected;
						camera.owner = owner;
						camera.view = view;
						camera.cockpit = view == 1;
						assert(replay.set_replay_camera(camera));
						assert(scenes.seek(1500).empty());
						const auto hash = input_replay::ram_hash(replay);
						race_replay::playback_clock clock(60);
						clock.start(0);
						clock.set_direction(direction, 0);
						clock.update(12500000, false);
						const double frame = double(replay.frame_number()) - 1;
						const auto before = model1_video_test::replay_motion(replay,
							frame + clock.presentation_offset());
						if (camera_pictures && owner && view == 0 && direction == -1) {
							const auto path = std::string(dir) + "/replay-pause-before.png";
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
						bool paused = false;
						assert(race_replay::toggle_pause(scenes, clock, paused, 12500000).empty());
						clock.update(5000000000, paused);
						const auto after = model1_video_test::replay_motion(replay,
							frame + clock.presentation_offset());
						if (before != after)
							fprintf(stderr, "VR pause changed sky (%g,%g) to (%g,%g), direction %d\n",
								before[15], before[16], after[15], after[16], direction);
						assert(before == after);
						assert(paused && scenes.position() == 1500);
						if (camera_pictures && owner && view == 0 && direction == -1) {
							const auto path = std::string(dir) + "/replay-pause-after.png";
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
						assert(race_replay::toggle_pause(scenes, clock, paused, 5000000000).empty());
						assert(!paused && clock.direction() == 1);
						const auto resumed = model1_video_test::replay_motion(replay,
							frame + clock.presentation_offset());
						assert(resumed == before);
						assert(input_replay::ram_hash(replay) == hash && cpu_calls == 0);
					}
			assert(replay.set_replay_camera(selected));
			game::vr::set_player_model_rivals(live, false);
			replay.sync_replay_render_settings(live);
			printf("VR replay pause: fractional sky/camera/world held through forward/reverse pause and forward resumption (%s)\n",
				native ? "native" : "interpreter");
		}
		{
			const auto selected = replay.replay_camera_override();
			auto camera = *selected;
			camera.owner = targets.back();
			assert(replay.set_replay_camera(camera));
			replay.set_smooth(true);
			assert(scenes.seek(301).empty());
			model1_video_test::remove_replay_rigs(replay, camera.owner);
			std::shared_ptr<const model1::render_scene> missing_rival;
			size_t allocated = 0;
			assert(replay.capture_render_scene(missing_rival, allocated).empty());
			auto recording = std::make_shared<race_replay::race_recording>();
			recording->initial_scene = recorder.data().initial_scene;
			recording->frames.resize(310);
			for (size_t i = 0; i < recording->frames.size(); ++i) {
				recording->frames[i].number = recorder.data().frames[i].number;
				recording->frames[i].ram_hash = recorder.data().frames[i].ram_hash;
				recording->frames[i].scene = recorder.data().frames[i].scene;
			}
			recording->frames[300].scene = missing_rival;
			race_replay::race_player boundary(replay, recording, race_replay::race_player::mode::scenes);
			for (bool smooth : {false, true}) {
				replay.set_smooth(smooth);
				for (int speed : {-2, 0, 2}) {
					assert(boundary.start(310).empty());
					race_replay::playback_clock clock(60);
					clock.start(0);
					clock.change_speed(speed, 0);
					clock.set_direction(-1, 0);
					clock.update(2000000000, false);
					bool paused = false;
					assert(race_replay::rewind(boundary, replay, clock, paused).empty());
					assert(replay.drawing());
					assert(paused && boundary.position() == 302 && boundary.target() == 302);
					assert(!clock.due() && clock.fraction() == 0 && clock.direction() == -1);
					assert(replay.replay_camera_override()->owner == camera.owner);
					assert(race_replay::step_backward(boundary, replay, clock, 2000000000).empty());
					assert(boundary.position() == 302 && !clock.due());
					if (smooth) replay.render_smooth(double(replay.frame_number()) - 1, false);
					assert(replay.replay_camera_available());
					assert(game::vr::replay_target_label(replay).find("unavailable") == std::string::npos);
					assert(input_replay::ram_hash(replay) == recording->frames[301].ram_hash && cpu_calls == 0);
					if (camera_pictures && !speed) {
						const auto path = std::string(dir) + "/replay-rewind-boundary-" +
							(smooth ? "smooth.png" : "arcade.png");
						assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
					}
					assert(race_replay::toggle_pause(boundary, clock, paused, 2000000000).empty());
					assert(!paused && clock.direction() == 1 && boundary.position() == 302);
					camera.owner = 0;
					assert(replay.set_replay_camera(camera));
					clock.set_direction(-1, 2000000000);
					clock.update(120000000000, false);
					assert(race_replay::rewind(boundary, replay, clock, paused).empty());
					assert(boundary.position() == 0 && paused);
					camera.owner = targets.back();
					assert(replay.set_replay_camera(camera));
				}
			}
			replay.set_smooth(true);
			assert(scenes.seek(301).empty());
			model1_video_test::remove_replay_rigs(replay, camera.owner, true);
			assert(replay.capture_render_scene(recording->frames[300].scene, allocated).empty());
			assert(boundary.start(301).empty());
			const double now = double(replay.frame_number()) - 1;
			assert(replay.replay_camera_available_at(now));
			assert(!replay.replay_camera_available_at(now - 0.5));
			race_replay::playback_clock clock(60);
			clock.start(0);
			clock.set_direction(-1, 0);
			clock.update(8333334, false);
			bool paused = false;
			assert(!clock.due() && clock.fraction() > 0);
			assert(race_replay::rewind(boundary, replay, clock, paused).empty());
			assert(paused && boundary.position() == 301 && clock.fraction() == 0);
			assert(replay.replay_camera_available() && cpu_calls == 0);
			assert(input_replay::ram_hash(replay) == recording->frames[300].ram_hash);
			assert(replay.set_replay_camera(selected));
			assert(scenes.seek(900).empty());
			printf("VR rival rewind boundary: arcade/smooth, slow/normal/fast, skipped-frame holes and fractional history; zero CPU calls (%s)\n",
				native ? "native" : "interpreter");
		}
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (size_t position : {900, 300, 1500, 600, 900}) {
				assert(scenes.seek(position).empty());
				assert(replay.replay_camera_override()->owner == followed);
				for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT - 1; ++view) {
					assert(game::vr::cycle_replay_camera(replay));
					assert(!replay.replay_camera_override()->cockpit);
					const auto hash = input_replay::ram_hash(replay);
					if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
					else replay.redraw();
					assert(input_replay::ram_hash(replay) == hash);
				}
			}
		}
		for (size_t target = 1; target < targets.size(); ++target)
			assert(game::vr::cycle_replay_target(replay, 1));
		assert(replay.replay_camera_override()->owner == 0);
		bool player_cockpit = false;
		for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT; ++view) {
			assert(game::vr::cycle_replay_camera(replay));
			player_cockpit |= replay.replay_camera_override()->cockpit;
		}
		assert(player_cockpit);
		assert(game::vr::cycle_replay_target(replay, -1));
		assert(replay.replay_camera_override()->owner == targets.back());
		game::vr::set_player_model_rivals(live, true);
		assert(replay.sync_replay_render_settings(live));
		assert(!replay.sync_replay_render_settings(live));
		float minimum_steering = 1, maximum_steering = -1;
		float minimum_needle = 1, maximum_needle = -1;
		std::optional<std::array<float, 2>> cockpit_at_900;
		for (bool smooth : {false, true}) {
			replay.set_smooth(smooth);
			for (size_t position : {900, 300, 1500, 600, 900}) {
				assert(scenes.seek(position).empty());
				assert(replay_game->player_model_rivals);
				bool rival_cockpit = false;
				const auto hash = input_replay::ram_hash(replay);
				for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT; ++view) {
					assert(game::vr::cycle_replay_camera(replay));
					rival_cockpit |= replay.replay_camera_override()->cockpit;
					assert(replay.replay_camera_override()->owner == targets.back());
					if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
					else replay.redraw();
					if (replay.replay_camera_override()->cockpit) {
						const auto motion = model1_video_test::rival_cockpit_motion(replay);
						const float steering = motion[0];
						minimum_steering = std::min(minimum_steering, steering);
						maximum_steering = std::max(maximum_steering, steering);
						minimum_needle = std::min(minimum_needle, motion[1]);
						maximum_needle = std::max(maximum_needle, motion[1]);
						if (position == 900) {
							if (cockpit_at_900) assert(motion == *cockpit_at_900);
							else cockpit_at_900 = motion;
						}
						if (camera_pictures && (position == 300 || position == 1500)) {
							const auto path = std::string(dir) + "/replay-rival-cockpit-motion-" +
								std::to_string(position) + (smooth ? "-smooth.png" : "-arcade.png");
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
					}
					assert(input_replay::ram_hash(replay) == hash);
				}
				assert(rival_cockpit);
			}
		}
		assert(maximum_steering - minimum_steering > 0.005f);
		assert(maximum_needle - minimum_needle > 0.01f);
		printf("VR replay AI cockpit: %.2f degree steering span and moving instrument needle, repeatable seeks (%s)\n",
			(std::asin(maximum_steering) - std::asin(minimum_steering)) * (180 / 3.14159265358979323846),
			native ? "native" : "interpreter");
		{
			const auto selected = replay.replay_camera_override();
			for (bool smooth : {false, true})
				for (float aspect : {4.0f / 3, 16.0f / 9})
					for (int scale : {1, 2}) {
						replay.set_smooth(smooth);
						replay.set_aspect(aspect);
						replay.set_render_scale(scale);
						assert(scenes.seek(900).empty());
						const auto hash = input_replay::ram_hash(replay);
						for (uint32_t owner : {0u, targets.back()})
							for (int view : {0, 1, 4, 5})
								for (bool rear : {false, true}) {
									auto camera = *selected;
									camera.owner = owner;
									camera.view = view;
									camera.cockpit = view == 1;
									assert(replay.set_replay_camera(camera));
									replay.set_rear_view(rear);
									model1_video_test::check_replay_sky(replay);
									if (camera_pictures && smooth && aspect > 1.5f && scale == 2 && owner == targets.back()) {
										replay.render_smooth(double(replay.frame_number()) - 1);
										const auto path = std::string(dir) + "/replay-sky-wide-view-" +
											std::to_string(view) + (rear ? "-rear.png" : "-front.png");
										assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
									}
									assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
								}
						assert(replay.set_replay_camera(std::nullopt));
						model1_video_test::check_replay_sky(replay, false);
						assert(cpu_calls == 0 && input_replay::ram_hash(replay) == hash);
					}
			replay.set_aspect(4.0f / 3);
			replay.set_render_scale(1);
			assert(replay.set_replay_camera(selected));
			assert(scenes.seek(900).empty());
		}
		printf("VR replay sky: player/rival, cockpit/external/rear, 1x/2x, 4:3/wide panorama commands passed (%s)\n",
			native ? "native" : "interpreter");
		for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT && !replay.replay_camera_override()->cockpit; ++view)
			assert(game::vr::cycle_replay_camera(replay));
		assert(replay.replay_camera_override()->cockpit);
		assert(game::vr::cycle_replay_target(replay, 1));
		assert(!replay.replay_camera_override()->owner && replay.replay_camera_override()->cockpit);
		assert(game::vr::cycle_replay_target(replay, 1));
		assert(replay.replay_camera_override()->owner == targets[1] && replay.replay_camera_override()->cockpit);
		game::vr::set_player_model_rivals(live, false);
		assert(replay.sync_replay_render_settings(live));
		assert(!replay.replay_camera_override()->cockpit && replay.replay_camera_override()->view == 0);
		assert(!replay.sync_replay_render_settings(live));
		const auto reopen_hash = input_replay::ram_hash(replay);
		assert(game::vr::initialize_replay_camera(replay));
		assert(replay.replay_camera_override()->view == (replay.read8(0x501d02) & 3));
		assert(replay.replay_camera_override()->cockpit && !replay.replay_camera_override()->owner);
		assert(input_replay::ram_hash(replay) == reopen_hash);
		assert(replay.set_replay_camera(original_camera));
		replay.set_drawing(false);
		assert(cpu_calls == 0 && input_replay::ram_hash(live) == live_hash);
		{
			const auto selected = replay.replay_camera_override();
			const bool motion = replay.smooth();
			for (bool smooth : {false, true}) {
				replay.set_smooth(smooth);
				for (int step = 0; step < game::replay_camera_rig::VIEW_COUNT; ++step) {
					assert(game::vr::cycle_replay_camera(replay));
					if (replay.replay_camera_override()->cockpit) continue;
					assert(scenes.seek(900).empty());
					assert(replay.read32(0x501a28) == 2);
					replay.set_rear_view(false);
					const auto hash = input_replay::ram_hash(replay);
					model1_video_test::check_player_wheels(replay);
					assert(replay.replay_camera_available() && cpu_calls == 0);
					assert(input_replay::ram_hash(replay) == hash);
					if (camera_pictures) {
						const auto path = std::string(dir) + "/replay-cockpit-to-external-" +
							std::to_string(replay.replay_camera_override()->view) +
							(smooth ? "-smooth.png" : "-arcade.png");
						assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
					}
				}
			}
			replay.set_smooth(motion);
			assert(replay.set_replay_camera(selected));
			assert(scenes.seek(900).empty());
		}
		if (camera_pictures) {
			replay.set_drawing(true);
			{
				const auto selected = replay.replay_camera_override();
				assert(replay.set_replay_camera(std::nullopt));
				assert(scenes.seek(900).empty());
				replay.render_smooth(double(replay.frame_number()) - 1);
				const std::string path = std::string(dir) + "/replay-recorded-cockpit.png";
				assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				assert(replay.set_replay_camera(selected));
			}
			{
				const auto selected = replay.replay_camera_override();
				model1::replay_camera cockpit = *selected;
				cockpit.owner = 0;
				assert(replay.set_replay_camera(cockpit));
				for (int i = 0; i < game::replay_camera_rig::VIEW_COUNT && !replay.replay_camera_override()->cockpit; ++i)
					assert(game::vr::cycle_replay_camera(replay));
				assert(replay.replay_camera_override()->cockpit);
				for (bool smooth : {false, true}) {
					replay.set_smooth(smooth);
					for (int steering : {-32, 0, 32}) {
						assert(scenes.seek(2).empty());
						assert(replay.read32(0x501a28) != 2);
						replay.write32(0x501060, uint32_t(steering));
						replay.write8(replay.read32(0x501320) + 0x1ac, 6);
						std::shared_ptr<const model1::render_scene> fixture;
						size_t allocated = 0;
						assert(replay.capture_render_scene(fixture, allocated).empty());
						assert(replay.load_render_scene(*fixture).empty());
						const auto hash = input_replay::ram_hash(replay);
						if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
						else replay.redraw();
						assert(replay.replay_camera_available() && cpu_calls == 0);
						assert(input_replay::ram_hash(replay) == hash);
						const std::string path = std::string(dir) + "/replay-player-cockpit-" +
							std::to_string(steering) + (smooth ? "-smooth.png" : "-arcade.png");
						assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
					}
				}
				assert(replay.set_replay_camera(selected));
				assert(scenes.seek(900).empty());
			}
			for (int camera = 0; camera < game::replay_camera_rig::VIEW_COUNT; ++camera) {
				assert(game::vr::cycle_replay_camera(replay));
				assert(scenes.seek(900).empty());
				replay.render_smooth(double(replay.frame_number()) - 1);
				const std::string path = std::string(dir) + "/replay-scene-" + std::to_string(camera) + ".png";
				assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			}
			const auto player_camera = replay.replay_camera_override();
			for (int direction : {1, -1}) {
				assert(replay.set_replay_camera(player_camera));
				assert(game::vr::cycle_replay_target(replay, direction));
				const auto car = (replay.replay_camera_override()->owner - 0x400d00) / 0x280 + 1;
				for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT - 1; ++view) {
					assert(game::vr::cycle_replay_camera(replay));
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
			game::vr::set_player_model_rivals(live, true);
			assert(replay.sync_replay_render_settings(live));
			for (int direction : {1, -1}) {
				assert(replay.set_replay_camera(player_camera));
				assert(game::vr::cycle_replay_target(replay, direction));
				const auto car = (replay.replay_camera_override()->owner - 0x400d00) / 0x280 + 1;
				for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT; ++view) {
					assert(game::vr::cycle_replay_camera(replay));
					assert(scenes.seek(900).empty());
					replay.render_smooth(double(replay.frame_number()) - 1);
					const std::string path = std::string(dir) + "/replay-follow-player-car-" + std::to_string(car) +
						"-view-" + std::to_string(replay.replay_camera_override()->view) + ".png";
					assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				}
				for (int view = 0; view < game::replay_camera_rig::VIEW_COUNT && !replay.replay_camera_override()->cockpit; ++view)
					assert(game::vr::cycle_replay_camera(replay));
				assert(replay.replay_camera_override()->cockpit);
				replay.set_smooth(false);
				assert(scenes.seek(900).empty());
				replay.redraw();
				const std::string arcade = std::string(dir) + "/replay-follow-player-car-" + std::to_string(car) + "-arcade.png";
				assert(write_png(arcade.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
				replay.set_smooth(true);
				assert(scenes.seek(900).empty());
			}
			replay.set_raytrace_shadows(true);
			replay.set_raytrace_reflections(true);
			replay.render_smooth(double(replay.frame_number()) - 1);
			const std::string detailed_traced = std::string(dir) + "/replay-follow-player-raytrace.png";
			assert(write_png(detailed_traced.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
			replay.set_raytrace_shadows(false);
			replay.set_raytrace_reflections(false);
			// A separate scene fixture exercises nonzero recorded steering without altering the race.
			for (int steering : {-0x800, 0x800}) {
				assert(scenes.seek(900).empty());
				const auto selected = *replay.replay_camera_override();
				assert(selected.owner);
				replay.write16(selected.owner + 0x162, uint16_t(steering));
				replay.write32(selected.owner + 0x10d, uint32_t(steering < 0 ? -32 * 256 : 32 * 256));
				std::shared_ptr<const model1::render_scene> turning;
				size_t allocated = 0;
				assert(replay.capture_render_scene(turning, allocated).empty());
				const auto hash = input_replay::ram_hash(replay);
				for (bool smooth : {false, true}) {
					replay.set_smooth(smooth);
					assert(replay.load_render_scene(*turning).empty());
					for (int view : {0, 1, 3}) {
						for (int i = 0; i < game::replay_camera_rig::VIEW_COUNT && replay.replay_camera_override()->view != view; ++i)
							assert(game::vr::cycle_replay_camera(replay));
						assert(replay.replay_camera_override()->view == view);
						for (bool rear : {false, true}) {
							replay.set_rear_view(rear);
							if (smooth) replay.render_smooth(double(replay.frame_number()) - 1);
							else replay.redraw();
							assert(replay.replay_camera_available());
							assert(input_replay::ram_hash(replay) == hash && cpu_calls == 0);
							const std::string path = std::string(dir) + "/replay-wheel-" +
								(steering < 0 ? "left" : "right") + "-" + (smooth ? "smooth" : "arcade") +
								"-view-" + std::to_string(view) + (rear ? "-rear.png" : "-front.png");
							assert(write_png(path.c_str(), replay.frame().data(), replay.frame_w(), replay.frame_h()));
						}
					}
				}
				replay.set_rear_view(false);
			}
			replay.set_smooth(true);
			assert(scenes.seek(900).empty());
			game::vr::set_player_model_rivals(live, false);
			assert(replay.sync_replay_render_settings(live));
			assert(replay.set_replay_camera(player_camera));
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
	reverse_clock.change_speed(-1, 100000000);
	for (int direction : {-1, 1}) {
		for (int press = 0; press < 2; ++press) {
			assert(race_replay::set_direction(player, reverse_clock, reverse_paused, direction, 100000000).empty());
			assert(!reverse_paused && player.position() == 145 && player.target() == 145);
			assert(reverse_clock.direction() == direction && reverse_clock.speed() == 0.5);
		}
	}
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

static void linked_replay_with_roms(const char *dir, bool native, bool wheels_only = false)
{
	std::array<std::unique_ptr<model1>, 2> machines;
	std::array<rec::context, 2> runtimes;
	rec::hints map;
	if (native) assert(map.read("assets/games/vr/vr_map.txt"));
	for (int p = 0; p < 2; p++) {
		machines[p] = std::make_unique<model1>(load_regions(dir, game::vr::ID));
		auto &machine = *machines[p];
		machine.set_drawing(false);
		if (wheels_only) machine.set_smooth(true);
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
	machines[0]->set_drawing(true);
	inputs();
	pair.run_frame();
	for (auto &machine : machines) machine->m_audio_out.clear();
	if (wheels_only) {
		for (int i = 0; i < 120; ++i) {
			inputs();
			pair.run_frame();
			for (auto &machine : machines) machine->m_audio_out.clear();
		}
		for (bool enabled : {false, true}) {
			game::vr::set_player_model_rivals(*machines[0], enabled);
			for (bool smooth : {false, true}) {
				machines[0]->set_smooth(smooth);
				const auto hash = input_replay::ram_hash(*machines[0]);
				model1_video_test::check_all_rival_wheels(*machines[0], enabled, true);
				assert(input_replay::ram_hash(*machines[0]) == hash);
			}
		}
		puts("VR linked rival wheels: player and AI rivals retain one appropriate wheel set");
		return;
	}
	model1::simulation_state checkpoint;
	assert(machines[0]->save_simulation_state(checkpoint, true));
	auto live_game = std::dynamic_pointer_cast<game::vr::gameplay_state>(machines[0]->game_state());
	assert(live_game);
	const auto gameplay = *live_game;
	race_replay::race_recorder recorder(*machines[0], race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::scenes_and_simulation);
	assert(recorder.start().empty());
	race_replay::race_recorder scenes_only(*machines[0], race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::scenes);
	assert(scenes_only.start().empty());
	std::vector<std::vector<game::replay_tiles>> recorded_standings;
	for (int i = 0; i < 180; i++) {
		if (i == 90) assert(pair.retire(*machines[1], game::vr::retire_local_snapshot));
		inputs();
		assert(recorder.begin_frame().empty());
		assert(scenes_only.begin_frame().empty());
		pair.run_frame();
		assert(recorder.end_frame().empty());
		assert(scenes_only.end_frame().empty());
		assert(recorder.data().frames.back().sound_commands == scenes_only.data().frames.back().sound_commands);
		if (i == 0 || i == 45 || i == 89)
			recorded_standings.push_back(game::vr::replay_standings_tiles(*machines[0]));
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
	scenes_only.stop();
	assert(machines[0]->replay_sound_command_observers.size() == 1);
	assert(machines[0]->replay_link_observer && machines[0]->replay_sound_observer);
	recorder.stop();
	assert(machines[0]->replay_sound_command_observers.empty());
	assert(!scenes_only.data().restore && scenes_only.data().checkpoints.empty());
	for (const auto &recorded : scenes_only.data().frames) assert(!recorded.simulation);
	const auto &recorded_input = scenes_only.data().frames.front().analog_input;
	assert(recorded_input[0] == 0x80 && recorded_input[1] == 0xff && recorded_input[2] == 0x30);
	const auto live_hash = input_replay::ram_hash(*machines[0]);
	const auto peer_hash = input_replay::ram_hash(*machines[1]);
	const auto live_ticks = machines[0]->link()->ticks();
	const auto peer_ticks = machines[1]->link()->ticks();
	auto scene_regions = load_regions(dir, game::vr::ID);
	scene_regions.replay_presentation = true;
	model1 scene_viewer(std::move(scene_regions));
	int scene_cpu_calls = 0;
	scene_viewer.run_cpu = [&](int) { ++scene_cpu_calls; };
	race_replay::race_player scene_player(scene_viewer, scenes_only.share(), race_replay::race_player::mode::scenes);
	assert(scene_player.start(1).empty());
	const auto *scene_input = scene_player.analog_input_at(scene_player.position());
	assert(scene_input && *scene_input == recorded_input);
	for (size_t i = 0; i < recorded_standings.size(); i++) {
		const size_t position = std::array<size_t, 3>{1, 46, 90}[i];
		assert(scene_player.seek(position).empty());
		const auto hash = input_replay::ram_hash(scene_viewer);
		assert(recorded_standings[i].size() == 5);
		assert(game::vr::replay_standings_tiles(scene_viewer) == recorded_standings[i]);
		assert(scene_cpu_calls == 0 && input_replay::ram_hash(scene_viewer) == hash);
	}
	auto replay_regions = load_regions(dir, game::vr::ID);
	replay_regions.replay_presentation = true;
	model1 replay(std::move(replay_regions));
	replay.set_drawing(false);
	replay.enable_link({}, true);
	rec::context replay_runtime;
	int cpu_calls = 0;
	if (native) {
		replay_runtime.attach(replay.cpu(), "vr");
		assert(rec::build_native(replay.maincpu_rom(), map));
		replay.run_cpu = [&](int cycles) { ++cpu_calls; replay_runtime.run(cycles); };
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
		if (index < 90) {
			const auto hash = input_replay::ram_hash(replay);
			const int before = cpu_calls;
			const auto standings = game::vr::replay_standings_tiles(replay);
			assert(standings.size() == 5);
			for (uint32_t car : {0x400d00u, 0x400f80u}) {
				const auto panel = game::vr::replay_car_panel_tiles(replay, car);
				const auto name = std::find_if(panel.begin(), panel.end(), [](const auto &t) {
					return t.col == 44 && t.row == 31;
				});
				const unsigned rank = replay.read8(car + 0x1b0) & 7;
				assert(rank < 2 && name != panel.end());
				assert(standings[2 + rank * 2].entries.front() == name->entries.front());
			}
			assert(cpu_calls == before && input_replay::ram_hash(replay) == hash);
		}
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

static void replay_session_checks(model1 &live, replay_support &source, bool simulation)
{
	const auto recording = source.race_recording(false);
	assert(recording && !recording->frames.empty());
	const auto hash = input_replay::ram_hash(live);
	const auto number = live.frame_number();
	const size_t length = recording->frames.size();
	auto session = source.create_replay_session(live);
	assert(!source.race_recording(true));
	assert(!session->start(false, false, 0, false, true).empty());
	assert(!session->machine() && !session->player());
	assert(bool(live.replay_sound_observer) == simulation);
	assert(!session->update(0, 0).empty());
	assert(session->start(true, true, 0, false, true).empty());
	model1_video_test::check_camera_inputs(*session->machine(), live);
	assert(session->instant() && session->paused());
	assert(!session->frame_stepping());
	assert(session->player()->recording() == recording.get() && !session->player()->recording()->metadata);
	assert(session->player()->position() == length);
	assert(session->start(false, true, 0, false, true) == "replay is already active");
	session->machine()->run_cpu = [](int) { assert(false && "replay session must not run the CPU"); };
	session->set_hud_visible(false);
	assert(!session->machine()->replay_overlay_visible());
	session->set_hud_visible(true);
	assert(session->machine()->replay_overlay_visible());
	const std::array<int16_t, 8> analog{128, 48, 48, -1, -1, -1, -1, -1};
	const auto camera = session->machine()->replay_camera_override();
	assert(camera && session->input_indicators(analog));
	auto rival = *camera;
	const uint32_t player = session->machine()->read32(0x501320);
	rival.owner = player == 0x400d00 ? 0x400f80 : 0x400d00;
	assert(session->machine()->set_replay_camera(rival));
	assert(!session->input_indicators(analog));
	assert(session->machine()->set_replay_camera(camera));
	assert(session->input_indicators(analog));
	assert(!live.replay_sound_observer);
	assert(session->set_direction(1, 0).empty());
	assert(session->paused() && !session->frame_stepping());
	assert(session->set_direction(-1, 0).empty());
	assert(session->update(100000000, 0).empty());
	assert(!session->paused() && session->player()->position() + 1 < length);
	const auto unchanged_reverse = session->clock().presentation_offset();
	assert(session->set_direction(-1, 105000000).empty());
	assert(session->clock().presentation_offset() == unchanged_reverse);
	const auto reverse_position = session->player()->position();
	const auto reverse_offset = session->clock().presentation_offset();
	assert(session->update(5000000000, 0, true, true).empty());
	assert(session->player()->position() == reverse_position && !session->paused());
	assert(session->clock().presentation_offset() == reverse_offset);
	assert(session->update(5100000000, 0).empty());
	assert(session->player()->position() < reverse_position);
	session->change_speed(-1, 5100000000);
	assert(session->clock().speed() == 0.5);
	assert(session->restart(5100000000).empty());
	assert(!session->paused() && session->player()->position() == 0);
	assert(session->clock().speed() == 0.5);
	assert(session->update(5200000000, 0).empty());
	const auto unchanged_forward = session->clock().presentation_offset();
	assert(session->set_direction(1, 5205000000).empty());
	assert(session->clock().presentation_offset() == unchanged_forward);
	const auto forward_position = session->player()->position();
	const auto forward_offset = session->clock().presentation_offset();
	assert(session->update(25000000000, 0, true, true).empty());
	assert(session->player()->position() == forward_position && !session->paused());
	assert(session->clock().presentation_offset() == forward_offset);
	assert(session->update(25100000000, 0).empty());
	assert(session->player()->position() > forward_position);
	assert(session->restart(25100000000).empty());
	session->pause(25100000000);
	assert(session->step(1, 25100000000).empty());
	assert(session->paused() && session->player()->position() == 1);
	assert(session->step(-1, 25100000000).empty());
	assert(session->paused() && session->player()->position() == 0);
	assert(session->step(1, 25100000000).empty());
	assert(session->paused() && session->player()->position() == 1);
	assert(session->update(30000000000, 0, true, true).empty());
	assert(session->paused() && session->player()->position() == 1);
	assert(session->toggle_pause(30000000000).empty());
	assert(session->update(1000100000000ull, 0).empty());
	assert(session->paused() && session->player()->position() == length);
	assert(!session->frame_stepping());
	assert(session->update(1010100000000ull, 0).empty());
	assert(session->set_direction(1, 1010100000000ull).empty());
	assert(session->paused() && !session->frame_stepping() && session->player()->position() == length);
	assert(session->set_direction(-1, 1010100000000ull).empty());
	assert(!session->paused());
	assert(session->update(1010200000000ull, 0).empty());
	assert(session->player()->position() + 1 < length);
	assert(session->update(2010200000000ull, 0).empty());
	assert(session->paused() && !session->frame_stepping() && session->player()->position() == 0);
	assert(session->update(2020200000000ull, 0).empty());
	assert(session->set_direction(-1, 2020200000000ull).empty());
	assert(session->paused() && !session->frame_stepping() && session->player()->position() == 0);
	assert(session->set_direction(1, 2020200000000ull).empty());
	assert(session->update(2020300000000ull, 0).empty());
	assert(!session->paused() && session->player()->position() > 1 && session->player()->position() < length);
	session->pause(2020300000000ull);
	assert(session->frame_stepping());
	const auto paused_position = session->player()->position();
	assert(session->step(-1, 2020300000000ull).empty());
	assert(session->frame_stepping() && session->player()->position() == paused_position - 1);
	{
		const size_t hole = length / 2;
		auto altered = std::make_shared<race_replay::race_recording>();
		altered->initial_scene = recording->initial_scene;
		altered->frames.resize(length);
		for (size_t i = 0; i < length; ++i) {
			altered->frames[i].number = recording->frames[i].number;
			altered->frames[i].ram_hash = recording->frames[i].ram_hash;
			altered->frames[i].scene = recording->frames[i].scene;
		}
		race_replay::race_player scratch(*session->machine(), recording, race_replay::race_player::mode::scenes);
		assert(scratch.start(hole + 1).empty());
		const auto targets = session->machine()->replay_camera_targets();
		assert(!targets.empty());
		const auto owner = targets.back();
		model1_video_test::remove_replay_rigs(*session->machine(), owner);
		size_t allocated = 0;
		assert(session->machine()->capture_render_scene(altered->frames[hole].scene, allocated).empty());
		struct boundary_source final : replay_support {
			std::shared_ptr<const race_replay::race_recording> data;
			std::string error;
			bool replay_available() const override { return true; }
			bool instant_replay_available() const override { return true; }
			bool replay_enabled() const override { return true; }
			std::unique_ptr<replay_session> create_replay_session(model1 &machine) override
				{ return game::vr::make_replay_session(machine, *this); }
			void begin_race_record_frame() override {}
			std::shared_ptr<const race_replay::race_recording> race_recording(bool) const override { return data; }
			void freeze_race_recording() override {}
			void resume_race_recording() override {}
			bool restore_race_recording(model1 &) const override { return false; }
			const std::string &race_recording_error() const override { return error; }
		} boundary;
		boundary.data = altered;
		auto held = boundary.create_replay_session(live);
		assert(held->start(true, true, 0, false, true).empty());
		auto selected = *held->machine()->replay_camera_override();
		selected.owner = owner;
		assert(held->machine()->set_replay_camera(selected));
		assert(held->set_direction(-1, 0).empty());
		assert(held->update(10000000000ull, 0).empty());
		assert(held->paused() && !held->frame_stepping() && held->player()->position() == hole + 2);
		assert(held->set_direction(1, 10000000000ull).empty());
		assert(held->update(10100000000ull, 0).empty());
		assert(!held->paused() && held->player()->position() > hole + 3);
		assert(held->set_direction(-1, 10100000000ull).empty());
		assert(held->update(10300000000ull, 0).empty());
		assert(held->paused() && !held->frame_stepping() && held->player()->position() == hole + 2);
		selected.owner = 0;
		assert(held->machine()->set_replay_camera(selected));
		assert(held->set_direction(-1, 10300000000ull).empty());
		assert(held->update(110300000000ull, 0).empty());
		assert(held->paused() && !held->frame_stepping() && held->player()->position() == 0);
	}
	session->stop();
	assert(!session->machine() && !session->player());
	assert(bool(live.replay_sound_observer) == simulation);
	assert(session->start(false, true, 0, false, true).empty());
	assert(session->instant() && !session->paused() && session->player()->position() == 0);
	session->stop();
	session->stop();
	assert(input_replay::ram_hash(live) == hash && live.frame_number() == number);
	assert(recording->frames.size() == length);
	puts("VR replay session: pause, rewind, speed, restart, step, end and recording resumption; unchanged live RAM");
}

static void race_menu_policy(const char *dir)
{
	model1 machine(load_regions(dir, game::vr::ID));
	auto host = make_game_host();
	assert(!host->in_active_race());
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	host->start(context);
	for (const auto [phase, racing] : {
		std::pair{0x03, false}, std::pair{0x10, false}, std::pair{0x11, false},
		std::pair{0x12, true}, std::pair{0x13, true}, std::pair{0x14, true},
		std::pair{0x15, false}, std::pair{0x1c, false}}) {
		machine.work_ram()[0x1138] = phase;
		assert(host->in_active_race() == racing);
	}
	puts("VR race menu policy: countdown and race phases only");
}

static void qualifying_replay_with_roms(const char *dir)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	machine.enable_sound();
	auto host = make_game_host();
	bool pc_mode = false;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	if (const char *directory = std::getenv("M1_STAGED_TEST_DIR")) context.data_dir = directory;
	const bool no_recording = std::getenv("M1_STAGED_BENCH_NO_RECORDING");
	context.race_replay_enabled = !no_recording;
	host->start(context);
	machine.reset();
	rec::context runtime;
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	runtime.attach(machine.cpu(), "vr");
	assert(rec::build_native(machine.maincpu_rom(), map));
	machine.run_cpu = [&](int cycles) { runtime.run(cycles); };
	auto play = game::make_auto_play(game::vr::ID, "qualifying", 12345, false);
	assert(play);
	std::shared_ptr<const race_replay::race_recording> finished;
	auto deadline = std::chrono::steady_clock::now();
	size_t missed_frames = 0, sampled_peak_footprint = 0;
	double worst_frame_ms = 0;
	const char *limit_setting = std::getenv("M1_STAGED_TEST_FRAME_LIMIT");
	const int limit = limit_setting ? std::atoi(limit_setting) : 26000;
	assert(limit > 0 && limit <= 26000);
	for (int frame = 1; frame <= limit; ++frame) {
		const auto frame_started = std::chrono::steady_clock::now();
		assert(input_replay::apply(machine, play->frame(frame, machine)).empty());
		host->before_frame();
		host->replay()->begin_race_record_frame();
		machine.run_frame();
		machine.m_audio_out.clear();
		host->after_frame();
		if (std::getenv("M1_STAGED_BENCH_PROGRESS") && frame % 120 == 0) {
			const auto recording = host->replay()->race_recording(false);
			fprintf(stderr, "BENCH_PROGRESS %d %zu\n", frame, recording ? recording->frames.size() : 0);
		}
		if (std::getenv("M1_STAGED_TEST_PACE")) {
			const double duration = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - frame_started).count();
			worst_frame_ms = std::max(worst_frame_ms, duration);
			if (duration > 1000.0 / 60) ++missed_frames;
			if (frame % 60 == 0) {
				if (const auto memory = replay_profile_memory(); memory && memory->footprint)
					sampled_peak_footprint = std::max(sampled_peak_footprint, *memory->footprint);
			}
			if (std::getenv("M1_STAGED_TEST_PACE_RECORDING_ONLY") &&
				(no_recording ? frame < 6337 : !host->replay()->race_recording(false)))
				deadline = std::chrono::steady_clock::now();
			else {
				deadline += std::chrono::microseconds(16667);
				std::this_thread::sleep_until(deadline);
			}
		}
		const auto &error = host->replay()->race_recording_error();
		if (!error.empty()) {
			fprintf(stderr, "Qualifying replay failed at frame %d, phase %02x: %s\n",
				frame, machine.work_ram()[0x1138], error.c_str());
			if (std::getenv("M1_STAGED_BENCH_PROGRESS")) std::exit(2);
			assert(error.empty());
		}
		if (auto recording = host->replay()->race_recording(true); recording && !finished)
			finished = std::move(recording);
		if (finished && game::vr::in_attract_mode(machine)) {
			assert(finished->metadata && finished->metadata->laps == 5);
			assert(host->replay()->race_recording(true) == finished);
			const auto directory = std::filesystem::temp_directory_path() /
				("m1-vr-qualifying-replay-test-" +
					std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
			std::filesystem::path saved;
			if (std::getenv("M1_STAGED_BENCH_PROGRESS"))
				fprintf(stderr, "BENCH_SAVE_START %d %zu\n", frame, finished->frames.size());
			assert(race_replay_file::save_file(machine, *finished, directory, saved).empty());
			if (std::getenv("M1_STAGED_BENCH_PROGRESS"))
				fprintf(stderr, "BENCH_SAVE_END %d %zu\n", frame, finished->frames.size());
			std::vector<race_replay_file::catalog_entry> catalog;
			std::vector<std::string> errors;
			assert(race_replay_file::list_files(directory, catalog, errors).empty());
			assert(errors.empty() && catalog.size() == 1 && catalog[0].path == saved &&
				catalog[0].metadata.race == *finished->metadata);
			if (const char *profile_copy = std::getenv("M1_REPLAY_PROFILE_COPY")) {
				assert(std::filesystem::copy_file(saved, profile_copy));
				fprintf(stderr, "REPLAY_PROFILE_COPY %s\n", profile_copy);
			}
			assert(replay_file_store::remove(saved).empty());
			std::error_code cleanup;
			assert(std::filesystem::remove(directory, cleanup) && !cleanup);
			if (std::getenv("M1_STAGED_TEST_PACE"))
				printf("VR staged host: frames=%d over_16.67ms=%zu worst_frame_ms=%.3f sampled_peak_footprint_mib=%.1f\n",
					frame, missed_frames, worst_frame_ms, sampled_peak_footprint / (1024.0 * 1024.0));
			puts("VR qualifying replay: five-lap sound recording, retention and save passed");
			return;
		}
		if (frame == limit && limit < 26000) {
			if (no_recording) {
				printf("VR host without recording: frames=%d over_16.67ms=%zu worst_frame_ms=%.3f sampled_peak_footprint_mib=%.1f\n",
					frame, missed_frames, worst_frame_ms, sampled_peak_footprint / (1024.0 * 1024.0));
				return;
			}
			const auto recording = host->replay()->race_recording(false);
			assert(recording && !recording->frames.empty());
			printf("VR staged host: frames=%d recorded=%zu over_16.67ms=%zu worst_frame_ms=%.3f sampled_peak_footprint_mib=%.1f\n",
				frame, recording->frames.size(), missed_frames, worst_frame_ms,
				sampled_peak_footprint / (1024.0 * 1024.0));
			return;
		}
	}
	assert(false && "qualifying replay did not finish and return to attract");
}

static void race_restart_with_roms(const char *dir, bool native, bool camera_pictures, bool simulation = true,
	bool session_only = false, bool file_only = false)
{
	model1 machine(load_regions(dir, game::vr::ID));
	rec::context runtime;
	machine.set_drawing(false);
	if (file_only) {
		machine.enable_sound();
		machine.set_effects_recording(true);
	}
	auto host = make_game_host();
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	context.race_replay_enabled = true;
	context.race_replay_verify_simulation = simulation;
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
	uint64_t previous_hash = 0;
	std::map<uint64_t, std::vector<int16_t>> live_audio;
	for (int frame = 1; frame <= 20000; frame++) {
		const auto input = play->frame(frame, machine);
		for (size_t port = 0; port < input.pressed.size(); port++)
			machine.m_inputs[port] = uint8_t(~input.pressed[port]);
		for (size_t channel = 0; channel < input.analog.size(); channel++)
			if (input.analog[channel] >= 0)
				assert(machine.set_analog_input(int(channel), uint8_t(input.analog[channel])));
		host->before_frame();
		host->replay()->begin_race_record_frame();
		machine.run_frame();
		if (file_only) {
			live_audio.emplace(machine.frame_number() - 1, std::move(machine.m_audio_effects_out));
			machine.m_audio_out.clear();
		}
		host->after_frame();
		const int phase = machine.work_ram()[0x1138];
		if (phase == 0x13) saw_transition = true;
		if (restarts < 2 && phase == 0x14 && ++racing == 60) {
			assert(saw_transition);
			const auto recording = host->replay()->race_recording(false);
			assert(recording && !recording->frames.empty());
			if (!restarts) {
				replay_session_checks(machine, *host->replay(), simulation);
				if (session_only) return;
				if (!simulation) {
					assert(!recording->restore && recording->checkpoints.empty());
					for (const auto &recorded : recording->frames) assert(!recorded.simulation);
					assert(!machine.replay_sound_observer && !machine.replay_link_observer);
					auto regions = load_regions(dir, game::vr::ID);
					regions.replay_presentation = true;
					model1 viewer(std::move(regions));
					assert(!host->replay()->restore_race_recording(viewer));
					race_replay::race_player player(viewer, recording, race_replay::race_player::mode::verified_simulation);
					assert(player.start(0) == "replay simulation data is unavailable");
					assert(race_replay::replay_race_frame(viewer, recording->frames.front()) ==
						"replay simulation data is unavailable");
					auto corrupted = std::make_shared<race_replay::race_recording>();
					corrupted->initial_scene = recording->initial_scene;
					corrupted->frames.emplace_back();
					auto &bad = corrupted->frames.back();
					bad.number = recording->frames.front().number;
					bad.scene = recording->frames.front().scene;
					bad.ram_hash = recording->frames.front().ram_hash ^ 1;
					race_replay::race_player scene_player(viewer, corrupted, race_replay::race_player::mode::scenes);
					assert(scene_player.start(1) == "replay scene differs from the recording");
					bad.ram_hash ^= 1;
					++bad.number;
					assert(scene_player.start(1) == "replay scene differs from the recording");
					frozen_frames = recording->frames.size();
				} else {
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
					assert(host->replay()->restore_race_recording(shadow));
					if (native) shadow_runtime.reset_run_state();
					for (const auto &recorded : recording->frames) {
						const auto error = race_replay::replay_race_frame(shadow, recorded);
						if (!error.empty()) fprintf(stderr, "VR host replay: %s\n", error.c_str());
						assert(error.empty());
					}
				}
			}
			if (!simulation) continue;
			assert(host->quick_restart_race());
			assert(!host->replay()->race_recording(false));
			assert(machine.work_ram()[0x1138] == 0x12);
			if (++restarts == 2) {
				printf("VR real-ROM countdown and repeated race restart passed (%s)\n",
					native ? "native" : "interpreter");
			}
			racing = 0;
			saw_transition = false;
		}
		if (!simulation && !file_only && racing == 400) {
			const auto recording = host->replay()->race_recording(false);
			assert(recording && recording->frames.size() > frozen_frames);
			assert(!recording->restore && recording->checkpoints.empty());
			for (const auto &recorded : recording->frames) assert(!recorded.simulation);
			assert(!machine.replay_sound_observer && !machine.replay_link_observer);
			puts("VR host scene-only recording: playback, integrity and resume passed");
			return;
		}
		if (file_only && host->replay()->race_recording(true)) {
			const auto recording = host->replay()->race_recording(true);
			assert(recording->frames.size() > 1000);
			race_replay::race_recording finished;
			finished.initial_scene = recording->initial_scene;
			finished.metadata = recording->metadata.value_or(race_replay::race_metadata{1700000000, 100, 300, 0, 1, 3});
			finished.cheats_used = recording->cheats_used;
			finished.sound_checkpoints = recording->sound_checkpoints;
			for (const auto &frame : recording->frames) {
				race_replay::replay_frame copy;
				copy.number = frame.number;
				copy.ram_hash = frame.ram_hash;
				copy.analog_input = frame.analog_input;
				copy.sound_commands = frame.sound_commands;
				copy.music_volume = frame.music_volume;
				copy.effects_volume = frame.effects_volume;
				copy.scene = frame.scene;
				finished.frames.push_back(std::move(copy));
			}
			const auto directory = std::filesystem::temp_directory_path() /
				("m1-vr-full-replay-test-" +
					std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
			auto snapshot = std::make_shared<race_replay::race_recording>(std::move(finished));
			race_replay_file::background_save saving;
			auto incomplete = std::make_shared<race_replay::race_recording>();
			incomplete->metadata = snapshot->metadata;
			assert(saving.start(machine, incomplete, directory).empty());
			std::string result;
			while (!saving.poll(result)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			assert(result.find("Could not save replay: replay recording is incomplete") == 0);
			const auto save_started = std::chrono::steady_clock::now();
			assert(saving.start(machine, snapshot, directory).empty());
			assert(saving.start(machine, snapshot, directory) == "a replay save is already in progress");
			machine.run_frame();
			const auto hash = input_replay::ram_hash(machine);
			while (!saving.poll(result)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			if (result.rfind("Replay saved: ", 0) != 0) fprintf(stderr, "Full race replay save failed: %s\n", result.c_str());
			assert(result.rfind("Replay saved: ", 0) == 0 && input_replay::ram_hash(machine) == hash);
			const auto saved = directory / result.substr(std::string("Replay saved: ").size());
			assert(std::filesystem::file_size(saved) < recording->scene_bytes);
			printf("VR replay storage: %zu frames, %zu live scene bytes, %ju file bytes, %.2f seconds saving\n",
				snapshot->frames.size(), recording->scene_bytes, uintmax_t(std::filesystem::file_size(saved)),
				std::chrono::duration<double>(std::chrono::steady_clock::now() - save_started).count());
			std::vector<race_replay_file::catalog_entry> catalog;
			std::vector<std::string> errors;
			assert(race_replay_file::list_files(directory, catalog, errors).empty());
			assert(catalog.size() == 1 && errors.empty() && catalog[0].path == saved);
			auto regions = machine.copy_regions();
			regions.replay_presentation = true;
			model1 viewer(std::move(regions));
			race_replay_file::background_load loading;
			race_replay_file::background_load::result load_result;
			assert(!loading.poll(load_result));
			assert(loading.start(machine, directory / "missing.m1r").empty());
			assert(loading.start(machine, saved) == "a replay load is already in progress");
			while (!loading.poll(load_result)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			assert(!load_result.error.empty() && !load_result.recording);
			const auto load_started = std::chrono::steady_clock::now();
			assert(loading.start(machine, saved).empty());
			for (int i = 0; i < 4; ++i) machine.run_frame();
			const auto load_hash = input_replay::ram_hash(machine);
			while (!loading.poll(load_result)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			if (!load_result.error.empty()) fprintf(stderr, "Full race replay load failed: %s\n", load_result.error.c_str());
			assert(load_result.error.empty() && load_result.recording);
			printf("VR replay loading: %.2f seconds for %zu frames\n",
				std::chrono::duration<double>(std::chrono::steady_clock::now() - load_started).count(),
				load_result.recording->frames.size());
			auto loaded = std::move(load_result.recording);
			assert(input_replay::ram_hash(machine) == load_hash);
			assert(loaded->frames.size() == recording->frames.size());
			assert(!loaded->sound_checkpoints.empty());
			for (size_t i = 0; i < loaded->frames.size(); ++i) {
				const auto &original = recording->frames[i];
				const auto &restored = loaded->frames[i];
				assert(restored.number == original.number && restored.ram_hash == original.ram_hash &&
					restored.analog_input == original.analog_input && restored.sound_commands == original.sound_commands &&
					restored.music_volume == original.music_volume && restored.effects_volume == original.effects_volume);
			}
			{
				offline_replay_support source;
				auto session = game::vr::make_replay_session(machine, source);
				assert(session->start_recording(loaded, false, 1, false, false).empty());
				session->pause(1);
				assert(session->step(1, 1).empty());
				while (session->player()->seeking()) {
					assert(session->update(1, 0).empty());
					if (session->player()->seeking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				assert(session->player()->position() == 1);
				assert(session->set_direction(-1, 2).empty());
				assert(session->restart(3).empty() && session->player()->position() == 0);
			}
			race_replay::race_player player(viewer, loaded, race_replay::race_player::mode::scenes);
			assert(player.start(0).empty());
			for (size_t i = 0; i < loaded->frames.size(); ++i) {
				assert(player.step().empty());
				while (player.seeking()) {
					assert(player.advance(1).empty());
					if (player.seeking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				assert(player.position() == i + 1);
				std::vector<int16_t> samples;
				assert(race_replay::append_audio(player, i, i + 1, samples).empty());
				assert(samples == live_audio.at(loaded->frames[i].number));
			}
			for (size_t position : {size_t(1), size_t(33), loaded->frames.size() / 2, size_t(65)})
				assert(player.seek(position).empty());
			std::error_code cleanup;
			std::filesystem::remove_all(directory, cleanup);
			assert(!cleanup);
			printf("VR full replay file: saved, listed and played %zu frames\n", recording->frames.size());
			return;
		}
		if (!session_only && !restarts && phase == 0x14 && racing == 30) {
			const auto recording = host->replay()->race_recording(false);
			assert(recording && !recording->frames.empty());
			frozen_frames = recording->frames.size();
			{
				auto regions = load_regions(dir, game::vr::ID);
				regions.replay_presentation = true;
				model1 viewer(std::move(regions));
				viewer.set_drawing(false);
				viewer.run_cpu = [](int) { assert(false && "scene replay must not run the CPU"); };
				race_replay::race_player scenes(viewer, recording, race_replay::race_player::mode::scenes);
				assert(scenes.start(recording->frames.size()).empty());
				assert(game::vr::initialize_replay_camera(viewer));
				auto camera = *viewer.replay_camera_override();
				camera.owner = 0x400f80;
				assert(viewer.set_replay_camera(camera));
				const auto targets = viewer.replay_camera_targets();
				assert(targets.size() == 16);
				for (bool smooth : {false, true})
					for (bool player_models : {false, true}) {
						viewer.set_smooth(smooth);
						game::vr::set_player_model_rivals(viewer, player_models);
						for (uint32_t owner : targets) {
							if (owner == viewer.read32(0x501320)) continue;
							for (int view : {0, 1}) {
								if (view == 1 && !player_models) continue;
								camera.owner = owner;
								camera.view = view;
								camera.cockpit = view == 1;
								assert(viewer.set_replay_camera(camera));
								assert(scenes.seek(recording->frames.size()).empty());
								race_replay::playback_clock clock(60);
								clock.start(0);
								clock.set_direction(-1, 0);
								clock.update(10000000000ull, false);
								bool paused = false;
								assert(race_replay::rewind(scenes, viewer, clock, paused).empty());
								assert(!viewer.drawing());
								assert(paused && scenes.position() == 0);
								for (size_t position = 0; position < 8; ++position) {
									assert(scenes.seek(position).empty());
									const auto hash = input_replay::ram_hash(viewer);
									model1_video_test::check_followed_car(viewer);
									assert(viewer.replay_camera_override()->owner == owner);
									assert(game::vr::replay_target_label(viewer).find("unavailable") == std::string::npos);
									assert(input_replay::ram_hash(viewer) == hash);
									if (camera_pictures && !position && owner == 0x400f80) {
										const auto path = std::string(dir) + "/replay-host-start-rival-view-" +
											std::to_string(view) + (player_models ? "-player" : "-arcade") +
											(smooth ? "-smooth.png" : "-arcade.png");
										assert(write_png(path.c_str(), viewer.frame().data(), viewer.frame_w(), viewer.frame_h()));
									}
								}
							}
						}
					}
				printf("VR automatic replay: rewind to first countdown scene retains every rival, zero CPU calls (%s)\n",
					native ? "native" : "interpreter");
			}
			const auto hash = input_replay::ram_hash(machine);
			const auto frame_number = machine.frame_number();
			host->replay()->freeze_race_recording();
			host->replay()->resume_race_recording();
			assert(input_replay::ram_hash(machine) == hash && machine.frame_number() == frame_number);
		} else if (!session_only && !restarts && phase == 0x14 && racing == 31) {
			const auto recording = host->replay()->race_recording(false);
			assert(frozen_frames && recording && recording->frames.size() == frozen_frames + 1);
		}
		if (restarts == 2 && !completed && host->replay()->race_recording(true)) {
			const auto recording = host->replay()->race_recording(true);
			assert(recording && !recording->frames.empty());
			assert(machine.recorded_scene_has_model(0x100ede));
			assert(recording->frames.back().number + 2 == machine.frame_number());
			assert(recording->frames.back().ram_hash == previous_hash);
			completed_recording = recording;
			assert(recording->initial_scene && recording->frames.back().scene);
			printf("VR replay full-race scenes: %zu frames, %.2f MiB (%s)\n",
				recording->frames.size(), recording->scene_bytes / (1024.0 * 1024.0),
				native ? "native" : "interpreter");
			assert(!host->replay()->race_recording(false));
			{
				const auto hash = input_replay::ram_hash(machine);
				const auto number = machine.frame_number();
				auto session = host->replay()->create_replay_session(machine);
				assert(session->start(false, false, 0, false, true).empty());
				assert(!session->instant() && !session->paused());
				assert(session->player()->position() == 0);
				session->machine()->run_cpu = [](int) { assert(false && "replay session must not run the CPU"); };
				assert(session->update(100000000, 0).empty());
				assert(session->player()->position() > 0);
				session->stop();
				assert(input_replay::ram_hash(machine) == hash && machine.frame_number() == number);
				assert(host->replay()->race_recording(true) == recording);
				puts("VR replay session: completed-only startup and playback, unchanged live RAM and recording");
			}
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
			assert(host->replay()->restore_race_recording(shadow));
			if (native) shadow_runtime.reset_run_state();
			for (const auto &recorded : recording->frames) {
				const auto error = race_replay::replay_race_frame(shadow, recorded);
				if (!error.empty()) fprintf(stderr, "VR completed replay: %s\n", error.c_str());
				assert(error.empty());
			}
			auto scene_regions = load_regions(dir, game::vr::ID);
			scene_regions.replay_presentation = true;
			model1 viewer(std::move(scene_regions));
			viewer.set_drawing(false);
			viewer.run_cpu = [](int) { assert(false && "scene replay must not run the CPU"); };
			race_replay::race_player scenes(viewer, recording, race_replay::race_player::mode::scenes);
			assert(scenes.start(0).empty());
			for (size_t position = 0; position <= recording->frames.size(); ++position) {
				assert(scenes.seek(position).empty());
				assert(!viewer.recorded_scene_has_model(0x100ede));
			}
			printf("VR replay cutoff: last frame before GAME OVER, verified RAM and zero-CPU scenes (%s)\n",
				native ? "native" : "interpreter");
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
			corrupted->frames.front().simulation = std::make_unique<race_replay::replay_simulation_frame>();
			corrupted->checkpoints.push_back(recording->checkpoints[last_index]);
			corrupted->frames[latest - 1].number = recording->frames[latest - 1].number;
			corrupted->frames[latest - 1].ram_hash = recording->frames[latest - 1].ram_hash ^ 1;
			race_replay::race_player bad(shadow, corrupted, restore, reset_runtime);
			assert(bad.start(latest + 1) == "replay checkpoint diverged");
			assert(bad.step() == "replay has not started");
			completed = true;
		} else if (completed && phase == 0x10) {
			assert(host->replay()->race_recording(true));
			retained = true;
		} else if (completed && phase == 0x12) {
			assert(retained);
			assert(!host->replay()->race_recording(true));
			if (next_race && host->replay()->race_recording(false)) {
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
		previous_hash = input_replay::ram_hash(machine);
	}
	assert(false && "script did not complete two races");
}

static void replay_input_images_with_roms(const char *dir, const char *pictures)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	auto host = make_game_host();
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	host->start(context);
	machine.reset();
	const auto hash = input_replay::ram_hash(machine);
	const auto bank = machine.bank_base();
	const auto frame = machine.frame_number();
	const auto image = host->replay_wheel_image();
	assert(input_replay::ram_hash(machine) == hash && machine.bank_base() == bank && machine.frame_number() == frame);
	assert(image.width > 0 && image.height > 0 && image.rgba.size() == size_t(image.width) * image.height * 4);
	if (pictures) {
		std::vector<uint32_t> rgb(size_t(image.width) * image.height);
		for (size_t i = 0; i < rgb.size(); i++) {
			const int alpha = image.rgba[i * 4 + 3];
			const auto channel = [&](int offset, int background) {
				return uint32_t((image.rgba[i * 4 + offset] * alpha + background * (255 - alpha) + 127) / 255);
			};
			rgb[i] = (channel(0, 0x0b) << 16) | (channel(1, 0x14) << 8) | channel(2, 0x30);
		}
		const std::string path = std::string(pictures) + "/rom-wheel.png";
		assert(write_png(path.c_str(), rgb.data(), image.width, image.height));
	}
	auto &rom = machine.program_rom();
	const uint8_t pedal_rows = rom[0x10e11d1];
	rom[0x10e11d1] = 0;
	assert(host->replay_wheel_image().rgba == image.rgba);
	rom[0x10e11d1] = pedal_rows;
	const uint8_t rows = rom[0x10e0d61];
	rom[0x10e0d61] = 0;
	const auto invalid = host->replay_wheel_image();
	assert(invalid.rgba.empty());
	rom[0x10e0d61] = rows;
	puts("VR replay input artwork: ROM decoding leaves the live machine unchanged; invalid descriptors rejected");
}

static void rival_wheels_with_roms(const char *dir)
{
	model1 live(load_regions(dir, game::vr::ID));
	live.set_drawing(false);
	live.set_smooth(true);
	auto host = make_game_host();
	bool pc_mode = true;
	host_context context{.machine = live, .pc_mode = pc_mode};
	host->start(context);
	live.reset();
	rec::context runtime;
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	runtime.attach(live.cpu(), "vr");
	assert(rec::build_native(live.maincpu_rom(), map));
	live.run_cpu = [&](int cycles) { runtime.run(cycles); };
	auto play = game::make_auto_play(game::vr::ID, "", 12345, false);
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
	race_replay::race_recorder recorder(live, race_replay::race_recording::MAX_BYTES,
		race_replay::recording_mode::scenes_and_simulation);
	assert(recorder.start().empty());
	for (int i = 0; i < 90; ++i) {
		assert(input_replay::apply(live, play->frame(++frame, live)).empty());
		host->before_frame();
		assert(recorder.begin_frame().empty());
		live.run_frame();
		assert(recorder.end_frame().empty());
		host->after_frame();
		live.m_audio_out.clear();
	}
	recorder.stop();
	live.set_drawing(true);
	auto regions = load_regions(dir, game::vr::ID);
	regions.replay_presentation = true;
	model1 replay(std::move(regions));
	int cpu_calls = 0;
	replay.run_cpu = [&](int) { ++cpu_calls; };
	race_replay::race_player player(replay, recorder.share(), [] {
		return std::string("unexpected reconstruction");
	}, {}, race_replay::race_player::mode::scenes);
	assert(player.start(player.length()).empty());
	assert(game::vr::initialize_replay_camera(replay));
	auto rival_camera = *replay.replay_camera_override();
	for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280)
		if (car != replay.read32(0x501320) && (replay.read32(car) & 0x80000000)) {
			rival_camera.owner = car;
			break;
		}
	assert(rival_camera.owner && rival_camera.owner != replay.read32(0x501320));
	for (bool enabled : {false, true}) {
		game::vr::set_player_model_rivals(live, enabled);
		replay.sync_replay_render_settings(live);
		for (bool smooth : {false, true}) {
			live.set_smooth(smooth);
			replay.set_smooth(smooth);
			const auto live_hash = input_replay::ram_hash(live);
			const auto replay_hash = input_replay::ram_hash(replay);
			model1_video_test::check_all_rival_wheels(live, enabled);
			model1_video_test::check_all_rival_wheels(replay, enabled);
			assert(replay.set_replay_camera(rival_camera));
			model1_video_test::check_all_rival_wheels(replay, enabled);
			model1_video_test::check_rival_wheels(replay, rival_camera.owner,
				double(replay.frame_number()) - 1.25, enabled);
			assert(game::vr::initialize_replay_camera(replay));
			assert(input_replay::ram_hash(live) == live_hash && input_replay::ram_hash(replay) == replay_hash);
		}
	}
	game::vr::set_lod(live, true);
	game::vr::set_player_model_rivals(live, true);
	for (int i = 0; i < 300; ++i) {
		assert(input_replay::apply(live, play->frame(++frame, live)).empty());
		host->before_frame();
		live.run_frame();
		host->after_frame();
		live.m_audio_out.clear();
	}
	for (bool smooth : {false, true}) {
		live.set_smooth(smooth);
		assert(model1_video_test::check_all_rival_wheels(live, true) > 0);
	}
	assert(cpu_calls == 0);
	puts("VR rival wheels: live and replay use detailed wheels only with Player-model rivals");
}

static void solo_race_type()
{
	model1::regions regions;
	regions.title = game::vr::ID;
	regions.maincpu.resize(0x1000000);
	model1 machine(std::move(regions));
	machine.eeprom()[0] = 0x53; machine.eeprom()[1] = 0x45;
	machine.eeprom()[2] = 0x47; machine.eeprom()[3] = 0x41;
	bool pc_mode = true;
	int changes = 0;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	context.settings_changed = [&] { ++changes; };
	auto host = make_game_host();
	host->start(context);
	menu_page cheats;
	context.push_page = [&](menu_page page) { cheats = std::move(page); };
	context.back_item = [] { return menu_item{"Back"}; };
	auto menu = host->menu_items_after_controls();
	const auto cheat_menu = std::find_if(menu.begin(), menu.end(),
		[](const menu_item &item) { return item.label == "Cheats"; });
	assert(cheat_menu != menu.end());
	cheat_menu->activate();
	auto &pass_through = cheats.items.front();
	auto &extend_time = cheats.items[1];
	assert(pass_through.value() == "Off");
	assert(extend_time.value() == "Off");
	pass_through.change(1);
	assert(pass_through.value() == "On");
	extend_time.change(1);
	assert(extend_time.value() == "On");
	{
		model1::regions second_regions;
		second_regions.title = game::vr::ID;
		model1 second(std::move(second_regions));
		auto split_screen = host->make_local_link(machine, &second, nullptr);
		assert(split_screen);
		assert(!game::vr::single_player_cheats_available(machine));
		assert(!game::vr::single_player_cheats_available(second));
		for (model1 *player : {&machine, &second}) {
			auto callbacks = game::vr::create_gameplay(*player);
			callbacks.state->cheats = game::vr::PASS_THROUGH_RIVALS;
			player->write32(0x501320, 0x400d00);
			player->write32(0x400d00, 0x80000000);
			player->write32(0x400f80, 0x80000000);
			player->cpu().set_reg(19, 0x400d00);
			player->cpu().set_reg(22, 0x400f80);
			assert(callbacks.copro_result(0xfeb5db, 0x80000000) == 0x80000000);
		}
		assert(pass_through.value() == "Unavailable in multiplayer");
		assert(extend_time.value() == "Unavailable in multiplayer");
		pass_through.change(1);
		extend_time.change(1);
		assert(machine.cheats() == (game::vr::PASS_THROUGH_RIVALS | game::vr::EXTEND_TIME));
	}
	assert(pass_through.value() == "On");
	assert(extend_time.value() == "On");
	pass_through.change(1);
	extend_time.change(1);
	assert(pass_through.value() == "Off");
	assert(extend_time.value() == "Off");
	const auto select = [&](int direction) {
		auto items = host->game_menu_items();
		assert(items.size() == 5 && items.front().label == "Language" &&
			items.back().label == "Difficulty");
		const auto race = std::find_if(items.begin(), items.end(),
			[](const menu_item &item) { return item.label == "Race type"; });
		assert(race != items.end());
		race->change(direction);
		assert(race->value() == (direction ? "Grand Prix" : "Normal"));
		assert(host->menu_closed() == (direction ? game_host::restart::game : game_host::restart::none));
	};
	select(0);
	assert(!machine.link());
	select(-1);
	assert(changes == 1 && machine.eeprom()[12] == 1 && machine.link_single_racer());
	assert(pass_through.value() == "Off");
	pass_through.change(1);
	assert(pass_through.value() == "On");
	pass_through.change(1);
	extend_time.change(1);
	assert(extend_time.value() == "On");
	extend_time.change(1);
	auto *board = machine.link();
	board->write(1, 1);
	board->write(4, 1);
	board->write(0x10, 0x42);
	board->set_cn(1);
	machine.run_cpu = [](int) {};
	machine.set_drawing(false);
	machine.run_frame();
	assert(board->ticks() == 1 && board->read(3) == 1 && board->read(0x1d4) == 0x42);
	model1::simulation_state snapshot;
	assert(machine.save_simulation_state(snapshot, true) && snapshot.link_single_racer);
	machine.enable_link({}, false);
	assert(!machine.load_simulation_state(snapshot, true));
	machine.enable_link({}, false, true);
	assert(machine.load_simulation_state(snapshot, true));

	for (int role : {1, 2, 3}) {
		context.link_player = role;
		machine.enable_link({}, true);
		board = machine.link();
		host->booted();
		assert(machine.link() == board && !machine.link_single_racer() && machine.eeprom()[12] == role);
		auto items = host->shared_game_menu_items();
		assert(items.size() == 3 && items.front().label == "Language" &&
			items.back().label == "Course select");
		assert(std::count_if(items.begin(), items.end(),
			[](const menu_item &item) { return item.label == "Race type"; }) == 1);
		items = host->cabinet_game_menu_items();
		assert(items.size() == 2 && items.front().label == "Car color" &&
			items.back().label == "Difficulty");
		assert(std::none_of(items.begin(), items.end(),
			[](const menu_item &item) { return item.label == "Race type"; }));
	}
	context.standalone_cabinet = true;
	host->booted();
	assert(machine.eeprom()[12] == 0 && !machine.link_single_racer());
	machine.disable_link();
	context.link_player = 0;
	host = make_game_host();
	host->start(context);
	host->before_boot();
	assert(machine.eeprom()[12] == 1 && machine.link_single_racer());
	auto items = host->game_menu_items();
	const auto race = std::find_if(items.begin(), items.end(),
		[](const menu_item &item) { return item.label == "Race type"; });
	assert(race != items.end() && race->value() == "Grand Prix");
	race->change(1);
	assert(race->value() == "Normal" && host->menu_closed() == game_host::restart::game);
	assert(machine.eeprom()[12] == 0 && !machine.link());
	assert(!host->booted());
	puts("VR solo race type: menu, persistence, single-racer vblank/snapshots and linked roles passed");
}

static void solo_race_type_with_roms(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	rec::context runtime;
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		runtime.attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.maincpu_rom(), map));
		machine.run_cpu = [&](int cycles) { runtime.run(cycles); };
	}
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	context.standalone_cabinet = true;
	context.settings_changed = [] {};
	auto host = make_game_host();
	host->start(context);
	const auto boot = [&] {
		host->before_boot();
		for (int attempt = 0; attempt < 3; ++attempt) {
			machine.reset();
			if (native) runtime.attach(machine.cpu(), "vr");
			machine.forget_camera();
			std::fill_n(machine.m_inputs, 3, uint8_t(0xff));
			for (int f = 0; f < 900 && !machine.past_boot(); ++f) machine.run_frame();
			assert(machine.past_boot());
			if (!host->booted()) return;
		}
		assert(false && "solo race settings did not settle");
	};
	boot();
	for (int type : {1, 0}) {
		auto items = host->game_menu_items();
		for (auto &item : items) {
			if (item.label == "Race type") item.change(1);
			if (item.label == "Course select")
				item.change(1 - game::vr::machine_setting_value(machine, game::vr::machine_setting::course_select));
		}
		assert(host->menu_closed() == game_host::restart::game);
		boot();
		assert(game::vr::machine_setting_value(machine, game::vr::machine_setting::race_type) == type);
		assert((machine.eeprom_words()[6] >> 8) == type && machine.link_single_racer() == bool(type));
		assert(machine.set_cheats(game::vr::EXTEND_TIME));
		for (int f = 0; f < 5000 && machine.work_ram()[0x1138] != 0x14; ++f) {
			machine.m_inputs[0] = uint8_t(~(f % 120 < 6 ? 0x10 : 0));
			machine.set_analog_input(0, 0x80);
			machine.set_analog_input(1, 0x30);
			machine.set_analog_input(2, 0x30);
			host->before_frame();
			machine.run_frame();
			host->after_frame();
		}
		assert(machine.work_ram()[0x1138] == 0x14);
		const uint32_t starting_time = machine.read32(machine.read32(0x501968));
		assert(machine.read32(0x50116c) >= starting_time + 900 &&
			machine.read32(0x50116c) <= starting_time + 960);
		const int laps = machine.read8(0x5011a4);
		printf("VR solo %s Beginner: %d laps (%s)\n",
			type ? "Grand Prix" : "Normal", laps, native ? "native" : "interpreter");
		assert(laps == (type ? 20 : 5));
		if (type) {
			assert(machine.link()->read(3) == 1);
			assert(host->quick_restart_race());
			assert(machine.work_ram()[0x1138] == 0x12 && machine.link_single_racer());
			host = make_game_host();
			host->start(context);
			boot();
			assert(machine.link_single_racer() && (machine.eeprom_words()[6] >> 8) == 1);
		}
	}
}

static void compare_replay_disk_samples(const char *dir, const char *first, const char *second, bool progressive)
{
	struct sample {
		std::vector<uint8_t> fields;
		uint64_t ram;
		std::vector<int16_t> audio;
		bool operator==(const sample &) const = default;
	};
	model1 machine(load_regions(dir, game::vr::ID));
	machine.enable_sound();
	auto inspect = [&](const char *path, bool progressive) {
		std::shared_ptr<race_replay::race_recording> recording;
		const auto load_start = std::chrono::steady_clock::now();
		std::string error;
		if (progressive) {
			race_replay_file::background_load loader;
			error = loader.start(machine, path);
			race_replay_file::background_load::result loaded;
			if (error.empty()) {
				const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(120);
				while (!loader.poll(loaded)) {
					assert(std::chrono::steady_clock::now() < timeout);
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				error = std::move(loaded.error);
				recording = std::move(loaded.recording);
			}
		} else error = race_replay_file::load_file(machine, path, recording);
		const double load_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - load_start).count();
		if (!error.empty()) fprintf(stderr, "Replay load failed: %s\n", error.c_str());
		assert(error.empty() && recording && recording->frames.size() > 100);
		std::vector<uint8_t> file;
		assert(replay_file_store::load(path, file).empty());
		race_replay_file::detail::file_metadata metadata;
		assert(race_replay_file::detail::read_metadata(file, metadata).empty());
		assert(recording->metadata && metadata.race == *recording->metadata);
		file.clear();
		file.shrink_to_fit();
		auto viewer = race_replay_file::make_presentation_machine(machine);
		viewer->set_drawing(false);
		race_replay::race_player player(*viewer, recording, race_replay::race_player::mode::scenes);
		assert(player.start(0).empty());
		std::vector<sample> result;
		for (size_t position : {size_t(1), recording->frames.size(), recording->frames.size() / 2,
			size_t(65), size_t(10), recording->frames.size() - 1}) {
			assert(player.seek(position).empty());
			const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(120);
			while (player.seeking()) {
				assert(std::chrono::steady_clock::now() < timeout);
				assert(player.advance(1).empty());
				if (player.seeking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			assert(player.position() == position);
			sample value;
			std::shared_ptr<const model1::render_scene> scene;
			size_t allocated = 0, record = 0;
			assert(viewer->capture_render_scene(scene, allocated).empty());
			replay_blocks::builder builder;
			assert(viewer->encode_replay_scene(*scene, builder, record).empty());
			assert(builder.finish(value.fields).empty());
			value.ram = input_replay::ram_hash(*viewer);
			assert(race_replay::append_audio(player, position - 1, position, value.audio).empty());
			assert(!value.audio.empty());
			result.push_back(std::move(value));
		}
		std::vector<double> seek_ms;
		for (size_t i = 0; i < 100; ++i) {
			const size_t position = (i * 7919) % (recording->frames.size() + 1);
			const auto seek_start = std::chrono::steady_clock::now();
			assert(player.seek(position).empty());
			const auto timeout = seek_start + std::chrono::seconds(120);
			while (player.seeking()) {
				assert(std::chrono::steady_clock::now() < timeout);
				assert(player.advance(1).empty());
				if (player.seeking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			assert(player.position() == position);
			seek_ms.push_back(std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - seek_start).count());
		}
		std::sort(seek_ms.begin(), seek_ms.end());
		printf("DISK_SAMPLE %s mode=%s load_s=%.3f seek_p50_ms=%.3f seek_p95_ms=%.3f seek_max_ms=%.3f\n",
			path, progressive ? "progressive" : "full", load_seconds, seek_ms[49], seek_ms[94], seek_ms.back());
		return result;
	};
	const auto baseline = inspect(first, false);
	assert(inspect(second, progressive) == baseline);
	puts("Replay disk samples: native load, forward/reverse seeks, scene fields, RAM and audio match");
}

static void ranking_time_display(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	rec::context runtime;
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	auto host = make_game_host();
	host->start(context);
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		runtime.attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.maincpu_rom(), map));
		machine.run_cpu = [&](int cycles) { runtime.run(cycles); };
	}
	machine.reset();
	if (native) runtime.attach(machine.cpu(), "vr");
	for (int f = 0; f < 900 && !machine.past_boot(); ++f) machine.run_frame();
	assert(machine.past_boot());
	const auto cpu = machine.cpu().save_state();
	for (int minutes : {0, 9, 10, 16, 20, 99}) {
		machine.write32(0x40e010, uint32_t(minutes * 1920 + 5 * 32));
		machine.write32(0x501924, 0x702580);
		machine.write32(0x500100, 0xfe0000);
		machine.cpu().set_reg(10, 0x40e000);
		machine.cpu().set_reg(31, 0x500100);
		machine.cpu().pc_ref() = 0xfc3dc2;
		if (native) runtime.reset_run_state();
		bool in_helper = false, cleared = false;
		for (int i = 0; i < 200000 && machine.cpu().pc() != 0xffe782; ++i) {
			if (machine.cpu().pc() == 0xffef26) in_helper = true;
			if (in_helper && machine.cpu().pc() == 0xffe8a7) {
				assert((machine.cpu().reg(1) & 0xff) == ' ' && machine.cpu().reg(22) == 0x7025ce);
				cleared = true;
			}
			if (native) runtime.run(1); else machine.cpu().step();
		}
		assert(machine.cpu().pc() == 0xffe782);
		assert(cleared == (minutes < 10));
		assert(machine.cpu().reg(1) == 500);
		const uint32_t sp = machine.cpu().reg(31);
		assert(machine.read32(sp) == uint32_t(minutes));
		assert(machine.read32(sp + 4) == 2 && machine.read32(sp + 8) ==
			(minutes < 10 ? 0x7025ae : 0x7025b0));
		assert(machine.read32(sp + 12) == 0x8200);
		for (int i = 0; i < 1000 && machine.cpu().pc() != 0xffe848; ++i)
			if (native) runtime.run(1); else machine.cpu().step();
		assert(machine.cpu().pc() == 0xffe848);
		machine.cpu().load_state(cpu);
	}
	printf("VR ranking time formatter: selected 0-99 minute inputs passed (%s)\n",
		native ? "native" : "interpreter");
}

static void separate_rankings(const char *dir)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	bool pc_mode = true;
	host_context context{.machine = machine, .pc_mode = pc_mode};
	context.standalone_cabinet = true;
	context.settings_changed = [] {};
	auto host = make_game_host();
	host->start(context);
	const auto boot = [&] {
		host->before_boot();
		for (int attempt = 0; attempt < 4; ++attempt) {
			machine.reset();
			machine.forget_camera();
			for (int f = 0; f < 900 && !machine.past_boot(); ++f) machine.run_frame();
			assert(machine.past_boot());
			if (!host->booted()) return;
		}
		assert(false && "VR ranking settings did not settle");
	};
	const auto switch_mode = [&] {
		auto items = host->game_menu_items();
		auto race = std::find_if(items.begin(), items.end(),
			[](const menu_item &item) { return item.label == "Race type"; });
		assert(race != items.end());
		race->change(1);
		assert(host->menu_closed() == game_host::restart::game);
		host->before_restart();
		boot();
	};
	const auto snapshot = [&] {
		return std::vector<uint8_t>(machine.nvram().begin() + 0xe000, machine.nvram().begin() + 0xe6c0);
	};
	boot();
	const auto defaults = machine.nvram();
	{
		auto legacy = defaults;
		game::vr::rankings migrated;
		migrated.prepare(legacy, 1);
		assert(migrated.pending() && legacy[0xe6d0] == 0);
		assert(!migrated.saved(0).empty() && migrated.saved(1).empty());
		legacy = defaults; // Simulate the ROM initializing the missing Grand Prix table.
		migrated.capture(legacy);
		assert(!migrated.pending() && !migrated.saved(1).empty());
		migrated.prepare(legacy, 0);
		assert(std::equal(legacy.begin() + 0xe000, legacy.begin() + 0xe6c0,
			defaults.begin() + 0xe000));
		auto corrupt = defaults;
		std::fill(corrupt.begin() + 0xe6c0, corrupt.begin() + 0xe6c4, 0);
		game::vr::rankings recovery;
		assert(recovery.load(0, migrated.saved(0)));
		recovery.prepare(corrupt, 0);
		assert(!recovery.pending() && std::equal(corrupt.begin() + 0xe6c0,
			corrupt.begin() + 0xe6c4, defaults.begin() + 0xe6c0));
	}
	const uint32_t normal_default_time = machine.read32(0x40e004);
	machine.write32(0x40e004, 1234);
	machine.write32(0x40e014, 0x004d524e);
	const auto normal = snapshot();
	const auto unrelated = machine.nvram()[0xe6c8];
	switch_mode();
	assert(game::vr::machine_setting_value(machine, game::vr::machine_setting::race_type) == 1);
	assert(machine.read32(0x40e004) == normal_default_time * 4 &&
		machine.nvram()[0xe6c8] == unrelated);
	for (size_t entry = 0xe000; entry < 0xe6c0; entry += 0x18)
		for (size_t field : {size_t(4), size_t(0x10)}) {
			const size_t offset = entry + field;
			const uint32_t original = uint32_t(defaults[offset]) | uint32_t(defaults[offset + 1]) << 8 |
				uint32_t(defaults[offset + 2]) << 16 | uint32_t(defaults[offset + 3]) << 24;
			assert(machine.read32(0x400000 + offset) == original * 4);
		}
	const auto cpu = machine.cpu().save_state();
	machine.write32(0x501174, 2);
	machine.write8(0x501934, 0);
	machine.write32(0x501168, 30000);
	machine.write32(0x501320, 0x400d00);
	machine.write32(0x500100, 0xfe0000);
	machine.cpu().set_reg(31, 0x500100);
	machine.cpu().pc_ref() = 0xfc40ce;
	for (int i = 0; i < 1000 && machine.cpu().pc() != 0xfe0000; ++i) machine.cpu().step();
	assert(machine.cpu().pc() == 0xfe0000 && (machine.read32(0x5018fc) & 1));
	const auto slot = machine.read32(0x501918);
	const auto record = machine.read32(slot);
	assert(machine.read32(record + 4) == 30000);
	machine.write32(record + 0x14, 0x00505847);
	machine.cpu().load_state(cpu);
	const auto grand_prix = snapshot();
	switch_mode();
	assert(snapshot() == normal && machine.nvram()[0xe6c8] == unrelated);
	auto saves = host->additional_saves();
	assert(saves.size() == 2);
	auto restored = make_game_host();
	restored->start(context);
	for (const auto &save : saves) assert(restored->load_additional_save(save.name, save.data));
	assert(!restored->load_additional_save(saves[0].name, std::span<const uint8_t>()));
	assert(!restored->load_additional_save("unknown", saves[0].data));
	auto invalid = saves[0].data;
	std::fill(invalid.begin() + 0x6c0, invalid.begin() + 0x6c4, 0);
	assert(!restored->load_additional_save(saves[0].name, invalid));
	host = std::move(restored);
	boot();
	assert(snapshot() == normal);
	switch_mode();
	assert(snapshot() == grand_prix && machine.nvram()[0xe6c8] == unrelated);
	auto reopened = make_game_host();
	reopened->start(context);
	for (const auto &save : saves) assert(reopened->load_additional_save(save.name, save.data));
	host = std::move(reopened);
	machine.nvram()[0xe6d0] = 0;
	boot();
	assert(snapshot() == grand_prix);
	auto lan = host->lan_settings();
	assert(lan.size() == 3);
	lan[1] = 0;
	assert(host->apply_lan_settings(lan));
	host->before_restart();
	boot();
	assert(snapshot() == normal);
	lan[1] = 1;
	assert(host->apply_lan_settings(lan));
	host->before_restart();
	boot();
	assert(snapshot() == grand_prix);
	puts("VR rankings: Normal and Grand Prix defaults, switching and reload passed");
}

static void shared_rankings(const char *dir)
{
	std::array<std::unique_ptr<model1>, 4> machines;
	std::array<std::unique_ptr<host_context>, 4> contexts;
	std::array<std::unique_ptr<game_host>, 4> hosts;
	bool pc_mode = true;
	for (int p = 0; p < 4; ++p) {
		machines[p] = std::make_unique<model1>(load_regions(dir, game::vr::ID));
		machines[p]->set_drawing(false);
		contexts[p] = std::make_unique<host_context>(host_context{.machine = *machines[p], .pc_mode = pc_mode});
		contexts[p]->standalone_cabinet = true;
		contexts[p]->settings_changed = [] {};
		hosts[p] = make_game_host();
		hosts[p]->start(*contexts[p]);
		hosts[p]->before_boot();
		for (int attempt = 0; attempt < 4; ++attempt) {
			machines[p]->reset();
			machines[p]->forget_camera();
			for (int f = 0; f < 900 && !machines[p]->past_boot(); ++f) machines[p]->run_frame();
			assert(machines[p]->past_boot());
			if (!hosts[p]->booted()) break;
			assert(attempt < 3);
		}
		machines[p]->work_ram()[0x1138] = 3;
	}
	const std::vector<uint8_t> defaults(machines[0]->nvram().begin() + 0xe000,
		machines[0]->nvram().begin() + 0xe6c0);
	auto set_record = [](model1 &m, uint32_t time, uint32_t initials) {
		m.write32(0x40e004, time);
		m.write32(0x40e010, time);
		m.write32(0x40e014, initials);
	};
	auto insert_record = [&](model1 &m, uint32_t time, uint32_t initials) {
		for (int entry = 23; entry > 0; --entry)
			for (int field = 4; field < 0x18; field += 4)
				m.write32(0x40e000 + entry * 0x18 + field,
					m.read32(0x40e000 + (entry - 1) * 0x18 + field));
		set_record(m, time, initials);
	};
	auto share = [&] {
		std::array<game_host *, 2> players{hosts[0].get(), hosts[1].get()};
		hosts[0]->sync_local_game_data(players);
	};
	auto expect = [&](std::initializer_list<uint32_t> times) {
		for (int p = 0; p < 2; ++p) {
			size_t i = 0;
			for (const auto time : times) assert(machines[p]->read32(0x40e004 + 0x18 * i++) == time);
		}
	};
	set_record(*machines[0], 1500, 0x414141);
	set_record(*machines[1], 1700, 0x424242);
	machines[1]->work_ram()[0x1138] = 0x1e;
	share();
	assert(machines[0]->read32(0x40e004) == 1500 && machines[1]->read32(0x40e004) == 1700);
	machines[1]->work_ram()[0x1138] = 3;
	share();
	expect({1500, 1700});
	insert_record(*machines[0], 1100, 0x434343);
	insert_record(*machines[1], 1200, 0x444444);
	share();
	expect({1100, 1200, 1500, 1700});
	insert_record(*machines[0], 900, 0x454545);
	insert_record(*machines[1], 900, 0x454545);
	share();
	expect({900, 900, 1100, 1200, 1500, 1700});
	share();
	expect({900, 900, 1100, 1200, 1500, 1700});
	const auto first = hosts[0]->additional_saves();
	const auto second = hosts[1]->additional_saves();
	assert(first.size() == 1 && second.size() == 1 && first[0].data == second[0].data);
	auto switch_mode = [&](int mode) {
		for (int p = 0; p < 2; ++p) {
			assert(game::vr::set_machine_setting(*machines[p], game::vr::machine_setting::race_type, mode));
			hosts[p]->before_restart();
			hosts[p]->before_boot();
			for (int attempt = 0; attempt < 4; ++attempt) {
				machines[p]->reset();
				machines[p]->forget_camera();
				for (int f = 0; f < 900 && !machines[p]->past_boot(); ++f) machines[p]->run_frame();
				assert(machines[p]->past_boot());
				if (!hosts[p]->booted()) break;
				assert(attempt < 3);
			}
			machines[p]->work_ram()[0x1138] = 3;
		}
	};
	switch_mode(1);
	set_record(*machines[0], 5000, 0x464646);
	set_record(*machines[1], 6000, 0x474747);
	share();
	expect({5000, 6000});
	const auto gp_first = hosts[0]->additional_saves();
	const auto gp_second = hosts[1]->additional_saves();
	assert(gp_first.size() == 2 && gp_second.size() == 2 &&
		gp_first[1].data == gp_second[1].data && gp_first[0].data == first[0].data);
	switch_mode(0);
	expect({900, 900, 1100, 1200, 1500, 1700});
	set_record(*machines[2], 800, 0x484848);
	set_record(*machines[3], 700, 0x494949);
	std::array<game_host *, 4> players{hosts[0].get(), hosts[1].get(), hosts[2].get(), hosts[3].get()};
	hosts[0]->sync_local_game_data(players);
	for (const auto &m : machines) {
		size_t i = 0;
		for (uint32_t time : {700, 800, 900, 900, 1100, 1200, 1500, 1700})
			assert(m->read32(0x40e004 + 0x18 * i++) == time);
	}
	for (int p = 1; p < 4; ++p)
		assert(hosts[p]->additional_saves()[1].data == hosts[0]->additional_saves()[1].data);
	for (int p = 0; p < 4; ++p) {
		const auto marker = machines[p]->nvram()[0xdf00];
		machines[p]->nvram()[0xdf00] = 0xff;
		hosts[p]->after_frame();
		machines[p]->nvram()[0xdf00] = marker;
		std::copy(defaults.begin(), defaults.end(), machines[p]->nvram().begin() + 0xe000);
	}
	hosts[0]->sync_local_game_data(players);
	for (const auto &m : machines)
		assert(std::equal(defaults.begin(), defaults.end(), m->nvram().begin() + 0xe000));
	puts("VR local rankings: four players, concurrent results, duplicate times and race modes passed");
}

int main(int argc, char **argv)
{
	if (argc == 3 && std::string(argv[2]) == "--staged-host-failure") {
		model1_video_test::staged_host_failure(argv[1]);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--staged-host-cancel") {
		model1_video_test::staged_host_cancel(argv[1]);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--staged-save-shutdown") {
		model1_video_test::replay_reset_retention(argv[1]);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--menu-title-font") {
		model1 machine(load_regions(argv[1], game::vr::ID));
		auto host = make_game_host();
		bool pc_mode = true;
		host_context context{.machine = machine, .pc_mode = pc_mode};
		host->start(context);
		const auto titles = host->menu_titles();
		assert(titles.paused.width == 106 && titles.paused.height == 24);
		assert(titles.menu.width == 70 && titles.menu.height == 24);
		for (char c : {'A', 'Z', '<', '>'}) {
			const auto &image = titles.options[c - 0x20];
			assert(image.width == 8 && image.height == 16 && image.rgba.size() == 8 * 16 * 4);
			bool ink = false;
			for (size_t i = 3; i < image.rgba.size(); i += 4) ink |= image.rgba[i] != 0;
			assert(ink);
		}
		bool black = false, colored = false;
		for (int c = 0x20; c <= 0x5f; ++c) {
			const auto &option = titles.options[c - 0x20].rgba;
			for (size_t i = 0; i < option.size(); i += 4) {
				if (!option[i + 3]) continue;
				if (option[i] || option[i + 1] || option[i + 2]) colored = true;
				else black = true;
			}
		}
		assert(!black && colored);
		for (const char c : std::string("0123456789:<>")) {
			const auto &option = titles.options[c - 0x20].rgba;
			const auto &outlined = titles.replay_options[c - 0x20];
			assert(outlined.width == 8 && outlined.height == 16 && outlined.rgba.size() == option.size());
			bool outline = false;
			for (size_t i = 0; i < option.size(); i += 4) {
				assert(std::equal(option.begin() + i, option.begin() + i + 3, outlined.rgba.begin() + i));
				if (outlined.rgba[i + 3] && !outlined.rgba[i] && !outlined.rgba[i + 1] && !outlined.rgba[i + 2]) {
					assert(!option[i + 3]);
					outline = true;
				} else assert(option[i + 3] == outlined.rgba[i + 3]);
			}
			assert(outline);
		}
		const auto &option_a = titles.options['A' - 0x20].rgba;
		for (size_t i = 0; i < option_a.size(); i += 4)
			if (option_a[i + 3])
				assert(option_a[i] == 255 && option_a[i + 1] == 239 && option_a[i + 2] == 66);
		bool heading_yellow = false;
		for (size_t i = 0; i < titles.paused.rgba.size(); i += 4)
			heading_yellow |= titles.paused.rgba[i + 3] && titles.paused.rgba[i] == 255 &&
				titles.paused.rgba[i + 1] == 239 && titles.paused.rgba[i + 2] == 66;
		assert(heading_yellow);
		assert(titles.options['a' - 0x20].rgba.empty());
		assert(titles.options['`' - 0x20].rgba.empty());
		for (char c : {'A', 'a', 'Z', 'z'}) {
			const auto &image = titles.descriptions[c - 0x20];
			assert(image.width == 8 && image.height == 8 && image.rgba.size() == 8 * 8 * 4);
			bool ink = false;
			for (size_t i = 3; i < image.rgba.size(); i += 4) ink |= image.rgba[i] != 0;
			assert(ink);
		}
		assert(titles.descriptions['A' - 0x20].rgba != titles.descriptions['a' - 0x20].rgba);
		black = colored = false;
		const auto &description_a = titles.descriptions['A' - 0x20].rgba;
		for (size_t i = 0; i < description_a.size(); i += 4) {
			if (!description_a[i + 3]) continue;
			if (description_a[i] || description_a[i + 1] || description_a[i + 2]) colored = true;
			else black = true;
		}
		assert(black && colored);
		for (const auto *image : {&titles.paused, &titles.menu}) {
			assert(image->rgba.size() == size_t(image->width * image->height * 4));
			for (int c = 0; c < (image->width + 2) / 18; c++) {
				bool ink = false;
				for (int y = 0; y < image->height; y++)
					for (int x = c * 18; x < c * 18 + 16; x++)
						ink |= image->rgba[(size_t(y) * image->width + x) * 4 + 3] != 0;
				assert(ink);
			}
		}
		puts("VR menu title font: both ROM captions decoded");
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--rankings") {
		ranking_time_display(argv[1], false);
		ranking_time_display(argv[1], true);
		separate_rankings(argv[1]);
		shared_rankings(argv[1]);
		return 0;
	}
	if ((argc == 3 || argc == 4) && std::string(argv[2]) == "--solo-race-type") {
		solo_race_type_with_roms(argv[1], argc == 4 && std::string(argv[3]) == "--native");
		return 0;
	}
	solo_race_type();
	if (argc == 5 && std::string(argv[2]) == "--compare-replay-disk-samples") {
		compare_replay_disk_samples(argv[1], argv[3], argv[4], false);
		return 0;
	}
	if (argc == 5 && std::string(argv[2]) == "--compare-replay-disk-progressive") {
		compare_replay_disk_samples(argv[1], argv[3], argv[4], true);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--replay-sound") {
		replay_sound_commands_with_roms(argv[1]);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--replay-reset-retention") {
		model1_video_test::replay_reset_retention(argv[1]);
		model1_video_test::replay_reset_retention(argv[1], true);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--rival-wheels") {
		rival_wheels_with_roms(argv[1]);
		linked_replay_with_roms(argv[1], true, true);
		return 0;
	}
	if ((argc == 3 || argc == 4) && std::string(argv[2]) == "--replay-input-icons") {
		replay_input_images_with_roms(argv[1], argc == 4 ? argv[3] : nullptr);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--race-menu-policy") {
		race_menu_policy(argv[1]);
		return 0;
	}
	if ((argc == 3 || argc == 4) && std::string(argv[2]) == "--game-over-rotation") {
		game_over_rotation_with_roms(argv[1], argc == 4 ? argv[3] : nullptr);
		return 0;
	}
	if ((argc == 3 || argc == 4) && std::string(argv[2]) == "--replay-boats") {
		replay_boats_with_roms(argv[1], argc == 4 ? argv[3] : nullptr);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--linked-replay-native") {
		linked_replay_with_roms(argv[1], true);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--scene-recording-native") {
		race_restart_with_roms(argv[1], true, false, false);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--replay-session-native") {
		race_restart_with_roms(argv[1], true, false, false, true);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--replay-file-native") {
		race_restart_with_roms(argv[1], true, false, false, false, true);
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--qualifying-replay-native") {
		qualifying_replay_with_roms(argv[1]);
		return 0;
	}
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
	replay_unchanged_controls();
	if (argc == 2 && std::string(argv[1]) == "--replay-timing") return 0;
	replay_audio_capture_and_gate();
	replay_pad_layout();
	replay_progress_display();
	model1_video_test::replay_filter_sync();
	if (argc == 2 && std::string(argv[1]) == "--replay-controls") return 0;
	replay_checkpoint_retention();
	if (argc == 2 || ((argc == 3 || (argc == 4 && std::string(argv[3]) == "--camera-pictures")) &&
		std::string(argv[2]) == "--native")) {
		const bool native = argc >= 3;
		if (!native) {
			replay_input_images_with_roms(argv[1], nullptr);
			model1_video_test::replay_reset_retention(argv[1]);
		}
		race_restart_with_roms(argv[1], native, argc == 4);
		race_replay_with_roms(argv[1], native, argc == 4);
		linked_replay_with_roms(argv[1], native);
		return 0;
	}
	if (argc != 1) {
		fprintf(stderr, "Usage: %s [regions-directory [--native [--camera-pictures]]]\n"
			"       %s --replay-controls\n"
			"       %s --replay-timing\n"
			"       %s regions-directory --replay-boats [picture-directory]\n"
			"       %s regions-directory --linked-replay-native\n"
			"       %s regions-directory --scene-recording-native\n"
			"       %s regions-directory --replay-session-native\n"
			"       %s regions-directory --qualifying-replay-native\n"
			"       %s regions-directory --race-menu-policy\n"
			"       %s regions-directory --solo-race-type [--native]\n"
			"       %s regions-directory --menu-title-font\n"
			"       %s regions-directory --rankings\n"
			"       %s regions-directory --replay-reset-retention\n"
			"       %s regions-directory --rival-wheels\n"
			"       %s regions-directory --game-over-rotation [picture-directory]\n"
			"       %s regions-directory --replay-input-icons [picture-directory]\n"
			"       %s regions-directory --replay-sound\n"
			"       %s regions-directory --profile-replay mode frames [scenario]\n",
			argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0],
			argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0],
			argv[0], argv[0]);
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
			sizeof(race_replay::replay_simulation_frame) + sizeof(race_replay::replay_sound_event));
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
	auto shadows = std::find_if(quality.begin(), quality.end(), [](const menu_item &item) { return item.label == "Ray-traced shadows"; });
	auto reflections = std::find_if(quality.begin(), quality.end(), [](const menu_item &item) { return item.label == "Ray-traced reflections"; });
	assert(shadows != quality.end() && reflections != quality.end());
	assert(shadows->value() == "Off" && reflections->value() == "Off" &&
		!machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
	shadows->change(1);
	assert(shadows->value() == "Half" && machine.rt_shadows_enabled() && machine.rt_shadows_half() &&
		reflections->value() == "Off" && !machine.rt_reflections_enabled());
	reflections->change(-1);
	assert(reflections->value() == "Full" && machine.rt_reflections_enabled() && !machine.rt_reflections_half() &&
		shadows->value() == "Half" && machine.rt_shadows_half());
	shadows->change(1);
	assert(shadows->value() == "Full" && !machine.rt_shadows_half() && reflections->value() == "Full");
	reflections->change(1);
	assert(reflections->value() == "Off" && !machine.rt_reflections_enabled() && machine.rt_shadows_enabled());
	shadows->change(1);
	assert(shadows->value() == "Off" && !machine.rt_shadows_enabled() && settings_changes == 5);
	host->load_settings({{"raytrace_shadows", "on"}, {"shadow_resolution", "half"},
		{"raytrace_reflections", "on"}, {"reflection_resolution", "full"}});
	assert(shadows->value() == "Half" && reflections->value() == "Full" &&
		machine.rt_shadows_enabled() && machine.rt_reflections_enabled() &&
		machine.rt_shadows_half() && !machine.rt_reflections_half());
	host->load_settings({{"raytrace_shadows", "off"}, {"raytrace_reflections", "on"}});
	assert(shadows->value() == "Off" && reflections->value() == "Full" &&
		!machine.rt_shadows_enabled() && machine.rt_reflections_enabled());
	host->load_settings({{"raytrace_shadows", "on"}, {"shadow_resolution", "half"}, {"raytrace_reflections", "off"}});
	assert(shadows->value() == "Half" && reflections->value() == "Off" &&
		machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
	host->load_settings({{"raytracing", "half"}, {"raytrace_shadows", "off"}, {"raytrace_reflections", "off"}});
	assert(shadows->value() == "Half" && reflections->value() == "Half" &&
		machine.rt_shadows_enabled() && machine.rt_reflections_enabled());
	host->load_settings({{"raytracing", "invalid"}});
	assert(shadows->value() == "Half" && reflections->value() == "Half");
	host->load_settings({{"raytracing", "off"}});
	assert(shadows->value() == "Off" && reflections->value() == "Off" &&
		!machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
	host->load_settings({{"raytracing", "full"}});
	assert(shadows->value() == "Full" && reflections->value() == "Full");
	host->load_settings({{"raytrace_shadows", "on"}, {"shadow_resolution", "half"}, {"raytrace_reflections", "off"}});
	FILE *saved = tmpfile();
	assert(saved);
	host->save_settings(saved);
	rewind(saved);
	settings_map saved_settings;
	char line[128];
	while (fgets(line, sizeof line, saved)) {
		char key[64], value[64];
		if (sscanf(line, "%63s = %63s", key, value) == 2) saved_settings[key] = value;
	}
	fclose(saved);
	assert(saved_settings.at("raytrace_shadows") == "on" && saved_settings.at("shadow_resolution") == "half" &&
		saved_settings.at("raytrace_reflections") == "off" && !saved_settings.count("raytracing"));
	auto restored = make_game_host();
	restored->load_settings(saved_settings);
	assert(restored->shared_display_settings() == host->shared_display_settings());
	model1::regions restored_regions;
	restored_regions.title = game::vr::ID;
	restored_regions.maincpu.resize(0x1000000);
	model1 restored_machine(std::move(restored_regions));
	host_context restored_context{.machine = restored_machine, .pc_mode = pc_mode};
	restored->start(restored_context);
	assert(restored_machine.rt_shadows_enabled() && !restored_machine.rt_reflections_enabled() &&
		restored_machine.rt_shadows_half());
	restored->load_settings({{"raytrace_shadows", "off"}, {"raytrace_reflections", "on"},
		{"reflection_resolution", "full"}});
	assert(!restored_machine.rt_shadows_enabled() && restored_machine.rt_reflections_enabled() &&
		!restored_machine.rt_reflections_half());
	restored->load_settings(host->shared_display_settings());
	assert(restored_machine.rt_shadows_enabled() && !restored_machine.rt_reflections_enabled() &&
		restored_machine.rt_shadows_half());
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
	context.race_replay_verify_simulation = true;
	machine.replay_sound_observer = [](uint64_t, int, uint8_t) {};
	machine.work_ram()[0x1138] = 0x12;
	host->replay()->begin_race_record_frame();
	assert(host->replay()->race_recording_error().empty());
	assert(!host->replay()->race_recording(false));
	model1_video_test::ready_replay_scene(machine);
	host->replay()->begin_race_record_frame();
	assert(host->replay()->race_recording_error() == "replay recording hooks are already in use");
	assert(machine.replay_sound_observer && !host->replay()->race_recording(false));
	assert(!host->replay()->restore_race_recording(replay_machine));
	machine.replay_sound_observer = {};
	machine.work_ram()[0x1138] = 0x10;
	host->replay()->begin_race_record_frame();
	machine.work_ram()[0x1138] = 0x12;
	host->replay()->begin_race_record_frame();
	assert(host->replay()->race_recording_error().empty());
	assert(host->replay()->race_recording(false));
	host.reset();
	puts("VR local multiplayer host capabilities and diagnostics passed");
}
