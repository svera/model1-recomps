#include "../../../src/games/vr/gameplay.h"
#include "../../../src/games/vr/profile.h"
#include "../../../src/machine/model1.h"
#include "../../../src/host/regions.h"
#include "../../../src/host/png.h"
#include "../../../src/host/input_replay.h"
#include "../../../src/games/script.h"
#include "../../../src/rt/native.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void completed_race_results()
{
	model1::regions regions;
	regions.title = game::vr::ID;
	model1 machine(std::move(regions));
	constexpr uint32_t car = 0x400d00;
	machine.write32(0x501320, car);
	machine.write8(0x501934, 2);
	machine.write8(0x5011a4, 3);
	machine.write8(car + 0x70, 3);
	machine.write32(0x501168, 91);
	machine.write32(0x501b80, 31);
	machine.write32(0x501b84, 30);
	machine.write32(0x501b88, 29);
	assert(!game::vr::completed_race_result_for(machine));
	machine.write8(0x501138, 0x19);
	const auto result = game::vr::completed_race_result_for(machine);
	assert(result && result->course == 2 && result->laps == 3 &&
		result->best_lap_ticks == 29 && result->total_ticks == 91);
	machine.write8(car + 0x70, 2);
	assert(!game::vr::completed_race_result_for(machine));
	machine.write8(car + 0x70, 3);
	machine.write32(0x501b84, 0);
	assert(!game::vr::completed_race_result_for(machine));
	machine.write32(0x501b84, 32);
	assert(!game::vr::completed_race_result_for(machine));
	machine.write32(0x501320, car + 1);
	assert(!game::vr::completed_race_result_for(machine));
}

static void local_join_screens()
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	model1 machine(std::move(regions));
	machine.nvram()[0xdf00] = 0;
	const auto camera_address = 0x500000 + *game::vr::PROFILE.camera_ram;
	machine.write32(camera_address, 0x502150);
	for (uint8_t phase : {0x03, 0x07, 0x10, 0x12, 0x14, 0x19, 0x1c, 0x1e}) {
		machine.work_ram()[0x1138] = phase;
		assert(game::vr::in_course_selection(machine) == (phase == 0x10));
		assert((game::vr::in_attract_mode(machine) || game::vr::in_course_selection(machine)) ==
			(phase == 0x03 || phase == 0x07 || phase == 0x10));
	}
	machine.work_ram()[0x1138] = 0x10;
	machine.write32(camera_address, 0x502000);
	assert(!game::vr::in_course_selection(machine));
	machine.write32(camera_address, 0x502150);
	machine.write8(*game::vr::PROFILE.mode_ram, game::vr::PROFILE.test_menu_mode);
	assert(!game::vr::in_course_selection(machine));
	machine.forget_camera();
	assert(!game::vr::in_course_selection(machine));
	machine.write32(camera_address, 0x502150);
	machine.work_ram()[0x1138] = 0x03;
	assert(game::vr::in_attract_mode(machine));
	machine.nvram()[0xdf00] = 0xff;
	assert(!game::vr::in_attract_mode(machine));
	machine.nvram()[0xdf00] = 0;
	machine.forget_camera();
	assert(!game::vr::in_attract_mode(machine));
}

static void rom_attract_menu(const char *dir)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	machine.reset();
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	rec::attach(machine.cpu(), "vr");
	assert(rec::build_native(machine.program_rom(), map));
	machine.run_cpu = [](int cycles) { rec::run(cycles); };
	int collision_frames = 0;
	for (int frame = 0; frame < 12000; frame++) {
		machine.run_frame();
		const auto phase = machine.work_ram()[0x1138];
		if ((phase == 0x03 || phase == 0x07) && machine.past_boot() &&
			machine.game_mode() == game::vr::PROFILE.test_menu_mode) {
			assert(machine.nvram()[0xdf00] != 0xff);
			assert(game::vr::in_attract_mode(machine));
			collision_frames++;
		}
	}
	assert(collision_frames > 0);
	for (int frame = 0; frame < 300 && machine.nvram()[0xdf00] != 0xff; frame++) {
		machine.m_inputs[0] = frame < 10 ? uint8_t(~0x04) : 0xff;
		machine.run_frame();
	}
	assert(machine.nvram()[0xdf00] == 0xff);
	assert(!game::vr::in_attract_mode(machine));
	printf("VR attract menu: %d real attract frames share the test-menu mode byte; service mode is excluded\n",
		collision_frames);
}

static void rival_pass_through()
{
	model1::regions regions;
	regions.title = game::id{"vr"};
	model1 machine(std::move(regions));
	const auto callbacks = game::vr::create_gameplay(machine);
	const auto state = std::static_pointer_cast<game::vr::gameplay_state>(callbacks.state);
	assert(callbacks.supported_cheats == (game::vr::PASS_THROUGH_RIVALS | game::vr::EXTEND_TIME));
	assert(machine.cheats() == 0 && machine.set_cheats(game::vr::PASS_THROUGH_RIVALS));
	assert(machine.cheats() == game::vr::PASS_THROUGH_RIVALS);
	assert(machine.set_cheats(0));
	assert(state->cheats == 0);

	constexpr uint32_t player = 0x400d00, rival = 0x400f80, other = 0x401200;
	machine.write32(0x501320, player);
	machine.write32(player, 0x80000000);
	machine.write32(rival, 0x80000000);
	machine.write32(other, 0x80000000);
	machine.cpu().set_reg(19, player);
	machine.cpu().set_reg(22, rival);
	constexpr uint32_t hit = 0x81234567, no_hit = 0x01234567;
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	state->cheats = game::vr::PASS_THROUGH_RIVALS;
	assert(callbacks.copro_result(0xfeb5db, hit) == no_hit);
	assert(callbacks.copro_result(0xfeb5db, no_hit) == no_hit);
	machine.enable_link({}, true);
	assert(!game::vr::single_player_cheats_available(machine));
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	machine.enable_link({}, false, true);
	assert(game::vr::single_player_cheats_available(machine));
	assert(callbacks.copro_result(0xfeb5db, hit) == no_hit);
	machine.disable_link();
	assert(callbacks.copro_result(0xfeb5db, hit) == no_hit);
	machine.cpu().set_reg(19, other);
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	machine.cpu().set_reg(19, player);
	machine.cpu().set_reg(22, player);
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	machine.cpu().set_reg(22, rival + 1);
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	machine.cpu().set_reg(22, rival);
	machine.write32(rival, 0);
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	machine.write32(rival, 0x80000000);
	machine.write32(player, 0);
	assert(callbacks.copro_result(0xfeb5db, hit) == hit);
	machine.write32(player, 0x80000000);
	assert(callbacks.copro_result(0xfec152, hit) == hit);
	assert(callbacks.copro_result(0xfec7e6, hit) == hit);
	callbacks.reset();
	assert(state->cheats == 0);
	puts("VR cheats: rival contacts bypassed only for active cars; track collision and default remain unchanged");
}

static void extended_time()
{
	model1::regions regions;
	regions.title = game::vr::ID;
	model1 machine(std::move(regions));
	machine.write32(0x501320, 0x400d00);
	machine.cpu().set_reg(25, 0x400d00);
	const auto write_time = [&](uint32_t pc, uint8_t phase, uint32_t time) {
		machine.cpu().pc_ref() = pc;
		machine.work_ram()[0x1138] = phase;
		machine.write32(0x50116c, time);
		return machine.read32(0x50116c);
	};
	assert(write_time(0xfe401a, 0x11, 2080) == 2080);
	assert(machine.set_cheats(game::vr::EXTEND_TIME | game::vr::PASS_THROUGH_RIVALS));
	assert(write_time(0xfe401a, 0x11, 2080) == 3040);
	assert(write_time(0xfea426, 0x14, 1000) == 1960);
	machine.cpu().set_reg(25, 0x400f80);
	assert(write_time(0xfea426, 0x14, 1000) == 1000);
	machine.cpu().set_reg(25, 0x400d00);
	assert(write_time(0xfe401a, 0x03, 2080) == 2080);
	assert(write_time(0xfea426, 0x03, 1000) == 1000);
	assert(write_time(0xfe47c1, 0x14, 1000) == 1000);
	assert(write_time(0xfea426, 0x14, 31900) == 31999);
	assert(write_time(0xfea426, 0x14, 0xffffffff) == 0xffffffff);
	machine.enable_link({}, true);
	assert(write_time(0xfe401a, 0x11, 2080) == 2080);
	assert(write_time(0xfea426, 0x14, 1000) == 1000);
	machine.enable_link({}, false, true);
	assert(write_time(0xfea426, 0x14, 1000) == 1960);
	machine.reset();
	assert(machine.cheats() == 0);
	puts("VR time cheat: race start and checkpoint bonuses, limits, and multiplayer gating passed");
}

static void rear_sky_heading()
{
	model1::regions regions;
	regions.title = game::id{"vr"};
	model1 machine(std::move(regions));
	machine.write32(0x501a2c, 0x12345678);
	for (uint32_t pc : {0xfe48cfu, 0xfe48dcu, 0xfe48e2u}) {
		machine.cpu().pc_ref() = pc;
		assert(machine.read32(0x501a2c) == 0x12345678);
		machine.set_rear_view(true);
		assert(machine.read32(0x501a2c) == (pc == 0xfe48dc ? 0x1234d678u : 0x12345678u));
		machine.set_rear_view(false);
	}
	machine.cpu().pc_ref() = 0;
	assert(machine.read32(0x501a2c) == 0x12345678);
	assert(!std::static_pointer_cast<game::vr::gameplay_state>(machine.game_state())->replay_sky);
	machine.write32(0x501320, 0x400d00);
	machine.write16(0x400d2c, 0x2000);
	machine.write16(0x400d4e, 0x4000);
	machine.write16(0x400d6e, 0);
	machine.write16(0x400eb8, 0);
	machine.cpu().pc_ref() = 0xfe48dc;
	assert(machine.read32(0x501a2c) == 0x12345678);
	const auto state = std::static_pointer_cast<game::vr::gameplay_state>(machine.game_state());
	assert(state->replay_sky && state->replay_sky->heading[0] == 256 && state->replay_sky->heading[1] == 512);
	machine.write8(0x501d02, 1);
	machine.write16(0x400d2c, 0x2100);
	assert(machine.read32(0x501a2c) == 0x12345678);
	assert(state->replay_sky->heading[0] == 264 && state->replay_sky->previous[0] == 256);
	machine.set_rear_view(true);
	machine.reset();
	assert(!machine.rear_view() && !state->replay_sky);
}

static void rear_camera_pivot()
{
	model1::regions regions;
	regions.title = game::id{"vr"};
	model1 machine(std::move(regions));
	auto callbacks = game::vr::create_gameplay(machine);
	machine.write32(0x501320, 0x400d00);
	machine.cpu().set_reg(31, 0x500100);
	machine.cpu().pc_ref() = 0xff8500;
	for (int camera = 0; camera < 4; camera++) {
		machine.write8(0x501d02, camera);
		machine.write32(0x500100, 0xfefb46);
		assert(callbacks.rear_view_pivot(0x400d00) == (camera != 1));
		assert(callbacks.replay_camera_target(0x400d00));
		assert(!callbacks.rear_view_pivot(0x400f80));
		machine.write32(0x500100, 0xfead29);
		assert(!callbacks.rear_view_pivot(0x400d00));
		assert(!callbacks.replay_camera_target(0x400d00));
	}
	machine.enable_link({});
	assert(callbacks.replay_camera_target(0x400d00));
	assert(!callbacks.replay_camera_target(0x400f80));
	assert(!callbacks.rear_view_pivot(0x400d00));
}

static void replay_standings()
{
	model1::regions regions;
	regions.title = game::vr::ID;
	regions.replay_presentation = true;
	regions.maincpu.resize(0x1000000, 0);
	auto put = [&](uint32_t address, uint32_t value) {
		for (int b = 0; b < 4; b++) regions.maincpu[address + b] = uint8_t(value >> (8 * b));
	};
	for (uint32_t color = 0; color < 4; color++) {
		const uint32_t image = 0x200000 + color * 32;
		put(0xfd49a1 + color * 4, image);
		put(image, 0x9000 + color * 16);
		put(image + 4, 1);
		put(image + 8, 1);
		regions.maincpu[image + 12] = uint8_t(color);
	}
	model1 machine(std::move(regions));
	machine.work_ram()[0x1138] = 0x14;
	machine.write32(0x501320, 0x400d00);
	machine.write8(0x40d833, 0x0f);
	for (uint32_t i = 0; i < 4; i++) {
		const uint32_t car = 0x400d00 + i * 0x280;
		machine.write32(car, 0x80000000);
		machine.write8(car + 4, i);
		machine.write8(car + 0xb6, i);
		machine.write8(car + 0x1b0, 3 - i);
	}
	machine.write8(0x40d826, 1);
	assert(game::vr::replay_standings_tiles(machine).empty());
	machine.write8(0x40d826, 4);
	const auto hash = input_replay::ram_hash(machine);
	const auto standings = game::vr::replay_standings_tiles(machine);
	assert(input_replay::ram_hash(machine) == hash && standings.size() == 9);
	assert(standings[0].col == 4 && standings[0].row == 31);
	for (int i = 0; i < 4; i++) {
		assert(standings[1 + i * 2].col == 1 && standings[1 + i * 2].row == 34 + i * 3);
		assert(standings[1 + i * 2].entries.front() == 0x86e6 + i * 6);
		assert(standings[2 + i * 2].entries.front() == 0x9000 + (3 - i) * 17);
	}
	assert(game::vr::replay_caption_tiles(machine) == standings);
	machine.write8(0x400d00 + 0x1b0, 0);
	machine.write8(0x401480 + 0x1b0, 3);
	const auto reordered = game::vr::replay_standings_tiles(machine);
	assert(reordered[2].entries.front() == 0x9000 && reordered[8].entries.front() == 0x9033);
	machine.write8(0x40d833, 0x07);
	assert(game::vr::replay_standings_tiles(machine).empty());
	machine.write8(0x40d826, 2);
	machine.write8(0x40d833, 0x03);
	machine.write8(0x400f80 + 0x1b0, 1);
	const auto two = game::vr::replay_standings_tiles(machine);
	assert(two.size() == 5 && two[0].row == 37);
	assert(two[2].entries.front() == 0x9000 && two[4].entries.front() == 0x9011);
	machine.work_ram()[0x1138] = 0x10;
	assert(game::vr::replay_standings_tiles(machine).empty());
}

