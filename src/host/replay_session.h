#pragma once

#include <cstdint>
#include <memory>
#include <string>

class model1;
namespace race_replay {
class race_recording;
class race_player;
class playback_clock;
}

class replay_session
{
public:
	enum class camera_action { cycle, toggle_live, vr_view };
	virtual ~replay_session() = default;
	virtual std::string start(bool paused_view, bool allow_instant, uint64_t now, bool smooth_bg, bool edge_aa) = 0;
	virtual void stop() = 0;
	virtual model1 *machine() const = 0;
	virtual const race_replay::race_player *player() const = 0;
	virtual const race_replay::playback_clock &clock() const = 0;
	virtual bool paused() const = 0;
	virtual bool instant() const = 0;
	virtual void pause(uint64_t now) = 0;
	virtual std::string toggle_pause(uint64_t now) = 0;
	virtual void change_speed(int delta, uint64_t now) = 0;
	virtual std::string set_direction(int direction, uint64_t now) = 0;
	virtual std::string restart(uint64_t now) = 0;
	virtual std::string step(uint64_t now) = 0;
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
