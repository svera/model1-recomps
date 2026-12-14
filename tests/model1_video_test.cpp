#include "../src/machine/model1.h"
#include "../src/machine/model1_raytrace.h"
#include "../src/machine/parallel.h"
#include "../src/machine/linked_pair.h"
#include "../src/games/vr/gameplay.h"
#include "../src/games/swa/gameplay.h"
#include "../src/games/wingwar/assignments.h"
#include "../src/games/script.h"
#include "../src/host/regions.h"
#include "../src/host/free_cam_path.h"
#include "../src/host/input_replay.h"
#include "../src/rt/native.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <glm/gtc/matrix_inverse.hpp>
#include <zlib.h>

struct model1_video_test
{
	static void wingwar_attract_menu_tiles()
	{
		model1::regions regions;
		regions.title = game::id{"wingwar"};
		model1 m(std::move(regions));
		auto put = [&](int map, int x, int y, uint16_t value) {
			m.tile_write(map * 0x1000 + y * 64 + x, value);
		};
		auto contains = [&](int map, int x, int y) {
			const auto hidden = m.m_gameplay.attract_menu_hidden_tiles();
			return std::find(hidden.begin(), hidden.end(), map * 0x1000 + y * 64 + x) != hidden.end();
		};
		for (int start : {13, 19, 21}) {
			const std::array<uint16_t, 4> prompt = start == 21
				? std::array<uint16_t, 4>{0x85a3, 0x85ba, 0x85bb, 0x85bc}
				: std::array<uint16_t, 4>{0x8514, 0x8515, 0x8516, 0x8517};
			for (int i = 0; i < 4; i++) put(0, start + i, 41, prompt[i]);
			put(0, start, 42, 0x852d);
			assert(contains(0, start, 41) && contains(0, start, 42));
			put(0, start, 41, 0);
			assert(!contains(0, start, 42));
		}
		for (int i = 0; i < 4; i++) put(0, 19 + i, 41, 0x8500 + i);
		put(0, 17, 41, 0x80c4);
		assert(contains(0, 17, 41));
		put(0, 19, 41, 0);
		for (const auto &caption : {std::array<uint16_t, 4>{0x8500, 0x8501, 0x8502, 0x8503},
			std::array<uint16_t, 4>{0x810c, 0x810d, 0x8144, 0x8145}}) {
			for (int i = 0; i < 4; i++) put(0, 22 + i, 44, caption[i]);
			put(0, 37, 45, 0x80d1);
			assert(contains(0, 22, 44) && contains(0, 37, 45));
			put(0, 22, 44, 0);
			assert(!contains(0, 37, 45));
		}
		for (int i = 0; i < 3; i++) {
			put(2, 30 + i, 3, 0xae80);
			put(2, 30 + i, 11, 0xaed6);
		}
		put(2, 52, 8, 0xae80);
		put(2, 53, 8, 0xa780);
		put(0, 51, 41, 0x848a);
		assert(contains(2, 52, 8) && !contains(2, 53, 8) && !contains(0, 51, 41));
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		const auto before = m.m_tiles.layer_revision(5);
		m.set_attract_menu_open(true);
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		const auto hidden = m.m_tiles.layer_revision(5);
		assert(hidden > before && m.tile_word(0x2000 + 8 * 64 + 52) == 0xae80);
		m.set_attract_menu_open(false);
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		assert(m.m_tiles.layer_revision(5) > hidden);
		put(2, 30, 11, 0);
		assert(!contains(2, 52, 8));
		puts("Wing War attract-menu captions: selective tile hiding and restoration passed");
	}

	static void wingwar_attract_menu_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"wingwar"}));
		m.reset();
		m.set_drawing(false);
		for (int f = 0; f < 900; f++) m.run_frame();
		for (bool free_play : {false, true}) {
			if (free_play)
				assert(game::wingwar::set_coin_setting(m, game::wingwar::free_play_coin_setting(game::wingwar::coin_setting(m))));
			m.reset();
			int prompts = 0, credits = 0, views = 0;
			for (int f = 0; f < 6500; f++) {
				m.run_frame();
				if (f % 10 || m.read8(0x40f006) < 2 || m.read8(0x40f006) > 7) continue;
				const auto hidden = m.m_gameplay.attract_menu_hidden_tiles();
				auto contains = [&](int at) {
					return std::find(hidden.begin(), hidden.end(), at) != hidden.end();
				};
				const auto prompt = m.tile_word(41 * 64 + (free_play ? 21 : 19));
				if (prompt == (free_play ? 0x85a3 : 0x8514) || (!free_play && prompt == 0x8500)) {
					assert(contains(41 * 64 + (free_play ? 21 : 19)));
					prompts++;
				}
				const auto credit = m.tile_word(44 * 64 + 22);
				if (credit == (free_play ? 0x810c : 0x8500)) {
					assert(contains(44 * 64 + 22));
					credits++;
				}
				if (m.tile_word(0x2000 + 3 * 64 + 30) == 0xae80 &&
					m.tile_word(0x2000 + 11 * 64 + 30) == 0xaed6) {
					assert(contains(0x2000 + 3 * 64 + 30));
					views++;
				}
				assert(!contains(41 * 64 + 51));
			}
			assert(prompts && credits && views);
		}
		puts("Wing War attract-menu captions: arcade and free-play ROM cycles passed");
	}
	static void ranking_caption_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.reset();
		for (int f = 0; f < 900; f++) m.run_frame();
		game::vr::set_language(m, 1);
		std::set<int> seen;
		int entries = 0;
		for (int course : {1, 2, 3}) {
			game::vr::set_machine_setting(m, game::vr::machine_setting::course_select, course);
			m.reset();
			m.set_attract_menu_open(true);
			for (int f = 1; f <= 1000; f++) {
				m.run_frame();
				const auto first = m.tile_word(4 * 64 + 9);
				int kind = -1;
				if (m.tile_word(4 * 64 + 8) == 0x8303 && first == 0x8302) kind = 0;
				else if (first == 0x830a) kind = 1;
				else if (first == 0x8303) kind = 2;
				if (kind < 0) continue;
				seen.insert(kind);
				const auto hidden = m.m_gameplay.attract_menu_hidden_tiles();
				auto contains = [&](int entry) {
					return std::find(hidden.begin(), hidden.end(), entry) != hidden.end();
				};
				assert(contains(4 * 64 + (kind == 0 ? 8 : 9)));
				assert(contains(4 * 64 + (kind == 0 ? 54 : 52)));
				const int entry = 0x1000 + 12 * 64 + 12;
				if (m.tile_word(entry) & 0x8000) {
					assert(contains(entry));
					entries++;
				}
			}
		}
		assert(seen.size() == 3 && entries > 0);
		puts("VR attract-menu rankings: Beginner, Medium and Expert headings and entries hidden");
	}
	static void viewing_caption_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.reset();
		for (int f = 0; f < 900; f++) m.run_frame();
		for (int language : {0, 1}) {
			game::vr::set_language(m, language);
			m.reset();
			m.set_attract_menu_open(true);
			int observed = 0;
			for (int f = 1; f <= 3300; f++) {
				m.run_frame();
				const int row = language ? 14 : 15, col = language ? 15 : 22;
				if (m.tile_word(row * 64 + col) == 0xa99e) {
					observed++;
					const auto hidden = m.m_gameplay.attract_menu_hidden_tiles();
					auto contains = [&](int entry) {
						return std::find(hidden.begin(), hidden.end(), entry) != hidden.end();
					};
					assert(contains(row * 64 + col));
					assert(contains(2 * 64 + (language ? 9 : 17)));
					assert(contains((language ? 19 : 20) * 64 + (language ? 15 : 22)));
				}
			}
			assert(observed > 300);
		}
		puts("VR attract-menu viewing instructions: both languages and animated labels hidden");
	}
	static void linked_caption_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.set_drawing(false);
		m.reset();
		for (int f = 0; f < 900; f++) m.run_frame();
		game::vr::set_machine_setting(m, game::vr::machine_setting::race_type, 1);
		game::vr::set_link_player(m, 1);
		m.enable_link({}, false, true);
		for (int language : {0, 1}) {
			game::vr::set_language(m, language);
			game::vr::set_coin_setting(m, language ? game::vr::FREE_PLAY : 0);
			m.reset();
			m.set_attract_menu_open(true);
			int observed = 0;
			int heading_hidden = 0;
			for (int f = 1; f <= 3000; f++) {
				m.run_frame();
				const uint16_t heading = language ? 0x9d00 : 0x9a00;
				const int message = 9 * 64 + (language ? 3 : 6);
				const uint16_t message_tile = language ? 0xae80 : 0x9a00;
				if (m.tile_word(message) != message_tile) continue;
				observed++;
				if (m.tile_word(2 * 64 + 15) != heading) heading_hidden++;
				const auto hidden = m.m_gameplay.attract_menu_hidden_tiles();
				auto contains = [&](int entry) {
					return std::find(hidden.begin(), hidden.end(), entry) != hidden.end();
				};
				for (int y = 2; y < 23; ++y)
					for (int x = 3; x < 59; ++x)
						if (m.tile_word(y * 64 + x) & 0x8000) assert(contains(y * 64 + x));
				assert(!contains(2 * 64 + 59) && !contains(23 * 64 + 3) && !contains(45 * 64 + 59));
				assert(m.tile_word(message) == message_tile);
				assert(m.link()->read(3) == 1);
			}
			assert(observed > 100 && heading_hidden > 100);
		}
		puts("VR solo Grand Prix attract captions: both languages, racer count and unchanged tile RAM passed");
	}
	static void road_shadow_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.reset();
		m.set_drawing(false);
		for (int f = 0; f < 900; f++) m.run_frame();
		assert(game::vr::set_machine_setting(m, game::vr::machine_setting::course_select, 3));
		m.reset();
		m.set_raytrace_shadows(true);
		m.set_raytrace_reflections(true);
		auto play = game::make_auto_play(game::id{"vr"}, "", 12345, false);
		assert(play);
		for (int frame = 1; frame <= 3400; frame++) {
			const auto in = play->frame(frame, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.run_frame();
		}
		int checked = 0;
		for (bool reflections : {false, true}) {
			m.set_raytrace_reflections(reflections);
			m.m_view->scale = 1;
			m.m_view->ayyc = 1;
			m.gpu3d_begin(m.m_bitmap);
			m.m_rec_rt = true;
			m.tgp_render(m.m_bitmap, m.m_bitmap.cliprect(), model1::RENDER_BELOW_HUD);
			for (const auto &batch : m.m_rec_batches) {
				std::vector<model1_raytrace::triangle> opaque;
				for (const auto &triangle : batch.rt_triangles)
					if (!triangle.reflection_decal) opaque.push_back(triangle);
				const model1_raytrace::bvh scene(opaque);
				for (size_t i = batch.first; i < batch.first + batch.count; i++) {
					const auto &q = *m.m_rec_quads[i];
					if (q.obj != 0x79adf || q.rt_source == UINT32_MAX || q.rt_source * 2 >= batch.rt_triangles.size() ||
						!batch.rt_triangles[q.rt_source * 2].reflection_decal || !q.rt_shadow) continue;
					std::array<glm::vec3, 4> points;
					std::array<glm::vec2, 4> screen;
					for (int k = 0; k < 4; k++) {
						points[k] = {q.p[k]->x, q.p[k]->y, q.p[k]->z};
						screen[k] = {q.p[k]->fx, q.p[k]->fy};
					}
					glm::vec3 normal = glm::normalize(glm::cross(points[1] - points[0], points[2] - points[0]));
					if (glm::dot(normal, -points[0]) < 0) normal = -normal;
					const float cosine = glm::dot(normal, batch.rt_light);
					if (!(cosine > 1e-4f)) continue;
					const model1_raytrace::receiver original(points, screen, batch.rt_light, q.rt_source);
					const model1_raytrace::receiver corrected(points, screen, batch.rt_light, q.rt_source, {},
						q.rt_shadow_support_bias);
					for (int sample = 1; sample < 20; sample++) {
						const float along = float(sample) / 20;
						const std::array weights{(1 - along) * 0.98f, 0.02f, along * 0.98f};
						glm::vec3 center(0);
						glm::vec2 projected(0);
						for (int k = 0; k < 3; k++) {
							center += weights[k] * points[k];
							projected += weights[k] * points[k].z * screen[k];
						}
						projected /= center.z;
						const glm::vec3 origin = center + normal * std::max(0.002f, glm::length(center) * 1e-4f);
						const auto hit = scene.nearest(origin, batch.rt_light, q.rt_source);
						if (!hit || hit->distance * cosine >= 0.2f) continue;
						const auto &support = batch.rt_triangles[hit->source * 2];
						if (!support.shadow_support) continue;
						const model1_raytrace::bvh support_scene(std::array{support, batch.rt_triangles[hit->source * 2 + 1]});
						if (!original.shadowed(support_scene, projected.x, projected.y)) continue;
						assert(!corrected.shadowed(support_scene, projected.x, projected.y));
						checked++;
					}
				}
			}
			m.m_rec = false;
		}
		assert(checked >= 10);
		printf("Expert road paint: %d intersecting-asphalt shadow probes passed\n", checked);
	}

	static void raytrace_podium_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		const auto callback = m.m_gameplay.object;
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->translation[11] = 50;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		const auto draw = [&](bool collect) {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			m.m_rt_collect = collect;
			float depth = 0;
			m.push_object(0x42c77, 0x120004, 1529, depth);
			return m.m_quadpt - m.m_quaddb.get();
		};
		const auto baseline = draw(false);
		assert(baseline > 0);
		// Points between each painted number/letter and its supporting solid surface.
		const std::array<glm::vec3, 4> probes{{
			{-0.01f, 0.5f, 50 - 11.73f},
			{-0.9f, 0.1f, 50 - 11.73f},
			{0.7f, 0.27f, 50 - 11.73f},
			{-2.4f, 4.1f, 50 - 9.59f}
		}};
		for (const auto [shadows, reflections] : {std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
			m.set_raytrace_shadows(shadows);
			m.set_raytrace_reflections(reflections);
			assert(draw(true) == baseline);
			const model1_raytrace::bvh scene(m.m_rt_triangles);
			for (const auto &origin : probes) {
				assert(!scene.occluded(origin, {0, 0, -1}, UINT32_MAX));
				assert(scene.occluded(origin, {0, 0, 1}, UINT32_MAX));
			}
			m.m_gameplay.object = {};
			assert(draw(true) == baseline);
			const model1_raytrace::bvh unfiltered(m.m_rt_triangles);
			for (const auto &origin : probes)
				assert(unfiltered.occluded(origin, {0, 0, -1}, UINT32_MAX));
			m.m_gameplay.object = callback;
		}
	}

	static void raytrace_vr_pit_shadow_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.reset();
		auto play = game::make_auto_play(game::id{"vr"}, "", 12345, false);
		assert(play);
		const auto callback = m.m_gameplay.object;
		uint32_t texture = 0, size = 0, owner = 0;
		std::array<float, 12> transform{};
		m.m_gameplay.object = [&](uint32_t obj_owner, uint32_t obj_texture, uint32_t poly, uint32_t obj_size, const float *data) {
			if (poly == 0x12a927 && obj_owner == 0x400d00 && m.work_ram()[0x1138] == 0x12 &&
				data == reinterpret_cast<const float *>(m.polygon_rom().data())) {
				std::copy_n(m.m_view->translation, 12, transform.begin());
				owner = obj_owner;
				texture = obj_texture;
				size = obj_size;
			}
			return callback(obj_owner, obj_texture, poly, obj_size, data);
		};
		for (int frame = 1; frame <= 3500 && !size; frame++) {
			const auto in = play->frame(frame, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(frame >= 3150 && frame % 8 == 0);
			m.run_frame();
		}
		assert(size);
		m.m_gameplay.object = callback;
		m.m_view->set_translation_matrix(transform.data());
		auto draw = [&](bool collect, bool shadows, bool reflections) {
			m.set_raytrace_shadows(shadows);
			m.set_raytrace_reflections(reflections);
			m.m_rt_collect = collect;
			m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
			m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			float depth = 0;
			m.push_object(texture, 0x12a927, size, depth, owner);
			return m.m_quadpt - m.m_quadbase;
		};
		const auto baseline = draw(false, false, false);
		assert(baseline > 0);
		assert(draw(true, false, true) == baseline);
		assert(draw(false, true, true) == baseline);
		assert(draw(true, true, false) == 0);
		assert(draw(true, true, true) == 0);
		puts("VR pit-start car shadow: arcade preserved, omitted in the ray-traced world");
	}

	static void spark_lighting_rom(const char *dir, bool backfire)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.reset();
		auto play = game::make_auto_play(game::id{"vr"}, "intermediate", 12345, false);
		assert(play);
		const auto callback = m.m_gameplay.object;
		uint32_t seen_owner = 0;
		std::array<float, 12> transform{};
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t poly, uint32_t size, const float *data) {
			const bool particle = backfire
				? poly >= 0x241664 && poly <= 0x24a313 && (poly - 0x241664) % 0x961 == 0
				: poly >= 0x280019 && poly <= 0x28e097;
			if (particle) {
				// Remember an actual game submission, not a synthetic car pose.
				std::copy_n(m.m_view->translation, 12, transform.begin());
				if (owner >= 0x400d00 && owner <= 0x403280) seen_owner = owner;
			}
			return callback(owner, texture, poly, size, data);
		};
		int seen_frame = 0;
		for (int frame = 1; frame <= 8500 && !seen_owner; frame++) {
			if (backfire) {
				auto in = play->frame(frame, m);
				for (size_t c = 0; c < in.analog.size(); c++)
					if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
				for (size_t c = 0; c < in.pressed.size(); c++) m.m_inputs[c] = uint8_t(~in.pressed[c]);
			}
			m.set_drawing((!backfire || frame >= 4000) && frame % 8 == 0);
			m.run_frame();
			if (seen_owner) seen_frame = frame;
		}
		assert(seen_owner);
		m.m_gameplay.object = callback;
		m.set_raytrace_shadows(true);
		m.set_raytrace_reflections(true);
		m.m_rt_collect = true;
		m.m_view->set_translation_matrix(transform.data());
		int models = 0;
		for (int frame = 0; frame < (backfire ? 16 : 32); frame++) {
			const uint32_t descriptor = backfire ? m.read32(0xfd4329 + frame * 4) : 0x2e4730 + frame * 16;
			const uint32_t polygon = m.read32(descriptor), texture = m.read32(descriptor + 4);
			if (backfire) assert(polygon == 0x24a313 - frame * 0x961);
			m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
			m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			float depth = 0;
			m.push_object(texture, polygon, 5500, depth, seen_owner);
			const auto lights = model1_raytrace::local_lights(m.m_rt_triangles);
			int particles = 0;
			for (const auto &t : m.m_rt_triangles) particles += t.emissive && t.emissive_group != UINT32_MAX;
			if (!backfire && frame == 0) {
				assert(lights.empty() && particles == 0);
			} else {
				assert(lights.size() == 1 && particles > 0);
				assert(lights[0].intensity == (backfire ? 1.0f : 0.125f));
				models++;
			}
		}
		assert(models == (backfire ? 16 : 31));
		const uint32_t descriptor = backfire ? m.read32(0xfd4329) : 0x2e4790;
		const uint32_t polygon = m.read32(descriptor), texture = m.read32(descriptor + 4);
		m.m_rt_triangles.clear();
		for (int car = 0; car < 2; car++) {
			m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
			m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
			auto pose = transform;
			pose[9] += car * 4;
			m.m_view->set_translation_matrix(pose.data());
			float depth = 0;
			m.push_object(texture, polygon, 5500, depth, seen_owner);
		}
		const auto lights = model1_raytrace::local_lights(m.m_rt_triangles);
		assert(lights.size() == 2 && lights[0].source != lights[1].source);
		assert(std::abs(glm::length(lights[0].position - lights[1].position) - 4) < 1e-4f);
		printf("VR %s lighting: %d real particle models produce one light per cloud (game frame %d)\n",
			backfire ? "backfire" : "yellow spark", models, seen_frame);
	}

	static void palm_copy_lighting(const char *dir, bool smooth)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.set_smooth(smooth);
		m.reset();
		auto state = std::static_pointer_cast<game::vr::gameplay_state>(m.game_state());
		const auto matrix = m.m_gameplay.matrix_objects;
		int frame = 0, struck = 0;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			std::vector<game::render_object> copies;
			if (state->scenery_pending && m.cpu().pc() == 0xff8500 && m.read32(m.cpu().reg(31)) == 0xff846f)
				for (const auto &[record, visible] : state->gated_props)
					if (visible && m.read32(record + 0xa) == 0xffdc3e && !(m.read8(record + 0x36) & 2)) {
						auto parts = game::vr::animated_prop_objects(m, record);
						assert(parts.size() == 1 && parts[0].light);
						if (!struck) {
							const uint8_t flags = m.read8(record + 0x36);
							m.write8(record + 0x36, flags | 2);
							const auto fallen = game::vr::animated_prop_objects(m, record);
							m.write8(record + 0x36, flags);
							assert(fallen.size() == 4);
							for (const auto &part : fallen) assert(part.light == parts[0].light);
							struck++;
						}
						for (auto &o : parts) {
							// Exercise changing, non-unit and upward-facing descriptor lights.
							if (smooth && frame >= 16000) {
								if (frame % 3 == 0) o.light = std::array<float, 3>{.2f, .6f, .3f};
								else if (frame % 3 == 1) o.light = std::array<float, 3>{.6f, -.8f, .2f};
								else o.light.reset();
							}
							copies.push_back(std::move(o));
						}
					}
			auto extra = matrix(word);
			for (auto &o : copies) extra.push_back(std::move(o));
			return extra;
		};
		const auto object = m.m_gameplay.object;
		using sample = std::array<std::optional<glm::vec3>, 2>;
		std::map<std::tuple<uint32_t, uint32_t, uint32_t>, sample> lights;
		std::array<int, 2> count{};
		int changed = 0, upward = 0, restored = 0;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			if (owner >= 0x407900 && owner < 0x410000) {
				const uint32_t handler = m.read32(owner + 0xa);
				if (handler == 0xffdc3e || handler == 0xffacf0) {
					if (!smooth) lights[{handler, owner, polygon}][size == 0] = m.m_view->light;
					if (m.m_replaying && m.m_replay_slot >= 0) {
						const auto &slots = m.m_logic[m.m_replay_older ? 0 : 1].slots;
						if (size_t(m.m_replay_slot) >= slots.size()) return object(owner, texture, polygon, size, data);
						const auto &slot = slots[m.m_replay_slot];
						const auto it = std::find_if(slot.extra.begin(), slot.extra.end(), [&](const auto &o) {
							return o.owner == owner && o.polygon == polygon;
						});
						const bool extra = it != slot.extra.end();
						lights[{handler, owner, polygon}][extra] = m.m_view->light;
						if (extra && handler == 0xffdc3e) {
							if (it->light) {
								const auto &l = *it->light;
								assert(glm::length(m.m_view->light - model1::view_t::light_vector(l[0], l[1], l[2])) < 1e-6f);
								if (l[1] > 0) upward++;
							} else if (slot.has_light)
								assert(glm::length(m.m_view->light - glm::vec3(slot.light[0], slot.light[1], slot.light[2])) < 1e-6f);
							const size_t n = size_t(it - slot.extra.begin());
							if (m.m_shade_from && size_t(m.m_replay_slot) < m.m_extra_pair.size() &&
								n < m.m_extra_pair[m.m_replay_slot].size() && m.m_extra_pair[m.m_replay_slot][n] >= 0) {
								const auto &old = (*m.m_extra_from[m.m_replay_slot])[m.m_extra_pair[m.m_replay_slot][n]];
								if (old.light) {
									const auto &v = *old.light;
									const glm::vec3 previous = model1::view_t::light_vector(v[0], v[1], v[2]);
									assert(m.m_shade_light && m.m_shade_light[3] > 0);
									assert(glm::length(previous - glm::vec3(m.m_shade_light[0], m.m_shade_light[1], m.m_shade_light[2])) < 1e-6f);
									if (glm::length(previous - m.m_view->light) > 1e-4f) changed++;
									if (!it->light) restored++;
								}
							}
						}
					}
				}
			}
			return object(owner, texture, polygon, size, data);
		};
		for (frame = 1; frame <= 17400; frame++) {
			const bool sample_frame = frame >= 12000 && frame % 8 == 0;
			if (!smooth) m.set_drawing(sample_frame);
			lights.clear();
			m.run_frame();
			if (!sample_frame) continue;
			if (smooth) m.render_smooth(double(m.frame_number()) - .5);
			for (const auto &[key, pair] : lights) if (pair[0] && pair[1]) {
				const auto [handler, owner, polygon] = key;
				const int type = handler == 0xffdc3e ? 0 : 1;
				if (smooth && frame >= 16000 && type == 0) continue;
				count[type]++;
				assert(glm::length(*pair[0] - *pair[1]) < 1e-4f);
			}
		}
		assert(struck && count[0] > 100 && count[1] > 10);
		printf("VR palms (%s): %d tall and %d short original/copy pairs; %d changing, %d upward and %d restored lights\n",
			smooth ? "smooth" : "arcade", count[0], count[1], changed, upward, restored);
		if (smooth) assert(changed > 10 && upward > 10 && restored > 10);
	}

	static void arrow_copy_lighting(const char *dir, bool smooth)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.set_smooth(smooth);
		m.reset();
		auto play = game::make_auto_play(game::id{"vr"}, "", 12345, false);
		assert(play);
		auto state = std::static_pointer_cast<game::vr::gameplay_state>(m.game_state());
		const auto matrix = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			std::vector<game::render_object> copies;
			if (state->scenery_pending && m.cpu().pc() == 0xff8500 && m.read32(m.cpu().reg(31)) == 0xff846f)
				for (const auto &[record, visible] : state->gated_props)
					if (visible && m.read32(record + 0xa) == 0xffd0d3)
						for (auto &o : game::vr::animated_prop_objects(m, record)) copies.push_back(std::move(o));
			auto extra = matrix(word);
			for (auto &o : copies) extra.push_back(std::move(o));
			return extra;
		};
		const auto object = m.m_gameplay.object;
		std::map<uint32_t, std::array<std::optional<glm::vec3>, 2>> lights;
		int compared = 0, interpolated = 0;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			if (owner >= 0x407900 && owner < 0x410000 && m.read32(owner + 0xa) == 0xffd0d3) {
				bool extra = size == 0;
				if (m.m_replaying && m.m_replay_slot >= 0) {
					const auto &slots = m.m_logic[m.m_replay_older ? 0 : 1].slots;
					if (size_t(m.m_replay_slot) < slots.size()) {
						const auto &slot = slots[m.m_replay_slot];
						const auto it = std::find_if(slot.extra.begin(), slot.extra.end(), [&](const auto &o) {
							return o.owner == owner && o.polygon == polygon;
						});
						extra = it != slot.extra.end();
						if (extra && m.m_shade_from) {
							assert(it->light && m.m_shade_light && m.m_shade_light[3] > 0);
							assert(glm::length(glm::vec3(m.m_shade_light[0], m.m_shade_light[1], m.m_shade_light[2]) -
								m.m_view->light) < 1e-6f);
							interpolated++;
						}
					}
				}
				lights[owner][extra] = m.m_view->light;
			}
			return object(owner, texture, polygon, size, data);
		};
		for (int frame = 1; frame <= 4600; frame++) {
			const auto in = play->frame(frame, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(frame >= 3200 && (smooth || frame % 8 == 0));
			lights.clear();
			m.run_frame();
			if (frame < 3200 || frame % 8) continue;
			if (smooth) m.render_smooth(double(m.frame_number()) - .5);
			for (const auto &[owner, pair] : lights)
				if (pair[0] && pair[1]) {
					assert(glm::length(*pair[0] - glm::vec3(0, 0, 1)) < 1e-6f);
					assert(glm::length(*pair[0] - *pair[1]) < 1e-6f);
					compared++;
				}
		}
		assert(compared > 20);
		if (smooth) assert(interpolated > 10);
		printf("VR arrow boards (%s): %d original/copy lighting pairs, %d interpolated copies\n",
			smooth ? "smooth" : "arcade", compared, interpolated);
	}

	static void banner_copy_lighting(const char *dir, bool smooth)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_smooth(smooth);
		m.reset();
		const auto object = m.m_gameplay.object;
		auto state = std::static_pointer_cast<game::vr::gameplay_state>(m.game_state());
		const auto matrix = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			std::vector<game::render_object> copies;
			// Also draw visible banners from their records, to compare both paths in one list.
			if (state->scenery_pending && m.cpu().pc() == 0xff8500 && m.read32(m.cpu().reg(31)) == 0xff846f)
				for (const auto &[record, visible] : state->gated_props)
					if (visible && m.read32(record + 0xa) == 0xffb0dc)
						for (auto &o : game::vr::animated_prop_objects(m, record)) copies.push_back(std::move(o));
			auto extra = matrix(word);
			for (auto &o : copies) extra.push_back(std::move(o));
			return extra;
		};
		std::map<uint32_t, std::array<std::optional<glm::vec3>, 2>> lights;
		int compared = 0, interpolated = 0, other_copies = 0;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			const bool banner = polygon >= 0x180004 && polygon <= 0x18ac17 &&
				(polygon - 0x180004) % 0x58d == 0;
			if (!smooth && banner) lights[owner][size == 0] = m.m_view->light;
			if (m.m_replaying && m.m_replay_slot >= 0) {
				const auto &slots = m.m_logic[m.m_replay_older ? 0 : 1].slots;
				if (size_t(m.m_replay_slot) < slots.size()) {
					const auto &slot = slots[m.m_replay_slot];
					const auto it = std::find_if(slot.extra.begin(), slot.extra.end(), [&](const auto &o) {
						return o.owner == owner && o.polygon == polygon;
					});
					const bool extra = it != slot.extra.end();
					if (banner) {
						lights[owner][extra] = m.m_view->light;
						if (extra && m.m_shade_from) {
							assert(m.m_shade_light && m.m_shade_light[3] > 0);
							assert(glm::length(glm::vec3(m.m_shade_light[0], m.m_shade_light[1], m.m_shade_light[2]) -
								m.m_view->light) < 1e-6f);
							interpolated++;
						}
					} else if (extra && !it->light && slot.has_light) {
						assert(glm::length(m.m_view->light - glm::vec3(slot.light[0], slot.light[1], slot.light[2])) < 1e-6f);
						other_copies++;
					}
				}
			}
			return object(owner, texture, polygon, size, data);
		};
		for (int frame = 1; frame <= 14650; frame++) {
			const bool sample = (frame >= 12600 && frame <= 12800) || frame >= 14300;
			if (!smooth) m.set_drawing(sample);
			lights.clear();
			m.run_frame();
			if (!sample) continue;
			if (smooth) m.render_smooth(double(m.frame_number()) - .5);
			for (const auto &[owner, pair] : lights)
				if (pair[0] && pair[1]) {
					assert(glm::length(*pair[0] - *pair[1]) < 1e-6f);
					compared++;
				}
		}
		assert(compared > 100);
		if (smooth) assert(interpolated > 10 && other_copies > 100);
		printf("VR banners (%s): %d original/copy lighting pairs, %d interpolated copies, %d other copies unchanged\n",
			smooth ? "smooth" : "arcade", compared, interpolated, other_copies);
	}

	static void object_part_order()
	{
		const game::video_traits video{
			.occlusion_group = [](uint32_t owner) { return uint16_t(owner); }
		};
		model1::regions regions{};
		regions.title = game::id{"vf"};
		model1 m(std::move(regions));
		m.m_video = &video;
		m.m_view->scale = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		const auto face = [&](int index, uint32_t object, uint16_t group, float x, float near, float far) {
			auto &q = m.m_quaddb[index];
			q.obj = object; q.occlusion_group = group; q.z = near;
			for (int k = 0; k < 4; k++) {
				auto &p = m.m_pointdb[index * 4 + k];
				p.x = x; p.y = k < 2 ? -1 : 1;
				p.z = k == 0 || k == 3 ? near : far;
				m.m_view->project_point(&p);
				q.p[k] = &p;
			}
		};
		for (int count : {4, 300}) {
			m.m_quadbase = m.m_quaddb.get();
			m.m_quadpt = m.m_quadbase + count;
			for (int i = 0; i < count; i++) m.m_quaddb[i] = {};
			face(0, 0x13dd8a, 60000, 2, 1, 10);
			face(1, 0x129ad5, 60000, 1, 3, 4);
			m.m_quaddb[2].z = 2;
			for (int i = 3; i < count; i++) m.m_quaddb[i].z = 100;
			face(3, 0x129ad5, 60000, 3, 4, 5);
			m.sort_quads();
			assert(m.m_quadind[count - 4] == &m.m_quaddb[3]);
			assert(m.m_quadind[count - 3] == &m.m_quaddb[0]);
			assert(m.m_quadind[count - 2] == &m.m_quaddb[2]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[1]);
			for (const auto [group, object] : {std::pair{uint16_t(17), 0x129ad5u},
					std::pair{uint16_t(60000), 0x13dd8au}, std::pair{uint16_t(0), 0x129ad5u}}) {
				m.m_quaddb[1].occlusion_group = group; m.m_quaddb[1].obj = object;
				m.sort_quads();
				assert(m.m_quadind[count - 3] == &m.m_quaddb[1]);
				assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
			}
			for (float x : {-1.0f, 2.0f}) {
				face(1, 0x129ad5, 60000, x, 3, 4);
				m.sort_quads();
				assert(m.m_quadind[count - 3] == &m.m_quaddb[1]);
				assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
			}
			face(1, 0x129ad5, 60000, 1, 3, 4);
			m.m_pointdb[5].x = m.m_pointdb[6].x = 3;
			for (int k = 4; k < 8; k++) m.m_view->project_point(&m.m_pointdb[k]);
			m.sort_quads();
			assert(m.m_quadind[count - 3] == &m.m_quaddb[1]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
			face(1, 0x129ad5, 60000, 1, 3, 4);
			m.m_quaddb[1].col = 0x01000000;
			m.sort_quads();
			assert(m.m_quadind[count - 3] == &m.m_quaddb[1]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
			m.m_quaddb[1].col = 0;
			m.m_quaddb[0].foreground = true;
			m.sort_quads();
			assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
			m.m_quaddb[0].foreground = false;
			m.m_video = game::get_definition(game::id{"vf"}).video;
			m.sort_quads();
			assert(m.m_quadind[count - 3] == &m.m_quaddb[1]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
			m.m_video = &video;
			// Preserving the wheel model's own face order conflicts with the body planes.
			face(3, 0x129ad5, 60000, 3, 2, 15);
			m.sort_quads();
			assert(m.m_quadind[count - 4] == &m.m_quaddb[1]);
			assert(m.m_quadind[count - 3] == &m.m_quaddb[2]);
			assert(m.m_quadind[count - 2] == &m.m_quaddb[3]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[0]);
		}
		// A road face ending under a car can sort after it; the car is above the road's plane.
		const auto quad = [&](int index, uint32_t object, uint16_t group, float key, std::array<glm::vec3, 4> points) {
			auto &q = m.m_quaddb[index];
			q = {};
			q.obj = object; q.occlusion_group = group; q.z = key;
			for (int k = 0; k < 4; k++) {
				auto &p = m.m_pointdb[index * 4 + k];
				p.x = points[k].x; p.y = points[k].y; p.z = points[k].z;
				m.m_view->project_point(&p);
				q.p[k] = &p;
			}
		};
		for (int count : {5, 300}) {
			m.m_quadbase = m.m_quaddb.get();
			m.m_quadpt = m.m_quadbase + count;
			for (int i = 0; i < count; i++) { m.m_quaddb[i] = {}; m.m_quaddb[i].z = 100; }
			quad(0, 0x12a822, 5, 8.5f, {glm::vec3{-.5f, .5f, 7.5f}, {.5f, .5f, 7.5f}, {.5f, .99f, 7.5f}, {-.5f, .99f, 7.5f}});
			quad(1, 0x16210, 0, 8, {glm::vec3{-2, 1, 2}, {2, 1, 2}, {2, 1, 8}, {-2, 1, 8}});
			quad(2, 0x16211, 0, 5, {glm::vec3{-1, 0, 5}, {1, 0, 5}, {1, 2, 5}, {-1, 2, 5}});
			// Beneath the road, nearer in order than the car: the road still covers it.
			quad(3, 0x16212, 0, 8.2f, {glm::vec3{-1, 1.5f, 7}, {1, 1.5f, 7}, {1, 1.5f, 7.6f}, {-1, 1.5f, 7.6f}});
			m.sort_quads();
			assert(m.m_quadind[count - 4] == &m.m_quaddb[0]);
			assert(m.m_quadind[count - 3] == &m.m_quaddb[3]);
			assert(m.m_quadind[count - 2] == &m.m_quaddb[1]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[2]);
			quad(3, 0x16212, 0, 9, {glm::vec3{-1, 1.5f, 7}, {1, 1.5f, 7}, {1, 1.5f, 7.6f}, {-1, 1.5f, 7.6f}});
			m.sort_quads();
			assert(m.m_quadind[count - 4] == &m.m_quaddb[3]);
			assert(m.m_quadind[count - 3] == &m.m_quaddb[1]);
			assert(m.m_quadind[count - 2] == &m.m_quaddb[0]);
			assert(m.m_quadind[count - 1] == &m.m_quaddb[2]);
		}
	}

	static void replay_gpu_parts()
	{
		struct fake_gpu : gpu3d {
			int targets = 0, downloads = 0;
			bool fail_target = false;
			const char *name() const override { return "test"; }
			bool make_targets(int, int, int) override { return true; }
			bool draw_target(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				int, int, int, int, int) override {
				++targets;
				return !fail_target;
			}
			bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, double *) override {
				++downloads;
				return true;
			}
		} gpu;
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.replay_presentation = true;
		model1 replay(std::move(regions));
		replay.set_render_scale(2);
		replay.set_smooth(true);
		replay.set_gpu3d(&gpu);
		replay.set_gpu3d_on(true);
		replay.set_gpu3d_target(true);
		replay.m_gpu3d_verify = 0;
		replay.m_frame = 1;
		replay.m_listctl[1] = 0x1f;
		replay.m_display_list0[0] = 0xf;
		replay.m_gameplay.replay_overlay = [] {
			return std::vector<game::replay_tiles>{{7, 9, 1, 1, {0x8046}}};
		};
		const auto hash = input_replay::ram_hash(replay);
		model1::gpu_parts parts;
		assert(replay.render_parts(0, parts, false) == 1);
		assert(parts.img[model1::TEX_TOP].px);
		assert(std::any_of(parts.ops.begin(), parts.ops.end(), [](const auto &op) {
			return op.tex == model1::TEX_TOP;
		}));
		assert(input_replay::ram_hash(replay) == hash);

		auto submit = [&] {
			parts.d3_target = -1;
			replay.m_parts = &parts;
			replay.gpu3d_begin(replay.m_bitmap);
			replay.m_rec_polys.emplace_back();
			replay.gpu3d_end(replay.m_bitmap);
			replay.m_parts = nullptr;
		};
		submit();
		assert(gpu.targets == 1 && gpu.downloads == 0 && parts.d3_target >= 0);
		gpu.fail_target = true;
		submit();
		assert(gpu.targets == 2 && gpu.downloads == 1 && parts.d3_target < 0);
		assert(!replay.gpu3d_target() && input_replay::ram_hash(replay) == hash);
	}

	static void triple_display_overlay_layout()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.replay_presentation = true;
		model1 m(std::move(regions));
		m.set_aspect(32.0f / 9);
		assert(m.screen_edge_offset(32, 80) == -m.m_ext);
		assert(m.screen_edge_offset(352, 448) == m.m_ext);
		m.set_aspect(48.0f / 9);
		const int center_ext = int(std::lround((model1::SCREEN_W * (16.0f / 9) / (4.0f / 3) -
			model1::SCREEN_W) / 2));
		for (bool wide : {false, true})
			for (uint8_t phase : {0x10, 0x14}) {
				m.m_wide_frame = wide;
				m.write8(0x501138, phase);
				assert(m.screen_edge_offset(32, 80) == -center_ext);
				assert(m.screen_edge_offset(352, 448) == center_ext);
			}
		m.set_aspect(64.0f / 9);
		assert(m.screen_edge_offset(32, 80) == -m.m_ext);
		m.m_layer_cache[1].frame = 42;
		assert(m.set_hud_safe_aspect(32.0f / 9));
		const int stacked_ext = int(std::lround((model1::SCREEN_W * (32.0f / 9) / (4.0f / 3) -
			model1::SCREEN_W) / 2));
		assert(m.m_layer_cache[1].frame == ~0ull);
		assert(m.screen_edge_offset(32, 80) == -stacked_ext);
		m.m_wide_frame = true;
		m.write8(0x501138, 0x14);
		assert(m.hud_view_offset(405, 59, true) == stacked_ext);
		assert(!m.set_hud_safe_aspect(32.0f / 9));
		assert(m.set_hud_safe_aspect(0));
		assert(m.screen_edge_offset(32, 80) == -m.m_ext);
	}

	static void replay_overlay_layout()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.replay_presentation = true;
		model1 replay(std::move(regions));
		replay.m_gameplay.replay_overlay = [] {
			return std::vector<game::replay_tiles>{
				{7, 9, 4, 1, {0x8046, 0x8052, 0x804f, 0x804d}},
				{4, 11, 13, 2, std::vector<uint16_t>(26, 0x8048)},
				{44, 31, 12, 3, std::vector<uint16_t>(36, 0x8039)}
			};
		};
		bitmap_rgb32 overlay;
		uint64_t key = 0, gen = 0;
		for (float aspect : {4.0f / 3, 16.0f / 9, 21.0f / 9, 32.0f / 9, 48.0f / 9, 64.0f / 9}) {
			replay.set_aspect(aspect);
			replay.m_wide_frame = true;
			replay.write8(0x501138, 0x14);
			assert(replay.replay_overlay_image(overlay, key, gen));
			const auto pinned_key = key, pinned_gen = gen;
			for (bool wide : {false, true})
				for (uint8_t phase : {0x10, 0x13, 0x14, 0x18, 0x1c}) {
					replay.m_wide_frame = wide;
					replay.write8(0x501138, phase);
					const auto hash = input_replay::ram_hash(replay);
					assert(replay.replay_overlay_image(overlay, key, gen));
					assert(key == pinned_key && gen == pinned_gen);
					assert(input_replay::ram_hash(replay) == hash);
				}
		}
		puts("Replay overlay: caption and car-panel layout independent of recorded HUD phase, immutable RAM");
	}

	static void replay_camera_world_rotation()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.replay_presentation = true;
		model1 replay(std::move(regions));
		replay.set_drawing(false);
		const auto values = [](const glm::mat3 &rotation) {
			std::array<float, 12> result{};
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r) result[c * 3 + r] = rotation[c][r];
			return result;
		};
		const auto rotation = [](float yaw, float pitch) {
			return glm::mat3_cast(glm::angleAxis(yaw, glm::vec3(0, 1, 0)) *
				glm::angleAxis(pitch, glm::vec3(1, 0, 0)));
		};
		const std::array cameras{rotation(0.3f, 0.1f), rotation(0.35f, 0.12f)};
		const std::array bodies{rotation(0.8f, 0.15f), rotation(1.2f, 0.2f)};
		const std::array eyes{rotation(-0.2f, 0.4f), rotation(-0.25f, 0.41f)};
		const glm::vec3 sun = glm::normalize(glm::vec3(0.2f, -1, 0.3f));
		replay.m_view->ayyc = std::cos(0.23f);
		replay.m_view->ayys = std::sin(0.23f);
		const glm::mat3 viewport(replay.m_view->ayyc, 0, replay.m_view->ayys,
			0, 1, 0, -replay.m_view->ayys, 0, replay.m_view->ayyc);
		const std::array bridge{
			model1_raytrace::triangle{{-0.5f, 2, -0.8f}, {-0.3f, 2, -0.8f}, {-0.5f, 2, -0.4f}, 1},
			model1_raytrace::triangle{{-0.3f, 2, -0.8f}, {-0.3f, 2, -0.4f}, {-0.5f, 2, -0.4f}, 1}
		};
		const model1_raytrace::bvh bridge_scene(bridge);
		for (int i = 0; i < 2; ++i) {
			auto &frame = replay.m_logic[i];
			frame.frame = i * 2;
			frame.has_camera = true;
			frame.camera = values(cameras[i]);
			model1::slot car;
			car.owner = 0x400d00;
			car.polys = {10};
			car.camera_follow = true;
			const auto pose = values(cameras[i] * bodies[i]);
			std::copy(pose.begin(), pose.end(), car.mat);
			frame.slots = {car};
			game::replay_camera_rig rig{car.owner, {}};
			rig.views[5] = values(eyes[i] * bodies[i]);
			rig.eye_turns.emplace();
			const auto eye = values(eyes[i]);
			std::copy_n(eye.begin(), 9, (*rig.eye_turns)[5].begin());
			frame.replay_camera_rigs = {rig};
		}
		std::shared_ptr<const model1::render_scene> scene;
		size_t bytes = 0;
		assert(replay.capture_render_scene(scene, bytes).empty());
		assert(replay.load_render_scene(*scene).empty());
		assert(replay.m_logic[0].replay_camera_rigs.front().eye_turns);
		replay.m_gameplay.replay_camera_anchor_model = [](uint32_t owner, uint32_t polygon) {
			return owner == 0x400d00 && polygon == 10;
		};
		model1::replay_camera camera;
		camera.owner = 0x400d00;
		camera.native_view = true;
		camera.view = 5;
		assert(replay.set_replay_camera(camera));
		const auto hash = input_replay::ram_hash(replay);
		const auto pc = replay.cpu().pc();
		replay.m_replaying = true;
		for (float fraction : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
			replay.m_alpha = fraction;
			replay.blend_slots(replay.m_logic[0], replay.m_logic[1], fraction);
			replay.update_replay_camera();
			const glm::vec3 recorded_light = cameras[1] * sun;
			replay.m_view->set_light_direction(recorded_light.x, recorded_light.y, recorded_light.z);
			assert(replay.replay_camera_available());
			const auto &m = replay.m_replay_camera_matrix;
			// Replay-camera storage is row-major; display-list matrices are column-major.
			const glm::mat3 turn(m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]);
			const auto interpolate = [&](const auto &pair) {
				return glm::mat3_cast(glm::normalize(glm::slerp(
					glm::normalize(glm::quat_cast(pair[0])), glm::normalize(glm::quat_cast(pair[1])), fraction)));
			};
			const glm::mat3 actual = turn * interpolate(cameras);
			const glm::mat3 expected = interpolate(eyes);
			const glm::mat3 metric = glm::transpose(actual) * actual;
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r) {
					assert(std::fabs(actual[c][r] - expected[c][r]) < 2e-5f);
					assert(std::fabs(metric[c][r] - (c == r ? 1.0f : 0.0f)) < 2e-5f);
				}
			const glm::vec3 shadow_ray = replay.rt_light(replay.m_view.get());
			assert(glm::length(shadow_ray - viewport * expected * -sun) < 2e-5f);
			const glm::vec3 world_ray = glm::transpose(viewport * expected) * shadow_ray;
			const auto hit = bridge_scene.nearest({0, 0, 0}, world_ray, UINT32_MAX);
			assert(hit && std::fabs(hit->distance - 2 / -sun.y) < 2e-5f);
			replay.m_rec_rt = true;
			replay.record_quads(replay.m_view.get(), 0);
			const auto &gpu_light = replay.m_rec_rt_batches.back().light;
			assert(glm::length(glm::vec3(gpu_light[0], gpu_light[1], gpu_light[2]) - shadow_ray) < 2e-5f);
			assert(replay.m_rec_batches.back().rt_light == shadow_ray);
			assert(input_replay::ram_hash(replay) == hash && replay.cpu().pc() == pc);
		}
		replay.m_logic_prev = replay.m_logic[0];
		replay.m_logic_prev.frame = -2;
		const glm::mat3 previous_camera = rotation(0.25f, 0.08f);
		replay.m_logic_prev.camera = values(previous_camera);
		const auto previous_pose = values(previous_camera * bodies[0]);
		std::copy(previous_pose.begin(), previous_pose.end(), replay.m_logic_prev.slots.front().mat);
		replay.m_replay_older = replay.m_replay_extra = true;
		replay.blend_slots(replay.m_logic_prev, replay.m_logic[0], 1.25);
		assert(replay.m_replay_world_turn);
		replay.update_replay_camera();
		const auto &m = replay.m_replay_camera_matrix;
		const glm::mat3 turn(m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]);
		const auto &w = *replay.m_replay_world_turn;
		const glm::mat3 carried(w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8]);
		const glm::vec3 older_light = cameras[0] * sun;
		replay.m_view->set_light_direction(older_light.x, older_light.y, older_light.z);
		assert(glm::length(replay.rt_light(replay.m_view.get()) -
			glm::normalize(viewport * turn * carried * -sun)) < 2e-5f);
		replay.m_replay_extra = false;
		assert(glm::length(replay.rt_light(replay.m_view.get()) -
			glm::normalize(viewport * turn * cameras[0] * -sun)) < 2e-5f);
		assert(input_replay::ram_hash(replay) == hash && replay.cpu().pc() == pc);
		replay.m_replay_older = false;
		replay.blend_slots(replay.m_logic_prev, replay.m_logic[0], 1);
		assert(!replay.m_replay_world_turn);
		replay.m_replaying = false;
		printf("Replay camera world rotation: rigid scenery and stable bridge shadow rays, immutable RAM\n");
	}

	static void replay_scene_caches()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 source(std::move(regions));
		source.set_drawing(false);
		std::shared_ptr<const model1::render_scene> first;
		size_t bytes = 0;
		assert(source.capture_render_scene(first, bytes).empty());
		source.m_pens[0x1000] = 0x234567;
		auto other_palette = first;
		assert(source.capture_render_scene(other_palette, bytes).empty());
		source.m_pens[0x1000] = 0;
		source.m_pens[0] = 0x123456;
		auto palette = first;
		assert(source.capture_render_scene(palette, bytes).empty());
		source.m_tiles.char_w(0, 0x1234, 0xffff);
		source.m_tiles.tile_w(0, 1, 0xffff);
		source.m_tiles.tile_w(0x3000, 1, 0xffff);
		auto changed = first;
		assert(source.capture_render_scene(changed, bytes).empty());

		model1::regions replay_regions{};
		replay_regions.title = game::id{"vr"};
		replay_regions.replay_presentation = true;
		model1 replay(std::move(replay_regions));
		replay.set_drawing(false);
		replay.m_replay_camera_active = true;
		replay.m_skies.emplace_back();
		auto &sky = replay.m_skies.back();
		sky.name = "cache-test";
		sky.rows = 1;
		sky.entries.resize(256);
		sky.lines.push_back(0);
		sky.codes.push_back(0);
		bool warmed = false;
		auto update = [&](const auto &scene) {
			replay.m_l4_frame = replay.frame_number();
			assert(replay.load_render_scene(*scene).empty());
			assert(replay.m_l4_frame == ~0ull);
			if (warmed) assert(!replay.m_tiles.all_to_decode());
			replay.m_tiles.update(replay.m_pens);
			assert(replay.prepare_sky(sky) && replay.sky_ready(sky));
			replay.cached_layer(6, segas24_tile::DRAW_OPAQUE);
			warmed = true;
		};
		update(first);
		const auto first_layer_gen = replay.m_layer_cache[6].gen;
		const auto first_sig = sky.pen_sig;
		const auto first_gen = replay.m_sky_gen;
		const auto first_char_gen = replay.m_tiles.char_gen;
		const auto first_revision = replay.m_tiles.layer_revision(0);
		assert(!replay.m_tiles.all_to_decode());
		update(first);
		assert(!replay.m_tiles.all_to_decode());
		assert(replay.m_tiles.char_gen == first_char_gen);
		assert(replay.m_tiles.layer_revision(0) == first_revision);
		assert(sky.pen_sig == first_sig && replay.m_sky_gen == first_gen);
		assert(replay.m_layer_cache[6].gen == first_layer_gen);
		update(other_palette);
		assert(replay.m_layer_cache[6].gen == first_layer_gen);
		update(palette);
		assert(replay.m_layer_cache[6].gen > first_layer_gen);
		assert(sky.pen_sig != first_sig && replay.m_sky_gen > first_gen);
		assert(replay.m_tiles.char_gen == first_char_gen);
		const auto palette_sig = sky.pen_sig;
		const auto palette_gen = replay.m_sky_gen;
		const auto palette_layer_gen = replay.m_layer_cache[6].gen;
		update(changed);
		assert(replay.m_layer_cache[6].gen > palette_layer_gen);
		assert(!replay.m_tiles.all_to_decode());
		assert(replay.m_tiles.char_r(0) == 0x1234 && replay.m_tiles.tile_r(0) == 1);
		assert(replay.m_tiles.char_gen > first_char_gen);
		assert(replay.m_tiles.layer_revision(0) > first_revision);
		assert(sky.pen_sig != palette_sig && replay.m_sky_gen > palette_gen);
		const auto changed_gen = replay.m_sky_gen;
		update(first);
		assert(replay.m_tiles.char_r(0) == 0 && replay.m_tiles.tile_r(0) == 0);
		assert(sky.pen_sig == first_sig && replay.m_sky_gen > changed_gen);
		const auto tile_cache = replay.m_gameplay.tile_cache;
		replay.m_gameplay.tile_cache = [](int, bool) { return game::tile_cache_policy::frame; };
		const auto before_frame_policy = replay.m_layer_cache[6].gen;
		update(first);
		assert(replay.m_layer_cache[6].gen > before_frame_policy);
		replay.m_gameplay.tile_cache = tile_cache;
		source.m_tile_slides[6].emplace_back();
		auto sliding = first;
		assert(source.capture_render_scene(sliding, bytes).empty());
		update(sliding);
		const auto sliding_gen = replay.m_layer_cache[6].gen;
		update(sliding);
		assert(replay.m_layer_cache[6].gen > sliding_gen);
		const auto restored_gen = replay.m_sky_gen;
		replay.set_sky_filter(true);
		assert(replay.sky_ready(sky) && replay.m_sky_gen > restored_gen);
		const auto filtered_gen = replay.m_sky_gen;
		assert(replay.load_sky("cache-test", std::vector<uint32_t>(2048 * 8, 0), 2048, 8));
		update(first);
		assert(!sky.original && replay.m_sky_gen > filtered_gen);
		const auto replacement_gen = replay.m_sky_gen;
		update(changed);
		assert(replay.m_sky_gen == replacement_gen);
		replay.set_sky_filter(false);
		replay.m_replay_camera_active = false;
		replay.m_stopped = false;
		assert(!replay.sky_ready(sky) && replay.m_sky_job.valid());
		assert(replay.load_sky("cache-test", std::vector<uint32_t>(2048 * 8, 1), 2048, 8));
		assert(!replay.m_sky_job.valid());
		replay.m_replay_camera_active = true;
		update(first);
		assert(replay.m_sky_gen > replacement_gen);
		const auto before_aspect = replay.m_layer_cache[6].gen;
		replay.set_aspect(16.0f / 9);
		update(first);
		assert(replay.m_layer_cache[6].gen > before_aspect);
	}

	static void replay_scenes()
	{
		{
			std::vector<std::shared_ptr<const model1::render_scene>> scenes;
			size_t total_bytes = 0;
			{
				model1::regions regions{};
				regions.title = game::id{"vr"};
				model1 source(std::move(regions));
				source.set_drawing(false);
				std::shared_ptr<const model1::render_scene> current;
				size_t allocated = 0;
				assert(source.capture_render_scene(current, allocated).empty());
				for (uint16_t i = 1; i <= 160; ++i) {
					++source.m_frame;
					source.m_display_list0_ram[10] = i;
					assert(source.capture_render_scene(current, allocated).empty());
					total_bytes += allocated;
					scenes.push_back(current);
				}
			}
			assert(total_bytes < 200 * 1024);
			const auto first = scenes.front(), middle = scenes[79], last = scenes.back();
			scenes.clear();
			model1::regions regions{};
			regions.title = game::id{"vr"};
			regions.replay_presentation = true;
			model1 replay(std::move(regions));
			replay.set_drawing(false);
			for (const auto &[scene, frame] : {
				std::pair{last, 160u}, std::pair{first, 1u}, std::pair{middle, 80u}, std::pair{last, 160u}}) {
				assert(replay.load_render_scene(*scene).empty());
				assert(replay.frame_number() == frame && replay.m_display_list0_ram[10] == frame);
			}
			auto next = last;
			size_t allocated = 0;
			replay.m_display_list0_ram[10] = 999;
			assert(replay.capture_render_scene(next, allocated).empty());
			assert(replay.load_render_scene(*first).empty() && replay.m_display_list0_ram[10] == 1);
			assert(replay.load_render_scene(*next).empty() && replay.m_display_list0_ram[10] == 999);
		}
		{
			model1::regions regions{};
			regions.title = game::id{"vr"};
			model1 source(std::move(regions));
			source.set_drawing(false);
			constexpr size_t poly_words = 4096 / sizeof(uint32_t);
			constexpr size_t short_words = 4096 / sizeof(uint16_t);
			std::array<uint8_t, 4096> collision_a{}, collision_b{};
			const std::array<uint8_t, 8> prefix_a{0x9e, 0xbe, 0x77, 0xee, 0xf7, 0xcd, 0x6c, 0x8e};
			const std::array<uint8_t, 8> prefix_b{0xe9, 0x05, 0x6a, 0x61, 0x8e, 0xb6, 0xe4, 0x33};
			std::copy(prefix_a.begin(), prefix_a.end(), collision_a.begin());
			std::copy(prefix_b.begin(), prefix_b.end(), collision_b.begin());
			assert(crc32(0, collision_a.data(), collision_a.size()) ==
				crc32(0, collision_b.data(), collision_b.size()));
			std::memcpy(&source.m_poly_ram[80 * poly_words], collision_a.data(), collision_a.size());
			std::memcpy(&source.m_poly_ram[81 * poly_words], collision_b.data(), collision_b.size());
			auto set_pages = [&](uint16_t value) {
				const std::array<uint16_t, 2> words{value, uint16_t(value ^ 0xffff)};
				uint32_t poly_word;
				std::memcpy(&poly_word, words.data(), sizeof(poly_word));
				for (size_t i = 0; i < 64; ++i) source.m_poly_ram[(i + 10) * poly_words] = poly_word;
				for (size_t i = 0; i < 8; ++i) {
					source.m_tgp_ram[(i + 10) * short_words] = words[0];
					source.m_tgp_ram[(i + 10) * short_words + 1] = words[1];
					source.m_tiles.char_w((i + 10) * short_words, words[0], 0xffff);
					source.m_tiles.char_w((i + 10) * short_words + 1, words[1], 0xffff);
				}
			};
			set_pages(17);
			std::shared_ptr<const model1::render_scene> first;
			size_t initial_bytes = 0;
			assert(source.capture_render_scene(first, initial_bytes).empty());
			assert(initial_bytes < 2 * 1024 * 1024);
			set_pages(23);
			auto second = first;
			size_t changed_bytes = 0;
			assert(source.capture_render_scene(second, changed_bytes).empty());
			assert(changed_bytes < 88 * 1024);
			set_pages(17);
			auto third = second;
			size_t restored_bytes = 0;
			assert(source.capture_render_scene(third, restored_bytes).empty());
			assert(restored_bytes < 84 * 1024);
			model1::regions replay_regions{};
			replay_regions.title = game::id{"vr"};
			replay_regions.replay_presentation = true;
			model1 replay(std::move(replay_regions));
			replay.set_drawing(false);
			for (const auto &[scene, value] : {
				std::pair{third, uint16_t(17)}, std::pair{second, uint16_t(23)},
				std::pair{first, uint16_t(17)}, std::pair{second, uint16_t(23)}}) {
				assert(replay.load_render_scene(*scene).empty());
				assert(!std::memcmp(&replay.m_poly_ram[80 * poly_words], collision_a.data(), collision_a.size()));
				assert(!std::memcmp(&replay.m_poly_ram[81 * poly_words], collision_b.data(), collision_b.size()));
				const std::array<uint16_t, 2> words{value, uint16_t(value ^ 0xffff)};
				uint32_t poly_word;
				std::memcpy(&poly_word, words.data(), sizeof(poly_word));
				for (size_t i = 0; i < 64; ++i)
					assert(replay.m_poly_ram[(i + 10) * poly_words] == poly_word);
				for (size_t i = 0; i < 8; ++i) {
					assert(replay.texture_word((i + 10) * short_words) == words[0]);
					assert(replay.texture_word((i + 10) * short_words + 1) == words[1]);
					assert(replay.m_tiles.char_r((i + 10) * short_words) == words[0]);
					assert(replay.m_tiles.char_r((i + 10) * short_words + 1) == words[1]);
				}
			}
			first.reset();
			second.reset();
			set_pages(23);
			auto after_release = third;
			size_t released_bytes = 0;
			assert(source.capture_render_scene(after_release, released_bytes).empty());
			assert(released_bytes < 88 * 1024);
			assert(replay.load_render_scene(*after_release).empty());
			assert(replay.m_tiles.char_r(10 * short_words) == 23);
			assert(!std::memcmp(&replay.m_poly_ram[80 * poly_words], collision_a.data(), collision_a.size()));
			assert(!std::memcmp(&replay.m_poly_ram[81 * poly_words], collision_b.data(), collision_b.size()));
		}
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 source(std::move(regions));
		source.set_drawing(false);
		auto populate = [&](uint32_t value) {
			source.m_poly_ram[1025] = value;
			source.m_tgp_ram[2049] = uint16_t(value);
			source.m_tiles.char_w(7, uint16_t(value), 0xffff);
			source.m_tiles.tile_w(0x5002, uint16_t(value), 0xffff);
			source.write16(0x900000, uint16_t(value));
			source.m_view->lightparams[3].a = float(value);
			source.m_display_list0_ram[10] = uint16_t(value);
			source.m_ram_b[0x1200] = uint8_t(value);
			source.m_ram_a[0x100] = uint8_t(value);
		};
		populate(17);
		std::shared_ptr<const model1::render_scene> first;
		size_t initial_bytes = 0, changed_bytes = 0;
		assert(source.capture_render_scene(first, initial_bytes).empty());
		populate(23);
		auto second = first;
		assert(source.capture_render_scene(second, changed_bytes).empty());
		assert(changed_bytes < 1024 * 1024);
		assert(model1::render_scene_3d_records(*first) == model1::render_scene_3d_records(*second));
		populate(31);
		model1::regions replay_regions{};
		replay_regions.title = game::id{"vr"};
		replay_regions.replay_presentation = true;
		model1 replay(std::move(replay_regions));
		replay.set_drawing(false);
		replay.set_raytrace_shadows(true);
		replay.set_raytrace_reflections_half(true);
		const auto pc = replay.cpu().pc();
		for (const auto &[scene, value] : {
			std::pair{second, 23u}, std::pair{first, 17u}, std::pair{second, 23u},
			std::pair{second, 23u}}) {
			replay.m_ram_a[0x100] = replay.m_ram_b[0x1200] = 0xff;
			assert(replay.load_render_scene(*scene).empty());
			assert(replay.m_poly_ram[1025] == value);
			assert(replay.texture_word(2049) == value);
			assert(replay.m_tiles.char_r(7) == value);
			assert(replay.tile_word(0x5002) == value);
			assert(replay.read16(0x900000) == value);
			assert(replay.m_view->lightparams[3].a == float(value));
			assert(replay.m_display_list0_ram[10] == value);
			assert(replay.work_ram()[0x1200] == value);
			assert(replay.nvram()[0x100] == value);
			assert(replay.cpu().pc() == pc);
			assert(replay.rt_shadows_enabled() && replay.rt_reflections_half());
		}
		assert(source.m_poly_ram[1025] == 31 && source.texture_word(2049) == 31);

		source.m_logic[0].frame = 101;
		source.m_logic[1].frame = 202;
		source.m_logic_prev.frame = 303;
		source.m_logic[0].list = {101};
		source.m_logic[1].list = {202};
		source.m_logic_prev.list = {303};
		auto history = second;
		size_t history_bytes = 0;
		assert(source.capture_render_scene(history, history_bytes).empty());
		std::swap(source.m_logic[0], source.m_logic[1]);
		std::swap(source.m_logic[1], source.m_logic_prev);
		auto rotated = history;
		assert(source.capture_render_scene(rotated, history_bytes).empty());
		const auto before_decodes = replay.m_work.replay_logic_decodes;
		for (const auto &scene : {history, rotated, rotated, history}) {
			assert(replay.load_render_scene(*scene).empty());
			assert(replay.m_work.replay_logic_decodes == before_decodes + 3);
			const std::array<int, 3> expected = scene == history
				? std::array<int, 3>{101, 202, 303} : std::array<int, 3>{202, 303, 101};
			model1::logic_frame *frames[] = {&replay.m_logic[0], &replay.m_logic[1], &replay.m_logic_prev};
			for (size_t i = 0; i < expected.size(); ++i) {
				assert(frames[i]->frame == expected[i] && frames[i]->list == std::vector<uint16_t>{uint16_t(expected[i])});
				frames[i]->frame = -1;
				frames[i]->list.clear();
			}
		}
		source.m_logic[0] = source.m_logic[1] = source.m_logic_prev = {};

		auto camera_baseline = second;
		size_t baseline_bytes = 0;
		assert(source.capture_render_scene(camera_baseline, baseline_bytes).empty());
		uint32_t camera_seed = 12345;
		auto camera_value = [&] {
			camera_seed = camera_seed * 1664525 + 1013904223;
			return std::bit_cast<float>((camera_seed & 0x007fffff) | 0x3f800000);
		};
		std::vector<game::replay_camera_rig> rigs;
		for (int i = 0; i < 16; ++i) {
			game::replay_camera_rig rig{uint32_t(0x400d00 + i * 0x280), {}};
			rig.eye_turns.emplace();
			rig.anchor.emplace();
			for (auto &view : rig.views) for (auto &v : view) v = camera_value();
			for (auto &view : *rig.eye_turns) for (auto &v : view) v = camera_value();
			for (auto &view : rig.sky_scroll) for (auto &v : view) v = camera_value();
			for (auto &view : rig.zoom) for (auto &v : view) v = camera_value();
			for (auto &v : rig.cut) v = uint32_t(camera_value() * 1000000);
			for (auto &v : *rig.anchor) v = camera_value();
			rig.texture = uint32_t(camera_value() * 1000000);
			rig.polygon = uint32_t(camera_value() * 1000000);
			rigs.push_back(rig);
		}
		source.m_list_replay_camera_rigs[0] = source.m_list_replay_camera_rigs[1] = rigs;
		source.m_logic[0].replay_camera_rigs = rigs;
		auto camera_scene = camera_baseline;
		size_t camera_bytes = 0;
		assert(source.capture_render_scene(camera_scene, camera_bytes).empty());
		assert(camera_bytes < 72 * 1024);
		for (const auto &scene : {camera_scene, second, camera_scene}) {
			assert(replay.load_render_scene(*scene).empty());
			for (const auto *restored : {&replay.m_list_replay_camera_rigs[0],
				&replay.m_list_replay_camera_rigs[1], &replay.m_logic[0].replay_camera_rigs}) {
				assert(restored->size() == (scene == camera_scene ? rigs.size() : 0));
				if (restored->empty()) continue;
				for (size_t i = 0; i < rigs.size(); ++i) {
					const auto &a = (*restored)[i], &b = rigs[i];
					assert(a.owner == b.owner && a.views == b.views && a.eye_turns == b.eye_turns &&
						a.sky_scroll == b.sky_scroll && a.zoom == b.zoom && a.cut == b.cut &&
						a.anchor == b.anchor && a.texture == b.texture && a.polygon == b.polygon);
				}
			}
			source.m_list_replay_camera_rigs[0][0].views[0][0] = 9;
			auto changed_camera = camera_scene;
			size_t changed_camera_bytes = 0;
			assert(source.capture_render_scene(changed_camera, changed_camera_bytes).empty());
			for (const auto &scene : {changed_camera, camera_scene, changed_camera}) {
				assert(replay.load_render_scene(*scene).empty());
				assert(replay.m_list_replay_camera_rigs[0][0].views[0][0] ==
					(scene == changed_camera ? 9 : rigs[0].views[0][0]));
				assert(replay.m_list_replay_camera_rigs[1][0].views == rigs[0].views);
				assert(replay.m_logic[0].replay_camera_rigs[0].views == rigs[0].views);
			}
		}
		std::vector<game::render_object> objects;
		for (int i = 0; i < 400; ++i) {
			game::render_object object{.texture = uint32_t(camera_value() * 1000000),
				.polygon = uint32_t(camera_value() * 1000000), .size = uint32_t(i), .owner = uint32_t(i + 1)};
			object.transform.emplace();
			for (auto &value : *object.transform) value = camera_value();
			objects.push_back(object);
		}
		source.m_list_extra[0][0x1111] = objects;
		source.m_list_extra[1][0x1111] = objects;
		auto records = camera_scene;
		size_t records_bytes = 0, total_records_bytes = 0;
		assert(source.capture_render_scene(records, records_bytes).empty());
		struct record_sample {
			std::shared_ptr<const model1::render_scene> scene;
			float view;
			uint32_t texture;
		};
		std::vector<record_sample> record_samples;
		for (int i = 0; i < 70; ++i) {
			source.m_list_replay_camera_rigs[0][0].views[0][0] = float(i + 100);
			source.m_list_extra[0][0x1111][0].texture = uint32_t(i + 200);
			assert(source.capture_render_scene(records, records_bytes).empty());
			total_records_bytes += records_bytes;
			if (i == 0 || i == 30 || i == 31 || i == 32 || i == 33 || i == 64 || i == 69)
				record_samples.push_back({records, float(i + 100), uint32_t(i + 200)});
		}
		assert(total_records_bytes < 600 * 1024);
		for (size_t i : {6u, 2u, 0u, 4u, 1u, 5u, 3u, 6u}) {
			const auto &sample = record_samples[i];
			assert(replay.load_render_scene(*sample.scene).empty());
			assert(replay.m_list_replay_camera_rigs[0][0].views[0][0] == sample.view);
			assert(replay.m_list_replay_camera_rigs[1][0].views == rigs[0].views);
			const auto &restored = replay.m_list_extra[0].at(0x1111);
			assert(restored.size() == objects.size() && restored[0].texture == sample.texture);
			for (size_t j = 0; j < restored.size(); ++j) {
				assert(restored[j].polygon == objects[j].polygon && restored[j].size == objects[j].size &&
					restored[j].owner == objects[j].owner && restored[j].transform == objects[j].transform);
				if (j) assert(restored[j].texture == objects[j].texture);
			}
			assert(replay.m_list_extra[1].at(0x1111)[0].texture == objects[0].texture);
		}
		source.m_list_extra[0].clear();
		source.m_list_extra[1].clear();
		source.m_list_replay_camera_rigs[0].clear();
		source.m_list_replay_camera_rigs[1].clear();
		source.m_logic[0].replay_camera_rigs.clear();

		auto &slots = source.m_logic[0].slots;
		slots.resize(24);
		uint32_t seed = 12345;
		for (auto &slot : slots)
			for (int i = 0; i < 100; ++i) {
				seed = seed * 1664525 + 1013904223;
				slot.polys.push_back(seed);
				slot.objects.push_back({.texture = seed, .polygon = seed ^ 0xabcdef, .size = seed >> 8});
			}
		auto geometry = second;
		size_t geometry_bytes = 0;
		assert(source.capture_render_scene(geometry, geometry_bytes).empty());
		game::render_object extra{
			.texture = 123, .polygon = 456, .size = 7, .owner = 42,
			.transform = std::array<float, 12>{1, 0, 0, 0, 1, 0, 0, 0, 1, 2, 3, 4},
			.fade = 0.5f, .bounds = game::model_bounds{{1, 2, 3}, {4, 5, 6}, 7},
			.key = 999, .light = std::array<float, 3>{0, -1, 0}
		};
		slots.front().extra.push_back(extra);
		slots.front().visibility = game::record_visibility{42, {2, 3, 4}, true};
		for (auto &slot : slots) slot.mat[9] += 1;
		auto moved = geometry;
		size_t moved_bytes = 0;
		assert(source.capture_render_scene(moved, moved_bytes).empty());
		assert(moved_bytes < 16 * 1024);
		assert(model1::render_scene_3d_records(*moved) == model1::render_scene_3d_records(*geometry) + 1);
		for (const auto &scene : {moved, geometry, moved}) {
			assert(replay.load_render_scene(*scene).empty());
			const auto &restored = replay.m_logic[0].slots;
			assert(restored.size() == slots.size());
			for (size_t i = 0; i < restored.size(); ++i) {
				assert(restored[i].objects.size() == slots[i].objects.size());
				assert(restored[i].polys == slots[i].polys);
				assert(restored[i].objects.back().polygon == slots[i].objects.back().polygon);
				assert(restored[i].objects.back().texture == slots[i].objects.back().texture &&
					restored[i].objects.back().size == slots[i].objects.back().size);
				assert(!restored[i].objects.back().transform && !restored[i].objects.back().bounds &&
					!restored[i].objects.back().light);
				assert(restored[i].mat[9] == (scene == moved ? 1 : 0));
			}
			const auto &extras = restored.front().extra;
			assert(restored.front().visibility.has_value() == (scene == moved));
			if (restored.front().visibility) {
				const auto &visibility = *restored.front().visibility;
				assert(visibility.owner == 42 && visibility.position == slots.front().visibility->position &&
					visibility.culled);
			}
			assert(extras.size() == (scene == moved ? 1u : 0u));
			if (!extras.empty()) {
				assert(extras.front().transform == extra.transform && extras.front().light == extra.light);
				assert(extras.front().bounds && extras.front().bounds->center == extra.bounds->center &&
					extras.front().bounds->extent == extra.bounds->extent &&
					extras.front().bounds->radius == extra.bounds->radius);
				assert(extras.front().owner == extra.owner && extras.front().key == extra.key &&
					extras.front().fade == extra.fade);
			}
		}

		auto held = moved;
		++source.m_frame;
		source.m_ram_b[0x1200] = 41;
		source.m_tiles.tile_w(0x5006, 42, 0xffff);
		source.m_sky_hist[1].frame = 1;
		source.m_sky_hist[1].v = 42;
		size_t held_bytes = 0;
		assert(source.capture_render_scene(held, held_bytes).empty());
		assert(model1::render_scene_3d_records(*held) == model1::render_scene_3d_records(*moved));
		assert(held_bytes < 8 * 1024);
		for (const auto &scene : {held, moved, held, held}) {
			assert(replay.load_render_scene(*scene).empty());
			assert(replay.frame_number() == (scene == held ? 1u : 0u));
			assert(replay.work_ram()[0x1200] == (scene == held ? 41 : 31));
			assert(replay.tile_word(0x5006) == (scene == held ? 42 : 0));
			assert(replay.m_sky_hist[1].frame == (scene == held ? 1 : -1));
			assert(replay.m_logic[0].slots.front().mat[9] == 1 && replay.m_logic[0].frame == 0);
			replay.m_logic[0].slots.front().mat[9] = 99;
		}
		++source.m_frame;
		slots.front().mat[9] = 2;
		source.m_logic[0].frame = 2;
		auto changed = held;
		size_t update_bytes = 0;
		assert(source.capture_render_scene(changed, update_bytes).empty());
		assert(model1::render_scene_3d_records(*changed) == model1::render_scene_3d_records(*held) + 1);
		assert(replay.load_render_scene(*changed).empty());
		assert(replay.m_logic[0].frame == 2 && replay.m_logic[0].slots.front().mat[9] == 2);
		slots.front().light[1] = -1;
		slots.front().has_light = true;
		auto relit = changed;
		size_t relit_bytes = 0;
		assert(source.capture_render_scene(relit, relit_bytes).empty());
		assert(model1::render_scene_3d_records(*relit) == model1::render_scene_3d_records(*changed) + 1);
		assert(replay.load_render_scene(*relit).empty());
		assert(replay.m_logic[0].frame == 2 && replay.m_logic[0].slots.front().has_light &&
			replay.m_logic[0].slots.front().light[1] == -1);
		source.m_logic[0] = source.m_logic[1] = source.m_logic_prev = model1::logic_frame{};
		auto empty = changed;
		size_t empty_bytes = 0;
		assert(source.capture_render_scene(empty, empty_bytes).empty());
		assert(replay.load_render_scene(*empty).empty());
		assert(replay.m_logic[0].slots.empty() && replay.m_logic[1].slots.empty());
		assert(replay.load_render_scene(*changed).empty() && replay.m_logic[0].slots.front().mat[9] == 2);

		for (size_t i = 0; i < 64 * 1024; ++i) {
			seed = seed * 1664525 + 1013904223;
			source.work_ram()[i] = uint8_t(seed >> 24);
		}
		const auto original_ram = source.work_ram();
		const auto original_nvram = source.nvram();
		auto random_ram = empty;
		size_t random_bytes = 0;
		assert(source.capture_render_scene(random_ram, random_bytes).empty());
		source.work_ram()[0x8123] ^= 0xff;
		auto sparse_ram = random_ram;
		size_t sparse_bytes = 0;
		assert(source.capture_render_scene(sparse_ram, sparse_bytes).empty());
		assert(sparse_bytes < 12 * 1024);
		const auto sparse_work = source.work_ram();
		source.work_ram()[4095] ^= 0xff;
		source.work_ram()[4096] ^= 0xff;
		source.work_ram().back() ^= 0xff;
		source.nvram().front() ^= 0xff;
		source.nvram().back() ^= 0xff;
		auto boundary_ram = sparse_ram;
		size_t boundary_bytes = 0;
		assert(source.capture_render_scene(boundary_ram, boundary_bytes).empty());
		for (const auto &scene : {boundary_ram, random_ram, sparse_ram, boundary_ram}) {
			assert(replay.load_render_scene(*scene).empty());
			assert(replay.work_ram() == (scene == boundary_ram ? source.work_ram() :
				scene == sparse_ram ? sparse_work : original_ram));
			assert(replay.nvram() == (scene == boundary_ram ? source.nvram() : original_nvram));
		}
		const auto boundary_work = source.work_ram(), boundary_nvram = source.nvram();
		for (size_t i = 0; i < 4096; ++i) {
			seed = seed * 1664525 + 1013904223;
			source.nvram()[i] = uint8_t(seed >> 24);
		}
		struct ram_sample {
			std::shared_ptr<const model1::render_scene> scene;
			std::vector<uint8_t> work, nvram;
		};
		std::vector<ram_sample> samples;
		auto rolling = boundary_ram;
		size_t rolling_bytes = 0, total_rolling_bytes = 0, full_references = 0;
		assert(source.capture_render_scene(rolling, rolling_bytes).empty());
		samples.push_back({rolling, source.work_ram(), source.nvram()});
		for (size_t i = 0; i < 70; ++i) {
			source.work_ram()[0x8000 + i] ^= 0x5a;
			source.nvram()[i] ^= 0xa5;
			assert(source.capture_render_scene(rolling, rolling_bytes).empty());
			if (rolling_bytes > 4 * 1024) ++full_references;
			total_rolling_bytes += rolling_bytes;
			if (i == 0 || i == 31 || i == 32 || i == 33 || i == 64 || i == 69)
				samples.push_back({rolling, source.work_ram(), source.nvram()});
		}
		assert(total_rolling_bytes < 384 * 1024);
		assert(full_references >= 4);
		std::fill_n(source.work_ram().begin() + 0x8000, 4096, 0);
		std::fill_n(source.nvram().begin(), 4096, 0);
		assert(source.capture_render_scene(rolling, rolling_bytes).empty());
		assert(rolling_bytes < 8 * 1024);
		samples.push_back({rolling, source.work_ram(), source.nvram()});
		for (size_t i : {7u, 3u, 0u, 6u, 2u, 5u, 1u, 4u, 7u}) {
			assert(replay.load_render_scene(*samples[i].scene).empty());
			assert(replay.work_ram() == samples[i].work && replay.nvram() == samples[i].nvram);
		}
		source.work_ram() = boundary_work;
		source.nvram() = boundary_nvram;

		model1::slot car;
		car.owner = 0x400d00;
		car.polys = {10};
		car.mat[0] = car.mat[4] = car.mat[8] = 1;
		car.mat[9] = 100;
		auto distant_pose = std::array<float, 12>{1, 0, 0, 0, 1, 0, 0, 0, 1, 20, 0, 0};
		car.extra.push_back({.texture = 0, .polygon = 10, .size = 0, .owner = 0x400f80, .transform = distant_pose});
		auto hud = car;
		hud.owner = 0x401200;
		hud.screen_space = true;
		source.m_logic[1].slots = {car, hud};
		source.write32(0x501320, car.owner);
		auto cars = boundary_ram;
		size_t car_bytes = 0;
		assert(source.capture_render_scene(cars, car_bytes).empty());
		replay.m_gameplay.replay_camera_anchor_model = [](uint32_t owner, uint32_t polygon) {
			return owner >= 0x400d00 && owner <= 0x401200 && polygon == 10;
		};
		assert(replay.load_render_scene(*cars).empty());
		assert((replay.replay_camera_targets() == std::vector<uint32_t>{0x400d00, 0x400f80}));
		std::array<float, 12> anchor{};
		assert(replay.replay_camera_anchor(0x400d00, anchor) && anchor[9] == 100);
		assert(replay.replay_camera_anchor(0x400f80, anchor) && anchor[9] == 120);
		assert(!replay.replay_camera_anchor(0x401200, anchor));
		model1::replay_camera follow;
		follow.owner = 0x400f80;
		assert(replay.set_replay_camera(follow));
		replay.m_listctl[1] = 0x1f;
		replay.update_replay_camera();
		assert(replay.m_replay_camera_active && replay.m_replay_camera_matrix[9] == -120);
		for (bool cockpit : {false, true}) {
			follow.cockpit = cockpit;
			follow.pose.position[0] = 2;
			follow.pose.position[1] = 1;
			follow.pose.position[2] = -5;
			assert(replay.set_replay_camera(follow));
			replay.update_replay_camera();
			const auto forward = replay.m_replay_camera_matrix;
			replay.set_rear_view(true);
			replay.update_replay_camera();
			assert(std::fabs(replay.m_replay_camera_matrix[0] + 1) < 1e-5f);
			assert(std::fabs(replay.m_replay_camera_matrix[11] - (cockpit ? -5 : 5)) < 1e-4f);
			replay.set_rear_view(false);
			replay.update_replay_camera();
			assert(replay.m_replay_camera_matrix == forward);
			assert(std::equal(std::begin(follow.pose.position), std::end(follow.pose.position),
				replay.replay_camera_override()->pose.position));
		}
		replay.m_logic[0] = replay.m_logic[1];
		replay.m_logic[0].slots.front().extra.clear();
		replay.m_replaying = replay.m_replay_older = true;
		replay.update_replay_camera();
		assert(game::vr::replay_target_label(replay).find("unavailable") != std::string::npos);
		replay.m_replaying = replay.m_replay_older = false;
		replay.update_replay_camera();
		assert(game::vr::replay_target_label(replay).find("unavailable") == std::string::npos);
		source.m_logic[1].slots = {car};
		source.m_logic[1].slots.front().extra.clear();
		auto only_player = cars;
		size_t only_player_bytes = 0;
		assert(source.capture_render_scene(only_player, only_player_bytes).empty());
		assert(replay.load_render_scene(*only_player).empty());
		assert(game::vr::replay_target_label(replay).find("unavailable") != std::string::npos);
		assert(game::vr::cycle_replay_target(replay, 1) && replay.replay_camera_override()->owner == 0);
		assert(!game::vr::cycle_replay_target(replay, 1));
		assert(replay.set_replay_camera(follow));
		assert(replay.load_render_scene(*boundary_ram).empty());
		replay.m_listctl[1] = 0x1f;
		replay.update_replay_camera();
		assert(!replay.m_replay_camera_active && replay.replay_camera_override()->owner == follow.owner);

		auto driver = car;
		driver.replay_camera_target = true;
		driver.polys = {11};
		driver.mat[9] = 300;
		replay.m_logic[1].slots = {driver, car};
		replay.m_replaying = true;
		replay.m_replay_older = false;
		model1::replay_camera player_cockpit;
		player_cockpit.cockpit = true;
		assert(replay.set_replay_camera(player_cockpit));
		replay.update_replay_camera();
		assert(replay.replay_camera_available() && replay.m_replay_camera_matrix[9] == -100);
		player_cockpit.cockpit = false;
		assert(replay.set_replay_camera(player_cockpit));
		replay.update_replay_camera();
		assert(replay.m_replay_camera_matrix[9] == -300);

		game::replay_camera_rig rig{car.owner, {}};
		for (size_t i = 0; i < rig.views.size(); ++i)
			rig.views[i] = {1, 0, 0, 0, 1, 0, 0, 0, 1,
				float(5 + (i % game::replay_camera_rig::VIEW_COUNT) * 10 +
					(i >= game::replay_camera_rig::VIEW_COUNT ? 40 : 0)), 0, 0};
		rig.sky_scroll[2] = {4, 20};
		rig.sky_scroll[2 + game::replay_camera_rig::VIEW_COUNT] = {1028, 20};
		rig.zoom[2] = {70, 70};
		std::copy_n(car.mat, 12, rig.anchor.emplace().begin());
		rig.texture = 0x40000;
		rig.polygon = 123;
		replay.m_logic[1].replay_camera_rigs = {rig};
		replay.m_logic[0] = replay.m_logic[1];
		for (auto &view : replay.m_logic[0].replay_camera_rigs.front().views) view[9] -= 4;
		(*replay.m_logic[0].replay_camera_rigs.front().anchor)[9] -= 4;
		replay.m_logic[0].replay_camera_rigs.front().sky_scroll[2] = {2044, 10};
		replay.m_logic[0].replay_camera_rigs.front().sky_scroll[2 + game::replay_camera_rig::VIEW_COUNT] = {1020, 10};
		replay.m_logic[0].replay_camera_rigs.front().zoom[2] = {30, 30};
		auto native_view = player_cockpit;
		native_view.native_view = true;
		native_view.view = 2;
		assert(replay.set_replay_camera(native_view));
		replay.m_alpha = 0.5f;
		replay.m_blend_cut = false;
		replay.update_replay_camera();
		assert(replay.replay_camera_available() && replay.m_replay_camera_matrix[9] == -77);
		assert((*replay.m_replay_camera_sky_scroll == std::array<float, 2>{2048, 15}));
		assert((*replay.m_replay_camera_zoom == std::array<float, 2>{50, 50}));
		replay.m_logic[0].replay_camera_rigs.front().cut[2] = 123;
		replay.update_replay_camera();
		assert(replay.m_replay_camera_matrix[9] == -75);
		assert((*replay.m_replay_camera_sky_scroll == std::array<float, 2>{4, 20}));
		assert((*replay.m_replay_camera_zoom == std::array<float, 2>{70, 70}));
		replay.m_logic[0].replay_camera_rigs.front().cut[2] = 0;
		replay.set_rear_view(true);
		replay.update_replay_camera();
		assert(replay.m_replay_camera_matrix[9] == -37);
		assert((*replay.m_replay_camera_sky_scroll == std::array<float, 2>{1024, 15}));
		assert(!replay.m_replay_camera_zoom);
		replay.set_rear_view(false);
		replay.m_replay_older = true;
		replay.update_replay_camera();
		assert(replay.m_replay_camera_matrix[9] == -79);
		assert((*replay.m_replay_camera_sky_scroll == std::array<float, 2>{2044, 10}));
		std::shared_ptr<const model1::render_scene> native_scene;
		size_t native_bytes = 0;
		assert(replay.capture_render_scene(native_scene, native_bytes).empty());
		replay.m_logic[1].replay_camera_rigs.clear();
		replay.m_logic[0].replay_camera_rigs.clear();
		assert(replay.load_render_scene(*native_scene).empty());
		replay.m_replaying = true;
		replay.m_replay_older = false;
		replay.m_alpha = 0.5f;
		replay.m_blend_cut = false;
		replay.update_replay_camera();
		assert(replay.m_replay_camera_matrix[9] == -77);
		assert((*replay.m_replay_camera_sky_scroll == std::array<float, 2>{2048, 15}));
		const double draw_time = replay.m_draw_time;
		replay.m_frame = 2;
		replay.m_draw_time = -1;
		replay.m_tiles.tile_w(0x5002, 0, 0xffff);
		replay.m_sky_hist[1] = {};
		replay.m_sky_hist[1].frame = 1;
		replay.m_sky_hist[1].replay_sky = true;
		replay.m_sky_hist[1].replay_h[2] = 256;
		float sky_dx = 0, sky_dy = 0;
		replay.smooth_sky_shift(sky_dx, sky_dy, 2);
		assert(std::fabs(sky_dx) == 256);
		assert(replay.load_render_scene(*native_scene).empty());
		replay.m_draw_time = draw_time;
		replay.m_replaying = true;
		replay.m_replay_older = false;
		replay.m_alpha = 0.5f;
		replay.m_blend_cut = false;
		native_view.owner = car.owner;
		assert(replay.set_replay_camera(native_view));
		replay.m_logic[0].slots.clear();
		replay.m_logic[1].slots.clear();
		replay.update_replay_camera();
		assert(replay.replay_camera_available() && replay.m_replay_camera_matrix[9] == -75);
		assert(replay.m_replay_camera_missing_model && (*replay.m_replay_camera_missing_model->transform)[9] == 98);
		replay.m_logic[1].replay_camera_rigs.clear();
		replay.update_replay_camera();
		assert(!replay.replay_camera_available());
		assert(!replay.m_replay_camera_sky_scroll);
		assert(replay.set_replay_camera(player_cockpit));

		// Intercept before rasterization to check local parts and captured-wheel suppression.
		const std::array<float, 12> parent{1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 20, 30};
		replay.m_view->set_translation_matrix(parent.data());
		replay.m_replay_camera_active = replay.m_replaying = true;
		replay.m_gameplay.replay_camera_parts = [&](uint32_t, uint32_t polygon) {
			return polygon == 123 ? std::vector<game::render_object>{extra} : std::vector<game::render_object>{};
		};
		int generated = 0;
		replay.m_gameplay.replay_camera_model = [&](uint32_t, uint32_t &, uint32_t &polygon, uint32_t &) {
			if (polygon == extra.polygon) {
				++generated;
				for (int axis = 0; axis < 3; ++axis)
					assert(replay.m_view->translation[9 + axis] == parent[9 + axis] + (*extra.transform)[9 + axis]);
			}
			return false;
		};
		for (bool older : {false, true})
			for (int captured : {0, 1, 2}) {
				replay.m_replay_older = older;
				replay.m_logic[0].slots.clear();
				replay.m_logic[1].slots.clear();
				auto &history = replay.m_logic[older ? 0 : 1].slots;
				history.emplace_back();
				history.back().owner = extra.owner;
				if (captured == 1) history.back().polys.push_back(extra.polygon);
				if (captured == 2) history.back().extra.push_back(extra);
				generated = 0;
				float old_z = 0;
				replay.push_object(0, 123, 0, old_z, extra.owner);
				assert(generated == (captured ? 0 : 1));
				assert(std::equal(parent.begin(), parent.end(), replay.m_view->translation));
			}
	}

	static void raytrace_switch()
	{
		struct lazy_gpu : gpu3d {
			int preparations = 0;
			const char *name() const override { return "lazy test"; }
			bool prepare_raytrace_shadows() override { ++preparations; return true; }
			bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, double *) override { return false; }
		} gpu;
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.set_gpu3d(&gpu);
		m.set_gpu3d_on(true);
		assert(!m.rt_shadows_enabled() && m.gpu3d_on() && gpu.preparations == 0);
		m.set_raytrace_shadows(true);
		assert(m.rt_shadows_enabled() && m.gpu3d_on() && gpu.preparations == 1);
		m.set_raytrace_shadows(false);
		assert(!m.rt_shadows_enabled() && m.gpu3d_on() && gpu.preparations == 1);
		assert(!m.rt_reflections_enabled());
		m.set_raytrace_reflections(true);
		assert(m.rt_reflections_enabled() && m.gpu3d_on() && gpu.preparations == 2);
		m.set_raytrace_reflections(false);
		m.set_raytrace_shadows(true);
		m.set_gpu3d_on(false);
		assert(m.rt_shadows_enabled() && !m.gpu3d_on() && gpu.preparations == 2);
		model1::regions replay_regions{};
		replay_regions.title = game::id{"vr"};
		replay_regions.replay_presentation = true;
		model1 replay(std::move(replay_regions));
		m.set_raytrace_reflections(true);
		m.set_raytrace_shadows_half(true);
		m.set_raytrace_reflections_half(true);
		m.set_gpu3d_on(true);
		assert(replay.sync_replay_render_settings(m));
		assert(replay.rt_shadows_enabled() && replay.rt_reflections_enabled());
		assert(replay.rt_shadows_half() && replay.rt_reflections_half());
		assert(replay.gpu3d_on() && !replay.gpu3d_target());
		assert(!replay.sync_replay_render_settings(m));
		m.set_raytrace_shadows_half(false);
		m.set_raytrace_reflections_half(false);
		assert(replay.sync_replay_render_settings(m));
		assert(!replay.rt_shadows_half() && !replay.rt_reflections_half());
		m.set_raytrace_shadows(false);
		m.set_raytrace_reflections(false);
		m.set_gpu3d(nullptr);
		assert(replay.sync_replay_render_settings(m));
		assert(!replay.rt_shadows_enabled() && !replay.rt_reflections_enabled() && !replay.gpu3d_on());
		model1::regions other_regions{};
		other_regions.title = game::id{"vf"};
		model1 other(std::move(other_regions));
		other.set_raytrace_shadows(true);
		other.set_raytrace_reflections(true);
		assert(!other.rt_shadows_enabled());
		assert(!other.rt_reflections_enabled());
		{
			model1::logic_frame a, b;
			a.slots.emplace_back();
			b.slots.emplace_back();
			auto rival = [](uint32_t owner, float x) {
				game::render_object object{0x40000, 123, 0, owner};
				object.key = uint64_t(owner) << 2;
				object.transform = std::array<float, 12>{1, 0, 0, 0, 1, 0, 0, 0, 1, x, 0, 1000};
				return object;
			};
			a.slots[0].extra = {rival(0x400d00, 100), rival(0x400f80, 109.9f)};
			b.slots[0].extra = {rival(0x400d00, 110), rival(0x400f80, 119.9f)};
			replay.m_blend_ok = {1};
			replay.m_extra_pair.assign(1, {});
			replay.m_extra_from.assign(1, nullptr);
			replay.pair_extras(a, b, {0});
			assert(replay.m_extra_pair[0][0] == 0 && replay.m_extra_pair[0][1] == 1);
		}
	}

	static void raytrace_gpu_batches()
	{
		struct failing_gpu : gpu3d {
			bool called = false;
			bool target_called = false, target_result = false;
			bool expect_empty_scene = false;
			bool expect_empty_first_batch = false;
			bool expected_half = false;
			bool expected_shadow_half = false;
			uint32_t expected_flags = 0;
			const char *name() const override { return "test"; }
			bool supports_raytrace_shadows() const override { return true; }
			bool supports_raytrace_targets() const override { return true; }
			bool make_targets(int, int, int) override { return true; }
			bool draw_raytrace_target(const gpu3d_poly *, size_t count, const gpu3d_span *, size_t, size_t,
				int, int, int, int, int, const gpu3d_raytrace &rt) override {
				target_called = true;
				assert(count > 0 && rt.batch_count > 0);
				assert(rt.reflections_half == expected_half);
				assert(rt.shadows_half == expected_shadow_half);
				if (expect_empty_scene) {
					assert(rt.receiver_count == 0 && rt.node_count == 0 && rt.triangle_count == 0);
					assert(rt.receiver_indices[0] == UINT32_MAX && rt.batches[0].node_count == 0);
					return target_result;
				}
				assert(rt.receiver_count > 0);
				if (expect_empty_first_batch) {
					assert(count == 2 && rt.batch_count == 2 && rt.receiver_count == 1);
					assert(rt.receiver_indices[0] == UINT32_MAX);
					assert(rt.batches[0].node_count == 0 && rt.batches[1].node_count > 0);
					assert(rt.receivers[rt.receiver_indices[1]].batch == 1);
					return target_result;
				}
				if (expected_flags)
					assert(rt.receivers[rt.receiver_indices[0]].flags == expected_flags);
				return target_result;
			}
			bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, double *) override { assert(false); return false; }
			bool draw_raytrace(const gpu3d_poly *, size_t count, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, const gpu3d_raytrace &rt, double *) override {
				called = true;
				assert(rt.reflections_half == expected_half);
				assert(rt.shadows_half == expected_shadow_half);
				assert(count == 3 && rt.receiver_count == 2 && rt.batch_count == 2);
				assert(rt.receivers[rt.receiver_indices[0]].batch == 0);
				assert(rt.receiver_indices[1] == UINT32_MAX);
				assert(rt.receivers[rt.receiver_indices[2]].batch == 1);
				assert(rt.batches[0].node_count && rt.batches[1].node_count);
				assert(rt.triangles[rt.batches[0].triangle_base].source == 3);
				assert(rt.triangles[rt.batches[1].triangle_base].source == 4);
				assert(rt.batches[0].light[1] != rt.batches[1].light[1]);
				assert(rt.batches[0].local_light_count == 1 && rt.batches[0].local_lights[0].source == 3);
				assert(rt.batches[0].local_lights[0].intensity == 0.25f);
				assert(rt.batches[1].local_light_count == 0);
				return false;
			}
		} gpu;
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.set_raytrace_shadows(true);
		m.set_raytrace_reflections(true);
		m.set_raytrace_reflections_half(true);
		m.set_raytrace_shadows_half(true);
		gpu.expected_half = true;
		gpu.expected_shadow_half = true;
		m.set_gpu3d(&gpu);
		m.set_gpu3d_on(true);
		m.set_gpu3d_target(true);
		model1::gpu_parts parts{};
		m.m_parts = &parts;
		assert(m.gpu3d_on());
		bitmap_rgb32 bitmap;
		bitmap.allocate(100, 100);
		m.m_view->x1 = m.m_view->y1 = 0;
		m.m_view->x2 = m.m_view->y2 = 99;
		m.m_view->light = {0, 0, 1};
		m.m_view->ayyc = 1;
		m.m_view->ayys = 0;
		model1::point_t p[4];
		for (int k = 0; k < 4; k++) {
			p[k].x = (k == 1 || k == 2) ? 5 : -5;
			p[k].y = k >= 2 ? 5 : -5;
			p[k].z = 10;
			p[k].fx = p[k].s.x = (k == 1 || k == 2) ? 99 : 0;
			p[k].fy = p[k].s.y = k >= 2 ? 99 : 0;
		}
		model1::quad_t q(0x80a0c0, 10, &p[0], &p[1], &p[2], &p[3]);
		q.rt_source = 2;
		model1::quad_t negative(-1 - 0x112233, 10, &p[0], &p[1], &p[2], &p[3]);
		negative.rt_source = 2;
		m.gpu3d_begin(bitmap);
		for (uint32_t source : {3u, 4u}) {
			m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, source}};
			if (source == 3) {
				m.m_rt_triangles[0].emissive = 0.25f;
				m.m_rt_triangles.push_back({{0, -6, 5}, {6, 6, 5}, {0, 6, 5}, source, 0, false, false, 0.25f});
			}
			m.m_quadind[0] = &q;
			m.m_quadind[1] = &negative;
			m.record_quads(m.m_view.get(), source == 3 ? 2 : 1);
			assert(model1_raytrace::local_lights(m.m_rec_batches.back().rt_triangles).size() == (source == 3 ? 1u : 0u));
			m.next_batch();
			m.m_view->light = {0, 1, 1};
		}
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && gpu.called && m.m_g3.failed == 1 && m.m_g3.cpu_fallback == 1);
		m.set_raytrace_reflections(false);
		m.set_raytrace_reflections_half(false);
		gpu.expected_half = false;
		assert(m.m_rt_triangles.empty());
		gpu.called = gpu.target_called = false;
		gpu.target_result = true;
		m.set_gpu3d_target(true);
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 7}, {6, -6, 7}, {6, 6, 7}, 3, 0xabcdef}};
		m.m_quadind[0] = &q;
		m.record_quads(m.m_view.get(), 1);
		assert(m.m_rt_scenes.size() == 2);
		const auto moved_hit = m.m_rt_scenes[0].nearest({4, -2, 0}, {0, 0, 1}, UINT32_MAX);
		assert(moved_hit && moved_hit->distance == 7 && moved_hit->color == 0xabcdef);
		assert(m.m_rec_rt_triangles[0].a[2] == 7 && m.m_rec_rt_triangles[0].colour == 0xabcdef);
		assert(m.m_rt_scenes[1].occluded({4, -2, 0}, {0, 0, 1}, UINT32_MAX));
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called && parts.d3_target >= 0 && m.m_g3.handed == 1);
		m.set_raytrace_shadows(false);
		gpu.expected_shadow_half = false;
		m.set_raytrace_reflections(true);
		m.set_raytrace_reflections_half(true);
		gpu.expected_half = true;
		q.rt_reflection = RT_WATER;
		gpu.expected_flags = RT_WATER;
		gpu.target_called = false;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.m_quadind[0] = &q;
		m.record_quads(m.m_view.get(), 1);
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called);
		m.set_raytrace_shadows(true);
		gpu.expected_shadow_half = true;
		gpu.expected_flags = RT_WATER | RT_SHADOW;
		gpu.target_called = false;
		q.rt_shadow_support_bias = 0.25f;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.record_quads(m.m_view.get(), 1);
		assert(m.m_rec_rt_receivers[0].shadow_support_bias == q.rt_shadow_support_bias);
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called);
		q.rt_shadow = false;
		gpu.expected_flags = RT_WATER;
		gpu.target_called = false;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.record_quads(m.m_view.get(), 1);
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called);
		q.rt_reflection = 0;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.record_quads(m.m_view.get(), 1);
		assert(m.m_rec_rt_indices.back() == UINT32_MAX && m.m_rec_rt_receivers.empty());
		q.rt_shadow = true;
		q.rt_reflection = RT_WATER;
		gpu.expected_flags = RT_WATER | RT_SHADOW;
		m.set_raytrace_reflections_half(false);
		gpu.expected_half = false;
		gpu.target_called = false;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.record_quads(m.m_view.get(), 1);
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called);
		m.set_raytrace_reflections_half(true);
		gpu.expected_half = true;
		m.set_raytrace_shadows(false);
		gpu.expected_shadow_half = false;
		gpu.expected_flags = RT_WATER;
		q.rt_reflection = 0;
		gpu.target_called = false;
		gpu.expect_empty_scene = true;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.m_quadind[0] = &q;
		m.record_quads(m.m_view.get(), 1);
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called);
		gpu.target_called = false;
		gpu.expect_empty_scene = false;
		gpu.expect_empty_first_batch = true;
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3, 0x123456}};
		m.m_quadind[0] = &q;
		m.record_quads(m.m_view.get(), 1);
		m.next_batch();
		q.rt_reflection = RT_WATER;
		m.m_rt_triangles = {{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 4, 0xabcdef}};
		m.record_quads(m.m_view.get(), 1);
		m.next_batch();
		m.gpu3d_end(bitmap);
		assert(gpu.target_called && !gpu.called);
		struct unsupported_gpu : gpu3d {
			const char *name() const override { return "unsupported test"; }
			bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, double *) override { return false; }
		} unsupported;
		m.set_gpu3d(&unsupported);
		assert(!m.gpu3d_on());
		m.m_rt_scene_index = 0;
		for (int i = 0; i < 5; i++) {
			const float z = float(i + 1);
			m.m_rt_triangles = {{{-1, -1, z}, {1, -1, z}, {0, 1, z}, uint32_t(i)}};
			std::optional<model1_raytrace::bvh> temporary;
			const auto &batch_scene = m.rt_scene(temporary);
			const auto h = batch_scene.nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
			assert(h && h->distance == z && h->source == uint32_t(i));
			assert(bool(temporary) == (i == 4));
		}
		assert(m.m_rt_scenes.size() == 4);
	}

	static void raytrace_bvh()
	{
		const std::array triangles{
			model1_raytrace::triangle{{-1, -1, 2}, {1, -1, 2}, {0, 1, 2}, 7}
		};
		const model1_raytrace::bvh scene(triangles);
		assert(scene.occluded({0, 0, 0}, {0, 0, 1}, UINT32_MAX));
		assert(!scene.occluded({0, 0, 0}, {0, 0, 1}, 7));
		assert(!scene.occluded({2, 0, 0}, {0, 0, 1}, UINT32_MAX));
		assert(!scene.occluded({0, 0, 0}, {0, 0, -1}, UINT32_MAX));
		const std::array reflection_triangles{
			model1_raytrace::triangle{{-1, -1, 4}, {1, -1, 4}, {0, 1, 4}, 11, 0x112233},
			model1_raytrace::triangle{{-1, -1, 2}, {1, -1, 2}, {0, 1, 2}, 12, 0xaabbcc}
		};
		const model1_raytrace::bvh reflection_scene(reflection_triangles);
		auto nearest = reflection_scene.nearest({0, 0, 0}, {0, 0, 2}, UINT32_MAX);
		assert(nearest && nearest->distance == 1 && nearest->source == 12 && nearest->color == 0xaabbcc);
		nearest = reflection_scene.nearest({0, 0, 0}, {0, 0, 2}, 12);
		assert(nearest && nearest->distance == 2 && nearest->source == 11 && nearest->color == 0x112233);
		assert(!reflection_scene.nearest({0, 0, 0}, {0, 0, -1}, UINT32_MAX));
		assert(!reflection_scene.nearest({0, 0, 0}, {0, 0, 0}, UINT32_MAX));
		std::vector<gpu3d_rt_node> reflected_nodes;
		std::vector<gpu3d_rt_triangle> reflected_triangles;
		reflection_scene.append_gpu(reflected_nodes, reflected_triangles);
		assert(reflected_triangles.size() == 2);
		for (const auto &t : reflected_triangles)
			assert(t.colour == (t.source == 11 ? 0x112233u : 0xaabbccu));
		const std::array decal_triangles{
			model1_raytrace::triangle{{-1, -1, 2}, {1, -1, 2}, {0, 1, 2}, 13, 0xffffff, false, true}
		};
		model1_raytrace::bvh decal_scene(decal_triangles);
		nearest = decal_scene.nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(nearest && nearest->source == 13 && nearest->color == 0xffffff);
		assert(!decal_scene.occluded({0, 0, 0}, {0, 0, 1}, UINT32_MAX));
		reflected_nodes.clear();
		reflected_triangles.clear();
		decal_scene.append_gpu(reflected_nodes, reflected_triangles);
		assert(reflected_triangles.size() == 1 && reflected_triangles[0].colour == (0xffffffu | RT_REFLECTION_DECAL));
		auto opaque = decal_triangles;
		opaque[0].reflection_decal = false;
		assert(decal_scene.update(opaque));
		assert(decal_scene.occluded({0, 0, 0}, {0, 0, 1}, UINT32_MAX));
		const std::array deck_triangles{
			model1_raytrace::triangle{{-1, -1, 2}, {1, -1, 2}, {0, 1, 2}, 1, 0xabcdef, true},
			model1_raytrace::triangle{{-1, -1, 4}, {1, -1, 4}, {0, 1, 4}, 2, 0xff0000}
		};
		model1_raytrace::bvh deck(deck_triangles);
		auto underside = deck.nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(underside && underside->source == 1 && underside->color == 0x202020);
		auto top = deck.nearest({0, 0, 3}, {0, 0, -1}, UINT32_MAX);
		assert(top && top->source == 1 && top->color == 0xabcdef);
		assert(deck.occluded({0, 0, 0}, {0, 0, 1}, UINT32_MAX));
		auto two_sided = deck_triangles;
		two_sided[0].single_sided = false;
		assert(deck.update(two_sided));
		underside = deck.nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(underside && underside->color == 0xabcdef);
		assert(deck.update(deck_triangles));
		reflected_nodes.clear();
		reflected_triangles.clear();
		deck.append_gpu(reflected_nodes, reflected_triangles);
		for (const auto &t : reflected_triangles)
			assert(t.colour == (t.source == 1 ? 0xabcdefu | RT_SINGLE_SIDED : 0xff0000u));
		std::vector<model1_raytrace::triangle> layers;
		for (uint32_t z = 1; z <= 64; z++)
			layers.push_back({{-1, -1, float(z)}, {1, -1, float(z)}, {0, 1, float(z)}, z, z * 3});
		const model1_raytrace::bvh layered_scene(layers);
		nearest = layered_scene.nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(nearest && nearest->distance == 1 && nearest->source == 1 && nearest->color == 3);
		nearest = layered_scene.nearest({0, 0, 0}, {0, 0, 1}, 1);
		assert(nearest && nearest->distance == 2 && nearest->source == 2 && nearest->color == 6);
		std::vector<model1_raytrace::triangle> coincident;
		for (uint32_t i = 0; i < 16; i++)
			coincident.push_back({{-32, -1, 2}, {32 + float(i), -1, 2}, {0, 1, 2}, i, i});
		const model1_raytrace::bvh coincident_scene(coincident);
		nearest = coincident_scene.nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(nearest && nearest->source == 8 && nearest->color == 8);
		assert(game::vr::water_surface(0x49198, 0x315, {0, -1, 0}));
		for (uint16_t pen : {0x275, 0x277, 0x278})
			assert(game::vr::water_surface(0x22353, pen, {0, -1, 0}));
		for (uint16_t pen : {0x259, 0x25a, 0x25b})
			assert(game::vr::water_surface(0x35210, pen, {0, -1, 0}));
		assert(!game::vr::water_surface(0x35210, 0x258, {0, -1, 0}));
		assert(!game::vr::water_surface(0x35210, 0x25c, {0, -1, 0}));
		assert(!game::vr::water_surface(0x35210, 0x259, {1, 0, 0}));
		assert(!game::vr::water_surface(0x22353, 0x276, {0, -1, 0}));
		assert(!game::vr::water_surface(0x22353, 0x275, {1, 0, 0}));
		assert(!game::vr::water_surface(0x150004, 0x278, {0, -1, 0}));
		for (uint16_t pen : {0x2bb, 0x2bc, 0x2bd, 0x2be, 0x316, 0x317})
			assert(game::vr::water_surface(0x55db1, pen, {0, -1, 0}));
		assert(!game::vr::water_surface(0x49198, 0x315, {1, 0, 0}));
		assert(!game::vr::water_surface(0x49198, 0x314, {0, -1, 0}));
		assert(!game::vr::water_surface(0x150004, 0x315, {0, -1, 0}));
		assert(game::vr::car_paint(0x1f, 0x1b0));
		assert(game::vr::car_paint(0x1b0, 0x1b0));
		assert(!game::vr::car_paint(0x0dd, 0x1b0));
		assert(!game::vr::car_paint(0xffff, 0xffff));
		std::vector<model1_raytrace::triangle> spaced;
		for (int i = 0; i < 64; i++) {
			const float x = float((i - 32) * 3);
			spaced.push_back({{x - 1, -1, 4}, {x + 1, -1, 4}, {x, 1, 4}, uint32_t(i)});
		}
		const model1_raytrace::bvh multi_level(spaced);
		const model1_raytrace::ray_direction forward({0, 0, 1});
		const model1_raytrace::ray_direction backward({0, 0, -1});
		for (int i = 0; i < 64; i++) {
			const float x = float((i - 32) * 3);
			assert(multi_level.occluded({x, 0, 0}, forward, UINT32_MAX));
			assert(!multi_level.occluded({x, 0, 0}, forward, uint32_t(i)));
			assert(!multi_level.occluded({x + 1.5f, 0, 0}, forward, UINT32_MAX));
			assert(multi_level.occluded({x, 0, 8}, backward, UINT32_MAX));
			assert(!multi_level.occluded({x, 0, 0}, backward, UINT32_MAX));
		}
		model1_raytrace::bvh reused(spaced);
		auto moved = spaced;
		for (auto &t : moved) {
			t.a.z += 3; t.b.z += 3; t.c.z += 3;
			t.color = t.source + 100;
		}
		assert(reused.update(moved));
		for (int i : {0, 17, 63}) {
			const float x = float((i - 32) * 3);
			const auto h = reused.nearest({x, 0, 0}, {0, 0, 1}, UINT32_MAX);
			assert(h && h->distance == 7 && h->source == uint32_t(i) && h->color == uint32_t(i + 100));
			assert(!reused.occluded({x, 0, 0}, forward, uint32_t(i)));
		}
		moved[17].a.x += 1.25f; moved[17].b.x += 1.25f; moved[17].c.x += 1.25f;
		assert(reused.update(moved));
		assert(!reused.occluded({-45, 0, 0}, forward, UINT32_MAX));
		assert(reused.occluded({-43.75f, 0, 0}, forward, UINT32_MAX));
		moved[17].a.x -= 1.25f; moved[17].b.x -= 1.25f; moved[17].c.x -= 1.25f;
		moved[17].a.z = moved[17].b.z = moved[17].c.z = 2;
		moved[17].source = 1000;
		assert(reused.update(moved));
		nearest = reused.nearest({-45, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(nearest && nearest->distance == 2 && nearest->source == 1000 && nearest->color == 117);
		assert(!reused.occluded({-45, 0, 0}, forward, 1000));
		std::vector<gpu3d_rt_node> refit_nodes;
		std::vector<gpu3d_rt_triangle> refit_triangles;
		reused.append_gpu(refit_nodes, refit_triangles);
		std::vector<uint32_t> refit_pending{0};
		while (!refit_pending.empty()) {
			const auto index = refit_pending.back();
			refit_pending.pop_back();
			const auto &n = refit_nodes[index];
			if (!n.count) {
				for (uint32_t child : {n.left, n.right})
					for (int axis = 0; axis < 3; axis++)
						assert(n.minimum[axis] <= refit_nodes[child].minimum[axis] &&
							n.maximum[axis] >= refit_nodes[child].maximum[axis]);
				refit_pending.push_back(n.left);
				refit_pending.push_back(n.right);
			} else {
				for (uint32_t j = n.first; j < n.first + n.count; j++)
					for (int axis = 0; axis < 3; axis++)
						for (float coordinate : {refit_triangles[j].a[axis],
							refit_triangles[j].b[axis], refit_triangles[j].c[axis]})
							assert(n.minimum[axis] <= coordinate && n.maximum[axis] >= coordinate);
			}
		}
		moved[17].c = moved[17].a;
		assert(!reused.update(moved));
		assert(!reused.occluded({-45, 0, 0}, forward, UINT32_MAX));
		moved[17] = spaced[17];
		assert(!reused.update(moved));
		assert(reused.occluded({-45, 0, 0}, forward, UINT32_MAX));
		moved[17].a.x = std::numeric_limits<float>::quiet_NaN();
		assert(!reused.update(moved));
		assert(!reused.occluded({-45, 0, 0}, forward, UINT32_MAX));
		moved[17] = spaced[17];
		assert(!reused.update(moved));
		assert(reused.occluded({-45, 0, 0}, forward, UINT32_MAX));
		moved.pop_back();
		assert(!reused.update(moved));
		assert(!reused.occluded({93, 0, 0}, forward, UINT32_MAX));
		std::vector<model1_raytrace::triangle> shuffled;
		for (int i = 0; i < 64; i++) shuffled.push_back(spaced[(i * 17) % 64]);
		model1_raytrace::bvh degraded(spaced);
		assert(!degraded.update(shuffled));
		for (int i : {0, 17, 63})
			assert(degraded.occluded({float((i - 32) * 3), 0, 0}, forward, UINT32_MAX));
		std::vector<gpu3d_rt_node> gpu_nodes(1);
		std::vector<gpu3d_rt_triangle> gpu_triangles(1);
		multi_level.append_gpu(gpu_nodes, gpu_triangles);
		assert(gpu_triangles.size() == spaced.size() + 1);
		std::vector<uint32_t> pending{0};
		std::array<bool, 64> seen{};
		while (!pending.empty()) {
			const uint32_t index = pending.back();
			pending.pop_back();
			assert(index + 1 < gpu_nodes.size());
			const auto &node = gpu_nodes[index + 1];
			if (!node.count) {
				pending.push_back(node.left);
				pending.push_back(node.right);
				continue;
			}
			assert(size_t(node.first) + node.count <= spaced.size());
			for (uint32_t j = 0; j < node.count; j++) {
				const auto &t = gpu_triangles[1 + node.first + j];
				assert(t.source < seen.size() && !seen[t.source]);
				seen[t.source] = true;
				assert(t.a[0] == spaced[t.source].a.x && t.b[0] == spaced[t.source].b.x);
				assert(t.c[1] == spaced[t.source].c.y);
				assert(node.minimum[0] <= t.a[0] && node.maximum[0] >= t.b[0]);
			}
		}
		assert(std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }));
		assert(!multi_level.occluded({0, 0, 0}, model1_raytrace::ray_direction({0, 0, 0}), UINT32_MAX));
		std::vector<model1_raytrace::triangle> large;
		for (int i = 0; i < 8193; i++) {
			const float x = float(i * 3);
			large.push_back({{x - 1, -1, 4}, {x + 1, -1, 4}, {x, 1, 4}, uint32_t(i)});
		}
		const model1_raytrace::bvh parallel_scene(large);
		std::vector<model1_raytrace::triangle> permuted;
		for (size_t i = 0; i < large.size(); i++) permuted.push_back(large[(i * 17) % large.size()]);
		for (size_t i = 0; i < 32; i++) {
			permuted[i].a = large[0].a;
			permuted[i].b = large[0].b;
			permuted[i].c = large[0].c;
		}
		const model1_raytrace::bvh parallel_order(permuted);
		std::optional<model1_raytrace::bvh> serial_order;
		parallel_jobs(2, [&](int i) { if (i == 0) serial_order.emplace(permuted); });
		std::vector<gpu3d_rt_node> parallel_nodes, serial_nodes;
		std::vector<gpu3d_rt_triangle> parallel_triangles, serial_triangles;
		parallel_order.append_gpu(parallel_nodes, parallel_triangles);
		serial_order->append_gpu(serial_nodes, serial_triangles);
		assert(parallel_nodes.size() == serial_nodes.size() && parallel_triangles.size() == serial_triangles.size());
		for (size_t i = 0; i < parallel_nodes.size(); i++) {
			const auto &a = parallel_nodes[i], &b = serial_nodes[i];
			assert(a.first == b.first && a.count == b.count && a.left == b.left && a.right == b.right);
			for (int axis = 0; axis < 3; axis++)
				assert(a.minimum[axis] == b.minimum[axis] && a.maximum[axis] == b.maximum[axis]);
		}
		for (size_t i = 0; i < parallel_triangles.size(); i++)
			assert(parallel_triangles[i].source == serial_triangles[i].source);
		const glm::vec3 slanted{0.25f, 0.5f, 1};
		const model1_raytrace::ray_direction slanted_ray(slanted);
		for (uint32_t i : {0u, 1024u, 4096u, 8192u}) {
			const float x = float(i * 3);
			assert(parallel_scene.occluded({x, 0, 0}, forward, UINT32_MAX));
			assert(!parallel_scene.occluded({x, 0, 0}, forward, i));
			assert(!parallel_scene.occluded({x + 1.5f, 0, 0}, forward, UINT32_MAX));
			const glm::vec3 origin = glm::vec3{x, 0, 4} - slanted * 4.0f;
			assert(parallel_scene.occluded(origin, slanted_ray, UINT32_MAX));
			assert(!parallel_scene.occluded(origin, slanted_ray, i));
			assert(parallel_scene.occluded(origin, slanted, UINT32_MAX));
		}
		model1_raytrace::bvh large_reused(large);
		auto large_moved = large;
		large_moved[8192].a.z = large_moved[8192].b.z = large_moved[8192].c.z = 8;
		assert(large_reused.update(large_moved));
		const auto moved_large_hit = large_reused.nearest({8192 * 3, 0, 0}, {0, 0, 1}, UINT32_MAX);
		assert(moved_large_hit && moved_large_hit->distance == 8 && moved_large_hit->source == 8192);
		for (size_t count : {7u, 8u, 9u, 15u, 16u, 17u, 31u, 32u, 33u, 8191u, 8192u}) {
			const model1_raytrace::bvh partial(std::span<const model1_raytrace::triangle>(large.data(), count));
			const float x = float((count - 1) * 3);
			assert(partial.occluded({x, 0, 0}, forward, UINT32_MAX));
			assert(!partial.occluded({x, 0, 0}, forward, uint32_t(count - 1)));
		}
		const std::array off_center_blocker{
			model1_raytrace::triangle{{0.8f, -0.5f, 2}, {1.6f, -0.5f, 2}, {1.2f, 0.5f, 2}, 9}
		};
		const model1_raytrace::bvh off_center_scene(off_center_blocker);
		assert(!off_center_scene.occluded({0, 0, 0}, {0, 0, 1}, UINT32_MAX));
		assert(off_center_scene.occluded({1.2f, 0, 0}, {0, 0, 1}, UINT32_MAX));
		const std::array receiver_points{
			glm::vec3{-5, -5, 10}, glm::vec3{5, -5, 10},
			glm::vec3{5, 5, 10}, glm::vec3{-5, 5, 10}
		};
		const std::array receiver_screen{
			glm::vec2{0, 0}, glm::vec2{100, 0}, glm::vec2{100, 100}, glm::vec2{0, 100}
		};
		const std::array blocker{
			model1_raytrace::triangle{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3},
			model1_raytrace::triangle{{0, -6, 5}, {6, 6, 5}, {0, 6, 5}, 3}
		};
		const model1_raytrace::bvh blocker_scene(blocker);
		const model1_raytrace::receiver floor(receiver_points, receiver_screen, {0, 0, -1}, 2);
		const gpu3d_rt_receiver gpu_floor = floor.gpu_data(7);
		assert(gpu_floor.batch == 7 && gpu_floor.source == 2);
		assert(gpu_floor.faces[0].inverse_area != 0 && gpu_floor.faces[1].inverse_area != 0);
		assert(gpu_floor.faces[0].points[2][2] == 10 && gpu_floor.faces[1].screen[0] == 0);
		assert(gpu_floor.faces[0].normal[2] == -1);
		assert(!floor.shadowed(blocker_scene, 25, 50));
		assert(floor.shadowed(blocker_scene, 75, 50));
		const model1_raytrace::receiver dark_floor(receiver_points, receiver_screen, {0, 0, 1}, 2);
		assert(!dark_floor.shadowed(blocker_scene, 75, 50));
		assert(dark_floor.gpu_data(0).faces[0].inverse_area == 0);
		assert(dark_floor.gpu_data(0, RT_CAR).faces[0].inverse_area != 0);
		assert(dark_floor.gpu_data(0, RT_CAR).flags == RT_CAR);
		const auto reflected = dark_floor.reflected(blocker_scene, 75, 50);
		assert(reflected && reflected->source == 3);
		assert(!dark_floor.reflected(blocker_scene, 25, 50));
		const std::array overhead{
			model1_raytrace::triangle{{-6, -5, 6}, {6, -5, 6}, {0, -5, 14}, 4, 0x123456}
		};
		const model1_raytrace::bvh overhead_scene(overhead);
		const model1_raytrace::receiver smoothed(receiver_points, receiver_screen, {0, 0, -1}, 2, {0, 1, 1});
		assert(!floor.reflected(overhead_scene, 50, 50));
		const auto upward = smoothed.reflected(overhead_scene, 50, 50);
		assert(upward && upward->source == 4);
		assert(smoothed.shadowed(blocker_scene, 75, 50) == floor.shadowed(blocker_scene, 75, 50));
		const auto gpu_smoothed = smoothed.gpu_data(0, RT_CAR | RT_SHADOW);
		assert(std::fabs(gpu_smoothed.reflection_normal[1] - std::sqrt(0.5f)) < 1e-6f);
		assert(gpu_smoothed.faces[0].normal[2] == -1);
		const model1_raytrace::receiver self(receiver_points, receiver_screen, {0, 0, -1}, 3);
		assert(!self.shadowed(blocker_scene, 75, 50));
		const std::array sloped_points{
			glm::vec3{-2, -2, 4}, glm::vec3{2, -2, 4},
			glm::vec3{5, 5, 10}, glm::vec3{-5, 5, 10}
		};
		const std::array small_blocker{
			model1_raytrace::triangle{{1.0f, -1.35f, 3.8f}, {1.35f, -1.35f, 3.8f}, {1.2f, -1.0f, 3.8f}, 4}
		};
		const model1_raytrace::bvh perspective_scene(small_blocker);
		const model1_raytrace::receiver sloped(sloped_points, receiver_screen, {0, 0, -1}, 2);
		assert(sloped.shadowed(perspective_scene, 75, 25));
		const uint32_t shaded = model1_raytrace::shadow_color(0x7fabcdef);
		assert((shaded & 0xff000000) == 0x7f000000);
		assert(shaded == 0x7f566778);
		assert(model1_raytrace::reflection_color(0x7f000000, 0xffffff, 255) == 0x7fffffff);
		assert(model1_raytrace::reflection_color(0x7f112233, 0xffffff, 0) == 0x7f112233);
		model1_raytrace::half_reflection_cache cache(5);
		int rays = 0;
		const auto trace = [&]() -> std::optional<model1_raytrace::hit> {
			++rays;
			return model1_raytrace::hit{1, 2, 3};
		};
		for (int y = 0; y < 2; ++y)
			for (int x = 0; x < 5; ++x)
				assert(cache.sample(x, y, trace)->source == 2);
		assert(rays == 3);
		cache.sample(0, 2, trace);
		assert(rays == 4);
		model1_raytrace::half_reflection_cache other_receiver(5);
		other_receiver.sample(0, 0, [&]() -> std::optional<model1_raytrace::hit> { ++rays; return {}; });
		other_receiver.sample(1, 1, [&]() -> std::optional<model1_raytrace::hit> { ++rays; return {}; });
		assert(rays == 5);
		model1_raytrace::half_shadow_cache shadow_cache(5);
		int shadow_rays = 0;
		const auto shadow_trace = [&] { ++shadow_rays; return false; };
		for (int y = 0; y < 2; ++y)
			for (int x = 0; x < 5; ++x)
				assert(!shadow_cache.sample(x, y, shadow_trace));
		assert(shadow_rays == 3);
		assert(!shadow_cache.sample(4, 2, shadow_trace));
		assert(shadow_rays == 4);
		model1_raytrace::half_shadow_cache second_receiver(5);
		assert(second_receiver.sample(0, 0, [&] { ++shadow_rays; return true; }));
		assert(second_receiver.sample(1, 1, [&] { ++shadow_rays; return false; }));
		assert(shadow_rays == 5);
		model1_raytrace::half_light_cache light_cache(5);
		int light_samples = 0;
		const auto light_trace = [&] { return float(++light_samples); };
		assert(light_cache.sample(0, 0, light_trace) == 1);
		assert(light_cache.sample(1, 1, light_trace) == 1);
		assert(light_cache.sample(2, 1, light_trace) == 2);
		assert(light_cache.sample(0, 2, light_trace) == 3);
	}

	static void raytrace_render()
	{
		const auto render = [](game::id title, bool hd) {
			model1::regions regions{};
			regions.title = title;
			model1 m(std::move(regions));
			bitmap_rgb32 bitmap;
			bitmap.allocate(100, 100);
			bitmap.fill(0);
			m.s_hd_raster = hd;
			m.m_view->x1 = m.m_view->y1 = 0;
			m.m_view->x2 = m.m_view->y2 = 99;
			m.m_view->light = {0, 0, 1};
			m.m_view->ayyc = 1;
			m.m_view->ayys = 0;
			model1::point_t p[4];
			const std::array positions{
				glm::vec3{-5, -5, 10}, glm::vec3{5, -5, 10},
				glm::vec3{5, 5, 10}, glm::vec3{-5, 5, 10}
			};
			for (int k = 0; k < 4; k++) {
				p[k].x = positions[k].x; p[k].y = positions[k].y; p[k].z = positions[k].z;
				p[k].fx = p[k].s.x = (k == 1 || k == 2) ? 99 : 0;
				p[k].fy = p[k].s.y = k >= 2 ? 99 : 0;
			}
			model1::quad_t q(0x80a0c0, 10, &p[0], &p[1], &p[2], &p[3]);
			q.rt_source = 2;
			m.m_quadind[0] = &q;
			m.m_rt_triangles = {
				{{0, -6, 5}, {6, -6, 5}, {6, 6, 5}, 3},
				{{0, -6, 5}, {6, 6, 5}, {0, 6, 5}, 3}
			};
			m.raster_quads(bitmap, m.m_view.get(), 1);
			return std::array{bitmap.pix(50, 25), bitmap.pix(50, 75)};
		};
		for (bool hd : {false, true}) {
			const auto vr = render(game::id{"vr"}, hd);
			assert(vr[0] == 0x80a0c0);
			assert(vr[1] == model1_raytrace::shadow_color(0x80a0c0));
		}
		const auto other = render(game::id{"swa"}, false);
		assert(other[0] == 0x80a0c0 && other[1] == 0x80a0c0);

		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.m_gameplay.object = {};
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		const float object[] = {
			24, -2, 8, 28, -2, 8,
			0, 0, 0, -1, 24, 2, 8, 28, 2, 8
		};
		std::copy(std::begin(object), std::end(object), poly);
		const uint32_t flags = 0x4101;
		std::memcpy(poly + 6, &flags, sizeof flags);
		m.m_rt_collect = true;
		float depth = 0;
		m.push_object(0x40000, 0x800000, 1, depth);
		assert(m.m_quadpt == m.m_quadbase);
		assert(m.m_rt_triangles.size() == 2);
		assert(model1_raytrace::bvh(m.m_rt_triangles).occluded({26, 0, 4}, {0, 0, 1}, UINT32_MAX));
		m.next_batch();
		assert(m.m_rt_triangles.empty());
	}

	static void raytrace_tunnel_lights()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.polygons.resize(sizeof(uint32_t));
		model1 m(std::move(regions));
		const float *rom = reinterpret_cast<const float *>(m.polygon_rom().data());
		const auto emissive = [&](uint32_t model, uint32_t owner, uint16_t pen, bool collect, const float *data) {
			auto effect = game::vr::video_effects(m, owner, model, data);
			game::surface_effects surface{pen};
			effect.surface(0, 0, {0, 0, -1}, collect, surface);
			return surface.emissive;
		};
		for (bool shadows : {false, true}) for (bool reflections : {false, true}) {
			m.set_raytrace_shadows(shadows);
			m.set_raytrace_reflections(reflections);
			for (uint32_t model : {0xa41d3u, 0xa4a12u, 0xa7be5u, 0xa9b08u})
				assert(emissive(model, 1, 0x363, true, rom) == (shadows && reflections));
			for (uint32_t model = 0x241664; model <= 0x24a313; model += 0x961)
				for (uint16_t pen : {0x02, 0x13, 0x12d, 0x132, 0x13d}) {
					auto effect = game::vr::video_effects(m, 0x400d00, model, rom);
					game::surface_effects surface{pen};
					effect.surface(0, 2, {0, 0, -1}, true, surface);
					assert(surface.emissive == (shadows && reflections ? 1.0f : 0.0f));
					assert(surface.emissive_cluster == (surface.emissive > 0));
				}
			for (uint32_t model : {0x280019, 0x280402, 0x2809df, 0x282152, 0x28d519, 0x28dbbe, 0x28e097}) {
				auto effect = game::vr::video_effects(m, 0x400d00, model, rom);
				game::surface_effects surface{0x127};
				effect.surface(0, 0x01025602, {0, 0, -1}, true, surface);
				assert(surface.emissive == (shadows && reflections ? 0.125f : 0.0f));
				assert(surface.emissive_cluster == (surface.emissive > 0));
			}
		}
		assert(!emissive(0xa41d3, 1, 0x363, false, rom));
		assert(!emissive(0xa41d3, 0x400d00, 0x363, true, rom));
		assert(!emissive(0xa41d3, 1, 0x362, true, rom));
		assert(!emissive(0xa41d4, 1, 0x363, true, rom));
		float ram = 0;
		assert(!emissive(0xa41d3, 1, 0x363, true, &ram));
		for (const auto [model, owner, pen, flags, collect, data] : {
			std::tuple{0x241664u, 1u, uint16_t(0x132), 2u, true, rom},
			std::tuple{0x241665u, 0x400d00u, uint16_t(0x132), 2u, true, rom},
			std::tuple{0x241664u, 0x400d00u, uint16_t(0x132), 1u, true, rom},
			std::tuple{0x241664u, 0x400d00u, uint16_t(0x132), 2u, false, rom},
			std::tuple{0x241664u, 0x400d00u, uint16_t(0x132), 2u, true, static_cast<const float *>(&ram)},
			std::tuple{0x282152u, 1u, uint16_t(0x127), 2u, true, rom},
			std::tuple{0x280004u, 0x400d00u, uint16_t(0x127), 2u, true, rom},
			std::tuple{0x282153u, 0x400d00u, uint16_t(0x127), 2u, true, rom},
			std::tuple{0x282152u, 0x400d00u, uint16_t(0x127), 1u, true, rom},
			std::tuple{0x282152u, 0x400d00u, uint16_t(0x127), 2u, false, rom},
			std::tuple{0x282152u, 0x400d00u, uint16_t(0x127), 2u, true, static_cast<const float *>(&ram)}}) {
			auto effect = game::vr::video_effects(m, owner, model, data);
			game::surface_effects surface{pen};
			effect.surface(0, flags, {0, 0, -1}, collect, surface);
			assert(!surface.emissive && !surface.emissive_cluster);
		}

		using namespace model1_raytrace;
		std::vector<triangle> fixtures{
			{{-1, -1, 6}, {1, -1, 6}, {1, 1, 6}, 2, 0, false, false, true},
			{{-1, -1, 6}, {1, 1, 6}, {-1, 1, 6}, 2, 0, false, false, true}
		};
		auto lights = local_lights(fixtures);
		assert(lights.size() == 1 && lights[0].source == 2);
		assert(std::abs(lights[0].position.x) < 1e-6f && std::abs(lights[0].position.y) < 1e-6f);
		assert(std::abs(lights[0].position.z - 6.15f) < 1e-5f);
		auto particles = fixtures;
		for (auto &t : particles) t.emissive_group = 10;
		auto next_particle = particles;
		for (auto &t : next_particle) {
			t.a.x += 3; t.b.x += 3; t.c.x += 3; t.source = 4;
		}
		particles.insert(particles.end(), next_particle.begin(), next_particle.end());
		auto second_cloud = next_particle;
		for (auto &t : second_cloud) { t.emissive_group = 20; t.source = 5; t.a.z += 2; t.b.z += 2; t.c.z += 2; }
		particles.insert(particles.end(), second_cloud.begin(), second_cloud.end());
		const auto clouds = local_lights(particles);
		assert(clouds.size() == 2 && clouds[0].source == 2 && clouds[1].source == 5);
		assert(glm::length(clouds[0].position - glm::vec3(1.5f + 1.0f / 3, -1.0f / 3, 6)) < 1e-5f);
		assert(glm::length(clouds[1].position - glm::vec3(3.0f + 1.0f / 3, -1.0f / 3, 8)) < 1e-5f);
		particles[1].emissive_group = 11;
		assert(local_lights(particles).size() == 2);
		auto invalid = fixtures;
		invalid[1].source = 3;
		assert(local_lights(invalid).empty());
		invalid = fixtures;
		invalid[0].b = invalid[0].a;
		assert(local_lights(invalid).empty());
		const auto pair_template = fixtures;
		for (uint32_t i = 0; i < 70; i++) {
			auto pair = pair_template;
			for (auto &t : pair) {
				t.a.x += float(i + 1); t.b.x += float(i + 1); t.c.x += float(i + 1);
				t.source = i + 3;
			}
			fixtures.insert(fixtures.end(), pair.begin(), pair.end());
		}
		auto capped = local_lights(fixtures);
		assert(capped.size() == max_local_lights);
		for (const auto &light : capped) assert(light.source <= 65);

		const std::array<glm::vec3, 4> points{{{-1, -1, 10}, {1, -1, 10}, {1, 1, 10}, {-1, 1, 10}}};
		const std::array<glm::vec2, 4> screen{{{0, 0}, {10, 0}, {10, 10}, {0, 10}}};
		receiver r(points, screen, {0, 0, 1}, 1);
		assert(!r.gpu_data(0, RT_SHADOW).faces[0].inverse_area);
		assert(r.gpu_data(0, RT_SHADOW, true).faces[0].inverse_area);
		const std::vector<triangle> empty;
		const bvh clear(empty);
		const float near = r.local_illumination(clear, lights, 5, 5);
		assert(near > 0);
		auto dim = lights;
		dim[0].intensity = 0.25f;
		assert(std::abs(r.local_illumination(clear, dim, 5, 5) - near * 0.25f) < 1e-6f);
		auto far = lights;
		far[0].position.z = 1;
		assert(r.local_illumination(clear, far, 5, 5) > 0);
		assert(r.local_illumination(clear, far, 5, 5) < near);
		far[0].position.z = -7;
		assert(r.local_illumination(clear, far, 5, 5) == 0);
		far[0] = lights[0];
		far[0].source = 1;
		assert(r.local_illumination(clear, far, 5, 5) == 0);
		far[0].source = 2;
		far[0].position.z = 12;
		assert(r.local_illumination(clear, far, 5, 5) == 0);
		const auto blocker = [](float z, uint32_t source) {
			return triangle{{-2, -2, z}, {2, -2, z}, {0, 2, z}, source};
		};
		const std::array before{blocker(8, 3)};
		const std::array behind{blocker(4, 3)};
		const std::array self{blocker(8, 1)};
		assert(r.local_illumination(bvh(before), lights, 5, 5) == 0);
		assert(r.local_illumination(bvh(behind), lights, 5, 5) == near);
		assert(r.local_illumination(bvh(self), lights, 5, 5) == near);
		assert(local_light_color(0x102030, 0) == 0x102030);
		assert(local_light_color(0x102030, 1) == 0x747238);
	}

	static void raytrace_receiver_only()
	{
		using namespace model1_raytrace;
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.set_raytrace_shadows(true);
		m.set_raytrace_reflections(true);
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
			game::object_effects effect;
			effect.raytrace_occluder = false;
			effect.surface = [](int, uint32_t, const std::array<float, 3> &, bool, game::surface_effects &surface) {
				surface.reflection = game::reflection_surface::water;
			};
			return effect;
		};
		const float object[] = {-2, -2, 8, 2, -2, 8, 0, 0, -1, 0, -2, 2, 8, 2, 2, 8};
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		std::copy(std::begin(object), std::end(object), poly);
		const uint32_t flags = 0x4901;
		std::memcpy(poly + 6, &flags, sizeof flags);
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		m.m_rt_collect = true;
		float depth = 0;
		m.push_object(0x40000, 0x800000, 1, depth, 1);
		assert(m.m_quadpt - m.m_quaddb.get() == 1);
		assert(m.m_rt_triangles.empty());
		assert(m.m_quaddb[0].rt_source == receiver_only_source);
		assert(m.m_quaddb[0].rt_reflection == RT_WATER);

		const std::array<glm::vec3, 4> points{{{-2, -2, 8}, {2, -2, 8}, {2, 2, 8}, {-2, 2, 8}}};
		const std::array<glm::vec2, 4> screen{{{40, 40}, {60, 40}, {60, 60}, {40, 60}}};
		const std::array<triangle, 1> occluders{{{{-10, -10, 5}, {10, -10, 5}, {0, 10, 5}, 42}}};
		const bvh scene(occluders);
		const receiver r(points, screen, {0, 0, -1}, receiver_only_source);
		assert(r.shadowed(scene, 50, 50));
		const auto reflected = r.reflected(scene, 50, 50);
		assert(reflected && reflected->source == 42);

		struct mock_gpu : gpu3d {
			const char *name() const override { return "receiver test"; }
			bool supports_raytrace_shadows() const override { return true; }
			bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, double *) override { return false; }
		} gpu;
		m.set_gpu3d(&gpu);
		m.set_gpu3d_on(true);
		bitmap_rgb32 bitmap;
		bitmap.allocate(496, 384);
		m.gpu3d_begin(bitmap);
		m.m_rt_triangles.assign(occluders.begin(), occluders.end());
		m.m_quadind[0] = &m.m_quaddb[0];
		m.record_quads(m.m_view.get(), 1);
		assert(m.m_rec_rt_indices.size() == 1 && m.m_rec_rt_indices[0] == 0);
		assert(m.m_rec_rt_receivers[0].source == receiver_only_source);
		assert(m.m_rec_rt_receivers[0].flags == (RT_WATER | RT_SHADOW));

		const float next_face[] = {0, 0, -1, 0, -2, 4, 8, 2, 4, 8};
		std::copy(std::begin(next_face), std::end(next_face), poly + 16);
		std::memcpy(poly + 16, &flags, sizeof flags);
		m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
			game::object_effects effect;
			effect.surface = [](int face, uint32_t, const std::array<float, 3> &, bool, game::surface_effects &surface) {
				if (face == 0) {
					surface.raytrace_occluder = false;
					surface.reflection = game::reflection_surface::water;
				}
			};
			return effect;
		};
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		m.m_rt_triangles.clear();
		m.push_object(0x40000, 0x800000, 2, depth, 1);
		assert(m.m_quadpt - m.m_quaddb.get() == 2);
		assert(m.m_rt_triangles.size() == 2);
		assert(m.m_quaddb[0].rt_source == receiver_only_source);
		assert(m.m_quaddb[0].rt_reflection == RT_WATER);
		assert(m.m_quaddb[1].rt_source == 0);
		assert(m.m_quaddb[1].rt_reflection == 0);

		model1::regions wingwar_regions{};
		wingwar_regions.title = game::id{"wingwar"};
		model1 wingwar(std::move(wingwar_regions));
		wingwar.m_view->translation[0] = wingwar.m_view->translation[4] = wingwar.m_view->translation[8] = 1;
		const auto *rom = wingwar.polygon_data(false);
		auto object_effect = [&](uint32_t texture, uint32_t polygon, uint32_t size) {
			return wingwar.m_gameplay.object(0, texture, polygon, size, rom);
		};
		assert(object_effect(0x46a75, 0xc6e0f, 8).raytrace_occluder);
		wingwar.set_aspect(16.0f / 9.0f);
		wingwar.m_wide_frame = true;
		for (const auto &[texture, polygon, size] : {
				std::tuple{0x46a75u, 0xc6e0fu, 8u}, std::tuple{0x46a68u, 0xc6d4du, 5u},
				std::tuple{0x46aabu, 0xc7ca2u, 20u}}) {
			const auto effect = object_effect(texture, polygon, size);
			assert(effect.point && effect.raytrace && !effect.raytrace_occluder);
		}
		assert(object_effect(0x46a75, 0xc6e0e, 8).raytrace_occluder);
	}

	static void raytrace_vr_surfaces()
	{
		const float object[] = {
			-2, -2, 8, 2, -2, 8,
			0, 0, -1, 0, -2, 2, 8, 2, 2, 8
		};
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.polygons.resize((0x12a822 + 16) * sizeof(uint32_t));
		std::memcpy(regions.polygons.data() + 0x12a822 * sizeof(uint32_t), object, sizeof object);
		std::memcpy(regions.polygons.data() + 0x49198 * sizeof(uint32_t), object, sizeof object);
		const uint32_t shadow_flags = 0x6901;
		std::memcpy(regions.polygons.data() + (0x12a822 + 6) * sizeof(uint32_t), &shadow_flags, sizeof shadow_flags);
		const uint32_t water_flags = 0x4901;
		std::memcpy(regions.polygons.data() + (0x49198 + 6) * sizeof(uint32_t), &water_flags, sizeof water_flags);
		model1 m(std::move(regions));
		m.set_raytrace_shadows(true);
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		const auto push = [&](uint32_t poly, uint32_t owner) {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			float depth = 0;
			m.push_object(0x40000, poly, 1, depth, owner);
			return m.m_quadpt - m.m_quaddb.get();
		};
		m.m_rt_collect = false;
		assert(push(0x12a822, 0x400d00) == 1);
		m.m_rt_collect = true;
		assert(push(0x12a822, 0x400d00) == 0);

		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		std::copy(std::begin(object), std::end(object), poly);
		std::memcpy(poly + 6, &shadow_flags, sizeof shadow_flags);
		assert(push(0x800000, 0x400d00) == 1);
		const float *rom = reinterpret_cast<const float *>(m.polygon_rom().data());
		for (bool shadows : {false, true}) for (bool collect : {false, true}) {
			m.set_raytrace_shadows(shadows);
			for (uint32_t model : {0x12a822u, 0x12a927u, 0x12a978u}) {
				auto effect = game::vr::video_effects(m, 0x400d00, model, rom);
				for (uint32_t flags : {0x4901u, 0x6901u}) {
					game::surface_effects surface{0};
					effect.surface(0, flags, {0, -1, 0}, collect, surface);
					assert(surface.hidden == (shadows && collect && model != 0x12a978 && (flags & 0x2000)));
				}
			}
			auto effect = game::vr::video_effects(m, 0x400d00, 0x12a927, poly);
			game::surface_effects surface{0};
			effect.surface(0, 0x6901, {0, -1, 0}, collect, surface);
			assert(!surface.hidden);
		}
		m.set_raytrace_shadows(true);
		const uint32_t opaque_flags = 0x4901;
		std::memcpy(poly + 6, &opaque_flags, sizeof opaque_flags);
		for (uint16_t pen : {0x28c, 0x28d, 0x28e, 0x28f, 0x2b2, 0x2b3, 0x361, 0x362}) {
			m.m_tgp_ram[0] = pen;
			assert(push(0x800000, 1) == 1);
			assert(m.m_quaddb[0].rt_source == UINT32_MAX && m.m_rt_triangles.empty());
		}
		m.set_raytrace_reflections(true);
		for (uint16_t pen : {0x23d, 0x23e, 0x243, 0x24e, 0x24f, 0x2b0, 0x344,
				0x28c, 0x28d, 0x28e, 0x28f, 0x2b2, 0x2b3, 0x361, 0x362}) {
			m.m_tgp_ram[0] = pen;
			assert(push(0x800000, 1) == 1 && m.m_rt_triangles.size() == 2);
			const bool skid = (pen >= 0x28c && pen <= 0x28f) || (pen >= 0x2b2 && pen <= 0x2b3) ||
				(pen >= 0x361 && pen <= 0x362);
			assert(m.m_quaddb[0].rt_shadow == !skid);
			for (const auto &triangle : m.m_rt_triangles) assert(triangle.reflection_decal);
			assert(m.m_quaddb[0].p[0]->z == 8);
			assert(std::fabs(m.m_rt_triangles[0].a.z - 7.998f) < 1e-5f);
			const model1_raytrace::bvh markings(m.m_rt_triangles);
			assert(!markings.occluded({0, 0, 0}, {0, 0, 1}, UINT32_MAX));
			auto layered = m.m_rt_triangles;
			for (auto triangle : m.m_rt_triangles) {
				triangle.a.z = triangle.b.z = triangle.c.z = 8;
				triangle.source = 99;
				triangle.reflection_decal = false;
				layered.push_back(triangle);
			}
			const auto hit = model1_raytrace::bvh(layered).nearest({0, 0, 0}, {0, 0, 1}, UINT32_MAX);
			assert(hit && hit->source == m.m_quaddb[0].rt_source);
		}
		for (bool reflections : {false, true}) {
			m.set_raytrace_reflections(reflections);
			for (uint16_t pen : {0x23d, 0x23e, 0x243, 0x24e, 0x24f, 0x25d, 0x2ad, 0x2ae, 0x2b0, 0x344, 0x35b}) {
				m.m_tgp_ram[0] = pen;
				assert(push(0x800000, 1) == 1 && m.m_rt_triangles.size() == 2);
				const auto &q = m.m_quaddb[0];
				assert(q.rt_shadow && q.rt_source != UINT32_MAX);
				for (const auto &triangle : m.m_rt_triangles) assert(triangle.reflection_decal);
				std::array<glm::vec3, 4> points;
				std::array<glm::vec2, 4> screen;
				for (int k = 0; k < 4; k++) {
					points[k] = {q.p[k]->x, q.p[k]->y, q.p[k]->z};
					screen[k] = {q.p[k]->fx, q.p[k]->fy};
				}
				const model1_raytrace::receiver receiver(points, screen, {0, 0, -1}, q.rt_source, {},
					q.rt_shadow_support_bias);
				auto scene = m.m_rt_triangles;
				// Coplanar asphalt must not shadow the paint, but a separate occluder must.
				scene.push_back({{-2, -2, 8}, {2, -2, 8}, {0, 2, 8}, 99});
				assert(!receiver.shadowed(model1_raytrace::bvh(scene), 248, 192));
				scene.back().a.z = scene.back().b.z = scene.back().c.z = 7.8f;
				assert(receiver.shadowed(model1_raytrace::bvh(scene), 248, 192));
				scene.back().shadow_support = true;
				const model1_raytrace::bvh support_scene(scene);
				assert(!receiver.shadowed(support_scene, 248, 192));
				const model1_raytrace::receiver ordinary(points, screen, {0, 0, -1}, q.rt_source);
				assert(ordinary.shadowed(support_scene, 248, 192));
				const std::array<model1_raytrace::local_light, 1> lights{{{{0, 0, 4}, 100}}};
				assert(receiver.local_illumination(support_scene, lights, 248, 192) > 0);
				assert(ordinary.local_illumination(support_scene, lights, 248, 192) == 0);
				std::vector<gpu3d_rt_node> nodes;
				std::vector<gpu3d_rt_triangle> triangles;
				support_scene.append_gpu(nodes, triangles);
				assert(std::any_of(triangles.begin(), triangles.end(), [](const auto &t) {
					return t.source == 99 && (t.colour & RT_SHADOW_SUPPORT);
				}));
				assert(receiver.gpu_data(0).shadow_support_bias == 0.25f);
				scene.back().a.z = scene.back().b.z = scene.back().c.z = 7.5f;
				assert(receiver.shadowed(model1_raytrace::bvh(scene), 248, 192));
				scene.push_back({{-2, -2, 4}, {2, -2, 4}, {0, 2, 4}, 100});
				assert(receiver.shadowed(model1_raytrace::bvh(scene), 248, 192));
			}
		}
		m.set_raytrace_reflections(false);
		m.m_tgp_ram[0] = 0x28e;
		assert(push(0x800000, 0x400d00) == 1);
		assert(m.m_quaddb[0].rt_shadow);
		assert(m.m_quaddb[0].rt_source != UINT32_MAX && m.m_rt_triangles.size() == 2);
		poly[7] = 1; poly[8] = 0;
		assert(push(0x800000, 1) == 1);
		assert(m.m_quaddb[0].rt_shadow);
		assert(m.m_quaddb[0].rt_source != UINT32_MAX && m.m_rt_triangles.size() == 2);
		poly[7] = 0; poly[8] = -1;
		for (uint16_t pen : {0x23f, 0x28b, 0x290, 0x2af, 0x2b1, 0x2b4, 0x360, 0x363}) {
			m.m_tgp_ram[0] = pen;
			assert(push(0x800000, 1) == 1);
			assert(m.m_quaddb[0].rt_source != UINT32_MAX && m.m_rt_triangles.size() == 2);
		}
		m.m_tgp_ram[0] = 0x344;
		assert(push(0x800000, 0) == 1);
		assert(m.m_quaddb[0].rt_shadow && m.m_rt_triangles.size() == 2);
		m.m_tgp_ram[0] = 0x242;
		assert(push(0x800000, 1) == 1);
		assert(m.m_quaddb[0].rt_source != UINT32_MAX && m.m_rt_triangles.size() == 2);
		for (uint16_t pen : {0x23e, 0x243, 0x25d, 0x2ad, 0x2ae, 0x35b}) {
			m.m_tgp_ram[0] = pen;
			poly[7] = 0; poly[8] = -1;
			assert(push(0x800000, 0x400d00) == 1);
			assert(m.m_quaddb[0].rt_source != UINT32_MAX && m.m_rt_triangles.size() == 2);
			poly[7] = 1; poly[8] = 0;
			assert(push(0x800000, 1) == 1);
			assert(m.m_quaddb[0].rt_source != UINT32_MAX && m.m_rt_triangles.size() == 2);
		}
		m.set_raytrace_reflections(true);
		m.m_tgp_ram[0] = 0x315;
		assert(push(0x49198, 1) == 1);
		assert(m.m_quaddb[0].rt_reflection == RT_WATER);
		poly[7] = 0; poly[8] = -1;
		assert(push(0x800000, 1) == 1);
		assert(m.m_quaddb[0].rt_reflection == 0);
		for (uint32_t owner : {1u, 0x400d00u})
			for (const std::array<float, 3> normal : {std::array<float, 3>{0, -1, 0}, {1, 0, 0}}) {
				auto effect = game::vr::video_effects(m, owner, 0x49198, rom);
				game::surface_effects surface{0x242};
				effect.surface(0, opaque_flags, normal, true, surface);
				assert(surface.shadow_support == (owner == 1 && normal[1] < 0));
			}
		m.m_gameplay.object = {};
		assert(push(0x49198, 1) == 1);
		assert(m.m_quaddb[0].rt_reflection == 0);
	}

	static void raytrace_vr_late_car_reflections()
	{
		const float object[] = {
			-2, -2, 8, 2, -2, 8,
			0, 0, -1, 0, -2, 2, 8, 2, 2, 8
		};
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.maincpu.resize(0x1000000);
		regions.polygons.resize((0x9080 + 16) * sizeof(uint32_t));
		const uint32_t descriptor = 0x200000, polygon = 0x9000;
		std::memcpy(regions.maincpu.data() + 0xfcd395 + 15 * 32 + 12, &descriptor, sizeof descriptor);
		std::memcpy(regions.maincpu.data() + descriptor, &polygon, sizeof polygon);
		const auto write_rom = [&](uint32_t address, uint32_t value) {
			std::memcpy(regions.maincpu.data() + address, &value, sizeof value);
		};
		write_rom(0xfcd195 + 3 * 32 + 8, 0x200010);
		write_rom(0x200010, 0x9020);
		write_rom(0xfcd195 + 3 * 32 + 16, 0x200020);
		write_rom(0x200020, 0x9040);
		write_rom(0x200024, 0x40010);
		write_rom(0xfcd195 + 8, 0x200030);
		write_rom(0x200030, 0x9060);
		write_rom(0x200034, 0x40020);
		const uint32_t flags = 0x4901;
		for (uint32_t address : {0x9000, 0x9020, 0x9060, 0x9080}) {
			std::memcpy(regions.polygons.data() + address * sizeof(uint32_t), object, sizeof object);
			std::memcpy(regions.polygons.data() + (address + 6) * sizeof(uint32_t), &flags, sizeof flags);
		}
		const float nose_normal[] = {0, -0.97f, -0.23f};
		std::memcpy(regions.polygons.data() + (0x9020 + 7) * sizeof(uint32_t), nose_normal, sizeof nose_normal);
		model1 m(std::move(regions));
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.set_raytrace_reflections(true);
		m.m_rt_collect = true;
		const auto reflect = [&](uint32_t owner, uint16_t pen, uint32_t polygon = 0x9000) {
			m.m_tgp_ram[0] = pen;
			m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
			m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			float depth = 0;
			m.push_object(0x40000, polygon, 1, depth, owner);
			assert(m.m_quadpt - m.m_quaddb.get() == 1);
			return m.m_quaddb[0].rt_reflection == RT_CAR;
		};
		for (uint32_t owner : {0x400f80u, 0x403280u}) {
			for (uint16_t pen : {0x1f, 0x104, 0x106, 0x107, 0x108, 0x109, 0x10a,
					0x10b, 0x10c, 0x10d, 0x10e, 0x10f, 0x07, 0x08, 0x13, 0x1f0})
				assert(reflect(owner, pen));
			for (uint16_t pen : {0x00, 0x0d, 0x6b, 0xdd, 0x105, 0x110})
				assert(!reflect(owner, pen));
			assert(!reflect(owner, 0x104, 0x9020));
		}
		assert(!reflect(0x400d01, 0x104));
		assert(!reflect(0x403500, 0x104));
		m.write32(0x501320, 0x400d00);
		m.write8(0x40dca2, 3);
		m.m_tgp_ram[0x11] = 0x08;
		m.m_tgp_ram[0x20] = 0x02;
		assert(reflect(0x400d00, 0x08, 0x9020));
		assert(m.m_quaddb[0].rt_reflection_normal == glm::vec3(0, -1, 0));
		const auto nose_effect = m.m_gameplay.object(0x400d00, 0x40000, 0x9020, 1,
			reinterpret_cast<const float *>(m.polygon_rom().data()));
		game::surface_effects nose{0x08};
		nose_effect.surface(0, flags, {0, -0.97f, -0.23f}, true, nose);
		assert(nose.reflection_normal && (*nose.reflection_normal)[1] == -1);
		game::surface_effects nose_side{0x08};
		nose_effect.surface(0, flags, {0.5f, -0.8f, -0.2f}, true, nose_side);
		assert(!nose_side.reflection_normal);
		const auto other_car = m.m_gameplay.object(0x400f80, 0x40000, 0x9020, 1,
			reinterpret_cast<const float *>(m.polygon_rom().data()));
		game::surface_effects other_nose{0x08};
		other_car.surface(0, flags, {0, -0.97f, -0.23f}, true, other_nose);
		assert(!other_nose.reflection_normal);
		for (uint16_t pen : {0x02, 0x08, 0x13, 0x1f, 0x104})
			assert(!reflect(0x400d00, pen, 0x9080));
		auto original_object = m.m_gameplay.object;
		m.m_gameplay.object = {};
		assert(!reflect(0x400f80, 0x104));
		m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
			game::object_effects effect;
			effect.surface = [](int, uint32_t, const std::array<float, 3> &, bool, game::surface_effects &surface) {
				if ((surface.material & 0x3ff) == 0xdd) surface.reflection = game::reflection_surface::paint;
			};
			return effect;
		};
		assert(reflect(0x400f80, 0xdd));
		assert(!reflect(0x400f80, 0x1f));
		m.m_gameplay.object = std::move(original_object);
	}

	static void raytrace_vr_car_reflections_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.reset();
		// Boot through the first attract race so the arcade has uploaded its materials.
		for (int frame = 0; frame < 300; frame++) m.run_frame();
		assert(game::vr::in_attract_mode(m));
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		std::fill(std::begin(m.m_view->translation), std::end(m.m_view->translation), 0);
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->translation[9] = 30;
		m.m_view->translation[10] = 30;
		m.m_view->translation[11] = 100;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.set_raytrace_reflections(true);
		m.m_rt_collect = true;
		const std::set<uint16_t> paint{0x02, 0x07, 0x08, 0x13, 0x1f, 0x104,
			0x106, 0x107, 0x108, 0x109, 0x10a, 0x10b, 0x10c, 0x10d, 0x10e, 0x10f, 0x1f0};
		for (int i = 1; i < 16; i++) {
			for (int field : {0, 4, 12, 16}) {
				const uint32_t descriptor = m.read32(0xfcd395 + i * 32 + field);
				const uint32_t polygon = m.read32(descriptor);
				uint32_t texture = m.read32(descriptor + 4);
				std::vector<uint16_t> pens;
				for (uint32_t face = 0; face < 5500; face++) {
					const uint32_t flags = reinterpret_cast<const uint32_t *>(m.m_regions.polygons.data())[polygon + 6 + face * 10];
					if (!(flags & 3)) break;
					if (flags & 0x1000) texture++;
					if (((flags >> 8) & 3) && !(flags & 0x2000))
						pens.push_back(m.texture_word(texture - 0x40000) & 0x3ff);
				}
				m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
				m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
				m.m_rt_triangles.clear();
				float depth = 0;
				m.push_object(m.read32(descriptor + 4), polygon, 5500, depth, 0x400d00 + i * 0x280);
				int painted = 0;
				for (auto *quad = m.m_quadbase; quad < m.m_quadpt; quad++) {
					assert(quad->rt_source < pens.size());
					const bool expected = paint.contains(pens[quad->rt_source]);
					assert((quad->rt_reflection == RT_CAR) == expected);
					painted += expected;
				}
				assert(painted > 0);
			}
		}
		m.write32(0x501320, 0x400d00);
		const auto *words = reinterpret_cast<const uint32_t *>(m.m_regions.polygons.data());
		const auto *geometry = reinterpret_cast<const float *>(m.m_regions.polygons.data());
		game::vr::set_player_model_rivals(m, true);
		int multicolour_bodies = 0;
		for (int row = 1; row < 16; row++)
			for (int field : {0, 4, 12}) {
				const uint32_t descriptor = m.read32(0xfcd395 + row * 32 + field);
				const uint32_t target = m.read32(0xfcd195 + 5 * 32 + (field == 12 ? 12 : 4));
				const uint32_t near = m.read32(0xfcd395 + row * 32 + 4);
				const uint32_t source_polygon = m.read32(near);
				uint32_t source_texture = m.read32(near + 4);
				std::set<uint16_t> source_pens, imported_pens;
				for (uint32_t face = 0; ; face++) {
					const uint32_t flags = words[source_polygon + 6 + face * 10];
					if (!(flags & 3)) break;
					if (flags & 0x1000) source_texture++;
					const uint16_t pen = m.texture_word(source_texture - 0x40000) & 0x3ff;
					if (((flags >> 8) & 3) && !(flags & 0x2000) && game::vr::car_paint(pen, 0xffff, true))
						source_pens.insert(pen);
				}
				uint32_t texture = m.read32(descriptor + 4), polygon = m.read32(descriptor), size = 5500;
				const uint32_t owner = 0x400d00 + row * 0x280;
				m.m_gameplay.object_model(owner, texture, polygon, size);
				assert(polygon == m.read32(target) && texture == m.read32(target + 4) && size == 0);
				const auto effect = m.m_gameplay.object(owner, texture, polygon, size, geometry);
				assert(effect.surface);
				int remapped_faces = 0;
				for (uint32_t face = 0; ; face++) {
					const uint32_t flags = words[polygon + 6 + face * 10];
					if (!(flags & 3)) break;
					if (flags & 0x1000) texture++;
					const uint16_t pen = m.texture_word(texture - 0x40000) & 0x3ff;
					game::surface_effects surface{uint16_t(0xa000 | pen)};
					effect.surface(face, flags, {0, -1, 0}, true, surface);
					if (!((flags >> 8) & 3) || (flags & 0x2000) ||
						(pen != 0x1e6 && pen != 0x13 && pen != 0x1f)) {
						assert(surface.material == (0xa000 | pen));
						continue;
					}
					assert((surface.material & 0xfc00) == 0xa000);
					assert(source_pens.contains(surface.material & 0x3ff));
					assert(surface.reflection == game::reflection_surface::paint);
					imported_pens.insert(surface.material & 0x3ff);
					remapped_faces++;
				}
				assert(remapped_faces > 0);
				if (imported_pens.size() > 2) multicolour_bodies++;
			}
		assert(multicolour_bodies > 0);
		for (int row : {1, 15})
			for (int field : {0, 4, 12})
				for (bool cockpit : {false, true}) {
					model1::replay_camera camera;
					camera.owner = 0x400d00 + row * 0x280;
					camera.cockpit = cockpit;
					m.m_replay_camera = camera;
					const uint32_t descriptor = m.read32(0xfcd395 + row * 32 + field);
					const uint32_t target = m.read32(0xfcd195 + 5 * 32 + (cockpit ? 8 : 4));
					uint32_t texture = m.read32(descriptor + 4), polygon = m.read32(descriptor), size = 5500;
					m.m_gameplay.object_model(camera.owner, texture, polygon, size);
					assert(polygon == m.read32(target) && texture == m.read32(target + 4) && size == 0);
					const uint32_t player_body = m.read32(m.read32(0x400d00 + 0x18));
					polygon = player_body;
					assert(m.m_gameplay.replay_camera_model(0x400d00, texture, polygon, size));
					assert(polygon == player_body);
				}
		{
			model1::replay_camera camera;
			camera.owner = 0x400f80;
			m.m_replay_camera = camera;
			m.m_replay_camera_available.store(true);
			m.write16(camera.owner + 0xe5, 0);
			m.write16(camera.owner + 0xe9, 0);
			m.write16(camera.owner + 0xb4, 0);
			m.write16(camera.owner + 0x191, 0);
			m.write32(camera.owner, 0x80000000);
			const uint32_t body = m.read32(m.read32(camera.owner + 0xa8));
			for (int steering : {-0x800, 0, 0x800}) {
				m.write16(camera.owner + 0x162, uint16_t(steering));
				const auto hash = input_replay::ram_hash(m);
				const auto parts = m.m_gameplay.replay_camera_parts(camera.owner, body);
				assert(parts.size() == 4);
				const float angle = -steering * 2 * (2 * 3.14159265358979323846f / 65536);
				constexpr std::array<uint32_t, 4> descriptors{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};
				for (int wheel = 0; wheel < 4; ++wheel) {
					const uint32_t descriptor = descriptors[wheel];
					assert(parts[wheel].polygon == m.read32(descriptor));
					assert(parts[wheel].texture == m.read32(descriptor + 4));
					const auto &pose = *parts[wheel].transform;
					assert(std::fabs(pose[0] - (wheel < 2 ? std::cos(angle) : 1.2f)) < 1e-5f);
					assert(std::fabs(pose[2] - (wheel < 2 ? std::sin(angle) : 0)) < 1e-5f);
					for (int axis = 0; axis < 3; ++axis)
						assert(pose[9 + axis] == std::bit_cast<float>(m.read32(0xfd3856 + wheel * 12 + axis * 4)));
				}
				assert(input_replay::ram_hash(m) == hash);
				assert(m.m_gameplay.replay_camera_parts(camera.owner, parts.front().polygon).empty());
			}
			m.write16(camera.owner + 0x162, 0);
			m.write16(camera.owner + 0xb4, 0x4000);
			const auto spinning = m.m_gameplay.replay_camera_parts(camera.owner, body);
			assert(std::fabs((*spinning.front().transform)[4]) < 1e-5f);
			assert(std::fabs((*spinning.front().transform)[5] + 1) < 1e-5f);
			assert(std::fabs((*spinning.back().transform)[5] + 1) < 1e-5f);
			game::vr::set_player_model_rivals(m, false);
			assert(m.m_gameplay.replay_camera_parts(camera.owner, body).empty());
			game::vr::set_player_model_rivals(m, true);
			m.write16(camera.owner + 0x191, 1);
			m.write32(camera.owner, 0x80000000 | (1u << 20));
			const auto damaged = m.m_gameplay.replay_camera_parts(camera.owner, body);
			assert(damaged.size() == 3 && (*damaged.back().transform)[0] == 1);
			m.write32(camera.owner, 0x80000000 | (1u << 20) | (1u << 19));
			assert(m.m_gameplay.replay_camera_parts(camera.owner, body).size() == 2);
			m.write32(camera.owner, 0x80000000 | (1u << 20) | (1u << 19) | (1u << 18));
			const auto remaining = m.m_gameplay.replay_camera_parts(camera.owner, body);
			assert(remaining.size() == 1 && remaining.front().polygon == m.read32(0x2e05e0));
			m.write32(camera.owner, 0x80000000 | (1u << 20) | (1u << 19) | (1u << 18) | (1u << 17));
			assert(m.m_gameplay.replay_camera_parts(camera.owner, body).empty());
			for (uint32_t owner : {0x400d00u, 0x400f80u}) {
				game::vr::set_player_model_rivals(m, owner != 0x400d00);
				camera.owner = owner == 0x400d00 ? 0 : owner;
				camera.cockpit = true;
				m.m_replay_camera = camera;
				m.write32(owner, 0x80000000);
				m.write16(owner + 0x191, 0);
				m.write8(owner + 0x1ac, 6);
				m.write8(owner + 4, 1);
				m.write8(0x40d833, 2);
				for (int input : {-32, 0, 32}) {
					m.write32(0x501060, uint32_t(camera.owner ? -input : input));
					m.write16(owner + 0x10d, uint16_t(input * 256));
					m.write16(owner + 0x10f, 0x1234);
					const auto hash = input_replay::ram_hash(m);
					const auto cockpit = m.m_gameplay.replay_camera_parts(owner, m.read32(m.read32(owner + 0x18)));
					assert(cockpit.size() == (camera.owner ? 13 : 9));
					const float angle = input * 128 * (2 * 3.14159265358979323846f / 65536);
					const auto &wheel = cockpit.front();
					assert(wheel.polygon == m.read32(0x2e0740));
					assert(std::fabs((*wheel.transform)[0] - std::cos(angle)) < 1e-5f);
					assert(std::fabs((*wheel.transform)[1] + std::sin(angle)) < 1e-5f);
					assert(cockpit[2].polygon == m.read32(m.read32(0xfd49c1 + 6 * 4)));
					assert(cockpit[4].polygon == m.read32(m.read32(0xfd49c1 + 7 * 4)));
					for (int dial = 0; dial < 3; ++dial) {
						const auto &part = cockpit[6 + dial];
						const uint32_t descriptor = std::array<uint32_t, 3>{0x2e0780, 0x2e0790, 0x2e07b0}[dial];
						assert(part.polygon == m.read32(descriptor));
						assert(part.texture == m.read32(descriptor + 4));
						assert((*part.transform)[9] == 0);
						assert(((*part.transform)[10] == std::array<float, 3>{0.397f, 0.402f, 0.4f}[dial]));
						assert(((*part.transform)[11] == std::array<float, 3>{0.97f, 0.96f, 0.95f}[dial]));
					}
					assert(input_replay::ram_hash(m) == hash);
				}
			}
			for (const auto &[rpm, expected] : std::array<std::pair<uint32_t, int>, 4>{{
				{0, 0x4000}, {6000, 0x4000}, {10000, 0x8aa6}, {20000, 0xff56}
			}}) {
				m.write32(camera.owner + 0x15e, rpm);
				const auto hash = input_replay::ram_hash(m);
				const auto cockpit = m.m_gameplay.replay_camera_parts(camera.owner, m.read32(m.read32(camera.owner + 0x18)));
				const auto &needle = *cockpit[8].transform;
				const float angle = int16_t(expected) * (2 * 3.14159265358979323846f / 65536);
				assert(std::fabs(needle[0] - std::cos(angle)) < 1e-5f);
				assert(std::fabs(needle[1] + std::sin(angle)) < 1e-5f);
				assert(input_replay::ram_hash(m) == hash);
			}
			m.write8(0x40d833, 0);
			m.write32(camera.owner + 0x15e, 20000);
			for (const auto &[distance, expected] : std::array<std::pair<float, int>, 6>{{
				{0, 0x4000}, {100, 0xff56}, {0.4f, 0x713f}, {2.7f, 0xe019}, {-2.7f, 0xe019}, {1, 0xdcbc}
			}}) {
				m.write32(camera.owner + 0x44, std::bit_cast<uint32_t>(distance));
				const auto hash = input_replay::ram_hash(m);
				const auto cockpit = m.m_gameplay.replay_camera_parts(camera.owner, m.read32(m.read32(camera.owner + 0x18)));
				const auto &needle = *cockpit[8].transform;
				const float angle = int16_t(expected) * (2 * 3.14159265358979323846f / 65536);
				assert(std::fabs(needle[0] - std::cos(angle)) < 1e-5f);
				assert(std::fabs(needle[1] + std::sin(angle)) < 1e-5f);
				assert(input_replay::ram_hash(m) == hash);
			}
			m.write32(camera.owner + 0x44, std::bit_cast<uint32_t>(2.0f));
			for (const auto &[heading, previous] : std::array<std::pair<uint16_t, uint16_t>, 4>{{
				{0, 128}, {0, 0}, {128, 0}, {0x8040, 0x7fc0}
			}}) {
				m.write16(camera.owner + 0x2c, heading);
				m.write16(camera.owner + 0x6a, heading);
				m.write16(camera.owner + 0xe7, 0x200);
				m.write16(camera.owner + 0x4e, uint16_t(previous + 0x200));
				const auto hash = input_replay::ram_hash(m);
				const auto parts = m.m_gameplay.replay_camera_parts(camera.owner, m.read32(m.read32(camera.owner + 0x18)));
				const float yaw = int16_t(heading - previous) * (2 * 3.14159265358979323846f / 65536);
				const int turn = int(std::lround(-4 * std::atan(2.87f * yaw / 2) * (65536 / (2 * 3.14159265358979323846f))));
				const float angle = turn * (2 * 3.14159265358979323846f / 65536);
				assert(std::fabs((*parts.front().transform)[0] - std::cos(angle)) < 1e-5f);
				assert(std::fabs((*parts.front().transform)[1] + std::sin(angle)) < 1e-5f);
				assert(std::fabs((*parts[2].transform)[1] - (*parts.front().transform)[1]) < 1e-5f);
				assert(input_replay::ram_hash(m) == hash);
			}
			m.write32(camera.owner + 0x44, std::bit_cast<uint32_t>(0.00001f));
			const auto full_lock = m.m_gameplay.replay_camera_parts(camera.owner, m.read32(m.read32(camera.owner + 0x18)));
			assert(std::fabs((*full_lock.front().transform)[0]) < 1e-5f);
			assert(std::fabs((*full_lock.front().transform)[1] - 1) < 1e-5f);
			m.write32(camera.owner + 0x44, 0);
			const auto stopped = m.m_gameplay.replay_camera_parts(camera.owner, m.read32(m.read32(camera.owner + 0x18)));
			assert((*stopped.front().transform)[0] == 1 && (*stopped.front().transform)[1] == 0);
			m.m_replay_camera.reset();
		}
		game::vr::set_player_model_rivals(m, false);
		int sky_blue_paint = 0, sky_blue_accent = 0, sky_blue_chassis = 0;
		int black_paint = 0, black_chassis = 0;
		for (int color = 0; color < 8; color++) {
			m.write8(0x40dca2, uint8_t(color));
			const uint32_t livery = 0xfcd195 + color * 32;
			for (int field : {0, 4, 8, 12, 16}) {
				const uint32_t descriptor = m.read32(livery + field);
				const auto effect = m.m_gameplay.object(0x400d00, m.read32(descriptor + 4),
					m.read32(descriptor), 0, reinterpret_cast<const float *>(m.polygon_rom().data()));
				assert(effect.surface);
				const uint32_t reference = m.read32(0xfcd195 + field);
				uint32_t texture = m.read32(descriptor + 4);
				uint32_t reference_texture = m.read32(reference + 4);
				const uint32_t polygon = m.read32(descriptor), reference_polygon = m.read32(reference);
				int painted = 0, unpainted = 0, nose_top = 0;
				for (uint32_t face = 0; face < 5500; face++) {
					const uint32_t flags = words[polygon + 6 + face * 10];
					const uint32_t reference_flags = words[reference_polygon + 6 + face * 10];
					assert(bool(flags & 3) == bool(reference_flags & 3));
					if (!(flags & 3)) break;
					if (flags & 0x1000) texture++;
					if (reference_flags & 0x1000) reference_texture++;
					if (!((flags >> 8) & 3) || (flags & 0x2000)) continue;
					const uint16_t pen = m.texture_word(texture - 0x40000) & 0x3ff;
					const uint16_t ref = m.texture_word(reference_texture - 0x40000) & 0x3ff;
					const bool expected = ref == 0x02 || ref == 0x13 || ref == 0x1f || ref == 0x18a;
					game::surface_effects surface{pen};
					const std::array<float, 3> normal{geometry[polygon + 7 + face * 10],
						geometry[polygon + 8 + face * 10], geometry[polygon + 9 + face * 10]};
					effect.surface(face, flags, normal, true, surface);
					assert((surface.reflection == game::reflection_surface::paint) == expected);
					if (field == 8 && expected && normal[1] < -0.95f && normal[2] < -0.15f) {
						assert(surface.reflection_normal.has_value());
						nose_top++;
					}
					if (color == 6 && pen == 0x1dc && expected) sky_blue_paint++;
					if (color == 6 && field == 4 && pen == 0x063) (expected ? sky_blue_accent : sky_blue_chassis)++;
					if (color == 4 && field == 0 && pen == 0x0e4) (expected ? black_paint : black_chassis)++;
					(expected ? painted : unpainted)++;
				}
				assert(painted > 0 && (field == 16 || unpainted > 0));
				if (field == 8) assert(nose_top > 0);
			}
		}
		assert(sky_blue_paint > 0 && sky_blue_accent > 0 && sky_blue_chassis > 0);
		assert(black_paint > 0 && black_chassis > 0);
		const uint32_t standalone = m.read32(0xfcd395 + 8);
		const auto standalone_effect = m.m_gameplay.object(0x400d00, m.read32(standalone + 4),
			m.read32(standalone), 0, reinterpret_cast<const float *>(m.polygon_rom().data()));
		game::surface_effects default_nose{0xf4};
		standalone_effect.surface(15, 0x4901, {0, -0.967156f, -0.254183f}, true, default_nose);
		assert(default_nose.reflection == game::reflection_surface::paint && default_nose.reflection_normal);
		for (uint32_t wheel : {0x128975u, 0x129ad5u, 0x12a579u}) {
			const auto effect = m.m_gameplay.object(0x400d00, 0x40000, wheel, 0,
				reinterpret_cast<const float *>(m.polygon_rom().data()));
			assert(effect.surface);
			for (uint16_t pen : {0x02, 0x07, 0x08, 0x13, 0x1f, 0x104, 0x1dc}) {
				game::surface_effects surface{pen};
				effect.surface(0, 0x4901, {0, -1, 0}, true, surface);
				assert(surface.reflection == game::reflection_surface::none);
			}
		}
	}

	static void raytrace_stand_seating()
	{
		const float object[] = {
			-2, -0.63f, 8, 2, 0.63f, 8,
			0, 0.3004f, -0.9538f, 0, -2, -0.63f, 12, 2, 0.63f, 12
		};
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.polygons.resize((0x1c2f6 + 16) * sizeof(uint32_t));
		for (uint32_t address : {0x8168, 0x101c0, 0x16210, 0x1c2f6, 0x19a6}) {
			std::memcpy(regions.polygons.data() + address * sizeof(uint32_t), object, sizeof object);
			const uint32_t flags = 0x4901;
			std::memcpy(regions.polygons.data() + (address + 6) * sizeof(uint32_t), &flags, sizeof flags);
		}
		model1 m(std::move(regions));
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.set_raytrace_reflections(true);
		m.m_view->lightparams[0].a = 1;
		for (int c = 0; c < 32; ++c)
			for (int channel : {0, 0x2000, 0x4000})
				m.m_color_xlat[(c << 8) | 0x3f | channel] = c << 3;
		for (const auto [pen, raw] : {std::pair{0x21b, 0xace4}, {0x21c, 0x9231},
				{0x21d, 0xc5c4}, {0x21e, 0x9129}, {0x21f, 0x99c9}, {0x220, 0xa400}, {0x221, 0xc630}})
			m.m_paletteram16[0x1000 | pen] = raw;
		const auto colour = [&](uint32_t address, uint16_t pen, uint32_t owner = 1, bool offscreen = false) {
			m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
			m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			m.m_view->translation[9] = offscreen ? 200 : 0;
			m.m_tgp_ram[0] = pen;
			float depth = 0;
			m.push_object(0x40000, address, 1, depth, owner);
			assert(m.m_rt_triangles.size() == (m.m_rt_collect ? 2 : 0));
			if (offscreen) {
				assert(m.m_quadpt == m.m_quadbase);
				return m.m_rt_triangles[0].color;
			}
			assert(m.m_quadpt - m.m_quadbase == 1);
			if (m.m_rt_collect) assert(m.m_rt_triangles[0].color == uint32_t(m.m_quadbase[0].col));
			return uint32_t(m.m_quadbase[0].col);
		};
		m.m_rt_collect = true;
		for (uint32_t address : {0x8168, 0x101c0, 0x16210, 0x1c2f6})
			for (const auto [shaded, exposed] : {std::pair{0x21b, 0x21d}, {0x21e, 0x21c}}) {
				m.set_raytrace_shadows(false);
				const uint32_t original = colour(address, shaded);
				m.set_raytrace_shadows(true);
				const uint32_t expected = colour(address, exposed);
				assert(expected != original && colour(address, shaded) == expected);
				assert(colour(address, shaded, 0x400d00) == original);
				assert(colour(0x19a6, shaded) == original);
				m.m_rt_collect = false;
				assert(colour(address, shaded) == original);
				m.m_rt_collect = true;
				const uint32_t offscreen = colour(address, exposed, 1, true);
				assert(colour(address, shaded, 1, true) == offscreen);
			}
		for (uint16_t pen : {0x21c, 0x21d, 0x21f, 0x220, 0x221}) {
			m.set_raytrace_shadows(false);
			const uint32_t original = colour(0x16210, pen);
			m.set_raytrace_shadows(true);
			assert(colour(0x16210, pen) == original);
		}
	}

	static void road_marking_depth()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.set_raytrace_shadows(true);
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		const float road[] = {
			-2, 0, 8, 2, 0, 8,
			0, 0, -1, 0, -2, 0, 18, 2, 0, 18
		};
		std::copy(std::begin(road), std::end(road), poly);
		std::copy(std::begin(road), std::end(road), poly + 16);
		const uint32_t flags = 0x4901;
		std::memcpy(poly + 6, &flags, sizeof flags);
		std::memcpy(poly + 22, &flags, sizeof flags);
		for (int vertex : {1, 4, 11, 14}) poly[16 + vertex] = -0.02f;
		m.m_tgp_ram[0] = 0x400 | 0x242;
		const auto push = [&](uint32_t owner = 1) {
			m.m_pointpt = m.m_pointbase = m.m_pointdb.get();
			m.m_quadpt = m.m_quadbase = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			float depth = 0;
			m.push_object(0x40000, 0x800000, 1, depth, 1);
			m.push_object(0x40001, 0x800010, 1, depth, owner);
			assert(m.m_quadpt - m.m_quadbase == 2);
			const auto &mark = m.m_quadbase[1];
			const float geometric_depth = std::max({mark.p[0]->z, mark.p[1]->z, mark.p[2]->z, mark.p[3]->z});
			assert(depth == geometric_depth);
			m.sort_quads();
			return geometric_depth;
		};
		for (bool collect : {false, true})
			for (float pitch : {-0.2f, 0.0f, 0.2f})
				for (float scale : {0.5f, 1.0f, 2.0f}) {
					m.m_rt_collect = collect;
					auto &t = m.m_view->translation;
					t[0] = scale;
					t[4] = t[8] = scale * std::cos(pitch);
					t[5] = scale * std::sin(pitch);
					t[7] = -t[5];
					for (uint16_t pen : {0x23d, 0x23e, 0x243, 0x24e, 0x24f, 0x25d, 0x2ad, 0x2ae, 0x2b0, 0x344, 0x35b,
							0x28c, 0x28f, 0x2b2, 0x361}) {
						m.m_tgp_ram[1] = 0x400 | pen;
						push();
						assert(m.m_quadind[0] == &m.m_quadbase[0]);
						assert(m.m_quadind[1] == &m.m_quadbase[1]);
						const bool skid = pen == 0x28c || pen == 0x28f || pen == 0x2b2 || pen == 0x361;
						assert((m.m_quadbase[1].rt_source != UINT32_MAX) == (collect && !skid));
						assert(std::fabs(m.m_quadbase[1].rt_shadow_support_bias - (skid ? 0 : 0.25f * scale)) < 1e-5f);
					}
				}
		m.m_tgp_ram[1] = 0x400 | 0x28c;
		const auto unbiased = [&](uint32_t owner = 1) {
			const float depth = push(owner);
			assert(depth == m.m_quadbase[1].z);
		};
		unbiased(0x400d00);
		poly[23] = 1; poly[24] = 0;
		unbiased();
		poly[23] = 0; poly[24] = -1;
		m.m_tgp_ram[1] = 0x400 | 0x242;
		unbiased();
		m.m_tgp_ram[1] = 0x400 | 0x28c;
		m.m_gameplay.object = {};
		unbiased();
	}

	static void raytrace_banners()
	{
		constexpr uint32_t first = 0x18b1a4, stride = 0x533, faces = 132;
		constexpr uint32_t start_banner = 0x180004, unrelated = 0x1b4b24;
		std::array<float, 6 + faces * 10> object{};
		const float vertices[] = {-2, -2, 8, 2, -2, 8};
		std::copy(std::begin(vertices), std::end(vertices), object.begin());
		const uint32_t flags = 0x4101;
		for (uint32_t i = 0; i < faces; i++) {
			float *face = object.data() + 6 + i * 10;
			std::memcpy(face, &flags, sizeof flags);
			face[3] = -1;
			face[4] = -2; face[5] = i % 2 ? -2 : 2; face[6] = 8;
			face[7] = 2; face[8] = face[5]; face[9] = 8;
		}
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.polygons.resize((unrelated + object.size()) * sizeof(uint32_t));
		const auto store = [&](uint32_t address) {
			std::memcpy(regions.polygons.data() + address * sizeof(uint32_t), object.data(), sizeof object);
		};
		store(unrelated);
		for (uint32_t i = 0; i < 32; i++) store(start_banner + i * 0x58d);
		for (uint32_t i = 0; i < 128; i++) store(first + i * stride);

		model1 m(std::move(regions));
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		const auto push = [&](uint32_t address, uint32_t count, bool collect) {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			m.m_rt_collect = collect;
			float depth = 0;
			m.push_object(0x40000, address, count, depth);
			assert(m.m_quadpt - m.m_quaddb.get() == std::min(count, faces));
		};
		for (const auto [base, step, frames] : {
				std::tuple{start_banner, 0x58du, 32u}, std::tuple{first, stride, 128u}}) {
			for (uint32_t frame = 0; frame < frames; frame++) {
				push(base + frame * step, 5500, true);
				assert(m.m_rt_triangles.size() == 200);
				for (uint32_t i = 0; i < faces; i++) {
					assert(m.m_quaddb[i].rt_source == (i < 100 ? i : UINT32_MAX));
					if (i < 100) {
						assert(m.m_rt_triangles[i * 2].source == i);
						assert(m.m_rt_triangles[i * 2 + 1].source == i);
					}
				}
			}
		}
		push(first, faces, false);
		assert(m.m_rt_triangles.empty());
		for (uint32_t i = 0; i < faces; i++) assert(m.m_quaddb[i].rt_source == UINT32_MAX);
		push(unrelated, faces, true);
		assert(m.m_rt_triangles.size() == faces * 2);
		assert(m.m_quaddb[100].rt_source == 100);
		push(first, faces - 1, true);
		assert(m.m_rt_triangles.size() == 200);
		assert(m.m_quaddb[100].rt_source == UINT32_MAX);
		std::memcpy(m.m_regions.polygons.data() + (first + 1) * sizeof(uint32_t), object.data(), sizeof object);
		push(first + 1, faces, true);
		assert(m.m_rt_triangles.size() == faces * 2);
		assert(m.m_quaddb[100].rt_source == 100);
		assert(std::none_of(m.m_rt_triangles.begin(), m.m_rt_triangles.end(),
			[](const auto &t) { return t.single_sided; }));
		const uint32_t single_sided_flags = flags & ~0x4000u;
		std::memcpy(m.m_regions.polygons.data() + (unrelated + 6) * sizeof(uint32_t),
			&single_sided_flags, sizeof single_sided_flags);
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		m.m_rt_triangles.clear();
		float depth = 0;
		m.push_object(0x40000, unrelated, faces, depth);
		assert(m.m_rt_triangles.size() == faces * 2);
		assert(m.m_rt_triangles[0].single_sided && m.m_rt_triangles[1].single_sided);
		assert(!m.m_rt_triangles[2].single_sided);
		m.m_gameplay.object = {};
		push(start_banner, faces, true);
		assert(m.m_rt_triangles.size() == faces * 2);
	}

	static void raytrace_banners_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		const auto object_effect = m.m_gameplay.object;
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.m_rt_collect = true;
		for (uint32_t table : {0xfdc033u, 0xfdc0b3u, 0xfdc133u, 0xfdc1b3u, 0xfdc233u}) {
			for (uint32_t frame = 0; frame < 32; frame++) {
				const uint32_t descriptor = m.read32(table + frame * 4);
				const uint32_t address = m.read32(descriptor);
				const uint32_t count = m.read32(descriptor + 8);
				assert(count == (table == 0xfdc033 ? 141u : 132u));
				m.m_pointpt = m.m_pointdb.get();
				m.m_quadpt = m.m_quaddb.get();
				m.m_rt_triangles.clear();
				float depth = 0;
				m.push_object(0x40000, address, 5500, depth);
				assert(m.m_rt_triangles.size() == 188);
				for (size_t i = 0; i < m.m_rt_triangles.size(); i += 2)
					assert(m.m_rt_triangles[i].source == i / 2 &&
						m.m_rt_triangles[i + 1].source == i / 2);
			}
		}
		// The start-line traffic lights draw normally but cast no ray-traced shadow.
		m.m_gameplay.object = object_effect;
		m.m_rt_shadows_setting = true;
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		m.m_rt_triangles.clear();
		float depth = 0;
		m.push_object(0x40000, 0x106ec4, 5500, depth);
		assert(m.m_rt_triangles.empty());
		m.m_rt_shadows_setting = false;
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		depth = 0;
		m.push_object(0x40000, 0x106ec4, 5500, depth);
		assert(!m.m_rt_triangles.empty());
	}

	static void raytrace_game_over_rom(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		const auto object_effect = m.m_gameplay.object;
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->translation[11] = 50;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		auto draw = [&](uint32_t texture, uint32_t polygon, bool collect, uint32_t owner = 0) {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			m.m_rt_triangles.clear();
			m.m_rt_collect = collect;
			float depth = 0;
			m.push_object(texture, polygon, 5500, depth, owner);
			return m.m_quadpt - m.m_quaddb.get();
		};
		const auto baseline = draw(0x40179, 0x100ede, false);
		assert(baseline > 0);
		for (const auto [shadows, reflections] : { std::pair{true, false}, std::pair{false, true}, std::pair{true, true} }) {
			m.set_raytrace_shadows(shadows);
			m.set_raytrace_reflections(reflections);
			assert(draw(0x40179, 0x100ede, true) == baseline);
			assert(m.m_rt_triangles.empty());
			for (uint32_t owner : {0u, 0x400d00u}) {
				const auto goal_baseline = draw(0x40000, 0x101777, false, owner);
				assert(goal_baseline > 0);
				assert(draw(0x40000, 0x101777, true, owner) == goal_baseline);
				assert(m.m_rt_triangles.empty());
				m.m_gameplay.object = {};
				assert(draw(0x40000, 0x101777, true, owner) == goal_baseline);
				assert(!m.m_rt_triangles.empty());
				m.m_gameplay.object = object_effect;
			}
			const auto lights_baseline = draw(0x40000, 0x106ec4, false);
			assert(lights_baseline > 0);
			assert(draw(0x40000, 0x106ec4, true) == lights_baseline);
			assert(m.m_rt_triangles.empty() == shadows);
			m.m_gameplay.object = {};
			assert(draw(0x40179, 0x100ede, true) == baseline);
			assert(m.m_rt_triangles.empty());   // Screen-space foreground models stay outside the world BVH.
			assert(draw(0x40000, 0x106ec4, true) == lights_baseline);
			assert(!m.m_rt_triangles.empty());
			m.m_gameplay.object = object_effect;
			draw(0x40000, 0x180004, true);
			assert(!m.m_rt_triangles.empty());
		}
		m.set_raytrace_shadows(false);
		m.set_raytrace_reflections(true);
		const uint32_t body = m.read32(0xfcd195 + 4);
		const uint32_t texture = m.read32(body + 4), polygon = m.read32(body);
		const uint32_t faces = m.read32(body + 8);
		std::fill_n(m.m_tgp_ram.get() + texture - 0x40000, faces, 0x0dd);
		// Player paint is identified from the corresponding red-reference faces.
		m.m_tgp_ram[texture - 0x40000 + 1] = 0x02;
		assert(draw(texture, polygon, true, 0x400d00) > 0);
		assert(std::any_of(m.m_quaddb.get(), m.m_quadpt,
			[](const auto &q) { return q.rt_reflection == RT_CAR; }));
		assert(std::any_of(m.m_quaddb.get(), m.m_quadpt,
			[](const auto &q) { return q.rt_reflection == 0; }));
		m.m_gameplay.object = {};
		assert(draw(texture, polygon, true, 0x400d00) > 0);
		assert(std::none_of(m.m_quaddb.get(), m.m_quadpt,
			[](const auto &q) { return q.rt_reflection != 0; }));
	}

	static void wingwar_arcade_parts()
	{
		struct fake_gpu : gpu3d {
			int targets = 0, downloads = 0;
			const char *name() const override { return "test"; }
			bool draw(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				uint32_t *, size_t, int, int, int, int, double *) override {
				downloads++;
				return true;
			}
			bool make_targets(int, int, int) override { return true; }
			bool draw_target(const gpu3d_poly *, size_t, const gpu3d_span *, size_t, size_t,
				int, int, int, int, int) override {
				targets++;
				return true;
			}
		} gpu;
		model1::regions regions{};
		regions.title = game::id{"wingwar"};
		regions.polygons.resize(12 * sizeof(uint32_t));
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		m.set_gpu3d(&gpu);
		m.set_gpu3d_on(true);
		m.set_gpu3d_target(true);
		m.set_parts_mode(true);
		m.set_arcade_parts_mode(true);
		m.m_gpu3d_verify = 0;
		m.capture_arcade_frame();
		assert(m.arcade_parts() && m.frame_in_parts() && m.frame_unshown());
		assert(!m.arcade_parts()->ops.empty());
		m.redraw();
		assert(!m.arcade_parts() && !m.frame_unshown());

		m.capture_arcade_frame();
		m.set_arcade_parts_mode(false);
		m.capture_arcade_frame();
		assert(!m.arcade_parts() && !m.frame_unshown());

		m.set_arcade_parts_mode(true);
		const std::array<uint32_t, 5> commands{ 0x41, 0x40000, 0, 1, 0xf };
		for (size_t i = 0; i < commands.size(); i++) {
			m.m_display_list0[2 * i] = uint16_t(commands[i]);
			m.m_display_list0[2 * i + 1] = uint16_t(commands[i] >> 16);
		}
		m.m_listctl[1] = 0x1f;
		m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
			game::object_effects effect;
			effect.hidden = true;
			return effect;
		};
		m.capture_arcade_frame();
		assert(m.m_above_hud_seen && !m.arcade_parts() && !m.frame_unshown());

		model1::gpu_parts parts;
		m.m_parts = &parts;
		m.gpu3d_begin(m.m_bitmap);
		m.m_rec_polys.emplace_back();
		m.gpu3d_end(m.m_bitmap);
		assert(gpu.targets == 1 && gpu.downloads == 0 && parts.d3_target == 0);
		m.m_parts = nullptr;

		// A frame the host won't show isn't drawn: its list's uploads wait for the vblank, and
		// frame_quads() counts the list's objects (past an upload) on drawn and skipped frames alike.
		const std::array<uint32_t, 9> uploads{ 4, 0x40000, 0, 0x1234, 0x41, 0x40000, 0, 1, 0xf };
		for (size_t i = 0; i < uploads.size(); i++) {
			m.m_display_list0[2 * i] = uint16_t(uploads[i]);
			m.m_display_list0[2 * i + 1] = uint16_t(uploads[i] >> 16);
		}
		m.capture_arcade_frame();
		assert(m.frame_quads() == 0);
		m.set_arcade_skip_mode(true);
		m.set_arcade_draw_next(false);
		m.m_above_hud_seen = false;
		m.m_render_done = false;
		m.m_tgp_ram[0] = 0;
		m.capture_arcade_frame();
		assert(!m.m_above_hud_seen && !m.m_render_done && m.frame_quads() == 1);
		m.tgp_scan();
		assert(m.m_tgp_ram[0] == 0x1234);
		m.set_arcade_draw_next(true);
		m.capture_arcade_frame();
		assert(m.m_above_hud_seen && m.frame_quads() == 1);
		m.set_arcade_skip_mode(false);
	}

	static void gpu_replay_geometry()
	{
		model1::regions regions{};
		regions.title = game::id{"swa"};
		model1 m(std::move(regions));
		bitmap_rgb32 bitmap;
		bitmap.allocate(100, 100);
		m.gpu3d_begin(bitmap);
		m.s_hd_raster = true;
		m.m_view->x1 = 2; m.m_view->x2 = 90;
		m.m_view->y1 = 3; m.m_view->y2 = 80;
		model1::point_t p[2][4];
		model1::quad_t q[2];
		for (int batch = 0; batch < 2; batch++) {
			for (int i = 0; i < 4; i++) {
				p[batch][i].s = {10 + i * 7 + batch * 100, 20 + i * 6};
				p[batch][i].fx = 10.25f + i * 7 + batch * 100;
				p[batch][i].fy = 20.5f + i * 6;
				p[batch][i].z = 30.75f + i + batch * 100;
			}
			q[batch] = model1::quad_t(batch ? 0x654321 : 0x123456, 42, &p[batch][0], &p[batch][1], &p[batch][2], &p[batch][3]);
			q[batch].obj = 0xabcdef;
		}
		m.m_quadind[0] = &q[0];
		m.record_quads(m.m_view.get(), 1);
		assert(m.m_rec_polys.size() == 1 && !m.m_rec_bad);
		m.m_rec_bad = true;
		m.m_view->x1 = 4;
		m.m_quadind[0] = &q[1];
		m.record_quads(m.m_view.get(), 1);
		assert(m.m_rec_batches.size() == 2);
		assert(m.m_rec_batches[0].first == 0 && m.m_rec_batches[1].first == 1);
		assert(m.m_rec_batches[0].x1 == 2 && m.m_rec_batches[1].x1 == 4);
		assert((m.m_rec_quads == std::vector<model1::quad_t *>{&q[0], &q[1]}));
		std::vector<std::tuple<uint32_t, uint32_t, int>> replayed;
		m.m_gameplay.wireframe = [&](uint32_t object, uint32_t colour) -> std::optional<uint32_t> {
			replayed.emplace_back(object, colour, m.m_view->x1);
			return std::nullopt;
		};
		m.s_hd_raster = false;
		m.m_view->x1 = 7;
		m.rec_replay(bitmap);
		assert((replayed == std::vector<std::tuple<uint32_t, uint32_t, int>>{
			{0xabcdef, 0x123456, 2}, {0xabcdef, 0x654321, 4}}));
		assert(m.m_view->x1 == 7);

		// A batch recorded for the GPU keeps its storage till the picture ends (the replay reads it
		// there); a batch drawn by the CPU gives it to the next.
		m.m_gameplay.wireframe = nullptr;
		m.gpu3d_begin(bitmap);
		model1::quad_t *const quads = m.m_quaddb.get();
		model1::point_t *const points = m.m_pointdb.get();
		assert(m.m_quadpt == quads && m.m_quadbase == quads && m.m_pointbase == points);
		m.m_quadpt += 3; m.m_pointpt += 6;
		m.next_batch();
		assert(m.m_quadbase == quads + 3 && m.m_quadpt == quads + 3);
		assert(m.m_pointbase == points + 6 && m.m_pointpt == points + 6);
		m.gpu3d_end(bitmap);
		assert(m.m_quadpt == quads && m.m_quadbase == quads && m.m_pointpt == points && m.m_pointbase == points);
		assert(m.m_rec_quads.empty());
		m.m_quadpt += 3; m.m_pointpt += 6;
		m.next_batch();
		assert(m.m_quadpt == quads && m.m_pointpt == points);

		// A line's recorded spans: one a row, covering the pixels the CPU draws (a moiré line's
		// every other pixel by the GPU's checker)
		m.m_gameplay.wireframe = nullptr;
		m.m_view->x1 = 0; m.m_view->x2 = 99; m.m_view->y1 = 0; m.m_view->y2 = 99;
		for (const bool moire : {false, true}) for (const int dir : {1, -1}) {
			const int ax = dir > 0 ? 5 : 85, bx = dir > 0 ? 85 : 5, ay = 10, by = 17;
			model1::point_t lp[4];
			lp[0].s = lp[1].s = {ax, ay};
			lp[2].s = lp[3].s = {bx, by};
			const int colour = 0x00abcdef | (moire ? 0x01000000 : 0);
			model1::quad_t line(colour, 1, &lp[0], &lp[1], &lp[2], &lp[3]);
			m.gpu3d_begin(bitmap);
			m.s_hd_raster = true;
			m.m_quadind[0] = &line;
			m.record_quads(m.m_view.get(), 1);
			assert(m.m_rec_polys.size() == 1 && (m.m_rec_polys[0].flags & G3_LINE));
			assert(m.m_rec_spans.size() == 8);   // (rows 10..17)
			std::vector<uint32_t> gpu(100 * 100, 0), cpu(100 * 100, 0);
			for (const gpu3d_span &s : m.m_rec_spans)
				for (int x = s.xa; x <= s.xb; x++)
					if (!moire || !((x ^ s.y) & 1)) gpu[s.y * 100 + x] = 1;
			assert(m.m_rec_y0 == 10 && m.m_rec_y1 == 17);
			std::fill_n(bitmap.data(), 100 * 100, 0u);
			m.s_hd_raster = false;
			m.rec_replay(bitmap);
			for (int i = 0; i < 100 * 100; i++) cpu[i] = bitmap.data()[i] != 0;
			assert(gpu == cpu);
		}
	}

	static void frustum_clipping()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.m_view->a_bottom = m.m_view->a_right = 1;
		m.m_view->a_top = m.m_view->a_left = -1;
		model1::point_t p[] = {{-.5f, -.5f, 1}, {.5f, -.5f, 1}, {.5f, .5f, 1}, {-.5f, .5f, 1}};
		model1::quad_t q(0, 1, &p[0], &p[1], &p[2], &p[3]);
		auto clip = [&](bool preclassify = false) {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			int level = 0;
			const unsigned out = preclassify ? m.fclip_classify(level, q) : 0;
			if (out != 15) m.fclip_push_quad(level, q, out);
			return m.m_quadpt - m.m_quaddb.get();
		};
		assert(clip() == 1 && m.m_pointpt == m.m_pointdb.get());
		assert(clip(true) == 1 && m.m_pointpt == m.m_pointdb.get());
		for (auto &point : p) point.x += 3;
		assert(clip() == 0 && m.m_pointpt == m.m_pointdb.get());
		assert(clip(true) == 0 && m.m_pointpt == m.m_pointdb.get());
		p[0].x = p[3].x = -.5f;
		assert(clip() == 1 && m.m_pointpt - m.m_pointdb.get() == 2);
		assert(m.m_pointdb[0].x == 1 && m.m_pointdb[1].x == 1);
		assert(clip(true) == 1 && m.m_pointpt - m.m_pointdb.get() == 2);
		assert(m.m_pointdb[0].x == 1 && m.m_pointdb[1].x == 1);
	}

	static void deferred_object_projection()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.m_view->ext = 0;
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		const float object[] = {
			-2, -2, 8, 2, -2, 8,
			0, 0, 0, -1, -1, -1, 8, 1, -1, 8,
			0, 0, 0, -1, 0, 1, 8, 0, 0, 0,
		};
		std::copy(std::begin(object), std::end(object), poly);
		const uint32_t unlinked = 1, triangle = 0x4000 | (1 << 8) | 2;
		std::memcpy(poly + 6, &unlinked, sizeof(unlinked));
		std::memcpy(poly + 16, &triangle, sizeof(triangle));
		m.m_tgp_ram[0] = 0x400;
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		m.m_pointdb[0].fx = -123;
		m.m_pointdb[1].fx = -123;
		float depth = 0;
		m.push_object(0x40000, 0x800000, 2, depth);
		assert(m.m_quadpt == m.m_quaddb.get() + 1);
		assert(m.m_pointdb[0].fx == -123 && m.m_pointdb[1].fx == -123);
		const auto &q = m.m_quaddb[0];
		assert(q.p[0] == &m.m_pointdb[3] && q.p[0]->fx == 264 && q.p[0]->fy == 208);
		assert(q.p[1] == &m.m_pointdb[2] && q.p[1]->fx == 232 && q.p[1]->fy == 208);
		assert(q.p[2] != q.p[3] && q.p[2]->fx == 248 && q.p[2]->fy == 176);
		assert(q.p[2]->fx == q.p[3]->fx && q.p[2]->fy == q.p[3]->fy);
	}

	static void early_face_rejection()
	{
		model1::regions regions{};
		regions.title = game::id{"swa"};
		model1 m(std::move(regions));
		m.m_gameplay.object = {};
		m.m_view->ext = 0;
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		const float object[] = {
			24, -2, 8, 28, -2, 8,
			0, 0, 0, -1, 24, 2, 8, 28, 2, 8,
			0, 0, 0, -1, -2, 2, 8, 2, 2, 8,
		};
		std::copy(std::begin(object), std::end(object), poly);
		const uint32_t first = 0x4a01, second = 0x4601;
		std::memcpy(poly + 6, &first, sizeof first);
		std::memcpy(poly + 16, &second, sizeof second);
		m.m_tgp_ram[0] = 0;
		auto render = [&] {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			m.m_pointdb[0].fx = -123;
			float depth = 0;
			m.push_object(0x40000, 0x800000, 2, depth);
			std::vector<std::tuple<float, float, float, float, float, float, int>> quads;
			for (auto *q = m.m_quaddb.get(); q != m.m_quadpt; ++q)
				for (auto *p : q->p)
					quads.emplace_back(p->x, p->y, p->z, p->fx, p->fy, q->z, q->col);
			return std::make_tuple(depth, m.m_pointdb[0].fx, quads);
		};
		const auto optimized = render();
		m.early_face_rejection = false;
		const auto baseline = render();
		assert(std::get<1>(baseline) != -123 && std::get<1>(optimized) == -123);
		assert(!std::get<2>(baseline).empty());
		assert(std::get<0>(baseline) == std::get<0>(optimized));
		assert(std::get<2>(baseline) == std::get<2>(optimized));

		int callbacks = 0;
		m.m_gameplay.object = [&](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
			game::object_effects effect;
			effect.colour = [&](uint32_t, int, int &, int &, int &) { ++callbacks; };
			return effect;
		};
		m.early_face_rejection = true;
		render();
		assert(callbacks == 2);
	}

	static void object_vertex_reuse()
	{
		const float object[] = {
			-2, -2, 8, 2, -2, 8,
			0, 0, 0, -1, -1, -1, 8, 1, -1, 8,
			0, 0, 0, -1, -1, -1, 8, 1, 1, 8,
			0, 0, 0, -1, 2, -2, 8, 0, 0, 0,
		};
		model1::regions regions{};
		regions.title = game::id{"vr"};
		regions.polygons.resize(sizeof object);
		std::memcpy(regions.polygons.data(), object, sizeof object);
		const uint32_t quad = 0x4601, triangle = 0x4502;
		for (int word : {6, 16})
			std::memcpy(regions.polygons.data() + word * 4, &quad, sizeof quad);
		std::memcpy(regions.polygons.data() + 26 * 4, &triangle, sizeof triangle);
		model1 m(std::move(regions));
		m.m_view->ext = 0;
		m.m_view->scale = 1;
		m.m_view->ayyc = 1;
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.m_tgp_ram[0] = 0x400;
		auto geometry = [&](bool reuse, float x) {
			m.benchmark_vertex_reuse = reuse;
			m.m_view->translation[9] = x;
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			float depth = 1;
			m.push_object(0x40000, 0, 3, depth);
			assert(m.m_quadpt == m.m_quaddb.get() + 3);
			assert(m.m_quadpt[-1].p[2] != m.m_quadpt[-1].p[3]);
			std::vector<std::tuple<float, float, float, float, int>> result;
			for (auto *q = m.m_quaddb.get(); q != m.m_quadpt; q++)
				for (auto *p : q->p)
					result.emplace_back(p->x, p->y, p->z, q->z, q->col);
			return result;
		};
		const auto baseline = geometry(false, 0);
		assert(geometry(true, 0) == baseline);
		const auto moved = geometry(false, 1);
		assert(moved != baseline && geometry(true, 1) == moved);
	}

	static void vr_tile_layer_reuse()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.m_tiles.update(m.m_pens);
		auto generation = [&](int layer) { return m.cached_layer(layer, 0).gen; };
		const auto first = generation(1);
		++m.m_frame;
		assert(generation(1) == first);

		m.tile_write(0x5002, 1); // Scroll on the separate sky map.
		m.tile_write(0x2000, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first);
		m.m_palette->set_pen_color(0x1000, 1, 2, 3);
		assert(generation(1) == first);

		m.tile_write(0, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first + 1);
		m.char_write(16, 0x1111);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first + 2);
		m.m_palette->set_pen_color(0, 1, 2, 3);
		assert(generation(1) == first + 3);
		m.tile_write(0x6000, 0x8000);
		assert(generation(1) == first + 4);

		m.tile_write(0x5004, 0x4000);
		const auto split = generation(1);
		m.tile_write(0x1000, 1); // The split window can draw from the paired map.
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == split + 1);
		m.work_ram()[0x1138] = 0x12;
		assert(generation(1) == split + 2);
	}

	static void backdrop_colour_threshold()
	{
		constexpr uint32_t key = 0xff000000, sky = 0x123456, other = 0x654321;
		constexpr int width = 100, limit = width * model1::SCREEN_H / 100;
		bitmap_rgb32 pixels;
		pixels.allocate(width + 2, model1::SCREEN_H);
		pixels.fill(sky);
		auto classify = [&](uint32_t colour) {
			return model1::backdrop_colour(pixels, 1, width + 1, colour);
		};
		assert(classify(key) == sky && classify(sky) == sky);
		assert(!classify(other));
		for (int i = 0; i < limit; i++)
			pixels.pix(i / width, 1 + i % width) = i % 2 ? other : key;
		assert(classify(key) == sky && classify(sky) == sky);
		pixels.pix(limit / width, 1 + limit % width) = other;
		assert(!classify(key) && !classify(sky));
		pixels.fill(key);
		assert(classify(key) == key && !classify(sky));
		pixels.fill(sky);
		for (int y = 0; y < 3; y++) pixels.pix(y, 1) = other;
		assert(model1::backdrop_colour(pixels, 1, 2, key) == sky);
		pixels.pix(3, 1) = other;
		assert(!model1::backdrop_colour(pixels, 1, 2, key));
	}

	static void wingwar_tile_layer_reuse()
	{
		model1::regions regions{};
		regions.title = game::id{"wingwar"};
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		m.m_wide_frame = true;
		m.m_tiles.update(m.m_pens);
		auto generation = [&](int layer, int flags = 0) { return m.cached_layer(layer, flags).gen; };
		const auto first = generation(1);
		const auto backdrop = generation(6, segas24_tile::DRAW_OPAQUE);
		const auto starfield = generation(5);
		++m.m_frame;
		assert(generation(1) == first);
		assert(generation(6, segas24_tile::DRAW_OPAQUE) == backdrop);
		assert(generation(5) == starfield + 1);

		m.tile_write(0, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first + 1);
		m.char_write(16, 0x1111);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first + 2);
		m.tile_write(0x5000, 1);
		assert(generation(1) == first + 3);
		m.tile_write(0x6000, 0x8000);
		assert(generation(1) == first + 4);
		m.m_palette->set_pen_color(0, 1, 2, 3);
		assert(generation(1) == first + 5);
		m.work_ram()[0x1138] = 1;
		assert(generation(1) == first + 6);

		m.tile_write(0x5004, 0x4000);
		const auto split = generation(1);
		m.tile_write(0x1000, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == split + 1);
		std::vector<uint16_t> tiles(0x8000), chars(0x40000);
		m.m_tiles.swap_rams(tiles, chars);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == split + 2);

		m.m_wide_frame = false;
		const auto narrow = generation(1);
		++m.m_frame;
		assert(generation(1) == narrow + 1);
		m.m_wide_frame = true;
		assert(generation(1) == narrow + 2);
		++m.m_frame;
		assert(generation(1) == narrow + 2);
	}

	static void swa_tile_layer_reuse()
	{
		model1::regions regions{};
		regions.title = game::id{"swa"};
		model1 m(std::move(regions));
		m.m_tiles.update(m.m_pens);
		auto generation = [&](int layer) { return m.cached_layer(layer, 0).gen; };
		const auto first = generation(1);
		const auto other = generation(5);
		const auto cockpit = generation(3);
		++m.m_frame;
		assert(generation(1) == first);
		assert(generation(5) == other);
		assert(generation(3) == cockpit);

		game::swa::set_wide_cockpit(m, false);
		assert(generation(3) == cockpit + 1);
		assert(generation(1) == first);
		game::swa::set_wide_cockpit(m, true);
		assert(generation(3) == cockpit + 2);
		m.tile_write(0x1000, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(3) == cockpit + 3);
		m.tile_write(0x5001, 0x8000);
		m.tile_write(0x4200, 1);
		assert(generation(3) == cockpit + 4);
		m.tile_write(0x5005, 0x8000);
		assert(generation(3) == cockpit + 5);

		m.tile_write(0, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first + 1);
		assert(generation(5) == other);
		m.char_write(16, 0x1111);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == first + 2);
		m.tile_write(0x5000, 1);
		assert(generation(1) == first + 3);
		m.m_palette->set_pen_color(0, 1, 2, 3);
		assert(generation(1) == first + 4);
		assert(generation(5) == other + 1);

		m.tile_write(0x6000, 0x8000);
		assert(generation(1) == first + 5);
		m.tile_write(0x5004, 0x4000);
		const auto split = generation(1);
		m.tile_write(0x1001, 1);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == split + 1);

		m.tile_write(0x5007, 0x8000);
		auto backdrop = [&] { return m.cached_layer(6, segas24_tile::DRAW_OPAQUE).gen; };
		const auto disabled = backdrop();
		m.m_palette->set_pen_color(0, 4, 5, 6);
		assert(backdrop() == disabled);
		m.set_aspect(16.0f / 9);
		assert(backdrop() == disabled + 1);
		m.work_ram()[0x1138] = 1;
		assert(backdrop() == disabled + 2);
		m.tile_write(0x5003, 1);
		assert(backdrop() == disabled + 3);
		m.m_palette->set_pen_color(0, 7, 8, 9);
		assert(backdrop() == disabled + 3);
		m.tile_write(0x5007, 0);
		assert(backdrop() == disabled + 4);
		assert(m.m_layer_revision[6].palette == m.m_tile_palette_revision);
		m.m_palette->set_pen_color(0, 10, 11, 12);
		assert(backdrop() == disabled + 5);

		std::vector<uint16_t> tiles(0x8000), chars(0x40000);
		m.m_tiles.swap_rams(tiles, chars);
		m.m_tiles.update(m.m_pens);
		assert(generation(1) == split + 2);
	}

	static void swa_cockpit_side_reuse()
	{
		constexpr int ext = 16, height = 32, width = 496 + 2 * ext;
		std::vector<uint32_t> pixels(size_t(width) * height, 0);
		for (int y = 0; y < height; y++) {
			pixels[size_t(y) * width + ext] = 0x10000 + y;
			pixels[size_t(y) * width + ext + 12] = 0x10000 + y;
		}
		game::swa::cockpit_sides_cache cache;
		assert(cache.draw(pixels.data(), width, height, ext));
		assert(cache.builds == 1 && cache.entries.front().sides == 1);
		pixels[ext + 40] = 42;
		assert(cache.draw(pixels.data(), width, height, ext));
		assert(cache.builds == 1);
		pixels[ext] ^= 1;
		cache.draw(pixels.data(), width, height, ext);
		assert(cache.builds == 2);
		pixels[ext + 12] ^= 1;
		cache.draw(pixels.data(), width, height, ext);
		assert(cache.builds == 3);
		pixels[ext + 495] ^= 1;
		cache.draw(pixels.data(), width, height, ext);
		assert(cache.builds == 4);
		pixels[ext + 495 - 12] ^= 1;
		cache.draw(pixels.data(), width, height, ext);
		assert(cache.builds == 5);
		cache.draw(pixels.data(), width, height - 1, ext);
		assert(cache.builds == 6);
		assert(!cache.draw(pixels.data(), width, height, 0));
		assert(cache.builds == 6);
		std::vector<uint32_t> blank(size_t(496 + 2 * (ext + 1)) * height, 0);
		assert(!cache.draw(blank.data(), 496 + 2 * (ext + 1), height, ext + 1));
		assert(cache.builds == 7 && cache.entries.front().sides == 0);
		assert(!cache.draw(blank.data(), 496 + 2 * (ext + 1), height, ext + 1));
		assert(cache.builds == 7);

		game::swa::cockpit_sides_cache recent;
		for (uint32_t value : { 1u, 2u, 3u, 4u, 1u, 5u, 1u, 2u }) {
			pixels[ext] = value;
			recent.draw(pixels.data(), width, height, ext);
			if (value == 4) assert(recent.builds == 4);
			if (value == 5) assert(recent.builds == 5);
		}
		assert(recent.builds == 6);
	}

#if defined(__ANDROID__) || defined(__APPLE__)
	static void vr_partial_hud_tracking()
	{
		model1::regions regions{};
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.m_tiles.update(m.m_pens);
		auto revision = m.m_tiles.layer_revision(1);
		m.tile_write(64 * 3, 1);
		m.m_tiles.update(m.m_pens);
		auto changes = m.m_tiles.layer1_changes_since(revision);
		assert(changes.entries == 1 && changes.direct == 1 && changes.graphics == 0);
		assert(m.m_tiles.layer1_dirty_bands(revision, model1::SCREEN_H / 8) == (uint64_t{1} << 3));
		revision = m.m_tiles.layer_revision(1);
		m.char_write(16, 0x1111);
		m.m_tiles.update(m.m_pens);
		changes = m.m_tiles.layer1_changes_since(revision);
		assert(changes.graphics == 1 && changes.direct == 0);
		revision = m.m_tiles.layer_revision(1);
		m.tile_write(0x5004, 1);
		assert(m.m_tiles.layer1_changes_since(revision).scroll);
		m.tile_write(0x5004, 0x4000);
		assert(!m.m_tiles.layer1_band_drawing_supported());
	}
#endif

	static void vr_menu_backdrops(const char *dir)
	{
		auto check = [](model1 &m) {
			m.m_tiles.update(m.m_pens);
			bitmap_rgb32 arcade;
			arcade.allocate(model1::SCREEN_W, model1::SCREEN_H);
			arcade.fill(model1::KEY);
			m.m_tiles.m_ox = 0;
			m.m_tiles.draw(arcade, arcade.cliprect(), 4, 0, segas24_tile::DRAW_OPAQUE);
			for (float aspect : { 4.0f / 3, 16.0f / 9, 32.0f / 9, 64.0f / 9 })
				for (int scale : { 1, 2 }) {
					m.set_aspect(aspect);
					m.set_render_scale(scale);
					m.redraw();
					assert(!m.m_ext || !m.m_wide_frame);
					const int ext = m.m_ext, w = model1::SCREEN_W + 2 * ext;
					const auto &cached = m.cached_layer(4, segas24_tile::DRAW_OPAQUE).px;
					bitmap_rgb32 expected;
					expected.allocate(w, model1::SCREEN_H);
					for (int y = 0; y < model1::SCREEN_H; y++)
						for (int x = -ext; x < model1::SCREEN_W + ext; x++) {
							const uint32_t want = x >= 0 && x < model1::SCREEN_W
								? arcade.pix(y, x) : arcade.pix(192 + (y & 31), x & 63);
							expected.pix(y, x + ext) = want;
							assert(cached.pix(y, x + ext) == want);
						}
					if (ext) {
						bitmap_rgb32 wrapped;
						wrapped.allocate(w, model1::SCREEN_H);
						wrapped.fill(model1::KEY);
						m.m_tiles.m_ox = ext;
						m.m_tiles.draw_wide(wrapped, 4, segas24_tile::DRAW_OPAQUE, ext);
						m.m_tiles.m_ox = 0;
						assert(memcmp(wrapped.data(), expected.data(), size_t(w) * model1::SCREEN_H * 4) != 0);
					}
					m.m_bitmap.fill(model1::KEY);
					m.draw_tiles(m.m_bitmap, m.m_bitmap.cliprect(), 4, segas24_tile::DRAW_OPAQUE);
					model1::gpu_parts parts;
					m.m_parts = &parts;
					m.parts_layer(4, segas24_tile::DRAW_OPAQUE, cached, false, 0, 0);
					m.m_parts = nullptr;
					std::vector<uint32_t> composed;
					model1::compose_cpu(parts, w * scale, model1::SCREEN_H * scale, composed);
					for (int y = 0; y < model1::SCREEN_H * scale; y++)
						for (int x = 0; x < w * scale; x++) {
							const uint32_t want = expected.pix(y / scale, x / scale);
							assert(m.m_bitmap.pix(y, x) == want);
							assert(composed[size_t(y) * w * scale + x] == want);
						}
				}
		};
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.reset();
		m.set_drawing(false);
		auto script = game::make_auto_play(game::id{ "vr" }, "", 12345, false);
		assert(script);
		for (int f = 1; f <= 3120; f++) {
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.run_frame();
		}
		assert(m.work_ram()[0x1138] == 0x10);
		check(m);

		model1 second(load_regions(dir, game::id{ "vr" }));
		second.reset();
		second.set_drawing(false);
		for (int f = 0; f < 900; f++) second.run_frame();
		for (auto [machine, player] : { std::pair{ &m, 1 }, std::pair{ &second, 2 } }) {
			assert(game::vr::set_coin_setting(*machine, game::vr::FREE_PLAY));
			assert(game::vr::set_link_player(*machine, player));
			machine->reset();
			machine->set_drawing(false);
		}
		linked_pair pair(m, second);
		for (int f = 0; f <= 1200; f++) {
			for (model1 *machine : { &m, &second }) {
				machine->m_inputs[0] = uint8_t(~(f >= 900 && f < 906 ? 0x10 : 0));
				assert(machine->set_analog_input(0, 0x80));
				assert(machine->set_analog_input(1, machine == &m && f >= 1050 ? 0xff : 0x30));
				assert(machine->set_analog_input(2, 0x30));
			}
			pair.run_frame();
			if (f == 1200) {
				assert(m.work_ram()[0x1138] == 0x10 && second.work_ram()[0x1138] == 0x10);
				check(m);
				check(second);
			}
		}
		puts("VR menu backdrops: solo and linked selection, seamless brick sides, unchanged 4:3 centre, CPU/parts at 1x/2x");
	}

	static void tile_slide_interpolation()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.set_smooth(true);
		m.m_ram_b[0x1138] = 0x1c;
		m.m_tiles.tile_w(0x5000, 0x8000, 0xffff);
		m.m_tiles.tile_w(0x5004, 0x4000, 0xffff);
		auto &history = m.m_tile_slides[1];
		for (const auto [frame, row0, row1, row2] : {
				std::tuple{ 4, 100, 510, 100 }, std::tuple{ 6, 120, 2, 300 } }) {
			model1::tile_slide_sample sample;
			sample.frame = frame;
			sample.mode = 0x1c;
			sample.hscr = 0x8000;
			sample.vscr = 0x4000;
			sample.ctrl = 0x4000;
			sample.rows[0] = row0;
			sample.rows[1] = row1;
			sample.rows[2] = row2;
			history.push_back(sample);
		}
		m.m_tiles.tile_w(0x4000, 120, 0xffff);
		m.m_tiles.tile_w(0x4001, 2, 0xffff);
		m.m_tiles.tile_w(0x4002, 300, 0xffff);
		m.m_replaying = true;
		std::array<float, model1::SCREEN_H> rows;
		m.m_draw_time = 5;
		assert(m.smooth_tile_slide(1, rows));
		assert(std::fabs(rows[0] - 110) < 0.001f);
		assert(std::fabs(rows[1] - 512) < 0.001f);
		assert(std::fabs(rows[2] - 300) < 0.001f);
		m.m_draw_time = 5.5;
		assert(m.smooth_tile_slide(1, rows));
		assert(std::fabs(rows[0] - 115) < 0.001f);
		assert(std::fabs(rows[1] - 513) < 0.001f);
		m.m_ram_b[0x1138] = 0x07;
		assert(!m.smooth_tile_slide(1, rows));
		puts("Tile slide interpolation: fractional, wrapped, and discontinuous row scrolls checked");
	}

	static void tile_slide_compositor()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.set_smooth(true);
		m.set_render_scale(2);
		m.m_frame = 10;
		m.m_ram_b[0x1138] = 0x1c;
		m.m_tiles.tile_w(0x5000, 0x8000, 0xffff);
		m.m_tiles.tile_w(0x5004, 0x4000, 0xffff);
		m.m_tiles.tile_w(0x4000, 4, 0xffff);
		auto &previous = m.m_tile_slide_hist[8 % model1::SKY_HIST];
		auto &latest = m.m_tile_slide_hist[9 % model1::SKY_HIST];
		previous.frame = 8; previous.mode = 0x1c; previous.rows[0] = 0;
		latest.frame = 9; latest.mode = 0x1c; latest.rows[0] = 4;
		model1::gpu_parts parts;
		assert(m.render_parts(9.5, parts) == 2);
		assert(m.m_tiles.tile_r(0x4000) == 4 && !m.m_tile_slide_interpolating && !m.m_parts);
		previous.rows[0] = 4;
		assert(m.render_parts(9.5, parts) == 1);
		assert(m.m_tiles.tile_r(0x4000) == 4 && !m.m_parts);
		puts("Tile slide compositing: fractional fallback and stationary parts preserve scroll state");
	}

	static void free_camera_path()
	{
		std::istringstream input(
			"at 0 on\n"
			"key 0 pos 0 0 0 look 170 0\n"
			"key +10 rel 10 90 2 look -170 10\n"
			"at +2 pause\n");
		freecam::path path;
		assert(path.load(input));
		freecam::pose pose;
		assert(path.at(5, pose));
		assert(std::fabs(pose.position[0] - 5) < 0.01f);
		assert(std::fabs(pose.position[1] - 1) < 0.01f);
		assert(std::fabs(std::fabs(pose.yaw) - 3.1415926f) < 0.05f);
		std::vector<std::string> events;
		path.events_through(12, [&](const std::string &action) { events.push_back(action); });
		assert((events == std::vector<std::string>{"on", "pause"}));
		std::istringstream looking("key 0 rel 10 90 2 lookat game\n");
		freecam::path look_path;
		assert(look_path.load(looking));
		assert(look_path.at(0, pose));
		assert(std::fabs(pose.yaw + 1.5707963f) < 0.01f);
		std::istringstream invalid("key 1 pos nan 0 0 look 0 0\n");
		assert(!path.load(invalid));
		puts("Free-camera path: interpolation, event timing, and invalid input checked");
	}

	static void rear_camera_transform()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		model1::point_t point;
		point.x = 2; point.y = 3; point.z = 4;
		m.free_cam_point(&point, true);
		assert(point.x == -2 && point.y == 3 && point.z == -4);
		m.free_cam_point(&point, true);
		assert(point.x == 2 && point.y == 3 && point.z == 4);
		m.free_cam_point(&point, false);
		assert(point.x == 2 && point.y == 3 && point.z == 4);

		m.m_rear_view_origin = { 2, 3, 4 };
		m.m_rear_view_up = glm::normalize(glm::vec3(0, 1, 1));
		m.free_cam_point(&point, true);
		assert(point.x == 2 && point.y == 3 && point.z == 4);
		point.z += 2;
		m.free_cam_point(&point, true);
		assert(std::abs(point.x - 2) < 1e-5f && std::abs(point.y - 5) < 1e-5f && std::abs(point.z - 4) < 1e-5f);
	}

	static void rear_camera_interpolated_pivot()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.set_rear_view(true);
		m.m_replaying = true;
		m.m_logic[1].slots.resize(2);
		auto &pivot = m.m_logic[1].slots[1];
		pivot.rear_view_pivot = true;
		pivot.mat[9] = 2; pivot.mat[10] = 3; pivot.mat[11] = 4;
		m.m_blend.resize(2);
		std::copy_n(pivot.mat, 12, m.m_blend[1].begin());
		m.m_blend[1][11] = 8;
		m.m_blend_ok = { 0, 1 };
		m.m_blend_from.resize(2);
		m.m_blend_to.resize(2);
		m.m_blend_light.resize(2);
		m.update_rear_view_origin();
		assert((m.m_rear_view_origin == std::array<float, 3>{ 2, 3, 8 }));
		assert(m.m_replay_slot == 0);
		m.m_blend_ok[1] = 0;
		m.update_rear_view_origin();
		assert((m.m_rear_view_origin == std::array<float, 3>{ 2, 3, 4 }));
		pivot.rear_view_pivot = false;
		m.update_rear_view_origin();
		assert((m.m_rear_view_origin == std::array<float, 3>{}));
		assert(m.m_rear_view_up == glm::vec3(0, 1, 0));
	}

	static void rear_camera_list_pivot()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		// Without ROM or a race, there are no replay camera rigs to read.
		m.m_gameplay.replay_camera_rigs = nullptr;
		m.write32(0x501320, 0x400d00);
		m.write8(0x501d02, 0);
		m.cpu().set_reg(19, 0x400d00);
		m.cpu().set_reg(31, 0x500100);
		m.write32(0x500100, 0xfefb46);
		m.cpu().pc_ref() = 0xff8500;
		m.write32(0x600040, 0xb);
		m.write32(0x610040, 0xb);
		assert(m.m_list_rear_target[0] == 32 && m.m_list_rear_target[1] == 32);
		m.write32(0x500100, 0xfead29);
		m.write32(0x600000, 0xb);
		assert(!m.m_list_rear_target[0] && m.m_list_rear_target[1] == 32);
		m.reset();
		assert(!m.m_list_rear_target[0] && !m.m_list_rear_target[1]);
	}

	static void free_camera_hides_tile_layers()
	{
		for (game::id title : { game::id{ "vr" }, game::id{ "swa" }, game::id{ "wingwar" } }) {
			model1::regions regions;
			regions.title = title;
			model1 m(std::move(regions));
			m.set_free_cam(true);
			m.m_bitmap.allocate(model1::SCREEN_W, model1::SCREEN_H);
			m.m_tile_tmp.allocate(model1::SCREEN_W, model1::SCREEN_H);
			m.m_frame = 1;
			constexpr uint32_t background = 0x00123456, backdrop = 0x00abcdef;
			m.m_pens[0] = background;
			m.m_pens[1] = backdrop;
			for (int i = 0; i < 16; i++) m.m_tiles.char_w(16 + i, 0x1111, 0xffff);
			m.m_tiles.tile_w(0x2001, 1, 0xffff);
			m.m_tiles.tile_w(0x3000, 1, 0xffff);
			m.m_tiles.tile_w(0x6800, 0x8000, 0xffff);
			m.m_tiles.update(m.m_pens);
			for (int layer = 0; layer < 8; layer++) {
				const int flags = layer == 4 || layer == 6 ? segas24_tile::DRAW_OPAQUE : 0;
				m.m_bitmap.fill(background);
				m.draw_tiles(m.m_bitmap, m.m_bitmap.cliprect(), layer, flags);
				bool retained = false;
				for (int y = 0; y < model1::SCREEN_H; y++)
					for (int x = 0; x < model1::SCREEN_W; x++)
						retained |= m.m_bitmap.pix(y, x) == backdrop;
				assert(retained == (layer == 4 || layer == 6));
			}
		}
		puts("Free camera: VR, SWA and Wing War retain opaque backdrops and hide overlay tile layers");
	}

	static void free_camera_parts_layers()
	{
		for (game::id title : { game::id{ "vr" }, game::id{ "swa" }, game::id{ "wingwar" } }) {
			model1::regions regions;
			regions.title = title;
			model1 m(std::move(regions));
			for (float aspect : { 4.0f / 3, 16.0f / 9 })
				for (int scale : { 1, 2 }) {
					m.set_aspect(aspect);
					m.set_render_scale(scale);
					if (m.m_scale == 1 && m.m_ext == 0) continue;
					for (bool freecam : { false, true, false }) {
						m.set_free_cam(freecam);
						model1::gpu_parts parts;
						m.m_parts = &parts;
						m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
						m.m_parts = nullptr;
						auto submitted = [&](int texture) {
							return std::any_of(parts.ops.begin(), parts.ops.end(),
								[&](const auto &op) { return op.tex == texture; });
						};
						assert(submitted(model1::TEX_L6));
						assert(submitted(model1::TEX_L4));
						assert(submitted(model1::TEX_3D));
						assert(submitted(model1::TEX_MID) == !freecam);
						assert(submitted(model1::TEX_TOP) == !freecam);
					}
				}
		}
		puts("Free camera GPU commands: backdrops and 3D retained, overlay commands omitted, restored on exit");
	}

	static void game_2d_layer_visibility()
	{
		model1::regions regions;
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		auto put = [&](int map, int x, int y, uint16_t value) {
			m.tile_write(map * 0x1000 + y * 64 + x, value);
		};
		auto contains = [&](uint16_t entry) {
			const auto hidden = m.m_gameplay.attract_menu_hidden_tiles();
			return std::find(hidden.begin(), hidden.end(), entry) != hidden.end();
		};
		int x = 24;
		for (uint16_t v : {0x8201, 0x8202, 0x8201, 0x8202, 0x8205, 0x8205}) put(0, x++, 4, v);
		put(1, 12, 12, 0x8245);
		put(0, 5, 44, 0x84e4); put(0, 6, 44, 0x84e5);
		put(0, 7, 44, 0x852c); put(0, 8, 44, 0x852d);
		put(0, 17, 36, 0xa081); put(0, 18, 36, 0xa082);
		put(0, 19, 36, 0xa0a5); put(0, 20, 36, 0xa0a6);
		put(0, 59, 45, 0x90a9);
		put(0, 20, 20, 0x9f00);
		assert(contains(4 * 64 + 24) && contains(0x1000 + 12 * 64 + 12));
		assert(contains(36 * 64 + 17) && contains(44 * 64 + 5));
		assert(!contains(45 * 64 + 59));
		assert(!contains(20 * 64 + 20));
		m.set_render_scale(2);
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		const auto before = m.m_tiles.layer_revision(1);
		m.set_attract_menu_open(true);
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		const auto hidden_revision = m.m_tiles.layer_revision(1);
		assert(hidden_revision > before && m.tile_word(4 * 64 + 24) == 0x8201);
		m.set_attract_menu_open(false);
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		assert(m.m_tiles.layer_revision(1) > hidden_revision);
		model1::gpu_parts parts;
		m.m_parts = &parts;
		m.set_attract_menu_open(true);
		m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
		m.m_parts = nullptr;
		assert(std::any_of(parts.ops.begin(), parts.ops.end(),
			[](const auto &op) { return op.tex == model1::TEX_TOP; }));
		assert(std::any_of(parts.ops.begin(), parts.ops.end(),
			[](const auto &op) { return op.tex == model1::TEX_MID; }));
		put(0, 24, 4, 0x8020);
		assert(!contains(0x1000 + 12 * 64 + 12));
		x = 26;
		for (uint16_t v : {0x8201, 0x8202, 0x8201, 0x8202, 0x8205, 0x8205}) put(0, x++, 4, v);
		put(0, 8, 4, 0x8303); put(0, 54, 4, 0x8202);
		assert(contains(4 * 64 + 8) && contains(4 * 64 + 54));
		assert(contains(0x1000 + 12 * 64 + 12));
		put(0, 26, 4, 0x8020);
		assert(!contains(0x1000 + 12 * 64 + 12));
		put(0, 14, 36, 0xa06e); put(0, 15, 36, 0xa055);
		put(0, 16, 36, 0xa09a); put(0, 17, 36, 0xa0af);
		assert(contains(36 * 64 + 14));
		put(0, 14, 36, 0x9f00);
		assert(!contains(36 * 64 + 14));
		put(0, 9, 2, 0xa9cc); put(0, 10, 2, 0xa9cd);
		put(0, 11, 2, 0xa9ce); put(0, 12, 2, 0xa9cf);
		put(0, 15, 19, 0x81cd);
		put(0, 59, 2, 0xa780);
		assert(contains(2 * 64 + 9) && contains(19 * 64 + 15));
		assert(!contains(2 * 64 + 59));
		put(0, 9, 2, 0x8020);
		assert(!contains(19 * 64 + 15));
		put(0, 17, 2, 0xa801); put(0, 18, 2, 0xa802);
		put(0, 19, 2, 0xa801); put(0, 20, 2, 0xa802);
		put(0, 16, 3, 0xa80d); put(0, 17, 3, 0xa80e);
		put(0, 18, 3, 0xa80f); put(0, 19, 3, 0xa810);
		assert(contains(2 * 64 + 17) && contains(19 * 64 + 15));
		put(0, 16, 3, 0x8020);
		assert(!contains(19 * 64 + 15));
		x = 15;
		for (uint16_t v : {0x9d00, 0x9d01, 0x9d01, 0x9d00, 0x9d02, 0x9d03}) put(0, x++, 2, v);
		put(0, 3, 9, 0xae80);
		put(0, 4, 9, 0xae81); put(0, 5, 9, 0xae82); put(0, 6, 9, 0xae83);
		put(0, 21, 21, 0x9c4b);
		assert(contains(2 * 64 + 15) && contains(9 * 64 + 3) && contains(21 * 64 + 21));
		assert(!contains(2 * 64 + 59) && !contains(45 * 64 + 59));
		put(0, 15, 2, 0x8020);
		assert(contains(9 * 64 + 3) && contains(21 * 64 + 21));
		put(0, 3, 9, 0x8020);
		assert(!contains(9 * 64 + 3) && !contains(21 * 64 + 21));
		x = 15;
		for (uint16_t v : {0x9a00, 0x9a00, 0x9a01, 0x9a02, 0x9a03, 0x9a04}) put(0, x++, 2, v);
		assert(contains(2 * 64 + 15) && contains(9 * 64 + 3) && contains(21 * 64 + 21));
		put(0, 6, 9, 0x9a00); put(0, 7, 9, 0x9c46);
		put(0, 8, 9, 0x9c45); put(0, 9, 9, 0x9a00);
		put(0, 4, 22, 0x9b84);
		put(0, 15, 2, 0x8020);
		assert(contains(9 * 64 + 6) && contains(21 * 64 + 21) && contains(22 * 64 + 4));
		put(0, 7, 9, 0x8020);
		assert(!contains(9 * 64 + 6) && !contains(21 * 64 + 21) && !contains(22 * 64 + 4));
		puts("VR attract-menu caption selection and tile restoration passed");
	}

	static void cockpit_coverage()
	{
		constexpr uint32_t soft = 0x80ffffff, blue = 0x000000ff;
		assert(model1::blend_layer_pixel(soft, blue) == 0x007f7fff);
		assert(model1::blend_layer_pixel(soft, model1::KEY) == soft);
		assert(model1::blend_layer_pixel(soft, soft) == 0x40ffffff);
		assert(model1::blend_layer_pixel(model1::KEY, blue) == blue);
		assert(model1::blend_layer_pixel(0, blue) == 0);
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		for (int scale : { 1, 2 }) {
			m.set_render_scale(scale);
			m.m_tiles.update(m.m_pens);
			auto &c = m.cached_layer(3, 0);
			c.px.fill(model1::KEY);
			c.px.pix(100, 10) = soft;
			c.x0[100] = 10;
			c.x1[100] = 11;
			c.sides = true;
			m.m_bitmap.fill(blue);
			m.draw_tiles(m.m_bitmap, m.m_bitmap.cliprect(), 3, 0);
			for (int dy = 0; dy < scale; dy++)
				for (int dx = 0; dx < scale; dx++) assert(m.m_bitmap.pix(100 * scale + dy, 10 * scale + dx) == 0x007f7fff);
			bitmap_rgb32 combined;
			uint64_t key = 0, gen = 0;
			m.parts_composite(combined, key, gen, { 3 });
			assert(combined.pix(100, 10) == soft);
			model1::gpu_parts parts;
			// Compare the CPU's parts compositor with the whole-picture tile path.
			parts.img[model1::TEX_TOP].px = combined.data();
			parts.img[model1::TEX_TOP].w = combined.width();
			parts.img[model1::TEX_TOP].h = combined.height();
			parts.img[model1::TEX_TOP].stride = combined.width();
			model1::gpu_op base{}, top{};
			base.tex = -1;
			base.colour = blue;
			base.dw = top.dw = combined.width() * scale;
			base.dh = top.dh = combined.height() * scale;
			base.clip_x1 = top.clip_x1 = base.dw;
			top.tex = model1::TEX_TOP;
			top.sw = combined.width();
			top.sh = combined.height();
			parts.ops = { base, top };
			assert(model1::compose_pixel(parts, 10 * scale, 100 * scale) == 0x007f7fff);
		}
		puts("Cockpit coverage: transparent edges blend identically in whole-picture and parts composition at 1x/2x");
	}

	static size_t swa_ending_settings(const char *dir, bool native, bool lod, bool full)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_edge_aa(false);
		auto script = game::make_auto_play(title, "complete", 12345, false);
		assert(script);
		if (native) {
			rec::hints hints;
			assert(hints.read("assets/games/swa/swa_map.txt"));
			rec::attach(m.cpu(), "swa");
			assert(rec::build_native(m.program_rom(), hints));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		size_t near = 0, far = 0, limited = 0, extended = 0, pictures = 0;
		const auto result = m.m_gameplay.copro_result;
		m.m_gameplay.copro_result = [&](uint32_t pc, uint32_t value) {
			const uint32_t out = result(pc, value);
			if (m.frame_number() >= 57549) {
				if (pc == 0xdded0) {
					if (value >= 0x14000) {
						limited++;
						assert(full ? out < 0x14000 : out == value);
					}
					if (!lod && out < 0x14000) assert(out == 0);
					if (lod && value < 0x14000) assert(out == value);
				}
				for (uint32_t read : { 0xdde54u, 0xddf87u, 0xde017u, 0xde0a7u })
					if (pc == read && std::bit_cast<float>(value) >= 0) {
						extended++;
						assert(full ? std::bit_cast<float>(out) < 0 : out == value);
					}
			}
			return out;
		};
		const auto object = m.m_gameplay.object;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			if (m.frame_number() >= 57549) {
				if (polygon == (m.read32(0x23c156) & 0x7fffff)) {
					assert(texture == 0x4dbf3);
					near++;
				}
				if (polygon == (m.read32(0x23c15e) & 0x7fffff)) {
					assert(texture == 0x4de96 && lod);
					far++;
				}
			}
			return object(owner, texture, polygon, size, data);
		};
		for (int f = 1; f <= 61000; f++) {
			if (f == 57550) {
				assert(m.read8(0x40f008) == 13 && m.read8(0x40f009) == 9);
				game::swa::set_lod(m, lod);
				game::swa::set_full_draw_distance(m, full);
			}
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.run_frame();
			if (f == 57549) assert(script->check(f, m).empty());
			if (f >= 57560 && f % 60 == 0) {
				m.redraw();
				pictures++;
				assert(m.read8(0x40f008) == 13 && m.read8(0x40f009) == 9);
			}
		}
		printf("SWA ending (%s, LOD %s, distance %s): %zu pictures, near/far %zu/%zu, size/depth cutoffs %zu/%zu\n",
			native ? "native" : "interpreter", lod ? "on" : "off", full ? "Full" : "Arcade", pictures, near, far, limited, extended);
		assert(pictures > 50 && near > 0 && (lod ? far > 0 : far == 0) && limited > 0 && extended > 0);
		return near + far;
	}

	// The Super Star Destroyer's scenery must survive the moving-object eye-crossing guard.
	// Compare the same smoothed pose with that guard disabled only during rasterization;
	// hide moving effects so their intentional suppression cannot mask a missing wall.
	// Nor may its pieces' open gaps be closed as surface steps: the lists show the void beyond,
	// and a step face flashed in at the screen's edges between them.
	// Hyperspace before the first stage (TIME 200, 21:9): C5775 draws its streaks as a 12 x 10 grid of
	// line clusters that spans only the 4:3 view, so a wide picture's sides showed the bare tunnel.
	// Every picture, the in-between ones too, must have streaks at both sides.
	static void swa_wide_hyperspace(const char *dir)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(64.0f / 27);
		m.set_edge_aa(false);
		auto script = game::make_auto_play(title, "recording", 12345, false);
		assert(script);
		int pictures = 0, fewest = 1 << 30;
		for (int f = 1; f <= 7190; f++) {
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(f >= 7130);
			m.run_frame();
			if (f < 7140) continue;
			for (double phase : { 0.25, 0.5, 0.75, 1.0 }) {
				m.render_smooth(f - 1 + phase);
				const int w = m.frame_w(), h = m.frame_h();
				int left = 0, right = 0;
				for (int y = 0; y < h * 3 / 4; y++)
					for (int x = 0; x < w / 5; x++) {
						auto white = [&](int at) { const uint32_t c = m.frame().data()[size_t(y) * w + at]; return (c >> 16 & 255) > 180 && (c >> 8 & 255) > 180 && (c & 255) > 180; };
						left += white(x);
						right += white(w - 1 - x);
					}
				fewest = std::min({ fewest, left, right });
				pictures++;
			}
		}
		printf("SWA hyperspace (21:9): at least %d streak pixels at each side over %d pictures\n", fewest, pictures);
		assert(pictures == 204 && fewest > 10000);
	}
	static void swa_tunnel(const char *dir, float aspect)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(4.0f / 3);   // (the wide view culls differently: the recording's flight leaves the tunnel)
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		auto object = m.m_gameplay.object;
		m.m_gameplay.object = [object](uint32_t owner, uint32_t tex, uint32_t poly, uint32_t size, const float *data) {
			auto effect = object ? object(owner, tex, poly, size, data) : game::object_effects{};
			if (poly < 0x100000 || poly >= 0x16482e) effect.hidden = true;
			return effect;
		};
		const auto *video = m.m_video;
		auto reference_video = *video;
		reference_video.separate_parts = false;
		bool reference = false;
		auto begin = m.m_gameplay.render_begin, end = m.m_gameplay.render_end;
		m.m_gameplay.render_begin = [&] {
			if (begin) begin();
			if (reference) m.m_video = &reference_video;
		};
		m.m_gameplay.render_end = [&] {
			m.m_video = video;
			if (end) end();
		};
		auto script = game::make_auto_play(title, "recording", 12345, false);
		assert(script);
		int pictures = 0;
		size_t different = 0, scenery_pixels = 0;
		uint32_t stepped = 0;
		for (int f = 1; f <= 16220; f++) {
			if (f == 14400) m.set_aspect(aspect);
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(f >= 15980);
			m.run_frame();
			if (f < 15990) continue;
			for (double phase : { 0.25, 0.5, 0.75 }) {
				const uint32_t seen = m.m_seen_objects;
				m.render_smooth(f - 1 + phase);
				stepped += m.m_seen_objects - seen;
				const size_t pixels = size_t(m.frame_w()) * m.frame_h();
				const std::vector<uint32_t> actual(m.frame().data(), m.frame().data() + pixels);
				reference = true;
				m.render_smooth(f - 1 + phase);
				reference = false;
				for (size_t i = 0; i < pixels; i++) {
					different += actual[i] != m.frame().data()[i];
					const uint32_t c = m.frame().data()[i];
					const int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
					scenery_pixels += r > 40 && r == g && g == b;
				}
				pictures++;
			}
		}
		printf("SWA destroyer trench (aspect %.3f): %zu pixels lost to the eye-crossing guard over %d pictures (%zu scenery pixels), %u models stepped\n",
			aspect, different, pictures, scenery_pixels, stepped);
		assert(pictures > 600 && scenery_pixels > size_t(pictures) * 10000 && different == 0 && stepped == 0);
	}
	// The Super Star Destroyer's red girders at the tunnel's end (TIME 97-90, 21:9): each pair must
	// start the girder where the older list has it (a cut shows the newer list whole). The camera's move fitted to the parts' places
	// alone was half a degree off; the girder, huge and close, began every pair a few pixels from
	// its own place and jumped back at each list's picture.
	static void swa_tunnel_girders(const char *dir)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(4.0f / 3);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		auto script = game::make_auto_play(title, "recording", 12345, false);
		assert(script);
		int pairs = 0, off = 0;
		double worst = 0;
		for (int f = 1; f <= 17980; f++) {
			if (f == 14400) m.set_aspect(64.0f / 27);
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(f >= 17800);
			m.run_frame();
			if (f < 17810) continue;
			m.render_smooth(f - 0.875);
			const auto &a = m.m_logic[0].slots, &b = m.m_logic[1].slots;
			for (size_t i = 0; i < b.size() && i < m.m_blend_ok.size(); i++) {
				if (m.m_blend_cut || !m.m_blend_ok[i] || b[i].polys.empty() || b[i].polys[0] != 0x1095895) continue;
				const float *from = m.m_blend_from[i].data();
				double best = 1e30;
				for (const auto &s : a) {
					if (s.polys.empty() || s.polys[0] != 0x1095895) continue;
					double d = 0;
					for (int k = 0; k < 9; k++) d = std::max(d, double(std::fabs(from[k] - s.mat[k])));
					const double far = std::max(std::sqrt(double(s.mat[9]) * s.mat[9] + double(s.mat[10]) * s.mat[10] + double(s.mat[11]) * s.mat[11]), 1.0);
					for (int k = 9; k < 12; k++) d = std::max(d, std::fabs(from[k] - s.mat[k]) / far);
					best = std::min(best, d);
				}
				if (best > 1e29) continue;
				pairs++;
				worst = std::max(worst, best);
				off += best > 0.001;
			}
		}
		printf("SWA destroyer tunnel's end girders (21:9): %d of %d pairs started off the older list's girder (worst %.4f)\n", off, pairs, worst);
		assert(pairs > 100 && off == 0);
	}
	// The Super Star Destroyer's open trench before the tunnel (TIME 155-138): the game draws the
	// surface map (EB0F8) only nine cells ahead, black beyond. Full must add the map's cells past
	// that reach: more scenery around the vanishing point than Arcade, none added with Arcade.
	static void swa_destroyer_distance(const char *dir)
	{
		const game::id title{ "swa" };
		auto run = [&](bool full) {
			model1 m(load_regions(dir, title));
			m.reset();
			m.set_drawing(false);
			m.set_aspect(4.0f / 3);
			m.set_edge_aa(false);
			game::swa::set_full_draw_distance(m, full);
			auto script = game::make_auto_play(title, "recording", 12345, false);
			assert(script);
			int scenery = 0;
			for (int f = 1; f <= 15000; f++) {
				const auto in = script->frame(f, m);
				for (size_t c = 0; c < in.analog.size(); c++)
					if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
				for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
				m.set_drawing(f >= 14600 && f % 25 == 0);
				m.run_frame();
				if (f < 14600 || f % 25) continue;
				const int w = m.frame_w(), h = m.frame_h();
				for (int y = h * 35 / 100; y < h * 55 / 100; y++)
					for (int x = w * 40 / 100; x < w * 60 / 100; x++) {
						const uint32_t c = m.frame().data()[size_t(y) * w + x];
						const int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
						scenery += r > 40 && r == g && g == b;
					}
			}
			const auto state = std::static_pointer_cast<game::swa::gameplay_state>(m.game_state());
			return std::pair{ scenery, state->destroyer_cells };
		};
		const auto [arcade, arcade_cells] = run(false);
		const auto [full, full_cells] = run(true);
		printf("SWA destroyer trench: %d scenery pixels about the vanishing point with Arcade, %d with Full (%llu cells added)\n",
			arcade, full, (unsigned long long)full_cells);
		assert(arcade_cells == 0 && full_cells > 1000 && full > arcade + 500);
	}
	// Stationary camera anchors must not get the surface's missing-step faces: those filled
	// the cruiser's intentional engine gaps with triangles that flashed between pictures.
	static void swa_launch_flashes(const char *dir, float aspect)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		while (m.frame_number() < 13938) m.run_frame();
		m.set_drawing(true);
		std::vector<std::vector<uint32_t>> frames;
		int pictures = 0, worst = 0, flashes = 0;
		while (m.frame_number() < 13990) {
			m.run_frame();
			const int f = int(m.frame_number());
			for (double phase : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				const int w = m.frame_w(), h = m.frame_h();
				frames.emplace_back(m.frame().data(), m.frame().data() + w * h);
				if (frames.size() < 3) continue;
				int colour = 0;
				for (int y = h / 4; y < h * 3 / 4; y++)
					for (int x = w * 3 / 5; x < w; x++) {
						const size_t i = size_t(y) * w + x;
						const auto a = frames[0][i] & 0xffffff, b = frames[1][i] & 0xffffff, c = frames[2][i] & 0xffffff;
						const auto difference = [](uint32_t x, uint32_t y) {
							return std::max({ std::abs(int(x & 255) - int(y & 255)),
								std::abs(int(x >> 8 & 255) - int(y >> 8 & 255)), std::abs(int(x >> 16 & 255) - int(y >> 16 & 255)) });
						};
						colour += difference(a, b) > 40 && difference(b, c) > 40 && difference(a, c) < 10;
					}
				pictures++;
				flashes += colour;
				worst = std::max(worst, colour);
				frames.erase(frames.begin());
			}
		}
		printf("SWA exterior ship (aspect %.3f): %d transient right-side pixels over %d pictures, at most %d a picture\n",
			aspect, flashes, pictures, worst);
		assert(pictures > 90 && worst < 200);
	}
	// The exterior shot after the hangar: the launching X-wing is near the eye, moving slowly
	// enough to be mistaken for scenery by a camera fitted from the fighters' positions.
	static void swa_launch_motion(const char *dir, float aspect, bool lod)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		m.set_edge_aa(false);
		game::swa::set_lod(m, lod);
		while (m.frame_number() < 13590) m.run_frame();
		m.set_drawing(true);
		int pictures = 0, parts = 0, cuts = 0, unblended = 0, early = 0;
		float worst = 0;
		while (m.frame_number() < 14050) {
			m.run_frame();
			const int f = int(m.frame_number());
			for (double phase : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				if (f < 13602) continue;   // the cut and first list with the fighters have no older poses
				pictures++;
				cuts += m.m_blend_cut;
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				for (size_t i = 0; i < b.slots.size(); i++) {
					const auto &s = b.slots[i];
					if (s.polys.empty() || (s.polys[0] != 0x106162d && s.polys[0] != 0x106197c && s.polys[0] != 0x1061d75)) continue;
					parts++;
					if (f < 13640 && std::fabs(s.mat[9]) < 5 && s.mat[11] < 150) early++;
					if (i >= m.m_blend_ok.size() || !m.m_blend_ok[i]) { unblended++; continue; }
					float best = INFINITY;
					for (const auto &older : a.slots) {
						if (older.polys.empty() || older.polys[0] != s.polys[0]) continue;
						float error = 0;
						for (int k = 0; k < 12; k++) error = std::max(error, std::fabs(m.m_blend_from[i][k] - older.mat[k]));
						best = std::min(best, error);
					}
					worst = std::max(worst, best);
				}
			}
		}
		printf("SWA exterior launch (aspect %.3f, LOD %s): %d pictures, %d near-launch parts, %d false cuts, %d unblended of %d parts, older matrix error %.3f\n",
			aspect, lod ? "on" : "off", pictures, early, cuts, unblended, parts, worst);
		assert(pictures > 800 && parts > 10000 && early > 100 && cuts == 0 && unblended == 0 && worst < 0.1f);
	}
	// The camera passes alongside the hangar origin (z = 0), while two copies of a fighter's
	// model move independently. One axis of its folding wing shrinks through zero.
	static void swa_hangar_camera()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		model1::logic_frame a, b, c;
		a.frame = 10, b.frame = 12, c.frame = 14;
		int step = 0;
		for (auto *frame : { &a, &b, &c }) {
			model1::slot hangar;
			hangar.polys = { 0x116aebe };
			hangar.mat[9] = 400 + step * 2, hangar.mat[10] = -200;
			frame->slots.push_back(hangar);
			for (int copy = 0; copy < 2; copy++) {
				model1::slot ship;
				ship.polys = { 0x116878c };
				ship.mat[9] = 20 + copy * 100 + step * (copy ? 2 : 3);
				ship.mat[11] = 600 + copy * 200;
				if (!copy) ship.mat[4] = step == 2 ? -0.00001f : 0.005f;
				frame->slots.push_back(ship);
			}
			step++;
		}
		m.blend_slots(a, b, 0.5);
		assert(!m.m_blend_cut);
		m.blend_slots(b, c, 0.5);
		assert(!m.m_blend_cut && m.m_camera_sure);
		for (size_t i = 0; i < c.slots.size(); i++) assert(m.m_blend_ok[i]);
		for (size_t i = 1; i < c.slots.size(); i++)
			for (int k = 0; k < 12; k++) assert(std::fabs(m.m_blend_from[i][k] - b.slots[i].mat[k]) < 0.001f);
		assert(std::fabs(m.m_blend[1][9] - 24.5f) < 0.001f);
		printf("SWA hangar camera: side-on origin is no cut; ships keep their own motion and folding axes blend\n");
	}

	// The hangar exit's continuous orbit must not become cuts or pull the launching X-wing
	// back to the place predicted for stationary scenery between successive game pictures.
	static void swa_hangar_motion(const char *dir, float aspect, bool lod)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		m.set_edge_aa(false);
		game::swa::set_lod(m, lod);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 12520) m.run_frame();
		m.set_drawing(true);
		int pictures = 0, cuts = 0, unblended = 0, parts = 0;
		float worst = 0;
		const std::set<uint32_t> xwing{ 0x1167c4b, 0x1167f9a, 0x1168393, 0x1168b71, 0x116878c };
		while (m.frame_number() < 13590) {
			m.run_frame();
			const int f = int(m.frame_number());
			for (double phase : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				if (f < 12530) continue;
				pictures++;
				cuts += m.m_blend_cut;
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				for (size_t i = 0; i < b.slots.size(); i++) {
					const auto &s = b.slots[i];
					if (s.polys.empty() || !xwing.count(s.polys[0])) continue;
					parts++;
					if (i >= m.m_blend_ok.size() || !m.m_blend_ok[i]) { unblended++; continue; }
					float best = INFINITY;
					for (const auto &older : a.slots) {
						if (older.polys.empty() || older.polys[0] != s.polys[0]) continue;
						float error = 0;
						for (int k = 0; k < 12; k++) error = std::max(error, std::fabs(m.m_blend_from[i][k] - older.mat[k]));
						best = std::min(best, error);
					}
					worst = std::max(worst, best);
				}
			}
		}
		printf("SWA hangar exit (aspect %.3f, LOD %s): %d pictures, %d false cuts, %d unblended of %d X-wing parts, older matrix error %.3f\n",
			aspect, lod ? "on" : "off", pictures, cuts, unblended, parts, worst);
		assert(pictures > 2000 && parts > 10000 && cuts == 0 && unblended == 0 && worst < 0.1f);
	}
	// The final stage's tunnel mouth seen from the trench's end and on into the tunnel (TIME 140-129,
	// 2:1): every part lies on the tunnel's axis, and the game re-turns its symmetric cross-sections a
	// quarter turn now and then. Places on one line leave the camera's roll about it free: fitted half
	// a turn or a quarter round, the parts were blended from there, the tunnel spun into a black,
	// garbled screen; fitted with no roll, the camera's own roll was dropped and the tunnel stepped
	// round at each list. Each part the camera's move carries must start its pair where the older
	// list has a copy of its model, and no picture between may be far blacker than the list's own.
	static void swa_tunnel_mouth(const char *dir)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(4.0f / 3);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		auto script = game::make_auto_play(title, "complete", 12345, false);
		assert(script);
		int pictures = 0, garbled = 0, pairs = 0, parts = 0, off = 0;
		int last_pair = -1;
		for (int f = 1; f <= 50900; f++) {
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			if (f == 49570) m.set_aspect(2.0f);
			m.set_drawing(f >= 50566);
			m.run_frame();
			if (f < 50572) continue;
			const int w = m.frame_w(), h = m.frame_h();
			auto black = [&] {
				int n = 0;
				for (int y = h / 6; y < h / 2; y++)
					for (int x = 0; x < w; x++) n += (m.frame().data()[size_t(y) * w + x] & 0xffffff) == 0;
				return n * 100 / (w * h / 3);
			};
			const int shown = black();
			for (double phase : { 0.25, 0.5, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				if (f < 50640) garbled += black() > shown + 25;
				pictures++;
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				if (m.m_blend_cut || int(b.frame) == last_pair) continue;
				last_pair = int(b.frame);
				pairs++;
				for (size_t i = 0; i < b.slots.size() && i < m.m_blend_ok.size(); i++) {
					if (!m.m_blend_ok[i] || b.slots[i].polys.empty() || !(m.m_cam_res[i] >= 0 && m.m_cam_res[i] <= 0.02f)) continue;
					const float *from = m.m_blend_from[i].data();
					double best = INFINITY;
					for (const auto &sa : a.slots) {
						if (sa.polys.empty() || sa.polys[0] != b.slots[i].polys[0]) continue;
						double d = 0, t = 0, la = 0, lf = 0;
						for (int r = 9; r < 12; r++) d += (sa.mat[r] - from[r]) * (sa.mat[r] - from[r]);
						for (int k = 0; k < 9; k++) t += sa.mat[k] * from[k], la += sa.mat[k] * sa.mat[k], lf += from[k] * from[k];
						const double turn = std::acos(std::clamp((t / std::sqrt(la * lf / 9) - 1) / 2, -1.0, 1.0)) * 180 / M_PI;
						best = std::min(best, 100 * std::sqrt(d) / std::max(std::fabs(double(sa.mat[11])), 200.0) + turn);
					}
					if (!std::isfinite(best)) continue;
					parts++;
					off += best > 3;   // (over 3 degrees, or 3% of its depth, from the older list's copy)
				}
			}
		}
		printf("SWA tunnel mouth: %d of %d pictures garbled; %d of %d carried parts over %d pairs started off the older list\n",
			garbled, pictures, off, parts, pairs);
		assert(pictures > 900 && garbled == 0 && pairs > 150 && parts > 3000 && off * 100 < parts);
	}
	// The Super Star Destroyer's core approach: the red scaffold overhead is the one still part,
	// with the cockpit, its sights and the player's shots (chains of segments flying off from the
	// eye) outnumbering it. Every 4th list lacks the flickering beams that otherwise outvote them:
	// fitted to those parts, or voted a cut by them, each such pair was taken for a cut, the
	// scaffold carried on past the list, then held a frame and leapt. No picture between the
	// approach's two camera cuts and the core may be a cut, the scaffold blended in every one.
	static void swa_core_scaffold(const char *dir)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(4.0f / 3);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		auto script = game::make_auto_play(title, "recording", 12345, false);
		assert(script);
		int pictures = 0, cuts = 0, scaffold = 0, held = 0;
		for (int f = 1; f <= 18200; f++) {
			if (f == 14400) m.set_aspect(64.0f / 27);
			const auto in = script->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(f >= 18006);
			m.run_frame();
			if (f < 18012) continue;
			for (double phase : { 0.25, 0.5, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				pictures++;
				cuts += m.m_blend_cut;
				const auto &b = m.m_logic[1];
				for (size_t i = 0; i < b.slots.size() && i < m.m_blend_ok.size(); i++)
					if (!b.slots[i].polys.empty() && b.slots[i].polys[0] == 0x1095895) scaffold++, held += !m.m_blend_ok[i];
			}
		}
		printf("SWA core scaffold: %d of %d pictures cut; scaffold unblended in %d of %d\n", cuts, pictures, held, scaffold);
		assert(pictures > 500 && cuts == 0 && scaffold > 500 && held == 0);
	}
	// R2-D2 lowered into the X-wing (attract mode, before the hangar exit) rides with the camera:
	// each pair must start his parts where the older list has them, not where world scenery would be.
	static void swa_hangar_r2(const char *dir, float aspect)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		m.set_edge_aa(false);
		while (m.frame_number() < 11970) m.run_frame();
		m.set_drawing(true);
		int pictures = 0, unblended = 0, parts = 0;
		float worst = 0;
		const std::set<uint32_t> r2{ 0x116284d, 0x1162a16, 0x1162fd1 };
		while (m.frame_number() < 12515) {
			m.run_frame();
			const int f = int(m.frame_number());
			for (double phase : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				if (m.m_blend_cut) continue;
				pictures++;
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				for (size_t i = 0; i < b.slots.size(); i++) {
					const auto &s = b.slots[i];
					if (s.polys.empty() || !r2.count(s.polys[0])) continue;
					parts++;
					if (i >= m.m_blend_ok.size() || !m.m_blend_ok[i]) { unblended++; continue; }
					float best = INFINITY;
					for (const auto &older : a.slots) {
						if (older.polys.empty() || older.polys[0] != s.polys[0]) continue;
						float error = 0;
						for (int k = 0; k < 12; k++) error = std::max(error, std::fabs(m.m_blend_from[i][k] - older.mat[k]));
						best = std::min(best, error);
					}
					if (best < INFINITY) worst = std::max(worst, best);
				}
			}
		}
		printf("SWA hangar R2-D2 (aspect %.3f): %d pictures, %d unblended of %d parts, older matrix error %.3f\n", aspect, pictures, unblended, parts, worst);
		assert(pictures > 500 && parts > 1000 && unblended * 20 < parts && worst < 0.05f);
	}
	static void swa_wrap_smooth(const char *dir, bool native, bool lod)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		game::swa::set_lod(m, lod);
		game::swa::set_full_draw_distance(m, true);
		if (native) {
			rec::hints hints;
			assert(hints.read("assets/games/swa/swa_map.txt"));
			rec::attach(m.cpu(), "swa");
			assert(rec::build_native(m.program_rom(), hints));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		while (m.frame_number() < 6000) m.run_frame();
		m.set_drawing(true);
		size_t render_passes = 0, hud_frames = 0;
		const auto render_begin = m.m_gameplay.render_begin;
		m.m_gameplay.render_begin = [&] {
			render_passes++;
			if (render_begin) render_begin();
		};
		for (int frame : { 6072, 6142, 6250, 6972, 7400, 8000, 9000 }) {
			while (m.frame_number() < uint64_t(frame)) m.run_frame();
			for (int scale : { 1, 3 }) {
				m.set_render_scale(scale);
				for (double fraction : { .25, .5, .75 }) {
					const double now = frame - fraction;
					model1::gpu_parts parts;
					render_passes = 0;
					const int kind = m.render_parts(now, parts, false);
					assert(kind == 1 || (kind == 2 && m.m_above_hud_seen));
					assert(render_passes == (kind == 2 ? 4u : m.m_above_hud_seen ? 2u : 1u));
					hud_frames += m.m_above_hud_seen;
					std::vector<uint32_t> pixels;
					if (kind == 1) model1::compose_cpu(parts, m.frame_w(), m.frame_h(), pixels);
					else pixels.assign(m.frame().data(), m.frame().data() + size_t(m.frame_w()) * m.frame_h());
					m.m_redrawing = true;
					assert(m.render_smooth(now, false));
					m.m_redrawing = false;
					assert(std::equal(pixels.begin(), pixels.end(), m.frame().data()));
				}
			}
		}
		assert(hud_frames > 0);
		if (native) assert(rec::fallback_count() == 0);
		printf("SWA %s LOD %s: smooth parts match whole frames at 1x/3x\n",
			native ? "native" : "interpreter", lod ? "on" : "off");
	}
	static void copy_bounds_and_sort()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		auto &view = *m.m_view;
		view.init_translation_matrix();
		view.a_left = view.a_top = -0.5f;
		view.a_right = view.a_bottom = 0.5f;
		const game::model_bounds bounds{ { 0, 0, 0 }, { 1, 2, 3 }, 4 };
		view.translation[11] = 10;
		assert(!view.outside(bounds));
		view.translation[9] = 20;
		assert(view.outside(bounds));
		view.translation[9] = 5;
		assert(!view.outside(bounds));   // intersects the right edge
		view.translation[9] = 0;
		view.translation[10] = -20;
		assert(view.outside(bounds));
		view.translation[10] = 0;
		view.translation[11] = -10;
		assert(view.outside(bounds));
		view.translation[0] = 20;
		view.translation[11] = 10;
		view.translation[9] = 20;
		assert(!view.outside(bounds));   // scaled bounds still intersect

		for (const bool narrow : { false, true }) for (int count : { 0, 1, 255, 256, 4096, 32768 }) {
			std::vector<model1::quad_t *> expected;
			uint32_t random = 12345;
			for (int i = 0; i < count; i++) {
				auto &q = m.m_quaddb[i];
				random = random * 1664525u + 1013904223u;
				q.z = i % 2 ? std::bit_cast<float>(random & 0xff7fffffu) : float((i * 7919) % 127 - 63);
				if (i % 23 == 0) q.z = 0.0f;
				if (i % 29 == 0) q.z = -0.0f;
				q.foreground = i % 17 == 0;
				if (narrow) { q.z = 1000.0f + float(random % 7); q.foreground = false; }   // (passes skipped: high bytes the same)
				expected.push_back(&q);
			}
			m.m_quadpt = m.m_quaddb.get() + expected.size();
			std::qsort(expected.data(), expected.size(), sizeof(expected[0]), [](const void *a, const void *b) {
				return (*static_cast<model1::quad_t *const *>(a))->compare(*static_cast<model1::quad_t *const *>(b));
			});
			m.sort_quads();
			assert(std::equal(expected.begin(), expected.end(), m.m_quadind.get()));
		}
	}

	static void swa_wrap_transition(const char *dir, bool native, bool lod)
	{
		model1 m(load_regions(dir, game::id{ "swa" })), arcade(load_regions(dir, game::id{ "swa" }));
		for (model1 *machine : { &m, &arcade }) {
			machine->reset();
			machine->set_drawing(false);
			game::swa::set_lod(*machine, lod);
		}
		game::swa::set_full_draw_distance(arcade, false);
		m.set_aspect(16.0f / 9);
		arcade.set_aspect(16.0f / 9);
		if (native) {
			rec::hints hints;
			assert(hints.read("assets/games/swa/swa_map.txt"));
			rec::attach(m.cpu(), "swa");
			assert(rec::build_native(m.program_rom(), hints));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		game::swa::set_full_draw_distance(m, true);
		const auto state = std::static_pointer_cast<game::swa::gameplay_state>(m.game_state());
		const auto no_periodic_extras = [](const model1 &machine) {
			for (const auto &list : machine.m_list_extra)
				for (const auto &[matrix, extras] : list)
					for (const auto &extra : extras) assert(!extra.transform);
		};
		size_t arcade_asteroids = 0, arcade_ships = 0;
		const auto arcade_object = arcade.m_gameplay.object;
		arcade.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			if (polygon == (arcade.read32(0x23ba7a) & 0x7fffff) || polygon == (arcade.read32(0x23ba76) & 0x7fffff)) arcade_asteroids++;
			if (polygon == (arcade.read32(0x9b584) & 0x7fffff) || polygon == (arcade.read32(0x9a63c) & 0x7fffff) ||
				polygon == (arcade.read32(0x9a63c + 8) & 0x7fffff)) arcade_ships++;
			return arcade_object(owner, texture, polygon, size, data);
		};
		struct ship_sample { glm::vec3 view, relative; float fade; bool asteroid, cluster = false; };
		std::vector<ship_sample> ships;
		std::set<uint32_t> globe_polygons, approach_models;
		const auto object = m.m_gameplay.object;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			if (m.read8(0x40f008) == 3 && m.read8(0x40f770) == 2) {
				for (auto [model, colour] : { std::pair{0x23b682u, 0x44f9fu}, {0x23b686u, 0x450dau},
					{0x23b68au, 0x451a7u}, {0x23b68eu, 0x451a8u}, {0x23b692u, 0x45224u}, {0x23b696u, 0x452a0u} })
					if (polygon == (m.read32(model) & 0x7fffff)) {
						assert(texture == colour);
						assert(lod || model < 0x23b68e);
						globe_polygons.insert(model);
					}
			}
			// Track ship bodies, asteroid clusters and DB88C's small-rock clusters at their final renderer matrices.
			const bool cluster = polygon == (m.read32(0x23beba) & 0x7fffff);
			const bool asteroid = cluster || polygon == (m.read32(0x23ba7a) & 0x7fffff) || polygon == (m.read32(0x23ba76) & 0x7fffff);
			if (asteroid || polygon == (m.read32(0x9b584) & 0x7fffff) ||
				polygon == (m.read32(0x9a63c) & 0x7fffff) ||
				polygon == (m.read32(0x9a63c + 2 * 4) & 0x7fffff)) {
				const auto *v = m.m_view->translation;
				glm::mat3 rotation(glm::vec3(v[0], v[1], v[2]) / 2.48f,
					glm::vec3(v[3], v[4], v[5]) / 2.48f, glm::vec3(v[6], v[7], v[8]) / 2.48f);
				if (asteroid)
					for (int c = 0; c < 3; c++)
						for (int r = 0; r < 3; r++)
							rotation[c][r] = std::bit_cast<float>(m.read32(0x40f570 + 4 * (3 * c + r)));
				const glm::vec3 view(v[9], v[10], v[11]);
				ships.push_back({ view, glm::inverse(rotation) * view, m.m_object_fade, asteroid, cluster });
			}
			return object(owner, texture, polygon, size, data);
		};
		std::map<int, decltype(ships)> frames;
		size_t death_star_frames = 0;
		const auto read32_value = m.m_gameplay.read32_value;
		m.m_gameplay.read32_value = [&](uint32_t pc, uint32_t address, uint32_t value) {
			const auto result = read32_value(pc, address, value);
			if (pc == 0xc18af && address == m.cpu().reg(20) + 2 && m.read8(0x40f008) == 3 && m.read8(0x40f770) == 2 &&
				(value == 0x23b68e || value == 0x23b692 || value == 0x23b696)) {
				approach_models.insert(value);
				assert(result == (lod ? value : value - 12));
			}
			return result;
		};
		for (int f = 1; f <= 29000; f++) {
			m.run_frame();
			arcade.run_frame();
			assert(m.nvram() == arcade.nvram() && m.work_ram() == arcade.work_ram());
			if (m.read8(0x40f008) == 3 && m.read8(0x40f770) == 2 && f % 100 == 0) {
				assert(!state->z_wrap_prefetched && state->asteroid_objects.empty());
				ships.clear();
				m.redraw();
				arcade_asteroids = 0;
				arcade.redraw();
				assert(arcade_asteroids == 0);
				assert(std::none_of(ships.begin(), ships.end(), [](const auto &s) { return s.asteroid; }));
				death_star_frames++;
			}
			if ((f >= 6072 && f <= 6180) || (f >= 6968 && f <= 6972)) {
				ships.clear();
				m.redraw();
				frames[f] = ships;
				const std::vector<uint32_t> pixels(m.frame().data(), m.frame().data() + m.frame_w() * m.frame_h());
				auto saved0 = m.m_list_extra[0], saved1 = m.m_list_extra[1];
				for (auto &list : m.m_list_extra)
					for (auto &[matrix, extras] : list)
						for (auto &extra : extras) extra.bounds.reset();
				m.redraw();
				assert(std::equal(pixels.begin(), pixels.end(), m.frame().data()));
				m.m_list_extra[0] = std::move(saved0);
				m.m_list_extra[1] = std::move(saved1);
				ships = frames[f];
				arcade_asteroids = arcade_ships = 0;
				arcade.redraw();
				no_periodic_extras(arcade);
				assert(!std::static_pointer_cast<game::swa::gameplay_state>(arcade.game_state())->z_wrap_prefetched);
			}
			if (f == 6072) {
				assert(!state->destroyer_manager && state->destroyer_models.empty() && state->asteroid_objects.empty());
				assert(std::count_if(ships.begin(), ships.end(), [](const auto &s) { return s.asteroid && !s.cluster; }) >= 5);
				assert(std::count_if(ships.begin(), ships.end(), [](const auto &s) { return s.cluster; }) >= 5);
				assert(arcade_asteroids == 0 && arcade_ships == 0);
			}
			if (f == 6102) assert(state->asteroid_objects.size() == 38 + 5);
			if (f == 6142) assert(arcade_asteroids > 0 && arcade_ships > 0);
			if (f == 6142) {
				size_t duplicates = 0;
				for (size_t a = 0; a < ships.size(); a++)
					for (size_t b = 0; b < a; b++)
						if (ships[a].asteroid && ships[b].asteroid && glm::length(ships[a].view - ships[b].view) < 1) duplicates++;
				assert(duplicates == 0);
			}
			if (f == 6138) assert(state->destroyer_models.empty() && state->destroyer_manager);
			if (f == 6142 || f == 6972) {
				m.set_render_scale(3);
				m.redraw();
				const std::vector<uint32_t> pixels(m.frame().data(), m.frame().data() + m.frame_w() * m.frame_h());
				auto saved0 = m.m_list_extra[0], saved1 = m.m_list_extra[1];
				for (auto &list : m.m_list_extra)
					for (auto &[matrix, extras] : list)
						for (auto &extra : extras) extra.bounds.reset();
				m.redraw();
				assert(std::equal(pixels.begin(), pixels.end(), m.frame().data()));
				m.m_list_extra[0] = std::move(saved0);
				m.m_list_extra[1] = std::move(saved1);
				m.set_render_scale(1);
			}
		}
		for (const auto &[after, samples] : frames) {
			const int before = after - 1;
			if (!frames.contains(before)) {
				assert(samples.size() >= 5);
				continue;
			}
			assert(frames[before].size() >= 5 && frames[after].size() >= 5);
			for (const auto &ship : samples) {
				if (ship.fade <= 0.17f || ship.view.z <= 0 ||
					std::fabs(ship.view.x) >= ship.view.z || std::fabs(ship.view.y) >= ship.view.z) continue;
				float nearest = INFINITY;
				for (const auto &previous : frames[before])
					if (ship.asteroid == previous.asteroid && ship.cluster == previous.cluster) nearest = std::min(nearest, glm::length(ship.relative - previous.relative));
				if (nearest > 4096) {
					fprintf(stderr, "SWA %s appeared at frame %d: (%g, %g, %g), nearest previous object %g units away\n",
						ship.cluster ? "rock cluster" : ship.asteroid ? "asteroid" : "ship", after, ship.view.x, ship.view.y, ship.view.z, nearest);
					assert(false);
				}
			}
		}
		assert(death_star_frames >= 30);
		assert(approach_models == (std::set<uint32_t>{0x23b68e, 0x23b692, 0x23b696}));
		assert(globe_polygons == (lod
			? std::set<uint32_t>{0x23b682, 0x23b686, 0x23b68a, 0x23b68e, 0x23b692, 0x23b696}
			: std::set<uint32_t>{0x23b682, 0x23b686, 0x23b68a}));
		printf("SWA %s LOD %s: fleet, asteroids and rock clusters present from first scene picture (6072); continuous through 6180 and 6968-6972; no asteroids in Death Star demo; globe models follow LOD setting; Arcade has no periodic extras\n",
			native ? "native" : "interpreter", lod ? "on" : "off");
		game::swa::set_full_draw_distance(m, false);
		for (int f = 0; f < 10; f++) {
			m.run_frame();
			arcade.run_frame();
			assert(m.nvram() == arcade.nvram() && m.work_ram() == arcade.work_ram());
		}
		m.redraw();
		arcade.redraw();
		assert(std::equal(m.frame().data(), m.frame().data() + m.frame_w() * m.frame_h(), arcade.frame().data()));
		assert(!state->z_wrap_prefetched);
		if (native) assert(rec::fallback_count() == 0);
	}

	static void overlay_priority()
	{
		for (int scale : { 1, 2 })
			for (float aspect : { 4.0f / 3, 16.0f / 9 }) {
				model1::regions regions;
				regions.title = game::id{ "swa" };
				model1 m(std::move(regions));
				m.set_render_scale(scale);
				m.set_aspect(aspect);
				m.m_pens[1] = 0x00ff00;
				m.m_pens[2] = 0x000000;
				m.m_pens[3] = 0xffffff;
				for (int i = 0; i < 16; i++) {
					m.m_tiles.char_w(16 + i, 0x1111, 0xffff);
					m.m_tiles.char_w(32 + i, 0x2222, 0xffff);
					m.m_tiles.char_w(48 + i, 0x3333, 0xffff);
				}
				m.m_tiles.tile_w(0, 0x8001, 0xffff);
				m.m_tiles.tile_w(1, 0x8002, 0xffff);
				m.m_tiles.tile_w(2, 3, 0xffff);
				m.m_tiles.update(m.m_pens);
				auto &bitmap = m.m_bitmap;
				bitmap.fill(0x808080);
				for (int layer : { 7, 5, 3, 1 }) m.draw_tiles(bitmap, bitmap.cliprect(), layer, 0);
				m.build_overlay_mask(bitmap, bitmap.cliprect());
				bitmap.fill(0xffff00);
				m.apply_overlay_stencil(bitmap, bitmap.cliprect());
				for (int y = 0; y < bitmap.height(); y++)
					for (int x = 0; x < bitmap.width(); x++) {
						const bool feature = y < 8 * scale && x >= m.m_ext * scale && x < (m.m_ext + 8) * scale;
						assert(bitmap.pix(y, x) == (feature ? 0x00ff00u : 0xffff00u));
					}
			}
		puts("Overlay priority: only HUD features mask foreground polygons, not dark HUD or bright backgrounds");
	}

	static void free_camera_above_hud()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		regions.polygons.resize(12 * sizeof(uint32_t));
		model1 m(std::move(regions));
		const std::array<uint32_t, 9> commands{
			0x41, 0x40000, 0, 1,
			1, 0x40000, 6, 1,
			0xf
		};
		for (size_t i = 0; i < commands.size(); i++) {
			m.m_display_list0[2 * i] = uint16_t(commands[i]);
			m.m_display_list0[2 * i + 1] = uint16_t(commands[i] >> 16);
		}
		m.m_listctl[1] = 0x1f;
		m.m_logic[1].list.assign(m.m_display_list0, m.m_display_list0 + 2 * commands.size());
		std::vector<uint32_t> objects;
		m.m_gameplay.object = [&](uint32_t, uint32_t, uint32_t polygon, uint32_t, const float *) {
			objects.push_back(polygon);
			game::object_effects effect;
			effect.hidden = true;
			return effect;
		};
		for (bool replaying : { false, true }) {
			m.m_replaying = replaying;
			for (bool freecam : { false, true, false }) {
				m.set_free_cam(freecam);
				m.m_above_hud_seen = false;
				objects.clear();
				m.tgp_render(m.m_bitmap, m.m_bitmap.cliprect(), model1::RENDER_BELOW_HUD);
				assert((objects == std::vector<uint32_t>{ 6 }));
				assert(m.m_above_hud_seen == !freecam);
				objects.clear();
				m.tgp_render(m.m_bitmap, m.m_bitmap.cliprect(), model1::RENDER_ABOVE_HUD);
				assert(objects == (freecam ? std::vector<uint32_t>{} : std::vector<uint32_t>{ 0 }));
			}
		}
		puts("Free camera: above-HUD radar objects hidden, world objects retained, restored on exit in regular/replayed lists");
	}

	static void swa_overlay_parts()
	{
		for (const char *title : { "swa", "vr" }) {
			model1::regions regions;
			regions.title = game::id{ title };
			regions.polygons.resize(12 * sizeof(uint32_t));
			model1 m(std::move(regions));
			m.set_aspect(16.0f / 9);
			const std::array<uint32_t, 5> commands{ 0x41, 0x40000, 0, 1, 0xf };
			for (size_t i = 0; i < commands.size(); i++) {
				m.m_display_list0[2 * i] = uint16_t(commands[i]);
				m.m_display_list0[2 * i + 1] = uint16_t(commands[i] >> 16);
			}
			m.m_listctl[1] = 0x1f;
			m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
				game::object_effects effect;
				effect.hidden = true;
				return effect;
			};
			model1::gpu_parts parts;
			m.m_parts = &parts;
			m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
			assert(m.m_above_hud_seen);
			if (std::string(title) == "swa") {
				assert(!m.m_parts_whole);
				assert(m.m_overlay_bounds.max_x < m.m_overlay_bounds.min_x);
				const auto top = std::find_if(parts.ops.begin(), parts.ops.end(),
					[](const auto &op) { return op.tex == model1::TEX_TOP; });
				const auto overlay = std::find_if(parts.ops.begin(), parts.ops.end(),
					[](const auto &op) { return op.tex == model1::TEX_OVERLAY; });
				assert(top != parts.ops.end() && overlay != parts.ops.end() && top < overlay);
				assert(parts.img[model1::TEX_OVERLAY].px);

				m.m_overlay_separate = true;
				m.m_quadind[0] = m.m_quaddb.get();
				model1::point_t point;
				for (auto &p : m.m_quaddb[0].p) p = &point;
				m.m_quaddb[0].col = 0xff;
				m.m_quadpt = m.m_quaddb.get() + 1;
				m.m_view->x1 = 10; m.m_view->x2 = 30;
				m.m_view->y1 = 20; m.m_view->y2 = 40;
				m.draw_quads(m.m_overlay, rectangle(15, 50, 25, 50));
				assert(m.m_overlay_bounds.min_x == 15 && m.m_overlay_bounds.max_x == 30);
				assert(m.m_overlay_bounds.min_y == 25 && m.m_overlay_bounds.max_y == 40);
				m.m_view->x1 = 40; m.m_view->x2 = 60;
				m.m_view->y1 = 5; m.m_view->y2 = 30;
				m.draw_quads(m.m_overlay, rectangle(0, 100, 0, 100));
				assert(m.m_overlay_bounds.min_x == 15 && m.m_overlay_bounds.max_x == 60);
				assert(m.m_overlay_bounds.min_y == 5 && m.m_overlay_bounds.max_y == 40);
				m.m_quadpt = m.m_quaddb.get();
				m.m_view->x1 = 0; m.m_view->x2 = 100;
				m.m_view->y1 = 0; m.m_view->y2 = 100;
				m.draw_quads(m.m_overlay, rectangle(0, 100, 0, 100));
				assert(m.m_overlay_bounds.min_x == 15 && m.m_overlay_bounds.max_x == 60);
				assert(m.m_overlay_bounds.min_y == 5 && m.m_overlay_bounds.max_y == 40);

				m.m_quaddb[0].col = 0x01000000;
				m.m_quadpt = m.m_quaddb.get() + 1;
				m.draw_quads(m.m_overlay, m.m_overlay.cliprect());
				assert(m.m_parts_whole);
				m.m_overlay_separate = false;
				m.m_quadpt = m.m_quaddb.get();
				m.m_parts_whole = false;
				m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
				assert(m.m_overlay_bounds.max_x < m.m_overlay_bounds.min_x);
			} else {
				assert(m.m_parts_whole);
			}
			m.m_parts = nullptr;
			m.set_smooth(true);
			m.m_logic[1].list.assign(m.m_display_list0, m.m_display_list0 + 2 * commands.size());
			m.index_objects(m.m_logic[1]);
			assert(m.m_logic[1].above_hud);
			assert(m.render_parts(3, parts) == (std::string(title) == "swa" ? 1 : 2));
		}
	}

	static void swa_name_entry(const char *dir)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		auto play = game::make_auto_play(title, "", 12345, false);
		assert(play);
		for (int f = 1; f <= 15750; f++) {
			const auto in = play->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t c = 0; c < in.pressed.size(); c++)
				m.m_inputs[c] = uint8_t(~in.pressed[c]);
			m.run_frame();
		}

		for (int scale : { 1, 2 }) {
			m.set_render_scale(scale);
			m.screen_update(m.m_bitmap, m.m_bitmap.cliprect());
			assert(m.m_above_hud_seen);
			bitmap_rgb32 unmasked;
			unmasked.allocate(m.frame_w(), m.frame_h());
			std::copy_n(m.frame().data(), size_t(m.frame_w()) * m.frame_h(), unmasked.data());
			m.tgp_render(unmasked, unmasked.cliprect(), model1::RENDER_ABOVE_HUD);
			size_t yellow = 0;
			for (int y = 50 * scale; y < m.frame_h(); y++)
				for (int x = 0; x < m.frame_w(); x++) {
					const uint32_t pixel = m.m_bitmap.pix(y, x);
					assert(pixel == unmasked.pix(y, x));
					if ((pixel & 0xffff00) == 0xffff00 && (pixel & 0xff) == 0) yellow++;
				}
			assert(yellow > size_t(1000 * scale * scale));
			printf("SWA name entry (%dx): %zu yellow letter pixels, no masking by the photograph\n", scale, yellow);
		}
	}

	static void swa_name_fall(const char *dir, float aspect)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(dir, title));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		auto play = game::make_auto_play(title, "", 12345, false);
		assert(play);
		int last = -1;
		int samples = 0, moving = 0, wrong = 0;
		for (int f = 1; f <= 16300; f++) {
			const auto in = play->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t c = 0; c < in.pressed.size(); c++) m.m_inputs[c] = uint8_t(~in.pressed[c]);
			m.set_drawing(f >= 15000);
			m.run_frame();
			if (f < 15002) continue;
			m.render_smooth(f - 0.5);
			const auto &a = m.m_logic[0], &b = m.m_logic[1];
			if (!b.above_hud || b.frame == last) continue;
			last = b.frame;
			if (f < 16030) continue;
			for (double phase : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				assert(!m.m_blend_cut && m.m_last_alpha > 0 && m.m_last_alpha < 1);
				for (size_t i = 0; i < b.slots.size(); i++) {
					const auto &s = b.slots[i];
					if (!s.above_hud || s.polys.empty()) continue;
					if (!m.m_blend_ok[i]) continue;
					bool own = false;
					for (const auto &old : a.slots)
						if (old.above_hud && old.polys == s.polys) {
							float error = 0;
							for (int k = 0; k < 12; k++) error = std::max(error, std::fabs(old.mat[k] - m.m_blend_from[i][k]));
							own |= error < 0.001f;
						}
					wrong += !own;
					const bool falls = std::fabs(s.mat[10] - m.m_blend_from[i][10]) > 1;
					moving += falls;
					float from_distance = 0, to_distance = 0;
					for (int k = 9; k < 12; k++) {
						assert(std::isfinite(m.m_blend[i][k]));
						from_distance += std::pow(m.m_blend[i][k] - m.m_blend_from[i][k], 2);
						to_distance += std::pow(m.m_blend[i][k] - s.mat[k], 2);
					}
					if (falls) assert(from_distance > 0.01f && to_distance > 0.01f);
					samples++;
				}
			}
		}
		printf("SWA name fall (aspect %.3f): %d foreground samples, %d moving, %d invented older poses\n", aspect, samples, moving, wrong);
		assert(samples > 1000 && moving > 100 && wrong == 0);
	}

	// Compares VR's renderer-only animated props with the CPU's own drawing of the same props.
	// At the scenery matrix, the CPU drew this update's visible props: their records give the
	// poses as drawn. Struck palms shake from a counter that the pose cannot undo, so skip them.
	struct animated_prop_poses
	{
		model1 &m;
		std::vector<game::render_object> reference;
		std::map<uint32_t, int> matching, wrong;
		// The transition to culled: the parts that the CPU drew last for each record (world space), and
		// for each handler the culled copies that keep that pose (held) or show another one (jumped).
		// A record counts only when the CPU drew it in the update just before (a course change reuses records).
		std::map<uint32_t, std::pair<int, std::vector<std::pair<uint32_t, glm::mat4>>>> last_drawn;
		int updates = 0;
		std::map<uint32_t, int> held, jumped;
		std::vector<std::string> jumps;   // the first jumps, for the report

		static bool struck_palm(model1 &m, uint32_t record)
		{
			return m.read32(record + 0xa) == 0xffdc3e && (m.read8(record + 0x36) & 2);
		}
		void capture()
		{
			auto state = std::static_pointer_cast<game::vr::gameplay_state>(m.game_state());
			if (m.cpu().pc() != 0xff8500 || m.read32(m.cpu().reg(31)) != 0xff846f || !state->scenery_pending) return;
			reference.clear();
			for (const auto &[record, visible] : state->gated_props) {
				if (struck_palm(m, record)) continue;
				if (visible) {
					for (auto &o : game::vr::animated_prop_objects(m, record)) reference.push_back(o);
					continue;
				}
				// The gate culls a record that the CPU drew before: its copy must keep the last pose.
				const auto last = last_drawn.find(record);
				if (last == last_drawn.end()) continue;
				if (last->second.first != updates) {
					last_drawn.erase(last);
					continue;
				}
				const uint32_t handler = m.read32(record + 0xa);
				for (const auto &o : game::vr::animated_prop_objects(m, record)) {
					glm::mat4 expected(1);
					const float *v = o.transform->data();
					for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) expected[c][k] = v[c * 3 + k];
					for (int k = 0; k < 3; k++) expected[3][k] = v[9 + k];
					float best = std::numeric_limits<float>::infinity();
					for (const auto &[polygon, actual] : last->second.second) {
						if (polygon != o.polygon) continue;
						float error = 0;
						for (int c = 0; c < 4; c++)
							for (int r = 0; r < 3; r++) error = std::max(error, std::fabs(actual[c][r] - expected[c][r]));
						best = std::min(best, error);
					}
					// Another model (the next frame of a banner, a flag or a palm) is another pose too.
					(best < .01f ? held : jumped)[handler]++;
					if (best >= .01f && jumps.size() < 8) {
						char line[200];
						snprintf(line, sizeof line, "frame %d record %06x handler %06x polygon %06x error %g (%zu drawn parts)",
							int(m.frame_number()), record, handler, o.polygon, double(best), last->second.second.size());
						jumps.push_back(line);
					}
				}
				last_drawn.erase(last);
			}
		}
		// After a frame: a new list holds the matrices that the CPU drew with.
		void compare()
		{
			const auto &list = m.m_logic[1];
			if (list.frame != m.frame_number() - 1 || !list.has_camera) return;
			auto mat = [](const float *v) {
				glm::mat4 r(1);
				for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) r[c][k] = v[c * 3 + k];
				for (int k = 0; k < 3; k++) r[3][k] = v[9 + k];
				return r;
			};
			const glm::mat4 camera = glm::inverse(mat(list.camera.data()));
			updates++;
			std::map<uint32_t, std::vector<std::pair<uint32_t, glm::mat4>>> drawn;
			for (const auto &slot : list.slots) {
				if (slot.owner < 0x407900 || slot.owner >= 0x410000 || slot.polys.empty()) continue;
				const uint32_t handler = m.read32(slot.owner + 0xa);
				if (!game::vr::animated_prop_gate(handler)) continue;
				if (!struck_palm(m, slot.owner)) drawn[slot.owner].push_back({ slot.polys[0], camera * mat(slot.mat) });
				// Boats share models, so a part matches the closest copy with its model.
				float best = std::numeric_limits<float>::infinity();
				for (const auto &object : reference) {
					if (object.owner != slot.owner || object.polygon != slot.polys[0]) continue;
					const glm::mat4 actual = camera * mat(slot.mat), expected = mat(object.transform->data());
					float error = 0;
					for (int c = 0; c < 4; c++)
						for (int r = 0; r < 3; r++) error = std::max(error, std::fabs(actual[c][r] - expected[c][r]));
					best = std::min(best, error);
				}
				if (best < std::numeric_limits<float>::infinity()) (best < .01f ? matching : wrong)[handler]++;
			}
			for (auto &[record, parts] : drawn) last_drawn[record] = { updates, std::move(parts) };
		}
		void report_transitions(const char *name) const
		{
			for (const auto &[handler, count] : held)
				printf("%s: handler %06x keeps its last pose in %d culled parts\n", name, handler, count);
			for (const auto &[handler, count] : jumped)
				printf("%s: handler %06x shows another pose in %d culled parts\n", name, handler, count);
			for (const auto &line : jumps) printf("%s: jump at %s\n", name, line.c_str());
			fflush(stdout);
		}
		int count(const std::map<uint32_t, int> &counts, uint32_t handler) const
		{
			const auto found = counts.find(handler);
			return found == counts.end() ? 0 : found->second;
		}
	};

	static void trackside_collisions()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.cpu().set_reg(25, 0x407900);
		for (bool full : { false, true }) {
			game::vr::set_extended_draw_distance(m, full);
			for (int cell = 0; cell < 256; cell++) {
				m.write16(0x407934, cell);
				for (bool visible : { false, true }) {
					const uint32_t mask = visible ? 1u << (cell % 32) : 0;
					m.write32(0x501ac0 + cell / 32 * 4, mask);
					// Full never runs a culled prop's collision query, so every result stays real.
					for (uint32_t pc : { 0xffb19du, 0xffb1bdu, 0xffb797u, 0xffb6a7u, 0xffaaedu,
						0xffdc94u, 0xffdc4du, 0u })
						for (float distance : { -1000.0f, -1.0f, 0.0f, 1.0f, 1000.0f }) {
							const uint32_t value = std::bit_cast<uint32_t>(distance);
							assert(m.m_gameplay.copro_result(pc, value) == value);
							assert(m.read32(0x501ac0 + cell / 32 * 4) == mask);
						}
				}
			}
		}
		m.cpu().set_reg(31, 0x500100);
		game::vr::set_lod(m, true);
		for (bool full : { false, true }) {
			game::vr::set_extended_draw_distance(m, full);
			for (uint32_t caller : {0xffd5d3u, 0xffd603u, 0xffcec9u, 0xffd60bu}) {
				m.write32(0x500100, caller);
				const uint32_t expected = full && caller != 0xffd60b ? 0x7fffffffu : 123;
				assert(m.m_gameplay.read32_value(0xff84a2, 0x5011b0, 123) == expected);
			}
			assert(m.m_gameplay.read32_value(0xffd36d, 0x501ac0, 123) == 123);
			for (uint32_t pc : {0xffc374u, 0xffc39eu})
				assert(m.m_gameplay.read32_value(pc, 0x501ac0, 123) == 123);
			assert(m.m_gameplay.read32_value(0xffacff, 0x501ac0, 123) == 123);
		}
	}

	static void trackside_distance(const char *dir, bool native, bool smooth = true, bool lod = true, bool racing = false)
	{
		model1 arcade(load_regions(dir, game::id{ "vr" })), full(load_regions(dir, game::id{ "vr" }));
		for (model1 *m : { &arcade, &full }) {
			m->set_smooth(smooth);
			game::vr::set_lod(*m, lod);
			m->reset();
		}
		game::vr::set_extended_draw_distance(arcade, false);
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(full.cpu(), "vr");
			assert(rec::build_native(full.program_rom(), map));
			full.run_cpu = [](int n) { rec::run(n); };
		}
		std::array<int, 8> calls{}, outside{}, writes{}, pixels{};
		std::array<std::vector<std::vector<uint32_t>>, 2> simulation;
		int sim_index = 0;
		for (model1 *m : { &arcade, &full }) {
			const int index = sim_index++;
			const auto written = m->m_gameplay.work_ram_written;
			m->m_gameplay.work_ram_written = [&, m, index, written](uint16_t mask) {
				written(mask);
				if (!(mask & 0xff) || m->cpu().pc() != 0xff7dc5) return;
				auto &snapshot = simulation[index].emplace_back();
				for (uint32_t car = 0x400d00; car < 0x403500; car += 0x280)
					for (uint32_t field : { 0x1eu, 0x22u, 0x26u, 0x30u, 0x3cu, 0x44u, 0x191u, 0x1abu })
						snapshot.push_back(m->read32(car + field));
				for (uint32_t record = 0x407900; record < m->read32(0x501368); record += 0x80)
					if (m->read32(record + 0xa) == 0xffcc7d)
						for (uint32_t offset = 0x1c; offset < 0x6b; offset++)
							snapshot.push_back(m->read8(record + offset));
			};
		}
		std::array<std::set<uint32_t>, 8> polygons;
		for (uint32_t list : { 0x2e02c0u, 0x2e02d0u, 0x2e02e0u, 0x2e0340u })
			polygons[7].insert(full.read32(list));
		polygons[6].insert(full.read32(0x2e02d0));
		polygons[3].insert(full.read32(0x2e03e0));
		polygons[4].insert(full.read32(0x2e00f0));
		for (int i = 0; i < 128; i++)
			polygons[5].insert(full.read32(full.read32(0xfd8e61 + i * 4)));
		for (uint32_t list : { 0x2e00d0u, 0x2e00e0u }) polygons[0].insert(full.read32(list));
		for (uint32_t table : { 0xfdc033u, 0xfdc0b3u, 0xfdc133u, 0xfdc1b3u, 0xfdc233u })
			for (int i = 0; i < 32; i++) polygons[1].insert(full.read32(full.read32(table + i * 4)));
		polygons[2].insert(full.read32(0x2e01c0));
		for (uint32_t table = 0xfd9fc3; table <= 0xfda4c3; table += 0x80)
			for (int i = 0; i < 32; i++) polygons[2].insert(full.read32(full.read32(table + i * 4)));
		// The gates keep the arcade's masks. Full draws each culled prop once from its record.
		constexpr std::array<uint32_t, 7> handlers{ 0xffb75a, 0xffb0dc, 0xffc1a3, 0xffaab5, 0xffb66a, 0xffdc3e, 0xffd0d3 };
		constexpr std::array<int, 7> parts{ 2, 1, 2, 1, 1, 1, 1 };
		std::array<int, 7> copies{};
		const auto read = full.m_gameplay.read32_value;
		full.m_gameplay.read32_value = [&](uint32_t pc, uint32_t address, uint32_t value) {
			int type = -1;
			for (int t = 0; t < 7; t++) if (pc == game::vr::animated_prop_gate(handlers[t])) type = t;
			const uint32_t result = read(pc, address, value);
			if (type >= 0) {
				const uint32_t cell = full.read16(full.cpu().reg(25) + 0x34);
				assert(cell < 256 && result == value);
				calls[type]++;
				if (!(value & (1u << (cell % 32)))) outside[type]++;
			}
			return result;
		};
		animated_prop_poses poses{ full };
		std::map<uint32_t, int> park_copies;
		const auto matrix = full.m_gameplay.matrix_objects;
		full.m_gameplay.matrix_objects = [&](uint32_t &word) {
			if (full.cpu().pc() == 0xff8500) {
				const uint32_t caller = full.read32(full.cpu().reg(31));
				if (caller == 0xffb81c || caller == 0xffb859) writes[0]++;
				if (caller == 0xffb254) writes[1]++;
				if (caller == 0xffc235 || caller == 0xffc251) writes[2]++;
				if (caller == 0xffab97) writes[3]++;
				if (caller == 0xffb72c) writes[4]++;
				if (caller == 0xffddd4 || caller == 0xffddeb) writes[5]++;
				if (caller == 0xffd19c) writes[6]++;
			}
			poses.capture();
			auto extra = matrix(word);
			for (const auto &o : extra) {
				if (!o.owner) continue;
				const uint32_t handler = full.read32(o.owner + 0xa);
				if (handler == 0xffcc7d) {
					calls[7]++;
					outside[7]++;
					assert(o.transform);
					assert(polygons[7].count(o.polygon));
				}
				for (int t = 0; t < 7; t++)
					if (handler == handlers[t]) {
						assert(o.transform && o.key && polygons[t].count(o.polygon));
						copies[t]++;
					}
				if (handler == 0xffd635 || handler == 0xffabd1) {
					assert(o.transform && o.key);
					park_copies[handler]++;
				}
			}
			return extra;
		};
		const auto object = full.m_gameplay.object;
		size_t compared = 0;
		int rear_banner_pixels = 0;
		int racing_sign_pixels = 0;
		int racing_breakable_pixels = 0;
		auto play = game::make_auto_play(game::id{ "vr" }, "", 12345, false);
		assert(play);
		for (int f = 1; f <= 6000; f++) {
			if (racing) {
				const auto input = play->frame(f);
				for (model1 *m : { &arcade, &full }) {
					for (size_t c = 0; c < input.pressed.size(); c++)
						m->m_inputs[c] = uint8_t(~input.pressed[c]);
					for (size_t c = 0; c < input.analog.size(); c++)
						if (input.analog[c] >= 0) assert(m->set_analog_input(c, uint8_t(input.analog[c])));
				}
			}
			arcade.run_frame();
			full.run_frame();
			const size_t common = std::min(simulation[0].size(), simulation[1].size());
			while (compared < common) {
				if (simulation[0][compared] != simulation[1][compared])
					printf("Simulation difference f=%d snapshot=%zu\n", f, compared);
				assert(simulation[0][compared] == simulation[1][compared]);
				compared++;
			}
			if (smooth) poses.compare();
			if (f % 4 != 1 || (smooth && full.m_logic[1].frame != f - 1)) continue;
			bool rear = false;
			if (smooth) {
				const auto &a = full.m_logic[0], &b = full.m_logic[1];
				if (a.has_camera && b.has_camera) {
					auto eye = [](const std::array<float, 12> &m) {
						const glm::mat3 rotation(glm::vec3(m[0], m[1], m[2]), glm::vec3(m[3], m[4], m[5]), glm::vec3(m[6], m[7], m[8]));
						return -glm::transpose(rotation) * glm::vec3(m[9], m[10], m[11]);
					};
					const glm::vec3 move = eye(b.camera) - eye(a.camera);
					const glm::vec3 forward(b.camera[2], b.camera[5], b.camera[8]);
					const float distance = glm::length(move);
					rear = distance > .05f && distance < 8 && glm::dot(forward, move) < -.5f * distance;
				}
				full.render_smooth(double(full.frame_number()) - .5);
			}
			const size_t n = size_t(full.frame_w()) * full.frame_h();
			const std::vector<uint32_t> picture(full.frame().data(), full.frame().data() + n);
			for (int type = 0; type < 8; type++) {
				full.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
					auto effect = object(owner, texture, polygon, size, data);
					if (polygons[type].count(polygon) &&
						(type != 6 || full.read32(owner + 0xa) == 0xffd0d3) &&
						(type != 7 || full.read32(owner + 0xa) == 0xffcc7d)) {
						assert(owner >= 0x400000 && owner < 0x410000);
						const uint32_t cell = full.read16(owner + 0x34);
						assert(cell < 256);
						const uint32_t mask = type == 2 ? 0x501aa0 : 0x501ac0;
						effect.hidden = !(full.read32(mask + cell / 32 * 4) & (1u << (cell % 32)));
					}
					return effect;
				};
				full.redraw();
				int changed = 0;
				for (size_t i = 0; i < n; i++) if (picture[i] != full.frame().data()[i]) changed++;
				if (changed > 4) pixels[type]++;
				if (type == 1 && changed > 4 && rear) rear_banner_pixels++;
				if (type == 6 && changed > 4 && full.work_ram()[0x1138] == 0x14) racing_sign_pixels++;
				if (type == 7 && changed > 4 && full.work_ram()[0x1138] == 0x14) racing_breakable_pixels++;
			}
			full.m_gameplay.object = object;
		}
		printf("Matched simulation updates: %zu; rear-facing distant banner pixel samples: %d\n", compared, rear_banner_pixels);
		assert(compared > 2000);
		if (smooth && !racing) assert(rear_banner_pixels > 5);
		if (racing) {
			printf("Beginner race distant arrow-board pixel samples: %d\n", racing_sign_pixels);
			assert(racing_sign_pixels > 200);
			printf("Beginner race distant breakable-board pixel samples: %d; supplemental instances: %d\n",
				racing_breakable_pixels, calls[7]);
			assert(calls[7] > 100);
			// The roller coaster (FFD635) and FFABD1 test the narrow mask. This race's camera never
			// selects them, so Full draws them from their records (park_rides checks those poses).
			for (uint32_t handler : { 0xffd635u, 0xffabd1u }) {
				printf("Beginner race %s (%s): %d renderer copies\n",
					handler == 0xffd635 ? "roller coaster" : "FFABD1 prop", native ? "native" : "interpreter",
					park_copies[handler]);
				assert(park_copies[handler] > 100 && !poses.count(poses.wrong, handler));
			}
		}
		poses.report_transitions("Trackside");
		// The first culled update after a drawn one keeps the pose that the CPU drew last.
		assert(poses.jumped.empty());
		if (smooth && !racing) assert(!poses.held.empty());
		for (int type = 0; type < 8; type++) {
			const int matching = type < 7 ? poses.count(poses.matching, handlers[type]) : 0;
			const int wrong = type < 7 ? poses.count(poses.wrong, handlers[type]) : 0;
			printf("Trackside %s (%s): %d calls, %d outside, %d part writes, %d renderer copies, %d/%d matching poses, %d distant pixel samples; car simulation unchanged\n",
				type == 0 ? "windmill" : type == 1 ? "banner" : type == 2 ? "flag" :
					type == 3 ? "light pole" : type == 4 ? "windmill building" : type == 5 ? "palm" :
					type == 6 ? "arrow board" : "breakable board",
				native ? "native" : "interpreter",
				calls[type], outside[type], writes[type], type < 7 ? copies[type] : calls[7],
				matching, matching + wrong, pixels[type]);
			if (!racing || type >= 6)
				assert(calls[type] > 100 && outside[type] > 100 && pixels[type] > (type >= 6 ? 0 : 5));
			if (type == 7) continue;
			// Only the gates that pass run the drawing code. Full draws the others from records.
			assert(writes[type] == (calls[type] - outside[type]) * parts[type] * 2);
			assert(copies[type] == outside[type] * parts[type]);
			assert(wrong == 0);
			if (smooth && (!racing || type >= 6) && calls[type] > outside[type] + 10) assert(matching > 10);
		}
	}

	// The race's camera never selects the roller coaster (FFD635) or FFABD1, so their gates
	// pass here (in this test only) for the CPU to draw them, to compare with the renderer's copies.
	static void park_rides(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_smooth(true);
		game::vr::set_lod(m, false);
		game::vr::set_extended_draw_distance(m, true);
		m.reset();
		const auto read = m.m_gameplay.read32_value;
		int opened = 0;
		m.m_gameplay.read32_value = [&](uint32_t pc, uint32_t address, uint32_t value) {
			if (pc == game::vr::animated_prop_gate(0xffd635) || pc == game::vr::animated_prop_gate(0xffabd1)) {
				const uint32_t cell = m.read16(m.cpu().reg(25) + 0x34);
				assert(cell < 256 && address == 0x501aa0 + cell / 32 * 4);
				value |= 1u << (cell % 32);
				opened++;
			}
			return read(pc, address, value);
		};
		animated_prop_poses poses{ m };
		const auto matrix = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			poses.capture();
			return matrix(word);
		};
		auto play = game::make_auto_play(game::id{ "vr" }, "", 12345, false);
		assert(play);
		for (int f = 1; f <= 6000; f++) {
			const auto input = play->frame(f);
			for (size_t c = 0; c < input.pressed.size(); c++) m.m_inputs[c] = uint8_t(~input.pressed[c]);
			for (size_t c = 0; c < input.analog.size(); c++)
				if (input.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(input.analog[c])));
			m.run_frame();
			poses.compare();
		}
		for (uint32_t handler : { 0xffd635u, 0xffabd1u }) {
			const int matching = poses.count(poses.matching, handler), wrong = poses.count(poses.wrong, handler);
			printf("Beginner race %s with its gate open: %d/%d matching poses\n",
				handler == 0xffd635 ? "roller coaster" : "FFABD1 prop", matching, matching + wrong);
			assert(matching > 100 && wrong == 0);
		}
		assert(opened > 1000);
	}

	static void collidable_scenery_distance(const char *dir, bool lod, bool racing, bool smooth, bool native = false)
	{
		model1 arcade(load_regions(dir, game::id{"vr"})), full(load_regions(dir, game::id{"vr"}));
		for (model1 *m : { &arcade, &full }) {
			m->set_smooth(smooth);
			game::vr::set_lod(*m, lod);
			m->reset();
		}
		game::vr::set_extended_draw_distance(arcade, false);
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(full.cpu(), "vr");
			assert(rec::build_native(full.program_rom(), map));
			full.run_cpu = [](int n) { rec::run(n); };
		}
		std::array<std::vector<std::vector<uint32_t>>, 2> simulation;
		for (int index = 0; index < 2; index++) {
			model1 *m = index ? &full : &arcade;
			const auto written = m->m_gameplay.work_ram_written;
			m->m_gameplay.work_ram_written = [&, m, index, written](uint16_t mask) {
				written(mask);
				if (!(mask & 0xff) || m->cpu().pc() != 0xff7dc5) return;
				auto &sample = simulation[index].emplace_back();
				for (uint32_t car = 0x400d00; car < 0x403500; car += 0x280)
					for (uint32_t field : {0x1eu, 0x22u, 0x26u, 0x30u, 0x44u, 0x191u})
						sample.push_back(m->read32(car + field));
				for (uint32_t record = 0x407900; record < m->read32(0x501368); record += 0x80)
					if (m->read32(record + 0xa) == 0xffd2d8 || m->read32(record + 0xa) == 0xffcc7d ||
						m->read32(record + 0xa) == 0xffc380 || m->read32(record + 0xa) == 0xffacf0)
						for (uint32_t offset = 0x18; offset < 0x6b; offset++)
							sample.push_back(m->read8(record + offset));
			};
		}
		const auto matrix = full.m_gameplay.matrix_objects;
		auto state = std::static_pointer_cast<game::vr::gameplay_state>(full.game_state());
		std::vector<game::render_object> reference;
		int hidden = 0, visible = 0, compared_base = 0, compared_arm = 0, mismatches = 0, paired = 0, interpolation = 0, race_frames = 0;
		int boards = 0, compared_boards = 0, paired_boards = 0;
		int cows = 0, distant_cows = 0, compared_cows = 0, paired_cows = 0;
		int palms = 0, distant_palms = 0, compared_palms = 0, tilted_palms = 0, paired_palms = 0;
		full.m_gameplay.matrix_objects = [&](uint32_t &word) {
			const bool scenery = state->scenery_pending && full.cpu().pc() == 0xff8500 &&
				full.read32(full.cpu().reg(31)) == 0xff846f;
			auto extra = matrix(word);
			if (!scenery) return extra;
			for (const auto &object : extra)
				if (object.owner) assert(full.read32(object.owner) & 0x80000000);
			std::array<uint32_t, 8> masks;
			for (int i = 0; i < 8; i++) {
				masks[i] = full.read32(0x501ac0 + i * 4);
				full.write32(0x501ac0 + i * 4, 0);
			}
			state->scenery_pending = true;
			uint32_t unused = word;
			reference = matrix(unused);
			for (int i = 0; i < 8; i++) full.write32(0x501ac0 + i * 4, masks[i]);
			for (const auto &object : reference) {
				if (!object.owner) continue;
				const uint32_t handler = full.read32(object.owner + 0xa);
				if (handler != 0xffd2d8 && handler != 0xffcc7d && handler != 0xffc380 && handler != 0xffacf0) continue;
				const uint32_t cell = full.read16(object.owner + 0x34);
				const bool was_visible = masks[cell / 32] & (1u << (cell % 32));
				const int submitted = std::count_if(extra.begin(), extra.end(), [&](const auto &part) {
					return part.key == object.key;
				});
				assert(submitted == 1);
				assert(object.transform && object.key);
				if (handler == 0xffc380) {
					cows++;
					distant_cows += !was_visible;
				} else if (handler == 0xffacf0) {
					palms++;
					distant_palms += !was_visible;
				} else if (handler == 0xffcc7d) boards++;
				else if (was_visible) visible++; else hidden++;
			}
			return extra;
		};
		auto mat = [](const float *v) {
			glm::mat4 r(1);
			for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) r[c][k] = v[c * 3 + k];
			for (int k = 0; k < 3; k++) r[3][k] = v[9 + k];
			return r;
		};
		bool checked_draw = false, checking_draw = false;
		int suppressed = 0, copies = 0, shades = 0, drawn_distant_cows = 0, drawn_distant_palms = 0;
		std::map<uint64_t, std::vector<std::array<float, 12>>> original_poses;
		std::map<uint64_t, int> submitted_copies;
		const auto object_effect = full.m_gameplay.object;
		full.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			auto effect = object_effect(owner, texture, polygon, size, data);
			if (!checking_draw || owner < 0x407900 || owner >= 0x410000) return effect;
			const uint32_t handler = full.read32(owner + 0xa);
			if (handler != 0xffd2d8 && handler != 0xffcc7d && handler != 0xffc380 && handler != 0xffacf0) return effect;
			assert(effect.hidden == (size != 0));
			const uint64_t key = (uint64_t(owner) << 32) | polygon;
			if (size) {
				assert(!arcade.m_gameplay.object(owner, texture, polygon, size, data).hidden);
				std::copy_n(full.m_view->translation, 12, original_poses[key].emplace_back().begin());
				suppressed++;
			} else {
				copies++;
				if (handler == 0xffc380 || handler == 0xffacf0) {
					const uint32_t cell = full.read16(owner + 0x34);
					if (!(full.read32(0x501ac0 + cell / 32 * 4) & (1u << (cell % 32)))) {
						if (handler == 0xffc380) drawn_distant_cows++;
						else drawn_distant_palms++;
					}
				}
				const size_t part = submitted_copies[key]++;
				assert(part < (handler == 0xffc380 ? full.read8(owner + 0x5a) : 1));
				if (!smooth) {
					if (const auto original = original_poses.find(key); original != original_poses.end() && part < original->second.size())
						for (int k = 0; k < 12; k++)
							assert(std::fabs(full.m_view->translation[k] - original->second[part][k]) < .01f);
				}
				if (full.m_shade_to) {
					const auto &slot = full.m_logic[full.m_replay_older ? 0 : 1].slots[full.m_replay_slot];
					const auto copy = std::find_if(slot.extra.begin(), slot.extra.end(), [&](const auto &o) {
						return o.owner == owner && o.polygon == polygon && (handler != 0xffc380 || (o.key & 3) == part);
					});
					assert(copy != slot.extra.end() && copy->transform);
					const glm::mat4 expected = mat(slot.mat) * mat(copy->transform->data());
					for (int c = 0; c < 3; c++)
						for (int r = 0; r < 3; r++)
							assert(std::fabs(full.m_shade_to[c * 3 + r] - expected[c][r]) < .001f);
					shades++;
				}
			}
			return effect;
		};
		size_t matched = 0;
		auto play = game::make_auto_play(game::id{"vr"}, "intermediate", 12345, false);
		assert(play);
		for (int frame = 1; frame <= (racing ? 7000 : 2200); frame++) {
			if (!racing && frame == 1500)
				for (model1 *m : { &arcade, &full })
					for (uint32_t record = 0x407900; record < m->read32(0x501368); record += 0x80)
						if (m->read32(record + 0xa) == 0xffacf0) {
							m->write16(record + 0x2a, 0x4000);
							m->write16(record + 0x2e, 0x2000);
						}
			if (racing) {
				const auto in = play->frame(frame, full);
				for (model1 *m : { &arcade, &full }) {
					for (size_t c = 0; c < in.analog.size(); c++)
						if (in.analog[c] >= 0) assert(m->set_analog_input(c, uint8_t(in.analog[c])));
					for (size_t c = 0; c < in.pressed.size(); c++)
						m->m_inputs[c] = uint8_t(~in.pressed[c]);
				}
			}
			arcade.run_frame();
			full.run_frame();
			if (full.work_ram()[0x1138] == 0x14) race_frames++;
			const size_t common = std::min(simulation[0].size(), simulation[1].size());
			while (matched < common) {
				assert(simulation[0][matched] == simulation[1][matched]);
				matched++;
			}
			if (!checked_draw && visible) {
				checking_draw = true;
				model1::gpu_parts parts;
				full.render_parts(double(full.frame_number()) - .5, parts);
				checking_draw = false;
				assert(suppressed > 0 && copies > 0);
				assert(drawn_distant_cows > 0);
				assert(drawn_distant_palms > 0);
				if (smooth) assert(shades > 0);
				checked_draw = true;
			}
			if (!smooth) continue;
			const auto &list = full.m_logic[1];
			if (!list.has_camera) continue;
			full.blend_slots(full.m_logic[0], list, .5);
			for (size_t i = 0; i < list.slots.size() && i < full.m_extra_pair.size(); i++) {
				const auto &extra = list.slots[i].extra;
				for (size_t j = 0; j < extra.size() && j < full.m_extra_pair[i].size(); j++) {
					if (!extra[j].key || full.m_extra_pair[i][j] < 0) continue;
					const auto &old = (*full.m_extra_from[i])[full.m_extra_pair[i][j]];
					if (!extra[j].owner) continue;
					const uint32_t handler = full.read32(extra[j].owner + 0xa);
					if (handler != 0xffd2d8 && handler != 0xffcc7d && handler != 0xffc380 && handler != 0xffacf0) continue;
					assert(old.owner == extra[j].owner && old.key == extra[j].key);
					assert(handler == 0xffc380 || old.polygon == extra[j].polygon);
					if (handler == 0xffc380) {
						paired_cows++;
						continue;
					}
					if (handler == 0xffcc7d) {
						paired_boards++;
						continue;
					}
					if (handler == 0xffacf0) {
						paired_palms++;
						continue;
					}
					paired++;
					if (!interpolation && (extra[j].key & 3) == 2) {
						auto previous = full.m_logic[0], current = list;
						auto &arm = *current.slots[i].extra[j].transform;
						const glm::mat4 turned = mat(arm.data()) *
							glm::mat4_cast(glm::angleAxis(glm::radians(30.0f), glm::vec3(0, 0, 1)));
						for (int c = 0; c < 3; c++)
							for (int r = 0; r < 3; r++) arm[c * 3 + r] = turned[c][r];
						full.blend_slots(previous, current, .5);
						assert(full.m_extra_pair[i][j] >= 0);
						const auto &from = *(*full.m_extra_from[i])[full.m_extra_pair[i][j]].transform;
						const bool replaying = full.m_replaying, older = full.m_replay_older;
						const int replay_slot = full.m_replay_slot;
						full.m_replaying = true;
						full.m_replay_older = false;
						full.m_replay_slot = int(i);
						float blended[12];
						full.smooth_extra(j, arm, blended);
						full.m_replaying = replaying;
						full.m_replay_older = older;
						full.m_replay_slot = replay_slot;
						float from_delta = 0, to_delta = 0;
						for (int k = 0; k < 12; k++) {
							from_delta = std::max(from_delta, std::fabs(blended[k] - from[k]));
							to_delta = std::max(to_delta, std::fabs(blended[k] - arm[k]));
						}
						assert(from_delta > .0001f && to_delta > .0001f);
						interpolation++;
						full.blend_slots(full.m_logic[0], list, .5);
					}
				}
			}
			std::map<uint32_t, int> cow_parts;
			for (const auto &slot : list.slots) {
				if (slot.owner < 0x407900 || slot.owner >= 0x410000 || slot.polys.empty()) continue;
				const uint32_t handler = full.read32(slot.owner + 0xa);
				if (handler != 0xffd2d8 && handler != 0xffcc7d && handler != 0xffc380 && handler != 0xffacf0) continue;
				const int cow_part = handler == 0xffc380 ? cow_parts[slot.owner]++ : -1;
				for (const auto &object : reference) {
					if (object.owner != slot.owner || object.polygon != slot.polys[0] || !object.transform) continue;
					if (cow_part >= 0 && (object.key & 3) != uint64_t(cow_part)) continue;
					const glm::mat4 actual = glm::inverse(mat(list.camera.data())) * mat(slot.mat);
					const glm::mat4 expected = mat(object.transform->data());
					float error = 0;
					for (int c = 0; c < 4; c++)
						for (int r = 0; r < 3; r++) error = std::max(error, std::fabs(actual[c][r] - expected[c][r]));
					if (error < .01f) {
						if (handler == 0xffc380) compared_cows++;
						else if (handler == 0xffacf0) {
							compared_palms++;
							tilted_palms += std::fabs(expected[1][2]) > .01f;
						}
						else if (handler == 0xffcc7d) compared_boards++;
						else if ((object.key & 3) == 1) compared_base++; else compared_arm++;
					} else mismatches++;
				}
				assert(!slot.camera_follow);
			}
		}
		printf("VR barrier (%s, %s, LOD %s, smooth %s): %d hidden and %d visible parts, %d/%d matching poses, %d mismatches, %d pairs, %zu simulation updates; boards: %d poses, %d pairs\n",
			native ? "native" : "interpreter", racing ? "race" : "attract", lod ? "on" : "off", smooth ? "on" : "off",
			hidden, visible, compared_base, compared_arm, mismatches, paired, matched, compared_boards, paired_boards);
		assert(hidden > 100 && visible > 10 && matched > 100 && checked_draw);
		if (smooth) assert(compared_base > 10 && compared_arm > 10 && paired > 100 && interpolation == 1);
		assert(boards > 100);
		if (smooth) assert(compared_boards > 10 && paired_boards > 100);
		printf("VR cow distance: %d copies (%d outside the arcade mask), %d matching poses, %d pairs\n",
			cows, distant_cows, compared_cows, paired_cows);
		assert(cows > 100 && distant_cows > 100);
		if (smooth) assert(compared_cows > 10 && paired_cows > 100);
		printf("VR short palm distance: %d copies (%d outside the arcade mask), %d matching poses (%d tilted), %d pairs\n",
			palms, distant_palms, compared_palms, tilted_palms, paired_palms);
		assert(palms > 100 && distant_palms > 100);
		if (smooth) assert(compared_palms > 10 && paired_palms > 100);
		if (smooth && !racing) assert(tilted_palms > 10);
		if (racing) assert(race_frames > 1000);
		if (smooth) assert(mismatches == 0);
		if (native) assert(rec::fallback_count() == 0);
	}

	static void cow_motion(const char *dir, bool native)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		m.set_smooth(true);
		m.reset();
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(m.cpu(), "vr");
			assert(rec::build_native(m.program_rom(), map));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		std::set<uint32_t> models, callers;
		for (int offset = 0; offset < 16 * 4; offset += 4)
			models.insert(m.read32(m.read32(0xfd9503 + offset)));
		const auto matrix = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			if (m.cpu().pc() == 0xff8500) {
				const uint32_t record = m.cpu().reg(25);
				if (record >= 0x407900 && record < m.read32(0x501368) && m.read32(record + 0xa) == 0xffc380)
					callers.insert(m.read32(m.cpu().reg(31)));
			}
			return matrix(word);
		};
		auto mat = [](const float *v) {
			glm::mat4 r(1);
			for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) r[c][k] = v[c * 3 + k];
			for (int k = 0; k < 3; k++) r[3][k] = v[9 + k];
			return r;
		};
		auto cows = [&](const model1::logic_frame &frame) {
			std::map<uint32_t, std::vector<size_t>> owners;
			for (size_t i = 0; i < frame.slots.size(); i++) {
				const auto &slot = frame.slots[i];
				if (slot.polys.empty() || !models.count(slot.polys[0])) continue;
				assert(slot.owner >= 0x407900 && slot.owner < 0x410000 && !slot.camera_follow);
				owners[slot.owner].push_back(i);
			}
			return owners;
		};
		int checked = 0, swaps = 0, grouped = 0;
		float largest_turn = 0;
		auto play = game::make_auto_play(game::id{"vr"}, "intermediate", 12345, false);
		assert(play);
		for (int f = 1; f <= 7000; f++) {
			const auto input = play->frame(f, m);
			for (size_t c = 0; c < input.analog.size(); c++)
				if (input.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(input.analog[c])));
			for (size_t c = 0; c < input.pressed.size(); c++) m.m_inputs[c] = uint8_t(~input.pressed[c]);
			m.run_frame();
			const auto &a = m.m_logic[0], &b = m.m_logic[1];
			if (!a.has_camera || !b.has_camera || b.frame != f - 1) continue;
			const auto old = cows(a), current = cows(b);
			m.blend_slots(a, b, .5);
			if (m.m_blend_cut) continue;
			const glm::mat4 ca = mat(a.camera.data()), cb = mat(b.camera.data());
			const glm::mat4 ia = glm::affineInverse(ca), ib = glm::affineInverse(cb);
			const glm::quat qa = glm::normalize(glm::quat_cast(glm::mat3(ca)));
			const glm::quat qb = glm::normalize(glm::quat_cast(glm::mat3(cb)));
			for (float u : {0.0f, .25f, .5f, .75f, .99f}) {
				m.blend_slots(a, b, u);
				glm::mat4 camera = glm::mat4_cast(glm::slerp(qa, qb, u));
				camera[3] = glm::vec4(-glm::mat3(camera) * glm::mix(glm::vec3(ia[3]), glm::vec3(ib[3]), u), 1);
				for (const auto &[owner, parts] : current) {
					const auto was = old.find(owner);
					if (was == old.end() || was->second.size() != parts.size()) continue;
					for (size_t k = 0; k < parts.size(); k++) {
						const auto &from = a.slots[was->second[k]], &to = b.slots[parts[k]];
						const glm::vec3 p0 = glm::vec3((ia * mat(from.mat))[3]);
						const glm::vec3 p1 = glm::vec3((ib * mat(to.mat))[3]);
						if (glm::length(p1 - p0) > 20) continue;
						assert(m.m_blend_ok[parts[k]]);
						const glm::vec3 expected = glm::vec3(camera * glm::vec4(glm::mix(p0, p1, u), 1));
						const float *blended = m.m_blend[parts[k]].data();
						assert(glm::length(glm::vec3(blended[9], blended[10], blended[11]) - expected) < .02f);
						if (u != .5f) continue;
						checked++;
						swaps += from.polys[0] != to.polys[0];
						grouped += parts.size() > 1;
						largest_turn = std::max(largest_turn, 2 * std::acos(std::clamp(std::fabs(glm::dot(qa, qb)), 0.0f, 1.0f)));
					}
				}
			}
		}
		printf("VR cows (%s): %d world-camera poses, %d model swaps, %d grouped poses, %zu callers; largest camera turn %.3f degrees\n",
			native ? "native" : "interpreter", checked, swaps, grouped, callers.size(), glm::degrees(largest_turn));
		assert(checked > 100 && swaps > 10 && grouped > 100 && largest_turn > .001f);
		assert(callers.count(0xffc831) && callers.count(0xffc8e6) && callers.count(0xffc9b1));
		if (native) assert(rec::fallback_count() == 0);
	}

	static void expert_billboard_motion(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.reset();
		for (int f = 0; f < 900; f++) m.run_frame();
		assert(game::vr::set_machine_setting(m, game::vr::machine_setting::course_select, 3));
		m.reset();
		m.set_smooth(true);
		auto mat = [](const float *v) {
			glm::mat4 r(1);
			for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) r[c][k] = v[c * 3 + k];
			for (int k = 0; k < 3; k++) r[3][k] = v[9 + k];
			return r;
		};
		int checked = 0;
		float largest_turn = 0;
		for (int f = 1; f <= 1800; f++) {
			m.run_frame();
			const auto &a = m.m_logic[0], &b = m.m_logic[1];
			if (!a.has_camera || !b.has_camera || b.frame != m.frame_number() - 1) continue;
			const glm::mat4 ia = glm::inverse(mat(a.camera.data())), ib = glm::inverse(mat(b.camera.data()));
			const glm::quat qa = glm::normalize(glm::quat_cast(glm::mat3(mat(a.camera.data()))));
			const glm::quat qb = glm::normalize(glm::quat_cast(glm::mat3(mat(b.camera.data()))));
			m.blend_slots(a, b, .5);
			if (m.m_blend_cut) continue;
			for (size_t i = 0; i < b.slots.size(); i++) {
				const auto &s = b.slots[i];
				if (s.polys.empty() || s.polys[0] != 0x10d039) continue;
				assert(s.owner >= 0x407900 && s.owner < 0x410000 && !s.camera_follow);
				const glm::mat4 world = ib * mat(s.mat);
				for (const auto &old : a.slots)
					if (old.owner == s.owner && !old.polys.empty() && old.polys[0] == s.polys[0]) {
						const glm::mat4 old_world = ia * mat(old.mat);
						assert(glm::length(glm::vec3(old_world[3] - world[3])) < .01f);
						assert(m.m_blend_ok[i]);
						for (float u : { 0.0f, .25f, .5f, .75f, .99f }) {
							m.blend_slots(a, b, u);
							glm::mat4 camera = glm::mat4_cast(glm::slerp(qa, qb, u));
							camera[3] = glm::vec4(-glm::mat3(camera) * glm::mix(glm::vec3(ia[3]), glm::vec3(ib[3]), u), 1);
							const glm::mat4 expected = camera * world;
							for (int c = 0; c < 3; c++)
								for (int r = 0; r < 3; r++)
									if (std::fabs(m.m_blend[i][c * 3 + r] - expected[c][r]) >= .001f) {
										fprintf(stderr, "billboard frame %d u %g matrix %d,%d %.5f != %.5f old-world %.5f new-world %.5f\n",
											f, u, c, r, m.m_blend[i][c * 3 + r], expected[c][r], old_world[c][r], world[c][r]);
										assert(false);
									}
							for (int r = 0; r < 3; r++)
								assert(std::fabs(m.m_blend[i][9 + r] - expected[3][r]) < .01f);
						}
						largest_turn = std::max(largest_turn, 2 * std::acos(std::clamp(std::fabs(glm::dot(qa, qb)), 0.0f, 1.0f)));
						checked++;
						break;
					}
			}
		}
		printf("Expert billboard: %d paired lists follow the interpolated world camera (largest turn %.3f degrees)\n",
			checked, glm::degrees(largest_turn));
		assert(checked > 10 && largest_turn > .001f);
	}

	static void acropolis_boats(const char *dir, bool native, bool smooth, bool lod)
	{
		model1 arcade(load_regions(dir, game::id{ "vr" })), m(load_regions(dir, game::id{ "vr" }));
		for (model1 *machine : { &arcade, &m }) {
			machine->reset();
			for (int f = 0; f < 900; f++) machine->run_frame();
			assert(game::vr::set_machine_setting(*machine, game::vr::machine_setting::course_select, 3));
			machine->reset();
			machine->set_smooth(smooth);
			machine->set_aspect(32.0f / 9);
			game::vr::set_lod(*machine, lod);
		}
		game::vr::set_extended_draw_distance(arcade, false);
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(m.cpu(), "vr");
			assert(rec::build_native(m.program_rom(), map));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		int calls = 0, outside = 0, matrices = 0, inside_pixels = 0, outside_pixels = 0, late_pixels = 0;
		std::array<std::vector<std::vector<uint32_t>>, 2> simulation;
		int index = 0;
		for (model1 *machine : { &arcade, &m }) {
			const int side = index++;
			const auto written = machine->m_gameplay.work_ram_written;
			machine->m_gameplay.work_ram_written = [&, machine, side, written](uint16_t mask) {
				written(mask);
				if (!(mask & 0xff) || machine->cpu().pc() != 0xff7dc5) return;
				auto &snapshot = simulation[side].emplace_back();
				for (uint32_t car = 0x400d00; car < 0x403500; car += 0x280)
					for (uint32_t field : { 0x1eu, 0x22u, 0x26u, 0x30u, 0x3cu, 0x44u, 0x191u, 0x1abu })
						snapshot.push_back(machine->read32(car + field));
			};
		}
		size_t compared = 0;
		int copies = 0, advertisement_copies = 0;
		const auto read = m.m_gameplay.read32_value;
		m.m_gameplay.read32_value = [&](uint32_t pc, uint32_t address, uint32_t value) {
			const uint32_t result = read(pc, address, value);
			if (pc == 0xffbf7b) {
				calls++;
				const uint32_t cell = m.read16(m.cpu().reg(25) + 0x34);
				assert(cell < 256 && result == value);
				if (!(value & (1u << (cell % 32)))) outside++;
			}
			return result;
		};
		animated_prop_poses poses{ m };
		const auto matrix = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			if (m.cpu().pc() == 0xff8500 && m.read32(m.cpu().reg(31)) == 0xffc0a1)
				matrices++;
			poses.capture();
			auto extra = matrix(word);
			for (const auto &o : extra) {
				if (o.owner && m.read32(o.owner + 0xa) == 0xffbf6c) {
					assert(o.transform && o.key);
					copies++;
				}
				if (o.owner && m.read32(o.owner + 0xa) == 0xffb56f) {
					assert(o.transform && o.key);
					advertisement_copies++;
				}
			}
			return extra;
		};
		std::set<uint32_t> polygons;
		for (int i = 0; i < 10; i++) polygons.insert(m.read32(m.read32(0xffc12e + i * 4)));
		assert(polygons.size() == 5);
		const auto object = m.m_gameplay.object;
		for (int f = 1; f <= 1800; f++) {
			arcade.run_frame();
			m.run_frame();
			if (smooth) poses.compare();
			const size_t common = std::min(simulation[0].size(), simulation[1].size());
			while (compared < common) {
				assert(simulation[0][compared] == simulation[1][compared]);
				compared++;
			}
			if (f % 4 != 1 || (smooth && m.m_logic[1].frame != m.frame_number() - 1)) continue;
			if (smooth) m.render_smooth(double(m.frame_number()) - .5);
			const size_t n = size_t(m.frame_w()) * m.frame_h();
			const std::vector<uint32_t> picture(m.frame().data(), m.frame().data() + n);
			bool original_visible = false;
			m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t poly, uint32_t size, const float *data) {
				auto effect = object(owner, texture, poly, size, data);
				if (polygons.count(poly)) {
					assert(owner >= 0x407900 && owner < 0x410000);
					assert(m.read32(owner + 0xa) == 0xffbf6c);
					const uint32_t cell = m.read16(owner + 0x34);
					assert(cell < 256);
					original_visible = (m.read32(0x501aa0 + cell / 32 * 4) & (1u << (cell % 32))) != 0;
					effect.hidden = true;
				}
				return effect;
			};
			m.redraw();
			int changed = 0;
			for (size_t i = 0; i < n; i++) if (picture[i] != m.frame().data()[i]) changed++;
			if (changed > 4) {
				if (original_visible) inside_pixels++;
				else {
					outside_pixels++;
					if (f >= 1200 && f <= 1600) late_pixels++;
				}
			}
			m.m_gameplay.object = object;
		}
		const int matching = poses.count(poses.matching, 0xffbf6c), wrong = poses.count(poses.wrong, 0xffbf6c);
		printf("Acropolis boats (%s, smooth %s, LOD %s): %d calls, %d outside mask, %d matrix writes, %d renderer copies, %d/%d matching poses, %d in-mask and %d distant pixel samples (%d near final curve), %zu matching simulation updates\n",
			native ? "native" : "interpreter", smooth ? "on" : "off", lod ? "on" : "off",
			calls, outside, matrices, copies, matching, matching + wrong, inside_pixels, outside_pixels, late_pixels, compared);
		poses.report_transitions("Acropolis boats");
		// The first culled update after a drawn one keeps the pose that the CPU drew last.
		assert(poses.jumped.empty());
		// The gate keeps the arcade's mask: the CPU draws the visible fleet (ten matrices, two
		// 16-bit writes each), and the renderer draws the culled fleet from its record.
		assert(calls > 100 && outside > 100 && matrices == (calls - outside) * 20 && copies == outside * 10);
		assert(wrong == 0);
		if (smooth) assert(matching > 100);
		// The roadside advertisement (FFB56F) tests the same mask; a culled one is drawn from its record.
		const int advertisement = poses.count(poses.matching, 0xffb56f);
		printf("Expert advertisement (%s, smooth %s): %d renderer copies, %d/%d matching poses\n",
			native ? "native" : "interpreter", smooth ? "on" : "off", advertisement_copies,
			advertisement, advertisement + poses.count(poses.wrong, 0xffb56f));
		assert(advertisement_copies > 100 && !poses.count(poses.wrong, 0xffb56f));
		if (smooth) assert(advertisement > 10);
		assert(inside_pixels > 5 && outside_pixels > 5 && late_pixels > 0 && compared > 500);
		if (native) assert(rec::fallback_count() == 0);
	}

	static void attract_scenery(const char *dir, bool full, bool smooth, bool lod, bool native)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(m.cpu(), "vr");
			assert(rec::build_native(m.program_rom(), map));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		m.set_smooth(smooth);
		game::vr::set_extended_draw_distance(m, full);
		game::vr::set_lod(m, lod);
		m.reset();
		int checks = 0, wheels = 0, culled = 0, active = 0, parts = 0, outside = 0, distant = 0, copies = 0;
		animated_prop_poses poses{ m };
		std::map<std::vector<uint32_t>, std::set<uint32_t>> expected;
		const auto read32_value = m.m_gameplay.read32_value;
		m.m_gameplay.read32_value = [&](uint32_t pc, uint32_t address, uint32_t value) {
			const uint32_t result = read32_value(pc, address, value);
			if (pc == 0xffd928 && address >= 0x501aa0 && address <= 0x501abc) {
				wheels++;
				const uint32_t bit = 1u << (m.read16(m.cpu().reg(25) + 0x34) % 32);
				if (!(value & bit)) outside++;
				assert(result == value);
				if (!(result & bit)) {
					culled++;
					if (m.read8(0x501a35)) distant++;
				} else if (m.read8(0x501a35)) active++;
			}
			return result;
		};
		const auto matrix_objects = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			poses.capture();
			auto extra = matrix_objects(word);
			for (const auto &o : extra)
				if (o.owner && m.read32(o.owner + 0xa) == 0xffd919) {
					assert(o.transform && o.key);
					copies++;
				}
			if (m.cpu().pc() == 0xff8500) {
				const uint32_t caller = m.read32(m.cpu().reg(31));
				if (caller == 0xffd9e8 || caller == 0xffda21 || caller == 0xffda67) parts++;
			}
			if (extra.empty()) return extra;
			std::vector<uint32_t> key;
			for (const auto &o : extra) key.push_back(o.polygon);
			auto &objects = expected[key];
			const uint32_t table = m.read32(0x501948);
			for (int cell = 0; cell < 256; cell++) {
				uint32_t record = m.read32(table + cell * 4);
				if (!record || record == 0xffffffff) continue;
				for (int n = 0; m.read32(record); n++, record += 12) {
					assert(n < 4096);
					objects.insert(m.read32(record));
				}
			}
			return extra;
		};
		for (int f = 1; f <= 6000; f++) {
			m.run_frame();
			if (!smooth) continue;
			poses.compare();
			const auto &frame = m.m_logic[1];
			if (frame.frame != f - 1) continue;
			std::set<uint32_t> drawn;
			const std::set<uint32_t> *course = nullptr;
			for (const auto &slot : frame.slots) {
				if (!slot.extra.empty()) {
					assert(slot.owner == 1);
					std::vector<uint32_t> key;
					for (const auto &o : slot.extra) key.push_back(o.polygon);
					course = &expected.at(key);
				}
				for (const auto &o : slot.extra) drawn.insert(o.polygon);
				for (uint32_t poly : slot.polys) drawn.insert(poly);
				// The CPU's wheel parts belong to their record's slot. The renderer's copies of a
				// culled wheel are in the scenery slot, and each copy names its record.
				for (uint32_t caller_poly : { 0x2e0130u, 0x2e0140u, 0x2e0150u }) {
					const uint32_t polygon = m.read32(caller_poly);
					const auto drawn_parts = std::count(slot.polys.begin(), slot.polys.end(), polygon);
					const auto copied_parts = std::count_if(slot.extra.begin(), slot.extra.end(),
						[&](const auto &o) { return o.polygon == polygon; });
					if (drawn_parts > copied_parts) assert(slot.owner >= 0x400000 && slot.owner < 0x410000);
					for (const auto &o : slot.extra)
						if (o.polygon == polygon) assert(o.owner >= 0x407900 && o.owner < 0x410000);
				}
			}
			if (!course) continue;
			checks++;
			for (uint32_t polygon : *course) assert(drawn.count(polygon));
		}
		int matching = 0, wrong = 0, rides = 0;
		for (const auto &[handler, count] : poses.matching) matching += count;
		for (const auto &[handler, count] : poses.wrong) wrong += count;
		for (uint32_t handler : { 0xffd76bu, 0xffd919u, 0xffdaabu })
			if (poses.count(poses.matching, handler) > 10) rides++;
		printf("Attract scenery (%s, %s, smooth %s, LOD %s): %d complete lists; wheel %d calls, %d outside, %d culled, %d part writes, %d renderer copies; %d/%d matching prop poses (%d rides)\n",
			native ? "native" : "interpreter", full ? "full" : "arcade", smooth ? "on" : "off", lod ? "on" : "off",
			checks, wheels, outside, culled, parts, copies, matching, matching + wrong, rides);
		poses.report_transitions("Attract scenery");
		// The first culled update after a drawn one keeps the pose that the CPU drew last.
		assert(poses.jumped.empty());
		assert(wheels > 100 && outside > 100 && active > 0);
		assert(parts == active * 3 * 2); // Each matrix command is written as two 16-bit words.
		// The gate keeps the arcade's mask in both modes. Full draws the culled wheel from its record.
		assert(culled == outside && wrong == 0);
		if (full) {
			assert(distant > 0 && copies == distant * 3);
			if (smooth) assert(checks > 100 && matching > 100 && rides == 3);
		} else assert(copies == 0 && checks == 0);
	}

	static void crash_materials()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		regions.maincpu.resize(0x1000000);
		auto write = [&](uint32_t address, uint32_t value) {
			for (int i = 0; i < 4; i++) regions.maincpu[address + i] = uint8_t(value >> (i * 8));
		};
		write(0xfcd395 + 4, 0x9000);
		write(0x9000, 0x1234);
		for (int color = 1; color < 8; color++) {
			write(0xfcd195 + color * 32 + 16, 0x9100 + color * 16);
			write(0x9100 + color * 16 + 4, 0x40000 + color * 2);
		}
		model1 m(std::move(regions));
		assert(game::vr::enable_standalone_car_color(m));
		m.write32(0x501320, 0x400d00);
		m.write8(0x40dc8c, 0);
		m.work_ram()[0x1138] = 0x14;
		for (int color = 1; color < 8; color++) {
			m.write8(0x40dca2, uint8_t(color));
			const uint16_t paint = uint16_t(0x100 + color);
			m.m_tgp_ram[color * 2 + 1] = paint;
			const auto effect = m.m_gameplay.object(0x400d00, 0x40000, 0x1234, 0, nullptr);
			assert(effect.material);
			for (int material = 0; material <= 0xffff; material++) {
				const int pen = material & 0x3ff;
				const auto expected = pen == 2 || pen == 0xee || pen == 0xf6
					? uint16_t((material & 0xfc00) | paint) : uint16_t(material);
				assert(effect.material(uint16_t(material)) == expected);
			}
			assert(!m.m_gameplay.object(0x400f80, 0x40000, 0x1234, 0, nullptr).material);
			assert(!m.m_gameplay.object(0x400d00, 0x40000, 0x5678, 0, nullptr).material);
		}
		m.write8(0x40dca2, 0);
		assert(!m.m_gameplay.object(0x400d00, 0x40000, 0x1234, 0, nullptr).material);
		m.write8(0x40dca2, 3);
		m.write8(0x40dc8c, 1);
		assert(!m.m_gameplay.object(0x400d00, 0x40000, 0x1234, 0, nullptr).material);
		m.write8(0x40dc8c, 0);
		m.work_ram()[0x1138] = 3;
		assert(!m.m_gameplay.object(0x400d00, 0x40000, 0x1234, 0, nullptr).material);
	}

	static void crash_livery(const char *dir, bool smooth, bool native = false)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		assert(game::vr::enable_standalone_car_color(m));
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(m.cpu(), "vr");
			assert(rec::build_native(m.program_rom(), map));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		m.set_smooth(smooth);
		m.reset();
		for (int f = 0; f < 900; f++) m.run_frame();
		assert(game::vr::set_coin_setting(m, game::vr::FREE_PLAY));
		assert(game::vr::set_machine_setting(m, game::vr::machine_setting::car_color, 3));
		m.reset();
		const auto rom = m.program_rom();
		const auto object_effect = m.m_gameplay.object;
		size_t painted = 0, neutral = 0, opponents = 0;
		std::set<uint32_t> damaged;
		for (int i = 0; i < 3; i++) damaged.insert(m.read32(m.read32(0xfd4a39 + i * 4)));
		std::set<uint32_t> seen;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t tex, uint32_t poly, uint32_t size, const float *data) {
			auto effect = object_effect(owner, tex, poly, size, data);
			if (owner >= 0x400d00 && owner <= 0x401e80 && owner != m.read32(0x501320)) {
				assert(!effect.material && !effect.colour);
				opponents++;
			}
			if (!effect.material) return effect;
			assert(owner == m.read32(0x501320));
			assert(!effect.hidden && !effect.point && !effect.normal && !effect.polygon);
			if (!damaged.count(poly)) return effect;
			seen.insert(poly);
			const auto material = effect.material;
			effect.material = [&, material](uint16_t before) {
				const uint16_t after = material(before);
				assert((before & 0xfc00) == (after & 0xfc00));
				const uint16_t pen = before & 0x3ff;
				if (pen == 0x02 || pen == 0xee || pen == 0xf6) {
					const uint16_t paint = m.palette_word(0x1000 | (after & 0x3ff));
					const int r = paint & 31, g = (paint >> 5) & 31, b = (paint >> 10) & 31;
					assert(g > r && g > b);
					painted++;
				} else {
					assert(before == after);
					neutral++;
				}
				return after;
			};
			return effect;
		};
		int racing = 0;
		for (int f = 1; f <= 6000 && racing < 240; f++) {
			m.m_inputs[0] = uint8_t(~((f >= 3000 && f < 3006) || (f >= 3120 && f < 3126) ? 0x10 : 0));
			assert(m.set_analog_input(0, 0x80));
			assert(m.set_analog_input(1, 0xff));
			m.run_frame();
			if (smooth) m.render_smooth(double(m.frame_number()) - 0.5);
			if (m.work_ram()[0x1138] != 0x14) continue;
			racing++;
			// Exercise the ROM's three impact models, not replacement host geometry.
			if (racing == 60 || racing == 100 || racing == 140) {
				const uint32_t player = m.read32(0x501320);
				m.write16(player + 0x191, 1);
				const uint32_t flags = racing == 60 ? 8 : racing == 100 ? 16 : 24;
				m.write32(player, (m.read32(player) & ~24u) | flags);
			}
		}
		printf("VR green crash livery (%s, smooth %s): %zu painted and %zu unchanged detail polygons, %zu opponent objects, %zu impact models\n",
			native ? "native" : "interpreter", smooth ? "on" : "off", painted, neutral, opponents, seen.size());
		assert(racing == 240 && painted > 100 && neutral > 100 && opponents > 100);
		assert(seen == damaged && m.program_rom() == rom);
		if (native) assert(rec::fallback_count() == 0);
	}

	static void scenery_distance(const char *dir, bool smooth, bool lod, const char *scenario = "alternate")
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_smooth(smooth);
		game::vr::set_lod(m, lod);
		m.reset();
		auto play = game::make_auto_play(game::id{ "vr" }, scenario, 12345, true);
		assert(play);
		using object_key = std::pair<uint32_t, uint32_t>;
		std::set<object_key> drawn;
		int checked = 0, incomplete = 0, budget_skips = 0;
		bool collecting = false;
		std::set<uint8_t> phases;
		const auto matrix_objects = m.m_gameplay.matrix_objects;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			auto extra = matrix_objects(word);
			if (collecting)
				for (const auto &object : extra)
					if (!object.owner) assert(drawn.emplace(object.texture, object.polygon).second);
			return extra;
		};
		auto trace = [&](uint32_t pc) {
			if (pc == 0xff8450) {
				drawn.clear();
				collecting = true;
			}
			if (!collecting) return;
			if (pc == 0xff84a2 && m.read32(0x5011a0) > m.read32(0x5011b0)) budget_skips++;
			if (pc == 0xff8566 && m.read32(m.cpu().reg(31)) == 0xff846f)
				assert(drawn.emplace(m.cpu().reg(4), m.cpu().reg(3)).second);
			if (pc != 0xff8473) return;
			collecting = false;
			std::set<object_key> expected;
			const uint32_t table = m.read32(0x501948);
			for (int cell = 0; cell < 256; cell++) {
				uint32_t record = m.read32(table + cell * 4);
				if (!record || record == 0xffffffff) continue;
				for (int n = 0; m.read32(record); n++, record += 12) {
					assert(n < 4096);
					expected.emplace(m.read32(record + 4), m.read32(record));
				}
			}
			checked++;
			phases.insert(m.work_ram()[0x1138]);
			if (drawn != expected) {
				if (!incomplete)
					printf("Scenery gap: drawn %zu of %zu objects, budget %u/%u\n",
						drawn.size(), expected.size(), m.read32(0x5011a0), m.read32(0x5011b0));
				incomplete++;
			}
		};
		for (int f = 1; f <= 4500; f++) {
			const auto inputs = play->frame(f);
			for (size_t c = 0; c < inputs.analog.size(); c++)
				if (inputs.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(inputs.analog[c])));
			for (size_t c = 0; c < inputs.pressed.size(); c++)
				m.m_inputs[c] = uint8_t(~inputs.pressed[c]);
			if (f == 3300) m.on_instruction = trace;
			if (!*scenario && (f == 4000 || f == 4200 || f == 4400)) {
				assert(m.work_ram()[0x1138] == 0x14);
				const uint32_t player = m.read32(0x501320);
				m.write16(player + 0x191, 1);
				const uint32_t flags = f == 4000 ? 8 : f == 4200 ? 16 : 24;
				m.write32(player, (m.read32(player) & ~24u) | flags);
			}
			m.run_frame();
			if (smooth && f >= 3300) m.render_smooth(f - 0.5);
			const auto error = play->check(f, m);
			if (!error.empty()) fprintf(stderr, "%s\n", error.c_str());
			assert(error.empty());
		}
		printf("VR %s scenery (smooth %s, LOD %s): %d lists, %d incomplete, %d budget skips\n",
			scenario, smooth ? "on" : "off", lod ? "on" : "off", checked, incomplete, budget_skips);
		assert(checked > 100 && incomplete == 0);
		if (lod) assert(budget_skips > 0);
		else assert(budget_skips == 0);
		assert(phases.count(0x12) && phases.count(0x14));
	}

	static void backface_specular()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.m_view->spec_enable = true;
		m.m_view->set_lightparam(0, 0.5f, 0.2f, 1.0f, 4);
		glm::vec3 light(0, 0, 1), front(0, 0, 1), back(0, 0, -1), edge(1, 0, 0);
		assert(m.compute_specular(front, light, 1, 0) > 0);
		assert(m.compute_specular(back, light, -1, 0) == 0);
		assert(m.compute_specular(edge, light, 0, 0) == 0);
		m.m_view->spec_enable = false;
		assert(m.compute_specular(front, light, 1, 0) == 0);
	}

	static void logo_shading(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_smooth(true);
		m.reset();
		bool saw_logo = false, back_only = true, hide_logo = false;
		m.m_gameplay.object = [&](uint32_t, uint32_t, uint32_t poly, uint32_t, const float *) {
			game::object_effects effect;
			effect.hidden = poly != 0x1031c7 || hide_logo;
			if (effect.hidden) return effect;
			saw_logo = true;
			effect.normal = [&](float &x, float &y, float &z) {
				const glm::vec3 normal(x, y, z);
				if (glm::dot(normal, normal) == 0) return;
				glm::vec3 current = normal;
				m.m_view->transform_vector(current);
				back_only &= glm::dot(glm::normalize(current), m.m_view->light) < -0.5f;
				if (m.m_shade_from && m.m_alpha < 1) {
					for (const float *matrix : { m.m_shade_from, m.m_shade_to }) {
						const glm::vec3 turned(
							matrix[0] * x + matrix[3] * y + matrix[6] * z,
							matrix[1] * x + matrix[4] * y + matrix[7] * z,
							matrix[2] * x + matrix[5] * y + matrix[8] * z);
						back_only &= glm::dot(glm::normalize(turned), m.m_view->light) < -0.5f;
					}
				}
			};
			return effect;
		};
		size_t checked = 0;
		for (int f = 1; f <= 2800; f++) {
			m.run_frame();
			if (f < 280 || f % 2) continue;
			for (double fraction : { 0.0, 0.5 }) {
				saw_logo = false;
				back_only = true;
				m.render_smooth(double(m.frame_number() - 1) + fraction);
				if (!saw_logo || !back_only) continue;
				const size_t count = size_t(m.frame_w()) * m.frame_h();
				const std::vector<uint32_t> logo(m.frame().data(), m.frame().data() + count);
				hide_logo = true;
				m.redraw();
				hide_logo = false;
				for (size_t i = 0; i < count; i++) {
					if (logo[i] == m.frame().data()[i]) continue;
					for (int shift : { 0, 8, 16 }) assert(((logo[i] >> shift) & 0xff) <= 0x60);
					checked++;
				}
			}
		}
		assert(checked > 1000);
		printf("VR reverse logo shading: %zu pixels retain their dark shade across arcade and interpolated pictures\n", checked);
	}

	static void race_grid_hud_transition(const char *dir, const char *scenario)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(m.cpu(), "vr");
		assert(rec::build_native(m.program_rom(), map));
		m.run_cpu = [](int cycles) { rec::run(cycles); };
		m.set_aspect(16.0f / 9);
		m.reset();
		auto play = game::make_auto_play(game::id{"vr"}, scenario, 12345, false);
		assert(play);
		bool grid = false, racing = false;
		size_t transition_frames = 0, unpinned = 0;
		uint8_t previous = 0xff;
		for (int frame = 1; frame <= 4500 && !racing; frame++) {
			const auto in = play->frame(frame, m);
			for (size_t channel = 0; channel < in.analog.size(); channel++)
				if (in.analog[channel] >= 0) assert(m.set_analog_input(channel, uint8_t(in.analog[channel])));
			for (size_t port = 0; port < in.pressed.size(); port++)
				m.m_inputs[port] = uint8_t(~in.pressed[port]);
			m.set_drawing(frame >= 3100);
			m.run_frame();
			const uint8_t phase = m.work_ram()[0x1138];
			if (phase == 0x12 && m.m_wide_frame) grid = true;
			if (!grid) continue;
			if (phase != previous) {
				printf("VR %s HUD transition: frame=%d phase=%02x wide=%d pinned=%d\n",
					*scenario ? scenario : "beginner", frame, phase, m.m_wide_frame, m.hud_edge_pinning_active());
				fflush(stdout);
				previous = phase;
			}
			if (phase == 0x13) transition_frames++;
			assert(phase == 0x12 || phase == 0x13 || phase == 0x14);
			const auto hash = input_replay::ram_hash(m);
			unpinned += !m.hud_edge_pinning_active() ||
				m.hud_edge_offset(48, 100) != -m.m_ext ||
				m.hud_edge_offset(400, 448) != m.m_ext ||
				m.hud_view_offset(149, 12) != m.m_ext ||
				m.hud_view_offset(-232, 134) != -m.m_ext;
			assert(m.hud_edge_offset(230, 266) == 0);
			assert(input_replay::ram_hash(m) == hash);
			racing = phase == 0x14;
		}
		assert(grid && racing && transition_frames > 0);
		assert(unpinned == 0);
	}

	static void race_grid_hud(const char *dir, const char *scenario, float aspect)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_aspect(aspect);
		m.reset();
		auto play = game::make_auto_play(game::id{ "vr" }, scenario, 12345, false);
		assert(play);
		std::set<uint8_t> checked;
		size_t gauge_pixels = 0, go_pixels = 0;
		for (int f = 1; f <= 4800; f++) {
			const auto in = play->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t c = 0; c < in.pressed.size(); c++)
				m.m_inputs[c] = uint8_t(~in.pressed[c]);
			m.run_frame();
			const uint8_t phase = m.work_ram()[0x1138];
			if (phase != 0x12 && phase != 0x14) continue;
			assert(m.hud_edge_pinning_active());
			bitmap_rgb32 original;
			original.allocate(model1::SCREEN_W + 2 * m.m_ext, model1::SCREEN_H);
			original.fill(model1::KEY);
			m.m_tiles.m_ox = m.m_ext;
			m.m_tiles.draw(original, original.cliprect(), 1, 0, 0);
			m.m_tiles.m_ox = 0;
			const auto &cached = m.cached_layer(1, 0).px;
			assert(m.m_tiles.tile_r(0x5000) == 0 && m.m_tiles.tile_r(0x5004) == 0);
			for (int y = 0; y < model1::SCREEN_H; y++)
				for (int x = 0; x < model1::SCREEN_W; x++) {
					const uint32_t value = original.pix(y, m.m_ext + x);
					if (value == model1::KEY) continue;
					const uint32_t code = m.m_tiles.tile_code(m.m_tiles.tile_r((y / 8) * 64 + x / 8));
					if (code >= 0x1180 && code <= 0x11bc) {
						assert(cached.pix(y, x) == value);
						gauge_pixels++;
					} else if (code >= 0x1300 && code <= 0x15ff) {
						assert(cached.pix(y, m.m_ext + x) == value);
						go_pixels++;
					}
				}
			m.pin_hud_tiles(original, 1);
			assert(std::equal(original.data(), original.data() + size_t(original.width()) * original.height(), cached.data()));
			size_t edge_pixels = 0;
			for (int y = 0; y < model1::SCREEN_H; y++)
				for (int x = 0; x < m.m_ext; x++)
					edge_pixels += cached.pix(y, x) != model1::KEY;
			if (edge_pixels > 100) checked.insert(phase);
		}
		assert(checked.size() == 2);
		assert(gauge_pixels > 10000);
		if (!*scenario) assert(go_pixels > 10000);
		printf("VR %s countdown/grid/racing HUD: edge-anchored at %.3f; centered prompts unchanged\n",
			*scenario ? scenario : "beginner", aspect);
	}

	static void race_grid_hud(const char *dir)
	{
		for (const char *scenario : { "", "intermediate" })
			for (float aspect : { 16.0f / 10, 16.0f / 9, 21.0f / 9 })
				race_grid_hud(dir, scenario, aspect);
	}

	static void results_banner(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_aspect(16.0f / 9);
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		auto play = game::make_auto_play(game::id{ "vr" }, "qualifying", 12345, false);
		assert(play);
		int result_frame = 0;
		size_t checked = 0, side_pixels = 0, settled_pixels = 0;
		for (int f = 1; f <= 20700; f++) {
			const auto in = play->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t c = 0; c < in.pressed.size(); c++) m.m_inputs[c] = uint8_t(~in.pressed[c]);
			m.set_drawing(f >= 20350);
			m.run_frame();
			if (m.work_ram()[0x1138] != 0x1c) continue;
			if (result_frame++ >= 90) break;
			if (result_frame <= 30) {
				std::array<uint16_t, model1::SCREEN_H> scroll_before;
				for (int y = 0; y < model1::SCREEN_H; y++) scroll_before[y] = m.m_tiles.tile_r(0x4000 + y);
				model1::gpu_parts parts;
				const int rendered = m.render_parts(double(m.m_frame - 1) + 0.5, parts);
				assert(rendered == 1 || rendered == 2);
				for (int y = 0; y < model1::SCREEN_H; y++) assert(m.m_tiles.tile_r(0x4000 + y) == scroll_before[y]);
			}
			if ((result_frame - 1) % 5) continue;
			assert(m.m_tiles.tile_r(0x5000) == 0x8000 && m.m_tiles.tile_r(0x5004) == 0x4000);
			// Read the complete, stationary artwork independently of the animated clipping.
			std::array<uint16_t, model1::SCREEN_H> scroll;
			for (int y = 0; y < model1::SCREEN_H; y++) {
				scroll[y] = m.m_tiles.tile_r(0x4000 + y);
				m.m_tiles.tile_w(0x4000 + y, 0, 0xffff);
			}
			bitmap_rgb32 artwork;
			artwork.allocate(model1::SCREEN_W + 512, model1::SCREEN_H);
			artwork.fill(model1::KEY);
			m.m_tiles.m_ox = 256;
			m.m_tiles.draw_wide(artwork, 1, 0, 256);
			m.m_tiles.m_ox = 0;
			for (int y = 0; y < model1::SCREEN_H; y++) m.m_tiles.tile_w(0x4000 + y, scroll[y], 0xffff);
			for (float aspect : { 4.0f / 3, 16.0f / 10, 16.0f / 9, 21.0f / 9, 32.0f / 9 }) {
				m.set_aspect(aspect);
				const auto &cached = m.cached_layer(1, 0).px;
				bitmap_rgb32 original;
				original.allocate(cached.width(), cached.height());
				original.fill(model1::KEY);
				m.m_tiles.m_ox = m.m_ext;
				m.m_tiles.draw(original, original.cliprect(), 1, 0, 0);
				m.m_tiles.m_ox = 0;
				for (int y = 0; y < model1::SCREEN_H; y++) {
					const int shift = scroll[y] + (scroll[y] * m.m_ext + 240) / 480;
					for (int x = 0; x < cached.width(); x++) {
						const int source = x - m.m_ext - shift;
						const uint32_t expected = source >= 0 && source < 512
							? artwork.pix(y, 256 + source) : model1::KEY;
						assert(cached.pix(y, x) == expected);
						if (!m.m_ext || !scroll[y]) assert(cached.pix(y, x) == original.pix(y, x));
						if (expected == model1::KEY) continue;
						side_pixels += scroll[y] && x >= m.m_ext + model1::SCREEN_W;
						settled_pixels += !scroll[y];
						assert(scroll[y] != 480);   // The first picture is entirely off-screen.
					}
				}
				bitmap_rgb32 combined;
				uint64_t key = 0, gen = 0;
				m.parts_composite(combined, key, gen, { 1 });
				assert(std::equal(cached.data(), cached.data() + size_t(cached.width()) * cached.height(), combined.data()));
				for (int scale : { 1, 2 }) {
					m.set_render_scale(scale);
					bitmap_rgb32 whole;
					whole.allocate(cached.width() * scale, cached.height() * scale);
					whole.fill(model1::KEY);
					m.draw_tiles(whole, whole.cliprect(), 1, 0);
					for (int y = 0; y < whole.height(); y++)
						for (int x = 0; x < whole.width(); x++)
							assert(whole.pix(y, x) == cached.pix(y / scale, x / scale));
					checked++;
				}
			}
		}
		assert(checked >= 180 && side_pixels > 10000 && settled_pixels > 10000);
		printf("VR results: %zu pictures checked at 4:3, 16:10, 16:9, 21:9 and 32:9, 1x/2x; "
			"wide-edge entry, no wrapping, unchanged settled artwork and matching whole/parts layers\n", checked);
	}

	static void car_visibility(const char *dir, bool extended, bool native = false)
	{
		model1 m(load_regions(dir, game::id{ "vr" })), reference(load_regions(dir, game::id{ "vr" }));
		reference.m_gameplay.record_visibility = {};
		if (native) {
			rec::hints map;
			assert(map.read("assets/games/vr/vr_map.txt"));
			rec::attach(m.cpu(), "vr");
			assert(rec::build_native(m.program_rom(), map));
			m.run_cpu = [](int n) { rec::run(n); };
		}
		for (auto *machine : { &m, &reference }) {
			game::vr::set_extended_draw_distance(*machine, extended);
			machine->set_smooth(true);
			machine->set_aspect(16.0f / 9);
			machine->reset();
		}
		int retained_frames = 0, checked_pictures = 0;
		for (int f = 1; f <= 480; f++) {
			m.run_frame();
			reference.run_frame();
			if (f < 469) continue;
			const auto &b = m.m_logic[1];
			int parts = 0;
			for (const auto &part : b.slots) {
				if (part.owner != 0x401480 || part.polys.empty()) continue;
				parts++;
				assert(part.retained == (b.frame == 472));
			}
			assert(parts == 3);
			assert(m.work_ram() == reference.work_ram() && m.nvram() == reference.nvram());
			for (int r = 0; r < 32; r++) assert(m.cpu().reg(r) == reference.cpu().reg(r));
			assert(m.cpu().pc() == reference.cpu().pc());
			assert(b.list == reference.m_logic[1].list);
			if (b.frame == 472) {
				retained_frames++;
				const auto found = std::find_if(b.visibility.begin(), b.visibility.end(),
					[](const auto &record) { return record.owner == 0x401480; });
				assert(found != b.visibility.end() && found->culled);
				const auto live = m.m_gameplay.record_visibility(0x401480);
				for (const auto &record : live)
					if (record.owner == 0x401480) assert(!record.culled);
				const auto &original = reference.m_logic[1].slots;
				assert(b.slots.size() == original.size() + 3);
				for (size_t i = 0; i < original.size(); i++)
					assert(b.slots[i].owner == original[i].owner && b.slots[i].polys == original[i].polys);
			}
			for (double fraction : { 0.0, 0.5 }) {
				m.render_smooth(double(m.frame_number() - 1) + fraction);
				reference.render_smooth(double(reference.frame_number() - 1) + fraction);
				if (f != 474) continue;
				size_t car_pixels = 0;
				for (int y = 240; y < 340; y++)
					for (int x = 0; x < 200; x++) {
						const size_t i = size_t(y) * m.frame_w() + x;
						car_pixels += m.frame().data()[i] != reference.frame().data()[i];
					}
				assert(car_pixels > 1000);
				checked_pictures++;
			}
		}
		assert(retained_frames == 2 && checked_pictures == 2);
		if (native) assert(rec::fallback_count() == 0);
		printf("VR opening car (%s, %s): all three parts retained for one update, visible in both missing-frame pictures; CPU, RAM and lists unchanged\n",
			extended ? "extended" : "arcade", native ? "native" : "interpreter");
	}

	// SWA's places are tens of thousands of units: the camera's move between two lists fits them
	// (no cut, every part blended), and keyed copies on the stars' slot blend with their pairs.
	static void swa_far_blend()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		model1::logic_frame z, a, b;
		z.frame = 8, a.frame = 10, b.frame = 12;
		auto copy = [](uint64_t key, float x, float z) {
			game::render_object o{ 0, 0x100, 0, 0, std::nullopt };
			o.key = key;
			o.transform = std::array<float, 12>{ 1, 0, 0, 0, 1, 0, 0, 0, 1, x, 0, z };
			return o;
		};
		model1::slot stars;
		stars.polys = { 0x10 };
		z.slots.push_back(stars);
		a.slots.push_back(stars);
		b.slots.push_back(stars);
		a.slots[0].extra = { copy(1, 1000, 5000), copy(2, 0, 9000), copy(2, 40000, 9000), copy(3, 0, 20000), copy(0, 0, 3000) };
		b.slots[0].extra = { copy(1, 1100, 5000), copy(2, 40010, 9000), copy(2, 10, 9000), copy(3, 0, 6000), copy(0, 0, 3000) };
		uint32_t seed = 1;
		auto next = [&] { seed = seed * 1103515245 + 12345; return float((seed >> 8) & 0xffff) / 65536; };
		for (int i = 0; i < 24; i++) {
			model1::slot sa;
			sa.polys = { 0x200u + i };
			sa.mat[9] = (next() - 0.5f) * 90000, sa.mat[10] = (next() - 0.5f) * 30000, sa.mat[11] = 3000 + next() * 60000;
			const float v[3] = { 50 + (next() - 0.5f) * 60, -30 + (next() - 0.5f) * 60, -150 + (next() - 0.5f) * 60 };
			model1::slot sz = sa, sb = sa;
			for (int k = 0; k < 3; k++) sz.mat[9 + k] -= v[k], sb.mat[9 + k] += v[k];
			z.slots.push_back(sz);
			a.slots.push_back(sa);
			b.slots.push_back(sb);
		}
		m.blend_slots(z, a, 0.5);
		m.blend_slots(a, b, 0.5);
		assert(!m.m_blend_cut && m.m_camera_sure && !m.m_camera_cut);
		for (size_t i = 0; i < b.slots.size(); i++) assert(m.m_blend_ok[i]);
		m.m_replaying = true;
		m.m_replay_slot = 0;
		const float expect[] = { 1050, 40005, 5, 0, 0 };   // (the last two: a far jump and no key, unblended)
		const float expect_z[] = { 5000, 9000, 9000, 6000, 3000 };
		for (size_t n = 0; n < b.slots[0].extra.size(); n++) {
			float out[12];
			m.smooth_extra(n, *b.slots[0].extra[n].transform, out);
			assert(std::fabs(out[9] - expect[n]) < 0.01f && std::fabs(out[11] - expect_z[n]) < 0.01f);
		}
		m.m_replaying = false;
		printf("SWA far places: no cut, all parts blended; keyed copies blended with their nearest pair\n");
	}

	// SWA's Death Star surface: cells of a few models round the camera, the list's order changing as
	// the camera crosses into the next cell (one leaving it, one coming in). Each cell pairs with
	// the older copy the camera's move carries onto it, the new one is moved with the camera, and
	// all of them blend by one move (cells drawn from their own pairs' moves cracked apart); a
	// ship of its own model, moving by itself, keeps its pair.
	static void swa_surface_cells()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		model1::logic_frame z, a, b;
		z.frame = 8, a.frame = 10, b.frame = 12;
		const double turn = 2 * M_PI / 180, T[3] = { 40, -20, -300 };
		const double c = std::cos(turn), s = std::sin(turn);
		auto move = [&](model1::slot sl, int times) {   // the camera's move: x' = R x + T, `times` over
			for (int t = 0; t < times; t++) {
				float out[12];
				for (int col = 0; col < 4; col++) {
					const float *v = sl.mat + 3 * col;
					out[3 * col + 0] = float(c * v[0] + s * v[2] + (col == 3 ? T[0] : 0));
					out[3 * col + 1] = float(v[1] + (col == 3 ? T[1] : 0));
					out[3 * col + 2] = float(-s * v[0] + c * v[2] + (col == 3 ? T[2] : 0));
				}
				std::copy_n(out, 12, sl.mat);
			}
			return sl;
		};
		std::vector<model1::slot> cells;
		for (int i = 0; i < 30; i++) {
			model1::slot sl;
			sl.polys = { 0x300u + uint32_t(i % 3) };
			sl.mat[9] = float((i % 6 - 2.5) * 3000), sl.mat[10] = float(-400 - (i % 4) * 600), sl.mat[11] = float(800 + (i / 6) * 3500);
			cells.push_back(sl);
		}
		model1::slot ship;
		ship.polys = { 0x900 };
		ship.mat[9] = 200, ship.mat[10] = -100, ship.mat[11] = 2000;
		model1::slot stars;
		stars.polys = { 0x10 };
		for (auto *lf : { &z, &a }) lf->slots.push_back(stars);
		for (size_t i = 0; i < cells.size(); i++) z.slots.push_back(cells[i]), a.slots.push_back(move(cells[i], 1));
		z.slots.push_back(ship), a.slots.push_back(move(ship, 1));
		// the newer list in another order: cell 4 left it, one came in at the back, of a model in use
		b.slots.push_back(move(stars, 0));
		for (size_t i = 5; i < cells.size(); i++) b.slots.push_back(move(cells[i], 2));
		for (size_t i = 0; i < 4; i++) b.slots.push_back(move(cells[i], 2));
		model1::slot arrived;
		arrived.polys = { 0x301 };
		arrived.mat[9] = -9000, arrived.mat[10] = -400, arrived.mat[11] = 21000;
		b.slots.push_back(move(arrived, 2));
		model1::slot ship_b = move(ship, 2);
		ship_b.mat[9] += 60;   // (its own move, 3% of its depth)
		b.slots.push_back(ship_b);
		m.blend_slots(z, a, 0.5);
		m.blend_slots(a, b, 0.5);
		assert(!m.m_blend_cut && m.m_camera_sure && !m.m_camera_cut);
		for (size_t i = 0; i < b.slots.size(); i++) assert(m.m_blend_ok[i]);
		// every cell from its own older place (the camera's move undone), every one blended by one
		// move: the turn halfway back, from the newer place
		const double ch = std::cos(-turn / 2), sh = std::sin(-turn / 2);
		const size_t first = 1, last = b.slots.size() - 2;
		for (size_t i = first; i <= last; i++) {
			const float *pb = b.slots[i].mat, *from = m.m_blend_from[i].data();
			const double x = pb[9] - T[0], y = pb[10] - T[1], zz = pb[11] - T[2];
			assert(std::fabs(from[9] - (c * x - s * zz)) < 0.5 && std::fabs(from[10] - y) < 0.5 && std::fabs(from[11] - (s * x + c * zz)) < 0.5);
			const float *b0 = b.slots[first].mat, *m0 = m.m_blend[first].data(), *mi = m.m_blend[i].data();
			const double dx = pb[9] - b0[9], dy = pb[10] - b0[10], dz = pb[11] - b0[11];
			assert(std::fabs((mi[9] - m0[9]) - (ch * dx + sh * dz)) < 0.5);
			assert(std::fabs((mi[10] - m0[10]) - dy) < 0.5);
			assert(std::fabs((mi[11] - m0[11]) - (-sh * dx + ch * dz)) < 0.5);
		}
		const size_t s_i = b.slots.size() - 1;
		for (int k = 0; k < 12; k++) assert(m.m_blend_from[s_i][k] == a.slots.back().mat[k]);
		// a fit most slots are off (the trench's walls, a move one cell along fitting a third of
		// them): not the camera's, nothing moved by it; each blends from its own pair
		{
			model1::regions tr;
			tr.title = game::id{ "swa" };
			model1 t(std::move(tr));
			model1::logic_frame tb;
			tb.frame = 12;
			tb.slots.push_back(stars);
			for (size_t i = 0; i < cells.size(); i++) {
				model1::slot sl = move(cells[i], 2);
				if (i % 3) sl.mat[9] += float((i % 2 ? 0.08 : -0.08) * sl.mat[11]);
				tb.slots.push_back(sl);
			}
			model1::logic_frame ta = a;
			ta.slots.pop_back();
			model1::logic_frame tz = z;
			tz.slots.pop_back();
			t.blend_slots(tz, ta, 0.5);
			t.blend_slots(ta, tb, 0.5);
			assert(!t.m_cam_carried);
			int own = 0;
			for (size_t i = 1; i < tb.slots.size(); i++)
				if ((i - 1) % 3 && t.m_blend_ok[i]) {
					for (int k = 0; k < 12; k++) assert(t.m_blend_from[i][k] == ta.slots[i].mat[k]);
					own++;
				}
			assert(own >= 12);
		}
		printf("SWA surface cells: re-ordered and new cells paired by the camera's move, all blended by one move; a ship keeps its pair; a fit most are off moves none\n");
	}

	// A camera swaying (turning back and forth over a degree a list) about a car it keeps in place:
	// its own turn, not evened out, for a while; a steady uneven turn still is.
	static void swaying_camera()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		auto at = [](float degrees) {
			model1::logic_frame l;
			l.has_camera = true;
			const glm::mat3 r = glm::mat3_cast(glm::angleAxis(glm::radians(degrees), glm::vec3(0, 1, 0)));
			for (int c = 0; c < 3; c++) for (int e = 0; e < 3; e++) l.camera[c * 3 + e] = r[c][e];
			return l;
		};
		auto off = [](const model1::logic_frame &l) {
			const glm::quat t(l.turn[0], l.turn[1], l.turn[2], l.turn[3]);
			glm::mat3 cam;
			for (int c = 0; c < 3; c++) for (int e = 0; e < 3; e++) cam[c][e] = l.camera[c * 3 + e];
			return glm::degrees(glm::angle(t * glm::inverse(glm::quat_cast(cam))));
		};
		// uneven steady turn: smoothed (off the camera's own), never held
		model1::logic_frame before;
		float yaw = 0, evened = 0;
		for (int i = 0; i < 12; i++) {
			yaw += i % 2 ? 0.1f : 0.9f;
			model1::logic_frame l = at(yaw);
			m.smooth_turn(l, before);
			assert(l.turn_hold == 0);
			assert(off(l) <= 1.01f);
			evened = std::max(evened, off(l));
			before = l;
		}
		assert(evened > 0.1f);
		// swaying: the camera's own turn from the first swing back, and on for 8 lists from the last
		const float sway[] = { 2.8f, -1.6f, -1.3f, 2.6f, 1.2f, -1.7f, -2.4f, -1.8f, -1.8f, -1.8f, -1.8f, -1.8f, -1.8f, -1.8f, -1.8f };
		const int hold[] = { 0, 8, 7, 8, 7, 8, 7, 6, 5, 4, 3, 2, 1, 0, 0 };
		for (size_t i = 0; i < std::size(sway); i++) {
			yaw += sway[i];
			model1::logic_frame l = at(yaw);
			m.smooth_turn(l, before);
			assert(l.turn_hold == hold[i]);
			if (i > 0) assert(off(l) < 0.01f);      // held, then on from the camera's own speed
			before = l;
		}
		// slowing after a swing: evened out from the speed it slows from, never far ahead of it
		{
			model1::logic_frame last = before;
			for (int i = 0; i < 12; i++) {
				model1::logic_frame l = at(yaw += i % 2 ? 2.4f : -2.4f);
				m.smooth_turn(l, last);
				last = l;
			}
			assert(last.turn_hold > 0);
			float most = 0, first = -1;
			for (float step : { -1.8f, -1.8f, -1.8f, -1.8f, -1.8f, -1.2f, -1.2f, -1.2f, -0.77f, -0.74f, -0.68f, -0.45f, -0.38f, -0.3f, -0.19f, -0.19f, -0.08f, 0.05f, -0.12f, -0.04f }) {
				model1::logic_frame l = at(yaw += step);
				m.smooth_turn(l, last);
				if (l.turn_hold == 0 && first < 0) first = off(l);
				if (l.turn_hold == 0) most = std::max(most, off(l));
				last = l;
			}
			assert(last.turn_hold == 0 && first < 0.01f && most < 0.6f);   // (from the swing's speed: 0.4 at once, then 0.71)
		}
		// the cars: one the camera keeps in place (turning unevenly) eased, a quarter a list, to as
		// drawn; one parked on the track turned with the world
		{
			model1::logic_frame last;
			std::vector<float> kept;
			for (int i = 0; i < 12; i++) {
				model1::logic_frame l = at(yaw += i % 2 ? 0.1f : 0.9f);
				glm::mat3 cam;
				for (int c = 0; c < 3; c++) for (int e = 0; e < 3; e++) cam[c][e] = l.camera[c * 3 + e];
				const glm::vec3 parked = cam * glm::vec3(2, 0, 10);
				l.slots.resize(2);
				l.slots[0].owner = 0x400d00;
				l.slots[0].polys = { 1 };
				l.slots[0].mat[11] = 10;
				l.slots[1].owner = 0x401000;
				l.slots[1].camera_follow = false;
				l.slots[1].polys = { 1 };
				for (int k = 0; k < 3; k++) l.slots[1].mat[9 + k] = parked[k];
				m.smooth_turn(l, last);
				m.follow_records(l, last);
				assert(l.follows.size() == (i ? 1u : 0u));
				if (i) {
					kept.push_back(l.follows[0].weight);
					assert(l.follows[0].owner == 0x400d00);
				}
				last = l;
			}
			for (size_t i = 1; i < kept.size(); i++) assert(kept[i] == std::min(kept[i - 1] + 0.25f, 1.0f) || kept[i] == kept[i - 1]);
			assert(kept.back() == 1);
		}
		// a start from still: not a swing back
		before = model1::logic_frame{};
		for (float step : { 0.0f, 0.05f, -1.2f }) {
			yaw += step;
			model1::logic_frame l = at(yaw);
			m.smooth_turn(l, before);
			assert(l.turn_hold == 0);
			before = l;
		}
	}

	// The attract drive past the bridge, the camera turning unevenly, then swaying about the lead car
	// and slowing: on screen, the cars move on evenly as the game has them, never back and forth.
	static void swaying_car(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		game::vr::set_extended_draw_distance(m, true);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.reset();
		const uint32_t cars[] = { 0x400d00, 0x401c00, 0x401980 };   // the lead car, one behind, one close by
		std::vector<float> xs[3];
		int held = 0, followed = 0;
		for (int f = 1; f <= 1578; f++) {
			m.run_frame();
			if (f < 1440) continue;
			const auto &b = m.m_logic[1];
			held += b.turn_hold > 0;
			for (const auto &r : b.follows) followed += r.owner == cars[0] && r.weight == 1;
			for (double fraction : { 0.0, 0.5 }) {
				m.render_smooth(double(m.frame_number() - 1) + fraction);
				for (int c = 0; c < 3; c++)
					for (size_t i = 0; i < b.slots.size(); i++)
						if (b.slots[i].owner == cars[c] && !b.slots[i].polys.empty()) {
							assert(i < m.m_blend_ok.size() && m.m_blend_ok[i]);
							const float *x = m.m_blend[i].data();
							assert(x[11] > 1);
							if (c == 0 || f >= 1530) xs[c].push_back(x[9] / x[11]);
							break;
						}
			}
		}
		assert(held > 10 && followed > 30 && xs[0].size() == 278 && xs[1].size() == 98 && xs[2].size() == 98);
		// the lead car right to 0.32 of the depth and back to 0.23; the others, out of the swing, as the
		// game has them (the turn smoothed against them, back and forth: up to 0.0016, 0.0016, 0.0077)
		const float most_allowed[] = { 0.0005f, 0.001f, 0.0025f };
		for (int c = 0; c < 3; c++) {
			int turns = 0;
			float most = 0;
			for (size_t i = 2; i < xs[c].size(); i++) {
				const float was = xs[c][i - 1] - xs[c][i - 2], now = xs[c][i] - xs[c][i - 1];
				most = std::max(most, std::fabs(now - was));
				turns += was * now < 0;
			}
			printf("VR swaying camera: car %x moves on evenly (%zu pictures, speed change up to %.5f, %d turns)\n", cars[c], xs[c].size(), most, turns);
			assert(most < most_allowed[c] && turns <= 1);
		}
		printf("VR swaying camera: %d lists the camera's own turn, %d the lead car as drawn\n", held, followed);
	}

	static void culled_records()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		model1::logic_frame previous, current;
		previous.frame = 470;
		current.frame = 472;
		previous.has_camera = current.has_camera = true;
		for (int i : { 0, 4, 8 }) previous.camera[i] = current.camera[i] = 1;
		current.camera[9] = 2;
		model1::slot car;
		car.owner = 0x401480;
		car.polys = { 0x1234 };
		car.objects = { { 0x40000, 0x1234, 0 } };
		car.mat[9] = 10;
		car.mat[11] = 20;
		car.visibility = game::record_visibility{ car.owner, { 10, 0, 20 }, false };
		previous.slots = { car };
		current.visibility = { { car.owner, { 11, 0, 20 }, true } };
		m.m_gameplay.record_visibility = [](uint32_t) -> std::vector<game::record_visibility> {
			assert(false); // Replay must not sample the next update's RAM.
			return {};
		};
		const auto ram = m.work_ram(), nvram = m.nvram(), rom = m.program_rom();
		m.retain_culled_records(current, previous);
		assert(current.slots.size() == 1 && current.slots[0].retained);
		assert(current.slots[0].owner == car.owner);
		assert(current.slots[0].objects.front().polygon == 0x1234);
		assert(std::fabs(current.slots[0].mat[9] - 13) < .0001f);
		assert(std::fabs(current.slots[0].mat[11] - 20) < .0001f);
		assert(m.work_ram() == ram && m.nvram() == nvram && m.program_rom() == rom);
		model1::logic_frame next = current;
		next.frame += 2;
		next.slots.clear();
		m.retain_culled_records(next, current);
		assert(next.slots.empty());
		current.slots = { car };
		m.retain_culled_records(current, previous);
		assert(current.slots.size() == 1 && !current.slots[0].retained);
		current.slots.clear();
		current.visibility[0].culled = false;
		m.retain_culled_records(current, previous);
		assert(current.slots.empty());
		current.visibility.clear();
		m.retain_culled_records(current, previous);
		assert(current.slots.empty());
		current.visibility = { { car.owner, { 11, 0, 20 }, true } };
		current.camera[9] = 20;
		m.retain_culled_records(current, previous);
		assert(current.slots.empty());
		current.camera[9] = 2;
		current.visibility[0].position[0] = 100;
		m.retain_culled_records(current, previous);
		assert(current.slots.empty());
		current.visibility[0].position[0] = 11;
		current.frame = 476;
		m.retain_culled_records(current, previous);
		assert(current.slots.empty());
	}

	static void extra_scenery()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		for (bool smooth : { false, true }) {
			m.set_smooth(smooth);
			bool pending = true;
			m.m_gameplay.matrix_objects = [&](uint32_t &) {
				if (!pending) return std::vector<game::render_object>{};
				pending = false;
				return std::vector<game::render_object>{ { 0x40000, 0x1234, 0 } };
			};
			m.list_written(0, 8);
			assert(m.m_list_extra[0].at(8).front().polygon == 0x1234);
			m.list_written(0, 9);
			assert(m.m_list_extra[0].count(8) == 1 && m.m_list_extra[0].count(9) == 0);
			model1::logic_frame frame;
			frame.list.resize(0x8000);
			frame.list[8] = 0xb;
			frame.list[34] = 0xf;
			m.m_picture_buffer = 0;
			m.index_objects(frame);
			assert(frame.slots.size() == 2 && frame.slots[1].extra.size() == 1);
			assert(frame.slots[1].polys == std::vector<uint32_t>{ 0x1234 });
			assert(frame.objects == 0);
			m.list_written(0, 8);
			assert(m.m_list_extra[0].empty());
			assert(frame.slots[1].extra.front().polygon == 0x1234);
			// a write naming an earlier matrix command: its extras replaced, the written word's dropped
			m.m_gameplay.matrix_objects = [&](uint32_t &word) {
				if (word != 20) return std::vector<game::render_object>{};
				word = 8;
				return std::vector<game::render_object>{ { 0x40000, 0x5678, 0 } };
			};
			m.list_written(0, 8);
			m.m_list_extra[0][20] = { { 0x40000, 0x9abc, 0 } };
			m.list_written(0, 20);
			assert(m.m_list_extra[0].size() == 1 && m.m_list_extra[0].at(8).front().polygon == 0x5678);
			m.m_gameplay.matrix_objects = [&](uint32_t &word) {
				word = 8;
				return std::vector<game::render_object>{};
			};
			m.list_written(0, 21);
			assert(m.m_list_extra[0].empty());
			m.m_gameplay.matrix_objects = {};
		}
	}

	static void scenery_records()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		// No ROM boot runs here to clear the battery-backed car records.
		std::fill(m.nvram().begin(), m.nvram().end(), 0);
		m.set_smooth(true);
		m.cpu().pc_ref() = 0xff8500;
		m.cpu().reg_ptr()[19] = 0x401700;
		m.cpu().reg_ptr()[25] = 0x40a300;
		m.cpu().reg_ptr()[31] = 0x500100;
		for (uint32_t caller : { 0xffb607, 0xffddd4, 0xffddeb, 0xffde6e, 0xffdedc, 0xffdf42,
			0xffcec9, 0xffd5d3, 0xffd603, 0xffc831, 0xffc8e6, 0xffc9b1, 0xffca7c, 0xffaead, 0xff8470 }) {
			m.write32(0x500100, caller);
			m.list_written(0, 8);
			assert(m.m_list_owner[0][8] == (caller == 0xff8470 ? 0x401700 : 0x40a300));
			assert(bool(m.m_list_camera_follow[0][8]) == (caller == 0xff8470));
		}
		m.cpu().pc_ref() = 0xff85d8;
		m.list_written(1, 8);
		assert(m.m_list_owner[1][8] == 0x40a300);
		assert(!m.m_list_camera_follow[1][8]);
		m.cpu().pc_ref() = 0xff8500;
		m.cpu().reg_ptr()[19] = 0x2e0000;
		m.list_written(0, 8);
		assert(m.m_list_owner[0][8] == 1);

		model1::logic_frame a, b;
		a.frame = 0;
		b.frame = 2;
		a.has_camera = b.has_camera = true;
		for (int i : { 0, 4, 8 }) a.camera[i] = b.camera[i] = 1;
		b.camera[9] = 1;
		model1::slot car, palm;
		car.owner = 0x401700;
		car.polys = { 0x13b908 };
		car.mat[11] = 20;
		palm.owner = 0x40a300;
		palm.polys = { 0x172c3f };
		palm.mat[9] = 10;
		palm.mat[11] = 20;
		a.slots = { car, palm };
		car.mat[9] = 6;
		palm.mat[9] = 11;
		palm.polys = { 0x172fa6 };
		model1::slot wheel = car;
		wheel.polys = { 0x128975 };
		b.slots = { car, palm, wheel };
		m.blend_slots(a, b, .5);
		assert(m.m_blend_ok[1]);
		assert(std::fabs(m.m_blend[1][9] - 10.5f) < .0001f);
		a.slots[1].owner = b.slots[1].owner = car.owner;
		m.blend_slots(a, b, .5);
		assert(std::fabs(m.m_blend[1][9] - 10.5f) > 2);

		model1::logic_frame old, current;
		old.has_camera = current.has_camera = true;
		for (int k : {0, 4, 8}) old.camera[k] = current.camera[k] = 1;
		model1::slot world;
		world.owner = 1;
		world.polys = {123};
		game::render_object extra{0x40000, 0x1116c5, 0, 0x40a300};
		extra.transform = std::array<float, 12>{1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 0, 20};
		world.extra.push_back(extra);
		old.slots = {world};
		world.extra.clear();
		model1::slot gate;
		gate.owner = extra.owner;
		gate.camera_follow = false;
		gate.polys = {extra.polygon};
		gate.mat[9] = 12;
		gate.mat[11] = 20;
		current.slots = {world, gate};
		m.blend_slots(old, current, .5);
		assert(m.m_blend_ok[1]);
		assert(std::fabs(m.m_blend_from[1][9] - 10) < .001f);
		assert(std::fabs(m.m_blend[1][9] - 11) < .001f);
		m.set_smooth(false);
		m.cpu().set_reg(19, 0x401700);
		m.list_written(0, 40);
		assert(m.m_list_owner[0][40] == 0x401700);
	}

	static void camera_zoom()
	{
		model1::regions regions;
		regions.title = game::id{"vr"};
		model1 m(std::move(regions));
		m.set_smooth(true);
		const model1::projection_view world{248, 231, 0, 39, 495, 422};
		const model1::projection_view inset{405, 363, 327, 310, 482, 415};
		auto map = world;
		map[6] = std::bit_cast<uint32_t>(149.0f);
		map[7] = std::bit_cast<uint32_t>(12.0f);
		auto frame = [&](float zoom, bool object_specific = false) {
			model1::logic_frame f;
			auto word = [&](uint32_t value) {
				f.list.push_back(uint16_t(value));
				f.list.push_back(uint16_t(value >> 16));
			};
			auto viewport = [&](const auto &view) {
				word(3); word(0);
				for (int i = 0; i < 6; i++) word(view[i]);
				word(0xc); word(view[6]); word(view[7]);
			};
			auto projection = [&](float value) {
				word(9); word(std::bit_cast<uint32_t>(value)); word(std::bit_cast<uint32_t>(value));
			};
			auto draw = [&] {
				word(2);
				for (int i = 0; i < 10; i++) word(0);
			};
			viewport(map);
			projection(70);
			draw();
			projection(zoom);
			viewport(world);
			draw();
			projection(zoom + (object_specific ? 1 : 0));
			draw();
			projection(70);
			viewport(inset);
			draw();
			projection(zoom);
			viewport(world);
			draw();
			word(0xf);
			f.list.resize(0x8000);
			m.index_objects(f);
			return f;
		};
		m.m_logic[0] = frame(100);
		m.m_logic[1] = frame(200);
		m.m_logic[0].frame = 0;
		m.m_logic[1].frame = 2;
		for (double fraction : {0.0, 0.25, 0.5, 0.75}) {
			m.render_smooth(2 + 2 * fraction, false);
			assert(m.m_blend_zooms.at(world)[0] == 100 + 100 * fraction);
			assert(m.m_blend_zooms.at(inset)[0] == 70);
			assert(m.m_blend_zooms.at(map)[0] == 70);
			assert(m.m_view->zoomx == 4 * (100 + 100 * fraction));
			assert(m.m_view->zoomy == m.m_view->zoomx);
		}
		m.render_smooth(4, false);
		assert(m.m_blend_zooms.empty());
		assert(m.m_view->zoomx == 800 && m.m_view->zoomy == 800);
		m.m_logic[1] = frame(200, true);
		assert(!m.m_logic[1].zooms.at(world).uniform);
		m.blend_slots(m.m_logic[0], m.m_logic[1], 0.5);
		assert(!m.m_blend_zooms.count(world) && m.m_blend_zooms.at(inset)[0] == 70);
		float x = 200, y = 200;
		m.m_replaying = true;
		m.m_blend_cut = true;
		m.smooth_zoom(inset, x, y);
		assert(x == 200 && y == 200);
		m.m_blend_cut = false;
		m.m_replay_older = true;
		m.m_replay_extra = false;
		m.smooth_zoom(inset, x, y);
		assert(x == 200 && y == 200);
		m.m_replay_older = false;
		m.m_replaying = false;
		m.smooth_zoom(inset, x, y);
		assert(x == 200 && y == 200);
		puts("Camera zoom: fractional projection, isolated inset, original endpoints and nonuniform/cut guards passed");
	}

	static void world_space_camera_motion()
	{
		model1::regions regions{};
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.set_smooth(true);

		auto store_matrix = [](const glm::mat4 &matrix) {
			std::array<float, 12> values{};
			for (int c = 0; c < 3; c++)
				for (int r = 0; r < 3; r++) values[c * 3 + r] = matrix[c][r];
			for (int r = 0; r < 3; r++) values[9 + r] = matrix[3][r];
			return values;
		};
		auto write_matrix = [&](float *out, const glm::mat4 &matrix) {
			const auto values = store_matrix(matrix);
			for (int i = 0; i < 12; i++) out[i] = values[i];
		};
		auto camera_pose = [](const glm::quat &rotation, const glm::vec3 &eye) {
			glm::mat4 view = glm::mat4_cast(rotation);
			view[3] = glm::vec4(-glm::mat3(view) * eye, 1);
			return view;
		};
		auto turn_values = [](const glm::quat &rotation) {
			return std::array<float, 4>{ rotation.w, rotation.x, rotation.y, rotation.z };
		};

		model1::logic_frame a, b;
		a.frame = 10;
		b.frame = 12;
		a.has_camera = b.has_camera = true;
		const glm::quat camera_turn_a(1, 0, 0, 0);
		const glm::quat camera_turn_b = glm::angleAxis(.15f, glm::vec3(0, 1, 0));
		const glm::quat turn_a(1, 0, 0, 0);
		const glm::quat turn_b = glm::angleAxis(.10f, glm::vec3(0, 1, 0));
		const glm::mat4 ca = camera_pose(camera_turn_a, glm::vec3(0));
		const glm::mat4 cb = camera_pose(camera_turn_b, glm::vec3(4, 1, -1));
		a.camera = store_matrix(ca);
		b.camera = store_matrix(cb);
		a.turn = turn_values(turn_a);
		b.turn = turn_values(turn_b);
		a.turn_age = b.turn_age = 2;

		glm::mat4 world(1);
		world[3] = glm::vec4(0, 0, 100, 1);
		glm::mat4 scenery_from(1), scenery_to(1), car_from(1), car_to(1);
		scenery_from[3] = glm::vec4(10, 0, 100, 1);
		scenery_to[3] = glm::vec4(20, 2, 100, 1);
		car_from[3] = glm::vec4(5, 0, 120, 1);
		car_to[3] = glm::vec4(15, 2, 120, 1);

		model1::slot still_from, still_to, scenery_from_slot, scenery_to_slot, car_from_slot, car_to_slot;
		still_from.owner = still_to.owner = 1;
		still_from.polys = still_to.polys = { 0x100001 };
		write_matrix(still_from.mat, ca * world);
		write_matrix(still_to.mat, cb * world);
		scenery_from_slot.owner = scenery_to_slot.owner = 2;
		scenery_from_slot.camera_follow = scenery_to_slot.camera_follow = false;
		scenery_from_slot.polys = scenery_to_slot.polys = { 0x100002 };
		write_matrix(scenery_from_slot.mat, ca * scenery_from);
		write_matrix(scenery_to_slot.mat, cb * scenery_to);
		car_from_slot.owner = car_to_slot.owner = 3;
		car_from_slot.polys = car_to_slot.polys = { 0x100003 };
		write_matrix(car_from_slot.mat, ca * car_from);
		write_matrix(car_to_slot.mat, cb * car_to);
		// drawn by no record, fixed on screen (the speed needle)
		model1::slot needle;
		needle.owner = 0;
		needle.polys = { 0x100004 };
		glm::mat4 needle_view(1);
		needle_view[3] = glm::vec4(1, -2, 8, 1);
		write_matrix(needle.mat, needle_view);
		a.slots = { still_from, scenery_from_slot, car_from_slot, needle };
		b.slots = { still_to, scenery_to_slot, car_to_slot, needle };
		m.blend_slots(a, b, .5);

		assert(m.m_blend_ok[0] && m.m_blend_ok[1] && m.m_blend_ok[2] && m.m_blend_ok[3]);
		const glm::quat raw_turn_mid = glm::slerp(camera_turn_a, camera_turn_b, .5f);
		const glm::quat turn_mid = glm::slerp(turn_a, turn_b, .5f);
		const glm::mat4 camera_mid = camera_pose(raw_turn_mid, glm::vec3(2, .5f, -.5f));
		const glm::mat3 ra(ca), rb(cb);
		const glm::mat4 steer_mid(glm::mat3_cast(turn_mid) * glm::inverse(ra + (rb - ra) * .5f));
		auto on_screen = [](const glm::mat4 &x, const glm::mat4 &y, float u) {
			glm::mat4 r = x + (y - x) * u;
			r[0][3] = r[1][3] = r[2][3] = 0;
			r[3][3] = 1;
			return r;
		};
		glm::mat4 scenery_mid(1), car_mid(1);
		scenery_mid[3] = glm::vec4(15, 1, 100, 1);
		car_mid[3] = glm::vec4(10, 1, 120, 1);
		auto assert_matrix = [](const char *name, const float *actual, const glm::mat4 &expected) {
			for (int c = 0; c < 3; c++)
				for (int r = 0; r < 3; r++)
					if (std::fabs(actual[c * 3 + r] - expected[c][r]) >= 1e-4f) {
						fprintf(stderr, "%s matrix mismatch [%d,%d]: %.7f != %.7f\n", name, c, r, actual[c * 3 + r], expected[c][r]);
						assert(false);
					}
			for (int r = 0; r < 3; r++)
				if (std::fabs(actual[9 + r] - expected[3][r]) >= 1e-4f) {
					fprintf(stderr, "%s translation mismatch [%d]: %.7f != %.7f\n", name, r, actual[9 + r], expected[3][r]);
					assert(false);
				}
		};
		assert_matrix("mid static", m.m_blend[0].data(), camera_mid * world);
		assert_matrix("mid scenery", m.m_blend[1].data(), camera_mid * scenery_mid);
		assert_matrix("mid car", m.m_blend[2].data(), steer_mid * on_screen(ca * car_from, cb * car_to, .5f));
		assert_matrix("mid needle", m.m_blend[3].data(), needle_view);

		m.m_replay_older = true;
		m.blend_slots(a, b, 1.25);
		m.m_replay_older = false;
		const glm::quat raw_turn_past = glm::slerp(camera_turn_a, camera_turn_b, 1.25f);
		const glm::mat4 camera_past = camera_pose(raw_turn_past, glm::vec3(5, 1.25f, -1.25f));
		const glm::mat4 steer_past(glm::mat3_cast(turn_b) * glm::inverse(rb));
		glm::mat4 scenery_past(1), car_past(1);
		scenery_past[3] = glm::vec4(22.5f, 2.5f, 100, 1);
		car_past[3] = glm::vec4(17.5f, 2.5f, 120, 1);
		assert_matrix("past static", m.m_blend[0].data(), camera_past * world);
		assert_matrix("past scenery", m.m_blend[1].data(), camera_past * scenery_past);
		assert_matrix("past car", m.m_blend[2].data(), steer_past * on_screen(ca * car_from, cb * car_to, 1.25f));
		assert_matrix("past needle", m.m_blend[3].data(), needle_view);
		puts("VR interpolation: world and scenery follow the raw camera; cars blend on screen with their filtered turn; unowned parts stay put");
	}

	static void scenery_motion(const char *dir, bool extended)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		game::vr::set_extended_draw_distance(m, extended);
		m.set_smooth(true);
		m.reset();
		std::set<uint32_t> palm_records;
		int checked = 0, views = 0;
		m.on_instruction = [&](uint32_t pc) {
			if (pc != 0xff8500) return;
			const uint32_t poly = m.read32(m.cpu().reg(0));
			if (poly >= 0x16b000 && poly < 0x180000) palm_records.insert(m.cpu().reg(25));
		};
		for (int f = 1; f <= 2000; f++) {
			m.run_frame();
			const auto &a = m.m_logic[0], &b = m.m_logic[1];
			if (!a.has_camera || !b.has_camera || b.frame != f - 1) continue;
			m.blend_slots(a, b, .5);
			if (m.m_blend_cut) continue;
			bool palms = false;
			for (size_t i = 0; i < b.slots.size(); i++) {
				const auto &s = b.slots[i];
				if (s.polys.empty() || s.polys[0] < 0x16b000 || s.polys[0] >= 0x180000) continue;
				assert(palm_records.count(s.owner));
				palms = true;
				std::vector<size_t> old_parts, new_parts;
				for (size_t j = 0; j < a.slots.size(); j++)
					if (a.slots[j].owner == s.owner && !a.slots[j].polys.empty()) old_parts.push_back(j);
				for (size_t j = 0; j < b.slots.size(); j++)
					if (b.slots[j].owner == s.owner && !b.slots[j].polys.empty()) new_parts.push_back(j);
				if (old_parts.size() != new_parts.size()) continue;
				const auto part = std::find(new_parts.begin(), new_parts.end(), i) - new_parts.begin();
				const auto &old = a.slots[old_parts[part]];
				assert(m.m_blend_ok[i]);
				for (int k = 0; k < 12; k++)
					assert(std::fabs(m.m_blend_from[i][k] - old.mat[k]) < .0001f);
				checked++;
			}
			if (palms) views++;
		}
		assert(views > 100 && checked > 500 && palm_records.size() > 1);
		printf("VR palm motion (%s): %d views, %d parts paired to their own scenery records\n",
			extended ? "extended" : "arcade", views, checked);
	}

	static void object_bounds()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		regions.polygons.resize(17 * sizeof(uint32_t));
		model1 m(std::move(regions));
		m.m_quadpt = m.m_quaddb.get();
		m.m_pointpt = m.m_pointdb.get();
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		m.m_view->viewx = 0;
		const auto check = [&](uint32_t texture, uint32_t polygon, uint32_t size, size_t quads = 0) {
			m.m_quadpt = m.m_quaddb.get();
			m.m_pointpt = m.m_pointdb.get();
			float old_z = 0;
			m.push_object(texture, polygon, size, old_z);
			assert(m.m_quadpt == m.m_quaddb.get() + quads);
			assert(m.m_pointpt <= m.m_pointdb.get() + 4);
			assert(m.m_view->viewx == 0);
		};
		check(0x7d082d7d, 0x082d7d08, 0);
		check(0x2d000520, 0xd0f4212d, 0);
		check(0x3ffff, 0, 0);
		check(0x3fffe, 0, 0);
		check(0x100000, 0, 0);
		check(0x40000, 0, 0x1000000);
		check(0x40000, 12, 0);
		check(0x40000, 0x800000 | (0x400000 - 5), 0);
		check(0x40000, 11, 0);
		check(0x40000, 0x800000 | (0x400000 - 6), 0);
		auto *rom = reinterpret_cast<uint32_t *>(m.m_regions.polygons.data());
		rom[6] = 0x1001;
		check(0xfffff, 0, 0);
		rom[6] = 1;
		rom[16] = 1;
		check(0x40000, 0, 0);
		rom[16] = 0;
		check(0x40000, 0, 0);
		// The final word may terminate a stream without another complete record.
		check(0xffffe, 0, 1);
		rom[6] = 0;
		check(0x40000, 0, 0);
		std::fill_n(m.m_view->translation, 12, 0.0f);
		m.m_view->translation[0] = m.m_view->translation[4] = m.m_view->translation[8] = 1;
		m.m_view->ayyc = 1;
		m.m_view->ayys = 0;
		const std::array<uint32_t, 17> visible{
			0xbf800000, 0xbf800000, 0x3f800000,
			0xbf800000, 0x3f800000, 0x3f800000,
			0x5201, 0, 0, 0x3f800000,
			0x3f800000, 0xbf800000, 0x3f800000,
			0x3f800000, 0x3f800000, 0x3f800000, 0
		};
		std::copy(visible.begin(), visible.end(), rom);
		check(0xffffe, 0, 0, 1);
		check(0x3ffff, 0, 0, 1);
		rom[6] = 0x4201;
		check(0x3ffff, 0, 0);
		rom[6] = 0x5201;
		check(0x7d082d7d, 0x082d7d08, 0);
		check(0xffffe, 0, 1, 1);
		puts("Model 1 object address and polygon boundary tests passed");
	}

	static void swa_destroyer_bounds(const char *path)
	{
		const game::id title{ "swa" };
		model1 m(load_regions(path, title));
		m.reset();
		auto script = game::make_auto_play(title, "progression", 12345, false);
		assert(script);
		const auto press = [&](uint8_t button) {
			m.m_inputs[0] = uint8_t(~button);
			for (int f = 0; f < 10; ++f) m.run_frame();
			m.m_inputs[0] = 0xff;
			for (int f = 0; f < 60; ++f) m.run_frame();
		};
		for (int f = 0; f < 1300; ++f) m.run_frame();
		press(4);
		for (int i = 0; i < 7; ++i) press(8);
		press(4);
		for (int row = 0; row < 3; ++row) {
			press(8);
			for (int i = 0; i < 3; ++i) press(4);
		}
		press(8); press(8); press(4);
		for (int i = 0; i < 4; ++i) press(8);
		press(4);
		for (int f = 0; f < 600; ++f) m.run_frame();
		bool malformed = false;
		m.on_instruction = [&](uint32_t pc) {
			if (pc == 0xc197f && m.cpu().reg(0) == 0xd93ce) {
				assert(m.read32(0xd93ce) == 0x082d7d08);
				assert(m.read32(0xd93d2) == 0x7d082d7d);
				malformed = true;
			}
		};
		uint64_t stage = 0;
		for (uint64_t f = 1; f <= 14500; ++f) {
			const bool destroyer = m.read8(0x40f008) == 13 && m.read8(0x40f009) == 5;
			if (destroyer && !stage) stage = f;
			auto in = script->frame(f, m);
			if (destroyer) {
				in.analog[0] = 127;
				in.analog[1] = f - stage < 60 ? 227 : 127;
				in.analog[2] = 28;
			}
			for (size_t c = 0; c < in.analog.size(); ++c)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); ++p) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			m.set_drawing(f % 4 == 0 || f % 150 == 0);
			m.run_frame();
		}
		assert(stage && malformed);
		puts("SWA real-input destroyer malformed-object route survived");
	}

	// an extra object's fade scales its polygons' colours toward black
	static void object_fade()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		const float object[] = { -1, -1, 10, 1, -1, 10, 0, 0, 0, -1, 1, 1, 10, -1, 1, 10 };
		std::copy(std::begin(object), std::end(object), poly);
		const uint32_t flags = 0x00004000 | (1 << 8) | 1;   // a two-sided quad linked to the first edge
		std::memcpy(poly + 6, &flags, 4);
		m.m_tgp_ram[0] = 0x400 | 1;   // unlit: full intensity
		m.m_paletteram16[0x1001] = 0x7fff;
		for (int channel : { 0, 0x2000, 0x4000 }) m.m_color_xlat[(31 << 8) | 0x3f | channel] = 31 << 3;
		const auto colour = [&](float fade) {
			m.m_quadpt = m.m_quaddb.get();
			m.m_pointpt = m.m_pointdb.get();
			float old_z = 0;
			m.m_object_fade = fade;
			m.push_object(0x40000, 0x800000, 1, old_z);
			m.m_object_fade = 1;
			assert(m.m_quadpt > m.m_quaddb.get());
			return m.m_quaddb[0].col & 0xffffff;
		};
		const uint32_t lit = colour(1), half = colour(.5f), none = colour(0);
		assert(lit != 0 && none == 0);
		for (int sh = 0; sh <= 16; sh += 8)
			assert(std::abs(int((half >> sh) & 0xff) - int(std::lround(((lit >> sh) & 0xff) * .5f))) <= 1);

		const float front[12]{1, 0, 0, 0, 1, 0, 0, 0, 1};
		const float back[12]{1, 0, 0, 0, 1, 0, 0, 0, -1};
		const float shade_light[4]{};
		m.m_view->light = glm::vec3(0, 0, -1);
		std::copy_n(front, 12, m.m_view->translation);
		m.m_view->set_lightparam(0, 1, 0, 0, 0);
		m.m_shade_from = front;
		m.m_shade_to = back;
		m.m_shade_light = shade_light;
		m.m_alpha = .5f;
		assert(colour(1) == 0xffffff);  // Unlit material ignores both endpoint shades.
		m.m_tgp_ram[0] = 1;
		for (int channel : {0, 0x2000, 0x4000}) m.m_color_xlat[(31 << 8) | channel] = 0;
		assert(colour(1) == 0x808080);  // White and black endpoints; the current pose is white.
		m.m_view->set_lightparam(0, 1.25f, -.25f, 0, 0);
		m.m_shade_from = back;
		m.m_shade_to = front;
		assert(colour(1) == 0xffffff);  // A negative starting shade uses the current pose.
	}

	static void vr_map_priority(const char *dir)
	{
		model1 m(load_regions(dir, game::id{"vr"}));
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(m.cpu(), "vr");
		assert(rec::build_native(m.program_rom(), map));
		m.run_cpu = [](int cycles) { rec::run(cycles); };
		m.set_aspect(48.0f / 9);
		m.set_smooth(true);
		m.reset();
		auto play = game::make_auto_play(game::id{"vr"}, "", 12345, false);
		assert(play);
		int racing_frames = 0;
		for (int frame = 1; frame <= 4500 && racing_frames < 180; frame++) {
			const auto in = play->frame(frame, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t p = 0; p < in.pressed.size(); p++) m.m_inputs[p] = uint8_t(~in.pressed[p]);
			if (racing_frames >= 100 && racing_frames < 106) m.m_inputs[0] &= ~0x20;
			m.set_drawing(frame >= 3100);
			m.run_frame();
			if (m.work_ram()[0x1138] == 0x14) racing_frames++;
		}
		assert(m.work_ram()[0x1138] == 0x14);
		assert(m.render_smooth(double(m.frame_number()) - 0.5));
		const auto callback = m.m_gameplay.object;
		std::set<uint32_t> map_models;
		m.m_gameplay.object = [&](uint32_t owner, uint32_t texture, uint32_t polygon, uint32_t size, const float *data) {
			if (m.m_view->viewx == 149 + m.hud_edge_extent() && m.m_view->viewy == 12)
				map_models.insert(polygon);
			return callback(owner, texture, polygon, size, data);
		};
		for (bool replaying : {false, true}) {
			map_models.clear();
			m.m_replaying = replaying;
			m.gpu3d_begin(m.m_bitmap);
			m.tgp_render(m.m_bitmap, m.m_bitmap.cliprect(), model1::RENDER_BELOW_HUD);
			size_t map_quads = 0;
			bool map_with_world = false;
			for (const auto &batch : m.m_rec_batches) {
				bool foreground_seen = false;
				bool world_seen = false, map_seen = false;
				for (size_t i = batch.first; i < batch.first + batch.count; i++) {
					const auto *quad = m.m_rec_quads[i];
					foreground_seen |= quad->foreground;
					world_seen |= !quad->foreground;
					assert(!foreground_seen || quad->foreground);
					if (map_models.count(quad->obj & 0x7fffff)) {
						map_quads++;
						map_seen = true;
						assert(quad->foreground);
					}
				}
				map_with_world |= map_seen && world_seen;
			}
			assert(!map_models.empty() && map_quads > 0 && map_with_world);
			m.m_rec = false;
		}
		m.m_replaying = false;
		puts("VR track map: HUD geometry sorted after world geometry");
	}

	static void foreground_order()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		std::array<model1::quad_t, 5> quads;
		quads[0].z = -1;
		quads[1].z = 10;
		quads[2].z = 0;
		quads[3].z = .1f;
		quads[3].foreground = true;
		quads[4].z = .2f;
		quads[4].foreground = true;
		assert(quads[1].compare(&quads[0]) < 0);
		assert(quads[2].compare(&quads[0]) < 0);
		for (int i = 0; i < 3; i++) {
			assert(quads[i].compare(&quads[3]) < 0);
			assert(quads[3].compare(&quads[i]) > 0);
		}

		assert(quads[4].compare(&quads[3]) < 0);
		std::array<model1::point_t, 4> points;
		m.m_quadpt = m.m_quaddb.get();
		m.m_pointpt = m.m_pointdb.get();
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		m.m_view->set_zoom(128, 128);
		points[0] = { -.2f, -.2f, 1 };
		points[1] = { .2f, -.2f, 1 };
		points[2] = { .2f, .2f, 1 };
		points[3] = { -.2f, .2f, -.1f };
		model1::quad_t q(0xffffff, -.1f, &points[0], &points[1], &points[2], &points[3]);
		q.foreground = true;
		m.fclip_push_quad(0, q);
		assert(m.m_quadpt > m.m_quaddb.get());
		for (auto *p = m.m_quaddb.get(); p < m.m_quadpt; p++)
			assert(p->foreground && p->z == -.1f);

		assert(std::find(m.m_video->foreground_objects.begin(), m.m_video->foreground_objects.end(),
			0x1031c7) != m.m_video->foreground_objects.end());
		auto video = *m.m_video;
		video.foreground_objects = { 0x800000 };
		m.m_video = &video;
		float *poly = reinterpret_cast<float *>(m.m_poly_ram.get());
		const float object[] = { -1, -1, 10, 1, -1, 10, 0, 0, 0, -1, 1, 1, 10, -1, 1, 10 };
		std::copy(std::begin(object), std::end(object), poly);
		const uint32_t flags = 0x00004000 | (1 << 8) | 1;
		std::memcpy(poly + 6, &flags, 4);
		std::copy_n(poly, std::size(object), poly + 16);
		m.m_tgp_ram[0] = 0x400 | 1;
		for (bool freecam : { false, true, false }) {
			m.set_free_cam(freecam);
			for (uint32_t polygon : { 0x800000u, 0x800010u }) {
				m.m_quadpt = m.m_quaddb.get();
				m.m_pointpt = m.m_pointdb.get();
				float old_z = 0;
				m.push_object(0x40000, polygon, 1, old_z);
				assert((m.m_quadpt > m.m_quaddb.get()) == !(freecam && polygon == 0x800000));
			}
		}
		m.m_video = &game::get_video(m.title());
		puts("Free camera geometry: foreground overlays omitted, world models retained, overlays restored on exit");
	}

	// widescreen: a direct poly across the arcade's whole screen (SWA's hit flash) reaches the wide
	// picture's edges; one touching a single edge stays
	static void wide_direct_overlay()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		m.m_wide_frame = true;
		const float ext = float(m.m_ext);
		assert(ext > 0);
		auto direct = [&](std::initializer_list<std::pair<float, float>> corners) {
			m.m_pointpt = m.m_pointdb.get();
			m.m_quadpt = m.m_quaddb.get();
			model1::quad_t q;
			int i = 0;
			for (auto [x, y] : corners) {
				model1::point_t *p = m.m_pointpt++;
				p->fx = (x + ext) * m.m_view->scale;
				p->fy = y * m.m_view->scale;
				p->s.x = int32_t(p->fx);
				q.p[i++] = p;
			}
			*m.m_quadpt++ = q;
			m.widen_direct(m.m_pointdb.get(), m.m_quaddb.get());
			std::vector<float> xs;
			for (model1::point_t *p = m.m_pointdb.get(); p < m.m_pointpt; p++) xs.push_back(p->fx / m.m_view->scale - ext);
			return xs;
		};
		const auto flash = direct({ { 0, -1 }, { 496, -1 }, { 496, 383 }, { 0, 383 } });
		assert(flash[0] == -ext && flash[1] == 496 + ext && flash[2] == 496 + ext && flash[3] == -ext);
		const auto panel = direct({ { 0, 55 }, { 384, 55 }, { 384, 223 }, { 0, 223 } });
		assert(panel[0] == 0 && panel[1] == 384);
		m.m_wide_frame = false;
		const auto narrow = direct({ { 0, -1 }, { 496, -1 }, { 496, 383 }, { 0, 383 } });
		assert(narrow[0] == 0 && narrow[1] == 496);
		m.m_pointpt = m.m_pointdb.get();
		m.m_quadpt = m.m_quaddb.get();
		puts("Model 1 widescreen direct overlay checks passed");
	}

	// widescreen, SWA: a wide scene's opaque layer isn't stretched; its sides continue a plain edge's colour, else black
	static void unstretched_backdrops()
	{
		constexpr uint32_t KEY = 0xff000000;
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		m.m_wide_frame = true;
		assert(!m.stretch_backdrops());
		const int ext = m.m_ext, w = model1::SCREEN_W + 2 * ext;
		bitmap_rgb32 px;
		px.allocate(w, model1::SCREEN_H);
		px.fill(KEY);
		for (int y = 0; y < model1::SCREEN_H; y++)
			for (int x = ext; x < ext + model1::SCREEN_W; x++) px.pix(y, x) = 0x00ffffff;
		px.pix(100, ext + model1::SCREEN_W - 1) = 0x00123456;    // art reaching the right edge
		m.fill_backdrop_sides(px);
		for (int y = 0; y < model1::SCREEN_H; y++) {
			assert(px.pix(y, 0) == 0x00ffffff && px.pix(y, ext - 1) == 0x00ffffff);
			assert(px.pix(y, ext + model1::SCREEN_W) == 0 && px.pix(y, w - 1) == 0);
		}
		m.m_wide_frame = false;
		px.fill(KEY);
		px.pix(0, ext) = 0x00ffffff;
		m.fill_backdrop_sides(px);
		assert(px.pix(0, 0) == KEY);

		model1::regions vr;
		vr.title = game::id{ "vr" };
		assert(model1(std::move(vr)).stretch_backdrops());
		puts("Model 1 unstretched widescreen backdrop checks passed");
	}

	static void narrow_screen_backdrops()
	{
		constexpr int h = 20;
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		m.m_wide_frame = false;
		assert(m.extend_backdrops());

		for (int i = 0; i < 0x2000; i++) m.m_pens[i] = i;
		for (int i = 0; i < 16; i++) {
			m.m_tiles.char_w(16 + i, 0x1111, 0xffff);
			m.m_tiles.char_w(32 + i, 0x2222, 0xffff);
		}
		for (int e = 0; e < 0x1000; e++) {
			m.m_tiles.tile_w(0x2000 + e, 1, 0xffff);
			m.m_tiles.tile_w(0x3000 + e, 2, 0xffff);
		}
		m.m_tiles.tile_w(0x5002, 0x200 | h, 0xffff);
		m.m_tiles.tile_w(0x5006, 0x4000, 0xffff);
		m.m_tiles.update(m.m_pens);

		const auto &backdrop = m.cached_layer(4, segas24_tile::DRAW_OPAQUE).px;
		const int ext = m.m_ext;
		for (int x = -ext; x < 496 + ext; x++) {
			const uint32_t expected = (x < h || x >= 512 + h) ? 1 : 2;
			assert(backdrop.pix(100, x + ext) == expected);
		}
		puts("Model 1 narrow-screen tiled backdrop checks passed");
	}

	// A split-mode layer pair (SWA's opening starfield) drawn wide: the two maps sit side by side as
	// one 1024-pixel strip, so the sides carry on from it instead of staying empty.
	static void wide_split_tiles()
	{
		constexpr int ext = 83, h = 20;
		segas24_tile t;
		std::vector<uint32_t> pens(0x2000);
		for (size_t i = 0; i < pens.size(); i++) pens[i] = uint32_t(i);
		for (int i = 0; i < 16; i++) { t.char_w(16 + i, 0x1111, 0xffff); t.char_w(32 + i, 0x2222, 0xffff); }
		for (int e = 0; e < 0x1000; e++) { t.tile_w(0x2000 + e, 1, 0xffff); t.tile_w(0x3000 + e, 2, 0xffff); }
		t.tile_w(0x5002, 0x200 | h, 0xffff);     // layer 4's scroll, the first map on the left
		t.tile_w(0x5006, 0x4000, 0xffff);        // split side by side
		t.update(pens.data());
		bitmap_rgb32 wide, plain;
		wide.allocate(496 + 2 * ext, 384);
		plain.allocate(496 + 2 * ext, 384);
		wide.fill(0xff000000);
		plain.fill(0xff000000);
		t.m_ox = ext;
		t.draw_wide(wide, 4, segas24_tile::DRAW_OPAQUE, ext);
		t.draw(plain, plain.cliprect(), 4, 0, segas24_tile::DRAW_OPAQUE);
		for (int y = 0; y < 384; y += 50)
			for (int x = -ext; x < 496 + ext; x++) {
				const uint32_t want = (x < h || x >= 512 + h) ? 1 : 2;
				assert(wide.pix(y, x + ext) == want);
				if (x >= 0 && x < 496) assert(plain.pix(y, x + ext) == want);
			}
		puts("Model 1 wide split-mode tile checks passed");
	}

	static void hud_edge_pinning()
	{
		model1::regions regions;
		regions.title = game::id{ "vr" };
		model1 m(std::move(regions));
		m.set_aspect(16.0f / 9);
		m.m_wide_frame = true;
		m.m_ram_b[0x1138] = 0x14;
		assert(m.hud_view_offset(149, 12) == m.m_ext);
		assert(m.hud_view_offset(-232, 134) == -m.m_ext);
		assert(m.hud_view_offset(0, -30) == 0);
		assert(m.hud_view_offset(405, 59, true) == m.m_ext);
		assert(m.hud_view_offset(248, 191, true) == 0);
		assert(m.hud_view_offset(405, 59) == 0);
		assert(m.hud_view_offset(149, 12, true) == 0);
		assert(m.hud_edge_pinning_active());

		constexpr uint32_t KEY = 0xff000000;
		const int ext = m.m_ext;
		bitmap_rgb32 pixels;
		pixels.allocate(model1::SCREEN_W + 2 * ext, model1::SCREEN_H);
		pixels.fill(KEY);
		pixels.pix(100, ext + 20) = 0x000000ff;
		pixels.pix(100, ext + model1::SCREEN_W / 2) = 0x0000ff00;
		pixels.pix(100, ext + 400) = 0x00ff0000;
		m.pin_hud_tiles(pixels, 1);
		assert(pixels.pix(100, 20) == 0x000000ff);
		assert(pixels.pix(100, ext + 20) == KEY);
		assert(pixels.pix(100, ext + model1::SCREEN_W / 2) == 0x0000ff00);
		assert(pixels.pix(100, 400 + 2 * ext) == 0x00ff0000);
		assert(pixels.pix(100, ext + 400) == KEY);

		// Two groups on one row: the first moves right onto the second's place. The second clears its place before
		// it moves, and that must not erase the first group's moved pixels.
		{
			bitmap_rgb32 pair;
			pair.allocate(model1::SCREEN_W + 2 * ext, model1::SCREEN_H);
			pair.fill(KEY);
			const int second = 376, first = (second - ext) / 8 * 8;
			assert(first > model1::SCREEN_W / 2 && second - first >= 24 && first + ext + 7 >= second);
			for (int x = 0; x < 8; x++) {
				pair.pix(100, ext + first + x) = 0x000000ff;
				pair.pix(100, ext + second + x) = 0x0000ff00;
			}
			m.pin_hud_tiles(pair, 1);
			for (int x = 0; x < 8; x++) {
				assert(pair.pix(100, 2 * ext + first + x) == 0x000000ff);
				assert(pair.pix(100, 2 * ext + second + x) == 0x0000ff00);
			}
		}

		bitmap_rgb32 untouched;
		untouched.allocate(model1::SCREEN_W + 2 * ext, model1::SCREEN_H);
		untouched.fill(KEY);
		untouched.pix(100, ext + 20) = 0x000000ff;
		m.pin_hud_tiles(untouched, 2);
		assert(untouched.pix(100, ext + 20) == 0x000000ff);
		m.m_ram_b[0x1138] = 0x03;
		for (int x = 16; x < 136; x++) untouched.pix(352, ext + x) = 0x00ffff00;
		for (int x = 400; x < 480; x++) untouched.pix(368, ext + x) = 0x0000ffff;
		for (int x = 180; x < 316; x++) untouched.pix(296, ext + x) = 0x00ffffff;
		m.pin_hud_tiles(untouched, 1);
		assert(untouched.pix(100, ext + 20) == 0x000000ff);
		for (int x = 16; x < 136; x++) {
			assert(untouched.pix(352, x) == 0x00ffff00);
			if (ext + x >= 136) assert(untouched.pix(352, ext + x) == KEY);
		}
		for (int x = 400; x < 480; x++) {
			assert(untouched.pix(368, 2 * ext + x) == 0x0000ffff);
			if (ext + x < 2 * ext + 400) assert(untouched.pix(368, ext + x) == KEY);
		}
		for (int x = 180; x < 316; x++) assert(untouched.pix(296, ext + x) == 0x00ffffff);
		m.m_ram_b[0x1138] = 0x14;
		for (int x = 120; x <= 376; x++) untouched.pix(350, ext + x) = 0x00ffffff;
		m.pin_hud_tiles(untouched, 1);
		for (int x = 120; x <= 376; x++) assert(untouched.pix(350, ext + x) == 0x00ffffff);
		m.m_ram_b[0x1138] = 0x12;
		untouched.pix(100, ext + 20) = 0x000000ff;
		m.pin_hud_tiles(untouched, 1);
		assert(untouched.pix(100, 20) == 0x000000ff);
		assert(untouched.pix(100, ext + 20) == KEY);
		assert(m.hud_edge_pinning_active());
		m.m_ram_b[0x1138] = 0x10;
		untouched.pix(100, ext + 20) = 0x000000ff;
		m.pin_hud_tiles(untouched, 1);
		assert(untouched.pix(100, ext + 20) == 0x000000ff);
		assert(!m.hud_edge_pinning_active());

		m.m_ram_b[0x1138] = 0x14;
		m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
		model1::point_t left{ .x = -200 }, center{ .x = 0 }, right{ .x = 200 };
		for (model1::point_t *point : { &left, &center, &right }) m.m_view->project_point_direct(point);
		m.pin_hud_point(&left, m.hud_edge_offset(48, 100));
		m.pin_hud_point(&center, m.hud_edge_offset(230, 266));
		m.pin_hud_point(&right, m.hud_edge_offset(400, 448));
		assert(left.s.x == 48 && center.s.x == 248 + ext && right.s.x == 448 + 2 * ext);
		assert(m.hud_edge_offset(0, model1::SCREEN_W - 1) == 0);
		// A graphic crossing the old per-vertex threshold must receive one uniform translation.
		model1::point_t a{}, b{};
		a.fx = float(ext + 400);
		b.fx = float(ext + 350);
		const float offset = m.hud_edge_offset(350, 400);
		m.pin_hud_point(&a, offset);
		m.pin_hud_point(&b, offset);
		assert(a.fx - b.fx == 50 && offset == ext);
		m.set_aspect(48.0f / 9);
		const int center_ext = int(std::lround((model1::SCREEN_W * (16.0f / 9.0f) / (4.0f / 3.0f) -
			model1::SCREEN_W) / 2));
		assert(m.hud_edge_extent() == center_ext);
		assert(m.hud_edge_offset(48, 100) == -center_ext);
		assert(m.hud_edge_offset(400, 448) == center_ext);
		assert(m.hud_view_offset(149, 12) == center_ext);
		assert(m.hud_view_offset(-232, 134) == -center_ext);
		assert(m.hud_view_offset(405, 59, true) == center_ext);
		bitmap_rgb32 triple_display;
		triple_display.allocate(model1::SCREEN_W + 2 * m.m_ext, model1::SCREEN_H);
		triple_display.fill(KEY);
		triple_display.pix(100, m.m_ext + 20) = 0x000000ff;
		triple_display.pix(100, m.m_ext + 400) = 0x00ff0000;
		m.pin_hud_tiles(triple_display, 1);
		assert(triple_display.pix(100, m.m_ext - center_ext + 20) == 0x000000ff);
		assert(triple_display.pix(100, m.m_ext + center_ext + 400) == 0x00ff0000);
		assert(triple_display.pix(100, m.m_ext + 20) == KEY);
		assert(triple_display.pix(100, m.m_ext + 400) == KEY);
		m.m_ram_b[0x1138] = 0x10;
		model1::point_t unchanged{ .x = -200 };
		m.m_view->project_point_direct(&unchanged);
		const int old_x = unchanged.s.x;
		m.pin_hud_point(&unchanged, m.hud_edge_offset(48, 100));
		assert(unchanged.s.x == old_x);
		for (float aspect : { 16.0f / 10, 16.0f / 9, 21.0f / 9, 32.0f / 9 })
			for (int scale : { 1, 2 })
			for (uint8_t phase : { 0x12, 0x14, 0x15, 0x16, 0x19, 0x1a }) {
				m.set_aspect(aspect);
				m.set_render_scale(scale);
				m.m_ram_b[0x1138] = phase;
				assert(m.hud_edge_pinning_active());
				assert(m.hud_view_offset(149, 12) == m.m_ext);
				assert(m.hud_view_offset(-232, 134) == -m.m_ext);
				bitmap_rgb32 tiles;
				tiles.allocate(model1::SCREEN_W + 2 * m.m_ext, model1::SCREEN_H);
				tiles.fill(KEY);
				tiles.pix(24, m.m_ext + 20) = 0x000000ff;
				tiles.pix(24, m.m_ext + 248) = 0x0000ff00;
				tiles.pix(24, m.m_ext + 400) = 0x00ff0000;
				m.pin_hud_tiles(tiles, 1);
				assert(tiles.pix(24, 20) == 0x000000ff);
				assert(tiles.pix(24, m.m_ext + 20) == KEY);
				assert(tiles.pix(24, m.m_ext + 248) == 0x0000ff00);
				assert(tiles.pix(24, 2 * m.m_ext + 400) == 0x00ff0000);
				assert(tiles.pix(24, m.m_ext + 400) == KEY);
				m.m_view->set_viewport(248, 192, 0, 495, 0, 383);
				auto *points = m.m_pointdb.get();
				auto *quads = m.m_quaddb.get();
				for (int i = 0; i < 8; i++) {
					points[i] = {};
					points[i].x = float((i < 4 ? 300 : 0) + (i % 2) * (i < 4 ? 100 : 496) - 248);
					m.m_view->project_point_direct(&points[i]);
				}
				quads[0] = model1::quad_t(0, 0, points, points + 1, points + 2, points + 3);
				quads[1] = model1::quad_t(0, 0, points + 4, points + 5, points + 6, points + 7);
				m.m_pointpt = points + 8;
				m.m_quadpt = quads + 2;
				const float original_right = points[0].fx, original_curtain = points[4].fx;
				m.pin_hud_direct(points, quads);
				assert(points[0].fx == original_right + m.m_ext * scale);
				assert(points[1].fx - points[0].fx == 100 * scale);
				assert(points[4].fx == original_curtain);
				assert(points[5].fx - points[4].fx == 496 * scale);
			}
		for (uint8_t phase : { 0x10, 0x1b, 0x1c, 0x1e }) {
			m.m_ram_b[0x1138] = phase;
			assert(!m.hud_edge_pinning_active());
		}
		m.m_ram_b[0x1138] = 0x19;
		m.set_aspect(4.0f / 3);
		assert(!m.hud_edge_pinning_active());
		assert(m.hud_view_offset(149, 12) == 0);
	}

	static void native_motion(const char *dir)
	{
		model1 reference(load_regions(dir, game::id{ "vr" })), native(load_regions(dir, game::id{ "vr" }));
		rec::hints map;
		assert(map.read("assets/games/vr/vr_map.txt"));
		rec::attach(native.cpu(), "vr");
		assert(rec::build_native(native.program_rom(), map));
		native.run_cpu = [](int n) { rec::run(n); };
		for (auto *m : { &reference, &native }) {
			m->set_smooth(true);
			m->set_render_scale(2);
			m->set_aspect(16.0f / 9);
			m->reset();
		}
		int pictures = 0;
		for (int f = 1; f <= 1200; f++) {
			reference.run_frame();
			native.run_frame();
			for (int buffer = 0; buffer < 2; buffer++)
				assert(reference.m_list_owner[buffer] == native.m_list_owner[buffer]);
			if (f < 850 || f % 5) continue;
			for (double fraction : { .25, .75 }) {
				reference.render_smooth(double(reference.frame_number()) - fraction);
				native.render_smooth(double(native.frame_number()) - fraction);
				const size_t pixels = size_t(reference.frame_w()) * reference.frame_h();
				assert(std::equal(reference.frame().data(), reference.frame().data() + pixels, native.frame().data()));
				pictures++;
			}
		}
		assert(pictures > 100 && rec::fallback_count() == 0);
		printf("VR native palm motion: %d 2x widescreen pictures identical, zero fallback\n", pictures);
	}

	// GOAL at the end of a race flies in on screen, handed from the player's car record to the still
	// world: smoothed, it goes between its own two places (it used to be put where the camera's move
	// took the world, far off, flashing small between the game's pictures)
	static void goal_fly_in(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.reset();
		auto play = game::make_auto_play(game::id{ "vr" }, "qualifying", 12345, false);
		assert(play);
		size_t checked = 0, handoffs = 0, goal_hud_frames = 0;
		std::array<size_t, 3> finish_hud{};
		for (int f = 1; f <= 20100; f++) {
			const auto in = play->frame(f, m);
			for (size_t c = 0; c < in.analog.size(); c++)
				if (in.analog[c] >= 0) assert(m.set_analog_input(c, uint8_t(in.analog[c])));
			for (size_t c = 0; c < in.pressed.size(); c++)
				m.m_inputs[c] = uint8_t(~in.pressed[c]);
			m.run_frame();
			if (f < 19900) continue;
			const auto phase = m.work_ram()[0x1138];
			if (phase == 0x19 || phase == 0x1a) {
				if (phase == 0x1a) goal_hud_frames++;
				assert(m.hud_edge_pinning_active());
				bitmap_rgb32 original;
				original.allocate(model1::SCREEN_W + 2 * m.m_ext, model1::SCREEN_H);
				original.fill(model1::KEY);
				m.m_tiles.m_ox = m.m_ext;
				m.m_tiles.draw(original, original.cliprect(), 1, 0, 0);
				m.m_tiles.m_ox = 0;
				const auto &cached = m.cached_layer(1, 0).px;
				for (int y = 0; y < 32; y++)
					for (int x = 0; x < 100; x++) {
						const uint32_t value = original.pix(y, m.m_ext + x);
						if (value == model1::KEY) continue;
						assert(cached.pix(y, x) == value);
						finish_hud[0]++;
					}
				for (int y = 344; y < model1::SCREEN_H; y++)
					for (int x = 16; x < 136; x++) {
						const uint32_t value = original.pix(y, m.m_ext + x);
						if (value == model1::KEY) continue;
						assert(cached.pix(y, x) == value);
						finish_hud[1]++;
					}
				for (int y = 0; y < 112; y++)
					for (int x = 400; x < 480; x++) {
						const uint32_t value = original.pix(y, m.m_ext + x);
						if (value == model1::KEY) continue;
						assert(cached.pix(y, 2 * m.m_ext + x) == value);
						finish_hud[2]++;
					}
				m.pin_hud_tiles(original, 1);
				assert(std::equal(original.data(),
					original.data() + size_t(original.width()) * original.height(), cached.data()));
			}
			for (double fraction : { .25, .75 }) {
				m.render_smooth(double(m.frame_number()) - fraction);
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				auto goal = [](const auto &s) { return !s.polys.empty() && s.polys[0] == 0x101777; };
				auto older = std::find_if(a.slots.begin(), a.slots.end(), goal);
				if (older == a.slots.end() || m.m_blend_cut) continue;
				for (size_t i = 0; i < b.slots.size(); i++) {
					if (!goal(b.slots[i]) || !m.m_blend_ok[i]) continue;
					if (older->owner != b.slots[i].owner) handoffs++;
					const float eps = 1e-3f * std::max(std::fabs(b.slots[i].mat[11]), 1.0f);
					for (int k = 9; k < 12; k++) {
						const float lo = std::min(older->mat[k], b.slots[i].mat[k]), hi = std::max(older->mat[k], b.slots[i].mat[k]);
						if (m.m_blend[i][k] < lo - eps || m.m_blend[i][k] > hi + eps)
							fprintf(stderr, "VR GOAL off its way: frame %d, %d: %f not in %f..%f\n", b.frame, k, m.m_blend[i][k], lo, hi);
						assert(m.m_blend[i][k] >= lo - eps && m.m_blend[i][k] <= hi + eps);
					}
					checked++;
				}
			}
		}
		assert(checked > 100 && handoffs > 0 && goal_hud_frames > 100);
		for (size_t pixels : finish_hud) assert(pixels > 100);
		printf("VR finish HUD: %zu GOAL display frames retain position, speed and lap-time edge anchors\n",
			goal_hud_frames);
		printf("VR GOAL flying in: %zu smoothed pictures between the game's (%zu handoffs)\n", checked, handoffs);
	}

	// The attract pit scene hands the SEGA logo from one car record to another: smoothed, it stays
	// between its two places on screen (it used to move with the new record's car and jump back).
	static void logo_handoff(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		m.set_smooth(true);
		m.set_aspect(21.0f / 9);
		m.reset();
		size_t checked = 0, handoffs = 0, notice_pixels = 0;
		for (int f = 1; f <= 2800; f++) {
			m.run_frame();
			if (f < 2600) continue;
			for (double fraction : { .25, .75 }) {
				m.render_smooth(double(m.frame_number()) - fraction);
				assert(m.work_ram()[0x1138] == 0x07 && m.hud_edge_pinning_active());
				if (f == 2700 && fraction == .25) {
					bitmap_rgb32 original;
					original.allocate(model1::SCREEN_W, model1::SCREEN_H);
					original.fill(model1::KEY);
					m.m_tiles.draw(original, original.cliprect(), 1, 0, 0);
					const auto &pinned = m.cached_layer(1, 0).px;
					for (int y = 344; y < model1::SCREEN_H; y++)
						for (int x = 0; x < model1::SCREEN_W; x++) {
							const uint32_t value = original.pix(y, x);
							if (value == model1::KEY || (x >= 160 && x < 360)) continue;
							const int target = x < 160 ? x : x + 2 * m.m_ext;
							assert(pinned.pix(y, target) == value);
							notice_pixels++;
						}
				}
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				for (size_t i = 0; i < b.slots.size(); i++) {
					if (b.slots[i].polys.empty() || b.slots[i].polys[0] != 0x1031c7 || !m.m_blend_ok[i]) continue;
					auto older = std::find_if(a.slots.begin(), a.slots.end(), [](const auto &s) { return !s.polys.empty() && s.polys[0] == 0x1031c7; });
					if (older == a.slots.end()) continue;
					if (older->owner != b.slots[i].owner) handoffs++;
					const float eps = 1e-3f * std::max(std::fabs(b.slots[i].mat[11]), 1.0f);
					for (int k = 9; k < 12; k++) {
						const float lo = std::min(older->mat[k], b.slots[i].mat[k]), hi = std::max(older->mat[k], b.slots[i].mat[k]);
						if (m.m_blend[i][k] < lo - eps || m.m_blend[i][k] > hi + eps)
							fprintf(stderr, "VR SEGA logo off its way: frame %d, %d: %f not in %f..%f\n", b.frame, k, m.m_blend[i][k], lo, hi);
						assert(m.m_blend[i][k] >= lo - eps && m.m_blend[i][k] <= hi + eps);
					}
					checked++;
				}
			}
		}
		assert(checked > 100 && handoffs > 0 && notice_pixels > 100);
		printf("VR SEGA logo handed between records: %zu smoothed pictures in place (%zu handoffs)\n", checked, handoffs);
	}

	static void logo(const char *dir, bool smooth, bool extended, int scale = 1, float aspect = 4.0f / 3)
	{
		model1 m(load_regions(dir, game::id{ "vr" }));
		game::vr::set_extended_draw_distance(m, extended);
		m.set_render_scale(scale);
		m.set_aspect(aspect);
		m.set_smooth(smooth);
		m.reset();
		const auto *video = m.m_video;
		auto original_video = *video;
		original_video.foreground_objects.clear();
		size_t tested = 0, logo_pixels = 0, originally_hidden = 0;
		for (int f = 1; f <= 3600; f++) {
			m.run_frame();
			if (f < 1700 || (f > 1900 && f < 3350) || f % 5) continue;
			if (smooth) m.render_smooth(double(m.frame_number()) - 0.5);
			const size_t n = size_t(m.frame_w()) * m.frame_h();
			const std::vector<uint32_t> full(m.frame().data(), m.frame().data() + n);
			m.m_video = &original_video;
			m.redraw();
			const std::vector<uint32_t> baseline(m.frame().data(), m.frame().data() + n);
			m.m_video = video;
			auto original = m.m_gameplay.object;
			m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t poly, uint32_t, const float *) {
				game::object_effects effect;
				effect.hidden = poly != 0x1031c7;
				return effect;
			};
			m.redraw();
			const std::vector<uint32_t> isolated(m.frame().data(), m.frame().data() + n);
			m.m_gameplay.object = [](uint32_t, uint32_t, uint32_t, uint32_t, const float *) {
				game::object_effects effect;
				effect.hidden = true;
				return effect;
			};
			m.redraw();
			size_t pixels = 0, hidden = 0;
			for (size_t i = 0; i < n; i++) {
				if (isolated[i] == m.frame().data()[i]) {
					assert(full[i] == baseline[i]);
					continue;
				}
				pixels++;
				if (baseline[i] != isolated[i]) originally_hidden++;
				if (full[i] != isolated[i]) {
					if (!hidden)
						fprintf(stderr, "First hidden logo pixel: %zu,%zu (%06x instead of %06x)\n",
							i % m.frame_w(), i / m.frame_w(), full[i], isolated[i]);
					hidden++;
				}
			}
			m.m_gameplay.object = std::move(original);
			m.redraw();
			if (hidden)
				fprintf(stderr, "VR SEGA logo: frame %d (%s, %s): %zu/%zu pixels hidden\n",
					f, smooth ? "smooth" : "arcade motion", extended ? "extended distance" : "arcade distance", hidden, pixels);
			assert(hidden == 0);
			tested++;
			logo_pixels += pixels;
		}
		assert(tested > 80 && logo_pixels > 10000);
		assert(originally_hidden > 100);
		printf("VR SEGA logo (%s, %s, %dx, %.3f): %zu views, %zu foreground pixels preserved (%zu previously hidden), other pixels unchanged\n",
			smooth ? "smooth" : "arcade motion", extended ? "extended distance" : "arcade distance",
			scale, aspect, tested, logo_pixels, originally_hidden);
	}
	// SWA's free-play attract run: a TIE overtakes the X-wing on the Death Star surface, closing on
	// the camera (TIME 147, game frames 54188-54191). Its parts were moved with the camera as
	// scenery, from a place nearer the camera than either list had it: each list's pictures started
	// too big and shrank, a trail of copies. Its wings, a finer model as it nears, have no older copy.
	static void swa_passing_tie(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(64.0f / 27);
		m.set_edge_aa(false);
		for (int i = 0; i < 60 && game::swa::coin_setting(m) < 0; i++) m.run_frame();
		const int64_t coin = game::swa::coin_setting(m);
		assert(coin >= 0);
		game::swa::set_coin_setting(m, game::swa::with_coin_entry(coin, game::swa::COIN_SETTING_FREE_PLAY));
		m.reset();
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < FROM - 8) m.run_frame();
		m.set_drawing(true);
		std::vector<size_t> blue;
		while (m.frame_number() < 54191) {
			m.run_frame();
			const int f = int(m.frame_number());
			if (f < FROM) continue;
			for (int q = 0; q < 4; q++) {
				m.render_smooth(f - 1 + q / 4.0);
				size_t n = 0;
				const uint32_t *px = m.frame().data();
				for (int y = m.frame_h() / 6; y < m.frame_h(); y++)
					for (int x = 0; x < m.frame_w(); x++) {
						const uint32_t c = px[size_t(y) * m.frame_w() + x];
						n += (c & 255) > 120 && (c >> 16 & 255) < 60 && (c >> 8 & 255) < 60;
					}
				blue.push_back(n);
			}
		}
		// the TIE's wings (blue) fill more of the screen in each picture, never shrinking or leaping
		std::string seq;
		for (size_t n : blue) seq += " " + std::to_string(n);
		printf("SWA passing TIE, wing pixels by picture:%s\n", seq.c_str());
		assert(blue.size() == size_t(54191 - FROM + 1) * 4);
		assert(blue.back() > 10 * blue.front());
		for (size_t i = 1; i < blue.size(); i++) {
			assert(blue[i] * 50 >= blue[i - 1] * 49);
			assert(blue[i] * 3 <= blue[i - 1] * 4 + 3000);
		}
	}
	static constexpr uint64_t FROM = 54188;
	// The same run at TIME 151 (game frames 53947-53949), drawn as at 60 frames a second: one
	// picture a frame, a quarter and three quarters into each pair of lists. A dark polygon lies
	// under the surface, hidden by its cells. The pair's camera move was fitted to cells still
	// paired with other copies of their model, and none followed it, and a cell was paired with
	// another copy a cell along as a ship. The first picture of the pair swept the cells off it:
	// a dark slab at the top of the surface for one picture, as the arcade never shows.
	static void swa_surface_slab(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(64.0f / 27);
		m.set_edge_aa(false);
		for (int i = 0; i < 60 && game::swa::coin_setting(m) < 0; i++) m.run_frame();
		const int64_t coin = game::swa::coin_setting(m);
		assert(coin >= 0);
		game::swa::set_coin_setting(m, game::swa::with_coin_entry(coin, game::swa::COIN_SETTING_FREE_PLAY));
		m.reset();
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 53940) m.run_frame();
		m.set_drawing(true);
		std::string seq;
		size_t worst = 0;
		while (m.frame_number() < 53956) {
			m.run_frame();
			const int f = int(m.frame_number());
			m.render_smooth(f - 0.5);
			if (f < 53946) continue;
			// the slab's grey, over the surface at the top of the screen, left of the trench
			size_t n = 0;
			const uint32_t *px = m.frame().data();
			const int w = m.frame_w(), h = m.frame_h();
			for (int y = h * 10 / 100; y < h * 16 / 100; y++)
				for (int x = w * 28 / 100; x < w * 38 / 100; x++) {
					const uint32_t c = px[size_t(y) * w + x];
					const int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
					n += r >= 35 && r <= 65 && g >= 35 && g <= 65 && b >= 35 && b <= 65;
				}
			seq += " " + std::to_string(n);
			worst = std::max(worst, n);
		}
		printf("SWA surface at TIME 151, slab pixels by picture:%s\n", seq.c_str());
		assert(worst < 50);
	}

	// At TIME 150 cells of the trench's rim were paired as ships with another copy most of their
	// depth away, beyond the ships' far guard, so they were jumped: drawn a picture unblended.
	static void swa_trench_jump(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(64.0f / 27);
		m.set_edge_aa(false);
		for (int i = 0; i < 60 && game::swa::coin_setting(m) < 0; i++) m.run_frame();
		const int64_t coin = game::swa::coin_setting(m);
		assert(coin >= 0);
		game::swa::set_coin_setting(m, game::swa::with_coin_entry(coin, game::swa::COIN_SETTING_FREE_PLAY));
		m.reset();
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 54020) m.run_frame();
		m.set_drawing(true);
		std::string seq;
		int total = 0;
		while (m.frame_number() < 54053) {
			m.run_frame();
			const int f = int(m.frame_number());
			m.render_smooth(f - 0.5);
			if (f < 54030) continue;
			seq += " " + std::to_string(m.m_smooth_stats[1]);
			total += m.m_smooth_stats[1];
		}
		printf("SWA trench at TIME 150, jumped slots by picture:%s\n", seq.c_str());
		assert(total == 0);
	}
	// The attract's run over the Death Star in the cockpit (TIME 124): as the camera crossed into the
	// next cell, the surface's list in another order, the camera's move was lost, dozens of its cells
	// drawn unblended for a picture, the surface shaking. Each picture's unblended cells counted.
	static void swa_cockpit_surface(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(64.0f / 27);
		m.set_edge_aa(false);
		for (int i = 0; i < 60 && game::swa::coin_setting(m) < 0; i++) m.run_frame();
		const int64_t coin = game::swa::coin_setting(m);
		assert(coin >= 0);
		game::swa::set_coin_setting(m, game::swa::with_coin_entry(coin, game::swa::COIN_SETTING_FREE_PLAY));
		m.reset();
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 28280) m.run_frame();
		m.set_drawing(true);
		int worst = 0, worst_frame = 0;
		while (m.frame_number() < 28420) {
			m.run_frame();
			const int f = int(m.frame_number());
			m.render_smooth(f - 0.5);
			if (f < 28290 || m.m_replay_older) continue;   // (the camera's move not known yet; a cut)
			const auto &slots = m.m_logic[1].slots;
			int n = 0;
			for (size_t i = 0; i < slots.size() && i < m.m_blend_ok.size(); i++)
				n += !slots[i].polys.empty() && slots[i].polys[0] >= 0x1020000 && slots[i].polys[0] < 0x1050000 && !m.m_blend_ok[i];
			if (n > worst) worst = n, worst_frame = f;
		}
		printf("SWA cockpit over the Death Star (TIME 124): at most %d surface cells unblended a picture (frame %d)\n", worst, worst_frame);
		assert(worst == 0);
	}
	// In the trench (attract, TIME 159) the walls' places lie nearly in a plane, and the camera's
	// fitted turn came out as their mirror image: blended by it, the walls were turned inside out,
	// culled, and the trench went black for a picture, several times a run.
	static void swa_trench_mirror(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 53470) m.run_frame();
		m.set_drawing(true);
		double worst = 0;
		int worst_frame = 0;
		while (m.frame_number() < 53540) {
			m.run_frame();
			const int f = int(m.frame_number());
			m.render_smooth(f - 0.5);
			if (f < 53480) continue;
			const uint32_t *px = m.frame().data();
			const int w = m.frame_w(), h = m.frame_h();
			size_t n = 0;
			for (int y = h / 8; y < h; y++)
				for (int x = 0; x < w; x++) {
					const uint32_t c = px[size_t(y) * w + x];
					n += (c >> 16 & 255) + (c >> 8 & 255) + (c & 255) < 20;
				}
			const double black = double(n) / (size_t(w) * (h - h / 8));
			if (black > worst) worst = black, worst_frame = f;
		}
		printf("SWA trench at TIME 159: at most %.0f%% of the picture black (frame %d)\n", worst * 100, worst_frame);
		assert(worst < 0.3);
	}

	// The third-person asteroid run (attract, free play, TIME 158): the Full fleet's and asteroids'
	// copies hang on the stars' matrix, its own place passing the camera's plane. Taken for a fast
	// move, or paired by the camera's move (no copies), the copies weren't blended: the star
	// cruisers stepped every other picture. Each picture's copies on the stars' matrix are blended.
	static void swa_fleet_carrier(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		for (int i = 0; i < 60 && game::swa::coin_setting(m) < 0; i++) m.run_frame();
		const int64_t coin = game::swa::coin_setting(m);
		assert(coin >= 0);
		game::swa::set_coin_setting(m, game::swa::with_coin_entry(coin, game::swa::COIN_SETTING_FREE_PLAY));
		m.reset();
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 34262) m.run_frame();
		m.set_drawing(true);
		int unblended = 0, pictures = 0;
		std::string at;
		while (m.frame_number() < 34300) {
			m.run_frame();
			const int f = int(m.frame_number());
			m.render_smooth(f - 0.5);
			if (f < 34270 || m.m_replay_older) continue;
			const auto &slots = m.m_logic[1].slots;
			size_t c = 0;
			for (size_t i = 0; i < slots.size(); i++) if (slots[i].extra.size() > slots[c].extra.size()) c = i;
			assert(slots[c].extra.size() > 100);
			pictures++;
			if (c >= m.m_blend_ok.size() || !m.m_blend_ok[c] || !m.m_extra_from[c]) unblended++, at += " " + std::to_string(f);
		}
		printf("SWA asteroid run (TIME 158): fleet copies unblended in %d of %d pictures%s\n", unblended, pictures, at.c_str());
		assert(pictures > 10 && unblended == 0);
	}

	// The same run's start (TIME 178 to 172), the top of the screen. The destroyer manager
	// reordered its copies' sources between lists: a star cruiser's copy, paired by its key with
	// another cruiser 44000 units off, swept across the top. And the camera flew through a big
	// asteroid, its faces behind the eye in one list, in front in the next: blended, they came out
	// just by the eye, a brown face over the top half for a picture. Each copy is paired with a
	// cruiser near it; the picture between the asteroid's lists has no more of it than the lists.
	static void swa_asteroid_top_edge(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		for (int i = 0; i < 60 && game::swa::coin_setting(m) < 0; i++) m.run_frame();
		const int64_t coin = game::swa::coin_setting(m);
		assert(coin >= 0);
		game::swa::set_coin_setting(m, game::swa::with_coin_entry(coin, game::swa::COIN_SETTING_FREE_PLAY));
		m.reset();
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 33460) m.run_frame();
		m.set_drawing(true);
		float farthest = 0;
		int pictures = 0, mispaired = 0;
		while (m.frame_number() < 33500) {
			m.run_frame();
			m.render_smooth(m.frame_number() - 0.5);
			if (m.m_replay_older) continue;
			const auto &slots = m.m_logic[1].slots;
			size_t c = 0;
			for (size_t i = 0; i < slots.size(); i++) if (slots[i].extra.size() > slots[c].extra.size()) c = i;
			if (c >= m.m_blend_ok.size() || !m.m_blend_ok[c] || !m.m_extra_from[c]) continue;
			pictures++;
			const auto &to = slots[c].extra, &from = *m.m_extra_from[c];
			const auto &pairs = m.m_extra_pair[c];
			for (size_t k = 0; k < to.size() && k < pairs.size(); k++) {
				if (pairs[k] < 0) continue;
				const auto &tb = *to[k].transform, &ta = *from[pairs[k]].transform;
				const float d = std::hypot(tb[9] - ta[9], tb[10] - ta[10], tb[11] - ta[11]);
				float nearest = d;
				for (const auto &e : from)
					if (e.transform && e.polygon == to[k].polygon)
						nearest = std::min(nearest, std::hypot(tb[9] - (*e.transform)[9], tb[10] - (*e.transform)[10], tb[11] - (*e.transform)[11]));
				if (d > 4 * nearest + 100) mispaired++, farthest = std::max(farthest, d);
			}
		}
		printf("SWA asteroid run (TIME 178): %d copies paired past a nearer copy of their model (up to %.0f units) over %d pictures\n", mispaired, farthest, pictures);
		m.set_drawing(false);
		while (m.frame_number() < 33836) m.run_frame();
		m.set_drawing(true);
		int brown = 0;
		while (m.frame_number() < 33843) {
			m.run_frame();
			m.render_smooth(m.frame_number() - 0.75);
			m.render_smooth(m.frame_number() - 0.25);
		}
		m.render_smooth(33842.25);
		const int w = m.frame_w(), h = m.frame_h();
		for (int y = 0; y < h / 3; y++)
			for (int x = 0; x < w; x++) {
				const uint32_t p = m.frame().data()[size_t(y) * w + x];
				const int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
				brown += r > 70 && r < 200 && r * 10 > g * 13 && g > b;
			}
		printf("SWA asteroid run (TIME 172): asteroid over the top third %d pixels (lists up to ~38000)\n", brown);
		assert(pictures > 10 && mispaired == 0 && brown < 45000);
	}


	static void swa_globe_camera()
	{
		model1::regions regions;
		regions.title = game::id{ "swa" };
		model1 m(std::move(regions));
		model1::logic_frame a, b, c;
		a.frame = 10, b.frame = 12, c.frame = 14;
		for (uint32_t poly : { 0x108126bu, 0x1082ac8u, 0x1083ebbu }) {
			model1::slot s;
			s.polys = { poly };
			s.mat[10] = -16000, s.mat[11] = 280000;
			a.slots.push_back(s);
			s.mat[11] -= 160;
			b.slots.push_back(s);
		}
		m.blend_slots(a, b, 0.5);
		assert(!m.m_blend_cut);
		for (int i = 0; i < 3; i++) {
			assert(m.m_blend_ok[i]);
			assert(std::fabs(m.m_blend[i][11] - 279920) < 0.1f);
		}
		c.slots = b.slots;
		for (auto &s : c.slots)
			for (int col = 0; col < 4; col++) {
				const float x = s.mat[3 * col], z = s.mat[3 * col + 2];
				s.mat[3 * col] = z;
				s.mat[3 * col + 2] = -x;
			}
		m.blend_slots(b, c, 0.5);
		assert(m.m_camera_cut && m.m_blend_cut);
		for (bool ok : m.m_blend_ok) assert(!ok);
		printf("SWA globe camera: coincident stationary parts determine motion; a genuine 90-degree cut stays unblended\n");
	}

	// The stationary globe's three parts share one origin. Fitting the moving ships invented cuts
	// around TIME 170; refitting their places also moved the globe's older origin thousands of units.
	static void swa_globe_motion(const char *dir, float aspect, bool lod = false)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		m.set_edge_aa(false);
		game::swa::set_lod(m, lod);
		game::swa::set_full_draw_distance(m, true);
		std::set<uint32_t> globe;
		for (uint32_t at = 0x23b682; at <= 0x23b696; at += 4) globe.insert(m.read32(at) & 0xffffff);
		int pictures = 0, cuts = 0, wrong = 0;
		float worst = 0;
		while (m.frame_number() < 53100) {
			const int next = int(m.frame_number()) + 1;
			m.set_drawing((next >= 25098 && next <= 25900) || next >= 52498);
			m.run_frame();
			const int f = int(m.frame_number());
			if (!((f >= 25100 && f <= 25900) || f >= 52500)) continue;
			for (double phase : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + phase);
				const auto &a = m.m_logic[0], &b = m.m_logic[1];
				for (size_t i = 0; i < b.slots.size(); i++) {
					const auto &sl = b.slots[i];
					if (sl.polys.empty() || !globe.count(sl.polys[0] & 0xffffff)) continue;
					pictures++;
					cuts += m.m_blend_cut;
					const auto older = std::find_if(a.slots.begin(), a.slots.end(), [&](const model1::slot &s) {
						return !s.polys.empty() && globe.count(s.polys[0] & 0xffffff);
					});
					if (older == a.slots.end() || i >= m.m_blend_ok.size() || !m.m_blend_ok[i]) { wrong++; continue; }
					for (int k = 0; k < 12; k++) worst = std::max(worst, std::fabs(m.m_blend_from[i][k] - older->mat[k]));
				}
			}
		}
		printf("SWA globe approach (aspect %.3f, LOD %s): %d part-pictures, %d false cuts, %d unblended, older matrix error %.3f\n",
			aspect, lod ? "on" : "off", pictures, cuts, wrong, worst);
		assert(pictures > 4000 && cuts == 0 && wrong == 0 && worst < 0.5f);
	}

	// The Death Star demo (TIME 175), 16:9: an X-wing passing 300 units to the left of the camera,
	// seen only at the wide screen's edge, its z 0 to 200. Its move each list, 5% of its distance,
	// was over 60% of its z: taken for a jump, it stood still a list and leapt, over and over (and
	// so did the ships and cells at both edges, 780 of the run's 1120 jumps). Each picture blends it.
	static void swa_side_ship(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 52505) m.run_frame();
		m.set_drawing(true);
		int pictures = 0, unblended = 0;
		std::string at;
		while (m.frame_number() < 52530) {
			m.run_frame();
			const int f = int(m.frame_number());
			for (double k : { 0.25, 0.75 }) {
				m.render_smooth(f - 1 + k);
				if (f < 52512) continue;
				const auto &slots = m.m_logic[1].slots;
				for (size_t i = 0; i < slots.size(); i++) {
					if (slots[i].polys.empty() || slots[i].polys[0] != 0x108764c || slots[i].mat[9] > -200) continue;
					pictures++;
					if (i >= m.m_blend_ok.size() || !m.m_blend_ok[i]) unblended++, at += " " + std::to_string(f);
				}
			}
		}
		printf("SWA Death Star demo (TIME 175), an X-wing at the screen's left edge: unblended in %d of %d pictures%s\n", unblended, pictures, at.c_str());
		assert(pictures > 20 && unblended == 0);
	}

	// each list's surface cells within `slope_x`, `slope_y` of the view (Full, LOD off), by the
	// list's frame, over the frame ranges given
	using swa_cell = std::tuple<uint32_t, int, int, int>;
	static std::map<int, std::set<swa_cell>> swa_cells_in_view(const char *dir, float aspect,
		std::initializer_list<std::pair<int, int>> ranges, float slope_x, float slope_y)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(aspect);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		std::map<int, std::set<swa_cell>> lists;
		for (auto [from, to] : ranges) {
			m.set_drawing(false);
			while (m.frame_number() < uint64_t(from)) m.run_frame();
			m.set_drawing(true);
			while (m.frame_number() < uint64_t(to)) {
				m.run_frame();
				m.render_smooth(m.frame_number() - 0.5);
				auto &out = lists[m.m_logic[1].frame];
				const auto add = [&](uint32_t polygon, const float *at) {
					if (!m.m_video->still_model(polygon) || at[2] < 100 || std::fabs(at[0]) > slope_x * at[2] || std::fabs(at[1]) > slope_y * at[2]) return;
					out.emplace(polygon, int(std::lround(at[0] / 4)), int(std::lround(at[1] / 4)), int(std::lround(at[2] / 4)));
				};
				for (const auto &s : m.m_logic[1].slots) {
					for (uint32_t p : s.polys) add(p, &s.mat[9]);
					for (const auto &e : s.extra) {
						if (!e.transform) continue;
						const auto &t = *e.transform;
						float at[3];
						for (int r = 0; r < 3; r++) at[r] = s.mat[9 + r] + s.mat[r] * t[9] + s.mat[3 + r] * t[10] + s.mat[6 + r] * t[11];
						add(e.polygon, at);
					}
				}
			}
		}
		return lists;
	}

	// The Death Star demo's low flight (TIME 145-140), draw distance Full: 16:9 left out far cells
	// 4:3 draws, in the middle of the picture. The far layer's side cells past the last band the game
	// draws a cell in were never attached, and the far ring started past the farthest of the merged
	// headings' lists, so cells nearer than it that no list has were drawn by none: holes in the
	// distance that came and went as the heading turned. Every surface cell 4:3 draws in view is
	// drawn at 16:9 too.
	static void swa_wide_far_cells(const char *dir)
	{
		const std::initializer_list<std::pair<int, int>> ranges = { { 53798, 53806 }, { 54290, 54298 }, { 54322, 54328 } };
		const auto narrow = swa_cells_in_view(dir, 4.0f / 3, ranges, 1.2f, 1), wide = swa_cells_in_view(dir, 16.0f / 9, ranges, 1.2f, 1);
		int lists = 0, cells = 0, missing = 0;
		std::string at;
		for (const auto &[frame, in43] : narrow) {
			const auto w = wide.find(frame);
			if (w == wide.end()) continue;
			lists++;
			cells += int(in43.size());
			int here = 0;
			for (const auto &c : in43) here += !w->second.count(c);
			if (here) at += " " + std::to_string(frame) + ":" + std::to_string(here);
			missing += here;
		}
		printf("SWA Death Star demo (TIME 145-140), Full distance: %d of 4:3's %d surface cells in view missing at 16:9 over %d lists%s\n",
			missing, cells, lists, at.c_str());
		assert(lists > 5 && cells > 1000 && missing == 0);
	}

	// The Death Star demo's low flight (TIME 136-133), 4:3, draw distance Full: the far ring past one
	// heading's list spans only that list's spread, so the horizon's corners at the picture's left and
	// right were empty, the gaps jumping as the camera turned the heading a step (3,148 of 19,432 cells
	// 16:9 draws within 4:3's view weren't drawn at 4:3). Full takes the neighbouring headings' cells,
	// as 16:9 does: all but one hidden cell over two lists are drawn at 4:3 too.
	static void swa_horizon_corners(const char *dir)
	{
		const std::initializer_list<std::pair<int, int>> ranges = { { 54862, 54872 }, { 54928, 54938 }, { 54966, 54976 } };
		const auto narrow = swa_cells_in_view(dir, 4.0f / 3, ranges, 1.2f, 0.93f), wide = swa_cells_in_view(dir, 16.0f / 9, ranges, 1.2f, 0.93f);
		int lists = 0, cells = 0, missing = 0;
		std::string at;
		for (const auto &[frame, in169] : wide) {
			const auto n = narrow.find(frame);
			if (n == narrow.end()) continue;
			lists++;
			cells += int(in169.size());
			int here = 0;
			for (const auto &c : in169) here += !n->second.count(c);
			if (here) at += " " + std::to_string(frame) + ":" + std::to_string(here);
			missing += here;
		}
		printf("SWA Death Star demo (TIME 136-133), Full distance: %d of 16:9's %d surface cells within 4:3's view missing at 4:3 over %d lists%s\n",
			missing, cells, lists, at.c_str());
		assert(lists > 5 && cells > 1000 && missing < 50);
	}

	// The Death Star demo (TIME 123), 16:9: the far ground under the left of the picture, one face
	// 270,000 units across, turns with the view, and a corner far off to the side crossed the eye's
	// plane between two lists: taken for a face passing through the eye (the asteroid's), it was left
	// out, and the backdrop showed black through a quarter of the picture for four pictures. The
	// lists draw it grey there.
	static void swa_far_ground(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 55618) m.run_frame();
		m.set_drawing(true);
		int pictures = 0, black = 0;
		while (m.frame_number() < 55622) {
			m.run_frame();
			for (double k : { 0.25, 0.75 }) {
				m.render_smooth(double(m.frame_number()) - 1 + k);
				pictures++;
				const int w = m.frame_w(), h = m.frame_h();
				for (int y = h / 3; y < h * 2 / 3; y++)
					for (int x = 0; x < w / 6; x++) black += (m.frame().data()[size_t(y) * w + x] & 0xffffff) == 0;
			}
		}
		printf("SWA Death Star demo (TIME 123), 16:9: %d black pixels under the left of the picture over %d pictures\n", black, pictures);
		assert(pictures == 8 && black < 500);
	}

	// The attract's trench run in the cockpit (TIME 160): the game draws ten rows of the trench from
	// a row behind, about 14,000 units ahead, black beyond. Full must leave the descent unchanged,
	// then add rows only once the view reaches its level-flight depth.
	static void swa_trench_distance(const char *dir)
	{
		auto black_middle = [&](bool full) {
			model1 m(load_regions(dir, game::id{ "swa" }));
			m.reset();
			m.set_drawing(false);
			m.set_aspect(16.0f / 9);
			m.set_edge_aa(false);
			game::swa::set_full_draw_distance(m, full);
			while (m.frame_number() < 25999) m.run_frame();
			const auto state = std::static_pointer_cast<game::swa::gameplay_state>(m.game_state());
			const uint64_t start = state->trench_cells;
			while (m.frame_number() < 26099) m.run_frame();
			m.set_drawing(true);
			m.run_frame();
			const int w = m.frame_w(), h = m.frame_h();
			int black = 0;
			for (int y = h * 42 / 100; y < h * 46 / 100; y++)
				for (int x = w * 51 / 100; x < w * 535 / 1000; x++) black += (m.frame().data()[size_t(y) * w + x] & 0xffffff) == 0;
			const uint64_t before = state->trench_cells;
			int descending = 0, level = 0;
			const auto hook = m.m_gameplay.matrix_objects;
			m.m_gameplay.matrix_objects = [&](uint32_t &word) {
				auto objects = hook(word);
				if (m.cpu().pc() != 0xd5525 || m.cpu().reg(3) != 1 || m.cpu().reg(4) != 1) return objects;
				const float height = std::bit_cast<float>(m.read32(m.cpu().reg(25) + 0x7424));
				if (height > -511) {
					descending++;
					assert(objects.empty());
				} else {
					level++;
					assert(objects.empty() != full);
				}
				return objects;
			};
			m.set_drawing(false);
			while (m.frame_number() < 26300) m.run_frame();
			assert(descending > 50 && level > 20);
			assert((state->trench_cells > before) == full);
			return std::pair{ black, before - start };
		};
		const auto [arcade, arcade_cells] = black_middle(false);
		const auto [full, full_cells] = black_middle(true);
		printf("SWA trench entry: %d black pixels with Arcade, %d with Full (%llu early cells); extended rows start at level-flight depth\n",
			arcade, full, (unsigned long long)full_cells);
		assert(arcade_cells == 0 && full_cells == 0 && arcade > 100 && full == arcade);
	}

	// The Death Star demo (TIME 150), 16:9: the surface blocks have steps with no face between the
	// two tops, in a block and between neighbouring ones, which the lists' eyes only see side-on.
	// The blended eyes, a little to one side, looked into them at the screen's left edge: big black
	// wedges for a single picture. Pixels black in one picture but in neither neighbour at the left
	// edge, where the wedges were.
	static void swa_open_steps(const char *dir)
	{
		model1 m(load_regions(dir, game::id{ "swa" }));
		m.reset();
		m.set_drawing(false);
		m.set_smooth(true);
		m.set_aspect(16.0f / 9);
		m.set_edge_aa(false);
		game::swa::set_lod(m, false);
		game::swa::set_full_draw_distance(m, true);
		while (m.frame_number() < 53558) m.run_frame();
		m.set_drawing(true);
		std::vector<std::vector<uint8_t>> black;
		std::vector<double> times;
		int pictures = 0, flashes = 0;
		std::string at;
		while (m.frame_number() < 53622) {
			m.run_frame();
			for (double k : { 0.25, 0.75 }) {
				const double t = double(m.frame_number()) - 1 + k;
				m.render_smooth(t);
				const int w = m.frame_w(), h = m.frame_h(), strip = w / 8;
				std::vector<uint8_t> b(size_t(strip) * h);
				for (int y = 0; y < h; y++)
					for (int x = 0; x < strip; x++) b[size_t(y) * strip + x] = (m.frame().data()[size_t(y) * w + x] & 0xffffff) == 0;
				black.push_back(std::move(b));
				times.push_back(t);
				if (black.size() < 3) continue;
				pictures++;
				int here = 0;
				for (size_t i = 0; i < black[1].size(); i++) here += black[1][i] && !black[0][i] && !black[2][i];
				if (here > 200) at += " " + std::to_string(times[1]).substr(0, 8) + ":" + std::to_string(here);
				flashes += here;
				black.erase(black.begin());
				times.erase(times.begin());
			}
		}
		printf("SWA Death Star demo (TIME 150), 16:9: %d one-picture black pixels at the left edge over %d pictures%s\n", flashes, pictures, at.c_str());
		assert(pictures > 100 && flashes < 1000);
	}


};

int main(int argc, char **argv)
{
	if (argc > 1 && std::string(argv[1]) == "--wingwar-attract-menu") {
		model1_video_test::wingwar_attract_menu_tiles();
		if (argc > 2) model1_video_test::wingwar_attract_menu_rom(argv[2]);
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--ranking-caption-rom") {
		model1_video_test::ranking_caption_rom(argv[2]);
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--viewing-caption-rom") {
		model1_video_test::viewing_caption_rom(argv[2]);
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--linked-caption-rom") {
		model1_video_test::linked_caption_rom(argv[2]);
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--2d-layer-visibility") {
		model1_video_test::game_2d_layer_visibility();
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--raytrace-podium-rom") {
		model1_video_test::raytrace_podium_rom(argv[2]);
		puts("Ray-tracing podium ROM tests passed");
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--vr-map-priority") {
		model1_video_test::vr_map_priority(argv[1]);
		return 0;
	}
	if (argc == 2 && std::string(argv[1]) == "--triple-display-overlay") {
		model1_video_test::triple_display_overlay_layout();
		model1_video_test::replay_overlay_layout();
		puts("Triple display: replay and Live Monitor overlay offsets passed");
		return 0;
	}
	if (argc == 3 && std::string(argv[2]) == "--hud-transition") {
		for (const char *scenario : {"", "intermediate"})
			model1_video_test::race_grid_hud_transition(argv[1], scenario);
		puts("VR pre-race HUD: uninterrupted edge offsets through countdown/start/racing; unchanged RAM");
		return 0;
	}
	if (argc == 2 && std::string(argv[1]) == "--replay-scenes") {
		model1_video_test::replay_gpu_parts();
		model1_video_test::replay_overlay_layout();
		model1_video_test::replay_camera_world_rotation();
		model1_video_test::replay_scene_caches();
		model1_video_test::replay_scenes();
		puts("Replay scenes: immutable geometry, textures, tiles, palettes and lights; shared storage and independent render settings passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--spark-lighting-rom") {
		for (bool backfire : {false, true}) model1_video_test::spark_lighting_rom(argv[1], backfire);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--palm-copy-lighting-rom") {
		for (bool smooth : {false, true}) model1_video_test::palm_copy_lighting(argv[1], smooth);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--arrow-copy-lighting-rom") {
		for (bool smooth : {false, true}) model1_video_test::arrow_copy_lighting(argv[1], smooth);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--banner-copy-lighting-rom") {
		for (bool smooth : {false, true}) model1_video_test::banner_copy_lighting(argv[1], smooth);
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--object-part-order") {
		model1_video_test::object_part_order();
		puts("Object-part occlusion ordering tests passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--cow-motion") {
		model1_video_test::cow_motion(argv[1], false);
		model1_video_test::cow_motion(argv[1], true);
		return 0;
	}
	if (argc > 2 && (std::string(argv[2]) == "--barrier-distance" || std::string(argv[2]) == "--cow-distance" ||
		std::string(argv[2]) == "--palm-distance")) {
		model1_video_test::trackside_collisions();
		for (bool lod : { false, true }) model1_video_test::collidable_scenery_distance(argv[1], lod, false, true);
		model1_video_test::collidable_scenery_distance(argv[1], true, false, false);
		model1_video_test::collidable_scenery_distance(argv[1], true, true, true);
		model1_video_test::collidable_scenery_distance(argv[1], true, true, true, true);
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--raytrace-game-over-rom") {
		model1_video_test::raytrace_game_over_rom(argv[2]);
		puts("Ray-tracing game-over ROM tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-vr-car-reflections") {
		model1_video_test::raytrace_vr_late_car_reflections();
		puts("VR late-car ray-tracing reflections test passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--raytrace-vr-car-reflections-rom") {
		model1_video_test::raytrace_vr_car_reflections_rom(argv[2]);
		puts("VR rival livery and body-detail reflection ROM tests passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--expert-billboard") {
		model1_video_test::expert_billboard_motion(argv[1]);
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-receiver-only") {
		model1_video_test::raytrace_receiver_only();
		puts("Ray-tracing receiver-only tests passed");
		return 0;
	}
	model1_video_test::world_space_camera_motion();
	if (argc > 1 && std::string(argv[1]) == "--raytrace-stands") {
		model1_video_test::raytrace_stand_seating();
		puts("Ray-tracing stand seating tests passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--raytrace-pit-shadow-rom") {
		model1_video_test::raytrace_vr_pit_shadow_rom(argv[2]);
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-surfaces") {
		model1_video_test::raytrace_tunnel_lights();
		model1_video_test::raytrace_vr_surfaces();
		puts("Ray-tracing surface policy tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--road-marking-depth") {
		model1_video_test::road_marking_depth();
		puts("Road-marking depth tests passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--road-shadow-rom") {
		model1_video_test::road_shadow_rom(argv[2]);
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-switch") {
		model1_video_test::raytrace_switch();
		puts("Ray-tracing switch tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-gpu-batches") {
		model1_video_test::raytrace_gpu_batches();
		puts("Ray-tracing GPU batch tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-bvh") {
		model1_video_test::raytrace_bvh();
		puts("Ray-tracing BVH tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-render") {
		model1_video_test::raytrace_render();
		model1_video_test::raytrace_vr_surfaces();
		puts("Ray-tracing raster tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--raytrace-banner") {
		model1_video_test::raytrace_banners();
		puts("Ray-tracing banner tests passed");
		return 0;
	}
	if (argc > 2 && std::string(argv[1]) == "--raytrace-banner-rom") {
		model1_video_test::raytrace_banners_rom(argv[2]);
		puts("Ray-tracing banner ROM tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--wingwar-arcade-parts") {
		model1_video_test::wingwar_arcade_parts();
		puts("Wing War arcade parts tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--gpu-replay-geometry") {
		model1_video_test::gpu_replay_geometry();
		puts("GPU replay geometry tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--object-lighting") {
		model1_video_test::backface_specular();
		model1_video_test::object_fade();
		puts("Object lighting tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--vr-tile-layer-reuse") {
		model1_video_test::vr_tile_layer_reuse();
#if defined(__ANDROID__) || defined(__APPLE__)
		model1_video_test::vr_partial_hud_tracking();
#endif
		puts("VR tile layer cache tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--swa-tile-layer-reuse") {
		model1_video_test::swa_tile_layer_reuse();
		puts("SWA tile layer cache tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--wingwar-tile-layer-reuse") {
		model1_video_test::wingwar_tile_layer_reuse();
		model1_video_test::wingwar_arcade_parts();
		puts("Wing War tile layer cache tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--backdrop-colour") {
		model1_video_test::backdrop_colour_threshold();
		puts("Backdrop colour threshold tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--swa-overlay-parts") {
		model1_video_test::swa_overlay_parts();
		puts("SWA overlay parts tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--swa-cockpit-side-reuse") {
		model1_video_test::swa_cockpit_side_reuse();
		puts("SWA cockpit side cache tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--frustum-clipping") {
		model1_video_test::gpu_replay_geometry();
		model1_video_test::frustum_clipping();
		model1_video_test::deferred_object_projection();
		model1_video_test::early_face_rejection();
		model1_video_test::object_vertex_reuse();
		puts("Frustum clipping tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--record-interpolation") {
		model1_video_test::scenery_records();
		model1_video_test::swaying_camera();
		model1_video_test::culled_records();
		puts("Record interpolation metadata tests passed");
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--tile-slide-compositor") {
		model1_video_test::tile_slide_compositor();
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--vr-menu-backdrops") {
		model1_video_test::vr_menu_backdrops(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--tile-slide-interpolation") {
		model1_video_test::tile_slide_interpolation();
		model1_video_test::tile_slide_compositor();
		return 0;
	}
	model1_video_test::frustum_clipping();
	model1_video_test::early_face_rejection();
	model1_video_test::vr_tile_layer_reuse();
	model1_video_test::swa_tile_layer_reuse();
	model1_video_test::wingwar_tile_layer_reuse();
	model1_video_test::backdrop_colour_threshold();
	model1_video_test::swa_cockpit_side_reuse();
	model1_video_test::cockpit_coverage();
	model1_video_test::tile_slide_interpolation();
	model1_video_test::free_camera_path();
	model1_video_test::rear_camera_transform();
	model1_video_test::rear_camera_interpolated_pivot();
	model1_video_test::rear_camera_list_pivot();
	model1_video_test::free_camera_hides_tile_layers();
	model1_video_test::free_camera_parts_layers();
	model1_video_test::game_2d_layer_visibility();
	model1_video_test::wingwar_attract_menu_tiles();
	model1_video_test::narrow_screen_backdrops();
	if (argc > 2 && std::string(argv[2]) == "--swa-name-fall") {
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_name_fall(argv[1], aspect);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-ending") {
		for (bool native : { false, true })
			for (bool lod : { false, true }) {
				const auto arcade = model1_video_test::swa_ending_settings(argv[1], native, lod, false);
				const auto full = model1_video_test::swa_ending_settings(argv[1], native, lod, true);
				assert(full > arcade);
			}
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-destroyer-distance") {
		model1_video_test::swa_destroyer_distance(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-wide-hyperspace") {
		model1_video_test::swa_wide_hyperspace(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-tunnel") {
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_tunnel(argv[1], aspect);
		model1_video_test::swa_tunnel_girders(argv[1]);
		model1_video_test::swa_tunnel_mouth(argv[1]);
		model1_video_test::swa_core_scaffold(argv[1]);
		model1_video_test::swa_destroyer_distance(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-launch-flashes") {
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_launch_flashes(argv[1], aspect);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-launch") {
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_launch_flashes(argv[1], aspect);
		for (bool lod : { false, true })
			for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_launch_motion(argv[1], aspect, lod);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-hangar") {
		for (bool lod : { false, true })
			for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_hangar_motion(argv[1], aspect, lod);
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_hangar_r2(argv[1], aspect);
		return 0;
	}
	model1_video_test::copy_bounds_and_sort();
	if (argc > 2 && (std::string(argv[2]) == "--swa-wrap" || std::string(argv[2]) == "--swa-wrap-smooth")) {
		for (bool native : { false, true })
			for (bool lod : { false, true }) {
				if (std::string(argv[2]) == "--swa-wrap") model1_video_test::swa_wrap_transition(argv[1], native, lod);
				model1_video_test::swa_wrap_smooth(argv[1], native, lod);
			}
		return 0;
	}
	model1_video_test::object_bounds();
	if (argc > 2 && std::string(argv[2]) == "--swa-trench-distance") {
		model1_video_test::swa_trench_distance(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-globe") {
		for (bool lod : { false, true })
			for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_globe_motion(argv[1], aspect, lod);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-object-bounds") {
		model1_video_test::swa_destroyer_bounds(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--swa-ships") {
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_launch_flashes(argv[1], aspect);
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_launch_motion(argv[1], aspect, false);
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_hangar_motion(argv[1], aspect, false);
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_hangar_r2(argv[1], aspect);
		for (float aspect : { 4.0f / 3, 16.0f / 9 }) model1_video_test::swa_globe_motion(argv[1], aspect);
		model1_video_test::swa_passing_tie(argv[1]);
		model1_video_test::swa_surface_slab(argv[1]);
		model1_video_test::swa_trench_jump(argv[1]);
		model1_video_test::swa_cockpit_surface(argv[1]);
		model1_video_test::swa_trench_mirror(argv[1]);
		model1_video_test::swa_fleet_carrier(argv[1]);
		model1_video_test::swa_asteroid_top_edge(argv[1]);
		model1_video_test::swa_side_ship(argv[1]);
		model1_video_test::swa_wide_far_cells(argv[1]);
		model1_video_test::swa_horizon_corners(argv[1]);
		model1_video_test::swa_wide_hyperspace(argv[1]);
		model1_video_test::swa_open_steps(argv[1]);
		model1_video_test::swa_far_ground(argv[1]);
		model1_video_test::swa_trench_distance(argv[1]);
		return 0;
	}
	model1_video_test::overlay_priority();
	model1_video_test::free_camera_above_hud();
	model1_video_test::swa_overlay_parts();
	if (argc > 2 && std::string(argv[2]) == "--swa-priority") {
		model1_video_test::swa_name_entry(argv[1]);
		return 0;
	}
	model1_video_test::trackside_collisions();
	if (argc > 2 && std::string(argv[2]) == "--acropolis-boats") {
		for (bool native : { false, true })
			for (bool smooth : { false, true })
				for (bool lod : { false, true })
					model1_video_test::acropolis_boats(argv[1], native, smooth, lod);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--direction-signs") {
		model1_video_test::park_rides(argv[1]);
		for (bool native : { false, true })
			for (bool smooth : { false, true }) {
				model1_video_test::trackside_distance(argv[1], native, smooth, !smooth, true);
				model1_video_test::trackside_distance(argv[1], native, smooth, !smooth);
			}
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--trackside") {
		model1_video_test::trackside_distance(argv[1], false);
		return 0;
	}
	model1_video_test::backface_specular();
	model1_video_test::crash_materials();
	if (argc > 2 && std::string(argv[2]) == "--attract-scenery") {
		for (bool native : { false, true }) {
			model1_video_test::trackside_distance(argv[1], native);
			model1_video_test::trackside_distance(argv[1], native, false, false);
		}
		for (bool native : { false, true }) {
			for (bool full : { false, true })
				model1_video_test::attract_scenery(argv[1], full, true, true, native);
			model1_video_test::attract_scenery(argv[1], true, false, false, native);
		}
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--crash-livery") {
		for (bool native : { false, true })
			for (bool smooth : { false, true }) model1_video_test::crash_livery(argv[1], smooth, native);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--scenery-distance") {
		for (bool lod : { false, true })
			for (bool smooth : { false, true })
				for (const char *scenario : { "", "alternate" })
					model1_video_test::scenery_distance(argv[1], smooth, lod, scenario);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--logo-shading") {
		model1_video_test::logo_shading(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--grid-hud") {
		model1_video_test::race_grid_hud(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--results-banner") {
		model1_video_test::results_banner(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--pit") {
		model1_video_test::logo_handoff(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--car-visibility") {
		model1_video_test::culled_records();
		model1_video_test::car_visibility(argv[1], false);
		model1_video_test::car_visibility(argv[1], true);
		model1_video_test::car_visibility(argv[1], true, true);
		return 0;
	}
	model1_video_test::foreground_order();
	model1_video_test::extra_scenery();
	model1_video_test::object_fade();
	model1_video_test::scenery_records();
	model1_video_test::camera_zoom();
	model1_video_test::culled_records();
	model1_video_test::hud_edge_pinning();
	model1_video_test::wide_direct_overlay();
	model1_video_test::unstretched_backdrops();
	model1_video_test::wide_split_tiles();
	model1_video_test::swa_far_blend();
	model1_video_test::swa_surface_cells();
	model1_video_test::swa_globe_camera();
	model1_video_test::swa_hangar_camera();
	model1_video_test::swaying_camera();
	if (argc > 2 && std::string(argv[2]) == "--goal") {
		model1_video_test::goal_fly_in(argv[1]);
		return 0;
	}
	if (argc > 2 && std::string(argv[2]) == "--motion") {
		model1_video_test::swaying_car(argv[1]);
		model1_video_test::scenery_motion(argv[1], false);
		model1_video_test::scenery_motion(argv[1], true);
		model1_video_test::native_motion(argv[1]);
		model1_video_test::car_visibility(argv[1], false);
		model1_video_test::car_visibility(argv[1], true);
		model1_video_test::car_visibility(argv[1], true, true);
		return 0;
	}
	if (argc > 1)
		for (bool smooth : { false, true })
			for (bool extended : { false, true })
				model1_video_test::logo(argv[1], smooth, extended);
	if (argc > 1) {
		model1_video_test::vr_menu_backdrops(argv[1]);
		model1_video_test::trackside_distance(argv[1], false);
		model1_video_test::trackside_distance(argv[1], false, true, false, true);
		for (bool full : { false, true })
			model1_video_test::attract_scenery(argv[1], full, true, true, false);
		for (bool smooth : { false, true }) model1_video_test::crash_livery(argv[1], smooth);
		for (bool lod : { false, true })
			for (bool smooth : { false, true }) model1_video_test::scenery_distance(argv[1], smooth, lod);
		for (bool smooth : { false, true }) model1_video_test::scenery_distance(argv[1], smooth, true, "");
		model1_video_test::logo_shading(argv[1]);
		model1_video_test::race_grid_hud(argv[1]);
		model1_video_test::results_banner(argv[1]);
		model1_video_test::logo_handoff(argv[1]);
		model1_video_test::goal_fly_in(argv[1]);
		model1_video_test::logo(argv[1], true, true, 2, 16.0f / 9);
		model1_video_test::logo(argv[1], true, true, 2, 21.0f / 9);
		model1_video_test::logo(argv[1], false, false, 2);
		model1_video_test::scenery_motion(argv[1], false);
		model1_video_test::scenery_motion(argv[1], true);
		model1_video_test::native_motion(argv[1]);
	}
	if (argc > 1) {
		model1_video_test::swaying_car(argv[1]);
		model1_video_test::car_visibility(argv[1], false);
		model1_video_test::car_visibility(argv[1], true);
		model1_video_test::car_visibility(argv[1], true, true);
	}
	puts("Model 1 video tests passed");
}