static void replay_cockpit_parts()
{
	model1::regions regions;
	regions.title = game::id{"vr"};
	regions.replay_presentation = true;
	regions.maincpu.resize(0x1000000, 0xff);
	auto put = [&](uint32_t address, uint32_t value) {
		for (int b = 0; b < 4; b++) regions.maincpu[address + b] = uint8_t(value >> (8 * b));
	};
	put(0x200000, 500);
	put(0x200004, 0x40100);
	put(0x200008, 600);
	put(0x20000c, 0x40200);
	put(0x2e06a0, 700);
	constexpr std::array<uint32_t, 4> wheel_descriptors{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};
	constexpr std::array<uint32_t, 4> wheel_polygons{0x128975, 0x128d37, 0x128794, 0x128b56};
	for (size_t i = 0; i < wheel_descriptors.size(); ++i)
		put(wheel_descriptors[i], wheel_polygons[i]);
	for (int i = 0; i < 8; ++i) put(0xfd4a19 + i * 4, 0x2e06a0);
	model1 machine(std::move(regions));
	const auto callbacks = game::vr::create_gameplay(machine);
	machine.write32(0x501320, 0x400d00);
	machine.write32(0x400da2, 0x200000);
	machine.write32(0x400d18, 0x200008);
	model1::replay_camera camera;
	camera.view = 1;
	camera.cockpit = true;
	assert(machine.set_replay_camera(camera));
	for (uint32_t mode : {0u, 1u, 2u}) {
		machine.write32(0x501a28, mode);
		const auto ram = input_replay::ram_hash(machine);
		for (uint32_t owner : {0x400d00u, 0x400f80u}) {
			uint32_t texture = 0x40000, polygon = 0x128975, size = 100;
			assert(callbacks.replay_camera_model(owner, texture, polygon, size));
			assert(texture == 0x40000 && polygon == 0x128975 && size == 100);
		}
		uint32_t texture = 0x40200, polygon = 600, size = 100;
		assert(callbacks.replay_camera_model(0x400d00, texture, polygon, size));
		assert(texture == 0x40100 && polygon == 500 && size == 0);
		polygon = 700;
		assert(!callbacks.replay_camera_model(0x400d00, texture, polygon, size));
		assert(input_replay::ram_hash(machine) == ram);
	}
	camera.view = 0;
	camera.cockpit = false;
	for (uint32_t target : {0u, 0x400f80u}) {
		camera.owner = target;
		assert(machine.set_replay_camera(camera));
		const auto ram = input_replay::ram_hash(machine);
		for (uint32_t wheel : wheel_polygons) {
			uint32_t texture = 0x40000, polygon = wheel, size = 100;
			assert(callbacks.replay_camera_model(0x400d00, texture, polygon, size));
			assert(texture == 0x40000 && polygon == wheel && size == 100);
		}
		uint32_t texture = 0x40000, polygon = 800, size = 100;
		assert(!callbacks.replay_camera_model(0x400d00, texture, polygon, size));
		assert(input_replay::ram_hash(machine) == ram);
	}
	assert(machine.set_replay_camera(std::nullopt));
	uint32_t texture = 0x40000, polygon = 800, size = 100;
	assert(callbacks.replay_camera_model(0x400d00, texture, polygon, size));
	puts("VR replay cockpit: player and rival tires retained without simulation writes");
}

static void observed_race()
{
	model1::regions a, b;
	a.title = b.title = game::id{"vr"};
	model1 master(std::move(a)), monitor(std::move(b));
	master.enable_link({}, true);
	monitor.enable_link({}, true);
	master.link()->set_cn(1);
	monitor.link()->set_cn(1);
	master.link()->write(2, 1);
	master.work_ram()[0x1138] = monitor.work_ram()[0x1138] = 0x14;
	const auto callbacks = game::vr::create_gameplay(monitor);
	const auto state = std::static_pointer_cast<game::vr::gameplay_state>(callbacks.state);
	for (int racers : {1, 2}) {
		master.link()->write(3, uint8_t(racers));
		for (size_t i = 0xd00; i < 0x3500; i++) {
			master.nvram()[i] = uint8_t(i * 19 + 7);
			monitor.nvram()[i] = uint8_t(i * 23 + 3);
		}
		for (int i = 0; i < 16; i++) {
			master.write8(0x400d04 + uint32_t(i) * 0x280, uint8_t(i));
			monitor.write8(0x400d04 + uint32_t(i) * 0x280, uint8_t(i));
		}
		const auto original = monitor.nvram(), source = master.nvram();
		callbacks.observe(&master);
		assert(state->observed_racers == racers);
		// The snapshot is immutable even if the source advances before it is drawn.
		const uint32_t source_position = master.read32(0x40121e);
		master.write32(0x40121e, 0x12345678);
		for (int i = 0; i < 16; i++) {
			const uint32_t car = 0x400d00 + uint32_t(i) * 0x280;
			monitor.cpu().set_reg(25, car);
			const auto before = monitor.nvram();
			assert(callbacks.read_value(0xfedd6b, car + 0x35, 0xabcd) == 0xabcd);
			assert(monitor.nvram() == before);
			const auto result = callbacks.read_value(0xfedd6b, car + 0x34, 0xabcd);
			const size_t offset = car - 0x400000;
			if (i < racers) {
				assert(result == 0xabcd && monitor.nvram() == before);
			} else {
				assert(result == uint16_t(source[offset + 0x34] | uint16_t(source[offset + 0x35]) << 8));
				assert(std::equal(source.begin() + offset, source.begin() + offset + 4,
					monitor.nvram().begin() + offset));
				assert(std::equal(original.begin() + offset + 4, original.begin() + offset + 0x14,
					monitor.nvram().begin() + offset + 4));
				assert(std::equal(source.begin() + offset + 0x14, source.begin() + offset + 0x1c6,
					monitor.nvram().begin() + offset + 0x14));
				assert(std::equal(original.begin() + offset + 0x1c6, original.begin() + offset + 0x280,
					monitor.nvram().begin() + offset + 0x1c6));
			}
		}
		master.write32(0x40121e, source_position);
		assert(master.nvram() == source);
		for (uint8_t phase : {0x03, 0x10, 0x12, 0x19, 0x1c, 0x1e}) {
			monitor.work_ram()[0x1138] = phase;
			callbacks.observe(&master);
			assert(state->observed_racers == 0);
		}
		monitor.work_ram()[0x1138] = 0x14;
		monitor.write8(0x501934, 1);
		callbacks.observe(&master);
		assert(state->observed_racers == 0);
		monitor.write8(0x501934, 0);
		callbacks.observe(&master);
		assert(state->observed_racers == racers);
		callbacks.observe(nullptr);
		assert(state->observed_racers == 0);
		callbacks.observe(&master);
		callbacks.reset();
		assert(state->observed_racers == 0);

		callbacks.observe(&master);
		assert(state->observed_racers == racers);
		master.reset();
		assert(master.work_ram()[0x1138] == 0x14);
		assert(master.link()->read(2) == 0 && !master.link()->ready());
		const auto before_reset_observation = monitor.nvram();
		callbacks.observe(&master);
		assert(state->observed_racers == 0);
		assert(callbacks.read_value(0xfedd6b, 0x4032b4, 0xabcd) == 0xabcd);
		assert(monitor.nvram() == before_reset_observation);
		master.link()->set_cn(1);
		master.link()->write(2, 1);
		master.link()->write(3, uint8_t(racers));
		callbacks.observe(&master);
		assert(state->observed_racers == racers);

		monitor.reset();
		assert(monitor.work_ram()[0x1138] == 0x14 && !monitor.link()->ready());
		callbacks.observe(&master);
		assert(state->observed_racers == 0);
		monitor.link()->set_cn(1);
		callbacks.observe(&master);
		assert(state->observed_racers == racers);

		master.reset();
		monitor.reset();
		callbacks.observe(&master);
		assert(state->observed_racers == 0);
		master.link()->set_cn(1);
		master.link()->write(2, 1);
		monitor.link()->set_cn(1);
	}
}

static void scripted_inputs()
{
	const auto title = game::id{ "vr" };
	assert(!game::make_auto_play(title, "unknown", 12345, true));
	auto medium = game::make_auto_play(title, "intermediate", 12345, false);
	assert(medium && medium->frame(3068).analog[0] == 0xb0);
	assert(medium->frame(3130).analog[0] == 0xb0);
	assert(medium->frame(3339).analog[0] == 0xb0);
	auto views = game::make_auto_play(title, "views", 12345, false);
	assert(views);
	for (int view = 0; view < 4; view++) {
		const int f = 4000 + view * 900;
		const auto pressed = views->frame(f).pressed;
		if (view < 3) assert(pressed[0] == uint8_t(0x20 << view));
		else assert(pressed[1] & 0x01);
		const auto released = views->frame(f + 6).pressed;
		assert(!(released[0] & 0xe0) && !(released[1] & 0x01));
	}
	auto service = game::make_auto_play(title, "service", 12345, true);
	assert(service && service->frame(3000).pressed[0] == 0x04);
	assert(service->frame(3006).pressed[0] == 0);
	assert(service->frame(6000).pressed[1] == 0x01);
	assert(service->frame(6006).pressed[1] == 0);
	model1::regions regions;
	regions.title = title;
	model1 machine(std::move(regions));
	assert(service->check(6006, machine).empty());
	assert(!service->finish().empty());
	machine.nvram()[0xdf00] = 0xff;
	assert(service->check(6007, machine).empty());
	assert(!service->finish().empty());
	machine.nvram()[0xdf00] = 0;
	assert(service->check(6008, machine).empty());
	assert(service->finish().empty());
	auto qualifying = game::make_auto_play(title, "qualifying", 12345, true);
	assert(qualifying && qualifying->min_frames() == 26000);
	assert(!qualifying->finish().empty());
	assert(qualifying->frame(3000).pressed[0] == 0x04);
	assert(qualifying->frame(3420).pressed[0] == 0x40);
	assert(qualifying->frame(3580).pressed[1] == 0x01);
	assert(qualifying->frame(4560).pressed[1] == 0x01);
	assert(qualifying->frame(6000).pressed[0] == 0x01);
	assert(qualifying->frame(6060).pressed[0] == 0);
	assert(qualifying->frame(6120).pressed[0] == 0x10);
	assert((qualifying->frame(6130).analog == std::array<int, 8>{ 0x80, 0xff, 0x30, -1, -1, -1, -1, -1 }));
	auto unchecked = game::make_auto_play(title, "qualifying", 12345, false);
	assert(unchecked && unchecked->min_frames() == 0 && unchecked->finish().empty());
	assert(unchecked->frame(6130).analog == qualifying->frame(6130).analog);
	auto compatible = game::make_auto_play(title, "views", 12345, false);
	assert(compatible->frame(4000, machine).pressed == views->frame(4000).pressed);
}

static void language_settings(bool board)
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	if (board) regions.ioboard.resize(0x10000, 0xff);
	model1 machine(std::move(regions));
	assert(bool(machine.eeprom_words()) == board);
	using game::vr::language_value;
	using game::vr::set_language;
	auto read = [&] {
		std::array<uint16_t, 64> words;
		for (int i = 0; i < 64; i++)
			words[i] = board ? machine.eeprom_words()[i] :
				uint16_t(machine.eeprom()[2 * i] << 8 | machine.eeprom()[2 * i + 1]);
		return words;
	};
	auto write = [&](const std::array<uint16_t, 64> &words) {
		for (int i = 0; i < 64; i++)
			if (board) machine.eeprom_words()[i] = words[i];
			else {
				machine.eeprom()[2 * i] = uint8_t(words[i] >> 8);
				machine.eeprom()[2 * i + 1] = uint8_t(words[i]);
			}
	};
	std::array<uint16_t, 64> words{};
	write(words);
	assert(language_value(machine) == -1);
	assert(!set_language(machine, 1) && read() == words);
	for (int i = 0; i < 64; i++) words[i] = uint16_t(0x4321 + 173 * i);
	words[0] = 0x5345; words[1] = 0x4741;
	words[13] = 0xab00;
	write(words);
	assert(language_value(machine) == 0);
	assert(set_language(machine, 1));
	auto english = read();
	assert(language_value(machine) == 1 && english[13] == 0xab02);
	for (int i = 0; i < 64; i++)
		if (i != 4 && i != 13) assert(english[i] == words[i]);
	uint16_t crc = 0;
	for (int bit = 5 * 16; bit < 64 * 16; bit++) {
		const bool input = (english[bit / 16] >> (15 - bit % 16)) & 1;
		const bool top = crc & 0x8000;
		crc = uint16_t(crc << 1);
		if (top != input) crc ^= 0x1021;
	}
	assert(english[4] == uint16_t(crc >> 8 | crc << 8));
	assert(!set_language(machine, 1) && read() == english);
	assert(!set_language(machine, -1) && !set_language(machine, 2) && read() == english);
	assert(set_language(machine, 0) && language_value(machine) == 0);
	assert(read()[13] == 0xab00);
	words[13] = 0xab01;   // Keep an existing U.S. region when English is already selected.
	write(words);
	assert(language_value(machine) == 1);
	assert(!set_language(machine, 1) && read() == words);
}

