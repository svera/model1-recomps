#pragma once

#include "race_replay.h"
#include "replay_block_codec.h"
#include "replay_fields.h"
#include "replay_file_store.h"
#include "replay_pages.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <mutex>
#include <thread>

namespace race_replay_file {

constexpr uint32_t VERSION = 4;
constexpr size_t MAX_FRAMES = 120000;
constexpr size_t MAX_MANIFEST_BYTES = 48 * 1024 * 1024;
constexpr size_t MAX_SOUND_BYTES = race_replay::race_recording::MAX_BYTES;
constexpr uint8_t MAX_COURSE = 2, MAX_DIFFICULTY = 3, MAX_LAPS = 20;

struct frame_data {
	uint64_t number = 0, ram_hash = 0;
	std::array<int16_t, 8> analog_input{};
	uint32_t scene_record = 0;
	std::vector<race_replay::sound_command> sound_commands;
	float music_volume = 1, effects_volume = 1;
};

struct recording_data {
	std::string game;
	race_replay::race_metadata metadata{};
	uint32_t cheats_used = 0;
	uint32_t initial_scene_record = 0;
	std::vector<frame_data> frames;
	std::vector<race_replay::sound_checkpoint> sound_checkpoints;
	replay_blocks::archive blocks;
};

namespace detail {

inline bool valid_metadata(const race_replay::race_metadata &metadata)
{
	return metadata.started_unix_seconds > 0 && metadata.total_ticks && metadata.best_lap_ticks &&
		metadata.best_lap_ticks <= metadata.total_ticks && metadata.course <= MAX_COURSE &&
		metadata.difficulty <= MAX_DIFFICULTY && metadata.laps && metadata.laps <= MAX_LAPS;
}

struct block_location {
	size_t offset = 0;
	replay_blocks::detail::block_header header;
};

struct archive_index {
	std::vector<block_location> blocks;
	uint32_t root_record_count = 0, root_record_index = UINT32_MAX;
};

inline std::string index_archive(std::span<const uint8_t> bytes, archive_index &output)
{
	if (bytes.size() < 24 || bytes.size() > replay_blocks::MAX_FILE_BYTES)
		return "invalid replay archive size";
	constexpr uint8_t magic[] = {'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
	if (!std::equal(std::begin(magic), std::end(magic), bytes.begin()))
		return "invalid replay archive signature";
	size_t offset = 8;
	uint32_t version, block_count, record_count;
	if (!replay_blocks::detail::get32(bytes, offset, version) ||
		!replay_blocks::detail::get32(bytes, offset, block_count) ||
		!replay_blocks::detail::get32(bytes, offset, record_count))
		return "truncated replay archive header";
	if (version != 1 && version != replay_blocks::VERSION && version != replay_blocks::GROUPED_VERSION)
		return "unsupported replay archive version";
	if (block_count > replay_blocks::MAX_BLOCKS || record_count > replay_blocks::MAX_RECORDS)
		return "replay archive count limit exceeded";
	size_t checksum_offset = bytes.size() - 4;
	uint32_t checksum;
	if (!replay_blocks::detail::get32(bytes, checksum_offset, checksum) ||
		crc32(0, bytes.data(), bytes.size() - 4) != checksum)
		return "replay archive checksum differs";
	const auto payload = bytes.first(bytes.size() - 4);
	try {
		std::vector<replay_blocks::detail::group_header> groups;
		if (version == replay_blocks::GROUPED_VERSION)
			if (auto error = replay_blocks::detail::read_groups(payload, offset, block_count, groups); !error.empty())
				return error;
		if (block_count > (payload.size() - offset) / 12) return "truncated replay blocks";
		archive_index result;
		result.blocks.reserve(block_count);
		size_t total = 0, group_pos = 0;
		uint32_t current_group = UINT32_MAX;
		for (uint32_t i = 0; i < block_count; ++i) {
			block_location block;
			if (auto error = replay_blocks::detail::read_block_header(payload, offset, version, block.header);
				!error.empty()) return error;
			if (block.header.grouped) {
				if (block.header.group >= groups.size() ||
					(block.header.checksum != UINT32_MAX && block.header.checksum >= i))
					return "invalid grouped replay reference";
				if (block.header.group != current_group) {
					if ((current_group == UINT32_MAX && block.header.group != 0) ||
						(current_group != UINT32_MAX &&
							(block.header.group != current_group + 1 || group_pos != groups[current_group].raw)))
						return "invalid replay group order";
					current_group = block.header.group;
					group_pos = 0;
				}
				if (block.header.raw > groups[current_group].raw - group_pos)
					return "truncated grouped replay page";
				group_pos += block.header.raw;
			}
			if (!block.header.grouped) {
				if (block.header.raw > replay_blocks::MAX_TOTAL_BYTES - total) return "invalid replay block length";
				total += block.header.raw;
			}
			block.offset = offset;
			offset += block.header.stored;
			result.blocks.push_back(block);
		}
		if (!groups.empty() &&
			(current_group != groups.size() - 1 || group_pos != groups[current_group].raw))
			return "incomplete replay groups";
		if (record_count > (payload.size() - offset) / 4) return "truncated replay records";
		size_t references = 0;
		for (uint32_t i = 0; i < record_count; ++i) {
			uint32_t count;
			if (!replay_blocks::detail::get32(payload, offset, count) ||
				count > replay_blocks::MAX_REFERENCES - references ||
				count > (payload.size() - offset) / 4)
				return "invalid replay record length";
			if (i + 1 == record_count) result.root_record_count = count;
			for (uint32_t j = 0; j < count; ++j) {
				uint32_t index;
				if (!replay_blocks::detail::get32(payload, offset, index) ||
					index >= result.blocks.size())
					return "invalid replay block reference";
				if (i + 1 == record_count && j == 0) result.root_record_index = index;
			}
			references += count;
		}
		if (offset != payload.size()) return "unexpected data in replay archive";
		output = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay archive index";
	}
}

inline std::string decode_indexed_block(std::span<const uint8_t> bytes,
	const block_location &block, std::vector<uint8_t> &output)
{
	if (block.offset > bytes.size() || block.header.stored > bytes.size() - block.offset)
		return "invalid replay block location";
	try {
		std::vector<uint8_t> result;
		if (auto error = replay_blocks::detail::decode_block(bytes.subspan(block.offset, block.header.stored),
			block.header, result); !error.empty()) return error;
		output = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay block";
	}
}

inline std::string sound_state_record(replay_blocks::builder &builder, std::span<const uint8_t> state,
	uint32_t &index)
{
	if (state.empty() || state.size() > m1audio::MAX_STATE_BYTES) return "invalid replay sound state size";
	std::vector<uint32_t> parts;
	for (size_t offset = 0; offset < state.size(); offset += replay_blocks::MAX_BLOCK_BYTES) {
		uint32_t part;
		if (auto error = builder.add_block(state.subspan(offset,
			std::min(replay_blocks::MAX_BLOCK_BYTES, state.size() - offset)), part); !error.empty()) return error;
		parts.push_back(part);
	}
	index = uint32_t(builder.data().records.size());
	return builder.add_record(parts);
}

inline std::string read_sound_state(const replay_blocks::archive &archive, uint32_t index, std::vector<uint8_t> &state)
{
	if (index >= archive.records.size() - 1) return "invalid replay sound state reference";
	const auto &parts = archive.records[index];
	if (parts.empty() || parts.size() > m1audio::MAX_STATE_BYTES / replay_blocks::MAX_BLOCK_BYTES)
		return "invalid replay sound state parts";
	std::vector<uint8_t> bytes;
	for (uint32_t part : parts) {
		if (part >= archive.blocks.size()) return "invalid replay sound state block";
		const auto &block = archive.blocks[part];
		if (block.size() > m1audio::MAX_STATE_BYTES - bytes.size()) return "replay sound state limit exceeded";
		bytes.insert(bytes.end(), block.begin(), block.end());
	}
	state = std::move(bytes);
	return {};
}

template<typename Archive, typename Frame> inline bool sound_commands(Archive &ar, Frame &frame,
	bool sound, size_t &sound_bytes)
{
	if constexpr (!Archive::reading)
		if (frame.sound_commands.size() > model1::FRAME_LINES) return false;
	uint32_t count = uint32_t(frame.sound_commands.size());
	ar(frame.music_volume, frame.effects_volume, count);
	if (!ar.valid || count > model1::FRAME_LINES || (!sound && count) ||
		count > (MAX_SOUND_BYTES - sound_bytes) / sizeof(race_replay::sound_command) ||
		!std::isfinite(frame.music_volume) || frame.music_volume < 0 || frame.music_volume > 1 ||
		!std::isfinite(frame.effects_volume) || frame.effects_volume < 0 || frame.effects_volume > 1)
		return false;
	sound_bytes += count * sizeof(race_replay::sound_command);
	if constexpr (Archive::reading) frame.sound_commands.resize(count);
	uint16_t previous = 0;
	for (auto &command : frame.sound_commands) {
		ar(command.scanline, command.value);
		if (!ar.valid || command.scanline >= model1::FRAME_LINES || command.scanline < previous) return false;
		previous = command.scanline;
	}
	return true;
}

inline std::string encode_manifest(replay_blocks::builder &builder, const recording_data &data,
	std::vector<uint8_t> &file)
{
	if (data.game.empty() || data.game.size() > 64 || !valid_metadata(data.metadata))
		return "invalid replay recording metadata";
	if (data.initial_scene_record >= builder.data().records.size() || data.frames.empty() ||
		data.frames.size() > MAX_FRAMES)
		return "invalid replay scene or frame count";
	try {
		std::vector<uint8_t> manifest;
		replay_fields::writer writer(manifest);
		const uint32_t version = VERSION;
		auto game = std::vector<uint8_t>(data.game.begin(), data.game.end());
		const int64_t started = data.metadata.started_unix_seconds;
		const uint32_t best = data.metadata.best_lap_ticks, total = data.metadata.total_ticks;
		const uint8_t course = data.metadata.course, difficulty = data.metadata.difficulty, laps = data.metadata.laps;
		const uint32_t view_count = 1;
		writer(version, game, started, best, total, course, difficulty, laps,
			data.cheats_used, view_count);
		const uint32_t frame_count = uint32_t(data.frames.size());
		writer(data.initial_scene_record, frame_count);
		size_t audio_bytes = 0;
		const uint32_t sound_count = uint32_t(data.sound_checkpoints.size());
		if (sound_count && sound_count != (frame_count + race_replay::race_recording::SOUND_CHECKPOINT_INTERVAL - 1) /
			race_replay::race_recording::SOUND_CHECKPOINT_INTERVAL) return "invalid replay sound checkpoint count";
		writer(sound_count);
		for (size_t i = 0; i < data.sound_checkpoints.size(); ++i) {
			if (builder.cancelled()) return "replay storage was cancelled";
			const auto &point = data.sound_checkpoints[i];
			if (point.position != i * race_replay::race_recording::SOUND_CHECKPOINT_INTERVAL ||
				point.state.size() > MAX_SOUND_BYTES - audio_bytes) return "invalid replay sound checkpoint";
			uint32_t record;
			if (auto error = sound_state_record(builder, point.state, record); !error.empty()) return error;
			const uint32_t position = uint32_t(point.position);
			writer(position, record);
			audio_bytes += point.state.size();
		}
		uint64_t previous_frame = 0;
		for (size_t i = 0; i < data.frames.size() && writer.valid; ++i) {
			if (builder.cancelled()) return "replay storage was cancelled";
			const auto &frame = data.frames[i];
			if ((i && frame.number <= previous_frame) ||
				frame.scene_record >= builder.data().records.size() ||
				frame.scene_record == data.initial_scene_record)
				return "invalid replay frame data";
			previous_frame = frame.number;
			writer(frame.number, frame.ram_hash, frame.analog_input, frame.scene_record);
			if (!sound_commands(writer, frame, sound_count != 0, audio_bytes)) return "invalid replay sound commands";
		}
		if (!writer.valid || manifest.size() > MAX_MANIFEST_BYTES) return "replay manifest limit exceeded";
		std::vector<uint32_t> parts;
		for (size_t offset = 0; offset < manifest.size(); offset += replay_blocks::MAX_BLOCK_BYTES) {
			if (builder.cancelled()) return "replay storage was cancelled";
			const size_t count_bytes = std::min(replay_blocks::MAX_BLOCK_BYTES, manifest.size() - offset);
			uint32_t index;
			if (auto error = builder.add_block(std::span(manifest.data() + offset, count_bytes), index); !error.empty())
				return error;
			parts.push_back(index);
		}
		if (parts.empty()) return "empty replay manifest";
		std::vector<uint8_t> root{'M', '1', 'R', 'A', 'C', 'E', 0, 0};
		replay_blocks::detail::put32(root, VERSION);
		replay_blocks::detail::put32(root, uint32_t(parts.size()));
		for (uint32_t index : parts) replay_blocks::detail::put32(root, index);
		uint32_t root_index;
		if (auto error = builder.add_block(root, root_index); !error.empty()) return error;
		if (auto error = builder.add_record(std::span(&root_index, 1)); !error.empty()) return error;
		return builder.finish(file);
	} catch (const std::bad_alloc &) {
		return "could not allocate replay manifest";
	}
}

inline std::string decode_manifest(std::span<const uint8_t> file, recording_data &output,
	bool lazy_groups = false)
{
	replay_blocks::archive archive;
	if (auto error = replay_blocks::decode(file, archive, lazy_groups); !error.empty()) return error;
	if (archive.records.empty() || archive.records.back().size() != 1 ||
		archive.records.back()[0] >= archive.blocks.size()) return "invalid replay root record";
	const uint32_t root_index = archive.records.back()[0];
	const auto &root = archive.blocks[root_index];
	constexpr uint8_t magic[] = {'M', '1', 'R', 'A', 'C', 'E', 0, 0};
	if (root.size() < 16 || root.size() > replay_blocks::MAX_BLOCK_BYTES ||
		!std::equal(std::begin(magic), std::end(magic), root.begin())) return "invalid replay root";
	size_t offset = 8;
	uint32_t version, parts;
	if (!replay_blocks::detail::get32(root, offset, version) ||
		!replay_blocks::detail::get32(root, offset, parts)) return "truncated replay root";
	if (version != VERSION) return "unsupported replay file version";
	if (!parts || parts > MAX_MANIFEST_BYTES / replay_blocks::MAX_BLOCK_BYTES + 1 ||
		parts != (root.size() - offset) / 4 || (root.size() - offset) % 4)
		return "invalid replay manifest table";
	try {
		std::vector<uint8_t> manifest;
		std::vector<uint32_t> indices;
		indices.reserve(parts);
		for (uint32_t i = 0; i < parts; ++i) {
			uint32_t index;
			if (!replay_blocks::detail::get32(root, offset, index) || index >= archive.blocks.size())
				return "invalid replay manifest reference";
			const auto &chunk = archive.blocks[index];
			if (chunk.empty() || chunk.size() > replay_blocks::MAX_BLOCK_BYTES ||
				chunk.size() > MAX_MANIFEST_BYTES - manifest.size()) return "invalid replay manifest chunk";
			manifest.insert(manifest.end(), chunk.begin(), chunk.end());
			indices.push_back(index);
		}
		if (manifest.empty()) return "empty replay manifest";
		replay_fields::reader reader(manifest);
		recording_data result;
		uint32_t version, view_count;
		std::vector<uint8_t> game;
		uint8_t course, difficulty, laps;
		int64_t started;
		uint32_t best, total;
		reader(version, game, started, best, total, course, difficulty, laps,
			result.cheats_used, view_count);
		if (!reader.valid) return "truncated replay manifest";
		if (version != VERSION) return "unsupported replay manifest version";
		if (game.empty() || game.size() > 64 || started <= 0 || !total || !best || best > total ||
			course > MAX_COURSE || difficulty > MAX_DIFFICULTY || !laps || laps > MAX_LAPS)
			return "invalid replay recording metadata";
		if (view_count != 1) return "unsupported replay view count";
		result.game.assign(game.begin(), game.end());
		result.metadata = {started, best, total, course, difficulty, laps};
		size_t audio_bytes = 0;
		uint32_t frame_count = 0;
		reader(result.initial_scene_record, frame_count);
		if (!reader.valid || result.initial_scene_record >= archive.records.size() - 1 ||
			!frame_count || frame_count > MAX_FRAMES)
			return "invalid replay scene or frame count";
		uint32_t sound_count = 0;
		reader(sound_count);
		if (!reader.valid || (sound_count && sound_count !=
			(frame_count + race_replay::race_recording::SOUND_CHECKPOINT_INTERVAL - 1) /
				race_replay::race_recording::SOUND_CHECKPOINT_INTERVAL))
			return "invalid replay sound checkpoint count";
		for (uint32_t i = 0; i < sound_count; ++i) {
			uint32_t position, record;
			reader(position, record);
			if (!reader.valid || position != i * race_replay::race_recording::SOUND_CHECKPOINT_INTERVAL)
				return "invalid replay sound checkpoint position";
			race_replay::sound_checkpoint point{position, {}};
			if (auto error = read_sound_state(archive, record, point.state); !error.empty()) return error;
			if (point.state.size() > MAX_SOUND_BYTES - audio_bytes) return "replay sound checkpoint limit exceeded";
			audio_bytes += point.state.size();
			result.sound_checkpoints.push_back(std::move(point));
		}
		result.frames.reserve(frame_count);
		uint64_t previous_frame = 0;
		for (uint32_t i = 0; i < frame_count; ++i) {
			frame_data frame;
			reader(frame.number, frame.ram_hash, frame.analog_input, frame.scene_record);
			if (!reader.valid || (i && frame.number <= previous_frame) ||
				frame.scene_record >= archive.records.size() - 1 ||
				frame.scene_record == result.initial_scene_record)
				return "invalid replay frame reference";
			previous_frame = frame.number;
			if (!sound_commands(reader, frame, sound_count != 0, audio_bytes)) return "invalid replay sound commands";
			result.frames.push_back(std::move(frame));
		}
		if (!reader.finished()) return "unexpected replay manifest data";
		for (uint32_t index : indices)
			if (std::find(archive.records.back().begin(), archive.records.back().end(), index) !=
				archive.records.back().end()) return "invalid replay manifest reference";
		result.blocks = std::move(archive);
		output = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay recording";
	}
}

struct file_metadata {
	std::string game;
	race_replay::race_metadata race{};
	uint32_t cheats_used = 0;
};

inline std::string read_metadata(std::span<const uint8_t> file, file_metadata &output)
{
	archive_index indexed;
	if (auto error = index_archive(file, indexed); !error.empty()) return error;
	if (indexed.root_record_count != 1 || indexed.root_record_index >= indexed.blocks.size())
		return "invalid replay root record";
	std::vector<uint8_t> root;
	if (auto error = decode_indexed_block(file, indexed.blocks[indexed.root_record_index], root);
		!error.empty()) return error;
	constexpr uint8_t magic[] = {'M', '1', 'R', 'A', 'C', 'E', 0, 0};
	if (root.size() < 16 || root.size() > replay_blocks::MAX_BLOCK_BYTES ||
		!std::equal(std::begin(magic), std::end(magic), root.begin()))
		return "invalid replay root";
	size_t offset = 8;
	uint32_t version, parts;
	if (!replay_blocks::detail::get32(root, offset, version) ||
		!replay_blocks::detail::get32(root, offset, parts))
		return "truncated replay root";
	if (version != VERSION) return "unsupported replay file version";
	if (!parts || parts > MAX_MANIFEST_BYTES / replay_blocks::MAX_BLOCK_BYTES + 1 ||
		parts != (root.size() - offset) / 4 || (root.size() - offset) % 4)
		return "invalid replay manifest table";
	uint32_t first_part = UINT32_MAX;
	for (uint32_t i = 0; i < parts; ++i) {
		uint32_t index;
		if (!replay_blocks::detail::get32(root, offset, index) || index >= indexed.blocks.size())
			return "invalid replay manifest reference";
		if (!i) first_part = index;
	}
	std::vector<uint8_t> manifest;
	if (auto error = decode_indexed_block(file, indexed.blocks[first_part], manifest); !error.empty())
		return error;
	replay_fields::reader reader(manifest);
	uint32_t manifest_version, view_count;
	std::vector<uint8_t> game;
	int64_t started;
	uint32_t best, total, cheats;
	uint8_t course, difficulty, laps;
	reader(manifest_version, game, started, best, total, course, difficulty, laps, cheats, view_count);
	if (!reader.valid) return "truncated replay manifest metadata";
	if (manifest_version != VERSION) return "unsupported replay manifest version";
	if (game.empty() || game.size() > 64 || started <= 0 || !total || !best || best > total ||
		course > MAX_COURSE || difficulty > MAX_DIFFICULTY || !laps || laps > MAX_LAPS)
		return "invalid replay recording metadata";
	if (view_count != 1) return "unsupported replay view count";
	try {
		file_metadata result;
		result.game.assign(game.begin(), game.end());
		result.race = {started, best, total, course, difficulty, laps};
		result.cheats_used = cheats;
		output = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay metadata";
	}
}

}

inline std::unique_ptr<model1> make_presentation_machine(const model1 &machine)
{
	std::unique_ptr<model1> presentation;
	if (std::getenv("M1_BENCH_SHARE_ROMS")) {
		presentation = std::make_unique<model1>(machine.share_replay_regions());
	} else {
		auto regions = machine.copy_regions();
		regions.replay_presentation = true;
		presentation = std::make_unique<model1>(std::move(regions));
	}
	presentation->set_render_scale(machine.render_scale());
	presentation->set_aspect(machine.aspect());
	presentation->set_smooth(machine.smooth());
	presentation->sync_replay_render_settings(machine);
	presentation->set_drawing(false);
	return presentation;
}

inline std::string encode_presentation(model1 &machine, const race_replay::race_recording &recording,
	std::vector<uint8_t> &file)
{
	if (machine.title().name != "vr") return "disk replay format is only available for Virtua Racing";
	if (!recording.initial_scene || recording.frames.empty() ||
		recording.frames.size() > MAX_FRAMES || !recording.checkpoints.empty() || recording.restore)
		return "replay recording is incomplete or uses unsupported simulation state";
	if (!recording.metadata || !detail::valid_metadata(*recording.metadata))
		return "invalid replay race metadata";
	try {
		replay_blocks::builder builder;
		builder.enable_grouped_pages();
		auto scenes = machine.make_shared_scene_encoder(builder);
		recording_data data;
		data.game = std::string(machine.title().name);
		data.metadata = *recording.metadata;
		data.cheats_used = recording.cheats_used;
		data.sound_checkpoints = recording.sound_checkpoints;
		size_t scene_record;
		if (auto error = machine.encode_shared_scene(*recording.initial_scene, *scenes,
			scene_record); !error.empty()) return error;
		if (scene_record > UINT32_MAX) return "replay scene record limit exceeded";
		data.initial_scene_record = uint32_t(scene_record);
		data.frames.reserve(recording.frames.size());
		for (const auto &frame : recording.frames) {
			if (!frame.scene || frame.simulation) return "replay frame scene is unavailable";
			frame_data saved;
			saved.number = frame.number;
			saved.ram_hash = frame.ram_hash;
			saved.analog_input = frame.analog_input;
			saved.sound_commands = frame.sound_commands;
			saved.music_volume = frame.music_volume;
			saved.effects_volume = frame.effects_volume;
			if (auto error = machine.encode_shared_scene(*frame.scene, *scenes, scene_record);
				!error.empty()) return error;
			if (scene_record > UINT32_MAX) return "replay scene record limit exceeded";
			saved.scene_record = uint32_t(scene_record);
			data.frames.push_back(std::move(saved));
		}
		return detail::encode_manifest(builder, data, file);
	} catch (const std::bad_alloc &) {
		return "could not allocate replay recording";
	}
}

inline std::string encode(model1 &machine, const race_replay::race_recording &recording,
	std::vector<uint8_t> &file)
{
	try {
		auto presentation = make_presentation_machine(machine);
		return encode_presentation(*presentation, recording, file);
	} catch (const std::bad_alloc &) {
		return "could not allocate replay presentation machine";
	}
}

// Decoding mutates the presentation machine; discard it on any error.
inline std::string decode(model1 &machine, std::span<const uint8_t> file,
	std::shared_ptr<race_replay::race_recording> &recording)
{
	if (machine.title().name != "vr") return "disk replay format is only available for Virtua Racing";
	try {
		recording_data data;
		if (auto error = detail::decode_manifest(file, data); !error.empty()) return error;
		if (data.game != machine.title().name) return "replay game differs";
		auto restored = std::make_shared<race_replay::race_recording>();
		auto scenes = machine.make_shared_scene_decoder(data.blocks);
		restored->metadata = data.metadata;
		restored->cheats_used = data.cheats_used;
		restored->sound_checkpoints = std::move(data.sound_checkpoints);
		size_t allocated = 0;
		if (auto error = machine.decode_shared_scene(*scenes, data.initial_scene_record,
			restored->initial_scene, allocated); !error.empty()) return error;
		if (allocated > race_replay::race_recording::MAX_SCENE_BYTES) return "replay scene recording memory limit reached";
		restored->scene_bytes = allocated;
		auto current_scene = restored->initial_scene;
		restored->frames.reserve(data.frames.size());
		for (const auto &frame : data.frames) {
			race_replay::replay_frame replay_frame;
			replay_frame.number = frame.number;
			replay_frame.ram_hash = frame.ram_hash;
			replay_frame.analog_input = frame.analog_input;
			replay_frame.sound_commands = frame.sound_commands;
			replay_frame.music_volume = frame.music_volume;
			replay_frame.effects_volume = frame.effects_volume;
			if (auto error = machine.decode_shared_scene(*scenes, frame.scene_record, current_scene, allocated);
				!error.empty()) return error;
			if (allocated > race_replay::race_recording::MAX_SCENE_BYTES - restored->scene_bytes)
				return "replay scene recording memory limit reached";
			replay_frame.scene = current_scene;
			restored->scene_bytes += allocated;
			restored->frames.push_back(std::move(replay_frame));
		}
		recording = std::move(restored);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay recording";
	}
}

namespace detail {

class progressive_scene_order {
public:
	void request(size_t frame) { pending = frame; }
	void prefetch(size_t frame) { if (!pending) pending = frame; }
	void cancel() { pending.reset(); }

