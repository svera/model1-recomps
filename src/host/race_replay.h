#pragma once

#include "input_replay.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <new>
#include <optional>
#include <string>
#include <vector>

namespace race_replay {

class playback_clock
{
public:
	explicit playback_clock(double hz) : m_hz(hz) {}

	void reset(uint64_t now)
	{
		clear_pending();
		m_last = now;
		clear_pacing();
	}

	void clear_pending() { m_pending = 0; }

	void start(uint64_t now, double offset = 0)
	{
		m_speed_index = 2;
		m_direction = 1;
		reset(now);
		m_pending = std::clamp(offset, -1.0, 1.0);
	}

	void hold(uint64_t now)
	{
		m_pending = std::clamp(m_pending, -1.0, 1.0);
		m_last = now;
	}

	void resume_forward(uint64_t now)
	{
		m_pending = presentation_offset();
		m_direction = 1;
		m_last = now;
	}

	void toggle_speed(uint64_t now)
	{
		m_speed_index = m_speed_index == 1 ? 2 : 1;
		reset(now);
	}

	void change_speed(int delta, uint64_t now)
	{
		const int next = std::clamp(m_speed_index + delta, 0, 4);
		if (next == m_speed_index) return;
		m_speed_index = next;
		reset(now);
	}

	void set_direction(int direction, uint64_t now)
	{
		if (direction == m_direction) return;
		m_direction = direction;
		reset(now);
	}

	// refresh_hz > 0 (vsync on): elapsed time is taken in whole screen refreshes, drifting a tenth
	// of the way to the real clock per pass, as the live game paces smooth motion. Sampled raw, each
	// pass's wake-up jitter moved the replay's moment back and forth: a camera following a car held
	// the car still and shook the scenery, and arcade pictures were held for uneven refresh counts.
	void update(uint64_t now, bool paused, double refresh_hz = 0)
	{
		double elapsed = double(now - m_last) / 1e9;
		m_last = now;
		if (paused) {
			clear_pacing();
			return;
		}
		elapsed = paced(elapsed, refresh_hz);
		// Late rendering may skip pictures, but its elapsed simulation time must not be discarded.
		m_pending += elapsed * m_hz * speed();
	}

	double speed() const { return speeds[m_speed_index]; }
	int direction() const { return m_direction; }
	bool due() const { return m_pending >= 1; }
	bool defer_picture() const { return m_pending >= 2; }
	void queue_step() { m_pending = 1; }
	void advance() { --m_pending; }
	double fraction() const { return std::clamp(m_pending, 0.0, 1.0); }
	double presentation_offset() const { return m_direction * std::clamp(m_pending, -1.0, 1.0); }

private:
	void clear_pacing() { m_even_real = m_even_shown = m_pass_avg = 0; }

	double paced(double elapsed, double refresh_hz)
	{
		m_pass_avg = m_pass_avg > 0 ? m_pass_avg + (elapsed - m_pass_avg) * 0.05 : elapsed;
		const double per = m_pass_avg * refresh_hz, whole = std::round(per);
		if (refresh_hz <= 0 || elapsed > 0.5 || whole < 1 || std::fabs(per - whole) >= 0.12) {
			m_even_real = m_even_shown = 0;
			return elapsed;
		}
		const double unit = 1 / refresh_hz, step = std::max(1.0, std::round(elapsed * refresh_hz)) * unit;
		m_even_real += elapsed;
		const double behind = m_even_real - m_even_shown;
		const double result = std::max(0.0, std::fabs(behind - step) > 2 * unit ? behind : step + (behind - step) * 0.1);
		m_even_shown += result;
		if (m_even_shown > 1e6) { m_even_real -= m_even_shown; m_even_shown = 0; }
		return result;
	}

