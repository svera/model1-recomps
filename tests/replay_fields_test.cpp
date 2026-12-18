#include "../src/host/replay_fields.h"
#include <cassert>
#include <iostream>

int main()
{
	using namespace replay_fields;
	const uint32_t version = VERSION;
	const int32_t negative = -2;
	const float real = 1.5f;
	const bool enabled = true;
	const std::vector<uint16_t> numbers{0x1234, 0xabcd};
	std::vector<uint8_t> encoded;
	writer out(encoded);
	out(version, negative, real, enabled, numbers);
	const std::vector<uint8_t> expected{
		1, 0, 0, 0, 0xfe, 0xff, 0xff, 0xff, 0, 0, 0xc0, 0x3f, 1,
		2, 0, 0, 0, 0x34, 0x12, 0xcd, 0xab
	};
	assert(out.valid && encoded == expected);
	uint32_t read_version = 0;
	int32_t read_negative = 0;
	float read_real = 0;
	bool read_enabled = false;
	std::vector<uint16_t> read_numbers;
	reader in(encoded);
	in(read_version, read_negative, read_real, read_enabled, read_numbers);
	assert(in.finished() && read_version == version && read_negative == negative &&
		read_real == real && read_enabled && read_numbers == numbers);

	{
		const std::array<int16_t, 2> values{-2, 0x1234};
		const std::vector<float> floats{1.5f, -2.0f};
		std::vector<uint8_t> bytes;
		writer bulk_out(bytes);
		bulk_out(values, floats);
		const std::vector<uint8_t> canonical{
			0xfe, 0xff, 0x34, 0x12, 2, 0, 0, 0,
			0, 0, 0xc0, 0x3f, 0, 0, 0, 0xc0};
		assert(bulk_out.valid && bytes == canonical);
		std::array<int16_t, 2> restored_values{};
		std::vector<float> restored_floats;
		reader bulk_in(bytes);
		bulk_in(restored_values, restored_floats);
		assert(bulk_in.finished() && restored_values == values && restored_floats == floats);
		for (size_t size = 0; size < bytes.size(); ++size) {
			reader truncated(std::span<const uint8_t>(bytes.data(), size));
			truncated(restored_values, restored_floats);
			assert(!truncated.finished());
		}
	}

	game::render_object object{.texture = 7, .polygon = 11, .size = 13, .owner = 17};
	object.transform = std::array<float, 12>{1, 2, 3};
	object.bounds = game::model_bounds{{1, 2, 3}, {4, 5, 6}, 7};
	object.light = std::array<float, 3>{8, 9, 10};
	object.key = 0x123456789abcdef0ull;
	game::replay_camera_rig rig{};
	rig.owner = 19;
	rig.views[4][3] = 2.5f;
	rig.eye_turns.emplace();
	(*rig.eye_turns)[7][2] = 3.5f;
	rig.sky_scroll[2][1] = -4.5f;
	rig.zoom[3][0] = 5.5f;
	rig.cut[1] = 23;
	rig.anchor = std::array<float, 12>{6, 7};
	rig.texture = 29;
	rig.polygon = 31;
	const std::vector<game::record_visibility> visibility{{37, {1, 2, 3}, true}};
	const std::map<uint32_t, std::vector<game::render_object>> objects{{41, {object}}};
	encoded.clear();
	writer scene_out(encoded);
	scene_out(objects, visibility, rig);
	assert(scene_out.valid);
	std::vector<game::record_visibility> mutable_visibility;
	game::replay_camera_rig restored{};
	// Decode into mutable destinations.
	std::map<uint32_t, std::vector<game::render_object>> restored_objects;
	reader scene_in(encoded);
	scene_in(restored_objects, mutable_visibility, restored);
	assert(scene_in.finished());
	const auto &copy = restored_objects.at(41).at(0);
	assert(copy.texture == object.texture && copy.polygon == object.polygon && copy.size == object.size &&
		copy.owner == object.owner && copy.transform == object.transform && copy.fade == object.fade &&
		copy.bounds && copy.bounds->center == object.bounds->center &&
		copy.bounds->extent == object.bounds->extent && copy.bounds->radius == object.bounds->radius &&
		copy.key == object.key && copy.light == object.light);
	assert(mutable_visibility.size() == 1 && mutable_visibility[0].owner == 37 &&
		mutable_visibility[0].position == visibility[0].position && mutable_visibility[0].culled);
	assert(restored.owner == rig.owner && restored.views == rig.views && restored.eye_turns == rig.eye_turns &&
		restored.sky_scroll == rig.sky_scroll && restored.zoom == rig.zoom && restored.cut == rig.cut &&
		restored.anchor == rig.anchor && restored.texture == rig.texture && restored.polygon == rig.polygon);
	for (size_t size = 0; size < encoded.size(); ++size) {
		reader truncated(std::span<const uint8_t>(encoded.data(), size));
		std::map<uint32_t, std::vector<game::render_object>> a;
		std::vector<game::record_visibility> b;
		game::replay_camera_rig c{};
		truncated(a, b, c);
		assert(!truncated.finished());
	}
	std::vector<uint8_t> invalid_bool{2};
	reader bad_bool(invalid_bool);
	bool b = false;
	bad_bool(b);
	assert(!bad_bool.valid);
	std::vector<uint8_t> invalid_count{0xff, 0xff, 0xff, 0xff};
	reader bad_count(invalid_count);
	std::vector<uint32_t> v;
	bad_count(v);
	assert(!bad_count.valid && v.empty());
	std::vector<uint8_t> duplicate{2, 0, 0, 0, 1, 0, 0, 0, 7, 1, 0, 0, 0, 8};
	reader bad_map(duplicate);
	std::map<uint32_t, uint8_t> map;
	bad_map(map);
	assert(!bad_map.valid);
	std::vector<uint16_t> fixed{10, 11};
	std::vector<uint8_t> wrong_size{1, 0, 0, 0, 42, 0};
	reader bad_fixed(wrong_size);
	bad_fixed.fixed(fixed);
	assert(!bad_fixed.valid && fixed == std::vector<uint16_t>({10, 11}));
	std::cout << "Replay fields: explicit encoding, renderer objects and bounds passed\n";
}