static void machine_settings(bool board)
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	if (board) regions.ioboard.resize(0x10000, 0xff);
	model1 machine(std::move(regions));
	auto read = [&] {
		std::array<uint16_t, 64> words;
		for (int i = 0; i < 64; i++)
			words[i] = board ? machine.eeprom_words()[i] :
				uint16_t(machine.eeprom()[2 * i] << 8 | machine.eeprom()[2 * i + 1]);
		return words;
	};
	auto write = [&](const std::array<uint16_t, 64> &words) {
		for (int i = 0; i < 64; i++)
			if (board) machine.eeprom_words()[i] = words[i];
			else {
				machine.eeprom()[2 * i] = uint8_t(words[i] >> 8);
				machine.eeprom()[2 * i + 1] = uint8_t(words[i]);
			}
	};
	using game::vr::machine_setting;
	using game::vr::machine_setting_value;
	using game::vr::set_machine_setting;
	std::array<uint16_t, 64> words{};
	write(words);
	assert(machine_setting_value(machine, machine_setting::car_color) == -1);
	assert(!set_machine_setting(machine, machine_setting::car_color, 1) && read() == words);
	for (int i = 0; i < 64; i++) words[i] = uint16_t(0x1243 + i * 173);
	words[0] = 0x5345; words[1] = 0x4741;
	words[16] = 0x0100; words[17] = 0;
	write(words);
	constexpr std::array<int, 4> offsets{ 0x22, 0x23, 0x21, 0x20 };
	constexpr std::array<int, 4> counts{ 8, 2, 4, 4 };
	for (size_t i = 0; i < counts.size(); i++) {
		const auto setting = machine_setting(i);
		for (int value = 0; value < counts[i]; value++) {
			const auto before = read();
			const int previous = machine_setting_value(machine, setting);
			assert(set_machine_setting(machine, setting, value) == (previous != value));
			const auto after = read();
			assert(machine_setting_value(machine, setting) == value);
			const int shift = offsets[i] % 2 ? 0 : 8;
			for (int word = 0; word < 64; word++)
				if (word != 4 && word != offsets[i] / 2) assert(after[word] == before[word]);
			assert(after[offsets[i] / 2] ==
				uint16_t((before[offsets[i] / 2] & ~(0xff << shift)) | (value << shift)));
			if (previous != value) {
				uint16_t crc = 0;
				for (int bit = 5 * 16; bit < 64 * 16; bit++) {
					const bool input = (after[bit / 16] >> (15 - bit % 16)) & 1;
					const bool top = crc & 0x8000;
					crc = uint16_t(crc << 1);
					if (top != input) crc ^= 0x1021;
				}
				assert(after[4] == uint16_t(crc >> 8 | crc << 8));
			}
			assert(!set_machine_setting(machine, setting, value) && read() == after);
		}
		const auto before = read();
		assert(!set_machine_setting(machine, setting, -1) && read() == before);
		assert(!set_machine_setting(machine, setting, counts[i]) && read() == before);
	}
	// MONITOR TYPE: EEPROM byte 0x0b, word 5's low byte (the first word the CRC covers)
	for (int value : { 1, 0, 1 }) {
		const auto before = read();
		const int previous = game::vr::monitor_type(machine);
		assert(game::vr::set_monitor_type(machine, value) == (previous != value));
		const auto after = read();
		assert(game::vr::monitor_type(machine) == value);
		assert(after[5] == uint16_t((before[5] & 0xff00) | value));
		for (int word = 0; word < 64; word++)
			if (word != 4 && word != 5) assert(after[word] == before[word]);
		uint16_t crc = 0;
		for (int bit = 5 * 16; bit < 64 * 16; bit++) {
			const bool input = (after[bit / 16] >> (15 - bit % 16)) & 1;
			const bool top = crc & 0x8000;
			crc = uint16_t(crc << 1);
			if (top != input) crc ^= 0x1021;
		}
		assert(after[4] == uint16_t(crc >> 8 | crc << 8));
	}
	const auto before = read();
	assert(!game::vr::set_monitor_type(machine, 2) && !game::vr::set_monitor_type(machine, -1) && read() == before);
}

static void scenery_lists()
{
	uint32_t word = 0;   // the display-list word matrix_objects is told was written
	model1::regions regions;
	regions.title = game::id{ "vr" };
	regions.maincpu.resize(0x1000000, 0xff);
	regions.polygons.resize(0x2000);
	auto write_rom = [&](uint32_t at, uint32_t value) {
		for (int b = 0; b < 4; b++) regions.maincpu[at + b] = uint8_t(value >> (8 * b));
	};
	for (int cell = 0; cell < 256; cell++) {
		const uint32_t record = 0x9000 + uint32_t(cell) * 24;
		write_rom(0x8000 + uint32_t(cell) * 4, record);
		write_rom(record, 1 + uint32_t(cell));
		write_rom(record + 4, 0x40000 + uint32_t(cell));
		write_rom(record + 8, 10);
		write_rom(record + 12, 0);
	}
	write_rom(0x7000, 500);
	write_rom(0x7004, 0x40123);
	write_rom(0x7008, 1);
	write_rom(0x700c, 0);
	const auto original_rom = regions.maincpu;
	model1 machine(std::move(regions));
	auto &ram = machine.work_ram();
	v60_bus &bus = machine;
	auto callbacks = game::vr::create_gameplay(machine);
	auto state = std::static_pointer_cast<game::vr::gameplay_state>(callbacks.state);
	state->lod = true;
	assert(machine.program_rom() == original_rom);
	for (bool lod : { false, true })
	for (int budget : { -10, 0, 10, 5000 })
	for (int center = 0; center < 256; center++) {
		state->lod = lod;
		std::fill(ram.begin(), ram.end(), 0xcd);
		bus.write32(0x501368, 0x407900);
		std::fill_n(ram.begin() + 0x1aa0, 32, 0);
		const int cx = center & 15, cy = center >> 4;
		int n = 0;
		for (int dy = -2; dy <= 2; dy++)
			for (int dx = -2; dx <= 2; dx++) {
				const int x = cx + dx, y = cy + dy;
				if (x < 0 || x > 15 || y < 0 || y > 15) continue;
				const int cell = y * 16 + x;
				ram[0x1cc1 + n++] = uint8_t(cell);
				ram[0x1aa0 + cell / 8] |= uint8_t(1u << (cell % 8));
			}
		ram[0x1cc0] = uint8_t(n);
		bus.write32(0x501948, 0x8000);
		bus.write32(0x5011a0, 37);
		bus.write32(0x5011b0, uint32_t(37 + budget));
		bus.write32(0x500100, 0xff846f);
		machine.cpu().set_reg(31, 0x500100);
		machine.cpu().set_reg(22, uint32_t(center));
		machine.cpu().pc_ref() = 0xff7dc5;
		const auto before = ram;
		callbacks.work_ram_written(0xff);
		assert(callbacks.matrix_objects(word).empty());
		machine.cpu().pc_ref() = 0xff8500;
		const auto objects = callbacks.matrix_objects(word);
		const int submitted = lod ? std::clamp(budget / 10 + 1, 1, n) : n;
		assert(objects.size() == size_t(256 - submitted));
		std::array<bool, 256> seen{};
		for (int i = 0; i < submitted; i++) seen[ram[0x1cc1 + i]] = true;
		int last_distance = -1;
		for (const auto &object : objects) {
			const int cell = int(object.polygon) - 1;
			assert(cell >= 0 && cell < 256 && !seen[cell]);
			seen[cell] = true;
			assert(object.texture == 0x40000 + uint32_t(cell) && object.size == 0);
			const int dx = (cell & 15) - cx, dy = (cell >> 4) - cy;
			const int distance = dx * dx + dy * dy;
			assert(distance >= last_distance);
			last_distance = distance;
		}
		assert(std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }));
		assert(callbacks.matrix_objects(word).empty());
		assert(ram == before && machine.program_rom() == original_rom);
	}
	for (int center = 0; center < 256; center++)
	for (bool full : { false, true })
	for (bool rear : { false, true }) {
		state->extended_draw_distance = full;
		machine.set_rear_view(rear);
		ram[0x1cc0] = 1;
		ram[0x1cc1] = uint8_t(center);
		machine.cpu().set_reg(21, uint32_t(center));
		machine.cpu().set_reg(22, uint32_t(center));
		machine.cpu().pc_ref() = 0xff7dc5;
		callbacks.work_ram_written(0xff);
		const auto before = ram;
		machine.cpu().pc_ref() = 0xff8500;
		const auto objects = callbacks.matrix_objects(word);
		std::array<bool, 256> seen{};
		for (const auto &object : objects) {
			const int cell = int(object.polygon) - 1;
			assert(cell >= 0 && cell < 256 && !seen[cell]);
			seen[cell] = true;
		}
		for (int cell = 0; cell < 256; cell++) {
			const bool nearby = std::abs((cell & 15) - (center & 15)) <= 2 &&
				std::abs((cell >> 4) - (center >> 4)) <= 2;
			assert(bool(state->nearby_scenery[cell / 32] & (1u << (cell % 32))) == nearby);
			assert(seen[cell] == (cell != center && (full || (rear && nearby))));
		}
		assert(ram == before && machine.program_rom() == original_rom);
	}
	for (bool full : { false, true })
	for (bool rear : { false, true })
	for (bool nearby : { false, true })
	for (bool visible : { false, true }) {
		game::vr::set_extended_draw_distance(machine, full);
		state->extended_draw_distance = full;
		machine.set_rear_view(rear);
		state->nearby_scenery.fill(0);
		state->nearby_scenery[0] = nearby ? 1 : 0;
		machine.write32(0x501368, 0x407980);
		machine.write32(0x407900, 0x80000000);
		machine.write32(0x40790a, 0xffcc7d);
		machine.write16(0x407934, 0);
		machine.write32(0x501ac0, visible ? 1 : 0);
		machine.write32(0x40794c, 0x7000);
		for (const auto &[offset, value] : std::array<std::pair<uint32_t, float>, 5>{ {
			{ 0x1e, 10 }, { 0x22, 20 }, { 0x26, 30 }, { 0x5e, 2 }, { 0x67, -.5f }
		} }) machine.write32(0x407900 + offset, std::bit_cast<uint32_t>(value));
		for (uint32_t offset : { 0x2au, 0x2cu, 0x2eu }) machine.write16(0x407900 + offset, 0);
		const auto before = ram;
		state->scenery_pending = true;
		const auto objects = callbacks.matrix_objects(word);
		int boards = 0;
		for (const auto &object : objects)
			if (object.owner) {
				boards++;
				assert(object.owner == 0x407900 && object.polygon == 500 && object.texture == 0x40123);
				assert(object.transform);
				const auto &pose = *object.transform;
				assert(pose[0] == 1 && pose[4] == 1 && pose[8] == 1);
				assert(pose[9] == 10 && pose[10] == 21.5f && pose[11] == 30);
			}
		assert(boards == int(full || (rear && nearby && !visible)));
		assert(callbacks.object(0x407900, 0x40123, 500, 1, nullptr).hidden == full);
		assert(!callbacks.object(0x407900, 0x40123, 500, 0, nullptr).hidden);
		assert(ram == before);
	}
	state->extended_draw_distance = true;
	for (uint32_t handler : {0xffcc7du, 0xffd2d8u, 0xffc380u, 0xffacf0u})
	for (uint32_t flags : {0u, 0x10000u})
	for (uint16_t cell : {uint16_t(0), uint16_t(0xffff)}) {
		machine.write32(0x407900, flags);
		machine.write32(0x40790a, handler);
		machine.write16(0x407934, cell);
		state->scenery_pending = true;
		const auto before = machine.nvram();
		const auto objects = callbacks.matrix_objects(word);
		assert(std::none_of(objects.begin(), objects.end(), [](const auto &object) {
			return object.owner == 0x407900;
		}));
		assert(machine.nvram() == before);
	}
	machine.set_rear_view(false);
	state->extended_draw_distance = true;
	machine.write32(0x501368, 0x407900);
	machine.cpu().pc_ref() = 0xff7dc5;
	callbacks.work_ram_written(0xff);
	bus.write32(0x500100, 0xffddd4);
	machine.cpu().pc_ref() = 0xff8500;
	assert(callbacks.matrix_objects(word).empty() && state->scenery_pending);
	bus.write32(0x500100, 0xff846f);
	assert(!callbacks.matrix_objects(word).empty() && !state->scenery_pending);
	state->extended_draw_distance = false;
	callbacks.work_ram_written(0xff);
	assert(callbacks.matrix_objects(word).empty());
	bus.write32(0x5011b0, 5000);
	assert(bus.read32(0x5011b0) == 5000);
	state->extended_draw_distance = true;
	callbacks.reset();
	assert(!state->scenery_pending);
	machine.cpu().pc_ref() = 0;
	bus.write8(0x501cc0, 0);
	auto machine_state = std::static_pointer_cast<game::vr::gameplay_state>(machine.game_state());
	assert(!machine_state->scenery_pending);
	machine.cpu().pc_ref() = 0xff7dc5;
	bus.write8(0x501cc1, 0);
	assert(!machine_state->scenery_pending);
	bus.write8(0x501cc0, 0);
	assert(machine_state->scenery_pending);
	machine.reset();
	assert(!machine_state->scenery_pending);
}

