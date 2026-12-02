#pragma once

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>

inline bool update_quest_gamepad(SDL_Joystick *controller, float x, float y, float gas, float brake,
	bool start, bool menu, bool menu_open)
{
	if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(gas) || !std::isfinite(brake))
		return SDL_SetError("non-finite Quest controller input");
	auto axis = [&](SDL_GamepadAxis id, float value) {
		value = std::clamp(value, -1.0f, 1.0f);
		return SDL_SetJoystickVirtualAxis(controller, int(id), Sint16(value < 0 ? value * 32768 : value * 32767));
	};
	gas = std::clamp(gas, 0.0f, 1.0f);
	brake = std::clamp(brake, 0.0f, 1.0f);
	return axis(SDL_GAMEPAD_AXIS_LEFTX, x) && axis(SDL_GAMEPAD_AXIS_LEFTY, y) &&
		axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, gas * 2 - 1) &&
		axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, brake * 2 - 1) &&
		SDL_SetJoystickVirtualButton(controller, SDL_GAMEPAD_BUTTON_START, !menu_open && start) &&
		SDL_SetJoystickVirtualButton(controller, SDL_GAMEPAD_BUTTON_SOUTH, menu_open && start) &&
		SDL_SetJoystickVirtualButton(controller, SDL_GAMEPAD_BUTTON_BACK, menu);
}

inline bool reset_quest_gamepad(SDL_Joystick *controller)
{
	return update_quest_gamepad(controller, 0, 0, 0, 0, false, false, false);
}
