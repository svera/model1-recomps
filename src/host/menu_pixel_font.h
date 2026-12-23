#pragma once

#include <algorithm>
#include <cmath>

struct menu_pixel_font_spacing
{
	int option_gap;
	int description_gap;
};

inline menu_pixel_font_spacing menu_pixel_font_gaps(float dp_ratio)
{
	const auto nearest = [](float size) { return std::max(1, int(std::round(size))); };
	return {
		nearest(2.0f * dp_ratio),
		nearest(dp_ratio),
	};
}
