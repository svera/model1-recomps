#include "../src/host/gamepads.h"
#include <cassert>

struct rumble_probe
{
	unsigned calls = 0;
	Uint16 low = 0, high = 0;
	bool fail = false;
	static bool rumble(void *user, Uint16 low, Uint16 high)
	{
		auto &probe = *static_cast<rumble_probe *>(user);
		probe.calls++;
		probe.low = low;
		probe.high = high;
		return !probe.fail || SDL_SetError("Injected rumble failure");
	}
};

static SDL_JoystickID attach_pad(Uint16 product, rumble_probe *probe = nullptr)
{
	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.vendor_id = 0x1209;
	desc.product_id = product;
	desc.name = "Hotplug regression pad";
	desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
	desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
	desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
	desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
	if (probe) { desc.userdata = probe; desc.Rumble = rumble_probe::rumble; }
	const auto id = SDL_AttachVirtualJoystick(&desc);
	assert(id && SDL_IsGamepad(id));
	return id;
}

static void rumble_test()
{
	rumble_probe first, second;
	const auto a = attach_pad(1, &first), b = attach_pad(2, &second);
	SDL_Gamepad *pads[2]{};
	player_controls controls[2];
	assert(refresh_gamepads(pads, controls, false, {a, b}));
	assert(gamepad_can_rumble(pads[0]) && gamepad_can_rumble(pads[1]));
	gamepad_rumble output[2];
	output[0].update(pads[0], 20000, 100);
	assert(first.low == 20000 && first.high == 20000 && second.low == 0);
	const auto calls = first.calls;
	output[0].update(pads[0], 20000, 110);
	assert(first.calls == calls);
	output[0].update(pads[0], 20000, 130);
	assert(first.low == 20000);
	SDL_Delay(90);
	SDL_UpdateJoysticks();
	assert(first.low == 0 && first.high == 0);
	output[0].update(pads[0], 0, 131);
	assert(first.low == 0 && first.high == 0);
	output[0].update(pads[0], 50000, 140);
	assert(refresh_gamepads(pads, controls, false, {b, a}));
	assert(first.low == 0);
	for (auto &rumble : output) rumble.reset();
	output[0].update(pads[0], 30000, 150);
	assert(second.low == 30000 && first.low == 0);
	output[1].update(pads[1], 40000, 150);
	assert(first.low == 40000 && second.low == 30000);
	for (auto &rumble : output) rumble.reset();
	assert(first.low == 0 && second.low == 0);
	first.fail = true;
	SDL_Delay(15);
	output[1].update(pads[1], 10000, 200);
	const auto failed_calls = first.calls;
	output[1].update(pads[1], 10000, 300);
	assert(first.calls == failed_calls);
	first.fail = false;
	SDL_Delay(15);
	output[1].update(pads[1], 10000, 1300);
	assert(first.low == 10000);
	assert(SDL_DetachVirtualJoystick(a));
	assert(refresh_gamepads(pads, controls, false, {b, 0}));
	for (auto &rumble : output) rumble.reset();
	rumble_probe reconnected_probe;
	const auto reconnected = attach_pad(1, &reconnected_probe);
	assert(refresh_gamepads(pads, controls, false, {b, reconnected}));
	assert(reconnected_probe.low == 0);
	output[1].update(pads[1], 0, 1400);
	assert(reconnected_probe.low == 0);
	output[1].update(pads[1], 12345, 1410);
	assert(reconnected_probe.low == 12345);
	for (auto &rumble : output) rumble.reset();
	assert(SDL_DetachVirtualJoystick(b));
	assert(SDL_DetachVirtualJoystick(reconnected));
	assert(refresh_gamepads(pads, controls, false));
	const auto unsupported = attach_pad(1);
	assert(refresh_gamepads(pads, controls, false));
	assert(!gamepad_can_rumble(pads[0]));
	output[0].update(pads[0], 65535, 1500);
	assert(SDL_DetachVirtualJoystick(unsupported));
	assert(refresh_gamepads(pads, controls, false));
}

