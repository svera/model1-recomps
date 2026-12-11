#include "model1_raytrace.h"
#include "parallel.h"
#include "../gpu/gpu3d.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace model1_raytrace {

namespace {
constexpr uint32_t LEAF_TRIANGLES = 8;
constexpr double MAX_REFIT_COST_RATIO = 2.0;

bool finite(const glm::vec3 &v)
{
	return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

glm::vec3 centroid(const triangle &t)
{
	return t.a / 3.0f + t.b / 3.0f + t.c / 3.0f;
}

bool valid_triangle(const triangle &t, glm::vec3 &center)
{
	if (!finite(t.a) || !finite(t.b) || !finite(t.c)) return false;
	const glm::vec3 normal = glm::cross(t.b - t.a, t.c - t.a);
	const float area = glm::dot(normal, normal);
	center = centroid(t);
	return std::isfinite(area) && area > 1e-12f && finite(center);
}

bool hit_box(const glm::vec3 &origin, const ray_direction &direction,
	const glm::vec3 &minimum, const glm::vec3 &maximum,
	float far_t = std::numeric_limits<float>::max())
{
	float near_t = 0.0f;
	for (int axis = 0; axis < 3; axis++) {
		if (direction.parallel[axis]) {
			if (origin[axis] < minimum[axis] || origin[axis] > maximum[axis]) return false;
			continue;
		}
		const float inverse = direction.inverse[axis];
		float a = (minimum[axis] - origin[axis]) * inverse;
		float b = (maximum[axis] - origin[axis]) * inverse;
		if (a > b) std::swap(a, b);
		near_t = std::max(near_t, a);
		far_t = std::min(far_t, b);
		if (near_t > far_t) return false;
	}
	return far_t > 1e-4f;
}

bool hit_triangle(const glm::vec3 &origin, const glm::vec3 &direction, const triangle &t, float *hit_distance = nullptr)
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
	if (distance <= 1e-4f || !std::isfinite(distance)) return false;
	if (hit_distance) *hit_distance = distance;
	return true;
}
}

ray_direction::ray_direction(glm::vec3 direction) : value(direction), inverse(0)
{
	valid = finite(direction) && glm::dot(direction, direction) >= 1e-12f;
	if (!valid) return;
	for (int axis = 0; axis < 3; axis++) {
		parallel[axis] = std::abs(direction[axis]) < 1e-8f;
		if (!parallel[axis]) inverse[axis] = 1.0f / direction[axis];
	}
}

bvh::bvh(std::span<const triangle> triangles) : m_input_count(triangles.size())
{
	m_triangles.reserve(triangles.size());
	m_centroids.reserve(triangles.size());
	m_bounds.reserve(triangles.size());
	m_input_indices.reserve(triangles.size());
	for (size_t i = 0; i < triangles.size(); i++) {
		const triangle &t = triangles[i];
		glm::vec3 center;
		if (!valid_triangle(t, center)) continue;
		m_triangles.push_back(t);
		m_centroids.push_back(center);
		m_bounds.push_back({glm::min(t.a, glm::min(t.b, t.c)), glm::max(t.a, glm::max(t.b, t.c))});
		m_input_indices.push_back(uint32_t(i));
	}
	if (m_triangles.empty()) return;
	m_order.resize(m_triangles.size());
	std::iota(m_order.begin(), m_order.end(), 0);
	m_nodes.resize(std::bit_ceil((m_triangles.size() + LEAF_TRIANGLES - 1) / LEAF_TRIANGLES) * 2 - 1);
	if (m_triangles.size() < 8192) {
		build_node(0, 0, uint32_t(m_order.size()));
	} else {
		struct job { uint32_t index, first, count; };
		std::vector<job> jobs{{0, 0, uint32_t(m_order.size())}};
		for (int level = 0; level < 3; level++) {
			std::vector<job> next(jobs.size() * 2);
			// Each job partitions its own triangle range and writes a distinct node.
			parallel_jobs(int(jobs.size()), [&](int i) {
				const job &j = jobs[i];
				if (!split_node(j.index, j.first, j.count)) return;
				const uint32_t left_count = j.count / 2;
				next[2 * i] = {2 * j.index + 1, j.first, left_count};
				next[2 * i + 1] = {2 * j.index + 2, j.first + left_count, j.count - left_count};
			});
			next.erase(std::remove_if(next.begin(), next.end(), [](const job &j) { return !j.count; }), next.end());
			jobs = std::move(next);
		}
		parallel_jobs(int(jobs.size()), [&](int i) {
			const job &j = jobs[i];
			build_node(j.index, j.first, j.count);
		});
	}
	m_build_cost = cost();
}