	double m_hz;
	double m_pending = 0;
	uint64_t m_last = 0;
	double m_even_real = 0, m_even_shown = 0, m_pass_avg = 0;
	static constexpr double speeds[] = {0.25, 0.5, 1, 2, 4};
	int m_speed_index = 2, m_direction = 1;
};

inline std::string speed_label(double speed)
{
	if (speed == 0.25) return "0.25x";
	if (speed == 0.5) return "0.5x";
	if (speed == 2) return "2x";
	if (speed == 4) return "4x";
	return "1x";
}

inline double progress_fraction(size_t position, size_t length, const playback_clock &clock)
{
	return length ? std::clamp((double(position) + clock.presentation_offset()) / double(length), 0.0, 1.0) : 0;
}

inline bool audio_enabled(const playback_clock &clock, bool paused)
{
	return !paused && clock.direction() != 0;
}

inline std::string time_label(uint64_t seconds)
{
	const auto two = [](uint64_t value) { return (value < 10 ? "0" : "") + std::to_string(value); };
	const std::string minutes = seconds >= 3600 ? two(seconds / 60 % 60) : std::to_string(seconds / 60);
	return (seconds >= 3600 ? std::to_string(seconds / 3600) + ":" : "") + minutes + ":" + two(seconds % 60);
}

inline std::string duration_label(size_t frames, double hz)
{
	return time_label(uint64_t(std::ceil(double(frames) / hz)));
}

inline std::string elapsed_label(size_t position, size_t length, const playback_clock &clock, double hz)
{
	const double frames = std::clamp(double(position) + clock.presentation_offset(), 0.0, double(length));
	return time_label(uint64_t(std::floor(frames / hz)));
}

struct replay_sound_event
{
	int scanline = 0;
	uint8_t value = 0;
};

struct sound_command
{
	uint16_t scanline = 0;
	uint8_t value = 0;
	bool operator==(const sound_command &) const = default;
};

struct sound_checkpoint
{
	size_t position = 0;
	std::vector<uint8_t> state;
};

struct replay_simulation_frame
{
	game::script_inputs input;
	bool rear_view = false;
	std::unique_ptr<m1comm::state> link;
	std::vector<replay_sound_event> sound;
};

struct replay_frame
{
	uint64_t number = 0;
	uint64_t ram_hash = 0;
	std::array<int16_t, 8> analog_input{ -1, -1, -1, -1, -1, -1, -1, -1 };
	std::shared_ptr<const model1::render_scene> scene;
	std::vector<sound_command> sound_commands;
	float music_volume = 1, effects_volume = 1;
	std::unique_ptr<replay_simulation_frame> simulation;
};

enum class recording_mode { simulation, scenes, scenes_and_simulation };

struct race_metadata
{
	int64_t started_unix_seconds;
	// Virtua Racing's race clock is measured in 1/32-second ticks.
	uint32_t best_lap_ticks, total_ticks;
	uint8_t course, difficulty, laps;
	bool operator==(const race_metadata &) const = default;
};

class scene_source
{
public:
	virtual ~scene_source() = default;
	// A null scene without an error means the frame is still loading.
	virtual std::string get(size_t frame, std::shared_ptr<const model1::render_scene> &scene) const = 0;
	virtual std::string error() const = 0;
	virtual void prefetch(size_t, int) const {}
};

class race_recording
{
public:
	struct checkpoint {
		size_t position;
		std::function<bool(model1 &)> restore;
	};
	// Recording payload, including sound checkpoints; simulation checkpoints and allocator overhead are separate.
	static constexpr size_t MAX_BYTES = 128 * 1024 * 1024;
	static constexpr size_t CHECKPOINT_INTERVAL = 300;
	static constexpr size_t MAX_CHECKPOINTS = 8;
	static constexpr size_t MAX_SCENE_BYTES = 512 * 1024 * 1024;
	static constexpr size_t SOUND_CHECKPOINT_INTERVAL = 60;
	size_t scene_bytes = 0;
	uint32_t cheats_used = 0;
	std::optional<race_metadata> metadata;
	std::shared_ptr<const model1::render_scene> initial_scene;
	std::vector<replay_frame> frames;
	std::shared_ptr<scene_source> loading_scenes;
	std::function<std::string(const race_recording &, const std::filesystem::path &,
		std::filesystem::path &)> staged_save;
	std::function<void()> cancel_staged_save;
	std::vector<sound_checkpoint> sound_checkpoints;
	std::vector<checkpoint> checkpoints;
	std::function<bool(model1 &)> restore;

	void add_checkpoint(checkpoint point)
	{
		checkpoints.push_back(std::move(point));
		if (checkpoints.size() <= MAX_CHECKPOINTS) return;
		size_t remove = 0;
		size_t smallest_gap = checkpoints[1].position;
		for (size_t i = 1; i + 1 < checkpoints.size(); ++i) {
			const size_t gap = checkpoints[i + 1].position - checkpoints[i - 1].position;
			if (gap < smallest_gap) {
				smallest_gap = gap;
				remove = i;
			}
		}
		checkpoints.erase(checkpoints.begin() + remove);
	}
};

class race_recorder
{
public:
	explicit race_recorder(model1 &machine, size_t max_bytes = race_recording::MAX_BYTES,
		recording_mode mode = recording_mode::simulation, bool segmented_scenes = false)
		: m_machine(machine), m_max_bytes(std::min(max_bytes, race_recording::MAX_BYTES)),
		  m_scenes(mode != recording_mode::simulation), m_simulation(mode != recording_mode::scenes),
		  m_segmented_scenes(segmented_scenes) {}
	race_recorder(const race_recorder &) = delete;
	race_recorder &operator=(const race_recorder &) = delete;
	~race_recorder() { stop(); }