static void lod_settings()
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	model1 machine(std::move(regions));
	machine.cpu().set_reg(31, 0x500100);
	const auto state = std::static_pointer_cast<game::vr::gameplay_state>(machine.game_state());
	assert(!state->lod);
	machine.write32(0x5011b0, 5500);
	for (uint32_t pc : { 0xff848au, 0xff84a2u, 0xff8571u, 0u }) {
		machine.cpu().pc_ref() = pc;
		assert(machine.read32(0x5011b0) == (pc == 0xff848a || pc == 0xff84a2 ? 0x7fffffffu : 5500u));
		assert(machine.work_ram()[0x11b0] == uint8_t(5500));
	}
	for (uint32_t caller : { 0xfefbf5u, 0xff0d3bu, 0xff7364u, 0xffaaedu, 0xffac09u, 0xffaf07u }) {
		for (float distance : { -100.0f, -0.0f, 0.0f, 0.1f, 40.0f, 10000.0f }) {
			assert(game::vr::lod_distance(true, caller, distance) == distance);
			const float full = game::vr::lod_distance(false, caller, distance);
			if (caller == 0xfefbf5 || caller == 0xff0d3b) assert(full < 0);
			else assert(full == distance);
		}
	}
	game::vr::set_lod(machine, true);
	assert(state->lod);
	machine.cpu().pc_ref() = 0xff84a2;
	assert(machine.read32(0x5011b0) == 5500);
	machine.reset();
	assert(state->lod);
	game::vr::set_lod(machine, false);
	assert(!state->lod);
}

static void rival_player_models()
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	regions.maincpu.resize(0x1000000);
	const auto write_rom = [&](uint32_t address, uint32_t value) {
		std::memcpy(regions.maincpu.data() + address, &value, sizeof value);
	};
	// Rival row 3 near/far bodies; player livery 5 body and far body.
	write_rom(0xfcd395 + 3 * 32, 0x200000);
	write_rom(0xfcd395 + 3 * 32 + 4, 0x200000);
	write_rom(0xfcd395 + 3 * 32 + 12, 0x200010);
	write_rom(0xfcd395 + 3 * 32 + 0x14, 2);
	write_rom(0xfcd195 + 5 * 32 + 4, 0x200020);
	write_rom(0xfcd195 + 5 * 32 + 12, 0x200030);
	write_rom(0x200000, 0x1000); write_rom(0x200004, 0x50000);
	write_rom(0x200010, 0x1100); write_rom(0x200014, 0x50010);
	write_rom(0x200020, 0x2000); write_rom(0x200024, 0x60000);
	write_rom(0x200030, 0x2100); write_rom(0x200034, 0x60010);
	for (uint32_t i = 0; i < 8; ++i) {
		write_rom(0xff13b9 + i * 4, 0x200100 + i * 16);
		write_rom(0x200100 + i * 16, 0x3000 + i);
	}
	constexpr std::array<uint32_t, 4> wheel_descriptors{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};
	for (uint32_t i = 0; i < wheel_descriptors.size(); ++i) {
		write_rom(wheel_descriptors[i], 0x4000 + i);
		write_rom(wheel_descriptors[i] + 4, 0x70000 + i);
	}
	regions.polygons.resize((0x2100 + 6 + 6 * 10 + 1) * 4);
	for (uint32_t polygon : {0x1000u, 0x2000u, 0x2100u}) {
		const float initial[] = {0, 0, 0, 0, 1, 0};
		std::memcpy(regions.polygons.data() + polygon * 4, initial, sizeof initial);
		for (int face = 0; face < 6; face++) {
			const uint32_t flags = 0x1201;
			const float points[] = {0, 0, 1, float(face + 1), 0, 0, float(face + 1), 1, 0};
			const size_t at = (polygon + 6 + face * 10) * 4;
			std::memcpy(regions.polygons.data() + at, &flags, sizeof flags);
			std::memcpy(regions.polygons.data() + at + 4, points, sizeof points);
		}
	}
	model1 machine(std::move(regions));
	model1::simulation_state saved;
	assert(machine.save_simulation_state(saved));
	const std::array<uint16_t, 6> rival_pens{0x104, 0x106, 0x108, 0x10f, 0x13, 0x0d};
	for (int i = 0; const uint16_t pen : rival_pens)
		saved.tgp_ram[0x10001 + i++] = pen;
	for (int i = 0; i < 6; i++)
		for (uint32_t texture : {0x20001u, 0x20011u})
			saved.tgp_ram[texture + i] = i == 5 ? 0x0d : i == 4 ? 0x1f : 0x1e6;
	assert(machine.load_simulation_state(saved));
	const auto callbacks = game::vr::create_gameplay(machine);
	machine.write32(0x501320, 0x400d00);
	constexpr uint32_t rival = 0x400f80;
	machine.write32(rival, 0x80000000);
	machine.write32(rival + 0x18, 0x200000);
	machine.write32(rival + 0xa8, 0x200010);
	machine.write32(rival + 0xac, 0x200000);
	const auto replace = [&](uint32_t owner, uint32_t polygon) {
		uint32_t texture = 0x40000, size = 100;
		callbacks.object_model(owner, texture, polygon, size);
		return std::array<uint32_t, 3>{ polygon, texture, size };
	};
	assert((replace(0x400d00 + 0x280, 0x1000) == std::array<uint32_t, 3>{ 0x1000, 0x40000, 100 }));
	assert(callbacks.object_parts(rival, 0x1000).empty());
	assert(callbacks.object_visible(rival, 0x3000));
	std::static_pointer_cast<game::vr::gameplay_state>(callbacks.state)->player_model_rivals = true;
	assert((replace(0x400d00 + 0x280, 0x1000) == std::array<uint32_t, 3>{ 0x2000, 0x60000, 0 }));
	const auto paint = callbacks.object(0x400f80, 0x60000, 0x2000, 0, nullptr).surface;
	assert(paint);
	for (int i = 0; i < 6; i++) {
		game::surface_effects surface{uint16_t(0xa000 | (i == 5 ? 0x0d : i == 4 ? 0x1f : 0x1e6))};
		paint(i, 0x1201, {0, 0, 1}, false, surface);
		assert(surface.material == (0xa000 | rival_pens[i]));
	}
	assert((replace(0x400d00 + 0x280, 0x1100) == std::array<uint32_t, 3>{ 0x2000, 0x60000, 0 }));
	game::surface_effects far_surface{0x1e6};
	callbacks.object(0x400f80, 0x60000, 0x2000, 0, nullptr).surface(2, 0x1201, {0, 0, 1}, false, far_surface);
	assert(far_surface.material == 0x108);
	for (uint32_t body : {0x1000u, 0x1100u}) {
		const auto before = machine.nvram();
		const auto wheels = callbacks.object_parts(rival, body);
		assert(wheels.size() == 4 && machine.nvram() == before);
		for (uint32_t i = 0; i < wheels.size(); ++i)
			assert(wheels[i].owner == rival && wheels[i].polygon == 0x4000 + i &&
				wheels[i].texture == 0x70000 + i && wheels[i].transform);
	}
	assert(!callbacks.object_visible(rival, 0x3000));
	assert(callbacks.object_visible(rival, 0x1000));
	assert(callbacks.object_visible(0x400d00, 0x3000));
	assert(callbacks.object_parts(0x400d00, 0x1000).empty());
	machine.write16(rival + 0x191, 1);
	machine.write32(rival, 0x80000000 | (1u << 20));
	assert(callbacks.object_parts(rival, 0x1000).size() == 3);
	assert((replace(0x400d00 + 0x280, 0x1200) == std::array<uint32_t, 3>{ 0x1200, 0x40000, 100 }));
	assert((replace(0x400d00, 0x1000) == std::array<uint32_t, 3>{ 0x1000, 0x40000, 100 }));
	assert((replace(1, 0x1000) == std::array<uint32_t, 3>{ 0x1000, 0x40000, 100 }));
	game::surface_effects untouched{0x1e6};
	callbacks.object(0x400f80, 0x60000, 0x2000, 0, nullptr).surface(0, 0x1201, {0, 0, 1}, false, untouched);
	assert(untouched.material == 0x1e6);
	// Cached geometry follows live material uploads rather than caching the colours.
	for (int i = 0; i < 6; i++) saved.tgp_ram[0x10001 + i] = 0x108;
	assert(machine.load_simulation_state(saved));
	replace(0x400f80, 0x1000);
	game::surface_effects updated{0x1e6};
	callbacks.object(0x400f80, 0x60000, 0x2000, 0, nullptr).surface(0, 0x1201, {0, 0, 1}, false, updated);
	assert(updated.material == 0x108);
}

static void animated_scenery_settings()
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	model1 machine(std::move(regions));
	machine.cpu().set_reg(31, 0x500100);
	game::vr::set_lod(machine, true);
	for (bool full : { false, true })
	for (bool rear : { false, true }) {
		game::vr::set_extended_draw_distance(machine, full);
		machine.set_rear_view(rear);
		auto state = std::static_pointer_cast<game::vr::gameplay_state>(machine.game_state());
		for (int i = 0; i < 8; i++) state->nearby_scenery[i] = 1u << (i * 3);
		// The gates also control animation and collisions: they always read the arcade's masks.
		// A gate's read of its record's own cell only notes the result for the renderer.
		machine.cpu().set_reg(25, 0x407900);
		for (uint32_t pc : { 0xffd77au, 0xffd928u, 0xffdabau, 0xffc1b2u, 0xffbf7bu, 0xffb57eu,
			0xffb0ebu, 0xffb769u, 0xffaac4u, 0xffb679u, 0xffd644u, 0xffabe0u, 0xffdc4du, 0xffd0e2u, 0xffcc8cu,
			0xfef9f3u, 0xfefdb2u, 0xfefe08u, 0xfea9d3u, 0xfedd7au, 0xff4198u, 0xff5ce4u,
			0xff5da2u, 0xff62deu, 0xff7295u, 0xff72e7u, 0u }) {
			machine.cpu().pc_ref() = pc;
			const bool wide_mask = pc == 0xffb0eb || pc == 0xffb769 || pc == 0xffaac4 ||
				pc == 0xffb679 || pc == 0xffdc4d || pc == 0xffd0e2;
			const bool narrow_mask = pc == 0xffd77a || pc == 0xffd928 || pc == 0xffdaba ||
				pc == 0xffc1b2 || pc == 0xffbf7b || pc == 0xffd644 || pc == 0xffabe0 || pc == 0xffb57e;
			assert(game::vr::animated_prop_gate(pc - 0xf) == (wide_mask || narrow_mask ? pc : 0u));
			if (wide_mask || narrow_mask)
				assert(game::vr::animated_prop_mask(pc - 0xf) == (wide_mask ? 0x501ac0u : 0x501aa0u));
			for (int cell : { 0, 37, 255 }) {
				machine.write16(0x407934, uint16_t(cell));
				for (uint32_t address = 0x501a9c; address <= 0x501ae0; address += 4) {
					const uint32_t value = (address & 4) ? 0x12345678u : 0x87654321u;
					machine.write32(address, value);
					state->prop_gates.clear();
					assert(machine.read32(address) == value);
					assert(machine.work_ram()[address - 0x500000] == uint8_t(value));
					const uint32_t base = wide_mask ? 0x501ac0 : 0x501aa0;
					if ((wide_mask || narrow_mask) && address == base + cell / 32 * 4) {
						assert(state->prop_gates.size() == 1 && state->prop_gates[0].first == 0x407900);
						assert(state->prop_gates[0].second == bool((value >> (cell % 32)) & 1));
					} else assert(state->prop_gates.empty());
				}
			}
			machine.write8(0x501a35, 0);
			assert(machine.read8(0x501a35) == 0);
		}
		machine.write32(0x5011b0, 1234);
		for (bool pending : { false, true })
		for (uint32_t caller : { 0xffd809u, 0xffd85au, 0xffd9e8u, 0xffda21u, 0xffda67u,
			0xffdb49u, 0xffdb9au, 0xffdbd5u, 0xffb254u, 0xffb81cu, 0xffb859u, 0xffc235u, 0xffc251u,
			0xffab97u, 0xffb72cu, 0xffddd4u, 0xffddebu, 0xffde6eu, 0xffdedcu, 0xffdf42u,
			0xffd19cu, 0xffc0a1u, 0xffb607u, 0xffcec9u, 0xffd5d3u, 0xffd603u, 0xff846fu, 0xffd72bu,
			0xffacb3u, 0xffd72eu, 0u }) {
			machine.write32(0x500100, caller);
			for (uint32_t pc : { 0xff84a2u, 0xff848au, 0xff8571u }) {
				machine.cpu().pc_ref() = pc;
				std::static_pointer_cast<game::vr::gameplay_state>(machine.game_state())->scenery_pending = pending;
				const bool animated = (caller >= 0xffd809 && caller <= 0xffdbd5) ||
					caller == 0xffb254 || caller == 0xffb81c || caller == 0xffb859 || caller == 0xffc235 ||
					caller == 0xffc251 || caller == 0xffab97 || caller == 0xffb72c ||
					caller == 0xffddd4 || caller == 0xffddeb || caller == 0xffde6e ||
					caller == 0xffdedc || caller == 0xffdf42 || caller == 0xffd19c || caller == 0xffc0a1 ||
					caller == 0xffcec9 || caller == 0xffd5d3 || caller == 0xffd603 ||
					caller == 0xffd72b || caller == 0xffacb3 || caller == 0xffb607;
				assert(machine.read32(0x5011b0) ==
					((full || rear) && ((animated && pc != 0xff8571) ||
						(pending && caller == 0xff846f && pc == 0xff84a2)) ? 0x7fffffffu : 1234u));
			}
		}
	}
}