	template <typename Ready> std::optional<size_t> next(size_t count, Ready ready)
	{
		if (pending) {
			const size_t frame = *pending;
			pending.reset();
			if (frame < count && !ready(frame)) return frame;
		}
		while (cursor < count && ready(cursor)) ++cursor;
		if (cursor == count) return std::nullopt;
		return cursor++;
	}

private:
	size_t cursor = 0;
	std::optional<size_t> pending;
};

}

class progressive_scenes final : public race_replay::scene_source {
public:
	progressive_scenes(std::unique_ptr<model1> machine, replay_blocks::archive archive,
		std::vector<uint32_t> records)
		: machine(std::move(machine)), archive(std::move(archive)), records(std::move(records)),
		  scenes(this->records.size()) {}

	~progressive_scenes() override
	{
		cancelled.store(true, std::memory_order_relaxed);
		if (worker.joinable()) worker.join();
	}

	void start() { worker = std::thread([this] { run(); }); }

	std::string initialize(uint32_t initial_record, std::shared_ptr<const model1::render_scene> &initial)
	{
		decoder = machine->make_shared_scene_decoder(archive);
		size_t allocated = 0;
		try {
			auto error = machine->decode_shared_scene(*decoder, initial_record, initial, allocated);
			replay_blocks::release_staged_blocks(archive);
			if (!error.empty()) return error;
		} catch (const std::runtime_error &error) {
			return error.what();
		}
		const size_t retained = archive.grouped_pages ? archive.grouped_pages->retained_bytes() : 0;
		if (retained > race_replay::race_recording::MAX_SCENE_BYTES ||
			allocated > race_replay::race_recording::MAX_SCENE_BYTES - retained)
			return "replay scene recording memory limit reached";
		scene_bytes = allocated + retained;
		return {};
	}

