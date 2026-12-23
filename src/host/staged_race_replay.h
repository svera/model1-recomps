#pragma once

#include "race_replay_file.h"
#include <condition_variable>
#include <deque>
#include <list>

namespace staged_race_replay {

struct read_result {
	std::shared_ptr<const model1::render_scene> scene;
	size_t bytes = 0;
	std::string error;
};

struct snapshot_result {
	std::shared_ptr<replay_blocks::builder> builder;
	std::vector<uint32_t> records;
	std::string error;
};

class worker {
	struct work {
		size_t index = 0;
		std::shared_ptr<const model1::render_scene> scene;
		std::shared_ptr<std::promise<read_result>> read;
		std::shared_ptr<std::promise<snapshot_result>> snapshot;
	};
	struct read_job {
		std::shared_ptr<replay_blocks::builder> snapshot;
		uint32_t record;
		std::shared_ptr<std::promise<read_result>> response;
	};
public:
	worker(model1 &live, const std::filesystem::path &directory)
		: title(live.title()), directory(directory), stage_client(std::make_shared<replay_stage_io::client>())
	{
		reader = std::thread([this] { read_loop(); });
		try {
			writer = std::thread([this] { write_loop(); });
		} catch (const std::system_error &) {
			{
				std::lock_guard lock(read_mutex);
				reader_stopping = true;
				read_changed.notify_all();
			}
			reader.join();
			throw;
		}
	}
	worker(const worker &) = delete;
	worker &operator=(const worker &) = delete;
	~worker()
	{
		request_stop();
		if (writer.joinable()) writer.join();
		if (reader.joinable()) reader.join();
	}

	void request_stop()
	{
		{
			std::lock_guard lock(mutex);
			stopping = true;
			changed.notify_all();
		}
		{
			std::lock_guard lock(read_mutex);
			reader_stopping = true;
			read_changed.notify_all();
		}
		stage_client->cancel();
	}

	std::string add(std::shared_ptr<const model1::render_scene> scene, size_t index)
	{
		std::lock_guard lock(mutex);
		if (!failure.empty()) return failure;
		if (stopping || sealed) return "replay recording worker has stopped";
		if (!scene || index != next_index || index > race_replay_file::MAX_FRAMES)
			return fail_locked("invalid staged replay frame sequence");
		if (queue.size() >= queue_limit)
			return fail_locked("replay recording stopped: storage cannot keep up");
		try {
			queue.push_back({index, std::move(scene), {}, {}});
			++next_index;
			changed.notify_one();
			return {};
		} catch (const std::bad_alloc &) {
			return fail_locked("could not allocate staged replay work");
		}
	}

	void seal()
	{
		std::lock_guard lock(mutex);
		sealed = true;
	}

	std::string error()
	{
		std::lock_guard lock(mutex);
		return failure;
	}
	bool cancelled() const { return stage_client->is_cancelled(); }

	std::optional<std::future<read_result>> request_read(size_t frame, std::string &error,
		bool speculative = false)
	{
		std::lock_guard lock(mutex);
		if (!failure.empty()) { error = failure; return {}; }
		if (stopping) { error = "staged replay worker has stopped"; return {}; }
		if (queue.size() >= queue_limit || (speculative && !queue.empty())) return {};
		auto response = std::make_shared<std::promise<read_result>>();
		auto future = response->get_future();
		queue.push_back({frame + 1, {}, std::move(response), {}});
		changed.notify_one();
		return future;
	}

	snapshot_result snapshot()
	{
		auto response = std::make_shared<std::promise<snapshot_result>>();
		auto future = response->get_future();
		{
			std::unique_lock lock(mutex);
			if (!sealed) return {{}, {}, "replay recording is not complete"};
			changed.wait(lock, [this] { return queue.size() < queue_limit || stopping || !failure.empty(); });
			if (!failure.empty()) return {{}, {}, failure};
			if (stopping) return {{}, {}, "staged replay worker has stopped"};
			queue.push_back({0, {}, {}, std::move(response)});
			changed.notify_one();
		}
		return future.get();
	}

	worker *next_retired = nullptr;

private:
	static std::unique_ptr<model1> make_machine(game::id title)
	{
		model1::regions regions;
		regions.title = title;
		regions.replay_presentation = true;
		auto machine = std::make_unique<model1>(std::move(regions));
		machine->set_drawing(false);
		return machine;
	}

