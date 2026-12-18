#pragma once

#include "../src/host/staged_race_replay.h"

inline std::string start_desktop_shutdown_fixture(model1 &live, race_replay_file::background_save &save,
	const std::filesystem::path &directory, const std::filesystem::path &marker)
{
	auto regions = live.copy_regions();
	regions.replay_presentation = true;
	model1 presentation(std::move(regions));
	presentation.set_drawing(false);
	std::shared_ptr<const model1::render_scene> scene;
	size_t allocated = 0;
	if (auto error = presentation.capture_render_scene(scene, allocated); !error.empty()) return error;
	auto recording = std::make_shared<race_replay::race_recording>();
	recording->metadata = race_replay::race_metadata{1700000000, 29, 91, 2, 1, 3};
	recording->initial_scene = scene;
	recording->frames.emplace_back().scene = scene;
	auto storage = staged_race_replay::make_worker(presentation, directory / "staging");
	auto source = std::make_shared<staged_race_replay::scene_source>(recording, storage);
	recording->loading_scenes = source;
	recording->staged_save = [source](const auto &data, const auto &dir, auto &saved) {
		return source->save(data, dir, saved);
	};
	recording->cancel_staged_save = [storage] { storage->request_stop(); };
	if (auto error = storage->add(scene, 0); !error.empty()) return error;
	if (auto error = storage->add(scene, 1); !error.empty()) return error;
	storage->seal();
	if (auto error = save.start(live, recording, directory / "replays"); !error.empty()) return error;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
	while (std::chrono::steady_clock::now() < deadline) {
		if (std::filesystem::exists(marker)) return {};
		std::string result;
		if (save.poll(result)) return "save finished before its I/O stall: " + result;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return "timed out waiting for the replay I/O stall";
}
