#include "gameplay.h"
#include "../settings.h"
#include "../../machine/model1.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <limits>
#include <map>
#include <utility>
#include <glm/glm.hpp>

namespace game::vr {

namespace {
constexpr uint32_t TRACK_SELECT_CAMERA = 0x00502150;
constexpr uint32_t SCENERY_COUNT = 0x1cc0;
constexpr uint32_t SCENERY_READY_PC = 0xff7dc5;
constexpr uint32_t PLAYER_RIVAL_PROXIMITY_RESULT = 0xfeb5db;
constexpr uint32_t RACE_TIME = 0x50116c;
constexpr uint32_t TIME_BONUS = 30 * 32;
constexpr uint32_t MAX_RACE_TIME = 1000 * 32 - 1;
// Car 0's rank index (record 0x400d00 + 0x123). The boot code clears battery RAM and the first
// attract race (the medium course) leaves it alone; the next attract race sets it to 15 and every
// later medium-course race starts from that. SEGA AGES Virtua Racing shows that race from the start.
constexpr uint32_t CAR0_RANK = 0xe23;
constexpr uint8_t CAR0_ATTRACT_RANK = 15;

struct livery_face {
	std::array<glm::vec3, 4> vertices;
	glm::vec3 normal;
	uint32_t texture;
	bool painted;
};

std::vector<livery_face> livery_faces(model1 &machine, uint32_t descriptor)
{
	const auto &rom = machine.polygon_rom();
	const size_t words = rom.size() / 4;
	size_t at = machine.read32(descriptor);
	uint32_t texture = machine.read32(descriptor + 4);
	const auto invalid = [] {
		fprintf(stderr, "VR rival paint: invalid or unterminated body geometry\n");
		std::abort();
	};
	if (at > words || words - at < 6) invalid();
	const auto point = [&](size_t offset) {
		std::array<float, 3> value;
		std::memcpy(value.data(), rom.data() + offset * 4, sizeof value);
		if (!std::all_of(value.begin(), value.end(), [](float v) { return std::isfinite(v); })) invalid();
		return glm::vec3(value[0], value[1], value[2]);
	};
	glm::vec3 old0 = point(at), old1 = point(at + 3);
	std::vector<livery_face> faces;
	for (at += 6; ; at += 10) {
		if (at >= words) invalid();
		uint32_t flags;
		std::memcpy(&flags, rom.data() + at * 4, sizeof flags);
		if (!(flags & 3)) break;
		if (words - at < 10) invalid();
		if (flags & 0x1000) texture++;
		if (texture < 0x40000 || texture >= 0x100000) invalid();
		const glm::vec3 p0 = point(at + 4), p1 = (flags & 3) == 2 ? p0 : point(at + 7);
		const int link = (flags >> 8) & 3;
		const uint16_t pen = machine.texture_word(texture - 0x40000) & 0x3ff;
		glm::vec3 normal = point(at + 1);
		const float length = glm::length(normal);
		if (length > 0) normal /= length;
		faces.push_back({{old1, old0, p0, p1}, normal, texture - 0x40000,
			link != 0 && !(flags & 0x2000) && (car_paint(pen, 0xffff, true) || pen == 0x1e6)});
		if (link == 0 || link == 2) old0 = p0, old1 = p1;
		else if (link == 1) old1 = p0;
		else old0 = p1;
	}
	return faces;
}

float surface_distance_squared(glm::vec3 point, glm::vec3 a, glm::vec3 b, glm::vec3 c)
{
	const glm::vec3 normal = glm::cross(b - a, c - a);
	const float area = glm::dot(normal, normal);
	const glm::vec3 projected = area > 0 ? point - normal * (glm::dot(point - a, normal) / area) : point;
	if (area > 0 && glm::dot(glm::cross(b - a, projected - a), normal) >= 0 &&
		glm::dot(glm::cross(c - b, projected - b), normal) >= 0 &&
		glm::dot(glm::cross(a - c, projected - c), normal) >= 0) {
		const glm::vec3 delta = point - projected;
		return glm::dot(delta, delta);
	}
	float nearest = std::numeric_limits<float>::max();
	for (const auto &[start, end] : std::array<std::pair<glm::vec3, glm::vec3>, 3>{{{a, b}, {b, c}, {c, a}}}) {
		const glm::vec3 edge = end - start;
		const float length = glm::dot(edge, edge);
		const float t = length > 0 ? std::clamp(glm::dot(point - start, edge) / length, 0.0f, 1.0f) : 0;
		const glm::vec3 delta = point - (start + t * edge);
		nearest = std::min(nearest, glm::dot(delta, delta));
	}
	return nearest;
}

std::vector<uint32_t> map_rival_paint(model1 &machine, uint32_t source, uint32_t target)
{
	const auto original = livery_faces(machine, source), detailed = livery_faces(machine, target);
	std::vector<uint32_t> mapping(detailed.size(), UINT32_MAX);
	for (size_t i = 0; i < detailed.size(); i++) {
		const auto &face = detailed[i];
		const uint16_t pen = machine.texture_word(face.texture) & 0x3ff;
		if (!face.painted || (pen != 0x1e6 && pen != 0x13 && pen != 0x1f)) continue;
		const auto &vertices = face.vertices;
		const glm::vec3 center = vertices[2] == vertices[3]
			? (vertices[0] + vertices[1] + vertices[2]) / 3.0f
			: (vertices[0] + vertices[1] + vertices[2] + vertices[3]) * 0.25f;
		// Prefer a matching side of the body; fall back only when that orientation is absent.
		for (bool oriented : {true, false}) {
			float nearest = std::numeric_limits<float>::max();
			for (const auto &candidate : original) {
				if (!candidate.painted || (oriented && glm::dot(face.normal, candidate.normal) < 0.25f)) continue;
				const auto &v = candidate.vertices;
				const float distance = std::min(surface_distance_squared(center, v[0], v[1], v[2]),
					surface_distance_squared(center, v[0], v[2], v[3]));
				if (distance < nearest) {
					nearest = distance;
					mapping[i] = candidate.texture;
				}
			}
			if (mapping[i] != UINT32_MAX) break;
		}
		if (mapping[i] == UINT32_MAX) {
			fprintf(stderr, "VR rival paint: no painted surface for player face %zu\n", i);
			std::abort();
		}
	}
	return mapping;
}

struct rival_paint_mapping {
	uint32_t owner = 0, polygon = 0;
	std::shared_ptr<const std::vector<uint32_t>> faces;
	std::map<std::pair<uint32_t, uint32_t>, std::shared_ptr<const std::vector<uint32_t>>> cache;
};

template <typename Reader>
std::array<float, 12> record_pose(Reader &machine, uint32_t record, const std::array<int, 3> &angles,
	float height, float local_height)
{
	glm::mat3 rotation(1);
	for (int axis = 0; axis < 3; axis++) {
		const int first = 2 - axis, second = (first + 1) % 3;
		const float angle = angles[axis] * (2.0f * 3.14159265358979323846f / 65536.0f);
		const float s = std::sin(angle), c = std::cos(angle);
		const glm::vec3 a = rotation[first], b = rotation[second];
		rotation[first] = c * a - s * b;
		rotation[second] = s * a + c * b;
	}
	auto number = [&](uint32_t offset) { return std::bit_cast<float>(machine.read32(record + offset)); };
	const glm::vec3 position = glm::vec3(number(0x1e), number(0x22) + height, number(0x26)) +
		rotation * glm::vec3(0, local_height, 0);
	std::array<float, 12> transform;
	for (int c = 0; c < 3; c++)
		for (int r = 0; r < 3; r++) transform[c * 3 + r] = rotation[c][r];
	for (int r = 0; r < 3; r++) transform[9 + r] = position[r];
	if (!std::all_of(transform.begin(), transform.end(), [](float v) { return std::isfinite(v); })) {
		fprintf(stderr, "VR draw distance: non-finite pose for record %06x\n", record);
		std::abort();
	}
	return transform;
}

// A TGP matrix in the scenery matrix's space: the commands at 0x12 (translate), 0x13 (scale)
// and 0x14..0x16 (rotate about X, Y and Z), as the TGP program applies them.
struct tgp_matrix
{
	glm::mat3 rotation{1};
	glm::vec3 position{0};

	void translate(float x, float y, float z) { position += rotation * glm::vec3(x, y, z); }
	void scale(float s) { rotation *= s; }
	void rotate(int first, int16_t angle)
	{
		const int second = (first + 1) % 3;
		const float a = angle * (2.0f * 3.14159265358979323846f / 65536.0f);
		const float s = std::sin(a), c = std::cos(a);
		const glm::vec3 u = rotation[first], v = rotation[second];
		rotation[first] = c * u - s * v;
		rotation[second] = s * u + c * v;
	}
	void rotate_x(int16_t angle) { rotate(1, angle); }
	void rotate_y(int16_t angle) { rotate(2, angle); }
	void rotate_z(int16_t angle) { rotate(0, angle); }
	std::array<float, 12> transform() const
	{
		std::array<float, 12> t;
		for (int c = 0; c < 3; c++)
			for (int r = 0; r < 3; r++) t[c * 3 + r] = rotation[c][r];
		for (int r = 0; r < 3; r++) t[9 + r] = position[r];
		return t;
	}
};

constexpr std::array<uint32_t, 4> ROAD_WHEELS{0x2e05d0, 0x2e05f0, 0x2e05c0, 0x2e05e0};

uint32_t rom_word(model1 &machine, uint32_t address, uint32_t bytes)
{
	if (address > 0x1000000 - bytes ||
		!((address < 0x300000 && address + bytes <= 0x300000) || address >= 0xf80000)) {
		fprintf(stderr, "VR draw distance: invalid scenery ROM address %08x\n", address);
		std::abort();
	}
	v60_bus &bus = machine;
	return bus.read32(address);
}

float rom_float(model1 &machine, uint32_t address) { return std::bit_cast<float>(rom_word(machine, address, 4)); }

bool rival_wheel_group(model1 &machine, uint32_t polygon)
{
	for (uint32_t i = 0; i < 8; ++i) {
		const uint32_t descriptor = rom_word(machine, 0xff13b9 + i * 4, 4);
		if (polygon == rom_word(machine, descriptor, 8)) return true;
	}
	return false;
}

std::vector<render_object> rival_road_wheels(model1 &machine, uint32_t owner)
{
	std::vector<render_object> parts;
	const int16_t steer = int16_t(-int32_t(int16_t(machine.read16(owner + 0x162))) * 2);
	const int16_t spin = int16_t(machine.read16(owner + 0xb4));
	const bool damaged = machine.read16(owner + 0x191) != 0;
	tgp_matrix base;
	base.rotate_x(int16_t(-int32_t(int16_t(machine.read16(owner + 0xe5)))));
	base.rotate_z(int16_t(-int32_t(int16_t(machine.read16(owner + 0xe9)))));
	for (int wheel = 0; wheel < 4; ++wheel) {
		if (damaged && (machine.read32(owner) & (1u << (20 - wheel)))) continue;
		auto pose = base;
		const uint32_t offset = 0xfd3856 + wheel * 12;
		pose.translate(rom_float(machine, offset), rom_float(machine, offset + 4), rom_float(machine, offset + 8));
		if (wheel < 2) pose.rotate_y(steer);
		pose.rotate_x(spin);
		if (wheel >= 2 && !damaged) pose.rotation[0] *= 1.2f;
		const uint32_t descriptor = ROAD_WHEELS[wheel];
		parts.push_back({rom_word(machine, descriptor + 4, 4), rom_word(machine, descriptor, 8),
			0, owner, pose.transform()});
	}
	return parts;
}

bool replay_human_driver(model1 &machine, uint32_t owner)
{
	const unsigned driver = machine.read8(owner + 4);
	return owner == machine.read32(0x501320) ||
		(driver < 8 && (machine.read8(0x40d833) & (1u << driver)));
}

float replay_car_distance(model1 &machine, uint32_t owner)
{
	const float distance = std::bit_cast<float>(machine.read32(owner + 0x44));
	if (!std::isfinite(distance)) {
		fprintf(stderr, "VR replay cockpit: non-finite AI speed for car %06x\n", owner);
		std::abort();
	}
	return distance;
}

int16_t replay_cockpit_turn(model1 &machine, uint32_t owner)
{
	if (owner == machine.read32(0x501320))
		return int16_t(machine.read32(0x501060) << 7);
	if (replay_human_driver(machine, owner)) {
		const int32_t input = int16_t(machine.read16(owner + 0x10d)) >> 8;
		return int16_t(uint32_t(input) << 7);
	}

	// FEAA03 retains the previous AI heading in 4E (with E7's body offset).
	const float distance = replay_car_distance(machine, owner);
	if (distance == 0) return 0;
	constexpr float radians = 2.0f * 3.14159265358979323846f / 65536.0f;
	const float yaw = int16_t(machine.read16(owner + 0x2c) - machine.read16(owner + 0x4e) +
		machine.read16(owner + 0xe7)) * radians;
	const float wheelbase = rom_float(machine, 0xfd385e) - rom_float(machine, 0xfd3876);
	// AI has no wheel input: estimate curvature, using the native nominal 4:1 wheel ratio.
	const float turn = -4 * std::atan(wheelbase * yaw / distance) / radians;
	return int16_t(std::lround(std::clamp(turn, -16384.0f, 16256.0f)));
}

int32_t replay_cockpit_rpm(model1 &machine, uint32_t owner)
{
	if (replay_human_driver(machine, owner)) return int32_t(machine.read32(owner + 0x15e));
	// AI has no engine simulation. Estimate RPM via FED240's speed conversion and
	// FEDACA's automatic upshift thresholds, independently for each recorded scene.
	const float distance = std::fabs(replay_car_distance(machine, owner));
	float rpm = 0;
	for (uint32_t gear = 0; gear < 7; ++gear) {
		rpm = distance * rom_float(machine, 0xfd37ba + gear * 4) * 954.93f;
		if (rpm <= int32_t(rom_word(machine, 0xfd37f2 + gear * 4, 4))) break;
	}
	return int32_t(std::clamp(rpm, 0.0f, 18000.0f));
}

// List-time RAM inputs; camera tables and model descriptors remain in the installed ROMs.
struct camera_input_range { uint32_t address, size; };
constexpr std::array<camera_input_range, 9> camera_car_inputs{{
	{0, 4}, {0x1e, 0x12}, {0x40, 4}, {0x4c, 10}, {0x56, 1},
	{0x6c, 1}, {0x6e, 2}, {0xa6, 6}, {0x1b8, 2},
}};
constexpr std::array<camera_input_range, 6> camera_global_inputs{{
	{0x501120, 4}, {0x501320, 4}, {0x50140a, 2}, {0x501934, 1},
	{0x501b00, 48}, {0x40dc8b, 1},
}};
constexpr uint32_t camera_car_base = 0x400d00, camera_car_stride = 0x280, camera_car_count = 16;
constexpr size_t camera_car_input_size = [] {
	size_t size = 0;
	for (const auto &range : camera_car_inputs) size += range.size;
	return size;
}();
constexpr size_t camera_input_size = [] {
	size_t size = camera_car_count * camera_car_input_size;
	for (const auto &range : camera_global_inputs) size += range.size;
	return size;
}();

std::vector<uint8_t> capture_replay_camera_inputs(model1 &machine)
{
	std::vector<uint8_t> inputs;
	inputs.reserve(camera_input_size);
	auto capture = [&](uint32_t base, const auto &ranges) {
		for (const auto &range : ranges)
			for (uint32_t i = 0; i < range.size; ++i) inputs.push_back(machine.read8(base + range.address + i));
	};
	for (uint32_t car = 0; car < camera_car_count; ++car)
		capture(camera_car_base + car * camera_car_stride, camera_car_inputs);
	capture(0, camera_global_inputs);
	return inputs;
}

struct camera_input_reader {
	model1 &machine;
	const std::vector<uint8_t> *inputs;