	std::string get(size_t frame, std::shared_ptr<const model1::render_scene> &scene) const override
	{
		std::lock_guard lock(mutex);
		if (!failure.empty()) return failure;
		if (frame >= scenes.size()) return "invalid replay scene position";
		scene = scenes[frame];
		if (scene) order.cancel();
		else order.request(frame);
		return {};
	}

	void prefetch(size_t frame, int) const override
	{
		std::lock_guard lock(mutex);
		if (failure.empty() && frame < scenes.size() && !scenes[frame])
			order.prefetch(frame);
	}

	std::string error() const override
	{
		std::lock_guard lock(mutex);
		return failure;
	}

private:
	void run()
	{
		try {
			while (!cancelled.load(std::memory_order_relaxed)) {
				std::optional<size_t> next;
				{
					std::lock_guard lock(mutex);
					next = order.next(scenes.size(), [&](size_t i) { return bool(scenes[i]); });
				}
				if (!next) break;
				const size_t i = *next;
				std::shared_ptr<const model1::render_scene> scene;
				size_t allocated = 0;
				auto error = machine->decode_shared_scene(*decoder, records[i], scene, allocated);
				replay_blocks::release_staged_blocks(archive);
				if (error.empty() && allocated > race_replay::race_recording::MAX_SCENE_BYTES - scene_bytes)
					error = "replay scene recording memory limit reached";
				if (!error.empty()) {
					std::lock_guard lock(mutex);
					failure = std::move(error);
					break;
				}
				scene_bytes += allocated;
				std::lock_guard lock(mutex);
				scenes[i] = std::move(scene);
			}
		} catch (const std::exception &error) {
			std::lock_guard lock(mutex);
			failure = std::string("could not load replay scenes: ") + error.what();
		}
		decoder.reset();
		archive = {};
		machine.reset();
		records.clear();
	}

