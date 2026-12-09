#include "../../../src/games/wingwar/gameplay.h"
#include "../../../src/games/wingwar/profile.h"
#include "../../../src/host/regions.h"
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

struct model1_video_test
{
	static glm::mat4 matrix(const float *values)
	{
		glm::mat4 result(1);
		for (int i = 0; i < 9; i++) result[i / 3][i % 3] = values[i];
		for (int i = 0; i < 3; i++) result[3][i] = values[9 + i];
		return result;
	}

	static void identities(model1 &m)
	{
		model1::logic_frame a, b;
		a.has_camera = b.has_camera = true;
		a.frame = 10;
		b.frame = 12;
		a.camera = b.camera = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
		b.camera[9] = -2;
		auto part = [](uint32_t owner, float x) {
			model1::slot s;
			s.owner = owner;
			s.polys = { 0x1234 };
			s.mat[0] = s.mat[4] = s.mat[8] = 1;
			s.mat[9] = x;
			s.mat[11] = 100;
			return s;
		};
		a.slots = { part(0x401d00, 10), part(0x401d80, 30), part(1, 50) };
		b.slots = { part(0x401d80, 32), part(0x401d00, 12), part(1, 48), part(1, 98) };
		m.blend_slots(a, b, .5);
		assert(!m.m_blend_cut);
		assert(m.m_blend_ok[0] && m.m_blend_ok[1] && m.m_blend_ok[3]);
		assert(m.m_blend_from[0][9] == 30 && m.m_blend[0][9] == 31);
		assert(m.m_blend_from[1][9] == 10 && m.m_blend[1][9] == 11);
		assert(m.m_blend_from[3][9] == 100 && m.m_blend[3][9] == 99);
		// An attract fly-by moves the camera up to 12 units a game frame: still one shot.
		b.camera[9] = -12;
		m.blend_slots(a, b, .5);
		assert(!m.m_blend_cut);
		// A camera jump must not morph between unrelated attract shots.
		b.camera[9] = -100;
		m.blend_slots(a, b, .5);
		assert(m.m_blend_cut);
		assert(std::none_of(m.m_blend_ok.begin(), m.m_blend_ok.end(), [](bool value) { return value; }));
	}

	static void scenery_anchor(model1 &m)
	{
		model1::logic_frame a, b;
		a.frame = 10;
		b.frame = 12;
		a.has_camera = b.has_camera = true;
		a.camera = b.camera = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
		b.camera[9] = -2;
		model1::slot old, current;
		old.owner = current.owner = 1;
		old.polys = current.polys = { 0x1234 };
		old.mat[0] = old.mat[4] = old.mat[8] = 1;
		current.mat[0] = current.mat[4] = current.mat[8] = 1;
		old.mat[11] = current.mat[11] = 100;
		current.mat[9] = 254;
		std::array<float, 12> local{ 1, 0, 0, 0, 1, 0, 0, 0, 1, 1024, 0, 0 };
		old.extra.push_back({ 0, 0x4321, 1, 0x200000, local });
		old.extra.back().key = 0x200000;
		local[9] = 768;
		current.extra.push_back({ 0, 0x4321, 1, 0x200000, local });
		current.extra.back().key = 0x200000;
		a.slots.push_back(old);
		b.slots.push_back(current);
		m.m_replaying = true;
		m.m_replay_slot = 0;
		for (float alpha : { 0.0f, 0.5f, 0.9f }) {
			m.blend_slots(a, b, alpha);
			assert(!m.m_blend_cut && m.m_blend_ok[0] && m.m_extra_pair[0][0] >= 0);
			float interpolated[12];
			m.smooth_extra(0, local, interpolated);
			const glm::vec4 position = matrix(m.m_blend[0].data()) * matrix(interpolated) * glm::vec4(0, 0, 0, 1);
			assert(std::abs(position.x - (1024 - 2 * alpha)) < 0.01f);
		}
		m.m_replaying = false;
	}

