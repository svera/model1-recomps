#include "../tools/android/app/src/main/cpp/touch_controller.h"
#include "../src/games/vr/controls.h"
#include "../src/games/vr/replay_controls.h"

#include <SDL3/SDL.h>
#include <cassert>
#include <cstdio>

int main()
{
	assert(SDL_Init(SDL_INIT_GAMEPAD));
	android_touch_set_state(true, 0, {});
	SDL_JoystickID id = android_touch_update();
	assert(id);
	SDL_Gamepad *pad = SDL_OpenGamepad(id);
	assert(pad);
	player_controls controls;
	std::copy(game::vr::CONTROLS.pad.begin(), game::vr::CONTROLS.pad.end(), std::begin(controls.pad));
	controls.pad[game::vr::C_CAMERA] = PAD_LT;
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == 0);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 0);

	android_touch_set_state(true, (1u << SDL_GAMEPAD_BUTTON_START) | (1u << SDL_GAMEPAD_BUTTON_WEST),
		{0.5f, -1.0f, 0, 0.25f, 1, 0.5f});
	assert(android_touch_update() == id);
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST));
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) > 16000);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) == -32768);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) > 8000);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == 32767);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000);
	assert(replay_action_down(game::vr::CONTROLS, controls, pad, 0));
	assert(!replay_action_down(game::vr::CONTROLS, controls, pad, id));
	controls.pad[game::vr::C_REAR] = PAD_LT;
	assert(replay_action_down(game::vr::CONTROLS, controls, pad, 0, "look_back"));
	controls.pad[game::vr::C_CAMERA] = SDL_GAMEPAD_BUTTON_EAST;
	const unsigned replay_buttons = (1u << SDL_GAMEPAD_BUTTON_MISC1) |
		(1u << SDL_GAMEPAD_BUTTON_MISC2) | (1u << SDL_GAMEPAD_BUTTON_MISC3) |
		(1u << SDL_GAMEPAD_BUTTON_MISC4) | (1u << SDL_GAMEPAD_BUTTON_MISC5) |
		(1u << SDL_GAMEPAD_BUTTON_NORTH);
	android_touch_set_state(true, replay_buttons, {});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC1));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC2));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC3));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC4));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC5));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH));
	assert(!replay_action_down(game::vr::CONTROLS, controls, pad, 0));
	assert(replay_action_down(game::vr::CONTROLS, controls, pad, id));
	android_touch_set_state(true, 0, {});
	android_touch_update();
	SDL_UpdateJoysticks();
	SDL_Delay(40);
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC1));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC2));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC3));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC4));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_MISC5));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH));
	assert(!replay_action_down(game::vr::CONTROLS, controls, pad, id));
	assert(!replay_action_down(game::vr::CONTROLS, controls, pad, 0, "look_back"));

	android_touch_set_state(true, (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT) |
		(1u << SDL_GAMEPAD_BUTTON_DPAD_UP), {});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP));
	android_touch_set_state(true, 0, {});
	android_touch_update();
	SDL_Delay(40);
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP));
	android_touch_set_state(true, (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT) |
		(1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN), {});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT));
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN));
	android_touch_set_state(true, 0, {});
	android_touch_update();
	SDL_Delay(40);
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT));
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN));

	android_touch_set_state(true, 1u << SDL_GAMEPAD_BUTTON_START, {});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
	android_touch_set_state(true, 0, {});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
	SDL_Delay(40);
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) == 0);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == 0);

	for (float y : { -1.0f, 0.0f, 0.48f, 0.5f, 1.0f, 0.0f }) {
		android_touch_set_state(true, 0, {0.5f, y, 0, 0, 0, 0}, true);
		assert(android_touch_update() == id);
		SDL_UpdateJoysticks();
		assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) > 16000);
		assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) == SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));
		uint8_t inputs[3]{};
		game::vr::CONTROLS.right_stick_input(inputs, 0, SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));
		assert(bool(inputs[1] & game::vr::CAMERA_REAR_INPUT) == (y >= 0.5f));
	}
	android_touch_set_state(true, 0, {0, 0.75f, 0, -0.5f, 0, 0});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) > 0);
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) < 0);

	android_touch_set_state(true, 1u << SDL_GAMEPAD_BUTTON_SOUTH, {0, 0, 0, 0, 0, 1});
	android_touch_set_state(true, 0, {});
	SDL_Delay(40);
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH));
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 32767);
	SDL_Delay(40);
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH));
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 0);

	android_touch_set_state(true, 1u << SDL_GAMEPAD_BUTTON_START, {1, 0, 0, 0, 0, 1});
	android_touch_update();
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
	android_touch_set_state(false, 0, {});
	assert(android_touch_update() == 0);
	assert(!SDL_GamepadConnected(pad));
	SDL_CloseGamepad(pad);
	android_touch_set_state(true, 0, {});
	id = android_touch_update();
	pad = SDL_OpenGamepad(id);
	assert(pad);
	SDL_UpdateJoysticks();
	assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
	assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 0);
	SDL_CloseGamepad(pad);
	android_touch_shutdown();
	SDL_Quit();
	puts("Android touch controller tests passed");
}