	uint8_t read8(uint32_t address) const
	{
		if (!inputs) return machine.read8(address);
		size_t offset = 0;
		auto find = [&](uint32_t relative, const auto &ranges) -> std::optional<uint8_t> {
			for (const auto &range : ranges) {
				if (relative >= range.address && relative - range.address < range.size)
					return (*inputs)[offset + relative - range.address];
				offset += range.size;
			}
			return std::nullopt;
		};
		if (address >= camera_car_base && address < camera_car_base + camera_car_count * camera_car_stride) {
			const uint32_t relative = address - camera_car_base;
			offset = (relative / camera_car_stride) * camera_car_input_size;
			if (auto value = find(relative % camera_car_stride, camera_car_inputs)) return *value;
		} else {
			offset = camera_car_count * camera_car_input_size;
			if (auto value = find(address, camera_global_inputs)) return *value;
		}
		fprintf(stderr, "VR replay camera input missing for address %06x\n", address);
		std::abort();
	}
	uint16_t read16(uint32_t address) const
	{
		if (!inputs) return machine.read16(address);
		return uint16_t(read8(address) | uint16_t(read8(address + 1)) << 8);
	}
	uint32_t read32(uint32_t address) const
	{
		if (!inputs) return machine.read32(address);
		return uint32_t(read16(address)) | uint32_t(read16(address + 2)) << 16;
	}
};

std::vector<game::replay_camera_rig> replay_camera_rigs(model1 &machine, const std::vector<uint8_t> *inputs = nullptr)
{
	camera_input_reader input{machine, inputs};
	auto turn_values = [](const glm::mat3 &m) {
		std::array<float, 9> t;
		for (int c = 0; c < 3; c++)
			for (int r = 0; r < 3; r++) t[c * 3 + r] = m[c][r];
		return t;
	};
	std::vector<game::replay_camera_rig> rigs;
	for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280) {
		if (!(input.read32(car) & 0x80000000)) continue;
		auto angle = [&](uint32_t at) { return int16_t(input.read16(car + at)); };
		auto number = [&](uint32_t at) { return std::bit_cast<float>(input.read32(car + at)); };
		const bool player = car == input.read32(0x501320);
		const float height = number(0x52);
		tgp_matrix body;
		body.rotate_y(int16_t(angle(0x4e) + (player ? 0 : angle(0x6e))));
		if (player && input.read8(car + 0x6c)) {
			body.translate(0, 0, 0.7f);
			body.rotate_y(angle(0x6e));
			body.translate(0, 0, -0.7f);
		}
		body.translate(0, height, 0);
		body.rotate_x(angle(0x4c));
		body.rotate_z(angle(0x50));
		const int drift_pitch = input.read32(0x501120) & 0x40000a8 ? 0 : int(16384 * number(0x40));
		const int16_t pitch = int16_t(0x800 - angle(0x2a) - drift_pitch);
		const int16_t sky_pitch = angle(input.read8(car + 0x56) ? 0x2a : 0x4c);
		const int sky_height = input.read16(0x50140a) & 0x3ff;
		// Native views share a sky pitch; retain the player's already-written, pipelined height.
		const float sky_y = player ? float(sky_height >= 512 ? sky_height - 1024 : sky_height) :
			-384 * std::sin(sky_pitch * (2.0f * 3.14159265358979323846f / 65536.0f));
		game::replay_camera_rig rig{car, {}};
		rig.eye_turns.emplace();
		if (!player) {
			const auto world = record_pose(input, car, {
				int16_t(angle(0x4e) + angle(0x6e)), angle(0x4c), angle(0x50)
			}, height, 0);
			std::array<float, 12> camera;
			for (int i = 0; i < 12; ++i) camera[i] = std::bit_cast<float>(input.read32(0x501b00 + i * 4));
			auto &anchor = rig.anchor.emplace();
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r)
					anchor[c * 3 + r] = camera[r] * world[c * 3] +
						camera[3 + r] * world[c * 3 + 1] + camera[6 + r] * world[c * 3 + 2];
			for (int r = 0; r < 3; ++r)
				anchor[9 + r] = camera[9 + r] + camera[r] * world[9] +
					camera[3 + r] * world[10] + camera[6 + r] * world[11];
			const uint32_t descriptor = input.read32(car + 0xa8);
			rig.polygon = rom_word(machine, descriptor, 8);
			rig.texture = rom_word(machine, descriptor + 4, 4);
		}
		for (int view = 0; view < 4; ++view) {
			const float y = rom_float(machine, 0xff15c6 + view * 12) - 0.6f - height;
			const float z = rom_float(machine, 0xff15ca + view * 12) + 4.4f;
			const int16_t yaw = int16_t(view == 1 ? angle(0x4e) + angle(0x6e) :
				angle(0x2c) + angle(0x1b8));
			tgp_matrix forward;
			forward.rotate_x(pitch);
			forward.rotate_z(int16_t(-int(angle(0x2e))));
			forward.rotate_y(int16_t(-int(yaw)));
			for (int rear = 0; rear < 2; ++rear) {
				auto camera = forward;
				if (rear) camera.rotate_y(int16_t(0x8000));
				// FEF755 applies the camera offset in view space, before the world transform.
				const glm::vec3 offset = rear && view == 1 ?
					camera.rotation * glm::inverse(forward.rotation) * glm::vec3(0, y, z) : glm::vec3(0, y, z);
				camera.position = offset + camera.rotation * body.position;
				const int index = view + rear * game::replay_camera_rig::VIEW_COUNT;
				(*rig.eye_turns)[index] = turn_values(camera.rotation);
				camera.rotation *= body.rotation;
				rig.views[index] = camera.transform();
				rig.sky_scroll[index] = {uint16_t(yaw + rear * 0x8000) / 32.0f, sky_y};
			}
		}
		const glm::vec3 origin(number(0x1e), number(0x22), number(0x26));
		// FF0605 selects fixed cameras by course and the followed car's road section.
		const uint32_t table = rom_word(machine, 0xfd59ad + input.read8(0x501934) * 4, 4);
		uint32_t trackside = 0;
		const int section = angle(0xa6);
		for (int i = 0; i < machine.read8(table); ++i) {
			const uint32_t entry = table + 1 + i * 16;
			if (section >= int16_t(machine.read16(entry + 12)) &&
				section <= int16_t(machine.read16(entry + 14))) {
				trackside = entry;
				break;
			}
		}
		for (int view = 4; view < game::replay_camera_rig::VIEW_COUNT; ++view) {
			const uint32_t entry = view == 5 ? trackside : 0;
			glm::vec3 eye = origin + glm::vec3(0, 32, 0);
			const glm::vec3 target = origin;
			float magnification = 1;
			if (entry) {
				eye = {rom_float(machine, entry), rom_float(machine, entry + 4), rom_float(machine, entry + 8)};
				const float distance = glm::length(target - eye);
				// FEE6DE raises the eye with distance and adjusts the native 70-unit projection.
				magnification = std::clamp(distance * 0.09f, 0.1f, 20.0f);
				eye.y += std::clamp(distance / 30.0f, 0.0f, 5.0f);
			}
			for (int rear = 0; rear < 2; ++rear) {
				auto position = eye;
				if (rear) {
					position.x = 2 * origin.x - position.x;
					position.z = 2 * origin.z - position.z;
				}
				const glm::vec3 direction = target - position;
				const float horizontal = std::hypot(direction.x, direction.z);
				constexpr float radians_to_native = 65536.0f / (2.0f * 3.14159265358979323846f);
				const int16_t yaw = entry ? int16_t(std::atan2(direction.x, direction.z) * radians_to_native) :
					int16_t(rear ? 0x8000 : 0);
				const int16_t pitch = int16_t(std::atan2(-direction.y, horizontal) * radians_to_native);
				tgp_matrix camera;
				camera.rotate_x(pitch);
				camera.rotate_y(yaw);
				if (entry) camera.position = camera.rotation * (origin + body.position - position);
				else {
					// Mode 1 applies the helicopter offset before the followed car's track frame.
					camera.position = camera.rotation * glm::vec3(0, -32, 0);
					camera.rotate_x(int16_t(-int(angle(0x2a))));
					camera.rotate_z(int16_t(-int(angle(0x2e))));
					camera.rotate_y(int16_t(-int(angle(0x2c))));
					camera.position += camera.rotation * body.position;
				}
				const int index = view + rear * game::replay_camera_rig::VIEW_COUNT;
				(*rig.eye_turns)[index] = turn_values(camera.rotation);
				camera.rotation *= body.rotation;
				rig.views[index] = camera.transform();
				const uint16_t sky_yaw = entry ? uint16_t(-int(yaw)) : uint16_t(angle(0x2c) + rear * 0x8000);
				rig.sky_scroll[index] = {sky_yaw / 32.0f,
					-256 * std::sin((0x800 - pitch) / radians_to_native)};
				const float zoom = rom_float(machine, 0xff9e26) * magnification;
				rig.zoom[index] = {zoom * (input.read8(0x40dc8b) == 1 ? 0.75f : 1.0f), zoom};
				rig.cut[index] = entry;
			}
		}
		rigs.push_back(rig);
	}
	return rigs;
}

// The animated props whose handlers test a visibility mask first, at handler + 0F.
struct animated_prop { uint32_t handler, mask; };
constexpr std::array<animated_prop, 14> ANIMATED_PROPS{ {
	{ 0xffaab5, 0x501ac0 },   // light pole
	{ 0xffabd1, 0x501aa0 },   // prop with a pass-by sound
	{ 0xffb0dc, 0x501ac0 },   // start/goal banner
	{ 0xffb56f, 0x501aa0 },   // Expert roadside advertisement
	{ 0xffb66a, 0x501ac0 },   // building beside the windmill
	{ 0xffb75a, 0x501ac0 },   // windmill
	{ 0xffbf6c, 0x501aa0 },   // Acropolis sailboats
	{ 0xffc1a3, 0x501aa0 },   // flag
	{ 0xffd0d3, 0x501ac0 },   // Big Forest arrow board
	{ 0xffd635, 0x501aa0 },   // roller coaster
	{ 0xffd76b, 0x501aa0 },   // Bay Bridge rides
	{ 0xffd919, 0x501aa0 },
	{ 0xffdaab, 0x501aa0 },
	{ 0xffdc3e, 0x501ac0 },   // tall palm
} };
constexpr uint32_t RIDES_ENABLED = 0x501a35;

const animated_prop *find_animated_prop(uint32_t handler)
{
	for (const auto &prop : ANIMATED_PROPS)
		if (prop.handler == handler) return &prop;
	return nullptr;
}

void prepare_scenery(model1 &machine, gameplay_state &state)
{
	const auto &ram = machine.work_ram();
	const int count = ram[SCENERY_COUNT];
	if (count > 25) {
		fprintf(stderr, "VR draw distance: invalid scenery count %d\n", count);
		std::abort();
	}
	state.scenery_selected.fill(false);
	for (int i = 0; i < count; i++) {
		const int cell = ram[SCENERY_COUNT + 1 + i];
		if (state.scenery_selected[cell]) {
			fprintf(stderr, "VR draw distance: duplicate scenery cell %d\n", cell);
			std::abort();
		}
		state.scenery_selected[cell] = true;
	}
	const uint32_t center = machine.cpu().reg(21);
	if (center >= 256) {
		fprintf(stderr, "VR draw distance: invalid camera cell %u\n", center);
		std::abort();
	}
	state.nearby_scenery.fill(0);
	for (int dy = -2; dy <= 2; dy++)
		for (int dx = -2; dx <= 2; dx++) {
			const int x = int(center & 15) + dx, y = int(center >> 4) + dy;
			if (x < 0 || x >= 16 || y < 0 || y >= 16) continue;
			const int cell = y * 16 + x;
			state.nearby_scenery[cell / 32] |= 1u << (cell % 32);
		}
	state.scenery_pending = true;
	state.gated_props.swap(state.prop_gates);
	state.prop_gates.clear();
}

bool supplement_cell(const gameplay_state &state, int cell)
{
	return state.extended_draw_distance || (state.nearby_scenery[cell / 32] & (1u << (cell % 32)));
}

