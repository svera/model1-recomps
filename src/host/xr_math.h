#pragma once

#include <array>
#include <cstddef>
#include <cmath>
#include <optional>

namespace xr_math {

inline constexpr float hud_width_m = 1.6f;
inline constexpr float hud_distance_m = 2.0f;

struct eye_view
{
	std::array<float, 12> matrix;
	// Tangents of left, right, down and up angles.
	std::array<float, 4> tangents;
};

struct cockpit_anchor
{
	std::array<float, 3> position;
	float sin_yaw, cos_yaw, sin_half_yaw, cos_half_yaw;
};

inline std::optional<std::array<float, 2>> hud_panel_size(bool menu_open,
	const std::array<int, 2> &hud, const std::array<int, 2> &menu, float width)
{
	const auto &source = menu_open ? menu : hud;
	if (source[0] <= 0 || source[1] <= 0 || !std::isfinite(width) || width <= 0) return std::nullopt;
	// The arcade's 496x384 image fills a 4:3 display; the menu uses square pixels.
	const float pixel_height = menu_open ? 1.0f : 31.0f / 32.0f;
	const float height = width * (float(source[1]) / float(source[0])) * pixel_height;
	if (!std::isfinite(height) || height <= 0) return std::nullopt;
	return std::array<float, 2>{width, height};
}

inline std::optional<cockpit_anchor> make_cockpit_anchor(const std::array<float, 3> &position,
	const std::array<float, 4> &orientation)
{
	for (float value : position) if (!std::isfinite(value)) return std::nullopt;
	float norm = 0;
	for (float value : orientation) {
		if (!std::isfinite(value)) return std::nullopt;
		norm += value * value;
	}
	if (std::fabs(norm - 1) > 0.001f) return std::nullopt;
	const float x = orientation[0], y = orientation[1], z = orientation[2], w = orientation[3];
	const float forward_x = 2 * (x * z + w * y);
	const float forward_z = 1 - 2 * (x * x + y * y);
	if (forward_x * forward_x + forward_z * forward_z < 1e-8f) return std::nullopt;
	const float yaw = std::atan2(forward_x, forward_z);
	return cockpit_anchor{position, std::sin(yaw), std::cos(yaw), std::sin(yaw / 2), std::cos(yaw / 2)};
}

inline std::array<float, 3> cockpit_point(const cockpit_anchor &anchor, const std::array<float, 3> &point)
{
	return {anchor.position[0] + anchor.cos_yaw * point[0] + anchor.sin_yaw * point[2],
		anchor.position[1] + point[1],
		anchor.position[2] - anchor.sin_yaw * point[0] + anchor.cos_yaw * point[2]};
}

inline std::optional<eye_view> make_eye_view(const std::array<float, 3> &position,
	const std::array<float, 4> &orientation, const std::array<float, 4> &angles,
	float units_per_meter)
{
	if (!std::isfinite(units_per_meter) || units_per_meter <= 0) return std::nullopt;
	for (float value : position) if (!std::isfinite(value)) return std::nullopt;
	float norm = 0;
	for (float value : orientation) {
		if (!std::isfinite(value)) return std::nullopt;
		norm += value * value;
	}
	if (std::fabs(norm - 1) > 0.001f) return std::nullopt;
	eye_view result{};
	for (std::size_t i = 0; i < angles.size(); i++) {
		if (!std::isfinite(angles[i]) || std::fabs(angles[i]) >= 1.57079632679f)
			return std::nullopt;
		result.tangents[i] = std::tan(angles[i]);
	}
	if (result.tangents[1] - result.tangents[0] < 0.0001f ||
		result.tangents[3] - result.tangents[2] < 0.0001f) return std::nullopt;
	const float x = orientation[0], y = orientation[1], z = orientation[2], w = orientation[3];
	const float right[3] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)};
	const float up[3] = {2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)};
	const float back[3] = {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
	const float px = position[0] * units_per_meter, py = position[1] * units_per_meter;
	const float pz = position[2] * units_per_meter;
	if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return std::nullopt;
	// OpenXR looks along -Z; Model 1 projects along +Z.
	result.matrix = {
		right[0], up[0], -back[0], right[1], up[1], -back[1],
		-right[2], -up[2], back[2],
		-(right[0] * px + right[1] * py + right[2] * pz),
		-(up[0] * px + up[1] * py + up[2] * pz),
		back[0] * px + back[1] * py + back[2] * pz
	};
	return result;
}

inline std::optional<eye_view> make_anchored_eye_view(const cockpit_anchor &anchor,
	const std::array<float, 3> &position, const std::array<float, 4> &orientation,
	const std::array<float, 4> &angles, float units_per_meter)
{
	const float dx = position[0] - anchor.position[0], dz = position[2] - anchor.position[2];
	const float s = anchor.sin_half_yaw, c = anchor.cos_half_yaw;
	const float x = orientation[0], y = orientation[1], z = orientation[2], w = orientation[3];
	return make_eye_view(
		{anchor.cos_yaw * dx - anchor.sin_yaw * dz, position[1] - anchor.position[1],
			anchor.sin_yaw * dx + anchor.cos_yaw * dz},
		{c * x - s * z, c * y - s * w, c * z + s * x, c * w + s * y},
		angles, units_per_meter);
}

}