bool bvh::update(std::span<const triangle> triangles)
{
	if (refit(triangles)) return true;
	*this = bvh(triangles);
	return false;
}

bool bvh::refit(std::span<const triangle> triangles)
{
	if (triangles.size() != m_input_count || m_nodes.empty()) return false;
	size_t valid = 0;
	for (size_t i = 0; i < triangles.size(); i++) {
		const triangle &t = triangles[i];
		glm::vec3 center;
		if (!valid_triangle(t, center)) continue;
		if (valid == m_input_indices.size() || m_input_indices[valid] != i) return false;
		m_triangles[valid] = t;
		m_bounds[valid] = {glm::min(t.a, glm::min(t.b, t.c)), glm::max(t.a, glm::max(t.b, t.c))};
		valid++;
	}
	if (valid != m_input_indices.size()) return false;
	for (size_t i = m_nodes.size(); i-- > 0;) {
		node &n = m_nodes[i];
		if (n.count) {
			n.minimum = glm::vec3(std::numeric_limits<float>::max());
			n.maximum = glm::vec3(std::numeric_limits<float>::lowest());
			for (uint32_t j = n.first; j < n.first + n.count; j++) {
				const bounds &b = m_bounds[m_order[j]];
				n.minimum = glm::min(n.minimum, b.minimum);
				n.maximum = glm::max(n.maximum, b.maximum);
			}
		} else if (n.left) {
			n.minimum = glm::min(m_nodes[n.left].minimum, m_nodes[n.right].minimum);
			n.maximum = glm::max(m_nodes[n.left].maximum, m_nodes[n.right].maximum);
		}
	}
	return cost() <= m_build_cost * MAX_REFIT_COST_RATIO;
}

double bvh::cost() const
{
	// Normalize the surface-area heuristic by the root so uniform scene scaling does not force a rebuild.
	const auto area = [](const node &n) {
		const double x = double(n.maximum.x) - n.minimum.x;
		const double y = double(n.maximum.y) - n.minimum.y;
		const double z = double(n.maximum.z) - n.minimum.z;
		return x * y + y * z + z * x;
	};
	if (m_nodes.empty()) return 0;
	const double root_area = area(m_nodes[0]);
	double total = 0;
	for (const node &n : m_nodes)
		if (n.count || n.left) total += area(n) * (n.count ? n.count : 1);
	return root_area > 0 ? total / root_area : 0;
}

bool bvh::split_node(uint32_t index, uint32_t first, uint32_t count)
{
	node current;
	current.minimum = glm::vec3(std::numeric_limits<float>::max());
	current.maximum = glm::vec3(std::numeric_limits<float>::lowest());
	glm::vec3 centroid_min = current.minimum, centroid_max = current.maximum;
	for (uint32_t i = first; i < first + count; i++) {
		const uint32_t triangle_index = m_order[i];
		current.minimum = glm::min(current.minimum, m_bounds[triangle_index].minimum);
		current.maximum = glm::max(current.maximum, m_bounds[triangle_index].maximum);
		const glm::vec3 c = m_centroids[triangle_index];
		centroid_min = glm::min(centroid_min, c);
		centroid_max = glm::max(centroid_max, c);
	}
	m_nodes[index] = current;
	if (count <= LEAF_TRIANGLES) {
		m_nodes[index].first = first;
		m_nodes[index].count = count;
		return false;
	}

	const glm::vec3 extent = centroid_max - centroid_min;
	const int axis = extent.x > extent.y && extent.x > extent.z ? 0 : extent.y > extent.z ? 1 : 2;
	const uint32_t middle = first + count / 2;
	std::nth_element(m_order.begin() + first, m_order.begin() + middle, m_order.begin() + first + count,
		[this, axis](uint32_t a, uint32_t b) {
			const float ca = m_centroids[a][axis], cb = m_centroids[b][axis];
			return ca != cb ? ca < cb : a < b;
		});
	m_nodes[index].left = 2 * index + 1;
	m_nodes[index].right = 2 * index + 2;
	return true;
}