// FEFB8F's parts reach FF8500 through FF84A2 with the car in R19: the one-piece model (FEFC36)
// or the shadow, body and wheels (FEFC9E, FEFCE0, FEFD12). The cars' loops test the mask first.
void note_listed_car(model1 &machine, gameplay_state &state)
{
	if (machine.cpu().pc() != 0xff8500) return;
	const uint32_t caller = machine.read32(machine.cpu().reg(31));
	if (caller != 0xfefc3c && caller != 0xfefca4 && caller != 0xfefce6 && caller != 0xfefd18) return;
	const uint32_t car = machine.cpu().reg(19);
	if (car < 0x400d00 || car > 0x403280 || (car - 0x400d00) % 0x280) {
		fprintf(stderr, "VR draw distance: invalid drawn car record %06x\n", car);
		std::abort();
	}
	state.listed_cars[(car - 0x400d00) / 0x280] = true;
	state.car_pass_seen = true;
}

std::vector<render_object> scenery_objects(model1 &machine, gameplay_state &state)
{
	if ((!state.extended_draw_distance && !machine.rear_view()) || !state.scenery_pending || machine.cpu().pc() != 0xff8500) return {};
	v60_bus &bus = machine;
	if (bus.read32(machine.cpu().reg(31)) != 0xff846f) return {};
	state.scenery_pending = false;
	std::vector<render_object> objects;
	const uint32_t table = bus.read32(0x501948);
	auto read_rom = [&](uint32_t address, uint32_t bytes) { return rom_word(machine, address, bytes); };
	read_rom(table, 256 * 4);
	auto visit_cell = [&](int cell, auto visit) {
		uint32_t record = read_rom(table + uint32_t(cell) * 4, 4);
		if (!record || record == 0xffffffff) return;
		for (int guard = 0; ; guard++, record += 12) {
			if (guard == 4096) {
				fprintf(stderr, "VR draw distance: unterminated scenery cell %d\n", cell);
				std::abort();
			}
			const uint32_t polygon = read_rom(record, 4);
			if (!polygon) break;
			read_rom(record, 12);
			if (polygon >= machine.polygon_rom().size() / 4) {
				fprintf(stderr, "VR draw distance: invalid scenery polygon %08x in cell %d\n", polygon, cell);
				std::abort();
			}
			visit(record, polygon);
		}
	};
	// FF84A2 tests the cumulative budget before each cell, not each object. Full distance
	// always admits the first cell to supply this matrix, even if cars exhausted the budget.
	std::array<bool, 256> submitted{};
	uint32_t consumed = bus.read32(0x5011a0);
	const uint32_t budget = bus.read32(0x5011b0);
	const bool unlimited = !state.lod;
	const auto &ram = machine.work_ram();
	for (int i = 0; i < ram[SCENERY_COUNT]; i++) {
		const int cell = ram[SCENERY_COUNT + 1 + i];
		if (i && !unlimited && int32_t(consumed) > int32_t(budget)) continue;
		submitted[cell] = true;
		visit_cell(cell, [&](uint32_t record, uint32_t) { consumed += bus.read32(record + 8); });
	}
	std::array<std::pair<int, uint8_t>, 256> cells;
	const int center = int(machine.cpu().reg(22));
	if (center < 0 || center > 255) {
		fprintf(stderr, "VR draw distance: invalid anchor cell %d\n", center);
		std::abort();
	}
	for (int cell = 0; cell < 256; cell++) {
		const int dx = (cell & 15) - (center & 15), dy = (cell >> 4) - (center >> 4);
		cells[cell] = { dx * dx + dy * dy, uint8_t(cell) };
	}
	std::sort(cells.begin(), cells.end());
	for (const auto &[distance, cell] : cells) {
		if (submitted[cell] || !supplement_cell(state, cell)) continue;
		visit_cell(cell, [&](uint32_t record, uint32_t polygon) {
			objects.push_back({ bus.read32(record + 4), polygon, 0 });
		});
	}
	// FEFB8F's car outside the arcade's cell mask. Do not admit it through the CPU's drawing
	// loop: that changes the race's timing. With car LOD off, it is FEFC3F's full-detail car,
	// as the arcade draws every other car then (else a replay camera beside a car crossing the
	// live camera's mask saw it switch models); with LOD on, the distant one-piece model.
	if (ram[0x1138] == 0x03 || ram[0x1138] == 0x14) {
		for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280) {
			if (!(machine.read32(car) & 0x80000000) || car == machine.read32(0x501320)) continue;
			const uint32_t cell = machine.read16(car + 0x34);
			if (cell >= 256) {
				fprintf(stderr, "VR draw distance: invalid car cell %u for record %06x\n", cell, car);
				std::abort();
			}
			if (!supplement_cell(state, cell)) continue;
			// (the cars this list already has, not the mask: FF7C40 rebuilt it after the car pass,
			// and a car crossing a cell edge was drawn by both, or for a list by neither)
			if (state.listed_cars[(car - 0x400d00) / 0x280]) continue;
			if (!state.car_pass_seen && (machine.read32(0x501ac0 + cell / 32 * 4) & (1u << (cell % 32)))) continue;
			auto number = [&](uint32_t offset) { return std::bit_cast<float>(machine.read32(car + offset)); };
			auto angle = [&](uint32_t offset) { return int16_t(machine.read16(car + offset)); };
			const int yaw = int16_t(machine.read16(car + 0x4e) + machine.read16(car + 0x6e));
			auto add = [&](uint32_t list, const std::array<float, 12> &transform, uint64_t part) {
				const uint32_t polygon = read_rom(list, 12);
				if (!polygon || polygon >= machine.polygon_rom().size() / 4) {
					fprintf(stderr, "VR draw distance: invalid car polygon %08x for record %06x\n", polygon, car);
					std::abort();
				}
				objects.push_back({ read_rom(list + 4, 4), polygon, 0, car, transform, 1, {}, (uint64_t(car) << 2) | part });
			};
			const auto body = record_pose(machine, car, { yaw, angle(0x4c), angle(0x50) }, number(0x52), 0);
			if (state.lod) {
				add(machine.read32(car + 0xa8), body, 0);
				continue;
			}
			// FEFC3F: the shadow in the track's plane, foreshortened by the car's own pitch and roll
			auto shadow = record_pose(machine, car, { yaw, angle(0x2a), angle(0x2e) }, 0, 0);
			const float turn = 2.0f * 3.14159265358979323846f / 65536.0f;
			for (int r = 0; r < 3; r++) {
				shadow[r] *= std::cos(angle(0x50) * turn);
				shadow[6 + r] *= std::cos(angle(0x4c) * turn);
			}
			add(0x2e06a0, shadow, 1);
			add(machine.read32(car + 0xac), body, 0);
			const uint32_t wheels = read_rom(0xff13b9 + ((machine.read16(car + 0xb4) >> 1) & 7) * 4, 4);
			add(wheels, record_pose(machine, car, { yaw, angle(0x4c), angle(0x50) }, number(0x52), -0.15f), 2);
		}
	}
	// These visibility gates also control collision handling. Full draws saved poses throughout
	// instead of switching drawing paths at the mask or running extra collision logic.
	const uint32_t end = machine.read32(0x501368);
	if (end && (end < 0x407900 || end > 0x410000 || (end - 0x407900) % 0x80)) {
		fprintf(stderr, "VR draw distance: invalid scenery records end %06x\n", end);
		std::abort();
	}
	for (uint32_t record = 0x407900; record < end; record += 0x80) {
		// FE1C09 skips inactive records, whose old course's handler and pose may remain.
		if (!(machine.read32(record) & 0x80000000)) continue;
		const uint32_t handler = machine.read32(record + 0xa);
		if (handler != 0xffcc7d && handler != 0xffd2d8 &&
			!(state.extended_draw_distance && (handler == 0xffc380 || handler == 0xffacf0))) continue;
		const uint32_t cell = machine.read16(record + 0x34);
		if (cell >= 256) {
			fprintf(stderr, "VR draw distance: invalid trackside object cell %u\n", cell);
			std::abort();
		}
		if (!supplement_cell(state, cell)) continue;
		if (!state.extended_draw_distance &&
			(machine.read32(0x501ac0 + cell / 32 * 4) & (1u << (cell % 32)))) continue;
		auto number = [&](uint32_t offset) { return std::bit_cast<float>(machine.read32(record + offset)); };
		if (handler == 0xffacf0) {
			const uint32_t list = machine.read32(record + 0x18);
			const auto pose = record_pose(machine, record, {0, int16_t(machine.read16(record + 0x2e)), 0}, 0, 0);
			objects.push_back({read_rom(list + 4, 4), read_rom(list, 12), 0,
				record, pose, 1, {}, uint64_t(record) << 2});
			continue;
		}
		if (handler == 0xffc380) {
			const int count = machine.read8(record + 0x5a);
			if (count > 3) {
				fprintf(stderr, "VR draw distance: invalid cow count %d for record %06x\n", count, record);
				std::abort();
			}
			if (!count) continue;
			const int yaw = int16_t(machine.read16(record + 0x2c));
			const auto base = record_pose(machine, record, {
				int16_t(yaw + 0x8000), int16_t(machine.read16(record + 0x2a)), 0
			}, 0, 0);
			const uint32_t list = read_rom(0xfd9503 + (machine.read16(record + 0x4a) & 15) * 4, 4);
			const uint32_t polygon = read_rom(list, 12), texture = read_rom(list + 4, 4);
			// FFC744 scales the last cow in each group from its saved age.
			const float calf_scale = (uint8_t(machine.read8(record + 0x5b) - 1) + 76.5f) / 331.5f;
			for (int i = 0; i < count; i++) {
				auto pose = base;
				if (count > 1) {
					const int offset = std::array<int, 3>{0xd556, 0x2aaa, 0x8000}[i];
					const float angle = int16_t(-yaw - offset) * (2.0f * 3.14159265358979323846f / 65536.0f);
					pose[9] += 2 * std::sin(angle);
					pose[11] += 2 * std::cos(angle);
				}
				if (i == count - 1)
					for (int k = 0; k < 9; k++) pose[k] *= calf_scale;
				objects.push_back({ texture, polygon, 0, record, pose,
					1, {}, (uint64_t(record) << 2) | uint64_t(i) });
			}
			continue;
		}
		if (handler == 0xffd2d8) {
			const int yaw = int16_t(machine.read16(record + 0x2c));
			const int roll = int16_t(machine.read16(record + 0x2e));
			const auto base = record_pose(machine, record, { yaw, 0, 0 }, 0, 0);
			auto arm = record_pose(machine, record, { yaw, 0, roll }, 0, 0);
			for (int axis = 0; axis < 3; axis++)
				arm[9 + axis] += number(0x4c) * base[3 + axis] - 0.2f * base[6 + axis];
			const uint32_t base_list = machine.read32(record + 0x44);
			const uint32_t arm_list = machine.read32(record + 0x18);
			objects.push_back({ read_rom(base_list + 4, 4), read_rom(base_list, 12), 0,
				record, base, 1, {}, (uint64_t(record) << 2) | 1 });
			objects.push_back({ read_rom(arm_list + 4, 4), read_rom(arm_list, 12), 0,
				record, arm, 1, {}, (uint64_t(record) << 2) | 2 });
			continue;
		}
		const auto transform = record_pose(machine, record, {
			int16_t(machine.read16(record + 0x2c)), int16_t(machine.read16(record + 0x2a)),
			int16_t(machine.read16(record + 0x2e))
		}, number(0x5e), number(0x67));
		const uint32_t list = machine.read32(record + 0x4c);
		objects.push_back({ read_rom(list + 4, 4), read_rom(list, 12), 0, record, transform,
			1, {}, uint64_t(record) << 2 });
	}
	// Animated props that their gate culled in this update. The CPU does not run their drawing
	// code, so their animation stays where it stopped. Running that code would also advance it.
	for (const auto &[record, visible] : state.gated_props) {
		if (visible) continue;
		const animated_prop *prop = find_animated_prop(machine.read32(record + 0xa));
		if (!prop) continue;
		const uint32_t cell = machine.read16(record + 0x34);
		if (cell >= 256) {
			fprintf(stderr, "VR draw distance: invalid animated scenery cell %u\n", cell);
			std::abort();
		}
		if (!supplement_cell(state, int(cell))) continue;
		const bool ride = prop->handler == 0xffd635 || prop->handler == 0xffd76b ||
			prop->handler == 0xffd919 || prop->handler == 0xffdaab;
		if (ride && !machine.read8(RIDES_ENABLED)) continue;
		for (auto &object : animated_prop_objects(machine, record)) objects.push_back(std::move(object));
	}
	state.gated_props.clear();
	return objects;
}
}

bool single_player_cheats_available(model1 &machine)
{
	return !machine.link() || machine.link_single_racer();
}

std::optional<completed_race_result> completed_race_result_for(model1 &machine)
{
	if (machine.read8(0x501138) != 0x19) return std::nullopt;
	const uint32_t car = machine.read32(0x501320);
	if (car < 0x400d00 || car > 0x403280 || (car - 0x400d00) % 0x280) return std::nullopt;
	const uint8_t course = machine.read8(0x501934);
	const uint8_t laps = machine.read8(0x5011a4);
	const uint32_t total = machine.read32(0x501168);
	if (course > 2 || !laps || laps > 20 || machine.read8(car + 0x70) != laps || !total)
		return std::nullopt;
	uint32_t best = UINT32_MAX;
	uint64_t sum = 0;
	for (uint32_t lap = 0; lap < laps; ++lap) {
		const uint32_t ticks = machine.read32(0x501b80 + 4 * lap);
		if (!ticks) return std::nullopt;
		best = std::min(best, ticks);
		sum += ticks;
	}
	if (sum > total) return std::nullopt;
	return completed_race_result{course, laps, best, total};
}

