#include "../src/host/window_size.h"
#include <cassert>
#include <cstdio>

static void check_shape(SDL_Point size, float aspect)
{
	assert(size.x > 0 && size.y > 0);
	assert(std::fabs(size.x - size.y * double(aspect)) <= (1 + double(aspect)) / 2 + 0.001);
}

int main()
{
	const SDL_Point large_display{10000, 10000};
	for (const auto base : {SDL_Point{1366, 768}, SDL_Point{1280, 480},
			SDL_Point{800, 600}, SDL_Point{640, 480}}) {
		const auto automatic = startup_window_size(base.x, base.y, 0, large_display);
		assert(automatic.x == base.x && automatic.y == base.y);
		for (float aspect : {4.0f / 3, 16.0f / 10, 16.0f / 9, 64.0f / 27, 32.0f / 9, 48.0f / 9}) {
			const auto size = startup_window_size(base.x, base.y, aspect, large_display);
			check_shape(size, aspect);
			const double area = double(base.x) * base.y;
			assert(std::fabs(double(size.x) * size.y - area) <= (size.x + size.y) / 2.0 + 1);
		}
	}

	const auto wide = startup_window_size(1366, 768, 48.0f / 9, {1280, 800});
	check_shape(wide, 48.0f / 9);
	assert(wide.x == 1152 && wide.y <= 720);

	const auto tall = startup_window_size(1366, 768, 4.0f / 3, {1920, 600});
	check_shape(tall, 4.0f / 3);
	assert(tall.y == 540 && tall.x <= 1728);

	const auto automatic = startup_window_size(1366, 768, 0, {800, 600});
	check_shape(automatic, 1366.0f / 768);
	assert(automatic.x == 720 && automatic.y <= 540);

	const auto rounded = startup_window_size(1366, 768, 64.0f / 27, {1001, 701});
	check_shape(rounded, 64.0f / 27);
	assert(rounded.x == 900 && rounded.y <= 630);

	const auto no_bounds = startup_window_size(1366, 768, 4.0f / 3, {});
	const auto uncapped = startup_window_size(1366, 768, 4.0f / 3, large_display);
	assert(no_bounds.x == uncapped.x && no_bounds.y == uncapped.y);

	const auto tiny = startup_window_size(1366, 768, 48.0f / 9, {1, 1});
	assert(tiny.x == 1 && tiny.y == 1);
	printf("Host window size: picture shapes, startup areas, display fitting and rounding passed\n");
}