	std::string fail_locked(std::string error)
	{
		if (failure.empty()) failure = std::move(error);
		changed.notify_all();
		return failure;
	}

	void write_loop()
	{
		std::vector<std::shared_ptr<const model1::render_scene>> retained;
		try {
			machine = make_machine(title);
			{
				auto machine = make_machine(title);
				std::lock_guard lock(read_mutex);
				reader_machine = std::move(machine);
				reader_ready = true;
				read_changed.notify_one();
			}
			builder = std::make_unique<replay_blocks::builder>(directory, stage_client);
			builder->enable_grouped_pages();
		} catch (const std::exception &exception) {
			{
				std::lock_guard lock(mutex);
				fail_locked(exception.what());
			}
			{
				std::lock_guard lock(read_mutex);
				reader_stopping = true;
				read_changed.notify_one();
			}
		}
		for (;;) {
			work item;
			{
				std::unique_lock lock(mutex);
				changed.wait(lock, [this] { return stopping || !failure.empty() || !queue.empty(); });
				if (stopping || !failure.empty()) {
					const std::string error = failure.empty() ? "staged replay worker has stopped" : failure;
					auto abandoned = std::move(queue);
					lock.unlock();
					for (auto &pending : abandoned) {
						if (pending.read) pending.read->set_value({{}, 0, error});
						if (pending.snapshot) pending.snapshot->set_value({{}, {}, error});
					}
					return;
				}
				item = std::move(queue.front());
				queue.pop_front();
				changed.notify_all();
			}
			try {
				if (item.snapshot) {
					auto copy = builder->snapshot();
					item.snapshot->set_value({std::move(copy), records, {}});
				} else if (item.read) {
					if (item.index >= records.size()) {
						item.read->set_value({{}, 0, "staged replay scene is not yet encoded"});
						continue;
					}
					if (!read_snapshot || item.index > snapshot_through) {
						read_snapshot = builder->snapshot();
						snapshot_through = records.size() - 1;
					}
					std::lock_guard lock(read_mutex);
					if (read_queue.size() >= 4)
						item.read->set_value({{}, 0, "staged replay read queue is full"});
					else {
						read_queue.push_back({read_snapshot, records[item.index], item.read});
						read_changed.notify_one();
					}
				} else {
					if (item.index != records.size()) throw std::runtime_error("invalid staged replay frame sequence");
					if (item.index % 120 == 0) {
						encoder = machine->make_shared_scene_encoder(*builder);
						retained.clear();
					}
					retained.push_back(item.scene);
					size_t record = 0;
					auto error = machine->encode_shared_scene(*item.scene, *encoder, record);
					if (error.empty() && record > UINT32_MAX) error = "scene record limit exceeded";
					if (!error.empty()) throw std::runtime_error(error);
					records.push_back(uint32_t(record));
				}
			} catch (const std::exception &exception) {
				const std::string error = exception.what();
				if (item.read) item.read->set_value({{}, 0, error});
				else if (item.snapshot) item.snapshot->set_value({{}, {}, error});
				else {
					std::lock_guard lock(mutex);
					fail_locked(error);
				}
			}
		}
	}

	void read_loop()
	{
		{
			std::unique_lock lock(read_mutex);
			read_changed.wait(lock, [this] { return reader_ready || reader_stopping; });
			if (reader_stopping) return;
		}
		for (;;) {
			read_job item;
			{
				std::unique_lock lock(read_mutex);
				read_changed.wait(lock, [this] { return reader_stopping || !read_queue.empty(); });
				if (reader_stopping) {
					auto abandoned = std::move(read_queue);
					lock.unlock();
					for (auto &pending : abandoned)
						pending.response->set_value({{}, 0, "staged replay reader has stopped"});
					return;
				}
				item = std::move(read_queue.front());
				read_queue.pop_front();
			}
			read_result result;
			replay_blocks::reading_staged_scene = true;
			try {
				auto decoder = reader_machine->make_shared_scene_decoder(item.snapshot->data());
				result.error = reader_machine->decode_shared_scene(*decoder, item.record, result.scene, result.bytes);
			} catch (const std::exception &exception) {
				result.error = exception.what();
			}
			replay_blocks::reading_staged_scene = false;
			replay_blocks::release_staged_blocks(item.snapshot->data());
			item.response->set_value(std::move(result));
		}
	}