	// The match screen: no camera, still parts round a plane spinning in place. The camera move
	// fitted to the still parts' places must not carry the plane: it turns its own way between lists.
	static void spinning(model1 &m)
	{
		model1::logic_frame a, b;
		a.frame = 10;
		b.frame = 12;
		auto part = [](uint32_t poly, float x, float y, float z, float turn) {
			model1::slot s;
			s.polys = { poly };
			s.mat[0] = s.mat[4] = std::cos(turn);
			s.mat[1] = std::sin(turn);
			s.mat[3] = -std::sin(turn);
			s.mat[8] = 1;
			s.mat[9] = x;
			s.mat[10] = y;
			s.mat[11] = z;
			return s;
		};
		const float step = 22.5f * 3.14159265f / 180;
		for (int i = 0; i < 12; i++) {
			const float x = float(i % 4) * 20 - 30, y = float(i / 4) * 15 - 15;
			a.slots.push_back(part(0x5000 + i, x, y, 40 + float(i % 3) * 5, 0));
			b.slots.push_back(part(0x5000 + i, x, y, 40 + float(i % 3) * 5, 0));
		}
		a.slots.push_back(part(0x16200, 8, 1, 34, 1));
		b.slots.push_back(part(0x16200, 8, 1, 34, 1 + step));
		model1::logic_frame before = a;
		before.frame = 8;
		before.slots.back() = part(0x16200, 8, 1, 34, 1 - step);
		m.blend_slots(before, a, .5);
		m.blend_slots(a, b, .5);
		const size_t plane = b.slots.size() - 1;
		assert(!m.m_blend_cut && m.m_blend_ok[plane]);
		assert(std::equal(m.m_blend_from[plane].begin(), m.m_blend_from[plane].end(), a.slots[plane].mat));
		const float turned = std::atan2(m.m_blend[plane][1], m.m_blend[plane][0]);
		assert(std::abs(turned - (1 + step / 2)) < 0.5f * 3.14159265f / 180);
	}

	// The match screen's letters: held in place by the game while the desert behind them pans.
	// The pan's move, fitted to the scenery, mustn't carry them: they drifted and snapped back.
	static void letters(model1 &m)
	{
		auto part = [](uint32_t poly, float x, float y, float z) {
			model1::slot s;
			s.polys = { poly };
			s.mat[0] = s.mat[4] = s.mat[8] = 1;
			s.mat[9] = x, s.mat[10] = y, s.mat[11] = z;
			return s;
		};
		auto list = [&](int frame) {
			model1::logic_frame l;
			l.frame = frame;
			const float t = float(frame - 10) / 2;
			for (int i = 0; i < 24; i++)
				l.slots.push_back(part(0x9000 + i, float(i % 6) * 40 - 100 - 0.16f * t, float(i / 6) * 12 - 40 - 0.12f * t, 90 + float(i % 5) * 20));
			for (int i = 0; i < 6; i++) l.slots.push_back(part(0xdc12d + i, float(i) * 3 - 8, 12, 55));
			return l;
		};
		m.blend_slots(list(8), list(10), .5);
		for (int frame = 12; frame < 32; frame += 2) {
			const model1::logic_frame a = list(frame - 2), b = list(frame);
			for (float alpha : { 0.0f, 0.5f }) {
				m.blend_slots(a, b, alpha);
				assert(!m.m_blend_cut);
				for (size_t i = 24; i < b.slots.size(); i++)
					for (int r = 9; r < 12; r++) assert(std::abs(m.m_blend[i][r] - b.slots[i].mat[r]) < 1e-3f);
			}
		}
	}

	// The forest waterfall's sheets swap models every game frame; their record keeps them paired
	// and moving in the world, not left where the newer camera puts them.
	static void waterfall(model1 &m)
	{
		const uint32_t stack = 0x40ff00, saved = m.read32(stack);
		m.write32(stack, 0x038314);
		m.cpu().set_reg(31, stack);
		m.cpu().set_reg(32, 0x00279a);
		m.cpu().set_reg(24, 0x401600);
		m.list_written(0, 0x100);
		m.write32(stack, saved);
		assert(m.m_list_owner[0][0x100] == 0x401600 && !m.m_list_camera_follow[0][0x100]);

		model1::logic_frame a, b;
		a.has_camera = b.has_camera = true;
		a.frame = 10;
		b.frame = 12;
		a.camera = b.camera = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
		b.camera[9] = -4;
		auto sheet = [](uint32_t poly, float x, float y) {
			model1::slot s;
			s.owner = 0x401600;
			s.camera_follow = false;
			s.polys = { poly };
			s.mat[0] = s.mat[4] = s.mat[8] = 1;
			s.mat[9] = x;
			s.mat[10] = y;
			s.mat[11] = 100;
			return s;
		};
		a.slots = { sheet(0x2cbaa1, 10, -2) };
		b.slots = { sheet(0x2cbdf0, 6, 0) };
		m.blend_slots(a, b, .5);
		assert(!m.m_blend_cut && m.m_blend_ok[0]);
		assert(std::abs(m.m_blend[0][9] - 8) < 0.01f && std::abs(m.m_blend[0][10] + 1) < 0.01f);
	}