static void car_distance()
{
	model1::regions regions;
	regions.title = game::id{ "vr" };
	regions.maincpu.resize(0x1000000);
	regions.polygons.resize(0x2000);
	// descriptors: A8's one-piece car, AC's body, the shadow and the FF13B9 wheel set (index 3)
	for (const auto &[at, value] : std::array<std::pair<uint32_t, uint32_t>, 15>{ {
		{ 0x7000, 500 }, { 0x7004, 0x40123 }, { 0x7008, 1 },
		{ 0x7010, 501 }, { 0x7014, 0x40124 }, { 0x7018, 1 },
		{ 0x2e06a0, 502 }, { 0x2e06a4, 0x40125 }, { 0x2e06a8, 1 },
		{ 0x7020, 503 }, { 0x7024, 0x40126 }, { 0x7028, 1 },
		{ 0xff13b9 + 3 * 4, 0x7020 }, { 0xff13b9, 0x7000 }, { 0xff13b9 + 4, 0x7000 }
	} })
		for (int b = 0; b < 4; b++) regions.maincpu[at + b] = uint8_t(value >> (b * 8));
	model1 m(std::move(regions));
	const auto callbacks = game::vr::create_gameplay(m);
	m.write32(0x501948, 0x8000);
	m.cpu().set_reg(31, 0x500100);
	m.cpu().set_reg(22, 0);
	m.write32(0x500100, 0xff846f);
	m.write32(0x501320, 0x400d00);
	for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280) {
		m.write32(car, 0x80000000);
		m.write32(car + 0xa8, 0x7000);
		m.write32(car + 0xac, 0x7010);
		m.write16(car + 0xb4, 0x0007);   // (B4 >> 1) & 7: wheel set 3
		m.write16(car + 0x2e, 0x4000);   // the track's roll: 90 degrees
		m.write16(car + 0x50, 0x2000);   // the car's roll: 45 degrees
		m.write16(car + 0x34, 255);
		for (const auto &[offset, value] : std::array<std::pair<int, float>, 4>{ {
			{ 0x1e, 10 }, { 0x22, 20 }, { 0x26, 30 }, { 0x52, 0.5f }
		} })
			m.write32(car + offset, std::bit_cast<uint32_t>(value));
		m.write16(car + 0x4e, 0x2000);
		m.write16(car + 0x6e, 0x2000);
	}
	m.write32(0x400f80, 0); // inactive
	m.write16(0x401200 + 0x34, 0); // already submitted by the arcade
	m.write32(0x501ac0, 1);
	for (bool lod : { false, true })
	for (bool full : { false, true })
	for (bool rear : { false, true })
	for (bool nearby : { false, true })
	for (uint8_t phase : { 0x03, 0x10, 0x14 }) {
		auto state = std::static_pointer_cast<game::vr::gameplay_state>(callbacks.state);
		state->lod = lod;
		state->extended_draw_distance = full;
		m.set_rear_view(rear);
		state->nearby_scenery.fill(0);
		state->nearby_scenery[7] = nearby ? 0x80000000u : 0;
		state->scenery_pending = true;
		m.work_ram()[0x1138] = phase;
		m.cpu().pc_ref() = 0xff8500;
		const auto ram = m.work_ram(), nvram = m.nvram(), rom = m.program_rom();
		uint32_t word = 0;
		const auto objects = callbacks.matrix_objects(word);
		const size_t parts = lod ? 1 : 3;
		assert(objects.size() == ((full || (rear && nearby)) && phase != 0x10 ? 13 * parts : 0));
		const float c45 = std::sqrt(0.5f);
		auto length = [](const std::array<float, 12> &p, int column) {
			return std::sqrt(p[column * 3] * p[column * 3] + p[column * 3 + 1] * p[column * 3 + 1] +
				p[column * 3 + 2] * p[column * 3 + 2]);
		};
		for (size_t i = 0; i < objects.size(); i++) {
			const auto &object = objects[i];
			const uint32_t car = 0x401480 + uint32_t(i / parts) * 0x280;
			assert(object.owner == car && object.transform);
			const auto &pose = *object.transform;
			const auto &body = *objects[i / parts * parts + (lod ? 0 : 1)].transform;
			if (lod || i % 3 == 1) {
				// the one-piece car or AC's body: yawed 90 degrees, then rolled 45
				assert(object.texture == (lod ? 0x40123u : 0x40124u) && object.polygon == (lod ? 500u : 501u));
				assert(object.key == uint64_t(car) << 2);
				assert(std::fabs(pose[0]) < 0.0001f && std::fabs(pose[1] + c45) < 0.0001f);
				assert(std::fabs(pose[4] - c45) < 0.0001f && std::fabs(pose[6] + 1) < 0.0001f);
				assert(pose[9] == 10 && pose[10] == 20.5f && pose[11] == 30);
			} else if (i % 3 == 0) {
				// FEFC3F's shadow: on the track's plane (rolled 90 degrees), x narrowed by the car's roll
				assert(object.texture == 0x40125 && object.polygon == 502 && object.key == ((uint64_t(car) << 2) | 1));
				assert(std::fabs(length(pose, 0) - c45) < 0.0001f);
				assert(std::fabs(length(pose, 1) - 1) < 0.0001f && std::fabs(length(pose, 2) - 1) < 0.0001f);
				assert(std::fabs(pose[4]) < 0.0001f);
				assert(pose[9] == 10 && pose[10] == 20 && pose[11] == 30);
			} else {
				// the wheel set FF13B9 picks from B4, 0.15 down the body's own up axis
				assert(object.texture == 0x40126 && object.polygon == 503 && object.key == ((uint64_t(car) << 2) | 2));
				for (int r = 0; r < 3; r++) {
					assert(pose[r] == body[r] && pose[3 + r] == body[3 + r] && pose[6 + r] == body[6 + r]);
					assert(std::fabs(pose[9 + r] - (body[9 + r] - 0.15f * body[3 + r])) < 0.0001f);
				}
			}
		}
		assert(m.work_ram() == ram && m.nvram() == nvram && m.program_rom() == rom);
	}
	puts("VR car distance: all 16 records, visible/inactive/player exclusion, LOD one-piece and full-detail shadow/body/wheel poses, no simulation writes");
}

struct model1_video_test {
	static void replay_camera_transform()
	{
		model1::regions live_regions;
		live_regions.title = game::id{"vr"};
		model1 live(std::move(live_regions));
		live.m_view->set_lightparam(7, 0.8f, 0.2f, 0.3f, 4);
		model1::simulation_state checkpoint;
		assert(live.save_simulation_state(checkpoint));
		model1::replay_camera camera;
		camera.pose.position[1] = -5;
		camera.pose.position[2] = -10;
		assert(!live.set_replay_camera(camera));
		assert(!live.replay_camera_override());
		for (bool smooth : {false, true}) {
			auto regions = live.copy_regions();
			regions.replay_presentation = true;
			model1 machine(std::move(regions));
			assert(machine.load_simulation_state(checkpoint));
			assert(machine.m_view->lightparams[7].d == 0.8f && machine.m_view->lightparams[7].a == 0.2f);
			const std::array<float, 12> anchor{0, 0, -1, 0, 1, 0, 1, 0, 0, 20, 30, 40};
			machine.m_view->ayyc = std::cos(0.3f);
			machine.m_view->ayys = std::sin(0.3f);
			machine.m_view->vxx = 3;
			machine.m_view->vyy = 4;
			machine.m_view->vzz = 5;
			machine.m_replaying = smooth;
			if (smooth) {
				auto &frame = machine.m_logic[1];
				frame.list.resize(0x8000);
				frame.slots.push_back({});
				frame.slots.back().replay_camera_target = true;
				std::copy(anchor.begin(), anchor.end(), frame.slots.back().mat);
				frame.slots.back().mat[9] += 100; // The selected frame differs from the interpolated picture.
				machine.m_blend_ok = {true};
				machine.m_blend = machine.m_blend_from = machine.m_blend_to = {anchor};
				machine.m_blend_light.resize(1);
			} else {
				machine.m_listctl[1] = 0x1f;
				machine.m_list_replay_camera_target[0] = 0;
				for (int i = 0; i < 12; i++) {
					const uint32_t bits = std::bit_cast<uint32_t>(anchor[i]);
					machine.m_display_list0[2 + i * 2] = uint16_t(bits);
					machine.m_display_list0[3 + i * 2] = uint16_t(bits >> 16);
				}
			}
			machine.set_rear_view(true);
			const auto ram = input_replay::ram_hash(machine);
			const auto inputs = input_replay::capture(machine);
			assert(machine.set_replay_camera(camera));
			machine.update_replay_camera();
			assert(machine.m_replay_camera_active);
			model1::point_t point;
			point.x = 26 * machine.m_view->ayyc - 44 * machine.m_view->ayys;
			point.y = 36;
			point.z = 26 * machine.m_view->ayys + 44 * machine.m_view->ayyc;
			const auto hud = point;
			machine.free_cam_point(&point, true, true);
			assert(std::fabs(point.x - (2 * machine.m_view->ayyc - 12 * machine.m_view->ayys)) < 1e-4f);
			assert(std::fabs(point.y - 11) < 1e-4f);
			assert(std::fabs(point.z - (2 * machine.m_view->ayys + 12 * machine.m_view->ayyc)) < 1e-4f);
			point = hud;
			machine.free_cam_point(&point, false, false);
			assert(point.x == hud.x && point.y == hud.y && point.z == hud.z);
			assert(machine.rear_view());
			assert(input_replay::ram_hash(machine) == ram);
			assert(input_replay::capture(machine).pressed == inputs.pressed);
			assert(machine.set_replay_camera(std::nullopt));
			machine.update_replay_camera();
			assert(!machine.m_replay_camera_active);
		}
		puts("VR replay camera: isolated machines only, smooth/arcade transforms, HUD exclusion and unchanged RAM/inputs");
	}
	static void observe_rear_body(model1 &machine, int &replaced)
	{
		const auto rear_model = machine.m_gameplay.rear_view_model;
		machine.m_gameplay.rear_view_model = [&, rear_model](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
			const uint32_t original = polygon;
			rear_model(owner, texture, polygon, size);
			if (polygon == original) return;
			assert(machine.read32(0x501a28) == 2 && owner == machine.read32(0x501320));
			const uint32_t body = machine.read32(owner + 0x18);
			assert(polygon == machine.read32(body) && texture == machine.read32(body + 4) && size == 0);
			replaced++;
		};
	}
	static void omit_extra_cars(model1 &machine, int &added)
	{
		const auto objects = machine.m_gameplay.matrix_objects;
		machine.m_gameplay.matrix_objects = [objects, &added](uint32_t &word) {
			auto extra = objects(word);
			std::erase_if(extra, [&](const auto &object) {
				const bool car = object.owner >= 0x400d00 && object.owner <= 0x403280;
				added += car;
				return car;
			});
			return extra;
		};
	}
};

static void rom_car_distance(const char *dir, bool native)
{
	for (bool smooth : { false, true })
	for (bool lod : { false, true }) {
		model1 original(load_regions(dir, game::id{ "vr" })), full(load_regions(dir, game::id{ "vr" }));
		for (model1 *m : { &original, &full }) {
			game::vr::set_lod(*m, lod);
			m->set_smooth(smooth);
			m->reset();
		}
		int added = 0;
		// Isolate the renderer-only car additions: both machines retain identical scenery settings.
		model1_video_test::omit_extra_cars(original, added);
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(full.cpu(), "vr");
			assert(rec::build_native(full.program_rom(), map));
			full.run_cpu = [](int n) { rec::run(n); };
		}
		int changed = 0;
		for (int frame = 0; frame < 3600; frame++) {
			original.run_frame();
			full.run_frame();
			if (smooth) {
				original.render_smooth(original.frame_number() - 0.5, false);
				full.render_smooth(full.frame_number() - 0.5, false);
			}
			assert(original.work_ram() == full.work_ram() && original.nvram() == full.nvram());
			for (int r = 0; r <= 32; r++) assert(original.cpu().reg(r) == full.cpu().reg(r));
			assert(original.m_audio_out == full.m_audio_out);
			original.m_audio_out.clear();
			full.m_audio_out.clear();
			changed += !std::equal(original.frame().data(),
				original.frame().data() + size_t(original.frame_w()) * original.frame_h(), full.frame().data());
		}
		assert(added > 100 && changed > 30);
		printf("VR car distance (%s, LOD %s, smooth %s): %d additions, %d changed pictures; identical RAM, CPU and audio\n",
			native ? "native" : "interpreter", lod ? "on" : "off", smooth ? "on" : "off", added, changed);
	}
}