	std::unique_ptr<model1> machine;
	replay_blocks::archive archive;
	std::vector<uint32_t> records;
	std::shared_ptr<model1::shared_scene_decoder> decoder;
	std::vector<std::shared_ptr<const model1::render_scene>> scenes;
	size_t scene_bytes = 0;
	mutable std::mutex mutex;
	mutable detail::progressive_scene_order order;
	std::string failure;
	std::atomic<bool> cancelled{false};
	std::thread worker;
};

inline std::string decode_progressive(std::unique_ptr<model1> machine, std::span<const uint8_t> file,
	std::shared_ptr<race_replay::race_recording> &recording)
{
	if (machine->title().name != "vr") return "disk replay format is only available for Virtua Racing";
	try {
		recording_data data;
		if (auto error = detail::decode_manifest(file, data, true); !error.empty()) return error;
		if (data.game != machine->title().name) return "replay game differs";
		auto restored = std::make_shared<race_replay::race_recording>();
		restored->metadata = data.metadata;
		restored->cheats_used = data.cheats_used;
		restored->sound_checkpoints = std::move(data.sound_checkpoints);
		restored->frames.reserve(data.frames.size());
		std::vector<uint32_t> records;
		records.reserve(data.frames.size());
		for (auto &frame : data.frames) {
			race_replay::replay_frame saved;
			saved.number = frame.number;
			saved.ram_hash = frame.ram_hash;
			saved.analog_input = frame.analog_input;
			saved.sound_commands = std::move(frame.sound_commands);
			saved.music_volume = frame.music_volume;
			saved.effects_volume = frame.effects_volume;
			restored->frames.push_back(std::move(saved));
			records.push_back(frame.scene_record);
		}
		// The decoder keeps a reference to its archive, so establish the final owner first.
		auto source = std::make_shared<progressive_scenes>(std::move(machine), std::move(data.blocks),
			std::move(records));
		if (auto error = source->initialize(data.initial_scene_record, restored->initial_scene); !error.empty())
			return error;
		source->start();
		restored->loading_scenes = std::move(source);
		recording = std::move(restored);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay recording";
	}
}

inline std::string save_file(model1 &machine, const race_replay::race_recording &recording,
	const std::filesystem::path &directory, std::filesystem::path &saved_path)
{
	if (!recording.metadata) return "replay race metadata is unavailable";
	if (recording.staged_save) return recording.staged_save(recording, directory, saved_path);
	std::vector<uint8_t> bytes;
	if (auto error = encode(machine, recording, bytes); !error.empty()) return error;
	return replay_file_store::save(directory, recording.metadata->started_unix_seconds, bytes, saved_path);
}

class background_save {
public:
	std::string saved(const std::shared_ptr<const race_replay::race_recording> &recording, bool &result) const
	{
		result = false;
		if (!recording) return {};
		for (const auto &[owner, path] : saved_recordings) {
			if (owner.lock() != recording) continue;
			std::error_code error;
			result = std::filesystem::exists(path, error);
			if (error) return "could not check saved replay " + path.string() + ": " + error.message();
			break;
		}
		return {};
	}