	static void result_letters(model1 &m)
	{
		for (const std::vector<uint32_t> &word : {
			std::vector<uint32_t>{ 0xdd9cf, 0xdc921, 0xdd5f3, 0xdc6f0, 0xdc921, 0xdd257, 0xdd574 },
			std::vector<uint32_t>{ 0xdd9cf, 0xdc921, 0xdd5f3, 0xdd7e1, 0xdc921, 0xdc866 } }) {
			model1::logic_frame a, b;
			a.frame = 10;
			b.frame = 12;
			a.has_camera = b.has_camera = true;
			a.camera = b.camera = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
			b.camera[9] = -6;
			for (size_t i = 0; i < word.size(); i++) {
				model1::slot old;
				old.owner = 1; // The text writer uses a scratch matrix, not a world object record.
				old.polys = { word[i] };
				old.mat[0] = old.mat[4] = old.mat[8] = 1;
				old.mat[9] = float(i) * 3 - 10;
				old.mat[10] = 1;
				old.mat[11] = 20 + float(i);
				a.slots.push_back(old);
				auto current = old;
				current.mat[0] = current.mat[8] = std::cos(.2f);
				current.mat[2] = -std::sin(.2f);
				current.mat[6] = std::sin(.2f);
				current.mat[9] += .8f + float(i) * .1f;
				current.mat[10] -= .4f;
				current.mat[11] -= 1.5f;
				b.slots.push_back(current);
			}
			for (float alpha : { 0.0f, .25f, .5f, .75f, .99f }) {
				m.blend_slots(a, b, alpha);
				assert(!m.m_blend_cut);
				for (size_t i = 0; i < word.size(); i++) {
					assert(m.m_blend_ok[i]);
					for (int k = 0; k < 12; k++) {
						assert(std::abs(m.m_blend_from[i][k] - a.slots[i].mat[k]) < 1e-5f);
						const float expected = std::lerp(a.slots[i].mat[k], b.slots[i].mat[k], alpha);
						assert(std::abs(m.m_blend[i][k] - expected) < 1e-5f);
					}
				}
			}
			a.slots.pop_back();
			m.blend_slots(a, b, .5);
			assert(!m.m_blend_ok.back()); // A newly appearing letter has no older pose.
		}
	}

	// "Take control!": no camera, a floor of 256 tiles in one sloping plane scrolling past the
	// plane and the controls. The move fitted to the tiles' places must be a turn: a shear fits
	// places in a plane as well, and taken back by it each tile started 150 units off.
	static void floor(model1 &m)
	{
		auto part = [](uint32_t poly, float x, float y, float z) {
			model1::slot s;
			s.polys = { poly };
			s.mat[0] = 1;
			s.mat[4] = 0.995f, s.mat[5] = -0.098f;
			s.mat[7] = 0.098f, s.mat[8] = 0.995f;
			s.mat[9] = x, s.mat[10] = y, s.mat[11] = z;
			return s;
		};
		auto list = [&](int frame) {
			model1::logic_frame l;
			l.frame = frame;
			const float t = float(frame - 10) / 2;
			for (int col = 0; col < 16; col++)
				for (int row = 0; row < 16; row++)
					l.slots.push_back(part(0x800000, float(col) * 256 - 2048, float(row) * 25.1f - 254.2f - 0.5f * t, float(row) * 254.8f - 1806.3f - 5 * t));
			l.slots.push_back(part(0x2fecc, 0, -20, 60));
			l.slots.push_back(part(0x2ffc3, -12, -30, 40));
			l.slots.push_back(part(0x2ffc4, 12, -30, 40));
			return l;
		};
		m.blend_slots(list(8), list(10), .5);
		for (int frame = 12; frame < 112; frame += 2) {
			const model1::logic_frame a = list(frame - 2), b = list(frame);
			m.blend_slots(a, b, .5);
			assert(!m.m_blend_cut);
			for (size_t i = 0; i < 256; i++) {
				assert(m.m_blend_ok[i]);
				for (int r = 9; r < 12; r++) {
					assert(std::abs(m.m_blend_from[i][r] - a.slots[i].mat[r]) < 0.1f);
					assert(std::abs(m.m_blend[i][r] - (a.slots[i].mat[r] + b.slots[i].mat[r]) / 2) < 0.1f);
				}
			}
		}
	}