static void rom_lod(const char *dir, bool native)
{
	model1 arcade(load_regions(dir, game::id{ "vr" })), full(load_regions(dir, game::id{ "vr" }));
	arcade.set_smooth(false);
	full.set_smooth(false);
	game::vr::set_lod(arcade, true);
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(full.cpu(), "vr");
		assert(rec::build_native(full.program_rom(), map));
		full.run_cpu = [](int n) { rec::run(n); };
	}
	arcade.reset();
	full.reset();
	const auto rom = full.program_rom();
	auto play = game::make_auto_play(game::id{ "vr" }, "alternate", 12345, false);
	assert(play);
	int more = 0, far = 0, near = 0;
	arcade.on_instruction = [&](uint32_t pc) {
		if (pc == 0xfefbf8 || pc == 0xff0d3e) {
			if (arcade.cpu().reg(11) & 0x80000000) near++;
			else far++;
		}
	};
	if (!native) full.on_instruction = [&](uint32_t pc) {
		if (pc == 0xfefbf8 || pc == 0xff0d3e) assert(full.cpu().reg(11) & 0x80000000);
	};
	for (int f = 1; f <= 4800; f++) {
		const auto inputs = play->frame(f);
		for (size_t c = 0; c < inputs.analog.size(); c++) {
			if (inputs.analog[c] >= 0) {
				assert(arcade.set_analog_input(c, uint8_t(inputs.analog[c])));
				assert(full.set_analog_input(c, uint8_t(inputs.analog[c])));
			}
		}
		for (size_t c = 0; c < inputs.pressed.size(); c++)
			arcade.m_inputs[c] = full.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		arcade.run_frame();
		full.run_frame();
		assert(arcade.work_ram()[0x1138] == full.work_ram()[0x1138]);
		for (uint32_t car = 0x400d00; car <= 0x401e80; car += 0x280)
			for (uint32_t field : { 0x1eu, 0x22u, 0x26u, 0x30u, 0x3cu, 0x44u, 0x191u, 0x1abu })
				assert(arcade.read32(car + field) == full.read32(car + field));
		if (full.frame_quads() > arcade.frame_quads()) more++;
	}
	printf("VR LOD (%s): %d fuller-detail frames, %d near and %d distant arcade selections, unchanged car simulation\n",
		native ? "native" : "interpreter", more, near, far);
	assert(more > 100 && far > 100 && near > 100);
	assert(full.program_rom() == rom);
	game::vr::set_lod(full, true);
	full.on_instruction = {};
	for (int f = 0; f < 120; f++) {
		arcade.run_frame();
		full.run_frame();
		if (f > 10) assert(arcade.frame_quads() == full.frame_quads());
	}
	if (native) assert(rec::fallback_count() == 0);
}

static void rom_rival_pass_through(const char *dir)
{
	model1 machine(load_regions(dir, game::id{"vr"}));
	model1 baseline(load_regions(dir, game::id{"vr"}));
	model1 native(load_regions(dir, game::id{"vr"}));
	for (model1 *target : {&baseline, &machine, &native}) {
		target->set_smooth(false);
		target->set_drawing(false);
		target->reset();
	}
	assert(machine.set_cheats(game::vr::PASS_THROUGH_RIVALS));
	assert(native.set_cheats(game::vr::PASS_THROUGH_RIVALS));
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	rec::attach(native.cpu(), "vr");
	assert(rec::build_native(native.program_rom(), map));
	native.run_cpu = [](int cycles) { rec::run(cycles); };
	const auto player_drive = game::make_auto_play(game::id{"vr"}, "qualifying", 12345, false);
	assert(player_drive);
	struct observations {
		int candidates = 0, overlaps = 0, contacts = 0;
	};
	observations normal, bypassed;
	const auto observe = [](model1 &target, observations &seen, uint32_t pc) {
		if ((pc != 0xfeb5de && pc != 0xfeb800 && pc != 0xfeb8c1) ||
			target.work_ram()[0x1138] != 0x14) return;
		const uint32_t player = target.read32(0x501320);
		const uint32_t rival = target.cpu().reg(22);
		const auto active_car = [&](uint32_t address) {
			return address >= 0x400d00 && address <= 0x403280 &&
				(address - 0x400d00) % 0x280 == 0 &&
				(target.read32(address) & 0x80000000);
		};
		if (target.cpu().reg(19) != player || rival == player ||
			!active_car(player) || !active_car(rival)) return;
		if (pc == 0xfeb5de) {
			seen.candidates++;
			seen.overlaps += (target.cpu().reg(0) & 0x80000000) != 0;
		} else {
			seen.contacts++;
		}
	};
	baseline.on_instruction = [&](uint32_t pc) { observe(baseline, normal, pc); };
	machine.on_instruction = [&](uint32_t pc) { observe(machine, bypassed, pc); };
	int race_frames = 0;
	for (int frame = 1; frame <= 8000; frame++) {
		const auto inputs = player_drive->frame(frame, machine);
		for (size_t c = 0; c < inputs.analog.size(); c++)
			if (inputs.analog[c] >= 0) {
				assert(machine.set_analog_input(c, uint8_t(inputs.analog[c])));
				assert(baseline.set_analog_input(c, uint8_t(inputs.analog[c])));
				assert(native.set_analog_input(c, uint8_t(inputs.analog[c])));
			}
		for (size_t c = 0; c < inputs.pressed.size(); c++)
			machine.m_inputs[c] = baseline.m_inputs[c] = native.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		baseline.run_frame();
		machine.run_frame();
		native.run_frame();
		assert(native.work_ram() == machine.work_ram() && native.nvram() == machine.nvram());
		race_frames += machine.work_ram()[0x1138] == 0x14;
	}
	assert(race_frames > 500 && normal.candidates > 0 && bypassed.candidates > 0);
	assert(normal.overlaps > 0 && normal.contacts > 0);
	assert(bypassed.overlaps == 0 && bypassed.contacts == 0);
	printf("VR rival pass-through: %d player race frames; baseline %d overlaps and %d contacts, cheat %d overlaps and %d contacts\n",
		race_frames, normal.overlaps, normal.contacts, bypassed.overlaps, bypassed.contacts);
}

static void rom_extended_time(const char *dir)
{
	model1 baseline(load_regions(dir, game::vr::ID));
	model1 machine(load_regions(dir, game::vr::ID));
	model1 native(load_regions(dir, game::vr::ID));
	for (model1 *target : {&baseline, &machine, &native}) {
		target->set_smooth(false);
		target->set_drawing(false);
		target->reset();
	}
	assert(machine.set_cheats(game::vr::EXTEND_TIME));
	assert(native.set_cheats(game::vr::EXTEND_TIME));
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	rec::attach(native.cpu(), "vr");
	assert(rec::build_native(native.program_rom(), map));
	native.run_cpu = [](int cycles) { rec::run(cycles); };
	const auto player_drive = game::make_auto_play(game::vr::ID, "qualifying", 12345, false);
	assert(player_drive);
	std::vector<uint32_t> normal, extended;
	const auto observe = [](model1 &target, std::vector<uint32_t> &values, uint32_t pc) {
		if ((pc == 0xfe4022 && target.work_ram()[0x1138] == 0x11) ||
			(pc == 0xfea42e && target.work_ram()[0x1138] == 0x14))
			values.push_back(target.read32(0x50116c));
	};
	baseline.on_instruction = [&](uint32_t pc) { observe(baseline, normal, pc); };
	machine.on_instruction = [&](uint32_t pc) { observe(machine, extended, pc); };
	for (int frame = 1; frame <= 8000; frame++) {
		const auto inputs = player_drive->frame(frame, baseline);
		for (size_t c = 0; c < inputs.analog.size(); c++)
			if (inputs.analog[c] >= 0)
				for (model1 *target : {&baseline, &machine, &native})
					assert(target->set_analog_input(c, uint8_t(inputs.analog[c])));
		for (size_t c = 0; c < inputs.pressed.size(); c++)
			baseline.m_inputs[c] = machine.m_inputs[c] = native.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		baseline.run_frame();
		machine.run_frame();
		native.run_frame();
		assert(native.work_ram() == machine.work_ram() && native.nvram() == machine.nvram());
	}
	assert(normal.size() >= 2 && normal.size() == extended.size());
	for (size_t i = 0; i < normal.size(); i++)
		assert(extended[i] == normal[i] + 960 * (i + 1));
	printf("VR time cheat: initial clock and %zu checkpoints received 30 seconds each; native/interpreter RAM matched\n",
		normal.size() - 1);
}

static void rom_language(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	for (int f = 0; f < 900; f++) machine.run_frame();
	assert(game::vr::language_value(machine) >= 0);
	if (native) assert(rec::fallback_count() == 0);
	const char *shots = getenv("VR_LANGUAGE_SHOTS");
	for (int language : { 1, 0 }) {
		game::vr::set_language(machine, language);
		assert(game::vr::language_value(machine) == language);
		const uint16_t settings = machine.eeprom_words()[13], crc = machine.eeprom_words()[4];
		machine.reset();
		if (native) rec::attach(machine.cpu(), "vr");
		for (int f = 1; f <= (shots ? 3500 : 900); f++) {
			machine.run_frame();
			if (shots && (f == 60 || f == 3150 || f == 3300 || f == 3500)) {
				const auto &image = machine.frame();
				const std::string path = std::string(shots) + "/" +
					(language ? "english" : "japanese") + "-" + std::to_string(f) + ".png";
				if (!write_png(path.c_str(), image.data(), image.width(), image.height())) {
					fprintf(stderr, "VR language: cannot write comparison picture to %s\n", path.c_str());
					std::abort();
				}
			}
		}
		assert(machine.nvram()[0xdc9b] == (language ? 2 : 0));
		assert(machine.eeprom_words()[13] == settings && machine.eeprom_words()[4] == crc);
		printf("VR language (%s): %s survives reset with native country %d and unchanged EEPROM checksum\n",
			native ? "native" : "interpreter", language ? "English" : "Japanese", machine.nvram()[0xdc9b]);
		if (native) {
			if (rec::fallback_count())
				fprintf(stderr, "VR language fallback: %06x (%zu calls)\n", rec::first_fallback_address(), rec::fallback_count());
			assert(rec::fallback_count() == 0);
		}
	}
}

static void rom_draw_distance(const char *dir, bool native)
{
	const game::id vr{ "vr" };
	model1 arcade(load_regions(dir, vr)), extended(load_regions(dir, vr));
	game::vr::set_extended_draw_distance(arcade, false);
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(extended.cpu(), "vr");
		assert(rec::build_native(extended.program_rom(), map));
		extended.run_cpu = [](int n) { rec::run(n); };
	}
	arcade.reset();
	extended.reset();
	auto play = game::make_auto_play(vr, "", 12345, false);
	assert(play);
	int extra_quads_frames = 0, most_extra_at = 0;
	size_t max_extra_quads = 0;
	for (int f = 1; f <= 6000; f++) {
		const auto inputs = play->frame(f);
		for (size_t c = 0; c < inputs.analog.size(); c++) {
			if (inputs.analog[c] >= 0) {
				assert(arcade.set_analog_input(c, uint8_t(inputs.analog[c])));
				assert(extended.set_analog_input(c, uint8_t(inputs.analog[c])));
			}
		}
		for (size_t c = 0; c < inputs.pressed.size(); c++)
			arcade.m_inputs[c] = extended.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		arcade.run_frame();
		extended.run_frame();
		assert(arcade.work_ram() == extended.work_ram());
		assert(arcade.nvram() == extended.nvram());
		for (int r = 0; r <= 32; r++) assert(arcade.cpu().reg(r) == extended.cpu().reg(r));
		if (!memcmp(&extended.work_ram()[0x1b00], &arcade.work_ram()[0x1b00], 48) &&
			extended.frame_quads() > arcade.frame_quads()) {
			extra_quads_frames++;
			const size_t extra = size_t(extended.frame_quads() - arcade.frame_quads());
			if (extra > max_extra_quads) {
				max_extra_quads = extra;
				most_extra_at = f;
				if (const char *shots = getenv("VR_DISTANCE_SHOTS")) {
					const std::string dir(shots);
					const auto &a = arcade.frame(), &b = extended.frame();
					if (!write_png((dir + "/arcade.png").c_str(), a.data(), a.width(), a.height()) ||
						!write_png((dir + "/extended.png").c_str(), b.data(), b.width(), b.height())) {
						fprintf(stderr, "VR draw distance: cannot write comparison pictures to %s\n", shots);
						std::abort();
					}
				}
			}
		}
	}
	assert(extra_quads_frames > 100 && max_extra_quads > 100);
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR extended draw distance fallback: %06x (%zu calls)\n", rec::first_fallback_address(), rec::fallback_count());
		assert(rec::fallback_count() == 0);
	}
	printf("VR extended (%s): unchanged CPU registers and game RAM, %d matching-camera frames with more polygons, up to %zu extra quads at frame %d\n",
		native ? "native" : "interpreter", extra_quads_frames, max_extra_quads, most_extra_at);
}

static void rom_machine_settings(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	for (int f = 0; f < 900; f++) machine.run_frame();
	const auto rom = machine.program_rom();
	constexpr std::array<int, 4> offsets{ 0x22, 0x23, 0x21, 0x20 };
	constexpr std::array<std::array<int, 4>, 4> configurations{ {
		{ 7, 1, 3, 3 }, { 2, 0, 2, 2 }, { 1, 1, 1, 0 }, { 0, 0, 0, 1 }
	} };
	for (const auto &values : configurations) {
		for (size_t i = 0; i < values.size(); i++) {
			const auto setting = game::vr::machine_setting(i);
			const bool changed = game::vr::machine_setting_value(machine, setting) != values[i];
			assert(game::vr::set_machine_setting(machine, setting, values[i]) == changed);
		}
		std::array<uint16_t, 64> saved;
		std::copy_n(machine.eeprom_words(), saved.size(), saved.begin());
		machine.reset();
		if (native) rec::attach(machine.cpu(), "vr");
		for (int f = 0; f < 900; f++) machine.run_frame();
		assert(std::equal(saved.begin(), saved.end(), machine.eeprom_words()));
		for (size_t i = 0; i < values.size(); i++) {
			assert(game::vr::machine_setting_value(machine, game::vr::machine_setting(i)) == values[i]);
			assert(machine.nvram()[0xdc80 + offsets[i]] == values[i]);
		}
		assert(machine.program_rom() == rom);
		if (native) {
			if (rec::fallback_count())
				fprintf(stderr, "VR settings fallback: %06x (%zu calls)\n", rec::first_fallback_address(), rec::fallback_count());
			assert(rec::fallback_count() == 0);
		}
	}
	printf("VR machine settings (%s): arcade reads all four choices after reboot, with unchanged EEPROM and ROM\n",
		native ? "native" : "interpreter");
}