	bool saving() const { return job.valid(); }

	std::string start(model1 &machine, std::shared_ptr<const race_replay::race_recording> recording,
		std::filesystem::path directory)
	{
		if (job.valid()) return "a replay save is already in progress";
		if (!recording || !recording->metadata) return "replay race metadata is unavailable";
		bool already_saved = false;
		if (auto error = saved(recording, already_saved); !error.empty()) return error;
		if (already_saved) return "this replay has already been saved";
		try {
			auto cancellation = recording->cancel_staged_save;
			std::weak_ptr<const race_replay::race_recording> pending = recording;
			std::unique_ptr<model1> presentation;
			if (!recording->staged_save) {
				presentation = make_presentation_machine(machine);
				presentation->set_gpu3d(nullptr);
			}
			job = std::async(std::launch::async,
				[presentation = std::move(presentation), recording = std::move(recording),
				 directory = std::move(directory)]() {
					std::filesystem::path saved;
					try {
						if (recording->staged_save) {
							if (auto error = recording->staged_save(*recording, directory, saved); !error.empty())
								return save_result{"Could not save replay: " + error, std::move(saved)};
							return save_result{"Replay saved: " + saved.filename().string(), std::move(saved)};
						}
						std::vector<uint8_t> bytes;
						if (auto error = encode_presentation(*presentation, *recording, bytes); !error.empty())
							return save_result{"Could not save replay: " + error, {}};
						if (auto error = replay_file_store::save(directory, recording->metadata->started_unix_seconds,
							bytes, saved); !error.empty())
							return save_result{"Could not save replay: " + error, std::move(saved)};
						return save_result{"Replay saved: " + saved.filename().string(), std::move(saved)};
					} catch (const std::exception &error) {
						return save_result{std::string("Could not save replay: ") + error.what(), std::move(saved)};
					}
				});
			pending_recording = std::move(pending);
			cancel = std::move(cancellation);
			return {};
		} catch (const std::exception &error) {
			return std::string("could not start replay save: ") + error.what();
		}
	}

