#include "replay.h"
#include "gameplay.h"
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
		try {
			auto regions = live.copy_regions();
			regions.replay_presentation = true;
			auto next_viewer = std::make_unique<model1>(std::move(regions));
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
			if (auto error = next_player->start(paused_view ? data->frames.size() : tail); !error.empty())
				return error;
			if (!initialize_replay_camera(*next_viewer))
				return "Could not initialize the replay camera";
			const auto shown = paused_view ? live.shown_time() : std::nullopt;
			playback_clock.start(now,
				shown ? *shown - (double(next_viewer->frame_number()) - 1) : 0);
			recording = std::move(data);
			viewer = std::move(next_viewer);
			playback = std::move(next_player);
			is_paused = paused_view;
			is_instant = instant;
			if (instant) source.freeze_race_recording();
			return {};
		} catch (const std::bad_alloc &) {
			return "Could not allocate the replay machine";
		}
	}

	void stop() override
	{
		playback.reset();
		recording.reset();
		viewer.reset();
		if (is_instant) source.resume_race_recording();
		is_paused = is_instant = false;
	}
	model1 *machine() const override { return viewer.get(); }
	const race_replay::race_player *player() const override { return playback.get(); }
	const race_replay::playback_clock &clock() const override { return playback_clock; }
	bool paused() const override { return is_paused; }
	bool instant() const override { return is_instant; }
	void pause(uint64_t now) override { is_paused = true; playback_clock.hold(now); }
	std::string toggle_pause(uint64_t now) override
	{
		if (!playback) return "replay has not started";
		return race_replay::toggle_pause(*playback, playback_clock, is_paused, now);
	}
	void change_speed(int delta, uint64_t now) override
	{
		if (delta) playback_clock.change_speed(delta, now);
		else playback_clock.toggle_speed(now);
	}
	std::string set_direction(int direction, uint64_t now) override
	{
		if (!playback) return "replay has not started";
		viewer->sync_replay_render_settings(live);
		auto error = race_replay::set_direction(*playback, playback_clock, is_paused, direction, now);
		if (error.empty() && !playback->seeking() && playback->position() == 0) viewer->redraw();
		return error;
	}
	std::string restart(uint64_t now) override
	{
		if (!playback) return "replay has not started";
		viewer->sync_replay_render_settings(live);
		auto error = race_replay::restart(*playback, playback_clock, is_paused, now);
		if (error.empty() && !playback->seeking()) viewer->redraw();
		return error;
	}
	std::string step(uint64_t now) override
	{
		if (!playback) return "replay has not started";
		viewer->sync_replay_render_settings(live);
		return race_replay::step_forward(*playback, playback_clock, now);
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
		if (suspended) {
			playback_clock.update(now, true);
			return {};
		}
		std::string error;
		if (playback_clock.direction() < 0 && !is_paused) {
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
		if (error == "replay has ended") {
			is_paused = true;
			error.clear();
		}
		if (error.empty() && !is_paused && playback_clock.direction() > 0 &&
			playback->position() >= playback->length()) {
			is_paused = true;
			playback_clock.reset(now);
		}
		return error;
	}

private:
	model1 &live;
	replay_support &source;
	std::unique_ptr<model1> viewer;
	std::unique_ptr<race_replay::race_player> playback;
	std::shared_ptr<const race_replay::race_recording> recording;
	race_replay::playback_clock playback_clock{FRAME_HZ};
	bool is_paused = false, is_instant = false;
};
}

std::unique_ptr<replay_session> make_replay_session(model1 &live, replay_support &source)
{
	return std::make_unique<session>(live, source);
}
}