	// Continue: the moving aircraft outnumber the hangar's parts. Their places aren't a camera
	// reference; the hangar's axes give the camera move without carrying the aircraft with it.
	static void continue_scene(model1 &m)
	{
		auto list = [](int frame) {
			model1::logic_frame l;
			l.frame = frame;
			const float t = float(frame - 10) / 2;
			const float c = std::cos(.003f * t), s = std::sin(.003f * t);
			auto part = [&](uint32_t poly, uint32_t owner, float x, float y, float z) {
				model1::slot p;
				p.polys = { poly };
				p.owner = owner;
				p.mat[0] = p.mat[8] = c;
				p.mat[2] = -s;
				p.mat[6] = s;
				p.mat[4] = 1;
				p.mat[9] = c * x + s * z + .1f * t;
				p.mat[10] = y;
				p.mat[11] = -s * x + c * z - .6f * t;
				l.slots.push_back(p);
			};
			part(0xd05a6, 0, -.66f, -.81f, 17.43f);
			for (int i = 0; i < 8; i++)
				part(0xcedaa + i, 0, float(i) * 4 - 15, -1, 10 + float(i) * 7);
			const float origins[4][3] = { {0, 0, 8}, {330, 35, 300}, {-45, 25, 60}, {-100, 30, 220} };
			const float moves[4][2] = { {0, 0}, {1.3f, .9f}, {1.3f, .9f}, {-.9f, 1.3f} };
			for (int plane = 0; plane < 4; plane++)
				for (int i = 0; i < 14; i++)
					part(0x1000 + i, 0x401a80 + plane * 0x80,
						origins[plane][0] + float(i % 4) + moves[plane][0] * t,
						origins[plane][1] + float(i / 4), origins[plane][2] + float(i % 3) + moves[plane][1] * t);
			return l;
		};
		m.blend_slots(list(8), list(10), .5);
		for (int frame = 12; frame < 32; frame += 2) {
			const model1::logic_frame a = list(frame - 2), b = list(frame);
			for (float alpha : { 0.0f, 0.5f }) {
				m.blend_slots(a, b, alpha);
				assert(!m.m_blend_cut);
				for (size_t i = 0; i < b.slots.size(); i++) {
					assert(m.m_blend_ok[i]);
					for (int r = 0; r < 12; r++)
						assert(std::abs(m.m_blend_from[i][r] - a.slots[i].mat[r]) < 1e-3f);
				}
			}
		}
	}

	// The ending whips round its landing aircraft: steps of 26-36 degrees a list, each carrying on
	// the one before. Blended (camera_swings), while a lone turn as large still cuts.
	static void ending_swing(model1 &m)
	{
		auto list = [](int frame, float heading, float z) {
			model1::logic_frame l;
			l.frame = frame;
			l.has_camera = true;
			const glm::mat4 turn = glm::rotate(glm::mat4(1), glm::radians(heading), glm::vec3(0, 1, 0));
			const glm::mat4 camera = turn * glm::translate(glm::mat4(1), glm::vec3(68, -2.4f, -z));
			for (int c = 0; c < 4; c++)
				for (int r = 0; r < 3; r++) l.camera[c * 3 + r] = camera[c][r];
			model1::slot part;
			part.owner = 0x401c80;
			part.polys = { 0x2339b };
			const glm::mat4 pose = camera * glm::translate(glm::mat4(1), glm::vec3(-60, 0, 2440));
			for (int c = 0; c < 4; c++)
				for (int r = 0; r < 3; r++) part.mat[c * 3 + r] = pose[c][r];
			l.slots.push_back(part);
			return l;
		};
		auto run = [&](std::initializer_list<float> steps) {
			std::vector<bool> cuts;
			float heading = 0, z = 2440;
			int frame = 10;
			m.m_logic[0] = {};
			m.m_logic[1] = list(frame, heading, z);
			m.smooth_turn(m.m_logic[1], m.m_logic[0]);
			for (float step : steps) {
				heading += step;
				z += 2.2f;
				frame += 2;
				model1::logic_frame next = list(frame, heading, z);
				m.smooth_turn(next, m.m_logic[1]);
				m.m_logic_prev = std::move(m.m_logic[0]);
				m.m_logic[0] = std::move(m.m_logic[1]);
				m.m_logic[1] = std::move(next);
				m.blend_slots(m.m_logic[0], m.m_logic[1], .5);
				cuts.push_back(m.m_blend_cut);
				if (!m.m_blend_cut) assert(m.m_blend_ok[0]);
			}
			return cuts;
		};
		for (bool cut : run({ 0.3f, 4.8f, 7.7f, 13.8f, 25.8f, 36.1f, 26.9f, 14.5f, 8.1f, 4.9f, 3.3f }))
			assert(!cut);
		const auto lone = run({ 0.2f, 0.2f, 32.9f, 0.2f });
		assert(!lone[1] && lone[2] && !lone[3]);
		const auto reversed = run({ 0.2f, 14.0f, 26.0f, -26.0f });
		assert(!reversed[2] && reversed[3]);
	}