	std::string start()
	{
		if (m_active || m_machine.replay_sound_command_observers.contains(this) ||
			(m_simulation && (m_machine.replay_link_observer || m_machine.replay_link_override ||
			m_machine.replay_sound_observer || m_machine.replay_sound_reply)))
			return "replay recording hooks are already in use";
		m_data.reset();
		m_bytes = 0;
		m_error.clear();
		m_scene_segments.clear();
		try {
			m_data = std::make_shared<race_recording>();
			m_sound_enabled = bool(m_machine.audio());
			if (m_scenes) {
				size_t allocated = 0;
				if (auto error = m_machine.capture_render_scene(m_data->initial_scene, allocated); !error.empty())
					return error;
				if (allocated > race_recording::MAX_SCENE_BYTES)
					return "replay scene recording memory limit reached";
				m_data->scene_bytes = allocated;
				if (m_segmented_scenes)
					m_scene_segments.push_back({model1::render_scene_storage_lifetime(*m_data->initial_scene), allocated});
			}
			return attach_hooks();
		} catch (const std::bad_alloc &) {
			return "replay recording allocation failed";
		}
	}

	std::string resume()
	{
		if (!m_data) return "replay recording has no data to resume";
		if (m_active || m_machine.replay_sound_command_observers.contains(this) ||
			(m_simulation && (m_machine.replay_link_observer || m_machine.replay_link_override ||
			m_machine.replay_sound_observer || m_machine.replay_sound_reply)))
			return "replay recording hooks are already in use";
		m_error.clear();
		m_in_frame = false;
		return attach_hooks();
	}

	std::string begin_frame()
	{
		if (!m_active || m_in_frame || m_machine.scanline()) return "invalid replay frame boundary";
		if (!m_error.empty()) return m_error;
		if (bool(m_machine.audio()) != m_sound_enabled) return m_error = "replay sound board changed during recording";
		if (m_machine.audio() && m_data->frames.size() % race_recording::SOUND_CHECKPOINT_INTERVAL == 0) {
			sound_checkpoint point{m_data->frames.size(), {}};
			// Replay audio has no main CPU to receive sound-board replies.
			if (auto error = m_machine.audio()->save_replay_state(point.state, false); !error.empty()) return m_error = error;
			if (!grow(m_data->sound_checkpoints) || !can_allocate(point.state.capacity())) return m_error;
			m_bytes += point.state.capacity();
			m_data->sound_checkpoints.push_back(std::move(point));
		}
		if (!grow(m_data->frames)) return m_error;
		m_data->frames.emplace_back();
		auto &frame = m_data->frames.back();
		frame.number = m_machine.frame_number();
		if (m_machine.audio()) {
			frame.music_volume = m_machine.audio()->music_volume();
			frame.effects_volume = m_machine.audio()->effects_volume();
		}
		for (size_t channel = 0; channel < frame.analog_input.size(); channel++)
			frame.analog_input[channel] = m_machine.has_analog_input(int(channel))
				? m_machine.m_analog_inputs[channel] : -1;
		if (m_simulation) {
			if (!can_allocate(sizeof(replay_simulation_frame))) return m_error;
			try {
				frame.simulation = std::make_unique<replay_simulation_frame>();
			} catch (const std::bad_alloc &) {
				return m_error = "replay recording allocation failed";
			}
			m_bytes += sizeof(replay_simulation_frame);
			frame.simulation->input = input_replay::capture(m_machine);
			frame.simulation->rear_view = m_machine.rear_view();
		}
		m_in_frame = true;
		return {};
	}

	std::string end_frame()
	{
		if (!m_active || !m_in_frame || m_machine.scanline() ||
			m_machine.frame_number() != m_data->frames.back().number + 1)
			return "invalid replay frame completion";
		m_in_frame = false;
		if (bool(m_machine.audio()) != m_sound_enabled) m_error = "replay sound board changed during recording";
		if (m_error.empty() && m_simulation &&
			bool(m_machine.link()) != bool(m_data->frames.back().simulation->link))
			m_error = "replay link event was not captured";
		if (m_error.empty()) m_data->frames.back().ram_hash = input_replay::ram_hash(m_machine);
		if (m_error.empty() && m_scenes) {
			try {
				if (m_segmented_scenes) {
					for (auto it = m_scene_segments.begin(); it != m_scene_segments.end();) {
						if (it->storage.expired()) {
							m_data->scene_bytes -= it->bytes;
							it = m_scene_segments.erase(it);
						} else ++it;
					}
				}
				auto scene = m_data->frames.size() > 1 ? m_data->frames[m_data->frames.size() - 2].scene
					: m_data->initial_scene;
				const bool new_segment = m_segmented_scenes &&
					(!scene || m_data->frames.size() % SCENE_SEGMENT_FRAMES == 0);
				if (new_segment) scene.reset();
				size_t allocated = 0;
				m_error = m_machine.capture_render_scene(scene, allocated);
				if (m_error.empty()) {
					if (allocated > race_recording::MAX_SCENE_BYTES - m_data->scene_bytes)
						m_error = "replay scene recording memory limit reached";
					else {
						m_data->scene_bytes += allocated;
						if (m_segmented_scenes) {
							if (new_segment)
								m_scene_segments.push_back({model1::render_scene_storage_lifetime(*scene), allocated});
							else
								m_scene_segments.back().bytes += allocated;
						}
						m_data->frames.back().scene = std::move(scene);
					}
				}
			} catch (const std::bad_alloc &) {
				m_error = "replay scene recording allocation failed";
			}
		}
		return m_error;
	}

