#include "../src/host/window_size.h"
#include <cassert>
#include <cstdio>

static void check_size(SDL_Point actual, int width, int height)
{
	if (actual.x != width || actual.y != height)
		std::fprintf(stderr, "window size %dx%d, expected %dx%d\n", actual.x, actual.y, width, height);
	assert(actual.x == width && actual.y == height);
}

int main()
{
	const SDL_Point large_display{10000, 10000};
	for (int scale = 1; scale <= 6; ++scale) {
		check_size(startup_window_size(scale, 4.0f / 3, large_display, 1),
			512 * scale, 384 * scale);
		check_size(startup_window_size(scale, 4.0f / 3, large_display, 2),
			256 * scale, 192 * scale);
	}

	check_size(startup_window_size(2, 16.0f / 9, large_display, 1), 1365, 768);
	check_size(startup_window_size(2, 8.0f / 3, large_display, 1), 2048, 768);
	check_size(startup_window_size(6, 4.0f / 3, {1920, 1080}, 1), 1024, 768);
	check_size(startup_window_size(6, 4.0f / 3, {1920, 1080}, 2), 1280, 960);
	check_size(startup_window_size(6, 48.0f / 9, {1280, 800}, 1), 1152, 216);
	check_size(startup_window_size(3, 4.0f / 3, {800, 600}, 1), 512, 384);
	check_size(startup_window_size(1, 4.0f / 3, {100, 100}, 1), 90, 67);
	check_size(startup_window_size(2, 4.0f / 3, {}, 1), 1024, 768);
	check_size(startup_window_size(1, 4.0f / 3, {1, 1}, 1), 1, 1);
	check_size(startup_window_size(1, 4.0f / 3, large_display, 1.5f), 341, 256);
	puts("Host window size: render scales, aspect ratios, display limits and pixel density passed");
}
