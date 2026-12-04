#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>

namespace motion_blur {

inline glm::mat4 camera(const float *m)
{
	return glm::mat4(glm::vec4(m[0], m[1], m[2], 0), glm::vec4(m[3], m[4], m[5], 0),
		glm::vec4(m[6], m[7], m[8], 0), glm::vec4(m[9], m[10], m[11], 1));
}

inline float radial_strength(int strength, float speed_kmh)
{
	if (strength < 1 || strength > 2 || !std::isfinite(speed_kmh)) return 0;
	return std::clamp(speed_kmh / 320.0f, 0.0f, 1.0f) * (strength == 1 ? 0.025f : 0.05f);
}

struct history
{
	glm::mat4 previous{1};
	double time = -1;
	int width = 0, height = 0;
	uint32_t view = 0;

	void reset() { time = -1; }
	bool advance(const glm::mat4 &current, double now, int w, int h, uint32_t identity, float cut_distance)
	{
		const double elapsed = now - time;
		const glm::vec3 eye(glm::affineInverse(current)[3]), old_eye(glm::affineInverse(previous)[3]);
		const glm::mat3 turn = glm::mat3(current) * glm::transpose(glm::mat3(previous));
		const float cosine = (turn[0][0] + turn[1][1] + turn[2][2] - 1) * 0.5f;
		const bool valid = time >= 0 && std::isfinite(now) && elapsed > 0 && elapsed <= 0.1 &&
			w == width && h == height && identity == view && cosine > 0.9f &&
			glm::length(eye - old_eye) <= cut_distance;
		previous = current;
		time = std::isfinite(now) ? now : -1;
		width = w; height = h; view = identity;
		return valid;
	}
};

}
