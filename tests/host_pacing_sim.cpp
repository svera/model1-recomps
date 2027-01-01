#include "../src/host/audio_frame_clock.h"
#include "../src/host/cabinet_display.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr double FRAME_HZ = 16000000.0 / (656.0 * 424.0);
constexpr Uint64 NS = 1000000000ull;
constexpr Uint64 DISPLAY_PERIOD = NS / 120;
constexpr Uint64 START = NS;
constexpr Uint64 WARMUP = 2 * NS;
constexpr Uint64 DURATION = 12 * NS;

enum class workload { constant, variable, stall };
struct scenario {
	const char *name;
	int fps;
	workload kind;
	Uint64 render_ns;
};

struct result {
	int pictures = 0, stale_deadlines = 0;
	double seconds = 0;
	std::vector<double> intervals_ms, motion_error_ms;
};

Uint64 render_time(const scenario &s, int picture)
{
	if (s.kind == workload::variable) {
		constexpr Uint64 times[] = {8403361, 9090909, 10000000, 11111111, 9090909};
		return times[picture % 5];
	}
	if (s.kind == workload::stall && picture % 120 == 60) return 25000000;
	return s.render_ns;
}

result simulate(const scenario &s, bool even_pacing)
{
	audio_frame_clock clock(FRAME_HZ);
	double pass_avg = 0, even_real = 0, even_shown = 0;
	Uint64 now = START, last = now, deadline = 0, last_present = START;
	Uint64 previous_present = 0;
	double previous_picture_time = 0;
	int frames = 0, picture = 0;
	result out;
	while (now < START + DURATION) {
		const double elapsed = std::min(0.1, double(now - last) / NS);
		last = now;
		const double refresh_hz = even_pacing ? 120.0 : 0;
		const double paced = refresh_paced_elapsed(elapsed, refresh_hz, pass_avg, even_real, even_shown);
		const double measured_hz = measured_refresh_hz(pass_avg, refresh_hz);
		clock.update(paced, 3.0);
		while (clock.due()) {
			clock.advance();
			frames++;
		}

		if (!deadline || now >= deadline) {
			const double live_hz = refresh_hz > 0 ? (measured_hz > 0 ? measured_hz : refresh_hz) : 0;
			deadline = next_cabinet_picture(deadline, now, s.fps, live_hz);
			if (deadline <= now && now >= START + WARMUP) out.stale_deadlines++;
			const double picture_time = (frames + clock.fraction()) / FRAME_HZ;
			const Uint64 ready = now + render_time(s, picture++);
			const Uint64 present = std::max(ready, last_present + DISPLAY_PERIOD);
			assert(present >= last_present + DISPLAY_PERIOD);
			last_present = present;
			if (present >= START + WARMUP && previous_present >= START + WARMUP) {
				const double interval = double(present - previous_present) / NS;
				out.intervals_ms.push_back(interval * 1000);
				out.motion_error_ms.push_back(std::fabs((picture_time - previous_picture_time) - interval) * 1000);
				out.seconds += interval;
				out.pictures++;
			}
			previous_present = present;
			previous_picture_time = picture_time;
			now = present;
		}

		now += 10000; // Modeled loop overhead also advances time when a deadline is already late.
		Uint64 wake = now + 8000000;
		if (!clock.due())
			wake = std::min(wake, last + Uint64(clock.until_next() * NS));
		if (deadline) wake = std::min(wake, deadline);
		if (wake > now) now = wake;
	}
	assert(out.pictures > 0 && out.seconds > 0);
	return out;
}

double percentile(std::vector<double> values, double fraction)
{
	assert(!values.empty());
	std::sort(values.begin(), values.end());
	return values[size_t(std::ceil(fraction * values.size())) - 1];
}
}

