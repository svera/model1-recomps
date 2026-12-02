#pragma once

#include <algorithm>
#include <cstdint>

struct xr_frame_timings
{
	uint64_t started = 0, wait = 0, image_wait = 0, eye = 0, gpu_wait = 0, work = 0;
	uint64_t max_work = 0;
	uint32_t frames = 0, over_budget = 0;

	void record(uint64_t frame_start, uint64_t frame_wait, uint64_t images, uint64_t eyes,
		uint64_t gpu, uint64_t cpu_work, int64_t display_period)
	{
		if (!frames) started = frame_start;
		++frames;
		wait += frame_wait;
		image_wait += images;
		eye += eyes;
		gpu_wait += gpu;
		work += cpu_work;
		max_work = std::max(max_work, cpu_work);
		if (display_period > 0 && cpu_work > uint64_t(display_period)) ++over_budget;
	}
};
