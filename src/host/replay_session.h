#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <SDL3/SDL.h>

class model1;
struct control_profile;
struct player_controls;
namespace race_replay {
class race_recording;
class race_player;
class playback_clock;
}

enum class replay_control_action {
	none, pause, end, menu, restart, slower, faster, rewind, forward, forward_direction, previous_car, next_car,
	toggle_inputs, toggle_speed, camera_key, camera_live
};

struct replay_control_state
{
	bool camera = false, camera_key = false, live = false, alternate = false, look_back = false;
	int target_direction = 0;
};

class replay_session
{
public:
	enum class camera_action { cycle, toggle_live, vr_view };
	virtual ~replay_session() = default;
	virtual std::string start(bool paused_view, bool allow_instant, uint64_t now, bool smooth_bg, bool edge_aa) = 0;
	virtual std::string start_recording(std::shared_ptr<const race_replay::race_recording> recording,
		bool paused_view, uint64_t now, bool smooth_bg, bool edge_aa) = 0;
	virtual void stop() = 0;
	virtual model1 *machine() const = 0;
	virtual const race_replay::race_player *player() const = 0;
	virtual const race_replay::playback_clock &clock() const = 0;
	virtual std::optional<std::array<float, 3>> input_indicators(const std::array<int16_t, 8> &input) const = 0;
	virtual void set_hud_visible(bool visible) = 0;
	virtual replay_control_action key_action(const control_profile &, const player_controls &,
		SDL_Scancode, SDL_Keymod, bool menu_open) const = 0;
	virtual replay_control_action global_button_action(SDL_GamepadButton) const = 0;
	virtual replay_control_action button_action(SDL_GamepadButton, SDL_GamepadButtonLabel,
		bool touch, bool view_held) const = 0;
	virtual replay_control_state controls(const control_profile &, const player_controls &,
		SDL_Gamepad *, SDL_JoystickID touch_pad) const = 0;
	virtual bool paused() const = 0;
	virtual bool frame_stepping() const = 0;
	virtual bool instant() const = 0;
	virtual void pause(uint64_t now) = 0;
	virtual std::string toggle_pause(uint64_t now) = 0;
	virtual void change_speed(int delta, uint64_t now) = 0;
	virtual std::string set_direction(int direction, uint64_t now) = 0;
	virtual std::string restart(uint64_t now) = 0;
	virtual std::string step(int direction, uint64_t now) = 0;
	virtual std::string change_camera(camera_action action) = 0;
	virtual std::string change_target(int direction) = 0;
	virtual std::string update(uint64_t now, double refresh_hz, bool picture_due = true, bool suspended = false) = 0;
};

class replay_support
{
public:
	virtual ~replay_support() = default;
	virtual bool replay_available() const = 0;
	virtual bool instant_replay_available() const = 0;
	virtual bool replay_enabled() const = 0;
	virtual std::unique_ptr<replay_session> create_replay_session(model1 &machine) = 0;
	virtual void begin_race_record_frame() = 0;
	virtual std::shared_ptr<const race_replay::race_recording> race_recording(bool completed) const = 0;
	virtual void freeze_race_recording() = 0;
	virtual void resume_race_recording() = 0;
	virtual bool restore_race_recording(model1 &) const = 0;
	virtual const std::string &race_recording_error() const = 0;
};