	std::string stop_before_frame()
	{
		if (!m_active || !m_in_frame || m_machine.scanline() ||
			m_machine.frame_number() != m_data->frames.back().number + 1)
			return "invalid replay frame completion";
		if (!m_error.empty()) return m_error;
		if (const auto &simulation = m_data->frames.back().simulation) {
			m_bytes -= sizeof(replay_simulation_frame) +
				simulation->sound.capacity() * sizeof(replay_sound_event) +
				(simulation->link ? sizeof(m1comm::state) : 0);
		}
		m_bytes -= m_data->frames.back().sound_commands.capacity() * sizeof(sound_command);
		m_data->frames.pop_back();
		if (!m_data->sound_checkpoints.empty() && m_data->sound_checkpoints.back().position == m_data->frames.size()) {
			m_bytes -= m_data->sound_checkpoints.back().state.capacity();
			m_data->sound_checkpoints.pop_back();
		}
		stop();
		return {};
	}

	void stop()
	{
		if (!m_active) return;
		m_machine.replay_sound_command_observers.erase(this);
		if (m_simulation) {
			m_machine.replay_link_observer = {};
			m_machine.replay_sound_observer = {};
		}
		if (m_scenes) m_machine.set_scene_recording(false);
		m_active = false;
		m_in_frame = false;
	}