static void rom_monitor(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	machine.set_aspect(4.0f / 3.0f);
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	for (int f = 0; f < 900; f++) machine.run_frame();
	assert(game::vr::set_coin_setting(machine, game::vr::FREE_PLAY));
	const auto rom = machine.program_rom();
	std::array<std::vector<uint32_t>, 2> frames;
	for (int wide : { 0, 1 }) {
		game::vr::set_monitor_type(machine, wide);
		assert(game::vr::monitor_type(machine) == wide);
		machine.reset();
		if (native) rec::attach(machine.cpu(), "vr");
		int racing = 0;
		for (int f = 1; f <= 6000 && racing < 120; f++) {
			machine.m_inputs[0] = uint8_t(~((f >= 3000 && f < 3006) || (f >= 3120 && f < 3126) ? 0x10 : 0));
			machine.m_inputs[1] = 0xff;
			assert(machine.set_analog_input(0, 0x80));
			assert(machine.set_analog_input(1, 0xff));
			machine.run_frame();
			if (machine.work_ram()[0x1138] == 0x14) racing++;
		}
		assert(racing == 120);
		// the arcade's own copy, as its test menu shows it
		assert(machine.nvram()[0xdc8b] == wide);
		assert(machine.frame_w() == 496 && machine.frame_h() == 384);
		frames[wide].assign(machine.frame().data(), machine.frame().data() + size_t(machine.frame_w()) * machine.frame_h());
		if (const char *shots = getenv("VR_MONITOR_SHOTS")) {
			const std::string path = std::string(shots) + "/monitor-" + std::to_string(wide) + ".png";
			assert(write_png(path.c_str(), machine.frame().data(), machine.frame_w(), machine.frame_h()));
		}
	}
	// 16:9 WIDE draws a different (squeezed, wider) 3D picture in the same 496x384
	size_t differ = 0;
	for (size_t i = 0; i < frames[0].size(); i++) differ += frames[0][i] != frames[1][i];
	assert(differ > frames[0].size() / 10);
	assert(machine.program_rom() == rom);
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR monitor fallback: %06x\n", rec::first_fallback_address());
		assert(rec::fallback_count() == 0);
	}
	printf("VR monitor type (%s): arcade reads 4:3 and 16:9 WIDE after reboot and draws them differently (%zu pixels)\n",
		native ? "native" : "interpreter", differ);
}

static void rom_cameras(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	for (int f = 0; f < 900; f++) machine.run_frame();
	assert(game::vr::set_coin_setting(machine, game::vr::FREE_PLAY));
	machine.reset();
	for (int f = 1; f <= 6000 && machine.work_ram()[0x1138] != 0x14; f++) {
		machine.m_inputs[0] = uint8_t(~((f >= 3000 && f < 3006) || (f >= 3120 && f < 3126) ? 0x10 : 0));
		assert(machine.set_analog_input(0, 0x80));
		machine.run_frame();
	}
	assert(machine.work_ram()[0x1138] == 0x14);
	game::vr::camera_cycle cameras;
	auto frame = [&](bool pressed) {
		std::fill(std::begin(machine.m_inputs), std::end(machine.m_inputs), 0xff);
		cameras.update(machine, pressed);
		machine.run_frame();
	};
	for (int f = 0; f < 30; f++) frame(false);
	const int initial = machine.read8(0x501d02);
	constexpr std::array<int, 4> next{ 3, 0, 1, 2 };
	int expected = initial;
	for (int press = 0; press < 8; press++) {
		expected = next[expected];
		for (int f = 0; f < 30; f++) frame(true);
		assert(machine.read8(0x501d02) == expected);
		for (int f = 0; f < 10; f++) frame(false);
		assert(machine.read8(0x501d02) == expected);
	}
	assert(machine.read8(0x501d02) == initial);
	machine.reset();
	for (int f = 0; f < 900; f++) frame(true);
	assert(machine.m_inputs[0] == 0xff && machine.m_inputs[1] == 0xff);
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR camera fallback: %06x\n", rec::first_fallback_address());
		assert(rec::fallback_count() == 0);
	}
	printf("VR cameras (%s): all four views cycle twice, holding does not repeat, reset clears pulses\n",
		native ? "native" : "interpreter");
}

static void rom_rear_camera(const char *dir, bool native, bool smooth, bool arcade)
{
	model1 machine(load_regions(dir, game::id{"vr"}));
	machine.set_drawing(false);
	machine.set_smooth(smooth);
	game::vr::set_extended_draw_distance(machine, !arcade);
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	for (int f = 0; f < 900; f++) machine.run_frame();
	assert(game::vr::set_coin_setting(machine, game::vr::FREE_PLAY));
	machine.reset();
	for (int f = 1; f <= 6000 && machine.work_ram()[0x1138] != 0x14; f++) {
		machine.m_inputs[0] = uint8_t(~((f >= 3000 && f < 3006) || (f >= 3120 && f < 3126) ? 0x10 : 0));
		assert(machine.set_analog_input(0, 0x80));
		machine.run_frame();
	}
	assert(machine.work_ram()[0x1138] == 0x14);
	machine.set_drawing(true);
	int replaced = 0;
	model1_video_test::observe_rear_body(machine, replaced);
	// End the automatic race-start camera so selected cockpit views are actually drawn.
	machine.write8(0x501a35, 1);
	game::vr::camera_cycle cycle;
	auto frame = [&](bool change, bool rear) {
		std::fill(std::begin(machine.m_inputs), std::end(machine.m_inputs), 0xff);
		cycle.update(machine, change);
		machine.set_rear_view(rear);
		assert(machine.set_analog_input(1, 0x30));
		machine.run_frame();
		if (smooth) machine.render_smooth(double(machine.frame_number()) - 0.5, true);
	};
	auto capture = [&](const std::string &name) {
		if (const char *shots = getenv("VR_REAR_SHOTS")) {
			const std::string path = std::string(shots) + "/" + name + ".png";
			assert(write_png(path.c_str(), machine.frame().data(), machine.frame_w(), machine.frame_h()));
		}
	};
	unsigned visited = 0;
	for (int view = 0; view < 4; view++) {
		for (int f = 0; f < 240; f++) frame(view && f < 6, false);
		const int camera = machine.read8(0x501d02);
		assert(camera >= 0 && camera < 4);
		visited |= 1u << camera;
		capture("forward-" + std::to_string(camera));
		const int before_rear = replaced;
		for (int f = 0; f < 40; f++) {
			frame(false, true);
			if (f == 0 && view == 0) capture("rear-press");
		}
		assert(machine.rear_view() && !machine.free_cam());
		assert(machine.read8(0x501d02) == camera);
		assert(machine.m_analog_inputs[1] == 0x30);
		assert((replaced > before_rear) == (machine.read32(0x501a28) == 2));
		capture(std::string(arcade ? "rear-arcade-" : smooth ? "rear-smooth-" : "rear-") + std::to_string(camera));
		const int before_release = replaced;
		for (int f = 0; f < 20; f++) {
			frame(false, false);
			if (f == 0 && view == 0) capture("rear-release");
		}
		assert(!machine.rear_view() && machine.read8(0x501d02) == camera);
		assert(replaced == before_release);
	}
	assert(visited == 15);
	const auto callbacks = game::vr::create_gameplay(machine);
	const uint32_t player = machine.read32(0x501320);
	for (int color = 0; color < 8; color++) {
		const uint32_t livery = 0xfcd195 + color * 32;
		machine.write32(player + 0xa2, machine.read32(livery + 8));
		machine.write32(player + 0x18, machine.read32(livery + 4));
		for (uint32_t mode : {0u, 1u, 2u})
		for (uint32_t owner : {player, player + 0x280})
		for (bool wheel : {false, true}) {
			machine.write32(0x501a28, mode);
			uint32_t polygon = wheel ? 0x128975 : machine.read32(machine.read32(livery + 8));
			uint32_t texture = 0x40000, size = 100;
			const uint32_t original = polygon;
			const auto ram = machine.work_ram(), nvram = machine.nvram();
			callbacks.rear_view_model(owner, texture, polygon, size);
			if (mode == 2 && owner == player && !wheel) {
				const uint32_t body = machine.read32(livery + 4);
				assert(polygon == machine.read32(body) && texture == machine.read32(body + 4) && size == 0);
			} else {
				assert(polygon == original && texture == 0x40000 && size == 100);
			}
			assert(machine.work_ram() == ram && machine.nvram() == nvram);
		}
	}
	if (native) assert(rec::fallback_count() == 0);
	printf("VR rear camera (%s, smooth %s, %s distance): all four selected views held and restored\n",
		native ? "native" : "interpreter", smooth ? "on" : "off", arcade ? "arcade" : "full");
}

static void rom_rear_physics(const char *dir)
{
	const game::id vr{"vr"};
	model1 forward(load_regions(dir, vr)), rear(load_regions(dir, vr));
	game::vr::set_extended_draw_distance(forward, false);
	game::vr::set_extended_draw_distance(rear, false);
	forward.set_drawing(false);
	rear.set_drawing(false);
	forward.reset();
	rear.reset();
	auto play = game::make_auto_play(vr, "", 12345, false);
	assert(play);
	int active = 0;
	for (int f = 1; f <= 4800; f++) {
		const auto inputs = play->frame(f);
		for (size_t c = 0; c < inputs.analog.size(); c++) {
			if (inputs.analog[c] >= 0) {
				assert(forward.set_analog_input(c, uint8_t(inputs.analog[c])));
				assert(rear.set_analog_input(c, uint8_t(inputs.analog[c])));
			}
		}
		for (size_t c = 0; c < inputs.pressed.size(); c++)
			forward.m_inputs[c] = rear.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		const bool reversing = (rear.work_ram()[0x1138] == 0x12 || rear.work_ram()[0x1138] == 0x14) && f % 120 < 60;
		rear.set_rear_view(reversing);
		active += reversing;
		forward.run_frame();
		rear.run_frame();
		assert(forward.work_ram()[0x1138] == rear.work_ram()[0x1138]);
		for (uint32_t car = 0x400d00; car <= 0x401e80; car += 0x280)
			for (uint32_t field : { 0x1eu, 0x22u, 0x26u, 0x30u, 0x3cu, 0x44u, 0x191u, 0x1abu })
				assert(forward.read32(car + field) == rear.read32(car + field));
	}
	assert(active > 100);
	puts("VR rear camera: unchanged car simulation with arcade distance while held and released");
}

static void rom_car_color(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	const auto original_rom = machine.program_rom();
	assert(game::vr::enable_standalone_car_color(machine));
	assert(game::vr::enable_standalone_car_color(machine));
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	for (int f = 0; f < 900; f++) machine.run_frame();
	assert(game::vr::set_coin_setting(machine, game::vr::FREE_PLAY));
	for (int color : { 0, 2, 1, 3, 4, 5, 6, 7 }) {
		game::vr::set_machine_setting(machine, game::vr::machine_setting::car_color, color);
		if (native) {
			assert(rec::fallback_count() == 0);
			rec::attach(machine.cpu(), "vr");
		}
		machine.reset();
		int racing = 0;
		for (int f = 1; f <= 6000 && racing < 120; f++) {
			machine.m_inputs[0] = uint8_t(~((f >= 3000 && f < 3006) || (f >= 3120 && f < 3126) ? 0x10 : 0));
			assert(machine.set_analog_input(0, 0x80));
			assert(machine.set_analog_input(1, 0xff));
			machine.run_frame();
			if (machine.work_ram()[0x1138] != 0x14) continue;
			racing++;
			if (racing < 4) continue;
			const uint32_t player = machine.read32(0x501320);
			assert(machine.read8(player + 4) == 0);
			assert(machine.read32(player + 0x3c) == machine.read32(0xfcd395 + 0x1c));
			const uint32_t table = color ? 0xfcd195 + uint32_t(color) * 32 : 0xfcd395;
			for (const auto &[field, entry] : std::array<std::pair<uint32_t, uint32_t>, 5>{ {
				{ 0x18, 4 }, { 0xac, 0 }, { 0xa2, 8 }, { 0xa8, 12 }, { 0xb0, 16 }
			} })
				if (machine.read32(player + field) != machine.read32(table + entry)) {
					fprintf(stderr, "VR color=%d tick=%d field=%x actual=%x expected=%x mode=%d\n",
						color, racing, field, machine.read32(player + field), machine.read32(table + entry), machine.read8(0x40d826));
					assert(false);
				}
				assert(machine.program_rom() == original_rom);
			if (racing == 120) {
				if (const char *shots = getenv("VR_COLOR_SHOTS")) {
					const std::string path = std::string(shots) + "/color-" + std::to_string(color) + ".png";
					assert(write_png(path.c_str(), machine.frame().data(), machine.frame_w(), machine.frame_h()));
				}
			}
		}
		if (racing != 120) fprintf(stderr, "VR color %d: phase=%02x racing=%d\n", color, machine.work_ram()[0x1138], racing);
		assert(racing == 120);
	}
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR color fallback: %06x\n", rec::first_fallback_address());
		assert(rec::fallback_count() == 0);
	}
	printf("VR car color (%s): all eight race liveries honored, with unchanged ROM, car identity and starting position\n",
		native ? "native" : "interpreter");
}

