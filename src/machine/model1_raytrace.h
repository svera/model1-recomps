#pragma once

#include <cstdint>
#include <array>
#include <span>
#include <vector>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

struct gpu3d_rt_node;
struct gpu3d_rt_triangle;
struct gpu3d_rt_receiver;

namespace model1_raytrace {

struct triangle
{
	glm::vec3 a, b, c;
	uint32_t source;
};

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
	bool occluded(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source) const;
	bool occluded(glm::vec3 origin, const ray_direction &direction, uint32_t ignore_source) const;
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
	std::vector<triangle> m_triangles;
	std::vector<glm::vec3> m_centroids;
	std::vector<bounds> m_bounds;
	std::vector<uint32_t> m_order;
	std::vector<node> m_nodes;
};

uint32_t shadow_color(uint32_t color);

class receiver
{
public:
	receiver(const std::array<glm::vec3, 4> &points, const std::array<glm::vec2, 4> &screen,
		glm::vec3 light, uint32_t source);
	bool shadowed(const bvh &scene, float x, float y) const;
	gpu3d_rt_receiver gpu_data(uint32_t batch) const;

private:
	struct face
	{
		std::array<glm::vec3, 3> points;
		std::array<glm::vec2, 3> screen;
		glm::vec2 a{}, b{};
		glm::vec3 normal{};
		float inverse_area = 0;
	};
	std::array<face, 2> m_faces;
	ray_direction m_light;
	uint32_t m_source;
};

}