	const race_recording &data() const { return *m_data; }
	std::shared_ptr<const race_recording> share() const { return m_data; }
	void set_scene_source(std::shared_ptr<scene_source> source) { m_data->loading_scenes = std::move(source); }
	void set_staged_save(decltype(race_recording::staged_save) save) { m_data->staged_save = std::move(save); }
	void set_staged_save_cancel(std::function<void()> cancel) { m_data->cancel_staged_save = std::move(cancel); }
	void release_scene(size_t frame) { m_data->frames.at(frame).scene.reset(); }
	void observe_cheats(uint32_t cheats) { m_data->cheats_used |= cheats; }
	void set_metadata(race_metadata metadata) { m_data->metadata = metadata; }
	void set_restore(std::function<bool(model1 &)> restore) { m_data->restore = std::move(restore); }
	bool checkpoint_due() const
	{
		return m_simulation && m_data && !m_in_frame && !m_data->frames.empty() &&
			m_data->frames.size() % race_recording::CHECKPOINT_INTERVAL == 0;
	}
	void add_checkpoint(std::function<bool(model1 &)> restore)
	{
		m_data->add_checkpoint({m_data->frames.size(), std::move(restore)});
	}
	const std::string &error() const { return m_error; }

private:
	std::string attach_hooks()
	{
		try {
			m_active = true;
			m_machine.replay_sound_command_observers.emplace(this, [this](uint64_t number, int line, uint8_t value) {
				if (!current(number)) return;
				auto &commands = m_data->frames.back().sound_commands;
				if (line < 0 || line >= model1::FRAME_LINES || commands.size() >= model1::FRAME_LINES ||
					(!commands.empty() && line < commands.back().scanline)) {
					m_error = "invalid replay sound command timing";
					return;
				}
				if (grow(commands)) commands.push_back({uint16_t(line), value});
			});
			if (m_scenes) m_machine.set_scene_recording(true);
			if (!m_simulation) return {};
			m_machine.replay_link_observer = [this](uint64_t number, const m1comm &link) {
				if (!current(number)) return;
				auto &simulation = *m_data->frames.back().simulation;
				if (simulation.link) {
					m_error = "duplicate replay link event";
					return;
				}
				if (!can_allocate(sizeof(m1comm::state))) return;
				try {
					simulation.link = std::make_unique<m1comm::state>(link.save_state());
					m_bytes += sizeof(m1comm::state);
				} catch (const std::bad_alloc &) {
					m_error = "replay recording allocation failed";
				}
			};
			m_machine.replay_sound_observer = [this](uint64_t number, int line, uint8_t value) {
				if (!current(number)) return;
				auto &sound = m_data->frames.back().simulation->sound;
				if (grow(sound)) sound.push_back({line, value});
			};
		} catch (const std::bad_alloc &) {
			stop();
			return "replay recording allocation failed";
		}
		return {};
	}
	bool current(uint64_t number)
	{
		if (m_in_frame && m_error.empty() && !m_data->frames.empty() &&
			m_data->frames.back().number == number) return true;
		if (m_error.empty()) m_error = "replay event outside its frame";
		return false;
	}
	bool can_allocate(size_t bytes)
	{
		if (!m_error.empty()) return false;
		if (m_bytes > m_max_bytes || bytes > m_max_bytes - m_bytes) {
			m_error = "replay recording memory limit reached";
			return false;
		}
		return true;
	}
	template <typename T> bool grow(std::vector<T> &values)
	{
		if (!m_error.empty()) return false;
		if (values.size() < values.capacity()) return true;
		const size_t previous = values.capacity();
		const size_t capacity = previous ? previous * 2 : 1;
		if (capacity < previous || capacity > m_max_bytes / sizeof(T) ||
			!can_allocate(capacity * sizeof(T))) {
			if (m_error.empty()) m_error = "replay recording memory limit reached";
			return false;
		}
		try {
			values.reserve(capacity);
		} catch (const std::bad_alloc &) {
			m_error = "replay recording allocation failed";
			return false;
		}
		const size_t allocated = (values.capacity() - previous) * sizeof(T);
		if (allocated > m_max_bytes - m_bytes) {
			m_error = "replay recording memory limit reached";
			return false;
		}
		m_bytes += allocated;
		return true;
	}
	model1 &m_machine;
	std::shared_ptr<race_recording> m_data;
	const size_t m_max_bytes;
	const bool m_scenes;
	const bool m_simulation;
	const bool m_segmented_scenes;
	static constexpr size_t SCENE_SEGMENT_FRAMES = 120;
	// Allocations can be shared by scenes, the encoder, and the viewer.
	// Charge the whole segment until its storage no longer has an owner.
	struct scene_segment {
		std::weak_ptr<const void> storage;
		size_t bytes;
	};
	std::vector<scene_segment> m_scene_segments;
	size_t m_bytes = 0;
	bool m_active = false, m_in_frame = false, m_sound_enabled = false;
	std::string m_error;
};

inline std::string replay_race_frame(model1 &machine, const replay_frame &frame)
{
	if (!frame.simulation) return "replay simulation data is unavailable";
	const auto &simulation = *frame.simulation;
	if (machine.scanline() || machine.frame_number() != frame.number)
		return "replay frame does not match the checkpoint";
	if (machine.replay_link_observer || machine.replay_link_override ||
		machine.replay_sound_observer || machine.replay_sound_reply)
		return "replay playback hooks are already in use";
	if (machine.audio()) return "replay playback requires an isolated silent sound board";
	if (bool(machine.link()) != bool(simulation.link)) return "replay link configuration differs";
	if (const auto error = input_replay::apply(machine, simulation.input); !error.empty()) return error;
	machine.set_rear_view(simulation.rear_view);
	size_t sound_index = 0;
	bool link_seen = false;
	struct clear_hooks {
		model1 &machine;
		~clear_hooks() { machine.replay_link_override = {}; machine.replay_sound_reply = {}; }
	} cleanup{machine};
	try {
		machine.replay_link_override = [&](uint64_t, m1comm &link) {
			link_seen = true;
			link.load_state(*simulation.link);
		};
		machine.replay_sound_reply = [&](uint64_t, int line) -> std::optional<uint8_t> {
			if (sound_index < simulation.sound.size() && simulation.sound[sound_index].scanline == line)
				return simulation.sound[sound_index++].value;
			return std::nullopt;
		};
	} catch (const std::bad_alloc &) {
		return "replay playback allocation failed";
	}
	machine.run_frame();
	if (link_seen != bool(simulation.link) || sound_index != simulation.sound.size())
		return "replay external events diverged";
	if (input_replay::ram_hash(machine) != frame.ram_hash) return "replay simulation diverged";
	return {};
}

class race_player
{
public:
	enum class mode { verified_simulation, scenes };
	race_player(model1 &machine, std::shared_ptr<const race_recording> recording, mode playback)
		: race_player(machine, std::move(recording), {}, {}, playback) {}
	race_player(model1 &machine, std::shared_ptr<const race_recording> recording, std::function<std::string()> restore,
		std::function<void()> reset_runtime = {}, mode playback = mode::verified_simulation)
		: m_machine(machine), m_recording(std::move(recording)), m_restore(std::move(restore)),
		  m_reset_runtime(std::move(reset_runtime)), m_mode(playback) {}

	std::string start(size_t target)
	{
		if (!m_recording) return "replay recording is unavailable";
		if (target > m_recording->frames.size()) return "replay seek is beyond the recording";
		m_started = false;
		m_scene_pending = false;
		m_current_scene.reset();
		m_reverse_camera_guard.reset();
		m_reverse_camera_boundary = false;
		if (m_mode == mode::scenes) {
			if (m_recording->frames.empty()) return "replay recording is empty";
			const auto error = show_scene(target);
			m_started = error.empty();
			return error;
		}
		if (!m_recording->frames.empty() && !m_recording->frames.front().simulation)
			return "replay simulation data is unavailable";
		if (const auto error = restore_for(target); !error.empty()) return error;
		m_target = target;
		m_started = true;
		return {};
	}

	std::string seek(size_t target)
	{
		if (!m_started) return "replay has not started";
		if (target > m_recording->frames.size()) return "replay seek is beyond the recording";
		m_reverse_camera_guard.reset();
		m_reverse_camera_boundary = false;
		if (m_mode == mode::scenes) return show_scene(target);
		const auto *checkpoint = checkpoint_for(target);
		if (target < m_position || (checkpoint && checkpoint->position > m_position)) {
			if (const auto error = restore_for(target); !error.empty()) {
				m_started = false;
				return error;
			}
		}
		m_target = target;
		return {};
	}

