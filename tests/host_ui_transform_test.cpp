#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>

static std::array<SDL_Vertex, 3> submitted_vertices;

static bool capture_geometry(SDL_Renderer*, SDL_Texture*, const SDL_Vertex* vertices, int count,
	const int*, int)
{
	assert(count == int(submitted_vertices.size()));
	std::copy_n(vertices, count, submitted_vertices.begin());
	return true;
}

#define SDL_RenderGeometry capture_geometry
#include "../third_party/rmlui/Backends/RmlUi_Renderer_SDL.cpp"
#undef SDL_RenderGeometry

int main()
{
	RenderInterface_SDL renderer(nullptr);
	const std::array<Rml::Vertex, 3> vertices{{
		{{25.f, 0.f}, {255, 210, 63, 255}, {0.f, 0.f}},
		{{23.f, 17.f}, {255, 210, 63, 255}, {0.f, 1.f}},
		{{27.f, 17.f}, {255, 210, 63, 255}, {1.f, 1.f}},
	}};
	const std::array<int, 3> indices{0, 1, 2};
	const auto geometry = renderer.CompileGeometry({vertices.data(), vertices.size()}, {indices.data(), indices.size()});
	const Rml::Vector2f translation{100.f, 200.f};
	for (float degrees : {-120.f, 0.f, 120.f}) {
		const float radians = degrees * std::acos(-1.f) / 180.f;
		const auto transform = Rml::Matrix4f::Translate(125.f, 225.f, 0.f) *
			Rml::Matrix4f::RotateZ(radians) * Rml::Matrix4f::Translate(-125.f, -225.f, 0.f);
		renderer.SetTransform(&transform);
		renderer.RenderGeometry(geometry, translation, 0);
		for (size_t i = 0; i < vertices.size(); i++) {
			const float x = vertices[i].position.x - 25.f;
			const float y = vertices[i].position.y - 25.f;
			assert(std::abs(submitted_vertices[i].position.x -
				(125.f + x * std::cos(radians) - y * std::sin(radians))) < 0.001f);
			assert(std::abs(submitted_vertices[i].position.y -
				(225.f + x * std::sin(radians) + y * std::cos(radians))) < 0.001f);
			assert(submitted_vertices[i].tex_coord.x == vertices[i].tex_coord.x);
			assert(submitted_vertices[i].tex_coord.y == vertices[i].tex_coord.y);
		}
	}
	renderer.SetTransform(nullptr);
	renderer.RenderGeometry(geometry, translation, 0);
	for (size_t i = 0; i < vertices.size(); i++) {
		assert(submitted_vertices[i].position.x == vertices[i].position.x + translation.x);
		assert(submitted_vertices[i].position.y == vertices[i].position.y + translation.y);
	}
	renderer.ReleaseGeometry(geometry);
	std::puts("UI transforms: steering rotations, translated origins and reset passed");
}