gameplay_callbacks create_gameplay(model1 &machine)
{
	gameplay_callbacks callbacks;
	auto state = std::make_shared<gameplay_state>();
	// object_model and object run consecutively for each submitted model.
	auto rival_paint = std::make_shared<rival_paint_mapping>();
	callbacks.state = state;
	callbacks.supported_cheats = PASS_THROUGH_RIVALS | EXTEND_TIME;
	callbacks.tile_cache = [](int, bool) { return tile_cache_policy::revision; };
	callbacks.reset = [&machine, state] {
		machine.set_rear_view(false);
		state->cheats = 0;
		state->scenery_pending = false;
		state->nearby_scenery.fill(0);
		state->prop_gates.clear();
		state->gated_props.clear();
		state->attract_rank_pending = true;
		state->observed_racers = 0;
		state->replay_sky.reset();
	};
	callbacks.observe = [&machine, state](model1 *source) {
		state->observed_racers = 0;
		if (!source || !machine.link() || machine.link()->read(2) != 0 ||
			machine.work_ram()[0x1138] != 0x14 || source->work_ram()[0x1138] != 0x14 ||
			machine.read8(0x501934) != source->read8(0x501934)) return;
		if (source->title() != machine.title() || !source->link()) {
			fprintf(stderr, "VR Live Monitor: race source must be the linked master\n");
			std::abort();
		}
		// Reset preserves race RAM while clearing the communication board and its cabinet ID.
		if (!machine.link()->ready() || !source->link()->ready()) return;
		if (source->link()->read(2) != 1) {
			fprintf(stderr, "VR Live Monitor: race source must be the linked master\n");
			std::abort();
		}
		const int racers = source->link()->read(3);
		if (racers < 1 || racers > 4) {
			fprintf(stderr, "VR Live Monitor: invalid racer count %d\n", racers);
			std::abort();
		}
		for (int i = racers; i < 16; i++) {
			const uint32_t car = 0x400d00 + uint32_t(i) * 0x280;
			if (source->read8(car + 4) != machine.read8(car + 4)) {
				fprintf(stderr, "VR Live Monitor: master/observer AI identity mismatch at %06x\n", car);
				std::abort();
			}
			state->observed_cars[i].flags = source->read32(car);
			std::copy_n(source->nvram().begin() + car - 0x400000 + 0x14,
				state->observed_cars[i].race.size(), state->observed_cars[i].race.begin());
		}
		state->observed_racers = racers;
	};
	callbacks.read_pc_first = callbacks.read_pc_last = 0xfedd6b;
	callbacks.read_value = [&machine, state](uint32_t, uint32_t address, uint16_t value) {
		if (!state->observed_racers || machine.work_ram()[0x1138] != 0x14) return value;
		const uint32_t car = machine.cpu().reg(25);
		if (address != car + 0x34 || car < 0x400d00 || car > 0x403280 || (car - 0x400d00) % 0x280)
			return value;
		const int index = int((car - 0x400d00) / 0x280);
		if (index < state->observed_racers) return value;
		const auto &snapshot = state->observed_cars[index];
		// FEDD6B runs after AI physics, before FF7B6D builds its pose and FEAB31 updates
		// lap state. Preserve this cabinet's ID, list links, handler and camera (04..13),
		// and the non-AI animation state following the physics/presentation prefix.
		// AI slots have the same ordering on the master and observer, unlike a slave.
		machine.write32(car, snapshot.flags);
		std::copy(snapshot.race.begin(), snapshot.race.end(), machine.nvram().begin() + car - 0x400000 + 0x14);
		const size_t offset = 0x34 - 0x14;
		return uint16_t(snapshot.race[offset] | uint16_t(snapshot.race[offset + 1]) << 8);
	};
	callbacks.frame_end = [&machine, state] {
		if (state->attract_rank_pending) {
			state->attract_rank_pending = false;
			if (machine.nvram()[CAR0_RANK] == 0) machine.nvram()[CAR0_RANK] = CAR0_ATTRACT_RANK;
		}
		const uint8_t phase = machine.work_ram()[0x1138];
		if (!state->standalone_car_color || (phase != 0x12 && phase != 0x14) ||
			machine.read8(0x40dc8c) != 0) return;
		const uint32_t color = machine.read8(0x40dca2);
		if (!color) return;   // Preserve the original standalone red model.
		const uint32_t player = machine.read32(0x501320);
		if (color >= 8 || player < 0x400d00 || player > 0x403280 || (player - 0x400d00) % 0x280) {
			fprintf(stderr, "VR: invalid standalone livery color %u or player record %06x\n", color, player);
			std::abort();
		}
		// FE8A91 uses fixed standalone models. Copy only the five rendering pointers from the
		// arcade's colored-model table (FE8DE9); never change car IDs, track or handling fields.
		const uint32_t table = 0xfcd195 + color * 32;
		for (const auto &[field, entry] : std::array<std::pair<uint32_t, uint32_t>, 5>{ {
			{ 0x18, 4 }, { 0xac, 0 }, { 0xa2, 8 }, { 0xa8, 12 }, { 0xb0, 16 }
		} })
			machine.write32(player + field, machine.read32(table + entry));
	};
	callbacks.work_ram_watch = 0x500000 + SCENERY_COUNT;
	callbacks.work_ram_written = [&machine, state](uint16_t mask) {
		if ((mask & 0xff) && machine.cpu().pc() == SCENERY_READY_PC)
			prepare_scenery(machine, *state);
	};
	callbacks.work_ram_watch_extra = RACE_TIME + 2;
	callbacks.work_ram_written_extra = [&machine, state](uint16_t mask) {
		const uint32_t pc = machine.cpu().pc();
		const uint8_t phase = machine.work_ram()[0x1138];
		if (mask != 0xffff || !(state->cheats & EXTEND_TIME) ||
			!single_player_cheats_available(machine) ||
			!((pc == 0xfe401a && phase == 0x11) || (pc == 0xfea426 && phase == 0x14))) return;
		if (pc == 0xfea426 &&
			(machine.read32(0x501320) == 0 || machine.cpu().reg(25) != machine.read32(0x501320))) return;
		const uint32_t time = machine.read32(RACE_TIME);
		if (time > MAX_RACE_TIME) return;
		const uint32_t extended = std::min(time, MAX_RACE_TIME - TIME_BONUS) + TIME_BONUS;
		auto &ram = machine.work_ram();
		for (unsigned i = 0; i < 4; i++) ram[RACE_TIME - 0x500000 + i] = uint8_t(extended >> (i * 8));
	};
	callbacks.matrix_objects = [&machine, state](uint32_t &word) {
		if (word == 0) {
			state->listed_cars.fill(false);
			state->car_pass_seen = false;
		}
		note_listed_car(machine, *state);
		return scenery_objects(machine, *state);
	};
	callbacks.rear_view_pivot = [&machine](uint32_t owner) {
		// FEFB46 submits the car's world-space origin; HUD writers can leave R19 at the car too.
		return machine.read8(0x501d02) != 1 && owner == machine.read32(0x501320) &&
			machine.cpu().pc() == 0xff8500 && machine.read32(machine.cpu().reg(31)) == 0xfefb46;
	};
	callbacks.replay_camera_target = [&machine](uint32_t owner) {
		if (owner != machine.read32(0x501320) || machine.cpu().pc() != 0xff8500) return false;
		const uint32_t caller = machine.read32(machine.cpu().reg(31));
		// Linked cars use the arcade car draw routine rather than the standalone driver.
		return caller == 0xfefb46 || (machine.link() && caller == 0xfead29);
	};
	callbacks.replay_camera_rigs = [&machine] { return replay_camera_rigs(machine); };
	callbacks.capture_replay_camera_inputs = [&machine] { return capture_replay_camera_inputs(machine); };
	callbacks.replay_camera_rigs_from_inputs = [&machine](const std::vector<uint8_t> &inputs)
		-> std::optional<std::vector<game::replay_camera_rig>> {
		if (inputs.size() != camera_input_size) return std::nullopt;
		return replay_camera_rigs(machine, &inputs);
	};
	callbacks.replay_sky = [state] { return state->replay_sky; };
	callbacks.replay_recorded_hud = [&machine] {
		const auto &camera = machine.replay_camera_override();
		return camera && camera->view < 4 && machine.replay_camera_available() &&
			(!camera->owner || camera->owner == machine.read32(0x501320));
	};
	callbacks.replay_overlay = [&machine] { return replay_caption_tiles(machine); };
	callbacks.attract_menu_hidden_tiles = [&machine] {
		std::vector<uint16_t> hidden;
		auto matches = [&](int row, int col, std::initializer_list<uint16_t> values) {
			for (uint16_t value : values)
				if (machine.tile_word(row * 64 + col++) != value) return false;
			return true;
		};
		auto hide = [&](int map, int left, int top, int right, int bottom) {
			for (int y = top; y < bottom; y++)
				for (int x = left; x < right; x++) {
					const uint16_t at = uint16_t(map * 0x1000 + y * 64 + x);
					if (machine.tile_word(at) & 0x8000) hidden.push_back(at);
				}
		};
		// The course ranking's heading is on map 0; its entries and car pictures are on map 1.
		if (matches(4, 24, {0x8201, 0x8202, 0x8201, 0x8202, 0x8205, 0x8205}) ||
			matches(4, 26, {0x8201, 0x8202, 0x8201, 0x8202, 0x8205, 0x8205})) {
			hide(0, 8, 4, 55, 11);
			hide(1, 9, 11, 53, 34);
		}
		// The viewing-mode instructions, including the animated buttons and their labels.
		if ((matches(2, 17, {0xa801, 0xa802, 0xa801, 0xa802}) &&
			matches(3, 16, {0xa80d, 0xa80e, 0xa80f, 0xa810})) ||
			matches(2, 9, {0xa9cc, 0xa9cd, 0xa9ce, 0xa9cf}))
			hide(0, 4, 2, 59, 21);
		// The recruitment text stays visible while LINK SYSTEM!! blinks off.
		if (matches(2, 15, {0x9d00, 0x9d01, 0x9d01, 0x9d00, 0x9d02, 0x9d03}) ||
			matches(2, 15, {0x9a00, 0x9a00, 0x9a01, 0x9a02, 0x9a03, 0x9a04}) ||
			matches(9, 3, {0xae80, 0xae81, 0xae82, 0xae83}) ||
			matches(9, 6, {0x9a00, 0x9c46, 0x9c45, 0x9a00}))
			hide(0, 3, 2, 59, 23);
		// Blinking coin/start prompts use the same three rows of the first map.
		if (matches(36, 17, {0xa081, 0xa082, 0xa0a5, 0xa0a6}) ||
			matches(36, 14, {0xa06e, 0xa055, 0xa09a, 0xa0af}))
			hide(0, 14, 36, 48, 39);
		if (matches(44, 5, {0x84e4, 0x84e5, 0x852c, 0x852d}))
			hide(0, 5, 44, 21, 47);
		return hidden;
	};
	callbacks.replay_camera_anchor_model = [&machine](uint32_t owner, uint32_t polygon) {
		if (owner < 0x400d00 || owner > 0x403280 || (owner - 0x400d00) % 0x280 ||
			!(machine.read32(owner) & 0x80000000)) return false;
		for (uint32_t field : {0x18u, 0xa8u, 0xacu, 0xa2u}) {
			if (field == 0xa2 && owner != machine.read32(0x501320)) continue;
			if (field == 0xac && owner == machine.read32(0x501320)) continue;
			const uint32_t descriptor = machine.read32(owner + field);
			if (descriptor < 0x200000 || descriptor > 0x2ffff8) {
				fprintf(stderr, "VR replay camera: invalid car model descriptor %08x\n", descriptor);
				return false;
			}
			if (polygon == machine.read32(descriptor)) return true;
		}
		return false;
	};
	callbacks.replay_camera_model = [&machine, state](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
		const auto &camera = machine.replay_camera_override();
		if (!camera || owner < 0x400d00 || owner > 0x403280) return true;
		if (owner != machine.read32(0x501320)) {
			if (!state->player_model_rivals || camera->owner != owner || !machine.replay_camera_available()) return true;
			// The followed Player-model rival uses separate detailed wheels, not FF13B9's combined set.
			if (rival_wheel_group(machine, polygon)) return false;
			return true;
		}
		const uint32_t nose = machine.read32(owner + 0xa2), body = machine.read32(owner + 0x18);
		if (nose < 0x200000 || nose > 0x2ffff8 || body < 0x200000 || body > 0x2ffff8) {
			fprintf(stderr, "VR replay camera: invalid player model descriptors\n");
			std::abort();
		}
		const bool is_nose = polygon == machine.read32(nose);
		const bool is_body = polygon == machine.read32(body);
		const bool cockpit = camera->cockpit && (!camera->owner || camera->owner == owner);
		if (cockpit) {
			if (polygon == machine.read32(0x2e06a0)) return false;
			for (uint32_t i = 0; i < 8; ++i)
				if (polygon == machine.read32(machine.read32(0xfd4a19 + i * 4))) return false;
		}
		if (!cockpit && machine.read32(0x501a28) == 2 && !is_nose && !is_body) {
			const bool wheel = std::any_of(ROAD_WHEELS.begin(), ROAD_WHEELS.end(),
				[&](uint32_t descriptor) { return polygon == machine.read32(descriptor); });
			if (!wheel) return false;
		}
		if ((cockpit && is_body) || (!cockpit && is_nose)) {
			const uint32_t descriptor = cockpit ? nose : body;
			polygon = machine.read32(descriptor);
			texture = machine.read32(descriptor + 4);
			size = 0;
		}
		return true;
	};
	callbacks.rear_view_model = [&machine](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
		if (machine.read32(0x501a28) != 2 || owner < 0x400d00 || owner > 0x403280 ||
			owner != machine.read32(0x501320)) return;
		const uint32_t nose = machine.read32(owner + 0xa2);
		if (nose < 0x200000 || nose > 0x2ffff8 || polygon != machine.read32(nose)) return;
		const uint32_t body = machine.read32(owner + 0x18);
		if (body < 0x200000 || body > 0x2ffff8) {
			fprintf(stderr, "VR rear view: invalid player body descriptor %08x\n", body);
			std::abort();
		}
		polygon = machine.read32(body);
		texture = machine.read32(body + 4);
		size = 0;
	};
	callbacks.replay_camera_parts = [&machine, state, anchor_model = callbacks.replay_camera_anchor_model](uint32_t owner, uint32_t polygon) {
		std::vector<render_object> parts;
		const auto &camera = machine.replay_camera_override();
		const uint32_t player = machine.read32(0x501320);
		const bool original_player = owner == player;
		if (!camera || (camera->owner ? camera->owner : player) != owner ||
			(!original_player && !state->player_model_rivals) || !machine.replay_camera_available()) return parts;
		if (!anchor_model(owner, polygon)) return parts;
		auto add = [&](uint32_t descriptor, const tgp_matrix &pose) {
			parts.push_back({rom_word(machine, descriptor + 4, 4), rom_word(machine, descriptor, 8),
				0, owner, pose.transform()});
		};
		if (camera->cockpit) {
			// FF0D84: wheel, gear lever, gloves and forearms in the car's local space.
			const int16_t turn = replay_cockpit_turn(machine, owner);
			const uint8_t shift = machine.read8(owner + 0x1ac);
			if (shift > 12) {
				fprintf(stderr, "VR replay cockpit: invalid hand pose %u for car %06x\n", shift, owner);
				std::abort();
			}
			tgp_matrix wheel;
			wheel.translate(0, 0.39f, 0.9f);
			wheel.rotate_z(turn);
			add(0x2e0740, wheel);
			auto lever = wheel;
			lever.translate(0, -0.015f, 0.02f);
			lever.rotate_y(int16_t((int(shift) - 6) * -336));
			add(0x2e91a0, lever);
			for (int side = 0; side < 2; ++side) {
				const float x = side ? -0.1f : 0.1f;
				auto glove = wheel;
				glove.translate(x, 0, -0.03f);
				add(rom_word(machine, 0xfd49c1 + (shift & ~1u) * 4 + side * 4, 4), glove);
				auto arm = wheel;
				arm.translate(x, 0, 0);
				arm.rotate_y(int16_t(int(turn) / 4 + (side ? -0x800 : 0x800)));
				arm.rotate_x(0x5a00);
				arm.rotate_z(int16_t(int(turn) / 4));
				add(0x2e07f0, arm);
			}
			// FF0E46..FF0F32: instrument faces and the RPM needle, with FF51E7's angle.
			for (int dial = 0; dial < 2; ++dial) {
				tgp_matrix face;
				face.translate(0, dial ? 0.402f : 0.397f, dial ? 0.96f : 0.97f);
				face.rotate_x(-0x7d0);
				add(dial ? 0x2e0790 : 0x2e0780, face);
			}
			const float rpm = float(std::max(int64_t(replay_cockpit_rpm(machine, owner)) - 6000, int64_t(0)));
			const int angle = std::min(int(int16_t(uint32_t(rpm * 1.365f) + 0x8000)), int(int16_t(0xb6ab)));
			tgp_matrix needle;
			needle.translate(0, 0.4f, 0.95f);
			needle.rotate_z(int16_t(angle * 4 - angle / 2));
			needle.rotate_x(-0x7d0);
			add(0x2e07b0, needle);
		}
		return parts;
	};
	const auto player_model_rival = [&machine, state](uint32_t owner) {
		return state->player_model_rivals && owner >= 0x400d00 && owner <= 0x403280 &&
			(owner - 0x400d00) % 0x280 == 0 && owner != machine.read32(0x501320) &&
			(machine.read32(owner) & 0x80000000);
	};
	callbacks.object_visible = [&machine, player_model_rival](uint32_t owner, uint32_t polygon) {
		return !player_model_rival(owner) || !rival_wheel_group(machine, polygon);
	};
	callbacks.object_parts = [&machine, player_model_rival, anchor_model = callbacks.replay_camera_anchor_model](
		uint32_t owner, uint32_t polygon) {
		if (!player_model_rival(owner) || !anchor_model(owner, polygon))
			return std::vector<render_object>{};
		return rival_road_wheels(machine, owner);
	};
	callbacks.object_model = [&machine, state, rival_paint](uint32_t owner, uint32_t &texture, uint32_t &polygon, uint32_t &size) {
		rival_paint->owner = 0;
		if (!state->player_model_rivals || owner < 0x400d00 || owner > 0x403280 ||
			(owner - 0x400d00) % 0x280 || owner == machine.read32(0x501320)) return;
		const auto descriptor_at = [&](uint32_t slot) {
			const uint32_t descriptor = machine.read32(slot);
			return descriptor >= 0x200000 && descriptor <= 0x2ffff8 ? descriptor : 0u;
		};
		// Livery 5 keeps its paint pens distinct from the chassis.
		for (int row = 1; row < 16; row++)
			for (const auto &[rival, player] : std::array<std::pair<uint32_t, uint32_t>, 3>{ {
				{ 0, 4 }, { 4, 4 }, { 12, 4 }
			} }) {
				const uint32_t from = descriptor_at(0xfcd395 + row * 32 + rival);
				if (!from || machine.read32(from) != polygon) continue;
				const auto &camera = machine.replay_camera_override();
				const uint32_t selected_model = camera && camera->owner == owner
					? (camera->cockpit ? 8u : 4u) : player;
				const uint32_t to = descriptor_at(0xfcd195 + 5 * 32 + selected_model);
				const uint32_t body = descriptor_at(0xfcd395 + row * 32 + 4);
				if (!to || !body) {
					fprintf(stderr, "VR rival paint: invalid body descriptor in row %d\n", row);
					std::abort();
				}
				const auto key = std::pair{body, to};
				auto found = rival_paint->cache.find(key);
				if (found == rival_paint->cache.end())
					found = rival_paint->cache.emplace(key,
						std::make_shared<const std::vector<uint32_t>>(map_rival_paint(machine, body, to))).first;
				polygon = machine.read32(to);
				texture = machine.read32(to + 4);
				size = 0;
				rival_paint->owner = owner;
				rival_paint->polygon = polygon;
				rival_paint->faces = found->second;
				return;
			}
	};
	callbacks.copro_result = [&machine, state](uint32_t pc, uint32_t value) {
		if ((state->cheats & PASS_THROUGH_RIVALS) && single_player_cheats_available(machine) &&
			pc == PLAYER_RIVAL_PROXIMITY_RESULT) {
			const auto active_car = [&machine](uint32_t address) {
				return address >= 0x400d00 && address <= 0x403280 &&
					(address - 0x400d00) % 0x280 == 0 &&
					(machine.read32(address) & 0x80000000);
			};
			const uint32_t player = machine.read32(0x501320);
			const uint32_t rival = machine.cpu().reg(22);
			if (machine.cpu().reg(19) == player && rival != player &&
				active_car(player) && active_car(rival))
				// The following ROM test treats the result's sign bit as a collision candidate.
				value &= 0x7fffffff;
		}
		return std::bit_cast<uint32_t>(lod_distance(state->lod, pc, std::bit_cast<float>(value)));
	};
	callbacks.read32_watch = 0x5011b0;
	callbacks.read32_watch_end = 0x501adc;
	callbacks.read32_value = [&machine, state](uint32_t pc, uint32_t address, uint32_t value) {
		if (pc == 0xfe48dc && address == 0x501a2c) {
			const uint32_t player = machine.read32(0x501320);
			if (player >= 0x400d00 && player <= 0x403280 && (player - 0x400d00) % 0x280 == 0) {
				game::replay_sky_inputs inputs;
				for (int view = 0; view < 4; ++view) {
					const uint16_t yaw = view == 1
						? uint16_t(machine.read16(player + 0x4e) + machine.read16(player + 0x6e))
						: uint16_t(machine.read16(player + 0x2c) + machine.read16(player + 0x1b8));
					inputs.heading[view] = (yaw >> 5) & 0x3ff;
				}
				inputs.previous = state->replay_sky ? state->replay_sky->heading : inputs.heading;
				state->replay_sky = inputs;
			} else state->replay_sky.reset();
		}
		// The LIVE portrait has its own 150-unit reserve check, separate from scenery.
		// Full-detail cars can exhaust it and suppress the entire inset, but not its text.
		if (!state->lod && address == 0x5011b0 && pc == 0xff5e33) return 0x7fffffffu;
		// More detailed cars must not exhaust the arcade's submission budget.
		if (address == 0x5011b0 && (pc == 0xff848a || pc == 0xff84a2)) {
			if (!state->lod) return 0x7fffffffu;
			if (state->extended_draw_distance || machine.rear_view()) {
				const uint32_t caller = machine.read32(machine.cpu().reg(31));
				// Without one static matrix, no renderer-only track can be attached. Admit
				// only the first cell; later cells still use the arcade's remaining budget.
				if (pc == 0xff84a2 && caller == 0xff846f && state->scenery_pending)
					return 0x7fffffffu;
				if (caller == 0xffd72b || caller == 0xffacb3 || caller == 0xffb607 ||
					caller == 0xffd809 || caller == 0xffd85a || caller == 0xffd9e8 ||
					caller == 0xffda21 || caller == 0xffda67 || caller == 0xffdb49 ||
					caller == 0xffdb9a || caller == 0xffdbd5 || caller == 0xffb254 ||
					caller == 0xffb81c || caller == 0xffb859 || caller == 0xffc235 ||
					caller == 0xffc251 || caller == 0xffab97 || caller == 0xffb72c ||
					caller == 0xffddd4 || caller == 0xffddeb || caller == 0xffde6e ||
					caller == 0xffdedc || caller == 0xffdf42 || caller == 0xffd19c ||
					caller == 0xffc0a1 || caller == 0xffd5d3 || caller == 0xffd603 ||
					caller == 0xffcec9) return 0x7fffffffu;
			}
		}
		// An animated prop's visibility gate also controls its animation and collisions. Only
		// note the result: the renderer draws the culled props from their records.
		if (address >= 0x501aa0 && address <= 0x501adc)
			if (const animated_prop *prop = find_animated_prop(pc - 0xf);
				prop && address >= prop->mask && address < prop->mask + 32) {
				const uint32_t record = machine.cpu().reg(25);
				const uint32_t cell = machine.read16(record + 0x34);
				if (cell < 256 && address == prop->mask + cell / 32 * 4 && state->prop_gates.size() < 4096)
					state->prop_gates.emplace_back(record, (value >> (cell % 32)) & 1);
			}
		// FE48DC selects the panorama's full-turn column from the camera heading.
		if (machine.rear_view() && pc == 0xfe48dc && address == 0x501a2c)
			return value ^ 0x8000;
		return value;
	};
	callbacks.object = [&machine, state, rival_paint](uint32_t owner, uint32_t, uint32_t polygon, uint32_t size, const float *data) {
		object_effects effect = video_effects(machine, owner, polygon, data);
		if (state->player_model_rivals && owner && owner == rival_paint->owner && polygon == rival_paint->polygon) {
			effect.surface = [&machine, mapping = rival_paint->faces, surface = std::move(effect.surface)](
				int face, uint32_t flags, const std::array<float, 3> &normal, bool collect, surface_effects &result) {
				if (face >= 0 && size_t(face) < mapping->size() && (*mapping)[face] != UINT32_MAX)
					result.material = uint16_t((result.material & 0xfc00) |
						(machine.texture_word((*mapping)[face]) & 0x3ff));
				if (surface) surface(face, flags, normal, collect, result);
			};
		}
		// Full draws collidable props from saved poses throughout, not just outside the mask.
		// Arcade calls have a nonzero face limit; renderer-only copies walk to the terminator.
		if (state->extended_draw_distance && size && owner >= 0x407900 && owner < 0x410000) {
			const uint32_t handler = machine.read32(owner + 0xa);
			if (handler == 0xffcc7d || handler == 0xffd2d8 || handler == 0xffc380 || handler == 0xffacf0) {
				effect.hidden = true;
				return effect;
			}
		}
		const uint8_t phase = machine.work_ram()[0x1138];
		if (!state->standalone_car_color || (phase != 0x12 && phase != 0x14) ||
			machine.read8(0x40dc8c) || owner != machine.read32(0x501320)) return effect;
		const uint32_t color = machine.read8(0x40dca2);
		if (!color) return effect;
		if (color >= 8) {
			fprintf(stderr, "VR: invalid standalone livery color %u\n", color);
			std::abort();
		}
		// Collision and recovery use standalone red models rather than the livery pointers.
		// Keep their geometry, but use the selected B0 body's paint material (texture slot 1).
		bool standalone = polygon == machine.read32(machine.read32(0xfcd395 + 4));
		for (int i = 0; !standalone && i < 16; i++)
			standalone = polygon == machine.read32(machine.read32(0xfd377a + i * 4));
		for (int i = 0; !standalone && i < 3; i++)
			standalone = polygon == machine.read32(machine.read32(0xfd4a39 + i * 4));
		if (!standalone) return effect;
		const uint32_t body = machine.read32(0xfcd195 + color * 32 + 16);
		const uint32_t texture = machine.read32(body + 4);
		const uint16_t paint = machine.texture_word(texture - 0x40000 + 1) & 0x3ff;
		effect.material = [paint](uint16_t material) {
			const uint16_t pen = material & 0x3ff;
			if (pen != 0x02 && pen != 0xee && pen != 0xf6) return material;
			return uint16_t((material & 0xfc00) | paint);
		};
		return effect;
	};
	callbacks.save_render_state = [state] {
		return std::vector<uint8_t>{uint8_t(state->extended_draw_distance), uint8_t(state->standalone_car_color)};
	};
	callbacks.load_render_state = [state](const std::vector<uint8_t> &saved) {
		if (saved.size() != 2 || saved[0] > 1 || saved[1] > 1) return false;
		state->extended_draw_distance = saved[0];
		state->standalone_car_color = saved[1];
		return true;
	};
	callbacks.sync_render_settings = [&machine, state](const model1 &source) {
		const auto source_state = std::dynamic_pointer_cast<gameplay_state>(source.game_state());
		if (!source_state) {
			fprintf(stderr, "VR replay: incompatible render settings source\n");
			return false;
		}
		const bool changed = state->player_model_rivals != source_state->player_model_rivals;
		state->player_model_rivals = source_state->player_model_rivals;
		const auto &camera = machine.replay_camera_override();
		if (!state->player_model_rivals && camera && camera->owner &&
			camera->owner != machine.read32(0x501320) && camera->cockpit)
			return cycle_replay_camera(machine) || changed;
		return changed;
	};
	callbacks.record_visibility = [&machine](uint32_t owner) {
		std::vector<game::record_visibility> records;
		if (owner < 0x400d00 || owner > 0x401e80 || (owner - 0x400d00) % 0x280)
			return records;
		const auto &ram = machine.work_ram();
		if (ram[0x1138] != 0x03 && ram[0x1138] != 0x14) return records;
		for (uint32_t car = 0x400d00; car <= 0x401e80; car += 0x280) {
			if (!(machine.read32(car) & 0x80000000)) continue;
			const uint32_t cell = machine.read16(car + 0x34);
			if (cell >= 256) {
				fprintf(stderr, "VR car visibility: invalid course cell %u for record %06x\n", cell, car);
				std::abort();
			}
			game::record_visibility result{};
			result.owner = car;
			for (int i = 0; i < 3; i++) {
				const uint32_t bits = machine.read32(car + 0x1e + i * 4);
				memcpy(&result.position[i], &bits, sizeof bits);
				if (!std::isfinite(result.position[i])) {
					fprintf(stderr, "VR car visibility: non-finite position for record %06x\n", car);
					std::abort();
				}
			}
			result.culled = !(machine.read32(0x501ac0 + (cell / 32) * 4) & (1u << (cell % 32)));
			records.push_back(result);
		}
		return records;
	};
	callbacks.wide_scene = [&machine](uint32_t camera, bool) {
		if (machine.work_ram()[0x1138] == 0x0e) return false;
		// LIVE uses a different camera record for the same painted course-selection screen.
		if (machine.read8(0x40dc8c) == 3 && machine.work_ram()[0x1138] == 0x10) return false;
		return camera != 0 && camera != TRACK_SELECT_CAMERA;
	};
	// The linked entry screen's beach is a fixed-width photograph, not a repeating panorama.
	callbacks.extend_backdrops = [&machine] { return machine.work_ram()[0x1138] != 0x0e; };
	callbacks.layer_sides = [&machine](int layer, uint32_t *pixels, int width, int height, int ext) {
		if (layer != 4 || machine.tile_word(0x5002) || machine.tile_word(0x5006)) return false;
		// Selection screens paint a 64x32 brick repeat, but the hidden map columns contain
		// edge tiles and a blue block. Recognize an unobscured repeat below the course maps.
		static constexpr uint16_t bricks[4][8] = {
			{ 0x3781, 0x3782, 0x3783, 0x3784, 0x3785, 0x3784, 0x3785, 0x3780 },
			{ 0x3787, 0x3787, 0x3788, 0x3785, 0x3784, 0x3785, 0x3784, 0x3786 },
			{ 0x3785, 0x3784, 0x3785, 0x3789, 0x378a, 0x378b, 0x378c, 0x3784 },
			{ 0x3784, 0x3785, 0x3784, 0x378d, 0x378e, 0x378e, 0x378f, 0x3785 },
		};
		for (int y = 0; y < 4; y++)
			for (int x = 0; x < 8; x++)
				if (machine.tile_word(0x2000 + (24 + y) * 64 + x) != bricks[y][x]) return false;
		for (int y = 0; y < height; y++) {
			const uint32_t *source = pixels + (192 + (y & 31)) * width + ext;
			uint32_t *row = pixels + y * width;
			for (int x = 0; x < ext; x++) row[x] = source[(x - ext) & 63];
			for (int x = ext + model1::SCREEN_W; x < width; x++) row[x] = source[(x - ext) & 63];
		}
		return true;
	};
	return callbacks;
}