	std::string advance(size_t budget)
	{
		if (!m_started) return "replay has not started";
		if (m_mode == mode::scenes) return seeking() ? show_scene(m_target) : std::string();
		while (m_position < m_target && budget--) {
			if (const auto error = replay_race_frame(m_machine, m_recording->frames[m_position]); !error.empty()) {
				m_started = false;
				return error;
			}
			++m_position;
		}
		return {};
	}

	std::string step()
	{
		if (!m_started) return "replay has not started";
		if (seeking()) return "replay seek is still in progress";
		if (m_position >= m_recording->frames.size()) return "replay has ended";
		if (m_mode == mode::scenes) return show_scene(m_position + 1);
		if (const auto error = replay_race_frame(m_machine, m_recording->frames[m_position]); !error.empty()) {
			m_started = false;
			return error;
		}
		m_target = ++m_position;
		return {};
	}

	bool seeking() const { return m_position != m_target || m_scene_pending; }
	bool scene_playback() const { return m_mode == mode::scenes; }
	const race_recording *recording() const { return m_recording.get(); }
	size_t position() const { return m_position; }
	size_t target() const { return m_target; }
	size_t length() const { return m_recording ? m_recording->frames.size() : 0; }
	void prefetch_next(int direction) const
	{
		if (!m_recording || !m_recording->loading_scenes || m_mode != mode::scenes) return;
		if (direction > 0 && m_position < length()) m_recording->loading_scenes->prefetch(m_position, 1);
		else if (direction < 0 && m_position > 1) m_recording->loading_scenes->prefetch(m_position - 2, -1);
	}
	void guard_pending_reverse_camera(uint32_t owner) { m_reverse_camera_guard = owner; }
	bool take_reverse_camera_boundary()
	{
		const bool boundary = m_reverse_camera_boundary;
		m_reverse_camera_boundary = false;
		return boundary;
	}
	std::string loading_error() const
	{
		return m_recording && m_recording->loading_scenes ? m_recording->loading_scenes->error() : std::string();
	}
	std::string render_audio(size_t from, size_t to, std::vector<int16_t> &output) const
	{
		if (!m_recording || from > length() || to > length()) return "Replay audio position exceeds the recording";
		if (m_recording->sound_checkpoints.empty()) return {};
		const bool reverse = to < from;
		try {
			for (size_t cursor = from; cursor != to; reverse ? --cursor : ++cursor) {
				const size_t frame = reverse ? cursor - 1 : cursor;
				if (auto error = prepare_audio(frame); !error.empty()) {
					m_sound.reset();
					m_audio_cache.clear();
					return error;
				}
				const auto &samples = m_audio_cache[frame - m_audio_cache_begin];
				if (reverse) {
					for (size_t sample = samples.size(); sample > 0; sample -= 2) {
						output.push_back(samples[sample - 2]);
						output.push_back(samples[sample - 1]);
					}
				} else output.insert(output.end(), samples.begin(), samples.end());
			}
			return {};
		} catch (const std::exception &error) {
			m_sound.reset();
			m_audio_cache.clear();
			return std::string("Could not regenerate replay audio: ") + error.what();
		}
	}
	const std::array<int16_t, 8> *analog_input_at(double position) const
	{
		if (!m_recording || m_recording->frames.empty() || !std::isfinite(position)) return nullptr;
		const double index = std::clamp(std::ceil(position) - 1, 0.0,
			double(m_recording->frames.size() - 1));
		return &m_recording->frames[size_t(index)].analog_input;
	}

private:
	std::string prepare_audio(size_t frame) const
	{
		constexpr size_t interval = race_recording::SOUND_CHECKPOINT_INTERVAL;
		const size_t begin = frame / interval * interval;
		if (m_audio_cache.empty() || m_audio_cache_begin != begin) {
			m_audio_cache.clear();
			const size_t checkpoint = begin / interval;
			if (checkpoint >= m_recording->sound_checkpoints.size() ||
				m_recording->sound_checkpoints[checkpoint].position != begin)
				return "Replay sound checkpoint is unavailable";
			if (!m_sound) m_sound = m_machine.make_sound_board();
			if (auto error = m_sound->load_replay_state(m_recording->sound_checkpoints[checkpoint].state); !error.empty())
				return error;
			m_audio_cache_begin = begin;
			m_audio_cache.reserve(interval);
		}
		std::vector<int16_t> discarded;
		for (size_t i = m_audio_cache.size(); i <= frame - begin; ++i) {
			const auto &recorded = m_recording->frames[begin + i];
			if (!std::isfinite(recorded.music_volume) || recorded.music_volume < 0 || recorded.music_volume > 1 ||
				!std::isfinite(recorded.effects_volume) || recorded.effects_volume < 0 || recorded.effects_volume > 1 ||
				recorded.sound_commands.size() > model1::FRAME_LINES)
				return "Invalid replay sound frame";
			m_sound->set_volumes(recorded.music_volume, recorded.effects_volume);
			std::vector<int16_t> samples;
			size_t command = 0;
			for (int line = 0; line < model1::FRAME_LINES; ++line) {
				while (command < recorded.sound_commands.size() && recorded.sound_commands[command].scanline == line)
					m_sound->rx_byte(recorded.sound_commands[command++].value);
				discarded.clear();
				m_sound->run(model1::SCANLINE_USEC, discarded, &samples);
				while (m_sound->tx_pending()) m_sound->tx_byte();
			}
			if (command != recorded.sound_commands.size()) return "Invalid replay sound command timing";
			m_audio_cache.push_back(std::move(samples));
		}
		return {};
	}

