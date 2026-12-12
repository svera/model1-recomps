#pragma once
#include <optional>

inline const char *raytrace_quality(const std::optional<bool> &enabled, bool half)
{
	return !enabled.value_or(false) ? "Off" : half ? "Half" : "Full";
}

inline void change_raytrace_quality(std::optional<bool> &enabled, bool &half, int direction)
{
	const int current = !enabled.value_or(false) ? 0 : half ? 1 : 2;
	const int next = (current + direction + 3) % 3;
	enabled = next != 0;
	if (next) half = next == 1;
}