void set_extended_draw_distance(model1 &machine, bool extended)
{
	auto state = std::static_pointer_cast<gameplay_state>(machine.game_state());
	state->extended_draw_distance = extended;
	state->scenery_pending = false;
	state->gated_props.clear();
}

void set_lod(model1 &machine, bool enabled)
{
	std::static_pointer_cast<gameplay_state>(machine.game_state())->lod = enabled;
}

void set_player_model_rivals(model1 &machine, bool enabled)
{
	std::static_pointer_cast<gameplay_state>(machine.game_state())->player_model_rivals = enabled;
}

float lod_distance(bool enabled, uint32_t caller, float distance)
{
	// Only the two render-only car detail tests, never collision/proximity queries.
	if (!enabled && (caller == 0xfefbf5 || caller == 0xff0d3b)) return -1.0f;
	return distance;
}

uint32_t animated_prop_gate(uint32_t handler)
{
	return find_animated_prop(handler) ? handler + 0xf : 0;
}

uint32_t animated_prop_mask(uint32_t handler)
{
	const animated_prop *prop = find_animated_prop(handler);
	return prop ? prop->mask : 0;
}

// Each case follows its handler's drawing path after the gate, and changes nothing. It gives the
// pose that the handler drew last, so a culled copy keeps the last pose and does not jump. Where
// the handler steps its animation before it draws, the record holds the drawn value. Where it
// steps after it draws, the drawn value is one step before the record's.
std::vector<render_object> animated_prop_objects(model1 &machine, uint32_t record)
{
	std::vector<render_object> objects;
	const uint32_t handler = machine.read32(record + 0xa);
	auto field16 = [&](uint32_t offset) { return machine.read16(record + offset); };
	auto angle = [&](uint32_t offset) { return int16_t(field16(offset)); };
	auto number = [&](uint32_t offset) { return std::bit_cast<float>(machine.read32(record + offset)); };
	auto origin = [&] {
		tgp_matrix m;
		m.translate(number(0x1e), number(0x22), number(0x26));
		m.rotate_y(angle(0x2c));
		return m;
	};
	auto fixed_origin = [&](uint32_t table) {
		tgp_matrix m;
		m.translate(rom_float(machine, table), rom_float(machine, table + 4), rom_float(machine, table + 8));
		m.rotate_y(angle(0x2c));
		return m;
	};
	auto draw = [&](const tgp_matrix &m, uint32_t list, int part) {
		const uint32_t polygon = rom_word(machine, list, 12);
		if (!polygon || polygon >= machine.polygon_rom().size() / 4) {
			fprintf(stderr, "VR draw distance: invalid polygon %08x for animated record %06x\n", polygon, record);
			std::abort();
		}
		objects.push_back({ rom_word(machine, list + 4, 4), polygon, 0, record, m.transform(),
			1, {}, (uint64_t(record) << 2) | uint64_t(part) });
	};
	auto frame = [&](uint32_t mask, bool step_after) {
		// The list table at 18 holds one model for each animation frame.
		const uint16_t count = uint16_t(field16(0x1c) - (step_after ? 1 : 0));
		return rom_word(machine, machine.read32(record + 0x18) + (count & mask) * 4, 4);
	};
	switch (handler) {
	case 0xffaab5:   // light pole (FFAB69)
	case 0xffabd1:   // prop with a pass-by sound (FFAC85)
	case 0xffb66a:   // building beside the windmill (FFB6FE)
		draw(origin(), machine.read32(record + 0x18), 0);
		break;
	case 0xffb0dc:   // banner (FFB214): frame 1C, stepped after the draw
		draw(origin(), frame(0x1f, true), 0);
		// Its arcade draw uses the camera-facing light, not the static scenery's light.
		objects.back().light = std::array<float, 3>{0, 0, 1};
		break;
	case 0xffb56f:   // Expert roadside advertisement (FFB5D0)
		draw(origin(), machine.read32(record + 0x18), 0);
		break;
	case 0xffb75a: {   // windmill (FFB7EE): blades turn by 200 before the draw
		tgp_matrix m = origin();
		draw(m, machine.read32(record + 0x18), 0);
		m.translate(0, std::bit_cast<float>(0x4138a3d7u), std::bit_cast<float>(0xc08e147bu));
		m.rotate_z(int16_t(field16(0x2e)));
		draw(m, 0x2e00e0, 1);
		break;
	}
	case 0xffbf6c: {   // ten sailboats (FFBF86): the fleet turns and bobs before the draw
		const uint16_t heading = field16(0x2c);
		uint32_t wave = field16(0x1c) & 0xff;
		const uint32_t models = machine.read32(record + 0x18);
		for (int i = 0; i < 10; i++, wave += 0x19) {
			tgp_matrix m;
			const uint32_t place = 0xffc0b6 + uint32_t(i) * 12;
			m.translate(rom_float(machine, place), rom_float(machine, place + 4), rom_float(machine, place + 8));
			m.rotate_y(int16_t(heading + i * 0x1999));
			const uint16_t height = uint16_t(rom_word(machine, 0xfd9bc3 + wave * 2, 2));
			m.translate(0, std::bit_cast<float>(0xba449ba6u) * float(height), rom_float(machine, 0xffc156 + uint32_t(i) * 4));
			m.rotate_y(0x4000);
			const uint16_t roll = uint16_t(height - 0x300);
			m.rotate_x(int16_t(roll));
			m.rotate_z(int16_t(roll << 1));
			draw(m, rom_word(machine, models + uint32_t(i) * 4, 4), i);
		}
		break;
	}
	case 0xffc1a3: {   // flag (FFC204): pole, then cloth frame 1C, stepped after the draw
		const tgp_matrix m = origin();
		draw(m, 0x2e01c0, 0);
		draw(m, frame(0x1f, true), 1);
		break;
	}
	case 0xffd0d3: {   // arrow board (FFD134)
		tgp_matrix m = origin();
		m.rotate_x(angle(0x2a));
		m.rotate_z(angle(0x2e));
		m.scale(2);
		draw(m, machine.read32(record + 0x18), 0);
		objects.back().light = std::array<float, 3>{0, 0, 1};
		break;
	}
	case 0xffd635:   // roller coaster (FFD703)
		draw(fixed_origin(0xffd73a), machine.read32(record + 0x18), 0);
		break;
	case 0xffd76b: {   // ride (FFD7D7): its arm swings from a table, stepped before the draw
		tgp_matrix m = fixed_origin(0xffd8e3);
		draw(m, machine.read32(record + 0x18), 0);
		m.translate(0, std::bit_cast<float>(0x41d40000u), 0);
		const uint16_t step = field16(0x1c);
		int16_t swing = int16_t(rom_word(machine, 0xffd863 + (step & 0x3f) * 2, 2));
		if (step & 0x40) swing = int16_t(-swing);
		m.rotate_z(swing);
		draw(m, 0x2e0110, 1);
		break;
	}
	case 0xffd919: {   // wheel (FFD985): turns by 80 before the draw
		const tgp_matrix base = fixed_origin(0xffda78);
		tgp_matrix m = base;
		m.translate(0, 0, -0.5f);
		draw(m, 0x2e0130, 0);
		m = base;
		m.translate(0, std::bit_cast<float>(0x4230cccdu), -1);
		draw(m, 0x2e0140, 1);
		m = base;
		m.translate(0, std::bit_cast<float>(0x4230cccdu), 2);
		m.rotate_z(int16_t(field16(0x2e)));
		draw(m, 0x2e0150, 2);
		break;
	}
	case 0xffdaab: {   // ride (FFDB17): swings by 40 before the draw
		tgp_matrix m = fixed_origin(0xffdbde);
		draw(m, machine.read32(record + 0x18), 0);
		const uint16_t swing = field16(0x2a);
		int16_t tilt = int16_t(0x3fff - (swing >> 1));
		if (tilt < 0) tilt = int16_t(-tilt);
		m.translate(0, 4, std::bit_cast<float>(0xc04147aeu));
		m.rotate_x(tilt);
		draw(m, 0x2e0170, 1);
		m.translate(0, std::bit_cast<float>(0xbf666666u), std::bit_cast<float>(0x413051ecu));
		m.rotate_y(int16_t(swing << 4));
		draw(m, 0x2e0180, 2);
		break;
	}
	case 0xffdc3e: {   // tall palm (FFDD63): sway frame 1C, stepped after the draw
		const tgp_matrix base = origin();
		const uint32_t list = frame(0x7f, true);
		if (!(machine.read8(record + 0x36) & 2)) {
			draw(base, list, 0);
			break;
		}
		// A struck palm (FFDDA5) shakes from a table and drops its fronds (FFDDF4).
		tgp_matrix m = base;
		if (const uint8_t shake = machine.read8(record + 0x38))
			m.rotate_x(int16_t(rom_word(machine, 0xfd9061 + uint32_t(shake) * 2, 2)));
		draw(m, list, 0);
		const uint32_t fall = machine.read8(record + 0x37);
		const uint32_t lift = 0xfd90a1 + fall * 4, reach = 0xfd9261 + fall * 4, tip = 0xfd9421 + fall * 2;
		tgp_matrix crown = base;
		crown.translate(0, 0, 1.5f);
		for (int i = 0; i < 3; i++) {
			tgp_matrix frond = crown;
			frond.rotate_y(int16_t(std::array<uint16_t, 3>{ 0x93ff, 0x47ff, 0xbc01 }[i]));
			frond.translate(0, rom_float(machine, lift + 0x10 * (i + 1)), rom_float(machine, reach + 0x10 * (i + 1)));
			frond.rotate_x(int16_t(rom_word(machine, tip + 8 * (i + 1), 2)));
			if (i) frond.scale(0.75f);
			draw(frond, 0x2e04e0, 1 + i);
		}
		break;
	}
	}
	if (handler == 0xffdc3e) {
		const uint32_t view = machine.read32(record + 0xe);
		if (view < 0x500000 || view > 0x53ffe4) {
			fprintf(stderr, "VR draw distance: invalid palm view %08x for record %06x\n", view, record);
			std::abort();
		}
		const std::array<float, 3> light{
			std::bit_cast<float>(machine.read32(view + 0x10)),
			std::bit_cast<float>(machine.read32(view + 0x14)),
			std::bit_cast<float>(machine.read32(view + 0x18))
		};
		const glm::vec3 direction(light[0], light[1], light[2]);
		if (!std::all_of(light.begin(), light.end(), [](float v) { return std::isfinite(v); }) ||
			!std::isfinite(glm::dot(direction, direction)) || glm::dot(direction, direction) == 0) {
			fprintf(stderr, "VR draw distance: invalid palm light for record %06x\n", record);
			std::abort();
		}
		for (auto &object : objects) object.light = light;
	}
	return objects;
}