	std::string show_scene(size_t position)
	{
		auto scene = position ? m_recording->frames[position - 1].scene : m_recording->initial_scene;
		if (position && m_recording->loading_scenes) {
			if (auto error = m_recording->loading_scenes->get(position - 1, scene); !error.empty()) {
				m_started = false;
				return error;
			}
			if (!scene) {
				m_target = position;
				m_scene_pending = true;
				return {};
			}
		}
		if (!scene) {
			m_started = false;
			return "replay scene is unavailable";
		}
		try {
			if (const auto error = m_machine.load_render_scene(*scene); !error.empty()) {
				m_started = false;
				return error;
			}
		} catch (const std::bad_alloc &) {
			m_started = false;
			return "replay scene playback allocation failed";
		}
		if (m_machine.frame_number() != (position ? m_recording->frames[position - 1].number + 1
			: m_recording->frames.front().number) ||
			(position && input_replay::ram_hash(m_machine) != m_recording->frames[position - 1].ram_hash)) {
			m_started = false;
			return "replay scene differs from the recording";
		}
		try {
			const auto camera = m_machine.replay_camera_override();
			if (m_reverse_camera_guard && camera && camera->owner == *m_reverse_camera_guard) {
				const auto targets = m_machine.replay_camera_targets();
				if (!m_machine.replay_camera_available_at(double(m_machine.frame_number()) - 1) ||
					std::find(targets.begin(), targets.end(), camera->owner) == targets.end()) {
					if (!m_current_scene) {
						m_started = false;
						return "replay camera boundary could not be restored";
					}
					if (const auto error = m_machine.load_render_scene(*m_current_scene); !error.empty()) {
						m_started = false;
						return error;
					}
					m_target = m_position;
					m_scene_pending = false;
					m_reverse_camera_guard.reset();
					m_reverse_camera_boundary = true;
					return {};
				}
			}
		} catch (const std::bad_alloc &) {
			m_started = false;
			return "replay scene playback allocation failed";
		}
		m_reverse_camera_guard.reset();
		m_current_scene = std::move(scene);
		m_position = m_target = position;
		m_scene_pending = false;
		return {};
	}

	const race_recording::checkpoint *checkpoint_for(size_t target) const
	{
		const race_recording::checkpoint *result = nullptr;
		for (const auto &point : m_recording->checkpoints) {
			// Replay at least one frame to produce the requested picture.
			if (point.position >= target) break;
			result = &point;
		}
		return result;
	}

	std::string restore_for(size_t target)
	{
		const auto *point = checkpoint_for(target);
		if (!point) {
			if (!m_restore) return "replay checkpoint restoration is unavailable";
			if (const auto error = m_restore(); !error.empty()) return error;
			m_position = 0;
			return {};
		}
		if (!point->restore || !point->restore(m_machine)) return "could not restore the race replay checkpoint";
		if (m_reset_runtime) m_reset_runtime();
		if (!point->position || point->position > m_recording->frames.size() ||
			m_machine.frame_number() != m_recording->frames[point->position - 1].number + 1 ||
			input_replay::ram_hash(m_machine) != m_recording->frames[point->position - 1].ram_hash)
			return "replay checkpoint diverged";
		m_position = point->position;
		return {};
	}