int main()
{
	gamepad_back_hold hold;
	assert(!hold.restart(true, false, false, 100));
	assert(!hold.restart(true, true, false, 1099));
	assert(hold.restart(true, true, false, 1100));
	assert(!hold.restart(true, true, true, 2200));
	assert(!hold.restart(true, false, false, 3000));
	assert(!hold.restart(true, true, true, 5000));
	assert(!hold.restart(true, false, false, 6000));
	assert(hold.restart(true, true, false, 7000));

	SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x1209/0x0001,0x1209/0x0002");
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	assert(SDL_Init(SDL_INIT_GAMEPAD));
	SDL_Gamepad *pads[2]{};
	player_controls ctl[2];
	assert(!refresh_gamepads(pads, ctl, false));
	assert(!pads[0] && !pads[1]);

	const auto first = attach_pad(1);
	// The periodic reconciliation must work even without a queued connection event.
	SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
	assert(refresh_gamepads(pads, ctl, false));
	assert(SDL_GetGamepadID(pads[0]) == first && !pads[1]);
	auto *kept = pads[0];
	for (int i = 0; i < 3; i++) {
		assert(!refresh_gamepads(pads, ctl, false));
		assert(pads[0] == kept);
	}
	const auto second = attach_pad(2);
	assert(refresh_gamepads(pads, ctl, false));
	assert(pads[0] == kept && SDL_GetGamepadID(pads[1]) == second);
	const std::array<SDL_JoystickID, 2> claimed{second, first};
	assert(refresh_gamepads(pads, ctl, false, claimed));
	assert(SDL_GetGamepadID(pads[0]) == second && pads[1] == kept);
	assert(!refresh_gamepads(pads, ctl, false, claimed));
	assert(SDL_GetGamepadID(pads[0]) == second && pads[1] == kept);
	assert(refresh_gamepads(pads, ctl, false));
	auto *joystick = SDL_GetGamepadJoystick(pads[0]);
	assert(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 24000));
	assert(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
	SDL_UpdateJoysticks();
	assert(SDL_GetGamepadAxis(pads[0], SDL_GAMEPAD_AXIS_LEFTX) == 24000);
	assert(SDL_GetGamepadButton(pads[0], SDL_GAMEPAD_BUTTON_SOUTH));

	assert(refresh_gamepads(pads, ctl, true));
	assert(SDL_GetGamepadID(pads[0]) == second && pads[1] == kept);
	assert(!refresh_gamepads(pads, ctl, true));
	assert(SDL_GetGamepadID(pads[0]) == second && pads[1] == kept);
	ctl[1].pad_choice = gamepad_guid(first);
	assert(!refresh_gamepads(pads, ctl, false));
	assert(SDL_GetGamepadID(pads[0]) == second && SDL_GetGamepadID(pads[1]) == first);
	ctl[0].pad_choice = "none";
	assert(refresh_gamepads(pads, ctl, false));
	assert(!pads[0] && SDL_GetGamepadID(pads[1]) == first);
	assert(SDL_DetachVirtualJoystick(first));
	assert(refresh_gamepads(pads, ctl, false));
	assert(!pads[0] && SDL_GetGamepadID(pads[1]) == second);

	const auto reconnected = attach_pad(1);
	assert(reconnected != first);
	SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
	assert(refresh_gamepads(pads, ctl, false));
	assert(!pads[0] && SDL_GetGamepadID(pads[1]) == reconnected);
	assert(!SDL_GetGamepadButton(pads[1], SDL_GAMEPAD_BUTTON_SOUTH));
	assert(SDL_DetachVirtualJoystick(second));
	assert(SDL_DetachVirtualJoystick(reconnected));
	assert(refresh_gamepads(pads, ctl, false));
	assert(!pads[0] && !pads[1]);
	SDL_Gamepad *group[4]{};
	player_controls group_controls[4];
	std::array<SDL_JoystickID, 4> ids{};
	for (int p = 0; p < 4; p++) ids[p] = attach_pad(p % 2 + 1);
	assert(refresh_gamepad_slots(group, group_controls, false, ids));
	for (int p = 0; p < 4; p++) assert(SDL_GetGamepadID(group[p]) == ids[p]);
	assert(!refresh_gamepad_slots(group, group_controls, false, ids));
	std::swap(ids[0], ids[3]);
	assert(refresh_gamepad_slots(group, group_controls, false, ids));
	for (int p = 0; p < 4; p++) assert(SDL_GetGamepadID(group[p]) == ids[p]);
	for (auto id : ids) assert(SDL_DetachVirtualJoystick(id));
	assert(refresh_gamepad_slots(group, group_controls, false, ids));
	for (auto *pad : group) assert(!pad);
	rumble_test();
	SDL_Quit();
	printf("Gamepad hotplug: late connection, missed events, live input, stable handles, assignments, swaps and reconnection passed\n");
}
