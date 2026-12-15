#pragma once
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>

inline SDL_Point startup_window_size(int base_width, int base_height, float aspect, SDL_Point usable)
{
	double width = base_width, height = base_height;
	if (aspect > 0) {
		height = std::sqrt(width * height / aspect);
		width = height * aspect;
	}
	if (usable.x > 0 && usable.y > 0) {
		const int max_width = std::max(1, int(usable.x * 0.9));
		const int max_height = std::max(1, int(usable.y * 0.9));
		const double scale = std::min({1.0, max_width / width, max_height / height});
		width *= scale;
		height *= scale;
	}
	return {std::max(1, int(std::lround(width))), std::max(1, int(std::lround(height)))};
}