void bvh::build_node(uint32_t index, uint32_t first, uint32_t count)
{
	if (!split_node(index, first, count)) return;
	const uint32_t left_count = count / 2;
	build_node(2 * index + 1, first, left_count);
	build_node(2 * index + 2, first + left_count, count - left_count);
}

bool bvh::occluded(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source, float max_distance,
	float support_distance) const
{
	return occluded(origin, ray_direction(direction), ignore_source, max_distance, support_distance);
}

bool bvh::occluded(glm::vec3 origin, const ray_direction &direction, uint32_t ignore_source, float max_distance,
	float support_distance) const
{
	if (m_nodes.empty() || !finite(origin) || !direction.valid || !(max_distance > 0)) return false;

	std::array<uint32_t, 64> pending{};
	size_t count = 1;
	pending[0] = 0;
	while (count) {
		const node &n = m_nodes[pending[--count]];
		if (!hit_box(origin, direction, n.minimum, n.maximum, max_distance)) continue;
		if (n.count) {
			for (uint32_t i = n.first; i < n.first + n.count; i++) {
				const triangle &t = m_triangles[m_order[i]];
				float distance;
				if (!t.reflection_decal && t.source != ignore_source &&
					hit_triangle(origin, direction.value, t, &distance) && distance < max_distance &&
					(!t.shadow_support || distance > support_distance)) return true;
			}
		} else if (count + 2 <= pending.size()) {
			pending[count++] = n.left;
			pending[count++] = n.right;
		}
	}
	return false;
}

std::vector<local_light> local_lights(std::span<const triangle> triangles)
{
	std::vector<local_light> lights;
	struct cluster { glm::vec3 sum{0}; size_t count = 0; uint32_t source = 0; float intensity = 0; };
	std::vector<cluster> clusters;
	std::unordered_map<uint32_t, size_t> groups;
	for (size_t i = 0; i + 1 < triangles.size(); i += 2) {
		const triangle &a = triangles[i], &b = triangles[i + 1];
		if (!a.emissive || !b.emissive || a.source != b.source) continue;
		const glm::vec3 normal = glm::cross(a.b - a.a, a.c - a.a);
		const float length = glm::length(normal);
		if (!std::isfinite(length) || length < 1e-6f) continue;
		if (a.emissive_group != UINT32_MAX) {
			if (a.emissive_group != b.emissive_group) continue;
			const glm::vec3 center = centroid(a);
			if (!finite(center)) continue;
			const auto [it, inserted] = groups.emplace(a.emissive_group, clusters.size());
			if (inserted) clusters.push_back({glm::vec3(0), 0, a.source});
			auto &group = clusters[it->second];
			group.sum += center;
			group.intensity += a.emissive;
			group.count++;
			continue;
		}
		const glm::vec3 position = (a.a + a.b + a.c + b.c) * 0.25f + normal * (0.15f / length);
		if (finite(position)) lights.push_back({position, a.source, a.emissive});
	}
	for (const auto &group : clusters) {
		const glm::vec3 position = group.sum / float(group.count);
		if (finite(position)) lights.push_back({position, group.source, group.intensity / float(group.count)});
	}
	if (lights.size() > max_local_lights) {
		std::partial_sort(lights.begin(), lights.begin() + max_local_lights, lights.end(),
			[](const local_light &a, const local_light &b) {
				return glm::dot(a.position, a.position) < glm::dot(b.position, b.position);
			});
		lights.resize(max_local_lights);
	}
	return lights;
}

uint32_t local_light_color(uint32_t color, float intensity)
{
	const float amount = std::clamp(intensity, 0.0f, 1.0f);
	uint32_t result = color & 0xff000000u;
	for (const auto [shift, strength] : {std::pair{16, 100}, std::pair{8, 82}, std::pair{0, 8}})
		result |= std::min(255u, ((color >> shift) & 255u) + uint32_t(amount * strength + 0.5f)) << shift;
	return result;
}