	static constexpr size_t queue_limit = 256;
	game::id title;
	std::unique_ptr<model1> machine, reader_machine;
	std::filesystem::path directory;
	std::shared_ptr<replay_stage_io::client> stage_client;
	std::unique_ptr<replay_blocks::builder> builder;
	std::shared_ptr<model1::shared_scene_encoder> encoder;
	std::vector<uint32_t> records;
	std::mutex mutex, read_mutex;
	std::condition_variable changed, read_changed;
	std::deque<work> queue;
	std::deque<read_job> read_queue;
	std::thread writer, reader;
	std::shared_ptr<replay_blocks::builder> read_snapshot;
	size_t snapshot_through = 0, next_index = 0;
	bool stopping = false, sealed = false, reader_stopping = false, reader_ready = false;
	std::string failure;
};

class worker_reaper {
public:
	worker_reaper() : thread([this] { run(); }) {}
	~worker_reaper()
	{
		{
			std::lock_guard lock(mutex);
			closing = true;
			changed.notify_one();
		}
		thread.join();
	}
	bool reserve()
	{
		std::lock_guard lock(mutex);
		if (active >= 4) return false;
		++active;
		return true;
	}
	void release_slot()
	{
		std::lock_guard lock(mutex);
		--active;
	}
	void retire(worker *value)
	{
		value->request_stop();
		std::lock_guard lock(mutex);
		if (tail) tail->next_retired = value;
		else head = value;
		tail = value;
		changed.notify_one();
	}
private:
	void run()
	{
		for (;;) {
			worker *value;
			{
				std::unique_lock lock(mutex);
				changed.wait(lock, [this] { return closing || head; });
				if (!head) return;
				value = head;
				head = head->next_retired;
				if (!head) tail = nullptr;
			}
			delete value;
			release_slot();
		}
	}
	std::mutex mutex;
	std::condition_variable changed;
	worker *head = nullptr, *tail = nullptr;
	size_t active = 0;
	bool closing = false;
	std::thread thread;
};

inline worker_reaper &reaper()
{
	static worker_reaper instance;
	return instance;
}

inline std::shared_ptr<worker> make_worker(model1 &live, const std::filesystem::path &directory)
{
	replay_stage_io::reaper();
	auto &cleanup = reaper();
	if (!cleanup.reserve()) throw std::runtime_error("too many replay storage workers are still active");
	worker *value;
	try {
		value = new worker(live, directory);
	} catch (...) {
		cleanup.release_slot();
		throw;
	}
	return std::shared_ptr<worker>(value, [&cleanup](worker *item) { cleanup.retire(item); });
}

class scene_source final : public race_replay::scene_source {
	struct entry {
		size_t frame, bytes;
		std::shared_ptr<const model1::render_scene> scene;
	};
	struct pending_read {
		size_t frame;
		std::future<read_result> result;
	};
public:
	scene_source(std::shared_ptr<const race_replay::race_recording> recording, std::shared_ptr<worker> worker)
		: recording(std::move(recording)), storage(std::move(worker)) {}

	std::string get(size_t frame, std::shared_ptr<const model1::render_scene> &scene) const override
	{
		auto data = recording.lock();
		if (!data || frame >= data->frames.size()) return "invalid staged scene position";
		collect();
		if (!read_error.empty()) return read_error;
		if (uncached) {
			if (uncached->frame == frame) {
				scene = std::move(uncached->scene);
				uncached.reset();
				return {};
			}
			uncached.reset();
		}
		if (data->frames[frame].scene) {
			scene = data->frames[frame].scene;
			return {};
		}
		for (auto it = cache.begin(); it != cache.end(); ++it) {
			if (it->frame != frame) continue;
			scene = it->scene;
			cache.splice(cache.begin(), cache, it);
			return {};
		}
		scene.reset();
		if (!pending) {
			try {
				std::string failure;
				auto future = storage->request_read(frame, failure);
				if (!failure.empty()) return failure;
				if (future) pending.emplace(pending_read{frame, std::move(*future)});
			} catch (const std::bad_alloc &) {
				return "could not allocate staged replay read request";
			}
		}
		return {};
	}

