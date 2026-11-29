#include "model1_raytrace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace model1_raytrace {

namespace {
constexpr uint32_t LEAF_TRIANGLES = 8;

bool finite(const glm::vec3 &v)
{
	return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

glm::vec3 centroid(const triangle &t)
{
	return t.a / 3.0f + t.b / 3.0f + t.c / 3.0f;
}

bool hit_box(const glm::vec3 &origin, const glm::vec3 &direction,
	const glm::vec3 &minimum, const glm::vec3 &maximum)
{
	float near_t = 0.0f, far_t = std::numeric_limits<float>::max();
	for (int axis = 0; axis < 3; axis++) {
		if (std::abs(direction[axis]) < 1e-8f) {
			if (origin[axis] < minimum[axis] || origin[axis] > maximum[axis]) return false;
			continue;
		}
		const float inverse = 1.0f / direction[axis];
		float a = (minimum[axis] - origin[axis]) * inverse;
		float b = (maximum[axis] - origin[axis]) * inverse;
		if (a > b) std::swap(a, b);
		near_t = std::max(near_t, a);
		far_t = std::min(far_t, b);
		if (near_t > far_t) return false;
	}
	return far_t > 1e-4f;
}

bool hit_triangle(const glm::vec3 &origin, const glm::vec3 &direction, const triangle &t)
{
	const glm::vec3 edge1 = t.b - t.a, edge2 = t.c - t.a;
	const glm::vec3 p = glm::cross(direction, edge2);
	const float determinant = glm::dot(edge1, p);
	if (!std::isfinite(determinant) || std::abs(determinant) < 1e-8f) return false;
	const float inverse = 1.0f / determinant;
	const glm::vec3 from_a = origin - t.a;
	const float u = glm::dot(from_a, p) * inverse;
	if (u < 0.0f || u > 1.0f) return false;
	const glm::vec3 q = glm::cross(from_a, edge1);
	const float v = glm::dot(direction, q) * inverse;
	if (v < 0.0f || u + v > 1.0f) return false;
	const float distance = glm::dot(edge2, q) * inverse;
	return distance > 1e-4f && std::isfinite(distance);
}
}

bvh::bvh(std::span<const triangle> triangles)
{
	m_triangles.reserve(triangles.size());
	for (const triangle &t : triangles) {
		if (!finite(t.a) || !finite(t.b) || !finite(t.c)) continue;
		const glm::vec3 normal = glm::cross(t.b - t.a, t.c - t.a);
		const float area = glm::dot(normal, normal);
		if (!std::isfinite(area) || area <= 1e-12f || !finite(centroid(t))) continue;
		m_triangles.push_back(t);
	}
	if (m_triangles.empty()) return;
	m_order.resize(m_triangles.size());
	std::iota(m_order.begin(), m_order.end(), 0);
	m_nodes.reserve(m_triangles.size() * 2);
	build_node(0, uint32_t(m_order.size()));
}

uint32_t bvh::build_node(uint32_t first, uint32_t count)
{
	const uint32_t index = uint32_t(m_nodes.size());
	node current;
	current.minimum = glm::vec3(std::numeric_limits<float>::max());
	current.maximum = glm::vec3(std::numeric_limits<float>::lowest());
	glm::vec3 centroid_min = current.minimum, centroid_max = current.maximum;
	for (uint32_t i = first; i < first + count; i++) {
		const triangle &t = m_triangles[m_order[i]];
		for (const glm::vec3 &v : { t.a, t.b, t.c }) {
			current.minimum = glm::min(current.minimum, v);
			current.maximum = glm::max(current.maximum, v);
		}
		const glm::vec3 c = centroid(t);
		centroid_min = glm::min(centroid_min, c);
		centroid_max = glm::max(centroid_max, c);
	}
	m_nodes.push_back(current);
	if (count <= LEAF_TRIANGLES) {
		m_nodes[index].first = first;
		m_nodes[index].count = count;
		return index;
	}

	const glm::vec3 extent = centroid_max - centroid_min;
	const int axis = extent.x > extent.y && extent.x > extent.z ? 0 : extent.y > extent.z ? 1 : 2;
	const uint32_t middle = first + count / 2;
	std::nth_element(m_order.begin() + first, m_order.begin() + middle, m_order.begin() + first + count,
		[this, axis](uint32_t a, uint32_t b) {
			const float ca = centroid(m_triangles[a])[axis], cb = centroid(m_triangles[b])[axis];
			return ca != cb ? ca < cb : a < b;
		});
	const uint32_t left = build_node(first, middle - first);
	const uint32_t right = build_node(middle, first + count - middle);
	m_nodes[index].left = left;
	m_nodes[index].right = right;
	return index;
}

bool bvh::occluded(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source) const
{
	if (m_nodes.empty() || !finite(origin) || !finite(direction) ||
		glm::dot(direction, direction) < 1e-12f) return false;

	std::array<uint32_t, 64> pending{};
	size_t count = 1;
	pending[0] = 0;
	while (count) {
		const node &n = m_nodes[pending[--count]];
		if (!hit_box(origin, direction, n.minimum, n.maximum)) continue;
		if (n.count) {
			for (uint32_t i = n.first; i < n.first + n.count; i++) {
				const triangle &t = m_triangles[m_order[i]];
				if (t.source != ignore_source && hit_triangle(origin, direction, t)) return true;
			}
		} else if (count + 2 <= pending.size()) {
			pending[count++] = n.left;
			pending[count++] = n.right;
		}
	}
	return false;
}

uint32_t shadow_color(uint32_t color)
{
	constexpr uint32_t strength = 128;
	uint32_t shaded = color & 0xff000000u;
	for (int shift : { 0, 8, 16 })
		shaded |= ((((color >> shift) & 0xffu) * strength + 127) / 255) << shift;
	return shaded;
}

receiver::receiver(const std::array<glm::vec3, 4> &points, const std::array<glm::vec2, 4> &screen,
	glm::vec3 light, uint32_t source) : m_light(light), m_source(source)
{
	constexpr int indices[2][3] = { {0, 1, 2}, {0, 2, 3} };
	for (int i = 0; i < 2; i++) {
		face &f = m_faces[i];
		for (int k = 0; k < 3; k++) {
			f.points[k] = points[indices[i][k]];
			f.screen[k] = screen[indices[i][k]];
		}
		const glm::vec2 a = f.screen[1] - f.screen[0], b = f.screen[2] - f.screen[0];
		const float area = a.x * b.y - a.y * b.x;
		glm::vec3 n = glm::cross(f.points[1] - f.points[0], f.points[2] - f.points[0]);
		const float length = glm::length(n);
		if (!std::isfinite(area) || std::abs(area) < 1e-6f || !std::isfinite(length) || length < 1e-6f ||
			f.points[0].z <= 0 || f.points[1].z <= 0 || f.points[2].z <= 0) continue;
		n /= length;
		if (glm::dot(n, -f.points[0]) < 0) n = -n;
		if (glm::dot(n, light) <= 1e-4f) continue;
		f.normal = n;
		f.inverse_area = 1 / area;
	}
}

bool receiver::shadowed(const bvh &scene, float x, float y) const
{
	for (const face &f : m_faces) {
		if (!f.inverse_area) continue;
		const glm::vec2 a = f.screen[1] - f.screen[0], b = f.screen[2] - f.screen[0];
		const glm::vec2 p = glm::vec2(x, y) - f.screen[0];
		const float u = (p.x * b.y - p.y * b.x) * f.inverse_area;
		const float v = (a.x * p.y - a.y * p.x) * f.inverse_area;
		if (u < -0.01f || v < -0.01f || u + v > 1.01f) continue;
		const float w0 = (1 - u - v) / f.points[0].z;
		const float w1 = u / f.points[1].z;
		const float w2 = v / f.points[2].z;
		const float total = w0 + w1 + w2;
		if (!std::isfinite(total) || total <= 0) continue;
		const glm::vec3 origin = (f.points[0] * w0 + f.points[1] * w1 + f.points[2] * w2) / total;
		const float bias = std::max(0.002f, glm::length(origin) * 1e-4f);
		return scene.occluded(origin + f.normal * bias, m_light, m_source);
	}
	return false;
}

}