int main()
{
	{
		audio_frame_clock clock(FRAME_HZ);
		clock.update(0.2 / FRAME_HZ);
		const double before = clock.fraction();
		assert(std::fabs(clock.picture_fraction(0.3 / FRAME_HZ) - 0.5) < 1e-9);
		assert(clock.picture_fraction(-1) == before);
		assert(clock.picture_fraction(2 / FRAME_HZ) == 1.0);
		assert(clock.fraction() == before && !clock.due());
		clock.update(0.9 / FRAME_HZ);
		assert(clock.due());
		clock.advance();
		assert(std::fabs(clock.fraction() - 0.1) < 1e-9);
	}
	{
		audio_frame_clock clock(FRAME_HZ);
		const double clock_times[] = {0.1, 0.2, 1.1, 1.2};
		const double picture_times[] = {0.15, 0.9, 1.15, 1.9};
		double last_clock = 0, previous_base = 0, previous_late = 0;
		double base_error = 0, late_error = 0;
		int frames = 0;
		for (int i = 0; i < 4; i++) {
			clock.update((clock_times[i] - last_clock) / FRAME_HZ);
			while (clock.due()) { clock.advance(); frames++; }
			const double base = frames + clock.fraction();
			const double late = frames + clock.picture_fraction((picture_times[i] - clock_times[i]) / FRAME_HZ);
			if (i) {
				const double step = picture_times[i] - picture_times[i - 1];
				base_error += std::fabs(base - previous_base - step);
				late_error += std::fabs(late - previous_late - step);
			}
			previous_base = base;
			previous_late = late;
			last_clock = clock_times[i];
		}
		assert(base_error > 1 && late_error < 1e-9);
	}
	for (int fps : {60, 120})
		for (double refresh_hz : {119.88, 120.0, 144.0, 240.0}) {
			const Uint64 period = NS / fps;
			const Uint64 deadline = NS;
			const double refresh_period = 1e9 / refresh_hz;
			const double picture_refreshes = period / refresh_period;
			const double whole_refreshes = std::round(picture_refreshes);
			const Uint64 aligned_period = whole_refreshes >= 1 &&
				std::fabs(picture_refreshes - whole_refreshes) < 0.02 ?
				Uint64(std::llround(refresh_period)) * Uint64(whole_refreshes) : period;
			assert(next_cabinet_picture(deadline, deadline - 1, fps, refresh_hz) == deadline);
			assert(next_cabinet_picture(deadline, deadline, fps, refresh_hz) == deadline + aligned_period);
			assert(next_cabinet_picture(deadline, deadline + 5 * aligned_period, fps, refresh_hz) == deadline + 6 * aligned_period);
			const Uint64 late = deadline + 5 * aligned_period + aligned_period / 2;
			const Uint64 next = next_cabinet_picture(deadline, late, fps, refresh_hz);
			assert(next == deadline + 6 * aligned_period);
			assert(next > late && next - late <= aligned_period);
		}
	const scenario scenarios[] = {
		{"120 FPS, fast renderer", 120, workload::constant, 6000000},
		{"120 FPS, 119 Hz workload", 120, workload::constant, 8403361},
		{"120 FPS, 110 Hz workload", 120, workload::constant, 9090909},
		{"120 FPS, 100 Hz workload", 120, workload::constant, 10000000},
		{"120 FPS, 90 Hz workload", 120, workload::constant, 11111111},
		{"120 FPS, variable 90-119", 120, workload::variable, 0},
		{"120 FPS, 25 ms stalls", 120, workload::stall, 6000000},
		{"60 FPS, 25 ms stalls", 60, workload::stall, 6000000},
	};
	std::puts("Model: 120 Hz maximum VRR, ideal 3-frame audio queue, synchronous render/present");
	std::puts("No GPU queue, game-simulation cost, compositor, scanout, or frame generation is modeled.");
	std::puts("A 10 us loop overhead is assumed; statistics exclude the first 2 seconds.");
	std::puts("Motion error is the absolute difference between consecutive picture-time and present-time steps.");
	std::puts("Scenario                      pacing  presents/s  interval p95/max ms  motion error p95/max ms  stale");
	for (const auto &s : scenarios) {
		for (bool even : {true, false}) {
			const auto r = simulate(s, even);
			const double rate = r.pictures / r.seconds;
			if (s.kind == workload::constant && s.render_ns == 6000000)
				assert(std::fabs(rate - 120) < 0.1);
			if (s.kind == workload::variable)
				assert(rate >= 90 && rate <= 119);
			if (s.kind == workload::stall)
				assert(percentile(r.intervals_ms, 1) >= 25);
			assert(r.stale_deadlines == 0);
			printf("%-29s %-6s %9.2f  %8.3f/%6.3f        %8.3f/%6.3f %6d\n",
				s.name, even ? "on" : "off", rate,
				percentile(r.intervals_ms, .95), percentile(r.intervals_ms, 1),
				percentile(r.motion_error_ms, .95), percentile(r.motion_error_ms, 1), r.stale_deadlines);
		}
	}
}