namespace {
struct setting_field { int byte, count; };
constexpr std::array<setting_field, 4> setting_fields{ {
	{ 0x22, 8 }, { 0x23, 2 }, { 0x21, 4 }, { 0x20, 4 }
} };

const setting_field *field_for(machine_setting setting)
{
	const auto index = size_t(setting);
	if (index < setting_fields.size()) return &setting_fields[index];
	fprintf(stderr, "VR: invalid machine setting %zu\n", index);
	return nullptr;
}
}

int machine_setting_value(model1 &machine, machine_setting setting)
{
	const auto *field = field_for(setting);
	if (!field) return -1;
	int value = -1;
	edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const int shift = field->byte % 2 ? 0 : 8;
		const int stored = (e[field->byte / 2] >> shift) & 0xff;
		if (stored < field->count) value = stored;
		else fprintf(stderr, "VR: invalid machine setting at EEPROM byte %02x: %d\n", field->byte, stored);
		return false;
	});
	return value;
}

bool set_machine_setting(model1 &machine, machine_setting setting, int value)
{
	const auto *field = field_for(setting);
	if (!field) return false;
	if (value < 0 || value >= field->count) {
		fprintf(stderr, "VR: invalid value %d for machine setting %zu\n", value, size_t(setting));
		return false;
	}
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const int shift = field->byte % 2 ? 0 : 8;
		auto &word = e[field->byte / 2];
		const uint16_t updated = uint16_t((word & ~(0xff << shift)) | (value << shift));
		if (word == updated) return false;
		word = updated;
		return true;
	});
}