std::optional<hit> bvh::nearest(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source) const
{
	const ray_direction ray(direction);
	if (m_nodes.empty() || !finite(origin) || !ray.valid) return std::nullopt;
	std::optional<hit> closest;
	std::array<uint32_t, 64> pending{};
	size_t count = 1;
	pending[0] = 0;
	while (count) {
		const node &n = m_nodes[pending[--count]];
		if (!hit_box(origin, ray, n.minimum, n.maximum,
			closest ? closest->distance : std::numeric_limits<float>::max())) continue;
		if (n.count) {
			for (uint32_t i = n.first; i < n.first + n.count; i++) {
				const triangle &t = m_triangles[m_order[i]];
				float distance;
				if (t.source != ignore_source && hit_triangle(origin, direction, t, &distance) &&
					(!closest || distance < closest->distance)) {
					const bool underside = t.single_sided &&
						glm::dot(glm::cross(t.b - t.a, t.c - t.a), direction) > 0;
					closest = hit{distance, t.source, underside ? 0x202020u : t.color};
				}
			}
		} else if (count + 2 <= pending.size()) {
			pending[count++] = n.left;
			pending[count++] = n.right;
		}
	}
	return closest;
}

void bvh::append_gpu(std::vector<gpu3d_rt_node> &nodes, std::vector<gpu3d_rt_triangle> &triangles) const
{
	for (const node &n : m_nodes)
		nodes.push_back({{n.minimum.x, n.minimum.y, n.minimum.z}, {n.maximum.x, n.maximum.y, n.maximum.z},
			n.first, n.count, n.left, n.right});
	for (uint32_t index : m_order) {
		const triangle &t = m_triangles[index];
		triangles.push_back({{t.a.x, t.a.y, t.a.z}, {t.b.x, t.b.y, t.b.z},
			{t.c.x, t.c.y, t.c.z}, t.source, (t.color & 0x00ffffffu) |
				(t.single_sided ? RT_SINGLE_SIDED : 0u) |
				(t.reflection_decal ? RT_REFLECTION_DECAL : 0u) |
				(t.shadow_support ? RT_SHADOW_SUPPORT : 0u)});
	}
}

uint32_t shadow_color(uint32_t color)
{
	constexpr uint32_t strength = 128;
	uint32_t shaded = color & 0xff000000u;
	for (int shift : { 0, 8, 16 })
		shaded |= ((((color >> shift) & 0xffu) * strength + 127) / 255) << shift;
	return shaded;
}

uint32_t reflection_color(uint32_t color, uint32_t reflected, uint32_t strength)
{
	uint32_t mixed = color & 0xff000000u;
	for (int shift : {0, 8, 16})
		mixed |= (((((color >> shift) & 0xffu) * (255 - strength)) +
			(((reflected >> shift) & 0xffu) * strength) + 127) / 255) << shift;
	return mixed;
}

receiver::receiver(const std::array<glm::vec3, 4> &points, const std::array<glm::vec2, 4> &screen,
	glm::vec3 light, uint32_t source, glm::vec3 reflection_normal, float shadow_support_bias)
	: m_light(light), m_source(source), m_shadow_support_bias(shadow_support_bias)
{
	const float normal_length = glm::length(reflection_normal);
	if (std::isfinite(normal_length) && normal_length > 1e-6f)
		m_reflection_normal = reflection_normal / normal_length;
	constexpr int indices[2][3] = { {0, 1, 2}, {0, 2, 3} };
	for (int i = 0; i < 2; i++) {
		face &f = m_faces[i];
		for (int k = 0; k < 3; k++) {
			f.points[k] = points[indices[i][k]];
			f.screen[k] = screen[indices[i][k]];
		}
		const glm::vec2 a = f.screen[1] - f.screen[0], b = f.screen[2] - f.screen[0];
		f.a = a;
		f.b = b;
		const float area = a.x * b.y - a.y * b.x;
		glm::vec3 n = glm::cross(f.points[1] - f.points[0], f.points[2] - f.points[0]);
		const float length = glm::length(n);
		if (!std::isfinite(area) || std::abs(area) < 1e-6f || !std::isfinite(length) || length < 1e-6f ||
			f.points[0].z <= 0 || f.points[1].z <= 0 || f.points[2].z <= 0) continue;
		n /= length;
		if (glm::dot(n, -f.points[0]) < 0) n = -n;
		f.normal = n;
		f.inverse_area = 1 / area;
		f.lit = glm::dot(n, light) > 1e-4f;
	}
}

