#pragma once

#include <cstdint>
#include <array>
#include <span>
#include <vector>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace model1_raytrace {

struct triangle
{
	glm::vec3 a, b, c;
	uint32_t source;
};

class bvh
{
public:
	explicit bvh(std::span<const triangle> triangles);
	bool occluded(glm::vec3 origin, glm::vec3 direction, uint32_t ignore_source) const;

private:
	struct node
	{
		glm::vec3 minimum{}, maximum{};
		uint32_t first = 0, count = 0, left = 0, right = 0;
	};

	uint32_t build_node(uint32_t first, uint32_t count);
	std::vector<triangle> m_triangles;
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

private:
	struct face
	{
		std::array<glm::vec3, 3> points;
		std::array<glm::vec2, 3> screen;
		glm::vec3 normal{};
		float inverse_area = 0;
	};
	std::array<face, 2> m_faces;
	glm::vec3 m_light;
	uint32_t m_source;
};

}