	std::string error() const override
	{
		collect();
		return read_error.empty() ? storage->error() : read_error;
	}

	void prefetch(size_t frame, int direction) const override
	{
		collect();
		if (!read_error.empty() || pending) return;
		auto data = recording.lock();
		if (!data) { read_error = "staged replay recording is unavailable"; return; }
		for (size_t step = 0; step < 12 && frame < data->frames.size(); ++step) {
			const bool cached = std::any_of(cache.begin(), cache.end(),
				[frame](const entry &item) { return item.frame == frame; });
			if (!data->frames[frame].scene && !cached && (!uncached || uncached->frame != frame)) {
				try {
					std::string failure;
					auto future = storage->request_read(frame, failure, true);
					if (!failure.empty()) read_error = std::move(failure);
					else if (future) pending.emplace(pending_read{frame, std::move(*future)});
				} catch (const std::bad_alloc &) {
					read_error = "could not allocate staged replay prefetch request";
				}
				return;
			}
			if (direction < 0) {
				if (!frame) break;
				--frame;
			} else ++frame;
		}
	}

	std::string save(const race_replay::race_recording &data, const std::filesystem::path &directory,
		std::filesystem::path &saved)
	{
		std::lock_guard lock(save_mutex);
		try {
			auto snapshot = storage->snapshot();
			if (!snapshot.error.empty()) return snapshot.error;
			if (!data.metadata || snapshot.records.size() != data.frames.size() + 1)
				return "staged replay is incomplete";
			race_replay_file::recording_data result;
			result.game = "vr";
			result.metadata = *data.metadata;
			result.cheats_used = data.cheats_used;
			result.sound_checkpoints = data.sound_checkpoints;
			result.initial_scene_record = snapshot.records[0];
			result.frames.reserve(data.frames.size());
			for (size_t i = 0; i < data.frames.size(); ++i) {
				if (storage->cancelled()) return "replay storage was cancelled";
				const auto &source = data.frames[i];
				race_replay_file::frame_data frame;
				frame.number = source.number;
				frame.ram_hash = source.ram_hash;
				frame.analog_input = source.analog_input;
				frame.scene_record = snapshot.records[i + 1];
				frame.sound_commands = source.sound_commands;
				frame.music_volume = source.music_volume;
				frame.effects_volume = source.effects_volume;
				result.frames.push_back(std::move(frame));
			}
			if (auto error = snapshot.builder->set_output_directory(directory); !error.empty()) return error;
			std::vector<uint8_t> unused;
			if (auto error = race_replay_file::detail::encode_manifest(*snapshot.builder, result, unused);
				!error.empty()) return error;
			return snapshot.builder->publish(directory, data.metadata->started_unix_seconds, saved);
		} catch (const std::exception &exception) {
			return exception.what();
		}
	}

private:
	void collect() const
	{
		if (!pending || pending->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
		const size_t frame = pending->frame;
		try {
			auto result = pending->result.get();
			pending.reset();
			if (!result.error.empty()) { read_error = std::move(result.error); return; }
			if (!result.scene) { read_error = "staged replay scene is unavailable"; return; }
			if (result.bytes > max_bytes) {
				uncached.emplace(entry{frame, result.bytes, std::move(result.scene)});
				return;
			}
			while (!cache.empty() && cache_bytes + result.bytes > max_bytes) {
				cache_bytes -= cache.back().bytes;
				cache.pop_back();
			}
			cache.push_front({frame, result.bytes, std::move(result.scene)});
			cache_bytes += result.bytes;
		} catch (const std::exception &exception) {
			pending.reset();
			read_error = std::string("could not load staged replay scene: ") + exception.what();
		}
	}
	static constexpr size_t max_bytes = 32 * 1024 * 1024;
	std::weak_ptr<const race_replay::race_recording> recording;
	std::shared_ptr<worker> storage;
	mutable std::list<entry> cache;
	mutable size_t cache_bytes = 0;
	mutable std::optional<pending_read> pending;
	mutable std::optional<entry> uncached;
	mutable std::string read_error;
	std::mutex save_mutex;
};

}