bool set_link_player(model1 &machine, int player)
{
	if (player < 1 || player > 2) {
		fprintf(stderr, "VR: link player must be 1 (master) or 2 (slave)\n");
		return false;
	}
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const uint16_t value = uint16_t((e[6] & 0x00ff) | (player << 8));
		if (e[6] == value) return false;
		e[6] = value;
		return true;
	});
}

bool set_live_monitor(model1 &machine)
{
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const uint16_t value = uint16_t((e[6] & 0x00ff) | 0x0300);
		if (e[6] == value) return false;
		e[6] = value;
		return true;
	});
}

bool set_standalone(model1 &machine)
{
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		if (!(e[6] & 0xff00)) return false;
		e[6] &= 0x00ff;
		return true;
	});
}

bool in_attract_mode(model1 &machine)
{
	const auto phase = machine.work_ram()[0x1138];
	// The mode byte also reaches the test-menu value during attract; the test dispatcher owns DF00.
	return machine.past_boot() && machine.nvram()[0xdf00] != 0xff && (phase == 0x03 || phase == 0x07);
}

bool in_course_selection(model1 &machine)
{
	return machine.past_boot() && !machine.in_test_menu_mode() &&
		machine.work_ram()[0x1138] == 0x10 && machine.camera() == 0x502150;
}

namespace {
constexpr std::array<int, game::replay_camera_rig::VIEW_COUNT> next_replay_view{3, 0, 1, 4, 5, 2};

bool replay_cockpit_available(model1 &machine, uint32_t owner)
{
	if (!owner || owner == machine.read32(0x501320)) return true;
	const auto state = std::dynamic_pointer_cast<gameplay_state>(machine.game_state());
	if (!state) {
		fprintf(stderr, "VR replay camera: missing gameplay state\n");
		return false;
	}
	return state->player_model_rivals;
}

model1::replay_camera replay_view(int view, uint32_t owner)
{
	model1::replay_camera selected;
	selected.view = view;
	selected.cockpit = view == 1;
	selected.owner = owner;
	selected.native_view = true;
	return selected;
}
}

bool initialize_replay_camera(model1 &machine)
{
	const int view = machine.read8(0x501d02) & 3;
	if (const auto state = std::dynamic_pointer_cast<gameplay_state>(machine.game_state())) {
		state->replay_game_view = view;
		state->replay_live_view = 5;
	}
	return machine.set_replay_camera(replay_view(view, 0));
}

bool cycle_replay_camera(model1 &machine)
{
	const auto &camera = machine.replay_camera_override();
	const int current = camera ? camera->view : machine.read8(0x501d02) & 3;
	if (current < 0 || current >= game::replay_camera_rig::VIEW_COUNT) {
		fprintf(stderr, "VR replay camera: invalid view index %d\n", current);
		return false;
	}
	int view = next_replay_view[current];
	const uint32_t owner = camera ? camera->owner : 0;
	if (view == 1 && !replay_cockpit_available(machine, owner)) view = next_replay_view[view];
	return machine.set_replay_camera(replay_view(view, owner));
}

namespace {
std::optional<int> current_replay_view(model1 &machine)
{
	const auto &camera = machine.replay_camera_override();
	const int view = camera ? camera->view : machine.read8(0x501d02) & 3;
	if (view < 0 || view >= game::replay_camera_rig::VIEW_COUNT) {
		fprintf(stderr, "VR replay camera: invalid view index %d\n", view);
		return std::nullopt;
	}
	return view;
}
}

bool toggle_replay_live_camera(model1 &machine)
{
	const auto state = std::dynamic_pointer_cast<gameplay_state>(machine.game_state());
	const auto current = current_replay_view(machine);
	if (!state || !current) {
		if (!state) fprintf(stderr, "VR replay camera: missing gameplay state\n");
		return false;
	}
	const auto &camera = machine.replay_camera_override();
	const uint32_t owner = camera ? camera->owner : 0;
	int view;
	if (*current < 4) {
		state->replay_game_view = *current;
		view = state->replay_live_view;
	} else {
		state->replay_live_view = *current;
		view = state->replay_game_view;
		if (view == 1 && !replay_cockpit_available(machine, owner)) view = 0;
	}
	return machine.set_replay_camera(replay_view(view, owner));
}

bool cycle_replay_vr_view(model1 &machine)
{
	// The V.R. button's order on the game screen: 0 -> 3 -> 2 -> 1 (cockpit) -> 0.
	constexpr std::array<int, 4> next_game_view{3, 0, 1, 2};
	const auto current = current_replay_view(machine);
	if (!current) return false;
	const auto &camera = machine.replay_camera_override();
	const uint32_t owner = camera ? camera->owner : 0;
	int view = *current >= 4 ? (*current == 4 ? 5 : 4) : next_game_view[*current];
	if (view == 1 && !replay_cockpit_available(machine, owner)) view = next_game_view[view];
	return machine.set_replay_camera(replay_view(view, owner));
}

bool cycle_replay_target(model1 &machine, int direction)
{
	if (direction != -1 && direction != 1) {
		fprintf(stderr, "VR replay camera: invalid car selection direction %d\n", direction);
		return false;
	}
	auto targets = machine.replay_camera_targets();
	targets.erase(std::remove_if(targets.begin(), targets.end(), [](uint32_t owner) {
		return owner < 0x400d00 || owner > 0x403280 || (owner - 0x400d00) % 0x280;
	}), targets.end());
	const auto &camera = machine.replay_camera_override();
	const uint32_t player = machine.read32(0x501320);
	const uint32_t current = camera && camera->owner ? camera->owner : player;
	if (targets.empty() || (targets.size() == 1 && targets.front() == current)) {
		fprintf(stderr, "VR replay camera: no other captured car is available\n");
		return false;
	}
	const auto it = std::find(targets.begin(), targets.end(), current);
	const size_t current_index = size_t(it - targets.begin());
	const size_t index = it == targets.end() ? (direction > 0 ? 0 : targets.size() - 1) :
		(direction > 0 ? current_index + 1 : current_index + targets.size() - 1) % targets.size();
	const uint32_t owner = targets[index];
	const int view = camera ? camera->view : machine.read8(0x501d02) & 3;
	if (view < 0 || view >= game::replay_camera_rig::VIEW_COUNT) {
		fprintf(stderr, "VR replay camera: invalid view index %d\n", view);
		return false;
	}
	return machine.set_replay_camera(replay_view(view == 1 && !replay_cockpit_available(machine, owner) ? 0 : view,
		owner == player ? 0 : owner));
}

// FF0605 stores the LIVE monitor caption index at 501A47: course * 7 plus the trackside entry
// counted from the end of the course table, or 0 for HELICOPTER. FF5634 prints FD5AEC's string:
// its 13 bytes, space-padded (0 when the entry isn't one of the course's).
static uint32_t broadcast_caption_text(model1 &machine, uint32_t trackside)
{
	uint32_t index = 0;
	if (trackside) {
		const uint8_t course = machine.read8(0x501934);
		if (course > 2) return 0;
		const uint32_t table = rom_word(machine, 0xfd59ad + course * 4, 4);
		const uint32_t count = machine.read8(table);
		const uint32_t entry = (trackside - table - 1) / 16;
		if (trackside <= table || (trackside - table - 1) % 16 || entry >= count) return 0;
		index = course * 7 + count - entry;
	}
	return rom_word(machine, 0xfd5aec + index * 4, 4);
}

std::string broadcast_caption(model1 &machine, uint32_t trackside)
{
	const uint32_t text = broadcast_caption_text(machine, trackside);
	if (!text) return {};
	std::string caption;
	for (uint32_t i = 0; i < 13; ++i) caption += char(machine.read8(text + i));
	caption.erase(0, caption.find_first_not_of(' '));
	caption.erase(caption.find_last_not_of(' ') + 1);
	return caption;
}

static game::replay_tiles replay_rom_image(model1 &machine, int col, int row, uint32_t address)
{
	const uint16_t base = uint16_t(rom_word(machine, address, 2));
	const bool halves = rom_word(machine, address + 2, 2) & 0xffff;
	const int rows = int(rom_word(machine, address + 4, 4)), cols = int(rom_word(machine, address + 8, 4));
	if (rows < 1 || rows > 3 || cols < 1 || cols > 12) {
		fprintf(stderr, "VR replay: invalid ROM image %06x (%dx%d)\n", address, cols, rows);
		std::abort();
	}
	game::replay_tiles t{ col, row, cols, rows, {} };
	for (int i = 0; i < rows * cols; i++)
		t.entries.push_back(uint16_t(base + (halves ? rom_word(machine, address + 12 + i * 2, 2) & 0xffff
			: rom_word(machine, address + 12 + i, 1) & 0xff)));
	return t;
}

std::vector<game::replay_tiles> replay_standings_tiles(model1 &machine)
{
	const uint8_t phase = machine.work_ram()[0x1138];
	const unsigned racers = machine.read8(0x40d826);
	if ((phase != 0x12 && phase != 0x14) || racers < 2 || racers > 8) return {};
	struct racer { unsigned rank, driver, color; };
	std::vector<racer> order;
	const unsigned drivers = machine.read8(0x40d833);
	for (uint32_t car = 0x400d00; car <= 0x403280; car += 0x280) {
		const unsigned driver = machine.read8(car + 4);
		if (!(machine.read32(car) & 0x80000000) || driver >= 8 || !(drivers & (1u << driver))) continue;
		const unsigned rank = machine.read8(car + 0x1b0) & 7, color = machine.read8(car + 0xb6);
		if (rank >= racers || color >= 8) continue; // Records can be incomplete during race setup.
		order.push_back({rank, driver, color});
	}
	if (order.size() != racers) return {};
	std::sort(order.begin(), order.end(), [](const racer &a, const racer &b) {
		return a.rank != b.rank ? a.rank < b.rank : a.driver < b.driver;
	});

	const int header_row = 43 - 3 * int(racers);
	game::replay_tiles header{4, header_row, 8, 2, {}};
	for (int i = 0; i < 16; i++) header.entries.push_back(uint16_t(0x8f00 + i));
	std::vector<game::replay_tiles> tiles{std::move(header)};
	for (size_t i = 0; i < order.size(); i++) {
		const int row = header_row + 3 + int(i) * 3;
		game::replay_tiles number{1, row, 2, 3, {}};
		for (int j = 0; j < 6; j++) number.entries.push_back(uint16_t(0x86e6 + i * 6 + j));
		tiles.push_back(std::move(number));
		tiles.push_back(replay_rom_image(machine, 4, row, rom_word(machine, 0xfd49a1 + order[i].color * 4, 4)));
	}
	return tiles;
}

std::vector<game::replay_tiles> replay_caption_tiles(model1 &machine)
{
	auto standings = replay_standings_tiles(machine);
	const auto &camera = machine.replay_camera_override();
	if (!camera || camera->view < 4 || !machine.replay_camera_available()) return standings;
	if (camera->owner) {
		const auto targets = machine.replay_camera_targets();
		if (std::find(targets.begin(), targets.end(), camera->owner) == targets.end()) return standings;
	}
	const auto *rig = machine.replay_camera_rig(camera->owner ? camera->owner : machine.read32(0x501320));
	if (camera->view == 5 && !rig) return standings;
	const uint32_t text = broadcast_caption_text(machine, camera->view == 5 ? rig->cut[5] : 0);
	if (!text) return standings;
	// The monitor's map: "FROM" in the 8x8 font at row 9, then FF8926's 8x16 font at row 11, column
	// 4 (tile address 700588): each character c as (c * 2 + (83 << 7) - 40) | 8000 over the same + 1.
	game::replay_tiles from{ 7, 9, 4, 1, {} }, caption{ 4, 11, 13, 2, std::vector<uint16_t>(26) };
	for (char c : std::string_view("FROM")) from.entries.push_back(uint16_t(0x8000 | c));
	for (int i = 0; i < 13; i++) {
		const uint16_t entry = uint16_t((machine.read8(text + i) * 2 + (0x83 << 7) - 0x40) | 0x8000);
		caption.entries[i] = entry;
		caption.entries[13 + i] = uint16_t(entry + 1);
	}
	auto tiles = std::vector<game::replay_tiles>{ from, caption };
	const auto panel = replay_car_panel_tiles(machine, camera->owner ? camera->owner : machine.read32(0x501320));
	tiles.insert(tiles.end(), panel.begin(), panel.end());
	tiles.insert(tiles.end(), standings.begin(), standings.end());
	return tiles;
}

