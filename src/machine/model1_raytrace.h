#pragma once

#include <cstdint>
#include <cstddef>
#include <array>
#include <optional>
#include <limits>
#include <span>
#include <vector>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

struct gpu3d_rt_node;
struct gpu3d_rt_triangle;
struct gpu3d_rt_receiver;

namespace model1_raytrace {

constexpr uint32_t receiver_only_source = UINT32_MAX - 1;

struct triangle
{
	glm::vec3 a, b, c;
	uint32_t source;
	uint32_t color = 0;
	bool single_sided = false;
	bool reflection_decal = false;
	float emissive = 0;
	uint32_t emissive_group = UINT32_MAX;
	bool shadow_support = false;
};

struct local_light { glm::vec3 position; uint32_t source; float intensity = 1; };
constexpr size_t max_local_lights = 64;
std::vector<local_light> local_lights(std::span<const triangle> triangles);
uint32_t local_light_color(uint32_t color, float intensity);

struct hit
{
	float distance;
	uint32_t source;
	uint32_t color;
};

template <class Result>
class sample_cache
{
public:
	explicit sample_cache(int width) : m_columns((width + 1) / 2) {}

	template <class Trace>
	const Result &sample(int x, int y, Trace &&trace)
	{
		entry &e = m_columns[static_cast<std::size_t>(x / 2)];
		if (e.row != y / 2) {
			e.row = y / 2;
			e.result = trace();
		}
		return e.result;
	}

private:
	struct entry { int row = -1; Result result{}; };
	std::vector<entry> m_columns;
};

using half_reflection_cache = sample_cache<std::optional<hit>>;
using half_shadow_cache = sample_cache<bool>;
using half_light_cache = sample_cache<float>;

struct ray_direction
{
	explicit ray_direction(glm::vec3 direction);
	glm::vec3 value, inverse;
	std::array<bool, 3> parallel{};
	bool valid = false;
};

class bvh
{
public:
	explicit bvh(std::span<const triangle> triangles);
	bool update(std::span<const triangle> triangles);
	bool occluded(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source,
		float max_distance = std::numeric_limits<float>::max(), float support_distance = 0) const;
	bool occluded(glm::vec3 origin, const ray_direction &direction, uint32_t ignore_source,
		float max_distance = std::numeric_limits<float>::max(), float support_distance = 0) const;
	std::optional<hit> nearest(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source) const;
	void append_gpu(std::vector<gpu3d_rt_node> &nodes, std::vector<gpu3d_rt_triangle> &triangles) const;

private:
	struct bounds { glm::vec3 minimum, maximum; };
	struct node
	{
		glm::vec3 minimum{}, maximum{};
		uint32_t first = 0, count = 0, left = 0, right = 0;
	};

	bool split_node(uint32_t index, uint32_t first, uint32_t count);
	void build_node(uint32_t index, uint32_t first, uint32_t count);
	bool refit(std::span<const triangle> triangles);
	double cost() const;
	size_t m_input_count = 0;
	double m_build_cost = 0;
	std::vector<triangle> m_triangles;
	std::vector<glm::vec3> m_centroids;
	std::vector<bounds> m_bounds;
	std::vector<uint32_t> m_input_indices;
	std::vector<uint32_t> m_order;
	std::vector<node> m_nodes;
};

uint32_t shadow_color(uint32_t color);
uint32_t reflection_color(uint32_t color, uint32_t reflected, uint32_t strength);

class receiver
{
public:
	receiver(const std::array<glm::vec3, 4> &points, const std::array<glm::vec2, 4> &screen,
		glm::vec3 light, uint32_t source, glm::vec3 reflection_normal = {}, float shadow_support_bias = 0);
	bool shadowed(const bvh &scene, float x, float y) const;
	std::optional<hit> reflected(const bvh &scene, float x, float y) const;
	float local_illumination(const bvh &scene, std::span<const local_light> lights, float x, float y) const;
	gpu3d_rt_receiver gpu_data(uint32_t batch, uint32_t flags = 1, bool local_lighting = false) const;

private:
	struct face
	{
		std::array<glm::vec3, 3> points;
		std::array<glm::vec2, 3> screen;
		glm::vec2 a{}, b{};
		glm::vec3 normal{};
		float inverse_area = 0;
		bool lit = false;
	};
	std::array<face, 2> m_faces;
	glm::vec3 m_reflection_normal{};
	bool surface(float x, float y, glm::vec3 &origin, glm::vec3 &normal, bool lit_only = false) const;
	ray_direction m_light;
	uint32_t m_source;
	float m_shadow_support_bias;
};

}
