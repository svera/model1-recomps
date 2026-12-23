#pragma once
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>

inline SDL_Point startup_window_size(int requested_scale, float aspect, SDL_Point usable, float pixel_density)
{
	const double base_height = 384.0 / pixel_density;
	const double base_width = base_height * aspect;
	int scale = std::max(1, requested_scale);
	double fit = 1.0;
	if (usable.x > 0 && usable.y > 0) {
		const int max_width = std::max(1, int(usable.x * 0.9));
		const int max_height = std::max(1, int(usable.y * 0.9));
		while (scale > 1 && (std::lround(base_width * scale) > max_width ||
			std::lround(base_height * scale) > max_height))
			--scale;
		fit = std::min({1.0, max_width / (base_width * scale), max_height / (base_height * scale)});
	}
	return {std::max(1, int(std::lround(base_width * scale * fit))),
		std::max(1, int(std::lround(base_height * scale * fit)))};
}