	bool poll(std::string &message)
	{
		if (!job.valid() || job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
		auto result = job.get();
		message = std::move(result.message);
		remember_path(std::move(result.path));
		cancel = {};
		return true;
	}

	void finish()
	{
		if (job.valid()) {
			if (cancel && job.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
				fprintf(stderr, "Replay save interrupted; publication status is unknown and a temporary file may remain.\n");
				cancel();
			}
			auto result = job.get();
			remember_path(std::move(result.path));
			cancel = {};
			fprintf(stderr, "%s\n", result.message.c_str());
		}
	}
	~background_save() { finish(); }

private:
	struct save_result {
		std::string message;
		std::filesystem::path path;
	};
	void remember_path(std::filesystem::path path)
	{
		if (!path.empty()) {
			const auto recording = pending_recording.lock();
			std::erase_if(saved_recordings, [&](const auto &entry) {
				const auto owner = entry.first.lock();
				return !owner || owner == recording;
			});
			if (recording) saved_recordings.emplace_back(recording, std::move(path));
		}
		pending_recording.reset();
	}
	std::future<save_result> job;
	std::function<void()> cancel;
	std::weak_ptr<const race_replay::race_recording> pending_recording;
	std::vector<std::pair<std::weak_ptr<const race_replay::race_recording>, std::filesystem::path>> saved_recordings;
};

inline std::string load_file(model1 &machine, const std::filesystem::path &path,
	std::shared_ptr<race_replay::race_recording> &recording)
{
	std::vector<uint8_t> bytes;
	if (auto error = replay_file_store::load(path, bytes); !error.empty()) return error;
	try {
		auto presentation = make_presentation_machine(machine);
		return decode(*presentation, bytes, recording);
	} catch (const std::bad_alloc &) {
		return "could not allocate replay presentation machine";
	}
}

class background_load {
public:
	struct result {
		std::shared_ptr<race_replay::race_recording> recording;
		std::string error;
	};