	model1 &m_machine;
	std::shared_ptr<const race_recording> m_recording;
	std::function<std::string()> m_restore;
	std::function<void()> m_reset_runtime;
	mode m_mode;
	size_t m_position = 0, m_target = 0;
	bool m_started = false;
	bool m_scene_pending = false;
	std::shared_ptr<const model1::render_scene> m_current_scene;
	std::optional<uint32_t> m_reverse_camera_guard;
	bool m_reverse_camera_boundary = false;
	mutable std::unique_ptr<m1audio> m_sound;
	mutable size_t m_audio_cache_begin = 0;
	mutable std::vector<std::vector<int16_t>> m_audio_cache;
};

inline std::string append_audio(const race_player &player, size_t from, size_t to, std::vector<int16_t> &output)
{
	return player.render_audio(from, to, output);
}

inline std::string toggle_pause(race_player &player, playback_clock &clock, bool &paused, uint64_t now)
{
	if (paused) {
		if (player.target() == player.length()) {
			const auto error = player.seek(0);
			if (!error.empty()) return error;
			clock.set_direction(1, now);
			clock.reset(now);
		} else clock.resume_forward(now);
	} else {
		clock.hold(now);
	}
	paused = !paused;
	return {};
}

inline std::string set_direction(race_player &player, playback_clock &clock, bool &paused,
	int direction, uint64_t now)
{
	clock.set_direction(direction, now);
	if (paused) clock.reset(now);
	paused = direction < 0 ? player.target() == 0 : player.target() == player.length();
	return {};
}

// Shows the next frame and stays paused.
inline std::string step_forward(race_player &player, playback_clock &clock, uint64_t now)
{
	if (player.seeking() || player.target() >= player.length()) return {};
	clock.set_direction(1, now);
	clock.reset(now);
	return player.seek(player.target() + 1);
}

// Plays from the beginning, forward, at the chosen speed.
inline std::string restart(race_player &player, playback_clock &clock, bool &paused, uint64_t now)
{
	if (const auto error = player.seek(0); !error.empty()) return error;
	clock.set_direction(1, now);
	clock.reset(now);
	paused = false;
	return {};
}

inline std::string advance_seek(race_player &player, model1 &machine, size_t budget)
{
	if (player.scene_playback()) return player.advance(budget);
	const size_t remaining = player.target() - player.position();
	if (remaining > 2) {
		machine.set_drawing(false);
		const auto error = player.advance(std::min(remaining - 2, budget));
		machine.set_drawing(true);
		if (!error.empty()) return error;
	}
	if (player.target() - player.position() <= 2)
		return player.advance(std::min<size_t>(2, budget));
	return {};
}

inline std::string rewind(race_player &player, model1 &machine, playback_clock &clock, bool &paused)
{
	const auto camera = machine.replay_camera_override();
	if (!player.seeking() && player.scene_playback() && camera && camera->owner) {
		struct restore_drawing {
			model1 &machine;
			bool enabled;
			~restore_drawing() { machine.set_drawing(enabled); }
		} drawing{machine, machine.drawing()};
		machine.set_drawing(false);
		bool stepped = false;
		auto finish = [&] {
			machine.set_drawing(drawing.enabled);
			if (stepped && drawing.enabled && !machine.smooth()) machine.redraw();
			return std::string();
		};
		auto available = [&](double fraction = 0) {
			if (!machine.replay_camera_available_at(double(machine.frame_number()) - 1 - fraction)) return false;
			const auto targets = machine.replay_camera_targets();
			return std::find(targets.begin(), targets.end(), camera->owner) != targets.end();
		};
		bool following = available();
		while (clock.due() && player.position()) {
			const size_t previous = player.position();
			stepped = true;
			if (const auto error = player.seek(previous - 1); !error.empty()) return error;
			if (player.seeking()) {
				if (following) player.guard_pending_reverse_camera(camera->owner);
				clock.advance();
				return finish();
			}
			const bool next_available = available();
			if (following && !next_available) {
				if (const auto error = player.seek(previous); !error.empty()) return error;
				if (!available()) return "replay camera boundary could not be restored";
				clock.clear_pending();
				paused = true;
				return finish();
			}
			following = next_available;
			clock.advance();
		}
		if (following && clock.fraction() && !available(clock.fraction())) {
			clock.clear_pending();
			paused = true;
			if (!available()) return "replay camera boundary could not be restored";
		}
		if (!player.position()) {
			clock.clear_pending();
			paused = true;
		}
		return finish();
	}
	if (!player.seeking() && clock.due()) {
		size_t frames = 0;
		while (clock.due() && frames < player.position()) {
			clock.advance();
			++frames;
		}
		const size_t position = player.position();
		if (const auto error = player.seek(position > frames ? position - frames : 0); !error.empty())
			return error;
		if (!player.seeking() && player.position() == 0) machine.redraw();
	}
	if (player.seeking()) {
		if (const auto error = advance_seek(player, machine, 300); !error.empty()) return error;
	}
	if (player.take_reverse_camera_boundary()) {
		clock.clear_pending();
		paused = true;
		if (machine.drawing() && !machine.smooth()) machine.redraw();
		return {};
	}
	if (!player.seeking() && player.position() == 0) paused = true;
	return {};
}

inline std::string step_backward(race_player &player, model1 &machine, playback_clock &clock, uint64_t now)
{
	if (player.seeking() || !player.target()) return {};
	clock.set_direction(-1, now);
	clock.reset(now);
	clock.queue_step();
	bool paused = true;
	return rewind(player, machine, clock, paused);
}

inline std::string forward(race_player &player, model1 &machine, playback_clock &clock)
{
	size_t frames = 0;
	while (clock.due() && frames < player.length() - player.position()) {
		clock.advance();
		++frames;
	}
	if (frames) {
		if (const auto error = player.seek(player.position() + frames); !error.empty()) return error;
	}
	return player.seeking() ? advance_seek(player, machine, 300) : std::string();
}

}