// FF54C0 redraws the LIVE monitor's car panel each frame from its followed car's record: the color
// name image (FD49A1[B6]), car number B6 + 1, rank (1B0, linked racers only), lap and speed (14).
std::vector<game::replay_tiles> replay_car_panel_tiles(model1 &machine, uint32_t car)
{
	if (car < 0x400d00 || car > 0x403280 || (car - 0x400d00) % 0x280) return {};
	// FF8926's 8x16 labels in color 3 (FF5376 draws them once).
	auto label = [](int col, int row, std::string_view text) {
		game::replay_tiles t{ col, row, int(text.size()), 2, std::vector<uint16_t>(text.size() * 2) };
		for (size_t i = 0; i < text.size(); i++) {
			t.entries[i] = uint16_t((uint8_t(text[i]) * 2 + (3 << 7) - 0x40) | 0x8000);
			t.entries[text.size() + i] = uint16_t(t.entries[i] + 1);
		}
		return t;
	};
	// FF8F88: 2x3-tile digits in color 8, right-aligned from the given column; unused places are blank.
	auto number = [](int col, int row, uint32_t value, int places) {
		game::replay_tiles t{ col, row, places * 2, 3, std::vector<uint16_t>(size_t(places) * 6, 0x8400) };
		for (int place = places - 1; place >= 0; place--) {
			const uint16_t base = uint16_t(0x8400 + (value % 10 + 0x10) * 6);
			for (int i = 0; i < 6; i++) t.entries[size_t((i / 2) * t.w + place * 2 + i % 2)] = uint16_t(base + i);
			value /= 10;
			if (!value) break;
		}
		return t;
	};
	const bool racing = !(machine.read32(0x501120) & 0x60000);
	// FF55E0 keeps the highest lap (70, signed: AI cars start at -1 behind the line) in 1B5, which
	// starts at 0.
	uint32_t lap = racing ? uint32_t(std::max<int>(0, int8_t(machine.read8(car + 0x70)))) : 0;
	if (lap < machine.read8(0x5011a4)) lap++;
	game::replay_tiles kmh{ 56, 43, 4, 3, std::vector<uint16_t>(12) };
	for (int c = 0; c < 2; c++)   // FF870D's "\x83\x84" (km/h) in color 8
		for (int i = 0; i < 6; i++)
			kmh.entries[size_t((i / 2) * 4 + c * 2 + i % 2)] = uint16_t(((0x83 + c - 0x20) * 6 + (8 << 7) + i) | 0x8000);
	std::vector<game::replay_tiles> panel{
		label(44, 41, "LAP"), number(52, 40, lap, 2),
		label(44, 44, "SPEED "), number(50, 43, racing ? machine.read16(car + 0x14) : 0, 3), kmh,
	};
	// AI cars have neither a color name nor a car number; the monitor only follows the racers.
	if (!replay_human_driver(machine, car)) return panel;
	uint32_t color = machine.read8(car + 0xb6);
	// The standalone color option (gameplay frame_end) repaints the player's red model with 40DCA2's.
	const uint32_t selected = machine.read8(0x40dca2);
	if (!machine.read8(0x40dc8c) && car == machine.read32(0x501320) && selected && selected < 8 &&
		machine.read32(car + 0x18) == machine.read32(0xfcd195 + selected * 32 + 4))
		color = selected;
	if (color >= 8) {
		fprintf(stderr, "VR replay car panel: invalid color %u for car %06x\n", color, car);
		std::abort();
	}
	game::replay_tiles name{ 44, 31, 12, 3, std::vector<uint16_t>(36) };
	for (int i = 0; i < 36; i++) name.entries[size_t(i)] = uint16_t(0x8400 + (i / 12) * 2 + i % 2);
	const auto glyphs = replay_rom_image(machine, 44, 31, rom_word(machine, 0xfd49a1 + color * 4, 4));
	for (int y = 0; y < glyphs.h; y++)
		for (int x = 0; x < glyphs.w; x++) name.entries[size_t(y * 12 + x)] = glyphs.entries[size_t(y * glyphs.w + x)];
	panel.push_back(name);
	panel.push_back(label(44, 35, "CAR N"));
	panel.push_back(game::replay_tiles{ 49, 36, 2, 1, { 0x8000 | 'o', 0x8000 | '.' } });
	panel.push_back(number(54, 34, color + 1, 1));
	const uint32_t racers = machine.read8(0x40d826), rank = machine.read8(car + 0x1b0) & 7;
	if (racers > 1 && rank < racers) {
		panel.push_back(label(44, 38, "RANK"));
		panel.push_back(number(54, 37, rank + 1, 1));
		panel.push_back(replay_rom_image(machine, 56, 38, rom_word(machine, 0xfd42b1 + (rank + 1) * 4, 4)));
	}
	return panel;
}

std::string replay_target_label(model1 &machine)
{
	const auto &camera = machine.replay_camera_override();
	if (!camera) return "Recorded car";
	if (!camera->owner) return machine.replay_camera_available()
		? "Player car" : "Player car unavailable";
	if (camera->owner < 0x400d00 || camera->owner > 0x403280 || (camera->owner - 0x400d00) % 0x280)
		return "Selected car unavailable";
	const auto targets = machine.replay_camera_targets();
	return "Car " + std::to_string((camera->owner - 0x400d00) / 0x280 + 1) +
		(!machine.replay_camera_available() || std::find(targets.begin(), targets.end(), camera->owner) == targets.end()
			? " unavailable" : "");
}

void camera_cycle::update(model1 &machine, bool pressed)
{
	const uint8_t phase = machine.work_ram()[0x1138];
	if (phase != 0x12 && phase != 0x14) {
		m_pressed = pressed;
		m_frames = 0;
		return;
	}
	if (pressed && !m_pressed) {
		// FF1482 stores the actual camera index. Cycle from it, including after a race reset.
		constexpr std::array<int, 4> next{ 3, 0, 1, 2 };   // Red -> Blue -> Yellow -> Green.
		m_view = next[machine.read8(0x501d02) & 3];
		m_frames = 6;
	}
	m_pressed = pressed;
	if (!m_frames) return;
	// FF1441: indices 0/1/2/3 are Blue/Red/Green/Yellow.
	constexpr std::array<uint8_t, 4> system{ 0x40, 0x20, 0, 0x80 };
	machine.m_inputs[0] &= uint8_t(~system[m_view]);
	if (m_view == 2) machine.m_inputs[1] &= uint8_t(~0x01);
	m_frames--;
}

bool enable_standalone_car_color(model1 &machine)
{
	if (machine.maincpu_rom().size() < 0xfcd295) {
		fprintf(stderr, "VR: cannot enable standalone car color: missing colored-model table\n");
		return false;
	}
	std::static_pointer_cast<gameplay_state>(machine.game_state())->standalone_car_color = true;
	return true;
}

bool enable_ranking_minutes(model1 &machine)
{
	// FFE74D prints race-ranking times. Reserve a character for the tens digit and use
	// the ROM's existing leading-zero-suppressing number printer.
	constexpr size_t address = 0xffe774;
	constexpr std::array<uint8_t, 21> original{
		0x1d, 0x4a, 0xbf, 0x40, 0xa0, 0x76, 0xbf, 0x0d, 0xa0, 0xe1, 0xbf,
		0x2d, 0x40, 0xbf, 0x49, 0x80, 0xf2, 0x7b, 0x00, 0x00, 0x00
	};
	constexpr std::array<uint8_t, 21> patched{
		0xef, 0x6a, 0x40, 0xa0, 0x16, 0xfc, 0xbf, 0x0d, 0xa0, 0xe2, 0xbf,
		0x2d, 0x40, 0xbf, 0x49, 0x80, 0xf2, 0xc6, 0x00, 0x00, 0x00
	};
	constexpr size_t divide_address = 0xffe76d;
	constexpr std::array<uint8_t, 7> divide_original{0xb6, 0x20, 0xf4, 0x70, 0x17, 0x00, 0x00};
	constexpr std::array<uint8_t, 7> divide_patched{0xe8, 0xf3, 0x26, 0xef, 0xff, 0x00, 0xcd};
	// Unused ROM padding: after dividing into minutes, move short times half a character
	// left and clear the trailing tile column left by a previous two-digit time.
	constexpr size_t helper_address = 0xffef26;
	std::array<uint8_t, 38> helper_original;
	helper_original.fill(0xff);
	constexpr std::array<uint8_t, 38> helper_patched{
		0xb6, 0x20, 0xf4, 0x70, 0x17, 0x00, 0x00, // divux #6000, R0
		0xbc, 0x20, 0xea, 0x63, 0x1b,             // cmp.w #10, R0; bnl return
		0xac, 0x36, 0xe2,                         // sub.w #2, R22
		0xef, 0x76, 0xef, 0x61,                   // push R22; push R1
		0x40, 0x36, 0x16, 0x1c,                  // movea.b 1C[R22], R22
		0x09, 0x21, 0xf4, 0x20,                  // mov.b #20, R1
		0xe8, 0xf3, 0xa7, 0xe8, 0xff, 0x00,      // jsr FFE8A7
		0xe7, 0x61, 0xe7, 0x76, 0xca             // pop R1; pop R22; rsr
	};
	// Move the entire time one tile right to separate it from the initials and center it
	// under GOAL TIME. There is room before the car graphic to the right of the time.
	constexpr size_t row_address = 0xfc3e47;
	constexpr std::array<uint8_t, 5> row_original{0x40, 0xa0, 0x0b, 0x32, 0xbf};
	constexpr std::array<uint8_t, 5> row_patched{0x40, 0xa0, 0x0b, 0x34, 0xbf};
	auto &rom = machine.program_rom();
	const auto supported = [&](size_t offset, const auto &before, const auto &after) {
		return rom.size() >= offset + before.size() &&
			(std::equal(before.begin(), before.end(), rom.begin() + offset) ||
			 std::equal(after.begin(), after.end(), rom.begin() + offset));
	};
	if (!supported(address, original, patched) || !supported(row_address, row_original, row_patched) ||
		!supported(divide_address, divide_original, divide_patched) ||
		!supported(helper_address, helper_original, helper_patched)) {
		fprintf(stderr, "VR: unsupported ranking time formatter; cannot display two-digit minutes\n");
		return false;
	}
	std::copy(patched.begin(), patched.end(), rom.begin() + address);
	std::copy(row_patched.begin(), row_patched.end(), rom.begin() + row_address);
	std::copy(divide_patched.begin(), divide_patched.end(), rom.begin() + divide_address);
	std::copy(helper_patched.begin(), helper_patched.end(), rom.begin() + helper_address);
	return true;
}

int monitor_type(model1 &machine)
{
	int value = -1;
	edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const int stored = e[5] & 0xff;
		if (stored <= 1) value = stored;
		else fprintf(stderr, "VR: invalid EEPROM monitor type %d; expected 4:3 or 16:9\n", stored);
		return false;
	});
	return value;
}

bool set_monitor_type(model1 &machine, int value)
{
	if (value < 0 || value > 1) {
		fprintf(stderr, "VR: invalid monitor type %d; expected 0 (4:3) or 1 (16:9)\n", value);
		return false;
	}
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const uint16_t updated = uint16_t((e[5] & 0xff00) | value);
		if (e[5] == updated) return false;
		e[5] = updated;
		return true;
	});
}

int coin_setting(model1 &machine)
{
	int value = -1;
	edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const int stored = e[8] >> 8;
		if (stored <= FREE_PLAY) value = stored;
		else fprintf(stderr, "VR: invalid EEPROM coin setting %d\n", stored);
		return false;
	});
	return value;
}

bool set_coin_setting(model1 &machine, int value)
{
	if (value < 0 || value > FREE_PLAY) {
		fprintf(stderr, "VR: invalid coin setting %d; expected 0 through %d\n", value, FREE_PLAY);
		return false;
	}
	// FC68EA derives the credit ratios and free-play flag from the game's coinage table.
	const auto &rom = machine.maincpu_rom();
	const size_t at = 0xfc6924 + size_t(value) * 4;
	if (at + 4 > rom.size()) {
		fprintf(stderr, "VR: coinage table is missing from the program ROM\n");
		return false;
	}
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const uint16_t coin = uint16_t(value << 8 | rom[at]);
		const uint16_t ratios = uint16_t(rom[at + 2] << 8 | rom[at + 3]);
		const uint16_t mode = uint16_t(rom[at + 1] << 8 | (e[10] & 0xff));
		if (e[8] == coin && e[9] == ratios && e[10] == mode) return false;
		e[8] = coin;
		e[9] = ratios;
		e[10] = mode;
		return true;
	});
}

int language_value(model1 &machine)
{
	int value = -1;
	edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const int country = e[13] & 0xff;
		if (country <= 2) value = country != 0;
		else fprintf(stderr, "VR: invalid EEPROM country %d; expected Japan, U.S. or Export\n", country);
		return false;
	});
	return value;
}

bool set_language(model1 &machine, int language)
{
	if (language < 0 || language > 1) {
		fprintf(stderr, "VR: invalid language %d; expected 0 (Japanese) or 1 (English)\n", language);
		return false;
	}
	return edit_eeprom_settings(machine, 5, [&](uint16_t *e) {
		const int country = e[13] & 0xff;
		if (country <= 2 && int(country != 0) == language) return false;
		e[13] = uint16_t((e[13] & 0xff00) | (language ? 2 : 0));
		return true;
	});
}

}