	static void attract(model1 &m, model1 &arcade)
	{
		std::array<std::map<uint32_t, uint32_t>, 2> records;
		const auto original = m.m_gameplay.matrix_objects;
		size_t camera_checks = 0, world_checks = 0, moving_checks = 0, copy_checks = 0, anchor_changes = 0, fallback = 0, cuts = 0;
		m.m_gameplay.matrix_objects = [&](uint32_t &word) {
			const uint32_t pc = m.cpu().pc();
			if (!(word & 1) && pc == 0x02ff79) {
				const uint32_t at = m.cpu().reg(14);
				records[(at - 0x600000) >> 16][word] = m.read32(m.cpu().reg(21) - 6);
			}
			auto extra = original(word);
			if (pc == 0x02fdf4 && !(word & 1)) {
				const int buffer = int((m.cpu().reg(14) - 0x600000) >> 16);
				const auto state = std::static_pointer_cast<game::wingwar::gameplay_state>(m.game_state());
				const auto &camera = state->cameras[buffer].matrix;
				if (camera && !records[buffer].empty()) {
					for (const auto &[slot, record] : records[buffer]) {
						const uint32_t address = 0x600000 + uint32_t(buffer) * 0x10000 + slot * 2;
						assert(m.read32(address) == 0xb);
						std::array<float, 12> pose;
						for (int i = 0; i < 12; i++) pose[i] = std::bit_cast<float>(m.read32(address + 4 + i * 4));
						glm::vec4 position(0, 0, 0, 1);
						for (int i = 0; i < 3; i++) position[i] = std::bit_cast<float>(m.read32(record + i * 4));
						const glm::vec4 expected = matrix(camera->data()) * position;
						for (int i = 0; i < 3; i++) assert(std::abs(expected[i] - pose[9 + i]) < 0.02f);
						camera_checks++;
					}
				}
				records[buffer].clear();
			}
			return extra;
		};
		for (int frame = 0; frame < 3200; frame++) {
			m.run_frame();
			arcade.run_frame();
			assert(m.work_ram() == arcade.work_ram() && m.nvram() == arcade.nvram());
			assert(m.cpu().pc() == arcade.cpu().pc());
			for (int r = 0; r < 32; r++) assert(m.cpu().reg(r) == arcade.cpu().reg(r));
			assert(m.tgp_cycles_executed() == arcade.tgp_cycles_executed());
			assert(m.m_display_list0_ram == arcade.m_display_list0_ram);
			assert(m.m_display_list1_ram == arcade.m_display_list1_ram);
			const auto &a = m.m_logic[0], &b = m.m_logic[1];
			if (b.frame != frame || a.list.empty()) continue;
			if (!a.has_camera || !b.has_camera) {
				fallback++;
				continue;
			}
			m.blend_slots(a, b, .5);
			if (m.m_blend_cut) { cuts++; continue; }
			for (size_t i = 0; i < b.slots.size(); i++) {
				const auto &part = b.slots[i];
				if (!m.m_blend_ok[i] || part.polys.empty()) continue;
				for (float value : m.m_blend[i]) assert(std::isfinite(value));
				if (part.owner == 1) world_checks++;
				for (size_t n = 0; n < part.extra.size(); n++) {
					const auto &object = part.extra[n];
					assert(part.owner == 1 && object.transform);
					glm::vec4 source(0, 0, 0, 1), local(0, 0, 0, 1);
					for (int axis = 0; axis < 3; axis++) {
						source[axis] = std::bit_cast<float>(m.read32(object.owner + axis * 4));
						local[axis] = (*object.transform)[9 + axis];
					}
					const glm::vec4 expected = matrix(a.camera.data()) * source;
					const glm::vec4 from = matrix(m.m_blend_from[i].data()) * local;
					for (int axis = 0; axis < 3; axis++) assert(std::abs(from[axis] - expected[axis]) < 0.02f);
					if (n < m.m_extra_pair[i].size() && m.m_extra_pair[i][n] >= 0) {
						const auto &old = *(*m.m_extra_from[i])[m.m_extra_pair[i][n]].transform;
						const glm::vec3 difference(old[9] - local.x, old[10] - local.y, old[11] - local.z);
						if (glm::length(difference) > 10) {
							const bool replaying = m.m_replaying, older = m.m_replay_older;
							const int slot = m.m_replay_slot;
							m.m_replaying = true;
							m.m_replay_older = false;
							m.m_replay_slot = int(i);
							float interpolated[12];
							m.smooth_extra(n, *object.transform, interpolated);
							m.m_replaying = replaying;
							m.m_replay_older = older;
							m.m_replay_slot = slot;
							const glm::vec4 actual = matrix(m.m_blend[i].data()) * matrix(interpolated) * glm::vec4(0, 0, 0, 1);
							const glm::vec4 stationary = matrix(m.m_blend[i].data()) * local;
							assert(glm::length(glm::vec3(actual - stationary)) < 0.02f);
							anchor_changes++;
						}
					}
					copy_checks++;
				}
				if (part.owner <= 1) continue;
				bool same_record = false;
				for (const auto &older : a.slots)
					if (older.owner == part.owner &&
						std::equal(m.m_blend_from[i].begin(), m.m_blend_from[i].end(), older.mat))
						same_record = true;
				// An unpaired part can inherit its record's motion when that record changes parts.
				const auto old_count = std::count_if(a.slots.begin(), a.slots.end(),
					[&](const auto &s) { return s.owner == part.owner && !s.polys.empty(); });
				const auto new_count = std::count_if(b.slots.begin(), b.slots.end(),
					[&](const auto &s) { return s.owner == part.owner && !s.polys.empty(); });
				const bool current = std::equal(m.m_blend_from[i].begin(), m.m_blend_from[i].end(), part.mat);
				if (old_count == new_count) assert(same_record || current);
				moving_checks++;
			}
		}
		printf("Wing War interpolation: %zu camera poses, %zu world parts, %zu record parts, %zu copies, %zu anchor changes; %zu cuts, %zu fallback pairs; game state unchanged\n",
			camera_checks, world_checks, moving_checks, copy_checks, anchor_changes, cuts, fallback);
		assert(camera_checks > 10000 && world_checks > 10000 && moving_checks > 100);
		assert(cuts > 0 && fallback > 0);
		if (std::static_pointer_cast<game::wingwar::gameplay_state>(m.game_state())->extended_draw_distance)
			assert(copy_checks > 10000 && anchor_changes > 0);
		m.m_gameplay.matrix_objects = original;
		m.reset();
		for (int buffer = 0; buffer < 2; buffer++) {
			assert(!m.m_list_has_camera[buffer]);
			assert(!std::static_pointer_cast<game::wingwar::gameplay_state>(m.game_state())->cameras[buffer].matrix);
		}
	}
};

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s regions-dir (requires wingwar.zip)\n", argv[0]);
		return 2;
	}
	{
		model1 m(load_regions(argv[1], game::wingwar::ID));
		m.reset();
		m.set_smooth(true);
		model1_video_test::spinning(m);
	}
	{
		model1 m(load_regions(argv[1], game::wingwar::ID));
		m.reset();
		m.set_smooth(true);
		model1_video_test::floor(m);
	}
	{
		model1 m(load_regions(argv[1], game::wingwar::ID));
		m.reset();
		m.set_smooth(true);
		model1_video_test::letters(m);
		model1_video_test::result_letters(m);
		model1_video_test::waterfall(m);
	}
	{
		model1 m(load_regions(argv[1], game::wingwar::ID));
		m.reset();
		m.set_smooth(true);
		model1_video_test::continue_scene(m);
	}
	{
		model1 m(load_regions(argv[1], game::wingwar::ID));
		m.reset();
		m.set_smooth(true);
		model1_video_test::ending_swing(m);
	}
	for (bool full : { false, true }) {
		model1 m(load_regions(argv[1], game::wingwar::ID));
		model1 arcade(load_regions(argv[1], game::wingwar::ID));
		game::wingwar::set_extended_draw_distance(m, full);
		game::wingwar::set_extended_draw_distance(arcade, full);
		m.reset();
		arcade.reset();
		m.set_smooth(true);
		model1_video_test::identities(m);
		model1_video_test::scenery_anchor(m);
		model1_video_test::attract(m, arcade);
	}
}