static void rom_free_play(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	auto boot = [&] {
		if (native && rec::fallback_count()) {
			fprintf(stderr, "VR free-play fallback before reboot: %06x (%zu calls)\n",
				rec::first_fallback_address(), rec::fallback_count());
			assert(rec::fallback_count() == 0);
		}
		machine.reset();
		if (native) rec::attach(machine.cpu(), "vr");
		for (int f = 0; f < 900; f++) machine.run_frame();
	};
	boot();
	const auto rom = machine.program_rom();
	assert(game::vr::coin_setting(machine) == 0);
	const uint16_t start_credit = machine.eeprom_words()[10] & 0xff;
	for (int value = 0; value <= game::vr::FREE_PLAY; value++) {
		game::vr::set_coin_setting(machine, value);
		assert(game::vr::coin_setting(machine) == value);
		assert((machine.eeprom_words()[10] & 0xff) == start_credit);
		assert(!game::vr::set_coin_setting(machine, value));
	}
	// Reproduce the saved-credit launch, then enable native free play without clearing battery RAM.
	assert(game::vr::set_coin_setting(machine, 0));
	for (int f = 0; f < 2100; f++) machine.run_frame();
	machine.m_inputs[0] = uint8_t(~0x01);
	for (int f = 0; f < 6; f++) machine.run_frame();
	machine.m_inputs[0] = 0xff;
	for (int f = 0; f < 30; f++) machine.run_frame();
	machine.m_inputs[0] = uint8_t(~0x01);
	for (int f = 0; f < 6; f++) machine.run_frame();
	machine.m_inputs[0] = 0xff;
	for (int f = 0; f < 30; f++) machine.run_frame();
	assert(machine.read16(0x40e818) > 0);
	boot();
	assert(machine.work_ram()[0x1138] == 0x10);
	const auto battery = machine.nvram();
	assert(game::vr::set_coin_setting(machine, game::vr::FREE_PLAY));
	assert(machine.nvram() == battery);
	boot();
	assert(machine.nvram()[0xdd20] == 1);
	assert(machine.work_ram()[0x1138] != 0x10);
	for (int f = 0; f < 600; f++) {
		machine.run_frame();
		assert(machine.work_ram()[0x1138] != 0x10);
	}
	machine.m_inputs[0] = uint8_t(~0x10);
	for (int f = 0; f < 6; f++) machine.run_frame();
	machine.m_inputs[0] = 0xff;
	for (int f = 0; f < 30; f++) machine.run_frame();
	assert(machine.work_ram()[0x1138] == 0x10);
	assert(game::vr::set_coin_setting(machine, 0));
	boot();
	assert(machine.nvram()[0xdd20] == 0 && game::vr::coin_setting(machine) == 0);
	assert(machine.program_rom() == rom);
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR free-play fallback: %06x (%zu calls)\n", rec::first_fallback_address(), rec::fallback_count());
		assert(rec::fallback_count() == 0);
	}
	printf("VR free play (%s): saved credits do not auto-start, Start selects a course, arcade coinage restored\n",
		native ? "native" : "interpreter");
}

static void rom_qualifying(const char *dir, bool native)
{
	model1 machine(load_regions(dir, game::id{ "vr" }));
	const auto rom = machine.program_rom();
	if (native) {
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(machine.cpu(), "vr");
		assert(rec::build_native(machine.program_rom(), map));
		machine.run_cpu = [](int n) { rec::run(n); };
	}
	machine.reset();
	auto play = game::make_auto_play(game::id{ "vr" }, "qualifying", 12345, true);
	uint32_t record = 0, time = 0, ranking_slot = 0;
	std::optional<game::vr::completed_race_result> race_result;
	for (int f = 1; f <= play->min_frames(); f++) {
		const auto inputs = play->frame(f, machine);
		for (size_t c = 0; c < inputs.analog.size(); c++)
			if (inputs.analog[c] >= 0) assert(machine.set_analog_input(c, uint8_t(inputs.analog[c])));
		for (size_t c = 0; c < inputs.pressed.size(); c++)
			machine.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		machine.run_frame();
		if (auto result = game::vr::completed_race_result_for(machine)) race_result = result;
		const auto bad = play->check(f, machine);
		if (!bad.empty()) fprintf(stderr, "%s\n", bad.c_str());
		assert(bad.empty());
		if (machine.work_ram()[0x1138] == 0x1e && machine.read32(0x501910) == 3) {
			ranking_slot = machine.read32(0x501918);
			record = machine.read32(ranking_slot);
			time = machine.read32(record + 4);
		}
	}
	const auto bad = play->finish();
	if (!bad.empty()) fprintf(stderr, "%s\n", bad.c_str());
	assert(bad.empty());
	assert(record >= 0x400000 && record <= 0x40ffe8 && time > 0);
	assert(race_result && race_result->laps == 5 && race_result->course == 2);
	assert(race_result->best_lap_ticks == 1318 && race_result->total_ticks == time);
	assert(machine.read32(record + 0x14) == 0x004b4453);
	assert(machine.program_rom() == rom);
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR qualifying fallback: %06x (%zu calls)\n", rec::first_fallback_address(), rec::fallback_count());
		assert(rec::fallback_count() == 0);
	}
	const auto battery = machine.nvram();
	const auto difficulty = machine.eeprom_words()[16];
	machine.reset();
	assert(machine.nvram() == battery);
	for (int c = 0; c < 3; c++) {
		machine.m_inputs[c] = 0xff;
		assert(machine.set_analog_input(c, c ? 0x30 : 0x80));
	}
	if (native) rec::attach(machine.cpu(), "vr");
	for (int f = 0; f < 1000; f++) machine.run_frame();
	assert(machine.read32(ranking_slot) == record && machine.eeprom_words()[16] == difficulty);
	assert(machine.read32(record + 4) == time && machine.read32(record + 0x14) == 0x004b4453);
	if (native) {
		if (rec::fallback_count())
			fprintf(stderr, "VR qualifying fallback: %06x (%zu calls)\n", rec::first_fallback_address(), rec::fallback_count());
		assert(rec::fallback_count() == 0);
	}
	printf("VR qualifying (%s): control-only finish, SDK and time %u saved in battery RAM and retained after reboot\n",
		native ? "native" : "interpreter", time);
}

static void rom_grand_prix_result(const char *dir)
{
	model1 machine(load_regions(dir, game::vr::ID));
	machine.set_drawing(false);
	rec::hints map;
	assert(map.read("assets/games/vr/vr_map.txt"));
	rec::attach(machine.cpu(), "vr");
	assert(rec::build_native(machine.program_rom(), map));
	machine.run_cpu = [](int cycles) { rec::run(cycles); };
	machine.reset();
	auto play = game::make_auto_play(game::vr::ID, "qualifying", 12345, false);
	assert(play);
	std::vector<uint32_t> crossings;
	for (int frame = 1; frame <= 100000; ++frame) {
		if (frame == 5001) {
			assert(game::vr::set_machine_setting(machine, game::vr::machine_setting::race_type, 1));
			assert(game::vr::set_link_player(machine, 1));
			machine.enable_link({}, false, true);
			machine.reset();
			rec::attach(machine.cpu(), "vr");
			assert(machine.set_cheats(game::vr::EXTEND_TIME));
		}
		const auto inputs = play->frame(frame, machine);
		for (size_t c = 0; c < inputs.analog.size(); ++c)
			if (inputs.analog[c] >= 0) assert(machine.set_analog_input(c, uint8_t(inputs.analog[c])));
		for (size_t c = 0; c < inputs.pressed.size(); ++c)
			machine.m_inputs[c] = uint8_t(~inputs.pressed[c]);
		machine.run_frame();
		const uint32_t car = machine.read32(0x501320);
		if (machine.read8(0x501138) == 0x14 && car >= 0x400000 && car < 0x40ff00 &&
			machine.read8(car + 0x70) == crossings.size() + 1)
			crossings.push_back(machine.read32(0x501168));
		if (machine.read8(0x501138) == 0x19) {
			assert(crossings.size() == 20);
			uint32_t best = UINT32_MAX;
			for (size_t lap = 0; lap < crossings.size(); ++lap) {
				const uint32_t elapsed = crossings[lap] - (lap ? crossings[lap - 1] : 0);
				assert(machine.read32(0x501b80 + uint32_t(lap) * 4) == elapsed);
				best = std::min(best, elapsed);
			}
			const auto result = game::vr::completed_race_result_for(machine);
			assert(result && result->laps == 20 && result->best_lap_ticks == best &&
				result->total_ticks == machine.read32(0x501168));
			printf("VR Grand Prix: %u laps, best %u, total %u ticks\n",
				result->laps, result->best_lap_ticks, result->total_ticks);
			return;
		}
	}
	assert(false && "Grand Prix script did not finish");
}

int main(int argc, char **argv)
{
	completed_race_results();
	model1::regions regions;
	regions.title = game::id{ "vr" };
	model1 machine(std::move(regions));
	const auto callbacks = game::vr::create_gameplay(machine);
	assert(callbacks.wide_scene);
	assert(!callbacks.wide_scene(0, false));
	assert(!callbacks.wide_scene(0, true));
	assert(!callbacks.wide_scene(0x00502150, false));
	assert(callbacks.wide_scene(1, false));
	assert(callbacks.wide_scene(0x5020f0, false));
	assert(callbacks.extend_backdrops && callbacks.extend_backdrops());
	machine.work_ram()[0x1138] = 0x0e;
	for (uint32_t camera : {0u, 0x502000u, 0x502150u, 0x5022d0u}) {
		assert(!callbacks.wide_scene(camera, false));
		assert(!callbacks.wide_scene(camera, true));
	}
	assert(!callbacks.extend_backdrops());
	machine.work_ram()[0x1138] = 0x10;
	assert(callbacks.extend_backdrops());
	assert(!callbacks.wide_scene(0x502150, false));
	machine.work_ram()[0x1138] = 0x14;
	assert(callbacks.wide_scene(0x502000, false) && callbacks.extend_backdrops());
	language_settings(false);
	language_settings(true);
	machine_settings(false);
	machine_settings(true);
	local_join_screens();
	rival_pass_through();
	extended_time();
	rear_sky_heading();
	rear_camera_pivot();
	replay_standings();
	replay_cockpit_parts();
	observed_race();
	scripted_inputs();
	scenery_lists();
	lod_settings();
	rival_player_models();
	animated_scenery_settings();
	car_distance();
	model1_video_test::replay_camera_transform();
	if (argc > 2 && (std::string(argv[2]) == "--car-distance" || std::string(argv[2]) == "--car-distance-native"))
		rom_car_distance(argv[1], std::string(argv[2]) == "--car-distance-native");
	else if (argc > 2 && std::string(argv[2]) == "--rival-pass-through")
		rom_rival_pass_through(argv[1]);
	else if (argc > 2 && std::string(argv[2]) == "--extend-time")
		rom_extended_time(argv[1]);
	else if (argc > 2 && (std::string(argv[2]) == "--lod" || std::string(argv[2]) == "--lod-native"))
		rom_lod(argv[1], std::string(argv[2]) == "--lod-native");
	else if (argc > 2 && (std::string(argv[2]) == "--language" || std::string(argv[2]) == "--language-native"))
		rom_language(argv[1], std::string(argv[2]) == "--language-native");
	else if (argc > 2 && (std::string(argv[2]) == "--settings" || std::string(argv[2]) == "--settings-native"))
		rom_machine_settings(argv[1], std::string(argv[2]) == "--settings-native");
	else if (argc > 2 && (std::string(argv[2]) == "--free-play" || std::string(argv[2]) == "--free-play-native"))
		rom_free_play(argv[1], std::string(argv[2]) == "--free-play-native");
	else if (argc > 2 && (std::string(argv[2]) == "--car-color" || std::string(argv[2]) == "--car-color-native"))
		rom_car_color(argv[1], std::string(argv[2]) == "--car-color-native");
	else if (argc > 2 && (std::string(argv[2]) == "--cameras" || std::string(argv[2]) == "--cameras-native"))
		rom_cameras(argv[1], std::string(argv[2]) == "--cameras-native");
	else if (argc > 2 && std::string(argv[2]) == "--rear-physics")
		rom_rear_physics(argv[1]);
	else if (argc > 2 && (std::string(argv[2]) == "--rear" || std::string(argv[2]) == "--rear-native" ||
		std::string(argv[2]) == "--rear-smooth" || std::string(argv[2]) == "--rear-smooth-native" ||
		std::string(argv[2]) == "--rear-arcade" || std::string(argv[2]) == "--rear-arcade-smooth-native"))
		rom_rear_camera(argv[1], std::string(argv[2]).find("native") != std::string::npos,
			std::string(argv[2]).find("smooth") != std::string::npos, std::string(argv[2]).find("arcade") != std::string::npos);
	else if (argc > 2 && (std::string(argv[2]) == "--monitor" || std::string(argv[2]) == "--monitor-native"))
		rom_monitor(argv[1], std::string(argv[2]) == "--monitor-native");
	else if (argc > 2 && (std::string(argv[2]) == "--qualifying" || std::string(argv[2]) == "--qualifying-native"))
		rom_qualifying(argv[1], std::string(argv[2]) == "--qualifying-native");
	else if (argc > 2 && std::string(argv[2]) == "--grand-prix-results")
		rom_grand_prix_result(argv[1]);
	else if (argc > 2 && std::string(argv[2]) == "--attract-menu")
		rom_attract_menu(argv[1]);
	else if (argc > 1) rom_draw_distance(argv[1], argc > 2 && std::string(argv[2]) == "--native");
	puts("VR gameplay tests passed");
}
