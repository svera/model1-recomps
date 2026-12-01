// Virtua Racing's controls for the desktop host (src/host/controls.h): the wheel and pedals are
// the I/O board's analog channels (keys, or a pad's axes), the gear shift two buttons.
#pragma once
#include "../../host/controls.h"
#include "profile.h"
#include <cmath>
#include <cstdlib>

namespace game::vr {

enum : uint8_t { SHIFT_DOWN = 0x10, SHIFT_UP = 0x20 };   // player 1's input byte (IO_PROFILE)

// its pedals in the shared button slots (src/host/controls.h): keys for the analog channels
enum : int { C_ACCELERATOR = C_BUTTON_1, C_BRAKE, C_CAMERA };
inline constexpr uint8_t CAMERA_CYCLE_INPUT = 0x40;   // Host-only action, consumed before I/O.

// Course selection and initials entry read the wheel as a position. With a pad, Left/Right (D-pad,
// stick or keys) instead step a cursor one course or letter at a time, repeating while held, and the
// wheel is set to the middle of that choice.
class menu_steering
{
public:
	enum class screen { none, course, initials };

	// The game's wheel reading for an input value (FE6776: a dead zone of 5 around 0x80, full at 0x50)
	static int calibrated(int wheel)
	{
		const int d = wheel - 0x80;
		const int magnitude = std::clamp(std::abs(d) - 5, 0, 0x4b) * 0xff / 0x96;
		return d < 0 ? -magnitude : magnitude;
	}
	// FC26C8: Beginner up to 0x1c, Medium up to 0x58, Expert beyond
	static int course(int wheel)
	{
		const int c = calibrated(wheel);
		return c <= 0x1c ? 0 : c <= 0x58 ? 1 : 2;
	}
	// FC488A: 29 choices (A-Z, then symbols and end), 8 wheel units each
	static int letter(int wheel) { return std::clamp(((calibrated(wheel) + 0x80) >> 3) - 1, 0, 28); }
	// The wheel of a Virtua Racing Extended set: the travel of the wheel reading (-128 to 128) has `total`
	// equal bands, one for each entry of the set (the Extended builder's select.py: ten bands of 25.6).
	// A wheel that shows fewer courses (`shown`: the PS2 set's six of ten) has the middle bands.
	static int pack_band(int reading, int total)
	{
		int band = 0;
		for (int k = 1; k < total; k++)
			if (reading >= int(std::lround(-128.0 + 256.0 * k / total))) band++;
		return band;
	}
	// the course that such a wheel has at an input value; -1: none (a band off the wheel)
	static int pack_entry(int wheel, int shown, int total)
	{
		const int entry = pack_band(calibrated(wheel), total) - (total - shown) / 2;
		return entry >= 0 && entry < shown ? entry : -1;
	}
	// the input value at the middle of a course's band
	static uint8_t pack_wheel(int entry, int shown, int total)
	{
		int first = -1, last = -1;
		for (int w = 0; w < 256; w++)
			if (pack_entry(w, shown, total) == entry) {
				if (first < 0) first = w;
				last = w;
			}
		if (first < 0) return 0x80;
		// the outer bands run to the end of the range: keep to their part near the others
		if (first == 0) first = std::max(first, last - 8);
		if (last == 255) last = std::min(last, first + 8);
		return uint8_t((first + last) / 2);
	}
	static int choices(screen s) { return s == screen::course ? 3 : s == screen::initials ? 29 : 1; }
	static int choice(screen s, int wheel) { return s == screen::course ? course(wheel) : s == screen::initials ? letter(wheel) : 0; }
	// the input value at the middle of a choice (the center for the centered stick's)
	static uint8_t wheel_for(screen s, int index)
	{
		if (choice(s, 0x80) == index) return 0x80;
		int first = -1, last = -1;
		for (int w = 0; w < 256; w++)
			if (choice(s, w) == index) {
				if (first < 0) first = w;
				last = w;
			}
		if (first < 0) return 0x80;
		// the outer choices run to the end of the range: keep to their part near the others
		if (first == 0) first = std::max(first, last - 8);
		if (last == 255) last = std::min(last, first + 8);
		return uint8_t((first + last) / 2);
	}

	static constexpr int REPEAT_DELAY = 14, REPEAT_EVERY = 5;   // frames

	static constexpr float FRAME_SECONDS = 656.0f * 424.0f / 16000000.0f;