bool receiver::surface(float x, float y, glm::vec3 &origin, glm::vec3 &normal, bool lit_only) const
{
	for (const face &f : m_faces) {
		if (!f.inverse_area) continue;
		if (lit_only && !f.lit) continue;
		const glm::vec2 p = glm::vec2(x, y) - f.screen[0];
		const float u = (p.x * f.b.y - p.y * f.b.x) * f.inverse_area;
		const float v = (f.a.x * p.y - f.a.y * p.x) * f.inverse_area;
		if (u < -0.01f || v < -0.01f || u + v > 1.01f) continue;
		const float w0 = (1 - u - v) / f.points[0].z;
		const float w1 = u / f.points[1].z;
		const float w2 = v / f.points[2].z;
		const float total = w0 + w1 + w2;
		if (!std::isfinite(total) || total <= 0) continue;
		origin = (f.points[0] * w0 + f.points[1] * w1 + f.points[2] * w2) / total;
		normal = f.normal;
		return true;
	}
	return false;
}

bool receiver::shadowed(const bvh &scene, float x, float y) const
{
	glm::vec3 origin, normal;
	if (!surface(x, y, origin, normal, true)) return false;
	const float bias = std::max(0.002f, glm::length(origin) * 1e-4f);
	return scene.occluded(origin + normal * bias, m_light, m_source, std::numeric_limits<float>::max(),
		m_shadow_support_bias / glm::dot(normal, m_light.value));
}

std::optional<hit> receiver::reflected(const bvh &scene, float x, float y) const
{
	glm::vec3 origin, normal;
	if (!surface(x, y, origin, normal)) return std::nullopt;
	const float length = glm::length(origin);
	if (!std::isfinite(length) || length < 1e-6f) return std::nullopt;
	const glm::vec3 direction = glm::reflect(origin / length,
		glm::dot(m_reflection_normal, m_reflection_normal) > 0 ? m_reflection_normal : normal);
	const float bias = std::max(0.002f, length * 1e-4f);
	return scene.nearest(origin + normal * bias, direction, m_source);
}

float receiver::local_illumination(const bvh &scene, std::span<const local_light> lights, float x, float y) const
{
	glm::vec3 origin, normal;
	if (!surface(x, y, origin, normal)) return 0;
	const float bias = std::max(0.002f, glm::length(origin) * 1e-4f);
	const glm::vec3 start = origin + normal * bias;
	float intensity = 0;
	for (const local_light &light : lights) {
		if (light.source == m_source) continue;
		const glm::vec3 delta = light.position - start;
		const float distance = glm::length(delta);
		if (!(distance > 1e-4f && distance < 16.0f)) continue;
		const glm::vec3 direction = delta / distance;
		const float cosine = glm::dot(normal, direction);
		if (cosine <= 0 || scene.occluded(start, direction, m_source, distance, m_shadow_support_bias / cosine)) continue;
		const float falloff = 1.0f - distance / 16.0f;
		intensity += light.intensity * 2.0f * cosine * falloff * falloff;
	}
	return intensity;
}

gpu3d_rt_receiver receiver::gpu_data(uint32_t batch, uint32_t flags, bool local_lighting) const
{
	gpu3d_rt_receiver data{};
	data.source = m_source;
	data.batch = batch;
	data.flags = flags;
	data.shadow_support_bias = m_shadow_support_bias;
	data.reflection_normal[0] = m_reflection_normal.x;
	data.reflection_normal[1] = m_reflection_normal.y;
	data.reflection_normal[2] = m_reflection_normal.z;
	for (int i = 0; i < 2; i++) {
		const face &f = m_faces[i];
		gpu3d_rt_face &out = data.faces[i];
		for (int k = 0; k < 3; k++) {
			out.points[k][0] = f.points[k].x;
			out.points[k][1] = f.points[k].y;
			out.points[k][2] = f.points[k].z;
		}
		out.screen[0] = f.screen[0].x; out.screen[1] = f.screen[0].y;
		out.a[0] = f.a.x; out.a[1] = f.a.y;
		out.b[0] = f.b.x; out.b[1] = f.b.y;
		out.normal[0] = f.normal.x; out.normal[1] = f.normal.y; out.normal[2] = f.normal.z;
		out.inverse_area = local_lighting || (flags & (RT_WATER | RT_CAR)) || f.lit
			? f.inverse_area : 0;
	}
	return data;
}

}