	std::string start(model1 &machine, std::filesystem::path path)
	{
		if (job.valid()) return "a replay load is already in progress";
		try {
			auto presentation = make_presentation_machine(machine);
			presentation->set_gpu3d(nullptr);
			job = std::async(std::launch::async,
				[presentation = std::move(presentation), path = std::move(path)]() mutable {
					result loaded;
					try {
						std::vector<uint8_t> bytes;
						loaded.error = replay_file_store::load(path, bytes);
						if (loaded.error.empty())
							loaded.error = decode_progressive(std::move(presentation), bytes, loaded.recording);
					} catch (const std::exception &error) {
						loaded.error = error.what();
					}
					return loaded;
				});
			return {};
		} catch (const std::exception &error) {
			return std::string("could not start replay load: ") + error.what();
		}
	}

	bool poll(result &loaded)
	{
		if (!job.valid() || job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
		loaded = job.get();
		return true;
	}

private:
	std::future<result> job;
};

struct catalog_entry {
	std::filesystem::path path;
	detail::file_metadata metadata;
};

inline std::string read_metadata_file(const std::filesystem::path &path, detail::file_metadata &metadata)
{
	std::vector<uint8_t> bytes;
	if (auto error = replay_file_store::load(path, bytes); !error.empty()) return error;
	return detail::read_metadata(bytes, metadata);
}

inline std::string list_files(const std::filesystem::path &directory,
	std::vector<catalog_entry> &files, std::vector<std::string> &errors)
{
	std::error_code ec;
	if (!std::filesystem::exists(directory, ec)) {
		if (ec) return "could not inspect replay directory " + directory.string() + ": " + ec.message();
		files.clear();
		errors.clear();
		return {};
	}
	if (!std::filesystem::is_directory(directory, ec) || ec)
		return "replay path is not a directory: " + directory.string() + (ec ? ": " + ec.message() : "");
	try {
		std::vector<catalog_entry> found;
		std::vector<std::string> failures;
		std::filesystem::directory_iterator it(directory, ec), end;
		if (ec) return "could not list replay directory " + directory.string() + ": " + ec.message();
		while (it != end) {
			const auto path = it->path();
			std::error_code status_error;
			if (it->is_regular_file(status_error) && path.extension() == ".m1r") {
				detail::file_metadata metadata;
				if (auto error = read_metadata_file(path, metadata); !error.empty())
					failures.push_back(path.filename().string() + ": " + error);
				else if (metadata.game != "vr")
					failures.push_back(path.filename().string() + ": replay game differs");
				else
					found.push_back({path, std::move(metadata)});
			} else if (status_error) {
				failures.push_back(path.filename().string() + ": " + status_error.message());
			}
			it.increment(ec);
			if (ec) return "could not continue listing replay directory " +
				directory.string() + ": " + ec.message();
		}
		std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) {
			if (a.metadata.race.started_unix_seconds != b.metadata.race.started_unix_seconds)
				return a.metadata.race.started_unix_seconds > b.metadata.race.started_unix_seconds;
			return a.path.filename() > b.path.filename();
		});
		files = std::move(found);
		errors = std::move(failures);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay catalog";
	}
}

}