	// pack_shown, pack_total: the courses on an Extended set's wheel and the entries of the set (0: the
	// arcade wheel with its 3 courses). The course cursor then has one position for each course.
	uint8_t update(screen s, bool left, bool right, uint8_t analog, bool standard_steering = false,
		float speed_kmh = 0, float seconds = FRAME_SECONDS, int pack_shown = 0, int pack_total = 0)
	{
		if (s == screen::none) {
			current = screen::none;
			if (!standard_steering) {
				steering = 0;
				digital_steering = false;
				return left != right ? (left ? 0 : 255) : analog;
			}
			if (left != right) digital_steering = true;
			else if (analog != 128 || steering == 0) digital_steering = false;
			const int delta = int(analog) - 128;
			const float input = left != right ? (left ? -1.0f : 1.0f) :
				float(delta) / (delta < 0 ? 128.0f : 127.0f);
			const float speed = std::clamp(speed_kmh / 320.0f, 0.0f, 1.0f);
			const float limit = 1.0f - (digital_steering ? 0.55f : 0.25f) * speed;
			const float curve = digital_steering ? input : input * (0.5f + 0.5f * std::abs(input));
			const float target = curve * limit;
			// Normalized calibrated steering per second, not per rendered frame.
			float rate = digital_steering ? 6.0f - 4.2f * speed : 8.0f - 3.0f * speed;
			if (!digital_steering && (target * steering < 0 || std::abs(target) < std::abs(steering)))
				rate *= 2.0f;
			const float step = rate * seconds;
			steering += std::clamp(target - steering, -step, step);
			// A rising speed must not leave the previous, wider lock available.
			steering = std::clamp(steering, -limit, limit);
			// Invert the arcade calibration: full lock is +/-80, with a five-unit dead zone.
			const int magnitude = int(std::lround(std::abs(steering) * 0x4b));
			return magnitude == 0 ? 128 : uint8_t(128 + (steering < 0 ? -1 : 1) * (5 + magnitude));
		}
		steering = 0;
		digital_steering = false;
		const bool pack = s == screen::course && pack_shown > 3 && pack_total >= pack_shown;
		const int count = pack ? pack_shown : choices(s);
		if (s != current) {
			current = s;
			index = pack ? std::max(pack_entry(0x80, pack_shown, pack_total), 0) : choice(s, 0x80);
			held = 0;
		}
		// The stick is directions here, not a position; its drift near the center is ignored.
		if (!left && !right) {
			left = analog < 0x60;
			right = analog > 0xa0;
		}
		const int direction = left == right ? 0 : right ? 1 : -1;
		if (direction != held_direction) {
			held_direction = direction;
			held = 0;
		}
		if (direction) {
			if (held == 0 || (held >= REPEAT_DELAY && (held - REPEAT_DELAY) % REPEAT_EVERY == 0))
				index = std::clamp(index + direction, 0, count - 1);
			held++;
		}
		return pack ? pack_wheel(index, pack_shown, pack_total) : wheel_for(s, index);
	}

private:
	float steering = 0;
	bool digital_steering = false;
	screen current = screen::none;
	int index = 0, held = 0, held_direction = 0;
};

inline const control_profile CONTROLS = [] {
	control_profile c;
	c.title = ID;
	c.show_player_2 = false;
	c.pad_stick_vertical = false;
	c.add(C_UP, "Shift Up");
	c.add(C_DOWN, "Shift Down");
	c.add(C_LEFT, "Steer Left");
	c.add(C_RIGHT, "Steer Right");
	c.add(C_ACCELERATOR, "Accelerator", "accelerator");
	c.add(C_BRAKE, "Brake", "brake");
	c.add(C_CAMERA, "Cycle camera", "camera");
	c.bits[C_CAMERA] = CAMERA_CYCLE_INPUT;
	for (int a : { C_START, C_COIN, C_MENU }) c.add(a);
	c.key_names[C_UP] = "shift_up";
	c.key_names[C_DOWN] = "shift_down";
	c.bits[C_UP] = SHIFT_UP;
	c.bits[C_DOWN] = SHIFT_DOWN;
	c.start_bits = { 0x10, 0x10 };   // one Start button
	c.hold_start = true;            // hold for manual transmission on course selection
	c.steering_curve = true;
	auto &k1 = c.keys[0], &k2 = c.keys[1];
	k1[C_UP] = SDL_SCANCODE_X; k1[C_DOWN] = SDL_SCANCODE_Z; k1[C_LEFT] = SDL_SCANCODE_LEFT; k1[C_RIGHT] = SDL_SCANCODE_RIGHT;
	k1[C_ACCELERATOR] = SDL_SCANCODE_UP; k1[C_BRAKE] = SDL_SCANCODE_DOWN; k1[C_START] = SDL_SCANCODE_1;
	k1[C_CAMERA] = SDL_SCANCODE_C;
	k2[C_UP] = SDL_SCANCODE_I; k2[C_DOWN] = SDL_SCANCODE_K; k2[C_LEFT] = SDL_SCANCODE_J; k2[C_RIGHT] = SDL_SCANCODE_L;
	k2[C_ACCELERATOR] = SDL_SCANCODE_U; k2[C_BRAKE] = SDL_SCANCODE_O; k2[C_START] = SDL_SCANCODE_2;
	c.pad[C_UP] = SDL_GAMEPAD_BUTTON_SOUTH;
	c.pad[C_DOWN] = SDL_GAMEPAD_BUTTON_EAST;
	c.pad[C_COIN] = SDL_GAMEPAD_BUTTON_DPAD_UP;
	c.pad[C_START] = SDL_GAMEPAD_BUTTON_START;
	c.pad[C_MENU] = SDL_GAMEPAD_BUTTON_BACK;
	c.pad[C_CAMERA] = SDL_GAMEPAD_BUTTON_NORTH;
	c.pad_actions = { C_UP, C_DOWN, C_CAMERA, C_START, C_COIN, C_MENU };   // (steering and pedals: Analog axes)
	// the shift was on Up and Down before it had keys of its own
	c.renamed_keys = { { C_UP, "up", SDL_SCANCODE_UP, SDL_SCANCODE_X }, { C_DOWN, "down", SDL_SCANCODE_DOWN, SDL_SCANCODE_Z } };
	c.analog_keys = { { 0, C_LEFT, C_RIGHT, true }, { 1, -1, C_ACCELERATOR, false }, { 2, -1, C_BRAKE, false } };
	c.pad_buttons_help = "Change the shift, camera, start, coin and menu buttons.";
	c.analog_help = "For a pad, select and move a stick axis or squeeze a trigger. The keyboard also has separate steering, accelerator and brake keys. On course selection and initials entry, tap the stick, D-pad or keys Left/Right to move one course or letter (hold to repeat), and press Accelerator (default: right trigger or Up key) to confirm.";
	return c;
}();

}
