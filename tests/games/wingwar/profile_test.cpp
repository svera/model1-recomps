#include "../../../src/games/wingwar/controls.h"
#include "../../../src/games/wingwar/gameplay.h"
#include "../../../src/machine/model1.h"
#include <cassert>
#include <cstring>

int main()
{
	using namespace game::wingwar;
	assert(game::find("wingwar") == ID);
	assert(game::get(ID).display_name == "Wing War");
	assert(game::get(ID).romset == "wingwar");
	assert(game::get(ID).cpu_cycles_per_instruction == 8);

	const auto &io = game::get_io_profile(ID);
	assert(io.digital_controls[0] == "Coin 1");
	assert(io.digital_controls[4] == "Start");
	assert(io.digital_controls[5] == "View 1");
	assert(io.digital_controls[6] == "View 2");
	assert(io.digital_controls[7] == "View 3");
	assert(io.digital_controls[8] == "View 4");
	assert(io.digital_controls[12] == "Machine Gun");
	assert(io.digital_controls[13] == "Missile");
	assert(io.digital_controls[14] == "Smoke");
	assert(!io.standin_analog);
	assert(io.analog_neutral[0] == 0x80 && io.analog_neutral[1] == 0x80 && io.analog_neutral[2] == 0x01);
	assert(io.analog_port(0, 0) == 255 && io.analog_port(0, 255) == 0);
	assert(io.analog_port(1, 0) == 0 && io.analog_port(1, 255) == 255);
	assert(io.analog_port(2, 0) == 1 && io.analog_port(2, 255) == 255);
	assert(io.host_axis_defaults[0] == game::host_axis::left_x);
	assert(io.host_axis_defaults[1] == game::host_axis::left_y);
	assert(io.host_axis_defaults[2] == game::host_axis::right_trigger);

	auto pressed = [](int action) {
		uint8_t in[3] = {};
		CONTROLS.press(in, 0, action);
		return std::array<uint8_t, 3>{ in[0], in[1], in[2] };
	};
	auto expect = [&](int action, uint8_t system, uint8_t player) {
		const auto in = pressed(action);
		assert(in[0] == system && in[1] == player && in[2] == 0);
	};
	expect(C_MACHINE_GUN, 0, 0x10);
	expect(C_MISSILE, 0, 0x20);
	expect(C_SMOKE, 0, 0x40);
	expect(C_VIEW, 0, VIEW_CYCLE_INPUT);
	assert(CONTROLS.keys[0][C_VIEW] == SDL_SCANCODE_C && CONTROLS.pad[C_VIEW] == SDL_GAMEPAD_BUTTON_NORTH);
	assert(CONTROLS.keys[0][C_SMOKE] == SDL_SCANCODE_V);
	assert(CONTROLS.start_bits[0] == 0x10);
	assert(CONTROLS.pad_actions.size() == 7);
	{
		// saved Smoke on C (its old settings name) moves to V; another key stays
		player_controls c = player_controls::defaults(0, CONTROLS);
		c.load({ { "p1_key_button_3", "C" } }, 0, CONTROLS);
		assert(c.key[C_SMOKE] == SDL_SCANCODE_V && c.key[C_VIEW] == SDL_SCANCODE_C);
		c = player_controls::defaults(0, CONTROLS);
		c.load({ { "p1_key_button_3", "B" } }, 0, CONTROLS);
		assert(c.key[C_SMOKE] == SDL_SCANCODE_B);
		c = player_controls::defaults(0, CONTROLS);
		c.load({ { "p1_key_smoke", "C" }, { "p1_key_view", "Q" } }, 0, CONTROLS);
		assert(c.key[C_SMOKE] == SDL_SCANCODE_C && c.key[C_VIEW] == SDL_SCANCODE_Q);
	}
	assert(game::get_video(ID).smooth_frames && game::get_video(ID).separate_parts);
	assert(game::get_video(ID).default_fps == 30);
	assert(!game::get_video(ID).stretch_backdrops);
	const auto &video = game::get_video(ID);
	assert(video.centered_scroll_layers == 0x33);
	assert(video.centered_scroll_y0 == 80 && video.centered_scroll_y1 == 304);
	assert(video.records && video.records->camera == 0);
	assert(video.records->records_from == 0x400000 && video.records->records_to == 0x410000);
	assert(video.records->writers.size() == 7);
	assert(video.records->writers[0].indirect && video.records->writers[0].record_offset == -6);
	assert(!gameplay_state{}.lod);
	assert(gameplay_state{}.extended_draw_distance);
	assert(lod_result(false, LOD_RESULT_READ, 0x12345678) == 0x43800000);
	assert(lod_result(true, LOD_RESULT_READ, 0x12345678) == 0x12345678);
	assert(lod_result(false, LOD_RESULT_READ + 1, 0x12345678) == 0x12345678);
	{
		model1::regions regions;
		regions.title = ID;
		regions.polygons.resize(0x303000 * sizeof(float));
		const float harbor_level = -2.0f;
		for (uint32_t polygon : {0x11f5b7u, 0x12346cu, 0xc6e0fu, 0xc6d4du}) {
			for (int offset : {11, 14})
				std::memcpy(regions.polygons.data() + (polygon + offset) * sizeof(float), &harbor_level, sizeof(float));
		}
		for (const auto &[polygon, near, far] : {std::tuple{0x128ff0u, -2.0f, -1.873f},
				std::tuple{0x12e873u, -1.62f, -1.241f}}) {
			std::memcpy(regions.polygons.data() + (polygon + 11) * sizeof(float), &near, sizeof(float));
			std::memcpy(regions.polygons.data() + (polygon + 14) * sizeof(float), &far, sizeof(float));
		}
		for (uint32_t polygon : {0x1043b7u, 0x1082b4u, 0x114ef9u, 0xc7d71u,
				0x143d6cu, 0x1455d8u, 0x153920u}) {
			for (int face = 0; face < 4; face++) {
				const float y = std::array{0.0f, 0.15f, 7.0f, 0.4f}[face];
				for (int offset : {11, 14})
					std::memcpy(regions.polygons.data() + (polygon + face * 10 + offset) * sizeof(float), &y, sizeof(float));
			}
		}
		for (uint32_t polygon : {0xc7453u, 0x19a485u, 0x19c092u}) {
			for (int face = 0; face < 6; face++) {
				const float y = std::array{-0.4f, 0.0f, 0.065f, 7.0f, 0.4f, -2.998f}[face];
				for (int offset : {11, 14})
					std::memcpy(regions.polygons.data() + (polygon + face * 10 + offset) * sizeof(float), &y, sizeof(float));
			}
		}
		for (int face = 0; face < 4; face++) {
			const float y = std::array{0.0f, 0.01f, 0.03f, 7.0f}[face];
			for (int offset : {11, 14})
				std::memcpy(regions.polygons.data() + (0xd05a6 + face * 10 + offset) * sizeof(float), &y, sizeof(float));
		}
		model1 machine(std::move(regions));
		auto object = create_gameplay(machine).object;
		const auto *rom = machine.polygon_data(false);
		const auto *ram = machine.polygon_data(true);
		machine.set_raytrace_reflections(true);
		assert(!object(0, 0x40000, 0xd05a6, 4, rom).surface);
		machine.set_raytrace_reflections(false);
		machine.set_raytrace_shadows(true);
		{
			// Game-over hangar light strips lie just above the floor and must not shadow it.
			const auto hangar = object(0, 0x40000, 0xd05a6, 4, rom);
			assert(hangar.surface);
			for (int face = 0; face < 4; face++) {
				game::surface_effects floor{0x397};
				hangar.surface(face, 0, {0, -1, 0}, true, floor);
				assert(floor.reflection_decal == (face == 1 || face == 2));
				assert(floor.raytrace_occluder);
			}
			game::surface_effects wall{0x362};
			hangar.surface(1, 0, {1, 0, 0}, true, wall);
			assert(!wall.reflection_decal);
			assert(!object(0, 0x40000, 0xd05a6, 4, ram).surface);
		}
		for (uint32_t polygon : {0x43u, 0x10acdu, 0x28affu, 0x4d736u, 0x4d9b5u}) {
			const auto shadow = object(0, 0x40000, polygon, 1, rom);
			assert(shadow.surface);
			game::surface_effects face{0};
			shadow.surface(0, 0, {0, -1, 0}, true, face);
			assert(face.hidden);
			face.hidden = false;
			shadow.surface(0, 0, {0, -1, 0}, false, face);
			assert(!face.hidden);
			assert(!object(0, 0x40000, polygon, 1, ram).surface);
		}
		assert(!object(0, 0x40000, 0x10ace, 1, rom).surface);
		machine.set_raytrace_shadows(false);
		assert(!object(0, 0x40000, 0x10acd, 1, rom).surface);
		machine.set_raytrace_shadows(true);
		machine.set_raytrace_reflections(true);
		machine.write8(0x40f006, 0x0c);
		machine.write8(0x40f007, 3);
		for (uint16_t selection : {0, 1, 2, 3, 4, 5, 6}) {
			machine.write16(0x40c000, selection);
			for (const auto *data : {rom, ram}) {
				assert(!object(0, 0x40000, 0x12346c, 1, data).raytrace);
				assert(!object(0, 0x40000, 0x10acd, 1, data).surface);
			}
			assert(machine.rt_shadows_enabled() && machine.rt_reflections_enabled());
		}
		machine.write8(0x40f007, 8);
		for (const auto *data : {rom, ram}) {
			assert(!object(0, 0x40000, 0x12346c, 1, data).raytrace);
			assert(!object(0, 0x40000, 0x10acd, 1, data).surface);
		}
		assert(machine.rt_shadows_enabled() && machine.rt_reflections_enabled());
		for (uint8_t subphase : {7, 9, 0x0a, 0x0f}) {
			machine.write8(0x40f007, subphase);
			assert(object(0, 0x40000, 0x12346c, 1, rom).raytrace);
			assert(object(0, 0x40000, 0x10acd, 1, rom).surface);
		}
		machine.write8(0x40f006, 2);
		machine.write8(0x40f007, 3);
		assert(object(0, 0x40000, 0x12346c, 1, rom).raytrace);
		machine.write8(0x40f006, 0);
		machine.write8(0x40f007, 0);
		machine.write16(0x40c000, 0);
		machine.set_raytrace_shadows(false);
		machine.set_raytrace_reflections(true);
		const auto river = object(0, 0x46aa4, 0xc7453, 212, rom);
		assert(river.surface);
		game::surface_effects water{0x217};
		river.surface(0, 0, {0, -1, 0}, true, water);
		assert(water.reflection == game::reflection_surface::water);
		game::surface_effects wall{0x217}, land{0x216};
		river.surface(0, 0, {1, 0, 0}, true, wall);
		river.surface(0, 0, {0, -1, 0}, true, land);
		assert(wall.reflection == game::reflection_surface::none && land.reflection == game::reflection_surface::none);
		assert(!object(0, 0x46aa4, 0xc7453, 212, ram).surface);
		for (const auto &[polygon, pen] : {std::pair{0xc7453u, uint16_t{0x217}},
				std::pair{0x170abfu, uint16_t{0x217}}, std::pair{0x1949efu, uint16_t{0x217}},
				std::pair{0x1976d6u, uint16_t{0x217}}, std::pair{0x1cb1eau, uint16_t{6}},
				std::pair{0x1cbaddu, uint16_t{6}}, std::pair{0x300000u, uint16_t{6}},
				std::pair{0x300be1u, uint16_t{6}}, std::pair{0x302dc1u, uint16_t{6}}}) {
			for (bool reflections : {false, true}) {
				machine.set_raytrace_shadows(true);
				machine.set_raytrace_reflections(reflections);
				const auto lake = object(0, 0x40000, polygon, 1, rom);
				assert(lake.surface);
				game::surface_effects water{pen}, bank{0x216}, side{pen}, ceiling{pen};
				lake.surface(0, 0, {0, -1, 0}, true, water);
				lake.surface(0, 0, {0, -1, 0}, true, bank);
				lake.surface(0, 0, {1, 0, 0}, true, side);
				lake.surface(0, 0, {0, 1, 0}, true, ceiling);
				assert((water.reflection == game::reflection_surface::water) == reflections);
				assert(!water.raytrace_occluder && water.raytrace && !water.hidden);
				assert(bank.reflection == game::reflection_surface::none);
				assert(bank.raytrace_occluder);
				assert(side.reflection == game::reflection_surface::none && side.raytrace_occluder);
				assert(ceiling.reflection == game::reflection_surface::none && ceiling.raytrace_occluder);
				assert(!object(0, 0x40000, polygon, 1, ram).surface);
			}
		}
		game::surface_effects outside_cave{6};
		object(0, 0x40000, 0x1cbade, 1, rom).surface(0, 0, {0, -1, 0}, true, outside_cave);
		assert(outside_cave.reflection == game::reflection_surface::none && outside_cave.raytrace_occluder);
		assert(!object(0, 0x40000, 0x300be2, 1, rom).surface);
		for (uint32_t beam : {0xcf417u, 0xcf57cu}) {
			assert(!object(0, 0x40000, beam, 1, rom).raytrace_occluder);
			assert(object(0, 0x40000, beam, 1, ram).raytrace_occluder);
		}
		assert(object(0, 0x40000, 0xcf418, 1, rom).raytrace_occluder);
		game::surface_effects outside_desert{0x217};
		object(0, 0x40000, 0x1d0000, 1, rom).surface(0, 0, {0, -1, 0}, true, outside_desert);
		assert(outside_desert.reflection == game::reflection_surface::none);
		assert(outside_desert.raytrace_occluder);
		machine.set_raytrace_shadows(false);
		for (uint32_t polygon : {0x102b4bu, 0x116e31u}) {
			const auto park = object(0, 0x40000, polygon, 1, rom);
			assert(park.surface);
			for (const std::array<float, 3> normal : {std::array{0.0f, -1.0f, 0.0f},
					std::array{-0.023f, -1.0f, 0.004f}}) {
				game::surface_effects lake{0x167}, grass{0x166};
				park.surface(0, 0, normal, true, lake);
				park.surface(0, 0, normal, true, grass);
				assert(lake.reflection == game::reflection_surface::water);
				assert(grass.reflection == game::reflection_surface::none);
			}
			for (const std::array<float, 3> normal : {std::array{1.0f, 0.0f, 0.0f},
					std::array{0.0f, 1.0f, 0.0f}}) {
				game::surface_effects other{0x167};
				park.surface(0, 0, normal, true, other);
				assert(other.reflection == game::reflection_surface::none);
			}
			assert(!object(0, 0x40000, polygon, 1, ram).surface);
			machine.set_raytrace_reflections(false);
			assert(!object(0, 0x40000, polygon, 1, rom).surface);
			machine.set_raytrace_reflections(true);
		}
		game::surface_effects unrelated_lake{0x167};
		object(0, 0x40000, 0x102b4c, 1, rom).surface(0, 0, {0, -1, 0}, true, unrelated_lake);
		assert(unrelated_lake.reflection == game::reflection_surface::none);
		assert(!object(0, 0x40000, 0x30ce4e, 1, rom).surface);
		for (const auto &candidate : {std::pair{0x1de4c3u, 0x2c4u},
				std::pair{0x1dedf2u, 0x2c4u}, std::pair{0x11f5b7u, 0xd0u}, std::pair{0x12346cu, 0xd0u},
				std::pair{0xc6e0fu, 0xd0u}, std::pair{0xc6d4du, 0xd0u}}) {
			const auto model = object(0, 0x40000, candidate.first, 1, rom);
			assert(model.surface);
			game::surface_effects face{static_cast<uint16_t>(candidate.second)};
			model.surface(0, 0, {0, -1, 0}, true, face);
			assert(face.reflection == game::reflection_surface::water);
		}
		for (uint32_t polygon : {0x11f5b7u, 0x12346cu, 0xc6e0fu, 0xc6d4du}) {
			game::surface_effects water{0xd0};
			object(0, 0x40000, polygon, 1, rom).surface(0, 0, {0, -1, 0}, true, water);
			assert(water.reflection == game::reflection_surface::water && !water.raytrace_occluder);
		}
		game::surface_effects roof{0xd0};
		object(0, 0x40000, 0x12346c, 2, rom).surface(1, 0, {0, -1, 0}, true, roof);
		assert(roof.reflection == game::reflection_surface::none);
		// Shoreline water slopes up from y = -2; under bridges it uses pen 0x257.
		for (const auto &[polygon, pen] : {std::pair{0x128ff0u, 0xd0u}, std::pair{0x12e873u, 0x257u}}) {
			game::surface_effects shore{static_cast<uint16_t>(pen)}, raised{static_cast<uint16_t>(pen)},
				roof_trim{0x150};
			const auto model = object(0, 0x40000, polygon, 2, rom);
			model.surface(0, 0, {0.002f, -1, 0}, true, shore);
			model.surface(1, 0, {0, -1, 0}, true, raised);
			model.surface(0, 0, {0, -1, 0}, true, roof_trim);
			assert(shore.reflection == game::reflection_surface::water && !shore.raytrace_occluder);
			assert(raised.reflection == game::reflection_surface::none);
			assert(roof_trim.reflection == game::reflection_surface::none);
		}
		// The countryside river uses a body pen and a lighter streak pen.
		for (const auto &[polygon, pen] : {std::pair{0x1d9325u, 0x1f2u}, std::pair{0x1db1eeu, 0x1f3u},
				std::pair{0xc7fcdu, 0x1f2u}}) {
			game::surface_effects stream{static_cast<uint16_t>(pen)}, bank{static_cast<uint16_t>(pen)};
			const auto model = object(0, 0x40000, polygon, 1, rom);
			assert(model.surface);
			model.surface(0, 0, {0.109f, -0.934f, 0.34f}, true, stream);
			model.surface(0, 0, {1, 0, 0}, true, bank);
			assert(stream.reflection == game::reflection_surface::water);
			assert(bank.reflection == game::reflection_surface::none);
		}
		assert(!object(0, 0x40000, 0xc7fce, 1, rom).surface);
		game::surface_effects outside_forest{0x2c4};
		const auto outside = object(0, 0x40000, 0x1cffff, 1, rom);
		if (outside.surface) outside.surface(0, 0, {0, -1, 0}, true, outside_forest);
		assert(outside_forest.reflection == game::reflection_surface::none);
		assert(!object(0, 0x5b471, 0xa7, 10, ram).raytrace);
		assert(object(0, 0x5b471, 0xa7, 10, rom).raytrace);
		assert(!object(0, 0x4335b, 0x483e5, 10, rom).raytrace);
		assert(object(0, 0x4335b, 0x483e5, 10, ram).raytrace);
		assert(object(0, 0x4335a, 0x483e5, 10, rom).raytrace);
		assert(object(0, 0x4335b, 0x483e5, 9, rom).raytrace);
		assert(object(0, 0x4346d, 0x4baf5, 87, rom).raytrace);
		assert(!object(0, 0x43364, 0x48450, 650, rom).raytrace);
		assert(!object(0, 0x43461, 0x49dbb, 136, rom).raytrace);
		assert(object(0, 0x43364, 0x48450, 650, ram).raytrace);
		assert(object(0, 0x43364, 0x48450, 649, rom).raytrace);
		for (bool shadows : {false, true}) for (bool reflections : {false, true}) {
			machine.set_raytrace_shadows(shadows);
			machine.set_raytrace_reflections(reflections);
			for (const auto &[polygon, face, pen] : {std::tuple{0xc7453u, 0, 0x216u},
					std::tuple{0xc7453u, 5, 0x11u},
					std::tuple{0x19a485u, 1, 0x216u}, std::tuple{0x19c092u, 2, 0x293u},
					std::tuple{0x19c092u, 2, 0x295u}}) {
				const auto model = object(0, 0x40000, polygon, 6, rom);
				if (!shadows && !reflections) {
					assert(!model.surface);
					continue;
				}
				assert(model.surface);
				game::surface_effects ground{static_cast<uint16_t>(pen)}, raised{static_cast<uint16_t>(pen)},
					wall{static_cast<uint16_t>(pen)}, other{0x297};
				model.surface(face, 0, {0, -1, 0}, true, ground);
				model.surface(3, 0, {0, -1, 0}, true, raised);
				model.surface(face, 0, {1, 0, 0}, true, wall);
				model.surface(face, 0, {0, -1, 0}, true, other);
				const bool river_backdrop = polygon == 0xc7453 && pen == 0x11;
				assert(ground.reflection_decal == !river_backdrop);
				assert(ground.raytrace_occluder == !river_backdrop);
				assert(ground.raytrace && !ground.hidden);
				assert(!raised.reflection_decal && !wall.reflection_decal && !other.reflection_decal);
				assert(raised.raytrace_occluder && wall.raytrace_occluder && other.raytrace_occluder);
				assert(!object(0, 0x40000, polygon, 5, ram).surface);
			}
			for (uint32_t polygon : {0x1043b7u, 0x1082b4u, 0x114ef9u, 0x153920u}) {
				const auto building = object(0, 0x40000, polygon, 3, rom);
				for (uint16_t pen : {0x228, 0x23a}) {
					game::surface_effects window{pen}, roof{pen}, structural{pen}, wall{0x22b};
					if (building.surface) {
						building.surface(0, 0x1020201, {1, 0, 0}, true, window);
						building.surface(2, 0x1020201, {0, -1, 0}, true, roof);
						building.surface(0, 0x1020a01, {1, 0, 0}, true, structural);
						building.surface(0, 0x1020201, {1, 0, 0}, true, wall);
					}
					assert(window.reflection_decal == reflections);
					assert(!roof.reflection_decal && !structural.reflection_decal && !wall.reflection_decal);
					assert(window.raytrace && !window.hidden && wall.raytrace && !wall.hidden);
				}
				assert(!object(0, 0x40000, polygon, 1, ram).surface);
			}
			for (const auto &[pen, face] : {std::pair{uint16_t{0x22c}, 74}, std::pair{uint16_t{0x22f}, 123}}) {
				const auto building = object(0, 0x40000, 0x11b9cf, 130, rom);
				const auto neighbor = object(0, 0x40000, 0x11b9ce, 130, rom);
				game::surface_effects window{pen}, structural{pen}, roof{pen}, other{pen};
				if (building.surface) {
					building.surface(face, 0x1020201, {1, 0, 0}, true, window);
					building.surface(face, 0x1020a01, {1, 0, 0}, true, structural);
					building.surface(face, 0x1020201, {0, 1, 0}, true, roof);
					neighbor.surface(face, 0x1020201, {1, 0, 0}, true, other);
				}
				assert(window.reflection_decal == reflections);
				assert(!structural.reflection_decal && !roof.reflection_decal && !other.reflection_decal);
				assert(window.raytrace && !window.hidden);
				assert(!object(0, 0x40000, 0x11b9cf, 130, ram).surface);
			}
		}
		for (bool shadows : {false, true}) for (bool reflections : {false, true}) {
			machine.set_raytrace_shadows(shadows);
			machine.set_raytrace_reflections(reflections);
			for (uint32_t polygon : {0xc7d71u, 0x143d6cu, 0x1455d8u, 0x153920u}) {
				const auto model = object(0, 0x40000, polygon, 4, rom);
				if (!shadows && !reflections) {
					assert(!model.surface);
					continue;
				}
				assert(model.surface);
				for (int face = 0; face < 4; face++) {
					game::surface_effects ground{0};
					model.surface(face, 0, {0, -1, 0}, true, ground);
					assert(ground.reflection_decal == (face < 2));
					assert(ground.raytrace && !ground.hidden);
				}
				game::surface_effects wall{0};
				model.surface(0, 0, {1, 0, 0}, true, wall);
				assert(!wall.reflection_decal);
				assert(!object(0, 0x40000, polygon, 4, ram).surface);
			}
		}
		machine.set_raytrace_shadows(true);
		machine.set_raytrace_reflections(false);
		const auto city_park = object(0, 0x40000, 0x102b4b, 2, rom);
		assert(city_park.surface);
		game::surface_effects city_ground{0x166}, city_wall{0x166};
		city_park.surface(0, 0, {0, -1, 0}, true, city_ground);
		city_park.surface(0, 0, {1, 0, 0}, true, city_wall);
		assert(city_ground.reflection_decal && !city_wall.reflection_decal);
	}
}
