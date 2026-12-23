#pragma once
#include "controls.h"
#include <array>
#include <cstdio>
#include <vector>

struct gamepad_back_hold
{
	uint64_t started = 0;
	bool restart(bool down, bool was_down, bool combo, uint64_t now)
	{
		if (down && !was_down) started = now;
		return down && was_down && !combo && now - started >= 1000;
	}
};

inline bool gamepad_can_rumble(SDL_Gamepad *pad)
{
	return pad && SDL_GamepadConnected(pad) &&
		SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
}

inline void stop_gamepad_rumble(SDL_Gamepad *pad)
{
	if (gamepad_can_rumble(pad) && !SDL_RumbleGamepad(pad, 0, 0, 0))
		fprintf(stderr, "Couldn't stop gamepad %u rumble: %s\n", unsigned(SDL_GetGamepadID(pad)), SDL_GetError());
}

class gamepad_rumble
{
public:
	~gamepad_rumble() { reset(); }
	void reset()
	{
		if (active) stop_gamepad_rumble(SDL_GetGamepadFromID(id));
		id = 0;
		active = failed = false;
		last = retry_at = 0;
		value = 0;
	}
	void update(SDL_Gamepad *pad, uint16_t amplitude, uint64_t now)
	{
		const auto next = pad ? SDL_GetGamepadID(pad) : 0;
		if (id != next) { reset(); id = next; }
		if (!gamepad_can_rumble(pad)) { active = false; return; }
		if (!amplitude && !active) return;
		if (failed && now < retry_at && amplitude) return;
		if (amplitude && active && amplitude == value && now - last < 25) return;
		// Finite effects expire even if simulation stops or the application stalls.
		if (amplitude) active = true;
		if (!SDL_RumbleGamepad(pad, amplitude, amplitude, amplitude ? 75 : 0)) {
			if (!failed) fprintf(stderr, "Couldn't rumble gamepad %u: %s\n", unsigned(id), SDL_GetError());
			failed = true;
			retry_at = now + 1000;
			return;
		}
		failed = false;
		active = amplitude != 0;
		value = amplitude;
		last = now;
	}

private:
	SDL_JoystickID id = 0;
	bool active = false, failed = false;
	uint16_t value = 0;
	uint64_t last = 0, retry_at = 0;
};

inline std::string gamepad_guid(SDL_JoystickID id)
{
	char guid[64];
	SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
	return guid;
}

// Reconcile rather than reopening every pad: a Bluetooth connection can appear in stages.
inline bool refresh_gamepads(SDL_Gamepad *pads[2], const player_controls ctl[2], bool swapped,
	const std::array<SDL_JoystickID, 2> &preferred = {});

template<size_t N>
inline bool refresh_gamepad_slots(SDL_Gamepad **pads, const player_controls *ctl, bool swapped,
	const std::array<SDL_JoystickID, N> &preferred)
{
	int count = 0;
	SDL_JoystickID *ids = SDL_GetGamepads(&count);
	if (!ids) {
		fprintf(stderr, "Couldn't enumerate gamepads: %s\n", SDL_GetError());
		return false;
	}
	std::array<SDL_JoystickID, N> before{};
	for (size_t p = 0; p < N; p++)
		if (pads[p]) before[p] = SDL_GetGamepadID(pads[p]);
	std::array<SDL_Gamepad *, N> next{};
	std::vector<bool> used(count, false);
	for (size_t p = 0; p < N; p++)
		for (int i = 0; preferred[p] && i < count; i++) {
			if (used[i] || ids[i] != preferred[p]) continue;
			for (size_t old = 0; old < N; old++)
				if (before[old] == ids[i]) next[p] = pads[old];
			if (!next[p]) {
				next[p] = SDL_OpenGamepad(ids[i]);
				if (!next[p])
					fprintf(stderr, "Couldn't open gamepad %u: %s (will retry)\n",
						unsigned(ids[i]), SDL_GetError());
			}
			used[i] = next[p] != nullptr;
			break;
		}
	// Explicit choices first, then automatic assignments, then missing choices' fallbacks.
	for (int pass = 0; pass < 3; pass++)
		for (size_t p = 0; p < N; p++) {
			const std::string &choice = ctl[p].pad_choice;
			if (next[p] || choice == "none") continue;
			const bool chosen = choice != "auto";
			if ((pass == 0 && !chosen) || (pass == 1 && chosen)) continue;
			for (int i = 0; i < count && !next[p]; i++) {
				if (used[i] || (pass == 0 && gamepad_guid(ids[i]) != choice)) continue;
				used[i] = true;
				for (size_t old = 0; old < N; old++)
					if (before[old] == ids[i]) next[p] = pads[old];
				if (!next[p]) {
					next[p] = SDL_OpenGamepad(ids[i]);
					if (!next[p])
						fprintf(stderr, "Couldn't open gamepad %u: %s (will retry)\n",
							unsigned(ids[i]), SDL_GetError());
				}
			}
		}
	SDL_free(ids);
	if (swapped && next[0] && next[1]) std::swap(next[0], next[1]);
	for (size_t p = 0; p < N; p++)
		if (pads[p] && pads[p] != next[p]) stop_gamepad_rumble(pads[p]);
	for (size_t p = 0; p < N; p++)
		if (pads[p] && std::find(next.begin(), next.end(), pads[p]) == next.end()) SDL_CloseGamepad(pads[p]);
	bool changed = false;
	for (size_t p = 0; p < N; p++) {
		pads[p] = next[p];
		changed |= before[p] != (pads[p] ? SDL_GetGamepadID(pads[p]) : 0);
	}
	return changed;
}

inline bool refresh_gamepads(SDL_Gamepad *pads[2], const player_controls ctl[2], bool swapped,
	const std::array<SDL_JoystickID, 2> &preferred)
{
	return refresh_gamepad_slots(pads, ctl, swapped, preferred);
}
