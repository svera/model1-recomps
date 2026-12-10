#pragma once

#include "../../host/controls.h"

inline int replay_action_index(const control_profile &profile, const char *action_name)
{
	for (int action = 0; action < C_COUNT; action++)
		if (profile.visible(action) && !std::strcmp(profile.name(action), action_name)) return action;
	return -1;
}

inline bool replay_action_key_matches(const control_profile &profile, const player_controls &controls,
	SDL_Scancode key, const char *action_name = "camera")
{
	const int action = replay_action_index(profile, action_name);
	return action >= 0 && key != SDL_SCANCODE_UNKNOWN && key == controls.key[action];
}

inline bool replay_action_down(const control_profile &profile, const player_controls &controls,
	SDL_Gamepad *pad, SDL_JoystickID touch_pad, const char *action_name = "camera")
{
	const int action = replay_action_index(profile, action_name);
	if (action < 0) return false;
	const bool *keys = SDL_GetKeyboardState(nullptr);
	const SDL_Scancode key = controls.key[action];
	const int button = pad && touch_pad && SDL_GetGamepadID(pad) == touch_pad
		? profile.pad[action] : controls.pad[action];
	return (key != SDL_SCANCODE_UNKNOWN && keys[key]) || (pad && player_controls::pad_down(pad, button));
}

inline int replay_target_direction(SDL_Gamepad *pad)
{
	const bool *keys = SDL_GetKeyboardState(nullptr);
	const bool shoulders = !player_controls::pad_down(pad, SDL_GAMEPAD_BUTTON_BACK);
	const bool previous = keys[SDL_SCANCODE_LEFTBRACKET] ||
		(shoulders && player_controls::pad_down(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER));
	const bool next = keys[SDL_SCANCODE_RIGHTBRACKET] ||
		(shoulders && player_controls::pad_down(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER));
	return previous == next ? 0 : next ? 1 : -1;
}

// Touch keeps gameplay bindings; physical controllers use the dedicated replay layout.
inline SDL_Gamepad *replay_binding_pad(SDL_Gamepad *pad, SDL_JoystickID touch_pad)
{
	return pad && touch_pad && SDL_GetGamepadID(pad) == touch_pad ? pad : nullptr;
}

inline SDL_Gamepad *replay_layout_pad(SDL_Gamepad *pad, SDL_JoystickID touch_pad)
{
	return replay_binding_pad(pad, touch_pad) ? nullptr : pad;
}

// SEGA AGES VR's face buttons follow printed labels, or positions when labels are unavailable.
enum class replay_pad_action {
	none, pause, end, restart, slower, faster, rewind, forward, previous_car, next_car, toggle_inputs
};

inline replay_pad_action replay_pad_action_for(int button, SDL_GamepadButtonLabel label, bool view_held)
{
	switch (button) {
	case SDL_GAMEPAD_BUTTON_START: return view_held ? replay_pad_action::none : replay_pad_action::end;
	case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return replay_pad_action::rewind;
	case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return replay_pad_action::forward;
	case SDL_GAMEPAD_BUTTON_DPAD_UP: return replay_pad_action::previous_car;
	case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return replay_pad_action::next_car;
	case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return view_held ? replay_pad_action::none : replay_pad_action::slower;
	case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return view_held ? replay_pad_action::none : replay_pad_action::faster;
	case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_EAST:
	case SDL_GAMEPAD_BUTTON_WEST: case SDL_GAMEPAD_BUTTON_NORTH: break;
	default: return replay_pad_action::none;
	}
	switch (label) {
	case SDL_GAMEPAD_BUTTON_LABEL_A: case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return replay_pad_action::pause;
	case SDL_GAMEPAD_BUTTON_LABEL_B: case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return replay_pad_action::none;
	case SDL_GAMEPAD_BUTTON_LABEL_X: case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return replay_pad_action::toggle_inputs;
	case SDL_GAMEPAD_BUTTON_LABEL_Y: case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return replay_pad_action::restart;
	default: break;
	}
	switch (button) {
	case SDL_GAMEPAD_BUTTON_SOUTH: return replay_pad_action::pause;
	case SDL_GAMEPAD_BUTTON_EAST: return replay_pad_action::none;
	case SDL_GAMEPAD_BUTTON_WEST: return replay_pad_action::toggle_inputs;
	default: return replay_pad_action::restart;
	}
}
