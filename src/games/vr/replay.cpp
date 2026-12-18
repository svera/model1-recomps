#include "replay.h"
#include "gameplay.h"
#include "profile.h"
#include "replay_controls.h"
#include "../../host/race_replay.h"

namespace game::vr {
namespace {
constexpr double FRAME_HZ = 16000000.0 / (656.0 * 424.0);

class session final : public replay_session
{
public:
	session(model1 &live, replay_support &source) : live(live), source(source) {}
	~session() override { stop(); }

	std::string start(bool paused_view, bool allow_instant, uint64_t now, bool smooth_bg, bool edge_aa) override
	{
		if (viewer) return "replay is already active";
		if (!source.replay_enabled()) return "Race replay is unavailable in this game";
		const bool instant = allow_instant && source.instant_replay_available();
		auto data = instant ? source.race_recording(false) : source.race_recording(true);
		if (!data || data->frames.empty()) {
			const auto &error = source.race_recording_error();
			return error.empty() ? "No race replay is available yet" : error;
		}
		return start_recording_data(std::move(data), paused_view, instant, now, smooth_bg, edge_aa);
	}

	std::string start_recording(std::shared_ptr<const race_replay::race_recording> data,
		bool paused_view, uint64_t now, bool smooth_bg, bool edge_aa) override
	{
		if (viewer) return "replay is already active";
		if (!data || data->frames.empty()) return "Saved replay is empty";
		return start_recording_data(std::move(data), paused_view, false, now, smooth_bg, edge_aa);
	}

private:
	std::string start_recording_data(std::shared_ptr<const race_replay::race_recording> data,
		bool paused_view, bool instant, uint64_t now, bool smooth_bg, bool edge_aa)
	{
		try {
			std::unique_ptr<model1> next_viewer;
			if (std::getenv("M1_BENCH_SHARE_ROMS")) {
				next_viewer = std::make_unique<model1>(live.share_replay_regions());
			} else {
				auto regions = live.copy_regions();
				regions.replay_presentation = true;
				next_viewer = std::make_unique<model1>(std::move(regions));
			}
			next_viewer->set_render_scale(live.render_scale());
			next_viewer->set_aspect(live.aspect());
			next_viewer->set_smooth(live.smooth());
			next_viewer->set_sky_filter(smooth_bg);
			next_viewer->set_edge_aa(edge_aa);
			next_viewer->sync_replay_render_settings(live);
			next_viewer->set_drawing(true);
			auto next_player = std::make_unique<race_replay::race_player>(
				*next_viewer, data, race_replay::race_player::mode::scenes);
			const size_t tail = instant && data->frames.size() > size_t(FRAME_HZ * 30)
				? data->frames.size() - size_t(FRAME_HZ * 30) : 0;
			const size_t target = paused_view ? data->frames.size() : tail;
			const bool disk_tail = instant && target && data->loading_scenes &&
				!data->frames[target - 1].scene;
			size_t initial = target;
			if (disk_tail) initial = data->frames.back().scene ? data->frames.size() : 0;
			if (auto error = next_player->start(initial); !error.empty())
				return error;
			if (!initialize_replay_camera(*next_viewer))
				return "Could not initialize the replay camera";
			if (disk_tail)
				if (auto error = next_player->seek(target); !error.empty()) return error;
			const auto shown = paused_view ? live.shown_time() : std::nullopt;
			playback_clock.start(now,
				shown ? *shown - (double(next_viewer->frame_number()) - 1) : 0);
			recording = std::move(data);
			viewer = std::move(next_viewer);
			playback = std::move(next_player);
			is_paused = paused_view;
			boundary_hold = paused_view;
			is_instant = instant;
			if (instant) source.freeze_race_recording();
			return {};
		} catch (const std::bad_alloc &) {
			return "Could not allocate the replay machine";
		}
	}

public:
	void stop() override
	{
		playback.reset();
		recording.reset();
		viewer.reset();
		if (is_instant) source.resume_race_recording();
		is_paused = is_instant = boundary_hold = false;
	}
	model1 *machine() const override { return viewer.get(); }
	const race_replay::race_player *player() const override { return playback.get(); }
	const race_replay::playback_clock &clock() const override { return playback_clock; }
	std::optional<std::array<float, 3>> input_indicators(const std::array<int16_t, 8> &input) const override
	{
		if (viewer) {
			const auto &camera = viewer->replay_camera_override();
			if (camera && camera->owner && camera->owner != viewer->read32(0x501320)) return std::nullopt;
		}
		std::array<uint8_t, 3> host{};
		for (size_t channel = 0; channel < host.size(); channel++) {
			const uint8_t port = input[channel] >= 0
				? uint8_t(input[channel]) : IO_PROFILE.analog_neutral[channel];
			host[channel] = IO_PROFILE.analog_host(channel, port);
		}
		const int center = IO_PROFILE.analog_host(0, IO_PROFILE.analog_neutral[0]);
		const float steering = host[0] < center
			? float(int(host[0]) - center) / std::max(center, 1)
			: float(int(host[0]) - center) / std::max(255 - center, 1);
		const auto pedal = [&](size_t channel) {
			const int rest = IO_PROFILE.analog_host(channel, IO_PROFILE.analog_neutral[channel]);
			return float(int(host[channel]) - rest) / std::max(255 - rest, 1);
		};
		return std::array<float, 3>{std::clamp(steering, -1.0f, 1.0f), std::clamp(pedal(1), 0.0f, 1.0f),
			std::clamp(pedal(2), 0.0f, 1.0f)};
	}
	void set_hud_visible(bool visible) override
	{
		if (viewer && viewer->replay_overlay_visible() != visible) {
			viewer->set_replay_overlay_visible(visible);
			viewer->redraw();
		}
	}
	replay_control_action key_action(const control_profile &profile, const player_controls &bindings,
		SDL_Scancode key, SDL_Keymod mod, bool menu_open) const override
	{
		using action = replay_control_action;
		if (!menu_open) {
			if (key == SDL_SCANCODE_H && !(mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
				return action::toggle_inputs;
			if (replay_action_key_matches(profile, bindings, key)) return action::camera_key;
			switch (key) {
			case SDL_SCANCODE_L: return action::camera_live;
			case SDL_SCANCODE_HOME: return action::restart;
			case SDL_SCANCODE_RETURN: return mod & SDL_KMOD_ALT ? action::none : action::pause;
			default: break;
			}
		}
		switch (key) {
		case SDL_SCANCODE_SPACE: return action::pause;
		case SDL_SCANCODE_R: return action::toggle_speed;
		case SDL_SCANCODE_LEFT: return action::rewind;
		case SDL_SCANCODE_RIGHT: return action::forward;
		case SDL_SCANCODE_UP: return action::faster;
		case SDL_SCANCODE_DOWN: return action::slower;
		case SDL_SCANCODE_P: return action::end;
		default: return action::none;
		}
	}
	replay_control_action global_button_action(SDL_GamepadButton button) const override
	{
		if (button == SDL_GAMEPAD_BUTTON_MISC2) return replay_control_action::pause;
		if (button == SDL_GAMEPAD_BUTTON_MISC5) return replay_control_action::toggle_speed;
		return replay_control_action::none;
	}
	replay_control_action button_action(SDL_GamepadButton button, SDL_GamepadButtonLabel label,
		bool touch, bool view_held) const override
	{
		if (!touch) return replay_pad_action_for(button, label, view_held);
		switch (button) {
		case SDL_GAMEPAD_BUTTON_START: return replay_control_action::end;
		case SDL_GAMEPAD_BUTTON_SOUTH: return replay_control_action::pause;
		case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return replay_control_action::rewind;
		case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return replay_control_action::forward_direction;
		case SDL_GAMEPAD_BUTTON_DPAD_UP: return replay_control_action::faster;
		case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return replay_control_action::slower;
		default: return replay_control_action::none;
		}
	}
	replay_control_state controls(const control_profile &profile, const player_controls &bindings,
		SDL_Gamepad *pad, SDL_JoystickID touch_pad) const override
	{
		auto *binding_pad = replay_binding_pad(pad, touch_pad);
		auto *layout_pad = replay_layout_pad(pad, touch_pad);
		return {
			replay_action_down(profile, bindings, binding_pad, touch_pad),
			replay_action_down(profile, bindings, nullptr, touch_pad),
			player_controls::pad_down(layout_pad, PAD_RT),
			player_controls::pad_down(layout_pad, PAD_LT),
			replay_action_down(profile, bindings, pad, touch_pad, "look_back"),
			replay_target_direction(binding_pad)
		};
	}
	bool paused() const override { return is_paused; }
	bool frame_stepping() const override { return is_paused && !boundary_hold; }
	bool instant() const override { return is_instant; }
	void pause(uint64_t now) override { is_paused = true; boundary_hold = false; playback_clock.hold(now); }
	std::string toggle_pause(uint64_t now) override
	{
		if (!playback) return "replay has not started";
		auto error = race_replay::toggle_pause(*playback, playback_clock, is_paused, now);
		if (error.empty()) boundary_hold = false;
		return error;
	}
	void change_speed(int delta, uint64_t now) override
	{
		if (delta) playback_clock.change_speed(delta, now);
		else playback_clock.toggle_speed(now);
	}
	std::string set_direction(int direction, uint64_t now) override
	{
		if (!playback) return "replay has not started";
		if (!is_paused && playback_clock.direction() == direction) return {};
		viewer->sync_replay_render_settings(live);
		if (direction < 0 && playback->scene_playback() && playback->seeking())
			if (auto error = playback->seek(playback->position()); !error.empty()) return error;
		const bool automatic = boundary_hold || !is_paused;
		auto error = race_replay::set_direction(*playback, playback_clock, is_paused, direction, now);
		if (error.empty()) boundary_hold = is_paused && automatic;
		if (error.empty() && !playback->seeking() && playback->position() == 0) viewer->redraw();
		return error;
	}
	std::string restart(uint64_t now) override
	{
		if (!playback) return "replay has not started";
		viewer->sync_replay_render_settings(live);
		auto error = race_replay::restart(*playback, playback_clock, is_paused, now);
		if (error.empty()) boundary_hold = false;
		if (error.empty() && !playback->seeking()) viewer->redraw();
		return error;
	}
	std::string step(int direction, uint64_t now) override
	{
		if (!playback) return "replay has not started";
		viewer->sync_replay_render_settings(live);
		return direction < 0
			? race_replay::step_backward(*playback, *viewer, playback_clock, now)
			: race_replay::step_forward(*playback, playback_clock, now);
	}
	std::string change_camera(camera_action action) override
	{
		if (!viewer) return "replay has not started";
		bool changed = false;
		switch (action) {
		case camera_action::cycle: changed = cycle_replay_camera(*viewer); break;
		case camera_action::toggle_live: changed = toggle_replay_live_camera(*viewer); break;
		case camera_action::vr_view: changed = cycle_replay_vr_view(*viewer); break;
		}
		if (!changed) return "Replay camera could not be changed";
		if (!viewer->smooth()) viewer->redraw();
		return {};
	}
	std::string change_target(int direction) override
	{
		if (!viewer) return "replay has not started";
		if (!cycle_replay_target(*viewer, direction)) return "No other captured car is available";
		if (!viewer->smooth()) viewer->redraw();
		return {};
	}
	std::string update(uint64_t now, double refresh_hz, bool picture_due, bool suspended) override
	{
		if (!playback) return "replay has not started";
		if (auto error = playback->loading_error(); !error.empty()) return "Could not load replay: " + error;
		if (suspended) {
			playback_clock.update(now, true);
			return {};
		}
		std::string error;
		const bool was_paused = is_paused;
		if (playback_clock.direction() < 0 && !is_paused &&
			!(playback->scene_playback() && playback->seeking())) {
			if (picture_due) {
				playback_clock.update(now, false, refresh_hz);
				error = race_replay::rewind(*playback, *viewer, playback_clock, is_paused);
			}
		} else if (playback->seeking()) {
			error = race_replay::advance_seek(*playback, *viewer, 30);
			playback_clock.reset(now);
		} else if (is_paused || picture_due) {
			playback_clock.update(now, is_paused, refresh_hz);
			if (!is_paused) error = race_replay::forward(*playback, *viewer, playback_clock);
		}
		if (error.empty() && playback->take_reverse_camera_boundary()) {
			playback_clock.clear_pending();
			is_paused = true;
			if (viewer->drawing() && !viewer->smooth()) viewer->redraw();
		}
		if (error == "replay has ended") {
			is_paused = true;
			error.clear();
		}
		if (error.empty() && !is_paused && playback_clock.direction() > 0 &&
			playback->position() >= playback->length()) {
			is_paused = true;
		}
		if (!was_paused && is_paused) {
			boundary_hold = true;
			playback_clock.reset(now);
		}
		if (error.empty() && !is_paused && !playback->seeking())
			playback->prefetch_next(playback_clock.direction());
		return error;
	}

private:
	model1 &live;
	replay_support &source;
	std::unique_ptr<model1> viewer;
	std::unique_ptr<race_replay::race_player> playback;
	std::shared_ptr<const race_replay::race_recording> recording;
	race_replay::playback_clock playback_clock{FRAME_HZ};
	bool is_paused = false, is_instant = false, boundary_hold = false;
};
}

std::unique_ptr<replay_session> make_replay_session(model1 &live, replay_support &source)
{
	return std::make_unique<session>(live, source);
}
}
