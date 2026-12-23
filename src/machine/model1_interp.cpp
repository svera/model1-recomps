// Smooth motion above 1x. VF's game logic runs at 30 Hz: it builds a new display list every
// second frame, so the picture moves 30 times a second whatever the screen can show. In smooth
// mode each new list is kept (with the sky's scroll), and the picture is drawn for any moment
// between the last two: every object's matrix (its place, turn and the camera's) is blended
// with the same object's in the list before, and the sky's scroll likewise. The game itself runs
// untouched; the picture is one game frame (two video frames) behind it.
#include "model1.h"
#include "../host/replay_fields.h"
#include "../host/replay_pages.h"
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/matrix.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <type_traits>
#include <zlib.h>

namespace {

// An object in a list: its polygons' address, and which time that address comes in the list.
uint64_t object_key(uint32_t poly_adr, uint32_t nth) { return uint64_t(poly_adr) << 20 | nth; }

// How far a part is from the eye, for how far it may move between two lists: its distance, not its
// z. (SWA's ships and cells beside the camera, seen at the sides of a wide screen, have a small z
// and are as far as their x: an X-wing passing 300 units to the side at z 66, moving 5% of its
// distance, was 120% of its z, taken for a jump and held a list, then leapt, each list.)
float eye_distance(const float *pa, const float *pb)
{
	return std::max({ std::hypot(pa[9], pa[10], pa[11]), std::hypot(pb[9], pb[10], pb[11]), 1.0f });
}

// (records) A camera as the game keeps it: 12 floats, the rotation's columns, then the move.
glm::mat4 camera_matrix(const float *m)
{
	glm::mat4 r(1);
	for (int c = 0; c < 3; c++) r[c] = glm::vec4(m[c * 3], m[c * 3 + 1], m[c * 3 + 2], 0);
	r[3] = glm::vec4(m[9], m[10], m[11], 1);
	return r;
}

// A camera that turns over 25 degrees or jumps over max_jump units in a game frame
// (video_traits::camera_cut_distance: 8 by default, a car's move being about 3)
bool camera_cut(const glm::mat4 &from, const glm::mat4 &to, float max_jump)
{
	const glm::mat3 turn = glm::mat3(to) * glm::transpose(glm::mat3(from));
	const float angle = std::acos(std::clamp((turn[0][0] + turn[1][1] + turn[2][2] - 1) / 2, -1.0f, 1.0f));
	const float jump = glm::length(glm::vec3(glm::affineInverse(to)[3]) - glm::vec3(glm::affineInverse(from)[3]));
	return angle > glm::radians(25.0f) || jump > max_jump;
}

// a turn as a rotation vector (the shorter way round) and back
glm::vec3 turn_vector(glm::quat q)
{
	if (q.w < 0) q = -q;
	const glm::vec3 v(q.x, q.y, q.z);
	const float s = glm::length(v);
	return s < 1e-7f ? 2.0f * v : v * (2 * std::atan2(s, q.w) / s);
}

glm::quat turn_quat(const glm::vec3 &v)
{
	const float a = glm::length(v);
	return a < 1e-7f ? glm::quat(1, 0.5f * v.x, 0.5f * v.y, 0.5f * v.z) : glm::angleAxis(a, v / a);
}

// Private, same-process packets, not an on-disk save-state format.
struct scene_writer {
	static constexpr bool reading = false;
	bool valid = true;
	std::vector<uint8_t> bytes;
	std::vector<std::pair<size_t, const char *>> sections;
	void section(const char *name) { sections.emplace_back(bytes.size(), name); }
	template <typename T> void value(const T &v)
	{
		static_assert(std::is_trivially_copyable_v<T>);
		const auto *p = reinterpret_cast<const uint8_t *>(&v);
		bytes.insert(bytes.end(), p, p + sizeof v);
	}
	template <typename T> void value(const std::vector<T> &v)
	{
		value(v.size());
		if constexpr (std::is_trivially_copyable_v<T> &&
			!std::is_same_v<T, game::render_object> && !std::is_same_v<T, game::record_visibility>) {
			if (v.empty()) return;
			const auto *p = reinterpret_cast<const uint8_t *>(v.data());
			bytes.insert(bytes.end(), p, p + v.size() * sizeof(T));
		} else for (const auto &item : v) value(item);
	}
	template <typename T> void value(const std::optional<T> &v)
	{
		value(v.has_value());
		if (v) value(*v);
	}
	void value(const game::render_object &v)
	{
		(*this)(v.texture, v.polygon, v.size, v.owner, v.transform, v.fade, v.bounds, v.key, v.light);
	}
	void value(const game::record_visibility &v) { (*this)(v.owner, v.position, v.culled); }
	template <typename K, typename V> void value(const std::map<K, V> &v)
	{
		value(v.size());
		for (const auto &[key, item] : v) { value(key); value(item); }
	}
	template <typename... T> void operator()(const T &...v) { (value(v), ...); }
	template <typename T, typename F> void sequence(const std::vector<T> &v, F visit)
	{
		value(v.size());
		for (const auto &item : v) visit(*this, item);
	}
};

struct scene_reader {
	static constexpr bool reading = true;
	bool valid = true;
	const std::vector<uint8_t> &bytes;
	size_t offset = 0;
	bool finished() const { return valid && offset == bytes.size(); }
	void section(const char *) {}
	template <typename T> void value(T &v)
	{
		static_assert(std::is_trivially_copyable_v<T>);
		if (!valid || sizeof v > bytes.size() - offset) { valid = false; return; }
		std::memcpy(&v, bytes.data() + offset, sizeof v);
		offset += sizeof v;
	}
	size_t count()
	{
		size_t n = 0;
		value(n);
		if (n > bytes.size() - offset) valid = false;
		return valid ? n : 0;
	}
	template <typename T> void value(std::vector<T> &v)
	{
		const size_t n = count();
		if constexpr (std::is_trivially_copyable_v<T> &&
			!std::is_same_v<T, game::render_object> && !std::is_same_v<T, game::record_visibility>) {
			if (n > (bytes.size() - offset) / sizeof(T)) { valid = false; return; }
			v.resize(n);
			if (n) std::memcpy(v.data(), bytes.data() + offset, n * sizeof(T));
			offset += n * sizeof(T);
		} else {
			v.resize(n);
			for (auto &item : v) { if (!valid) break; value(item); }
		}
	}
	template <typename T> void value(std::optional<T> &v)
	{
		bool present = false;
		value(present);
		if (!present) v.reset();
		else {
			T item{};
			value(item);
			if (valid) v = std::move(item);
		}
	}
	void value(game::render_object &v)
	{
		(*this)(v.texture, v.polygon, v.size, v.owner, v.transform, v.fade, v.bounds, v.key, v.light);
	}
	void value(game::record_visibility &v) { (*this)(v.owner, v.position, v.culled); }
	template <typename K, typename V> void value(std::map<K, V> &v)
	{
		const size_t n = count();
		v.clear();
		for (size_t i = 0; i < n && valid; ++i) {
			K key{};
			value(key);
			value(v[key]);
		}
	}
	template <typename... T> void operator()(T &...v) { (value(v), ...); }
	template <typename T, typename F> void sequence(std::vector<T> &v, F visit)
	{
		v.resize(count());
		for (auto &item : v) { if (!valid) break; visit(*this, item); }
	}
};

template <typename Archive, typename Frame> void scene_logic(Archive &ar, Frame &f)
{
	ar.section("logic-list");
	ar(f.list);
	ar.section("logic-slots");
	ar(f.hash, f.frame, f.hscr, f.vscr);
	ar.sequence(f.slots, [](auto &a, auto &s) {
		a.section("logic-geometry");
		a(s.polys, s.extra, s.objects);
	});
	const size_t slot_count = f.slots.size();
	ar.section("logic-slots");
	ar.sequence(f.slots, [](auto &a, auto &s) {
		a(s.mat, s.visibility, s.retained, s.light,
			s.has_light, s.above_hud, s.screen_space, s.rear_view_pivot,
			s.replay_camera_target, s.owner, s.camera_follow);
	});
	if (f.slots.size() != slot_count) ar.valid = false;
	ar.section("logic-motion");
	ar(f.zooms, f.visibility, f.objects, f.above_hud, f.move, f.carried, f.still,
		f.camera, f.has_camera, f.turn, f.turn_rate, f.turn_age, f.turn_hold,
		f.turn_step, f.follows);
	ar.section("logic-replay-cameras");
	ar(f.replay_camera_inputs);
	if (f.replay_camera_inputs.empty()) ar(f.replay_camera_rigs);
	else if constexpr (Archive::reading) f.replay_camera_rigs.clear();
}

using scene_page = std::array<uint8_t, 4096>;
using scene_pages = std::vector<std::shared_ptr<const scene_page>>;
using scene_page_pool = std::unordered_multimap<uLong, std::weak_ptr<const scene_page>>;
struct scene_chunk {
	size_t raw_size;
	std::vector<uint8_t> bytes;
	std::shared_ptr<const scene_chunk> base;
	mutable uint32_t index = UINT32_MAX;
	std::shared_ptr<replay_blocks::grouped_page_loader> grouped_pages;
	uint32_t grouped_index = UINT32_MAX;
};
using scene_chunks = std::unordered_multimap<uLong, std::weak_ptr<const scene_chunk>>;
using scene_records = std::unordered_multimap<uLong, std::weak_ptr<const scene_chunk>>;
constexpr size_t SCENE_CHUNK_BYTES = 16 * 1024;

class scene_chunk_table {
	struct entry {
		std::shared_ptr<const scene_chunk> chunk;
		uint32_t references = 0;
	};
	struct block {
		std::array<entry, 256> entries;
		uint32_t used = 0;
	};
	struct node {
		std::array<std::unique_ptr<block>, 1024> blocks;
		uint32_t used = 0;
	};
	std::array<std::unique_ptr<node>, 1024> nodes;
	uint32_t next = 0;
	mutable std::mutex mutex;

	entry *find(uint32_t index) const
	{
		const size_t a = index >> 18, b = (index >> 8) & 1023, c = index & 255;
		if (a >= nodes.size() || !nodes[a] || !nodes[a]->blocks[b]) return nullptr;
		return &nodes[a]->blocks[b]->entries[c];
	}

public:
	std::string add(const std::shared_ptr<const scene_chunk> &chunk, uint32_t &index, size_t &allocated)
	{
		std::lock_guard lock(mutex);
		if (chunk->index != UINT32_MAX) {
			auto *existing = find(chunk->index);
			if (!existing || existing->chunk != chunk || existing->references == UINT32_MAX)
				return "replay scene chunk reference is invalid";
			++existing->references;
			index = chunk->index;
			return {};
		}
		if (next >= (1u << 28)) return "replay scene chunk index limit reached";
		const size_t a = next >> 18, b = (next >> 8) & 1023, c = next & 255;
		if (!nodes[a]) {
			auto fresh = std::make_unique<node>();
			fresh->blocks[b] = std::make_unique<block>();
			fresh->used = 1;
			nodes[a] = std::move(fresh);
			allocated += sizeof(node) + sizeof(block) + 4 * sizeof(void *);
		} else if (!nodes[a]->blocks[b]) {
			nodes[a]->blocks[b] = std::make_unique<block>();
			++nodes[a]->used;
			allocated += sizeof(block) + 2 * sizeof(void *);
		}
		auto &bucket = *nodes[a]->blocks[b];
		auto &slot = bucket.entries[c];
		slot.chunk = chunk;
		slot.references = 1;
		++bucket.used;
		index = next++;
		chunk->index = index;
		return {};
	}

	const scene_chunk *get(uint32_t index) const
	{
		std::lock_guard lock(mutex);
		const auto *slot = find(index);
		// The calling packet retains this reference until decompression finishes.
		return slot ? slot->chunk.get() : nullptr;
	}

	void release(uint32_t index)
	{
		std::lock_guard lock(mutex);
		const size_t a = index >> 18, b = (index >> 8) & 1023;
		auto *slot = find(index);
		if (!slot || !slot->chunk || !slot->references) {
			fprintf(stderr, "replay scene chunk reference release is invalid\n");
			std::abort();
		}
		if (--slot->references) return;
		slot->chunk->index = UINT32_MAX;
		slot->chunk.reset();
		auto &group = *nodes[a];
		if (!--group.blocks[b]->used) {
			group.blocks[b].reset();
			if (!--group.used) nodes[a].reset();
		}
	}
};

struct scene_anchor {
	std::shared_ptr<const scene_chunk> chunk;
	std::vector<uint8_t> bytes;
	unsigned updates = 0;
};
using scene_anchors = std::vector<std::vector<scene_anchor>>;

struct scene_packet {
	size_t raw_size = 0;
	bool portable = false;
	std::shared_ptr<scene_chunk_table> table;
	std::vector<uint32_t> chunks;
	scene_packet() = default;
	scene_packet(const scene_packet &) = delete;
	scene_packet &operator=(const scene_packet &) = delete;
	~scene_packet() { if (table) for (uint32_t index : chunks) table->release(index); }
};

struct cached_scene {
	std::weak_ptr<const scene_packet> packet;
	std::vector<uint8_t> bytes;
};

struct ram_page {
	std::shared_ptr<const scene_chunk> base, delta;
};

struct ram_packet {
	size_t raw_size = 0;
	std::vector<std::shared_ptr<const ram_page>> pages;
};

struct cached_ram {
	std::weak_ptr<const ram_packet> packet;
	std::vector<uint8_t> bytes;
};

struct ram_capture_cache : cached_ram {
	struct anchor {
		std::shared_ptr<const scene_chunk> chunk;
		unsigned updates = 0;
	};
	std::vector<uint8_t> anchor_bytes;
	std::vector<anchor> anchors;
};

struct scene_storage {
	// Destroyed after the storage's caches and pools, including on worker threads.
	std::shared_ptr<const bool> lifetime = std::make_shared<const bool>(true);
	std::shared_ptr<scene_chunk_table> table = std::make_shared<scene_chunk_table>();
	scene_chunks chunks;
	scene_records records;
	scene_anchors anchors;
	scene_page_pool pages;
	std::array<cached_scene, 3> logic;
	std::array<ram_capture_cache, 2> ram;
	size_t cache_bytes = 0, logic_records = 0;
};

bool compress_bytes(const uint8_t *data, size_t bytes, std::vector<uint8_t> &compressed)
{
	uLongf size = compressBound(bytes);
	compressed.resize(size);
	if (compress2(compressed.data(), &size, data, bytes, Z_BEST_SPEED) != Z_OK) return false;
	compressed.resize(size);
	return true;
}

std::shared_ptr<const scene_chunk> intern_chunk(size_t bytes, const std::vector<uint8_t> &compressed,
	scene_chunks &pool, size_t &allocated)
{
	const size_t size = compressed.size();
	const uLong hash = crc32(0, compressed.data(), size);
	const auto [begin, end] = pool.equal_range(hash);
	for (auto it = begin; it != end; ++it)
		if (auto chunk = it->second.lock(); chunk && chunk->raw_size == bytes && chunk->bytes == compressed) return chunk;
	auto chunk = std::make_shared<scene_chunk>(scene_chunk{bytes, {compressed.begin(), compressed.end()}});
	pool.emplace(hash, chunk);
	allocated += chunk->bytes.capacity() + sizeof(scene_chunk) + sizeof(scene_chunks::value_type) + 6 * sizeof(void *);
	return chunk;
}

std::shared_ptr<const scene_chunk> compress_chunk(const uint8_t *data, size_t bytes,
	scene_chunks &pool, size_t &allocated)
{
	std::vector<uint8_t> compressed;
	if (!compress_bytes(data, bytes, compressed)) return {};
	return intern_chunk(bytes, compressed, pool, allocated);
}

bool decompress_chunk(const scene_chunk &chunk, uint8_t *data, size_t bytes)
{
	if (chunk.raw_size != bytes) return false;
	auto read = [&](uint8_t *destination) {
		if (chunk.grouped_pages)
			return chunk.grouped_pages->read(chunk.grouped_index, std::span(destination, bytes)).empty();
		uLongf size = bytes;
		uLong source = chunk.bytes.size();
		return uncompress2(destination, &size, chunk.bytes.data(), &source) == Z_OK &&
			size == bytes && source == chunk.bytes.size();
	};
	if (!chunk.base) return read(data);
	if (chunk.base->base || !decompress_chunk(*chunk.base, data, bytes)) return false;
	std::array<uint8_t, SCENE_CHUNK_BYTES> delta;
	if (bytes > delta.size() || !read(delta.data())) return false;
	for (size_t i = 0; i < bytes; ++i) data[i] ^= delta[i];
	return true;
}

std::shared_ptr<const scene_chunk> capture_record(const uint8_t *data, size_t bytes,
	scene_chunks &pool, scene_records &records, scene_anchor *anchor, size_t &allocated)
{
	const uLong hash = crc32(0, data, bytes);
	const auto [begin, end] = records.equal_range(hash);
	std::array<uint8_t, SCENE_CHUNK_BYTES> decoded;
	for (auto it = begin; it != end; ++it)
		if (auto chunk = it->second.lock(); chunk && chunk->raw_size == bytes) {
			if (!decompress_chunk(*chunk, decoded.data(), bytes)) return {};
			if (!std::memcmp(data, decoded.data(), bytes)) return chunk;
		}
	std::vector<uint8_t> full, delta;
	if (!compress_bytes(data, bytes, full)) return {};
	if (anchor && anchor->chunk && anchor->bytes.size() == bytes && anchor->updates < 32) {
		for (size_t i = 0; i < bytes; ++i) decoded[i] = data[i] ^ anchor->bytes[i];
		if (!compress_bytes(decoded.data(), bytes, delta)) return {};
	}
	std::shared_ptr<const scene_chunk> chunk;
	if (!delta.empty() && delta.size() < full.size()) {
		chunk = std::make_shared<scene_chunk>(scene_chunk{bytes, {delta.begin(), delta.end()}, anchor->chunk});
		allocated += chunk->bytes.capacity() + sizeof(scene_chunk) + 2 * sizeof(void *);
		++anchor->updates;
	} else {
		// Anchors are always full chunks, so restoring a delta requires at most two decompressions.
		chunk = intern_chunk(bytes, full, pool, allocated);
		if (anchor) {
			anchor->chunk = chunk;
			anchor->bytes.assign(data, data + bytes);
			anchor->updates = 0;
		}
	}
	records.emplace(hash, chunk);
	allocated += sizeof(scene_records::value_type) + 4 * sizeof(void *);
	return chunk;
}

std::string compress_packet(const scene_writer &writer, scene_packet &packet, scene_chunks &pool,
	scene_records &records, const std::shared_ptr<scene_chunk_table> &table, scene_anchors *anchors, size_t &allocated,
	std::map<std::string, size_t> *sections, const char *category)
{
	packet.raw_size = writer.bytes.size();
	packet.table = table;
	if (anchors && anchors->size() < writer.sections.size()) anchors->resize(writer.sections.size());
	for (size_t section = 0; section < writer.sections.size(); ++section) {
		const size_t end = section + 1 < writer.sections.size() ? writer.sections[section + 1].first : writer.bytes.size();
		const auto name = std::string_view(writer.sections[section].second);
		const bool record = name == "list-geometry" || name == "logic-geometry" ||
			name == "list-replay-cameras" || name == "logic-replay-cameras";
		for (size_t offset = writer.sections[section].first; offset < end; offset += SCENE_CHUNK_BYTES) {
			const size_t before = allocated;
			const size_t count = std::min(SCENE_CHUNK_BYTES, end - offset);
			scene_anchor *anchor = nullptr;
			if (record && anchors) {
				auto &entries = (*anchors)[section];
				const size_t index = (offset - writer.sections[section].first) / SCENE_CHUNK_BYTES;
				if (entries.size() <= index) entries.resize(index + 1);
				anchor = &entries[index];
			}
			auto chunk = record ? capture_record(writer.bytes.data() + offset, count, pool, records, anchor, allocated)
				: compress_chunk(writer.bytes.data() + offset, count, pool, allocated);
			if (!chunk) return "replay scene compression failed";
			if (packet.chunks.size() == packet.chunks.capacity()) {
				const size_t capacity = packet.chunks.capacity(), max = packet.chunks.max_size();
				if (capacity == max) return "replay scene chunk reference limit reached";
				packet.chunks.reserve(capacity ? (capacity > max / 2 ? max : capacity * 2) : 1);
			}
			uint32_t index;
			if (auto error = table->add(chunk, index, allocated); !error.empty()) return error;
			packet.chunks.push_back(index);
			if (sections) (*sections)[std::string(category) + writer.sections[section].second] += allocated - before;
		}
	}
	allocated += packet.chunks.capacity() * sizeof(decltype(packet.chunks)::value_type);
	if (sections) (*sections)[std::string(category) + "references"] +=
		packet.chunks.capacity() * sizeof(decltype(packet.chunks)::value_type);
	return {};
}

std::shared_ptr<const ram_packet> capture_ram(const std::vector<uint8_t> &bytes,
	ram_capture_cache &cache, scene_chunks &pool, size_t &allocated)
{
	auto previous = cache.packet.lock();
	if (previous && cache.bytes == bytes) return previous;
	auto packet = std::make_shared<ram_packet>();
	packet->raw_size = bytes.size();
	constexpr size_t page_bytes = sizeof(scene_page);
	constexpr unsigned max_anchor_updates = 32;
	packet->pages.resize((bytes.size() + page_bytes - 1) / page_bytes);
	allocated += sizeof(ram_packet) + 2 * sizeof(void *) +
		packet->pages.capacity() * sizeof(decltype(packet->pages)::value_type);
	if (cache.anchor_bytes.size() != bytes.size() || cache.anchors.size() != packet->pages.size()) {
		cache.anchor_bytes.resize(bytes.size());
		cache.anchors.assign(packet->pages.size(), {});
	}
	for (size_t i = 0; i < packet->pages.size(); ++i) {
		const size_t offset = i * page_bytes, size = std::min(page_bytes, bytes.size() - offset);
		if (previous && cache.bytes.size() == bytes.size() &&
			!std::memcmp(bytes.data() + offset, cache.bytes.data() + offset, size))
			packet->pages[i] = previous->pages[i];
		else {
			std::vector<uint8_t> full, delta;
			if (!compress_bytes(bytes.data() + offset, size, full)) return {};
			auto &anchor = cache.anchors[i];
			if (anchor.chunk && anchor.updates < max_anchor_updates) {
				scene_page xor_bytes;
				for (size_t j = 0; j < size; ++j)
					xor_bytes[j] = bytes[offset + j] ^ cache.anchor_bytes[offset + j];
				if (!compress_bytes(xor_bytes.data(), size, delta)) return {};
			}
			auto page = std::make_shared<ram_page>();
			allocated += sizeof(ram_page) + 2 * sizeof(void *);
			if (!delta.empty() && delta.size() < full.size()) {
				page->base = anchor.chunk;
				page->delta = intern_chunk(size, delta, pool, allocated);
				++anchor.updates;
			} else {
				page->base = intern_chunk(size, full, pool, allocated);
				anchor.chunk = page->base;
				anchor.updates = 0;
				std::memcpy(cache.anchor_bytes.data() + offset, bytes.data() + offset, size);
			}
			packet->pages[i] = std::move(page);
		}
	}
	cache.packet = packet;
	cache.bytes = bytes;
	return packet;
}

std::string decompress_ram(const ram_packet &packet, std::vector<uint8_t> &bytes, const cached_ram &cache)
{
	constexpr size_t page_bytes = sizeof(scene_page);
	if (packet.pages.size() != (bytes.size() + page_bytes - 1) / page_bytes)
		return "replay scene RAM packet is incomplete";
	const auto previous = cache.packet.lock();
	for (size_t i = 0; i < packet.pages.size(); ++i) {
		const size_t offset = i * page_bytes, count = std::min(page_bytes, bytes.size() - offset);
		const auto &page = packet.pages[i];
		if (!page || !page->base || page->base->raw_size != count)
			return "replay scene RAM decompression failed";
		if (previous && previous->raw_size == packet.raw_size && i < previous->pages.size() &&
			previous->pages[i] == page && cache.bytes.size() == bytes.size()) {
			std::memcpy(bytes.data() + offset, cache.bytes.data() + offset, count);
			continue;
		}
		uLongf size = count;
		if (uncompress(bytes.data() + offset, &size, page->base->bytes.data(), page->base->bytes.size()) != Z_OK ||
			size != count) return "replay scene RAM decompression failed";
		if (page->delta) {
			scene_page delta;
			size = count;
			if (page->delta->raw_size != count ||
				uncompress(delta.data(), &size, page->delta->bytes.data(), page->delta->bytes.size()) != Z_OK ||
				size != count) return "replay scene RAM decompression failed";
			for (size_t j = 0; j < count; ++j) bytes[offset + j] ^= delta[j];
		}
	}
	return {};
}

std::string decompress_packet(const scene_packet &packet, std::vector<uint8_t> &bytes)
{
	bytes.resize(packet.raw_size);
	size_t offset = 0;
	for (uint32_t index : packet.chunks) {
		const auto *chunk = packet.table ? packet.table->get(index) : nullptr;
		if (!chunk) return "replay scene chunk reference is invalid";
		const size_t size = chunk->raw_size;
		if (!size || size > SCENE_CHUNK_BYTES || size > bytes.size() - offset)
			return "replay scene decompression failed";
		if (!decompress_chunk(*chunk, bytes.data() + offset, size))
			return "replay scene decompression failed";
		offset += size;
	}
	return offset == bytes.size() ? std::string{} : "replay scene packet is incomplete";
}

std::shared_ptr<const scene_pages> capture_pages(const void *source, size_t bytes,
	const std::shared_ptr<const scene_pages> &previous, scene_page_pool &pool, size_t &allocated)
{
	const auto *data = static_cast<const uint8_t *>(source);
	std::shared_ptr<scene_pages> result;
	for (size_t i = 0; i < bytes / sizeof(scene_page); ++i) {
		const auto *page = data + i * sizeof(scene_page);
		if (previous && !std::memcmp((*previous)[i]->data(), page, sizeof(scene_page))) continue;
		if (!result) {
			result = previous ? std::make_shared<scene_pages>(*previous)
				: std::make_shared<scene_pages>(bytes / sizeof(scene_page));
			allocated += sizeof(scene_pages) + result->capacity() * sizeof(scene_pages::value_type);
		}
		const uLong hash = crc32(0, page, sizeof(scene_page));
		const auto [begin, end] = pool.equal_range(hash);
		std::shared_ptr<const scene_page> match;
		for (auto it = begin; it != end; ++it)
			if (auto candidate = it->second.lock(); candidate &&
				!std::memcmp(candidate->data(), page, sizeof(scene_page))) {
				match = std::move(candidate);
				break;
			}
		if (!match) {
			auto copy = std::make_shared<scene_page>();
			std::memcpy(copy->data(), page, sizeof(scene_page));
			match = std::move(copy);
			pool.emplace(hash, match);
			allocated += sizeof(scene_page) + sizeof(scene_page_pool::value_type) + 6 * sizeof(void *);
		}
		(*result)[i] = std::move(match);
	}
	return result ? result : previous;
}

void restore_pages(void *target, const scene_pages &pages)
{
	auto *data = static_cast<uint8_t *>(target);
	for (const auto &page : pages) {
		std::memcpy(data, page->data(), sizeof(scene_page));
		data += sizeof(scene_page);
	}
}

} // namespace

struct model1::render_scene {
	// Keep storage alive until the scene's other shared data has been released.
	std::shared_ptr<scene_storage> storage;
	game::id title;
	scene_packet presentation;
	std::array<std::shared_ptr<const scene_packet>, 3> logic;
	std::array<std::shared_ptr<const ram_packet>, 2> ram;
	size_t logic_records = 0;
	std::shared_ptr<const scene_pages> polygons, textures, characters;
};

struct model1::replay_decode_cache {
	struct logic_entry {
		std::weak_ptr<const scene_packet> packet;
		std::shared_ptr<const logic_frame> frame;
	};
	std::array<cached_ram, 2> ram;
	std::array<logic_entry, 3> logic;
};

size_t model1::render_scene_3d_records(const render_scene &scene) { return scene.logic_records; }

std::weak_ptr<const void> model1::render_scene_storage_lifetime(const render_scene &scene)
{
	return scene.storage->lifetime;
}

struct model1::replay_fields_schema {
	static_assert(sizeof(int) == 4);
	template<typename Archive, typename T> static void fields(Archive &ar, T &item)
	{
		using U = std::remove_cv_t<T>;
		if constexpr (std::is_same_v<U, lightparam_t>)
			ar(item.a, item.d, item.s, item.p);
		else if constexpr (std::is_same_v<U, view_zoom>)
			ar(item.value, item.uniform);
		else if constexpr (std::is_same_v<U, logic_frame::record_way>)
			ar(item.owner, item.raw, item.steered, item.seen, item.raw_err, item.steered_err, item.weight);
		else if constexpr (std::is_same_v<U, glm::vec3>)
			ar(item.x, item.y, item.z);
		else if constexpr (std::is_same_v<U, sky_sample>)
			ar(item.frame, item.h, item.v, item.hx, item.vy, item.nx, item.ny,
				item.next_h, item.next_v, item.lands_h, item.lands_v,
				item.replay_h, item.replay_next_h, item.replay_sky);
		else if constexpr (std::is_same_v<U, tile_slide_scroll_sample>)
			ar(item.frame, item.mode, item.rows);
		else if constexpr (std::is_same_v<U, tile_slide_sample>)
			ar(item.frame, item.hscr, item.vscr, item.ctrl, item.mode, item.rows);
		else
			static_assert(replay_fields::unsupported<U>, "replay scene field needs a schema");
	}
};

struct model1::shared_scene_encoder {
	explicit shared_scene_encoder(replay_blocks::builder &b) : builder(b), pages(b), presentation(b), logic(b) {}
	replay_blocks::builder &builder;
	replay_pages::encoder pages, presentation, logic;
	std::array<std::unordered_map<const scene_page *, uint32_t>, 3> page_blocks;
	std::array<std::unordered_map<const scene_pages *, uint32_t>, 3> page_tables;
	std::unordered_map<const ram_packet *, uint32_t> ram_packets;
	std::unordered_map<const ram_page *, uint32_t> ram_pages;
	std::unordered_map<const scene_chunk *, uint32_t> ram_chunks;
	std::unordered_map<const scene_packet *, uint32_t> logic_packets;
};

struct model1::shared_scene_decoder {
	explicit shared_scene_decoder(const replay_blocks::archive &a) : archive(a), storage(std::make_shared<scene_storage>()) {}
	const replay_blocks::archive &archive;
	std::shared_ptr<scene_storage> storage;
	std::array<std::unordered_map<uint32_t, std::shared_ptr<const scene_page>>, 3> page_blocks;
	std::array<std::unordered_map<uint32_t, std::shared_ptr<const scene_pages>>, 3> page_tables;
	std::unordered_map<uint32_t, std::shared_ptr<const ram_packet>> ram_packets;
	std::unordered_map<uint32_t, std::shared_ptr<const ram_page>> ram_pages;
	std::unordered_map<uint32_t, std::shared_ptr<const scene_chunk>> ram_chunks;
	std::unordered_map<uint32_t, std::shared_ptr<const scene_chunk>> packet_chunks;
	std::unordered_map<uint32_t, std::shared_ptr<const scene_packet>> logic_packets;
};

std::shared_ptr<model1::shared_scene_encoder> model1::make_shared_scene_encoder(replay_blocks::builder &builder)
{
	return std::make_shared<shared_scene_encoder>(builder);
}

std::shared_ptr<model1::shared_scene_decoder> model1::make_shared_scene_decoder(const replay_blocks::archive &archive)
{
	return std::make_shared<shared_scene_decoder>(archive);
}

namespace {
std::string shared_blob(replay_blocks::builder &builder, std::span<const uint8_t> bytes, uint32_t &record)
{
	if (bytes.empty() || bytes.size() > replay_fields::MAX_BYTES) return "invalid replay scene packet size";
	std::vector<uint32_t> blocks;
	for (size_t offset = 0; offset < bytes.size(); offset += replay_blocks::MAX_BLOCK_BYTES) {
		uint32_t index;
		if (auto error = builder.add_block(bytes.subspan(offset,
			std::min(replay_blocks::MAX_BLOCK_BYTES, bytes.size() - offset)), index); !error.empty()) return error;
		blocks.push_back(index);
	}
	record = uint32_t(builder.data().records.size());
	return builder.add_record(blocks);
}

std::string shared_read_blob(const replay_blocks::archive &archive, uint32_t record, std::vector<uint8_t> &bytes)
{
	if (record >= archive.records.size() || archive.records[record].empty()) return "invalid replay scene packet reference";
	std::vector<uint8_t> result;
	for (uint32_t index : archive.records[record]) {
		if (index >= archive.blocks.size()) return "invalid replay scene packet block";
		const auto &block = replay_blocks::block(archive, index);
		if (block.empty() || block.size() > replay_fields::MAX_BYTES - result.size())
			return "invalid replay scene packet size";
		result.insert(result.end(), block.begin(), block.end());
	}
	bytes = std::move(result);
	return {};
}
}

std::string model1::encode_replay_fields(std::vector<uint8_t> &bytes, std::vector<size_t> *sections)
{
	try {
		std::vector<uint8_t> result;
		replay_fields::archive<false, replay_fields_schema> ar(result, sections);
		const uint32_t version = replay_fields::VERSION;
		ar(version);
		archive_render_scene(ar);
		for (auto &frame : m_logic) scene_logic(ar, frame);
		scene_logic(ar, m_logic_prev);
		if (!ar.valid) return "replay scene fields exceed the encoding limit";
		bytes = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay scene fields";
	}
}

std::string model1::decode_replay_fields(std::span<const uint8_t> bytes)
{
	try {
		replay_fields::archive<true, replay_fields_schema> ar(bytes);
		uint32_t version = 0;
		ar(version);
		if (!ar.valid) return "truncated replay scene fields";
		if (version != replay_fields::VERSION) return "unsupported replay scene field version";
		archive_render_scene(ar);
		for (auto &frame : m_logic) scene_logic(ar, frame);
		scene_logic(ar, m_logic_prev);
		return ar.finished() ? std::string{} : "invalid replay scene fields";
	} catch (const std::bad_alloc &) {
		return "could not allocate replay scene fields";
	}
}

std::string model1::encode_replay_scene(const render_scene &scene, replay_blocks::builder &builder, size_t &record,
	replay_pages::encoder *compressed)
{
	if (auto error = load_render_scene(scene); !error.empty()) return error;
	if (title().name.empty() || title().name.size() > 64) return "invalid replay scene game";
	try {
		std::vector<uint8_t> fields;
		std::vector<size_t> sections{0};
		if (auto error = encode_replay_fields(fields, &sections); !error.empty()) return error;
		const auto tiles = m_tiles.save_memory();
		const auto region = [](const auto *data, size_t count) {
			using T = std::remove_cv_t<std::remove_pointer_t<decltype(data)>>;
			return replay_pages::region{{reinterpret_cast<const uint8_t *>(data), count * sizeof(T)}, sizeof(T)};
		};
		const std::array regions{
			region(title().name.data(), title().name.size()),
			replay_pages::region{fields, 1, sections},
			region(m_ram_a.data(), m_ram_a.size()),
			region(m_ram_b.data(), m_ram_b.size()), region(m_poly_ram.get(), size_t(0x400000)),
			region(m_tgp_ram.get(), size_t(0xc0000)), region(tiles.chars.data(), tiles.chars.size())};
		return replay_pages::append(builder, regions, record, compressed);
	} catch (const std::bad_alloc &) {
		return "could not allocate replay scene memory";
	}
}

std::string model1::decode_replay_scene(const replay_blocks::archive &archive, size_t record,
	std::shared_ptr<const render_scene> &scene, size_t &allocated)
{
	if (!m_regions.replay_presentation) return "replay scene requires a presentation machine";
	try {
		auto tiles = m_tiles.save_memory();
		const std::array layouts{
			replay_pages::layout{64, 1, false},
			replay_pages::layout{replay_fields::MAX_BYTES, 1, false},
			replay_pages::layout{m_ram_a.size(), 1}, replay_pages::layout{m_ram_b.size(), 1},
			replay_pages::layout{0x400000 * sizeof(uint32_t), sizeof(uint32_t)},
			replay_pages::layout{0xc0000 * sizeof(uint16_t), sizeof(uint16_t)},
			replay_pages::layout{tiles.chars.size() * sizeof(uint16_t), sizeof(uint16_t)}};
		std::vector<std::vector<uint8_t>> regions;
		if (auto error = replay_pages::read(archive, record, layouts, regions); !error.empty()) return error;
		if (!std::equal(regions[0].begin(), regions[0].end(), title().name.begin(), title().name.end()))
			return "replay scene game differs";
		if (auto error = decode_replay_fields(regions[1]); !error.empty()) return error;
		std::copy(regions[2].begin(), regions[2].end(), m_ram_a.begin());
		std::copy(regions[3].begin(), regions[3].end(), m_ram_b.begin());
		std::memcpy(m_poly_ram.get(), regions[4].data(), regions[4].size());
		std::memcpy(m_tgp_ram.get(), regions[5].data(), regions[5].size());
		tiles = m_tiles.save_memory();
		std::memcpy(tiles.chars.data(), regions[6].data(), regions[6].size());
		if (!m_tiles.restore_replay_memory(tiles)) return "replay scene characters could not be restored";
		return capture_render_scene(scene, allocated);
	} catch (const std::bad_alloc &) {
		return "could not allocate replay scene memory";
	}
}

std::string model1::encode_shared_scene(const render_scene &scene, shared_scene_encoder &out, size_t &record)
{
	if (!m_regions.replay_presentation || scene.title != title()) return "replay scene game differs";
	try {
		std::array<uint32_t, 9> refs{};
		auto &builder = out.builder;
		auto write_packet = [&](const scene_packet &packet, bool logic, uint32_t &index) -> std::string {
			std::vector<uint8_t> bytes;
			if (auto error = decompress_packet(packet, bytes); !error.empty()) return error;
			std::vector<uint8_t> portable;
			std::vector<size_t> sections{0};
			replay_fields::archive<false, replay_fields_schema> writer(portable, &sections);
			auto convert = [&](auto &reader) {
				if (logic) {
					logic_frame frame;
					scene_logic(reader, frame);
					if (reader.finished()) scene_logic(writer, frame);
				} else {
					archive_render_scene(reader);
					if (reader.finished()) archive_render_scene(writer);
				}
				return reader.finished();
			};
			bool valid;
			if (packet.portable) {
				replay_fields::archive<true, replay_fields_schema> reader(bytes);
				valid = convert(reader);
			} else {
				scene_reader reader{.bytes = bytes};
				valid = convert(reader);
			}
			if (!valid || !writer.valid) return "invalid replay scene packet";
			const replay_pages::region region{portable, 1, sections};
			size_t packet_record;
			if (auto error = replay_pages::append(builder, std::span(&region, 1), packet_record,
				logic ? &out.logic : &out.presentation); !error.empty()) return error;
			index = uint32_t(packet_record);
			return {};
		};
		if (auto error = write_packet(scene.presentation, false, refs[0]); !error.empty()) return error;
		for (size_t i = 0; i < scene.logic.size(); ++i) {
			const auto &packet = scene.logic[i];
			if (!packet) return "replay scene 3D state is unavailable";
			auto found = out.logic_packets.find(packet.get());
			if (found == out.logic_packets.end()) {
				uint32_t index;
				if (auto error = write_packet(*packet, true, index); !error.empty()) return error;
				found = out.logic_packets.emplace(packet.get(), index).first;
			}
			refs[1 + i] = found->second;
		}
		for (size_t i = 0; i < scene.ram.size(); ++i) {
			const auto &packet = scene.ram[i];
			if (!packet) return "replay scene RAM is unavailable";
			auto found = out.ram_packets.find(packet.get());
			if (found == out.ram_packets.end()) {
				std::vector<uint32_t> parts;
				for (const auto &page : packet->pages) {
					if (!page || !page->base) return "replay scene RAM page is unavailable";
					auto cached = out.ram_pages.find(page.get());
					if (cached == out.ram_pages.end()) {
						auto chunk_index = [&](const std::shared_ptr<const scene_chunk> &chunk, uint32_t &index) -> std::string {
							if (!chunk) { index = UINT32_MAX; return {}; }
							if (chunk->base || !chunk->raw_size || chunk->raw_size > 4096)
								return "invalid replay RAM chunk";
							auto entry = out.ram_chunks.find(chunk.get());
							if (entry == out.ram_chunks.end()) {
								if (auto error = builder.add_block(chunk->bytes, index, true); !error.empty()) return error;
								entry = out.ram_chunks.emplace(chunk.get(), index).first;
							}
							index = entry->second;
							return {};
						};
						uint32_t base, delta;
						if (auto error = chunk_index(page->base, base); !error.empty()) return error;
						if (auto error = chunk_index(page->delta, delta); !error.empty()) return error;
						std::vector<uint8_t> descriptor;
						replay_blocks::detail::put32(descriptor, uint32_t(page->base->raw_size));
						replay_blocks::detail::put32(descriptor, base);
						replay_blocks::detail::put32(descriptor, delta);
						uint32_t index;
						if (auto error = builder.add_block(descriptor, index); !error.empty()) return error;
						cached = out.ram_pages.emplace(page.get(), index).first;
					}
					parts.push_back(cached->second);
				}
				const uint32_t index = uint32_t(builder.data().records.size());
				if (auto error = builder.add_record(parts); !error.empty()) return error;
				found = out.ram_packets.emplace(packet.get(), index).first;
			}
			refs[4 + i] = found->second;
		}
		const std::array tables{scene.polygons, scene.textures, scene.characters};
		constexpr std::array<size_t, 3> widths{4, 2, 2};
		for (size_t region = 0; region < tables.size(); ++region) {
			if (!tables[region]) return "replay scene pages are unavailable";
			auto found = out.page_tables[region].find(tables[region].get());
			if (found == out.page_tables[region].end()) {
				std::vector<uint8_t> table;
				table.reserve(tables[region]->size() * 4);
				for (size_t i = 0; i < tables[region]->size(); ++i) {
					const auto &page = (*tables[region])[i];
					if (!page) return "replay scene page is unavailable";
					auto cached = out.page_blocks[region].find(page.get());
					if (cached == out.page_blocks[region].end()) {
						scene_page canonical;
						if constexpr (std::endian::native == std::endian::little) canonical = *page;
						else for (size_t b = 0; b < canonical.size(); ++b)
							canonical[b] = (*page)[b / widths[region] * widths[region] + widths[region] - 1 - b % widths[region]];
						uint32_t index;
						if (auto error = out.pages.add_page(region, i * canonical.size(), canonical, index); !error.empty())
							return error;
						cached = out.page_blocks[region].emplace(page.get(), index).first;
					}
					replay_blocks::detail::put32(table, cached->second);
				}
				uint32_t index;
				if (auto error = shared_blob(builder, table, index); !error.empty()) return error;
				found = out.page_tables[region].emplace(tables[region].get(), index).first;
			}
			refs[6 + region] = found->second;
		}
		std::vector<uint8_t> descriptor{'M', '1', 'S', 'H', 'A', 'R', 'E', 1};
		for (uint32_t ref : refs) replay_blocks::detail::put32(descriptor, ref);
		uint32_t index;
		if (auto error = builder.add_block(descriptor, index); !error.empty()) return error;
		record = builder.data().records.size();
		return builder.add_record(std::span(&index, 1));
	} catch (const std::bad_alloc &) {
		return "could not allocate shared replay scene";
	}
}

std::string model1::decode_shared_scene(shared_scene_decoder &in, size_t record,
	std::shared_ptr<const render_scene> &output, size_t &allocated)
{
	if (!m_regions.replay_presentation) return "replay scene requires a presentation machine";
	try {
		const auto &archive = in.archive;
		if (record >= archive.records.size() || archive.records[record].size() != 1 ||
			archive.records[record][0] >= archive.blocks.size()) return "invalid shared replay scene reference";
		const auto &descriptor = replay_blocks::block(archive, archive.records[record][0]);
		constexpr uint8_t magic[] = {'M', '1', 'S', 'H', 'A', 'R', 'E', 1};
		if (descriptor.size() != sizeof(magic) + 9 * 4 ||
			!std::equal(std::begin(magic), std::end(magic), descriptor.begin()))
			return "invalid shared replay scene descriptor";
		std::array<uint32_t, 9> refs{};
		size_t offset = sizeof(magic);
		for (auto &ref : refs)
			if (!replay_blocks::detail::get32(descriptor, offset, ref)) return "truncated replay scene descriptor";
		auto scene = std::make_shared<render_scene>();
		scene->title = title();
		scene->storage = in.storage;
		allocated = sizeof(render_scene) + 2 * sizeof(void *);
		auto read_packet = [&](uint32_t index, bool logic, scene_packet &packet) -> std::string {
			const replay_pages::layout layout{replay_fields::MAX_BYTES, 1, false};
			packet.portable = true;
			packet.table = in.storage->table;
			auto read_chunk = [&](auto &&self, uint32_t block, size_t size, bool full,
				std::shared_ptr<const scene_chunk> &result) -> std::string {
				if (block >= archive.blocks.size()) return "invalid replay page reference";
				auto found = in.packet_chunks.find(block);
				if (found != in.packet_chunks.end()) {
					if (found->second->raw_size != size || (full && found->second->base))
						return "inconsistent replay page";
					result = found->second;
					return {};
				}
				const auto grouped = archive.grouped_pages;
				const bool grouped_page = grouped && block < grouped->pages.size() &&
					grouped->pages[block].group != UINT32_MAX;
				const std::vector<uint8_t> *stored = nullptr;
				size_t offset = 0;
				uint32_t base;
				if (grouped_page) {
					if (grouped->pages[block].size != size) return "inconsistent replay page";
					base = grouped->pages[block].anchor;
				} else {
					stored = &replay_blocks::block(archive, block);
					if (!replay_blocks::detail::get32(*stored, offset, base)) return "invalid replay page base";
				}
				if ((full && base != UINT32_MAX) || (base != UINT32_MAX && base >= block))
					return "invalid replay page base";
				std::shared_ptr<const scene_chunk> anchor;
				if (base != UINT32_MAX)
					if (auto error = self(self, base, size, true, anchor); !error.empty()) return error;
				auto chunk = std::make_shared<scene_chunk>();
				chunk->raw_size = size;
				chunk->base = std::move(anchor);
				if (grouped_page) {
					chunk->grouped_pages = grouped;
					chunk->grouped_index = block;
				} else chunk->bytes.assign(stored->begin() + offset, stored->end());
				allocated += sizeof(scene_chunk) + chunk->bytes.capacity() + 2 * sizeof(void *);
				result = in.packet_chunks.emplace(block, std::move(chunk)).first->second;
				return {};
			};
			if (auto error = replay_pages::visit(archive, index, std::span(&layout, 1),
				[&](size_t, size_t size, uint32_t) -> std::string {
					packet.raw_size = size;
					return {};
				},
				[&](size_t, size_t, uint32_t block, size_t size, uint32_t) -> std::string {
					std::shared_ptr<const scene_chunk> chunk;
					if (auto error = read_chunk(read_chunk, block, size, false, chunk); !error.empty()) return error;
					if (packet.chunks.size() == packet.chunks.capacity())
						packet.chunks.reserve(packet.chunks.capacity() ? packet.chunks.capacity() * 2 : 1);
					uint32_t reference;
					if (auto error = packet.table->add(chunk, reference, allocated); !error.empty()) return error;
					packet.chunks.push_back(reference);
					return {};
				}); !error.empty()) return error;
			allocated += packet.chunks.capacity() * sizeof(decltype(packet.chunks)::value_type);
			std::vector<uint8_t> bytes;
			if (auto error = decompress_packet(packet, bytes); !error.empty()) return error;
			replay_fields::archive<true, replay_fields_schema> reader(bytes);
			if (logic) {
				logic_frame frame;
				scene_logic(reader, frame);
			} else {
				archive_render_scene(reader);
			}
			if (!reader.finished()) return "invalid portable replay scene packet";
			return {};
		};
		if (auto error = read_packet(refs[0], false, scene->presentation); !error.empty()) return error;
		for (size_t i = 0; i < scene->logic.size(); ++i) {
			auto found = in.logic_packets.find(refs[1 + i]);
			if (found == in.logic_packets.end()) {
				auto packet = std::make_shared<scene_packet>();
				allocated += sizeof(scene_packet) + 2 * sizeof(void *);
				if (auto error = read_packet(refs[1 + i], true, *packet); !error.empty()) return error;
				found = in.logic_packets.emplace(refs[1 + i], std::move(packet)).first;
				++in.storage->logic_records;
			}
			scene->logic[i] = found->second;
		}
		scene->logic_records = in.storage->logic_records;
		for (size_t i = 0; i < scene->ram.size(); ++i) {
			const size_t ram_size = i ? m_ram_b.size() : m_ram_a.size();
			auto found = in.ram_packets.find(refs[4 + i]);
			if (found == in.ram_packets.end()) {
				const uint32_t index = refs[4 + i];
				if (index >= archive.records.size() || archive.records[index].size() != (ram_size + 4095) / 4096)
					return "invalid shared replay RAM packet";
				auto packet = std::make_shared<ram_packet>();
				packet->raw_size = ram_size;
				packet->pages.reserve(archive.records[index].size());
				allocated += sizeof(ram_packet) + 2 * sizeof(void *) +
					packet->pages.capacity() * sizeof(decltype(packet->pages)::value_type);
				for (size_t p = 0; p < archive.records[index].size(); ++p) {
					const uint32_t page_index = archive.records[index][p];
					const size_t size = std::min<size_t>(4096, ram_size - p * 4096);
					auto cached = in.ram_pages.find(page_index);
					if (cached == in.ram_pages.end()) {
						if (page_index >= archive.blocks.size() || replay_blocks::block(archive, page_index).size() != 12)
							return "invalid shared replay RAM page";
						size_t pos = 0;
						uint32_t raw, base, delta;
						const auto &desc = replay_blocks::block(archive, page_index);
						if (!replay_blocks::detail::get32(desc, pos, raw) ||
							!replay_blocks::detail::get32(desc, pos, base) ||
							!replay_blocks::detail::get32(desc, pos, delta) || raw != size || base == UINT32_MAX)
							return "invalid shared replay RAM page";
						auto read_chunk = [&](uint32_t block, std::shared_ptr<const scene_chunk> &chunk) -> std::string {
							if (block == UINT32_MAX) { chunk.reset(); return {}; }
							if (block >= archive.blocks.size()) return "invalid shared replay RAM block";
							auto entry = in.ram_chunks.find(block);
							if (entry == in.ram_chunks.end()) {
								auto fresh = std::make_shared<scene_chunk>(scene_chunk{size, replay_blocks::block(archive, block)});
								scene_page scratch;
								if (!decompress_chunk(*fresh, scratch.data(), size)) return "invalid compressed replay RAM";
								allocated += sizeof(scene_chunk) + fresh->bytes.capacity() + 2 * sizeof(void *);
								entry = in.ram_chunks.emplace(block, std::move(fresh)).first;
							}
							if (entry->second->raw_size != size) return "inconsistent replay RAM block size";
							chunk = entry->second;
							return {};
						};
						auto page = std::make_shared<ram_page>();
						if (auto error = read_chunk(base, page->base); !error.empty()) return error;
						if (auto error = read_chunk(delta, page->delta); !error.empty()) return error;
						allocated += sizeof(ram_page) + 2 * sizeof(void *);
						cached = in.ram_pages.emplace(page_index, std::move(page)).first;
					}
					if (!cached->second->base || cached->second->base->raw_size != size)
						return "inconsistent replay RAM page size";
					packet->pages.push_back(cached->second);
				}
				found = in.ram_packets.emplace(index, std::move(packet)).first;
			}
			if (found->second->raw_size != ram_size) return "inconsistent replay RAM packet size";
			scene->ram[i] = found->second;
		}
		const auto tiles = m_tiles.save_memory();
		const std::array<size_t, 3> sizes{0x400000 * sizeof(uint32_t), 0xc0000 * sizeof(uint16_t),
			tiles.chars.size() * sizeof(uint16_t)};
		constexpr std::array<size_t, 3> widths{4, 2, 2};
		std::array<std::shared_ptr<const scene_pages> *, 3> targets{&scene->polygons, &scene->textures, &scene->characters};
		for (size_t region = 0; region < targets.size(); ++region) {
			const uint32_t index = refs[6 + region];
			auto found = in.page_tables[region].find(index);
			if (found == in.page_tables[region].end()) {
				std::vector<uint8_t> table;
				if (auto error = shared_read_blob(archive, index, table); !error.empty()) return error;
				if (table.size() != sizes[region] / sizeof(scene_page) * 4) return "invalid shared replay page table";
				auto pages = std::make_shared<scene_pages>();
				pages->reserve(table.size() / 4);
				allocated += sizeof(scene_pages) + 2 * sizeof(void *) +
					pages->capacity() * sizeof(scene_pages::value_type);
				size_t pos = 0;
				while (pos < table.size()) {
					uint32_t block;
					if (!replay_blocks::detail::get32(table, pos, block)) return "truncated replay page table";
					auto cached = in.page_blocks[region].find(block);
					if (cached == in.page_blocks[region].end()) {
						auto page = std::make_shared<scene_page>();
						if (auto error = replay_pages::read_delta_page(archive, block, *page); !error.empty()) return error;
						if constexpr (std::endian::native == std::endian::big)
							for (size_t b = 0; b < page->size(); b += widths[region])
								std::reverse(page->begin() + b, page->begin() + b + widths[region]);
						allocated += sizeof(scene_page) + 2 * sizeof(void *);
						cached = in.page_blocks[region].emplace(block, std::move(page)).first;
					}
					pages->push_back(cached->second);
				}
				found = in.page_tables[region].emplace(index, std::move(pages)).first;
			}
			*targets[region] = found->second;
		}
		output = std::move(scene);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate shared replay scene";
	}
}

template <typename Archive> void model1::archive_render_scene(Archive &ar)
{
	ar.section("frame");
	ar(m_frame);
	ar.section("display-lists");
	if constexpr (requires { ar.fixed(m_display_list0_ram); }) {
		ar.fixed(m_display_list0_ram);
		ar.fixed(m_display_list1_ram);
	} else ar(m_display_list0_ram, m_display_list1_ram);
	ar(m_list_written, m_listctl, m_picture_buffer);
	ar.section("materials");
	if constexpr (requires { ar.fixed(m_paletteram16_ram); }) {
		ar.fixed(m_paletteram16_ram);
		ar.fixed(m_color_xlat_ram);
	} else ar(m_paletteram16_ram, m_color_xlat_ram);
	ar(m_pens, m_view->lightparams, m_view->light, m_view->spec_enable);
	ar.section("scroll");
	ar(m_rear_view, m_camera_wide, m_cut_frame, m_sky_hist, m_tile_slide_hist,
		m_sky_frac_h, m_sky_frac_v, m_sky_read_h, m_sky_read_v, m_sky_between, m_sky_written);
	for (int b = 0; b < 2; ++b) {
		ar.section("list-metadata");
		ar(m_list_owner[b], m_list_camera_follow[b]);
		ar.section("list-visibility");
		ar(m_list_visibility[b], m_list_visibility_frame[b]);
		ar.section("list-geometry");
		ar(m_list_extra[b]);
		ar.section("list-camera");
		ar(m_list_camera[b],
			m_list_has_camera[b], m_list_rear_target[b], m_list_replay_camera_target[b]);
		ar.section("list-replay-cameras");
		ar(m_list_replay_camera_inputs[b]);
		if (m_list_replay_camera_inputs[b].empty()) ar(m_list_replay_camera_rigs[b]);
		else if constexpr (Archive::reading) m_list_replay_camera_rigs[b].clear();
	}
	ar.section("tiles");
	for (auto &slides : m_tile_slides) ar(slides);
	auto tiles = m_tiles.save_memory();
	if constexpr (requires { ar.fixed(tiles.tiles); }) ar.fixed(tiles.tiles);
	else ar(tiles.tiles);
	if constexpr (Archive::reading) {
		if (ar.valid && !m_tiles.restore_replay_memory(tiles)) ar.valid = false;
	}
	std::vector<uint8_t> gameplay;
	if constexpr (!Archive::reading)
		if (m_gameplay.save_render_state) gameplay = m_gameplay.save_render_state();
	ar.section("gameplay");
	ar(gameplay);
	if constexpr (Archive::reading) {
		if (ar.valid && !gameplay.empty() &&
			(!m_gameplay.load_render_state || !m_gameplay.load_render_state(gameplay))) ar.valid = false;
	}
}

bool model1::recorded_scene_has_model(uint32_t polygon) const
{
	for (const auto &part : m_logic[1].slots) {
		if (std::find(part.polys.begin(), part.polys.end(), polygon) != part.polys.end()) return true;
		for (const auto &object : part.extra)
			if (object.polygon == polygon) return true;
	}
	return false;
}

std::string model1::capture_render_scene(std::shared_ptr<const render_scene> &previous, size_t &allocated)
{
	if (m_scanline) return "replay scene capture requires a frame boundary";
	if (previous && previous->title != title()) return "replay scene capture game differs";
	allocated = sizeof(render_scene) + 2 * sizeof(void *);
	const auto *diagnostics = std::getenv("M1_LOG_REPLAY_SCENES");
	const bool log = diagnostics && (std::string_view(diagnostics) == "all" || m_frame % 300 <= 1);
	std::map<std::string, size_t> section_bytes;
	auto *sections = log ? &section_bytes : nullptr;
	if (log) section_bytes["scene-wrapper"] = allocated;
	auto scene = std::make_shared<render_scene>();
	scene->title = title();
	scene->storage = previous ? previous->storage : std::make_shared<scene_storage>();
	if (!previous) allocated += sizeof(scene_storage) + sizeof(scene_chunk_table) + sizeof(bool) + 6 * sizeof(void *);
	if (log && !previous)
		section_bytes["storage"] = sizeof(scene_storage) + sizeof(scene_chunk_table) + sizeof(bool) + 6 * sizeof(void *);
	for (size_t i = 0; i < scene->ram.size(); ++i) {
		const size_t before = allocated;
		scene->ram[i] = capture_ram(i ? m_ram_b : m_ram_a, scene->storage->ram[i],
			scene->storage->chunks, allocated);
		if (!scene->ram[i]) return "replay scene RAM compression failed";
		if (log) section_bytes[i ? "work-ram-pages" : "nvram-pages"] = allocated - before;
	}
	size_t before = allocated;
	scene->polygons = capture_pages(m_poly_ram.get(), 0x400000 * sizeof(uint32_t),
		previous ? previous->polygons : nullptr, scene->storage->pages, allocated);
	if (log) section_bytes["polygon-pages"] = allocated - before;
	before = allocated;
	scene->textures = capture_pages(m_tgp_ram.get(), 0xc0000 * sizeof(uint16_t),
		previous ? previous->textures : nullptr, scene->storage->pages, allocated);
	if (log) section_bytes["texture-pages"] = allocated - before;
	before = allocated;
	const auto tiles = m_tiles.save_memory();
	scene->characters = capture_pages(tiles.chars.data(), tiles.chars.size() * sizeof(uint16_t),
		previous ? previous->characters : nullptr, scene->storage->pages, allocated);
	if (log) section_bytes["character-pages"] = allocated - before;
	scene_writer writer;
	archive_render_scene(writer);
	if (auto error = compress_packet(writer, scene->presentation, scene->storage->chunks, scene->storage->records,
		scene->storage->table, &scene->storage->anchors, allocated, sections, "presentation-"); !error.empty())
		return error;
	std::array<cached_scene, 3> cache;
	size_t cache_bytes = 0;
	for (const auto &entry : scene->storage->ram)
		cache_bytes += entry.bytes.capacity() + entry.anchor_bytes.capacity() +
			entry.anchors.capacity() * sizeof(ram_capture_cache::anchor);
	cache_bytes += scene->storage->anchors.capacity() * sizeof(scene_anchors::value_type);
	for (const auto &entries : scene->storage->anchors) {
		cache_bytes += entries.capacity() * sizeof(scene_anchor);
		for (const auto &entry : entries) cache_bytes += entry.bytes.capacity();
	}
	for (size_t i = 0; i < scene->logic.size(); ++i) {
		scene_writer logic_writer;
		scene_logic(logic_writer, i < 2 ? m_logic[i] : m_logic_prev);
		auto reuse = [&](const auto &entries) {
			for (const auto &entry : entries)
				if (entry.bytes == logic_writer.bytes)
					if (auto packet = entry.packet.lock()) return packet;
			return std::shared_ptr<const scene_packet>{};
		};
		scene->logic[i] = reuse(scene->storage->logic);
		if (!scene->logic[i]) scene->logic[i] = reuse(cache);
		if (!scene->logic[i]) {
			auto packet = std::make_shared<scene_packet>();
			allocated += sizeof(scene_packet) + 2 * sizeof(void *);
			if (log) section_bytes["3d-packets"] += sizeof(scene_packet) + 2 * sizeof(void *);
			if (auto error = compress_packet(logic_writer, *packet, scene->storage->chunks, scene->storage->records,
				scene->storage->table, nullptr, allocated, sections, "3d-"); !error.empty())
				return error;
			scene->logic[i] = std::move(packet);
			++scene->storage->logic_records;
		}
		cache[i].packet = scene->logic[i];
		cache[i].bytes = std::move(logic_writer.bytes);
		cache_bytes += cache[i].bytes.capacity();
	}
	// Charge the bounded raw cache's high-water capacity, not each replacement.
	if (cache_bytes > scene->storage->cache_bytes) {
		allocated += cache_bytes - scene->storage->cache_bytes;
		if (log) section_bytes["raw-cache"] = cache_bytes - scene->storage->cache_bytes;
		scene->storage->cache_bytes = cache_bytes;
	}
	scene->storage->logic = std::move(cache);
	scene->logic_records = scene->storage->logic_records;
	if (log) {
		fprintf(stderr, "replay scene frame=%llu presentation=%zu chunks=%zu logic_records=%zu allocated=%zu\n",
			(unsigned long long)m_frame, scene->presentation.raw_size, scene->presentation.chunks.size(),
			scene->logic_records, allocated);
		for (const auto &[name, bytes] : section_bytes)
			fprintf(stderr, "replay scene section=%s allocated=%zu\n", name.c_str(), bytes);
	}
	previous = std::move(scene);
	return {};
}

std::string model1::load_render_scene(const render_scene &scene)
{
	if (!m_regions.replay_presentation || scene.title != title())
		return "replay scene requires a matching presentation machine";
	if (!m_replay_decode_cache) m_replay_decode_cache = std::make_shared<replay_decode_cache>();
	auto &cache = *m_replay_decode_cache;
	std::vector<uint8_t> bytes;
	for (size_t i = 0; i < scene.ram.size(); ++i) {
		if (!scene.ram[i]) return "replay scene RAM is unavailable";
		auto &ram = i ? m_ram_b : m_ram_a;
		if (scene.ram[i]->raw_size != ram.size()) return "replay scene RAM size differs";
		if (auto error = decompress_ram(*scene.ram[i], ram, cache.ram[i]); !error.empty()) return error;
		cache.ram[i].packet = scene.ram[i];
		cache.ram[i].bytes = ram;
	}
	if (auto error = decompress_packet(scene.presentation, bytes); !error.empty()) return error;
	std::array<uint32_t, 0x1000> tile_pens;
	std::copy_n(m_pens, tile_pens.size(), tile_pens.begin());
	auto tiles = m_tiles.save_memory();
	restore_pages(tiles.chars.data(), *scene.characters);
	if (!m_tiles.restore_replay_memory(tiles)) return "replay scene characters could not be restored";
	bool presentation_valid;
	if (scene.presentation.portable) {
		replay_fields::archive<true, replay_fields_schema> reader(bytes);
		archive_render_scene(reader);
		presentation_valid = reader.finished();
	} else {
		scene_reader reader{.bytes = bytes};
		archive_render_scene(reader);
		presentation_valid = reader.finished();
	}
	if (!std::equal(tile_pens.begin(), tile_pens.end(), m_pens)) ++m_tile_palette_revision;
	if (!presentation_valid) return "replay scene state is invalid";
	auto restore_cameras = [&](const std::vector<uint8_t> &inputs, std::vector<game::replay_camera_rig> &rigs) {
		if (inputs.empty()) return true;
		if (!m_gameplay.replay_camera_rigs_from_inputs) return false;
		auto restored = m_gameplay.replay_camera_rigs_from_inputs(inputs);
		if (!restored) return false;
		rigs = std::move(*restored);
		return true;
	};
	for (int b = 0; b < 2; ++b)
		if (!restore_cameras(m_list_replay_camera_inputs[b], m_list_replay_camera_rigs[b]))
			return "replay scene camera inputs are invalid";
	std::array<replay_decode_cache::logic_entry, 3> logic_cache;
	for (size_t i = 0; i < scene.logic.size(); ++i) {
		if (!scene.logic[i]) return "replay scene 3D state is unavailable";
		auto reuse = [&](const auto &entries) {
			for (const auto &entry : entries)
				if (entry.packet.lock() == scene.logic[i]) return entry.frame;
			return std::shared_ptr<const logic_frame>{};
		};
		auto decoded = reuse(cache.logic);
		if (!decoded) decoded = reuse(logic_cache);
		if (!decoded) {
			if (auto error = decompress_packet(*scene.logic[i], bytes); !error.empty()) return error;
			auto fresh = std::make_shared<logic_frame>();
			bool logic_valid;
			if (scene.logic[i]->portable) {
				replay_fields::archive<true, replay_fields_schema> reader(bytes);
				scene_logic(reader, *fresh);
				logic_valid = reader.finished();
			} else {
				scene_reader reader{.bytes = bytes};
				scene_logic(reader, *fresh);
				logic_valid = reader.finished();
			}
			if (!logic_valid) return "replay scene 3D state is invalid";
			if (!restore_cameras(fresh->replay_camera_inputs, fresh->replay_camera_rigs))
				return "replay scene 3D camera inputs are invalid";
			++m_work.replay_logic_decodes;
			decoded = std::move(fresh);
		}
		(i < 2 ? m_logic[i] : m_logic_prev) = *decoded;
		logic_cache[i] = {scene.logic[i], std::move(decoded)};
	}
	cache.logic = std::move(logic_cache);
	restore_pages(m_poly_ram.get(), *scene.polygons);
	restore_pages(m_tgp_ram.get(), *scene.textures);
	m_scanline = 0;
	m_display_list_current = m_listctl[0] & 0x40 ? m_display_list1 : m_display_list0;
	m_shown = m_unshown = m_capture_pending = m_frame_parts = false;
	m_replaying = m_replay_extra = m_replay_older = false;
	m_render_done = false;
	m_glist = nullptr;
	m_last_parts = nullptr;
	m_tiles_updated = ~0ull;
	m_l4_frame = ~0ull;
	m_sky_now = m_sky_last = nullptr;
	// prepare_sky validates the retained scaled art against restored palette and character data.
	for (int layer = 0; layer < 8; ++layer) {
		auto &layer_cache = m_layer_cache[layer];
		const auto policy = m_gameplay.tile_cache ? m_gameplay.tile_cache(layer, layer_cache.wide) : game::tile_cache_policy::frame;
		if (policy == game::tile_cache_policy::frame || !m_tile_slides[layer].empty())
			layer_cache.frame = ~0ull;
	}
	if (m_replay_camera && m_replay_camera->native_view &&
		m_logic[1].list.empty() && m_logic[1].slots.empty()) {
		// An initial arcade snapshot may predate history capture; index its retained display list.
		struct restore_frame {
			uint64_t &frame;
			uint64_t saved;
			~restore_frame() { frame = saved; }
		} restore{m_frame, m_frame};
		if (m_frame) --m_frame;
		record_frame(false);
	}
	if (m_draw && !m_smooth) redraw();
	return {};
}

void model1::set_smooth(bool on)
{
	if (on == m_smooth) return;
	m_smooth = on;
	for (auto &history : m_tile_slides) history.clear();
	m_logic[0] = m_logic[1] = m_logic_prev = logic_frame{};
	for (int buffer = 0; buffer < 2; buffer++) {
		m_list_visibility[buffer].clear();
		m_list_replay_camera_rigs[buffer].clear();
		m_list_replay_camera_inputs[buffer].clear();
		m_list_visibility_frame[buffer] = ~0ull;
	}
	m_shown = false;
}

// A list's matrix slots: each matrix command (0xb) and the objects drawn with it. Swapped models
// (a hand, a face) keep their slot, so slots are what is matched between two lists.
// (video_traits::records) A word of a display list written: what the game draws with it, when
// it is a matrix command's (the record in the register, else the still world), and the camera.
void model1::list_written(int buffer, uint32_t word)
{
	if (word == 0) {
		m_list_rear_target[buffer].reset();
		m_list_replay_camera_target[buffer].reset();
	}
	if (m_gameplay.matrix_objects) {
		m_list_extra[buffer].erase(word);
		uint32_t at = word;
		auto extra = m_gameplay.matrix_objects(at);
		at &= 0x7fff;
		if (!extra.empty()) m_list_extra[buffer][at] = std::move(extra);
		else if (at != word) m_list_extra[buffer].erase(at);
	}
	if ((!m_smooth && !m_scene_recording && !m_gameplay.object && !m_gameplay.rear_view_pivot && !m_gameplay.replay_camera_target) || !m_video->records) return;
	const game::draw_records &r = *m_video->records;
	if ((m_smooth || m_scene_recording) && m_gameplay.draw_camera) {
		const auto camera = m_gameplay.draw_camera(buffer);
		m_list_has_camera[buffer] = camera.has_value();
		if (camera) m_list_camera[buffer] = *camera;
	}
	std::vector<uint32_t> &owners = m_list_owner[buffer];
	std::vector<uint8_t> &camera_follows = m_list_camera_follow[buffer];
	if (owners.empty()) owners.assign(0x8000, 0);
	if (camera_follows.empty()) camera_follows.assign(0x8000, 0);
	uint32_t owner = 0;
	bool camera_follow = false;
	for (const game::matrix_writer &w : r.writers)
		if (m_maincpu.pc() == w.pc) {
			if (w.caller && read32(m_maincpu.reg(31)) != w.caller) continue;
			uint32_t rec = m_maincpu.reg(w.record_register) + w.record_offset;
			if (w.indirect) rec = read32(rec);
			owner = rec >= r.records_from && rec < r.records_to ? rec : 1;
			camera_follow = w.camera_follow;
			if (m_list_visibility_frame[buffer] != m_frame) {
				m_list_visibility[buffer].clear();
				m_list_replay_camera_inputs[buffer] = m_gameplay.capture_replay_camera_inputs ?
					m_gameplay.capture_replay_camera_inputs() : std::vector<uint8_t>{};
				m_list_replay_camera_rigs[buffer] = m_gameplay.replay_camera_rigs ?
					m_gameplay.replay_camera_rigs() : std::vector<game::replay_camera_rig>{};
				m_list_visibility_frame[buffer] = m_frame;
			}
			if (!m_smooth && !m_scene_recording) break;
			if (!m_gameplay.draw_camera) {
				memcpy(m_list_camera[buffer].data(), &m_ram_b[r.camera - 0x500000], sizeof m_list_camera[buffer]);
				m_list_has_camera[buffer] = true;
			}
			if (m_gameplay.record_visibility && m_list_visibility[buffer].empty())
				m_list_visibility[buffer] = m_gameplay.record_visibility(owner);
			break;
		}
	owners[word & 0x7fff] = owner;
	camera_follows[word & 0x7fff] = camera_follow;
	if (owner > 1 && !m_list_rear_target[buffer] && m_gameplay.rear_view_pivot &&
		m_gameplay.rear_view_pivot(owner))
		m_list_rear_target[buffer] = word & 0x7fff;
	if (owner > 1 && !m_list_replay_camera_target[buffer] && m_gameplay.replay_camera_target &&
		m_gameplay.replay_camera_target(owner))
		m_list_replay_camera_target[buffer] = word & 0x7fff;
}

void model1::index_objects(logic_frame &lf)
{
	const std::vector<uint32_t> &owners = m_list_owner[m_picture_buffer];
	lf.slots.clear();
	lf.zooms.clear();
	lf.above_hud = false;
	lf.visibility = m_list_visibility[m_picture_buffer];
	lf.replay_camera_rigs = m_list_replay_camera_rigs[m_picture_buffer];
	lf.replay_camera_inputs = m_list_replay_camera_inputs[m_picture_buffer];
	lf.slots.push_back({});                        // objects before the first matrix
	const uint16_t *l = lf.list.data();
	auto rdi = [&](int a) { return uint32_t(l[a & 0x7fff] | l[(a + 1) & 0x7fff] << 16); };
	auto rdf = [&](int a) { uint32_t v = rdi(a); float f; memcpy(&f, &v, 4); return f; };
	int off = 0;
	float light[3] = { 0, 0, 0 };
	bool has_light = false;
	projection_view viewport{};
	std::optional<std::array<float, 2>> zoom;
	auto record_zoom = [&] {
		if (!zoom) return;
		auto [it, inserted] = lf.zooms.try_emplace(viewport, view_zoom{*zoom});
		if (!inserted && it->second.value != *zoom) it->second.uniform = false;
	};
	for (int guard = 0; guard < 0x10000; guard++) {
		switch (rdi(off)) {
		case 0: off += 2; break;
		case 1: case 0x41:
			record_zoom();
			if (rdi(off) == 0x41) lf.above_hud = lf.slots.back().above_hud = true;
			lf.slots.back().polys.push_back(rdi(off + 4));
			if (rdi(off) == 1 && lf.slots.back().visibility)
				lf.slots.back().objects.push_back({ rdi(off + 2), rdi(off + 4), rdi(off + 6) });
			lf.objects++;
			off += 8;
			break;
		case 2: {                                  // as skip_direct
			record_zoom();
			off += 18;
			for (;;) {
				const uint32_t t = rdi(off + 2) & 3;
				if (!t) break;
				off += t == 2 ? 12 : 20;
			}
			off += 4;
			break;
		}
		case 3:
			for (int i = 0; i < 6; i++) viewport[i] = rdi(off + 4 + 2 * i);
			off += 16;
			break;
		case 4: off += 6 + (rdi(off + 4) + 1) * 2; break;
		case 5: case 6: off += 6 + rdi(off + 4) * 2; break;
		case 7: case 8: off += 4; break;
		case 9:
			zoom = {rdf(off + 2), rdf(off + 4)};
			off += 6;
			break;
		case 0xc:
			viewport[6] = rdi(off + 2);
			viewport[7] = rdi(off + 4);
			off += 6;
			break;
		case 0xa:                                  // the light vector, as set_light_direction keeps it
			{
				const glm::vec3 v = view_t::light_vector(rdf(off + 2), rdf(off + 4), rdf(off + 6));
				light[0] = v.x; light[1] = v.y; light[2] = v.z;
				has_light = true;
			}
			off += 8;
			break;
		case 0xb: {
			slot sl;
			sl.rear_view_pivot = m_list_rear_target[m_picture_buffer] == uint32_t(off);
			sl.replay_camera_target = m_list_replay_camera_target[m_picture_buffer] == uint32_t(off);
			for (const auto &view : m_video->edge_viewports)
				if (int16_t(viewport[0]) == view.x && 383 - (int16_t(viewport[1]) - 39) == view.y)
					sl.screen_space = true;
			for (int i = 0; i < 12; i++) sl.mat[i] = rdf(off + 2 + 2 * i);
			memcpy(sl.light, light, sizeof light);
			sl.has_light = has_light;
			if (!owners.empty()) {
				sl.owner = owners[off & 0x7fff];
				const auto &camera_follows = m_list_camera_follow[m_picture_buffer];
				if (!camera_follows.empty()) sl.camera_follow = camera_follows[off & 0x7fff];
			}
			for (const auto &visibility : lf.visibility)
				if (visibility.owner == sl.owner) { sl.visibility = visibility; break; }
			if (auto it = m_list_extra[m_picture_buffer].find(off); it != m_list_extra[m_picture_buffer].end()) {
				sl.extra = it->second;
				for (const auto &object : sl.extra) sl.polys.push_back(object.polygon);
			}
			lf.slots.push_back(sl);
			off += 26;
			break;
		}
		default: return;
		}
	}
}

void model1::retain_culled_records(logic_frame &frame, const logic_frame &previous)
{
	if (!m_gameplay.record_visibility || !frame.has_camera || !previous.has_camera ||
		frame.frame - previous.frame != 2 || camera_cut(camera_matrix(previous.camera.data()), camera_matrix(frame.camera.data()), m_video->camera_cut_distance))
		return;
	const glm::mat4 old_inverse = glm::affineInverse(camera_matrix(previous.camera.data()));
	const glm::mat4 camera = camera_matrix(frame.camera.data());
	std::unordered_map<uint32_t, bool> present;
	for (const auto &part : frame.slots) if (!part.polys.empty()) present[part.owner] = true;
	for (const auto &part : previous.slots) {
		if (part.retained || !part.visibility || part.objects.empty() || present.count(part.owner)) continue;
		const auto visibility = std::find_if(frame.visibility.begin(), frame.visibility.end(),
			[&](const game::record_visibility &v) { return v.owner == part.owner; });
		if (visibility == frame.visibility.end() || !visibility->culled) continue;
		const auto &from = part.visibility->position, &to = visibility->position;
		const glm::vec3 delta(to[0] - from[0], to[1] - from[1], to[2] - from[2]);
		if (glm::length(delta) > 8) continue;   // a reused record or a teleport, not continuous motion
		slot retained = part;
		glm::mat4 world = old_inverse * camera_matrix(part.mat);
		world[3] += glm::vec4(delta, 0);
		const glm::mat4 view = camera * world;
		for (int c = 0; c < 3; c++)
			for (int r = 0; r < 3; r++) retained.mat[c * 3 + r] = view[c][r];
		for (int r = 0; r < 3; r++) retained.mat[9 + r] = view[3][r];
		retained.visibility = *visibility;
		retained.retained = true;
		frame.slots.push_back(std::move(retained));
	}
}

// Instead of drawing the frame: keep its list when it is a new one. The object count stands in
// for the polygon count (the clean scene changes go by it); a frame with nothing in 3D is drawn,
// so a black curtain can be told from a scene being built.
void model1::record_tile_slides()
{
	for (const auto &slide : m_video->wide_tile_slides) {
		auto &history = m_tile_slides[slide.layer];
		tile_slide_sample sample;
		sample.frame = int(m_frame);
		sample.mode = m_ram_b[0x1138];
		sample.hscr = m_tiles.tile_r(0x5000 + (slide.layer >> 1));
		sample.vscr = m_tiles.tile_r(0x5004 + (slide.layer >> 1));
		sample.ctrl = m_tiles.tile_r(0x5004 + ((slide.layer >> 1) & 2));
		if (sample.mode != slide.mode) continue;
		if (!(sample.hscr & 0x8000) || (sample.ctrl & 0x6000) != 0x4000 ||
			(sample.vscr & 0x8000)) {
			history.clear();
			continue;
		}
		for (int y = 0; y < SCREEN_H; y++)
			sample.rows[y] = m_tiles.tile_r(0x4000 + 0x200 * (slide.layer >> 1) + y);
		if (!history.empty()) {
			const auto &last = history.back();
			if (last.mode != sample.mode || last.hscr != sample.hscr ||
				last.vscr != sample.vscr || last.ctrl != sample.ctrl || last.frame >= sample.frame ||
				sample.frame - last.frame > 2)
				history.clear();
			// Retain the game's two-video-frame cadence, including the final stationary sample.
			else if (last.rows == sample.rows && sample.frame - last.frame < 2)
				continue;
		}
		history.push_back(sample);
		if (history.size() > 4) history.erase(history.begin());
	}
}

bool model1::smooth_tile_slide(int layer, std::array<float, SCREEN_H> &rows) const
{
	if (!m_smooth || !m_replaying || !m_wide_frame) return false;
	const auto &history = m_tile_slides[layer];
	if (history.size() < 2) return false;
	const auto &latest = history.back();
	if (latest.mode != m_ram_b[0x1138] ||
		latest.hscr != m_tiles.tile_r(0x5000 + (layer >> 1)) ||
		latest.vscr != m_tiles.tile_r(0x5004 + (layer >> 1)) ||
		latest.ctrl != m_tiles.tile_r(0x5004 + ((layer >> 1) & 2))) return false;
	size_t next = 1;
	while (next + 1 < history.size() && history[next].frame < m_draw_time) next++;
	const auto &a = history[next - 1], &b = history[next];
	const float alpha = float(std::clamp((m_draw_time - a.frame) / (b.frame - a.frame), 0.0, 1.0));
	for (int y = 0; y < SCREEN_H; y++) {
		const int from = a.rows[y] & 0x1ff;
		int delta = (b.rows[y] & 0x1ff) - from;
		if (delta > 256) delta -= 512;
		else if (delta < -256) delta += 512;
		// A map switch or reset is not a slide through all the intervening columns.
		rows[y] = ((a.rows[y] ^ b.rows[y]) & 0xfe00) || std::abs(delta) > 128
			? float(latest.rows[y] & 0x1ff) : from + delta * alpha;
	}
	return true;
}

void model1::record_frame(bool capture_empty)
{
	record_tile_slides();
	// No new list this frame (the game draws its 3D every other frame at times, as on the name
	// entry's turning ring): the board keeps showing the last one, so the picture carries on.
	int objects = m_logic[1].list.empty() ? 0 : m_logic[1].objects;
	if ((m_listctl[1] & 0x1f) == 0x1f) {
		const uint16_t *shown = picture_list();
		logic_frame lf;
		lf.list.assign(shown, shown + 0x8000);
		uint64_t h = 1469598103934665603ull;
		for (uint16_t w : lf.list) h = (h ^ w) * 1099511628211ull;
		lf.frame = int(m_frame);
		lf.hscr = m_tiles.tile_r(0x5002);
		lf.vscr = m_tiles.tile_r(0x5006);
		index_objects(lf);
		for (size_t i = 0; i < lf.slots.size(); i++)
			if (!lf.slots[i].extra.empty()) {
				h = (h ^ i) * 1099511628211ull;
				for (const auto &object : lf.slots[i].extra) {
					for (uint32_t value : { object.texture, object.polygon, object.size, object.owner })
						h = (h ^ value) * 1099511628211ull;
					if (object.transform)
						for (float value : *object.transform)
							h = (h ^ std::bit_cast<uint32_t>(value)) * 1099511628211ull;
				}
			}
		lf.hash = h;
		lf.camera = m_list_camera[m_picture_buffer];
		// (a list with nothing of a record or the world in it keeps an older list's camera)
		lf.has_camera = m_list_has_camera[m_picture_buffer] && m_video->records
			&& std::any_of(lf.slots.begin(), lf.slots.end(), [](const slot &sl) { return sl.owner != 0; });
		objects = lf.objects;
		static const bool log = getenv("M1_LOG_SMOOTH") != nullptr;
		if (lf.hash != m_logic[1].hash) {
			const logic_frame &z = m_logic[0], &a = m_logic[1];
			retain_culled_records(lf, a);
			lf.move = list_move(a, lf);
			// A missed game update carries the preceding motion, rather than stopping and catching up.
			lf.still = lf.move >= 0 && a.move > 0.01 && a.move < 0.3 && lf.move < 0.05 * a.move && !z.list.empty() && lf.frame - a.frame == a.frame - z.frame;
			lf.carried = lf.still ? a.move : 0;
			smooth_turn(lf, m_logic[1]);
			follow_records(lf, m_logic[1]);
			m_logic_prev = std::move(m_logic[0]);
			m_logic[0] = std::move(m_logic[1]);
			m_logic[1] = std::move(lf);
		}
	}
	// the sky's scroll, every frame, with the fractions the game dropped: the smooth sky goes by these
	const uint16_t h = m_tiles.tile_r(0x5002), v = m_tiles.tile_r(0x5006);
	sky_sample &sm = m_sky_hist[m_frame % SKY_HIST];
	sm = { int(m_frame), h, v, float(h & 0x1ff) + m_sky_frac_h, float(v & 0x3ff) + m_sky_frac_v };
	sky_settled(sm.lands_h, sm.lands_v);
	if (m_gameplay.replay_sky)
		if (const auto inputs = m_gameplay.replay_sky()) {
			sm.replay_sky = true;
			for (size_t view = 0; view < sm.replay_h.size(); ++view) {
				auto scroll = [&](bool between, bool next) {
					// Direct video frames show the preceding heading; mixed frames average both.
					const float value = between
						? (inputs->heading[view] + inputs->previous[view]) * 0.5f
						: (next ? inputs->heading[view] : inputs->previous[view]);
					return value - 512 * std::floor(value / 512);
				};
				sm.replay_h[view] = scroll(m_sky_between, false);
				sm.replay_next_h[view] = scroll(!m_sky_between, true);
			}
		}
	// and the next frame's, when the game's routine wrote this one: it runs again at the next vblank
	// from what is in its RAM now (the game moves the camera just after the routine, not before)
	if (m_sky_written == m_frame && m_sky_read_h && m_sky_read_v) {
		const sky_scroll next = sky_scroll_from_ram(!m_sky_between);
		sm.nx = next.hx;
		sm.ny = next.vy;
		sm.next_h = true;
		// The tile-pair game's height still changes during the next frame's CPU work.
		sm.next_v = m_video->sky_scroll->layout != game::sky_camera::format::tile_pair;
	}
	tile_slide_scroll_sample &slide = m_tile_slide_hist[m_frame % SKY_HIST];
	slide.frame = m_frame;
	slide.mode = m_ram_b[0x1138];
	for (int y = 0; y < SCREEN_H; y++) slide.rows[y] = m_tiles.tile_r(0x4000 + y);
	m_render_done = 0;            // the list's uploads are made at the next vblank, as when frames are skipped
	m_last_quads = objects;
	if (objects == 0) {
		// nothing in 3D (a curtain, a 2D screen): the next scene starts afresh, not blended from this
		m_logic[0] = m_logic[1] = m_logic_prev = logic_frame{};
		// (when the host puts pictures together on the GPU: drawn in parts, so the 2D screens and
		// curtains don't cost a whole picture drawn at the render scale and uploaded every frame)
		if (capture_empty) {
			if (m_defer_capture) m_capture_pending = true;
			else draw_capture();
		}
	}
}

void model1::draw_capture()
{
	if (m_parts_mode) render_parts(double(m_frame), m_own_parts, false);
	else {
		screen_update(m_bitmap, m_bitmap.cliprect());
		m_unshown = true;
		m_frame_parts = false;
	}
}

// A frame with no 3D that ended beside a picture (set_defer_capture): drawn now, as it was then.
void model1::finish_capture()
{
	if (!m_capture_pending) return;
	m_capture_pending = false;
	--m_frame;
	draw_capture();
	++m_frame;
}

bool model1::tile_slide_scroll(int row, uint8_t mode, double now, float &scroll) const
{
	if (row < 0 || row >= SCREEN_H || !m_frame || !std::isfinite(now) || now < 0) return false;
	const uint64_t newest = m_frame - 1;
	const tile_slide_scroll_sample &latest = m_tile_slide_hist[newest % SKY_HIST];
	if (latest.frame != newest || latest.mode != mode) return false;
	auto at = [&](uint64_t frame) -> const tile_slide_scroll_sample * {
		if (frame > newest || newest - frame >= SKY_HIST) return nullptr;
		const tile_slide_scroll_sample &sample = m_tile_slide_hist[frame % SKY_HIST];
		return sample.frame == frame && sample.mode == mode ? &sample : nullptr;
	};
	auto step = [&](int from, int to) {
		int d = to - from;
		return d - 512 * int(std::lround(float(d) / 512));
	};
	auto wrap = [](double value) {
		value = std::fmod(value, 512.0);
		return float(value < 0 ? value + 512.0 : value);
	};
	constexpr int MAX_SLIDE_STEP = 128;
	const double time = std::min(now, double(newest + 1));
	const uint64_t frame = uint64_t(std::floor(time));
	const double fraction = time - frame;
	if (frame < newest) {
		const tile_slide_scroll_sample *a = at(frame), *b = at(frame + 1);
		if (!a || !b) return false;
		const int from = a->rows[row] & 0x1ff, delta = step(from, b->rows[row] & 0x1ff);
		scroll = wrap(from + (std::abs(delta) <= MAX_SLIDE_STEP ? delta * fraction : 0));
		return true;
	}
	const int current = latest.rows[row] & 0x1ff;
	scroll = float(current);
	if (fraction > 0 && newest > 0) {
		if (const tile_slide_scroll_sample *before = at(newest - 1)) {
			const int delta = step(before->rows[row] & 0x1ff, current);
			if (std::abs(delta) <= MAX_SLIDE_STEP) scroll = wrap(current + delta * fraction);
		}
	}
	return true;
}

void model1::smooth_screen_update(double now)
{
	if (!m_smooth || !m_video || !m_video->smooth_frames || m_redrawing) {
		screen_update(m_bitmap, m_bitmap.cliprect());
		return;
	}
	const uint8_t mode = m_ram_b[0x1138];
	const auto slide = std::find_if(m_video->wide_tile_slides.begin(), m_video->wide_tile_slides.end(),
		[&](const game::tile_slide &s) { return s.mode == mode && s.distance > 0; });
	if (slide == m_video->wide_tile_slides.end() ||
		!(m_tiles.tile_r(0x5000 + (slide->layer >> 1)) & 0x8000)) {
		screen_update(m_bitmap, m_bitmap.cliprect());
		return;
	}
	std::array<float, SCREEN_H> slide_rows;
	if (m_replaying && m_wide_frame && smooth_tile_slide(slide->layer, slide_rows)) {
		screen_update(m_bitmap, m_bitmap.cliprect());
		return;
	}
	const int base = 0x4000 + 0x200 * (slide->layer >> 1);
	std::array<uint16_t, SCREEN_H> original{};
	m_tile_slide_residual.fill(0);
	bool changed = false;
	for (int y = 0; y < SCREEN_H; y++) {
		original[y] = m_tiles.tile_r(base + y);
		float target = 0;
		if (!tile_slide_scroll(y, mode, now, target)) continue;
		const int rounded = int(std::llround(target));
		const uint16_t interpolated = uint16_t(rounded) & 0x1ff;
		m_tile_slide_residual[y] = target - rounded;
		const uint16_t value = uint16_t((original[y] & 0xfe00) | interpolated);
		if (value != original[y]) {
			m_tiles.tile_w(base + y, value, 0xffff);
			changed = true;
		}
		changed = changed || std::fabs(m_tile_slide_residual[y]) > 0.001f;
	}
	if (!changed) {
		screen_update(m_bitmap, m_bitmap.cliprect());
		return;
	}
	if (m_parts) {
		// This path positions individual rows at render resolution, not in the 1x parts.
		m_parts = nullptr;
		m_parts_whole = true;
	}
	m_tile_slide_interpolating = true;
	m_tile_slide_layer = slide->layer;
	screen_update(m_bitmap, m_bitmap.cliprect());
	m_tile_slide_interpolating = false;
	m_tile_slide_layer = -1;
	for (int y = 0; y < SCREEN_H; y++) m_tiles.tile_w(base + y, original[y], 0xffff);
	m_layer_cache[slide->layer & 7].frame = ~0ull;
}

// How far the parts moved between two lists of the same parts (each slot's first model the same,
// in order): the median of their moves (a fast limb or two don't count), else -1.
double model1::list_move(const logic_frame &a, const logic_frame &b)
{
	if (a.slots.size() != b.slots.size() || a.slots.empty()) return -1;
	std::vector<double> d;
	for (size_t i = 0; i < a.slots.size(); i++) {
		const slot &sa = a.slots[i], &sb = b.slots[i];
		if (sa.polys.empty() != sb.polys.empty() || (!sa.polys.empty() && sa.polys[0] != sb.polys[0])) return -1;
		if (sa.polys.empty()) continue;
		const double dx = sb.mat[9] - sa.mat[9], dy = sb.mat[10] - sa.mat[10], dz = sb.mat[11] - sa.mat[11];
		d.push_back(std::sqrt(dx * dx + dy * dy + dz * dz));
	}
	if (d.empty()) return -1;
	std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
	return d[d.size() / 2];
}

void model1::smooth_cut()
{
	m_logic[0] = m_logic[1];
	m_logic_prev = logic_frame{};
}

// Use the renderer's actual history selection without drawing a picture.
bool model1::replay_camera_available_at(double now)
{
	struct restore_probe {
		bool &flag;
		bool saved;
		~restore_probe() { flag = saved; }
	} restore{m_replay_camera_probe, m_replay_camera_probe};
	m_replay_camera_probe = true;
	render_smooth(now, false);
	return replay_camera_available();
}

// The picture for a moment `now`, in frames (the newest frame's number plus how far into it).
bool model1::render_smooth(double now, bool shown)
{
	m_draw_time = now - 2;     // the picture is a game frame (two video frames) behind
	// what redraw() needs to draw it again: the moment and the frame it's drawn in
	auto drawn = [&] {
		m_unshown = !shown || m_parts;                  // (in parts: frame() holds only the 3D)
		m_frame_parts = m_parts != nullptr;
		if (shown) { m_shown = true; m_shown_now = now; m_shown_frame = m_frame; }
	};
	// The picture, then `tail`: run by machine_free's caller instead if the game's next frame
	// starts mid-picture (the tail's state is the game's to read as it starts, or to change)
	auto draw = [&](const std::function<void()> &tail) {
		bool done = false;
		auto once = [&] { if (!done) { done = true; tail(); } };
		gpu_parts *const parts = m_parts;
		m_picture_tail = once;
		if (m_replay_camera_probe) update_replay_camera();
		else smooth_screen_update(now);
		m_picture_tail = nullptr;
		once();
		m_parts = parts;
	};
	if (!m_video->smooth_frames) {
		m_replaying = false;
		m_replay_older = false;
		m_replay_extra = false;
		draw(drawn);
		return true;
	}
	if (m_logic[1].list.empty()) { draw(drawn); return true; }
	struct replay_history {
		logic_frame *frames;
		logic_frame &previous;
		std::optional<logic_frame> latest;
		~replay_history()
		{
			if (!latest) return;
			previous = std::move(frames[0]);
			frames[0] = std::move(frames[1]);
			frames[1] = std::move(*latest);
		}
	} history{m_logic, m_logic_prev, std::nullopt};
	// Rewind fractions can precede this snapshot's older endpoint. Blend the preceding
	// pair instead of clamping there; restore the immutable scene's histories after drawing.
	if (m_regions.replay_presentation && !m_logic_prev.list.empty() && !m_logic[0].list.empty()
		&& m_logic_prev.frame < m_logic[0].frame && m_logic[0].frame < m_logic[1].frame
		&& now < m_logic[0].frame + std::max(m_logic[1].frame - m_logic[0].frame, 2)) {
		history.latest.emplace(std::move(m_logic[1]));
		m_logic[1] = std::move(m_logic[0]);
		m_logic[0] = std::move(m_logic_prev);
		m_logic_prev = logic_frame{};
	}
	const logic_frame &a = m_logic[0], &b = m_logic[1];
	double alpha = 1;
	if (!a.list.empty() && b.frame > a.frame) {
		// the picture is a span behind (the newer list is in hand when the older one's moment has
		// passed), and never less than a game frame: two lists a frame apart (a scene's first, as it
		// is built) went at a frame behind, and the picture stood still a frame when the next list
		// came two later
		const double span = b.frame - a.frame, behind = std::max(span, 2.0);
		alpha = std::clamp((now - behind - a.frame) / span, 0.0, 1.0);
	}
	m_alpha = float(alpha);
	if (!m_redrawing) m_last_alpha = m_alpha;
	m_replaying = true;
	// (SWA: the pair's pairing follows the camera's move from the pair before it. Its first
	// picture, a scene's or a redraw's after a gap, came before that move was fitted: paired in
	// order, a cut, then the next picture of the same pair, the move fitted by then, wasn't one.
	// That move is fitted first.)
	if (m_video->separate_parts && !m_logic_prev.list.empty() && m_logic_prev.frame < a.frame && !a.list.empty()
		&& std::none_of(std::begin(m_cam_move), std::end(m_cam_move), [&](const cam_move &c) { return c.to == a.frame; }))
		blend_slots(m_logic_prev, a, 0.5);
	m_smooth_stats[0] = m_smooth_stats[1] = m_smooth_stats[2] = 0;
	blend_slots(a, b, alpha);
	// A cut can't be blended: the older view stays until the newer one's moment (as the blend
	// would), so the cut lands when the game's sky, written two frames later, changes too. It
	// stood still meanwhile, a game frame (4 refreshes at 120 Hz) at every camera cut; now it
	// carries on from the list before it as it was moving, easing to half speed at the cut, three
	// quarters of a list on at most (straight on, a fast camera swung into views the game never
	// showed).
	// An update the game skipped (a list with nothing moved, record_frame) carries on the same
	// way, the move before it eased out over it (half a list's move), and the list after starts
	// from there, catching up the rest: no stop, no lurch.
	const bool cut = m_blend_cut;
	if (!cut && a.still && a.frame == m_still_carried && alpha < 1 && b.move > 0) {
		alpha += (1 - alpha) * std::min(0.5, 0.5 * a.carried / b.move);
		blend_slots(a, b, alpha);
		m_alpha = float(alpha);
		if (!m_redrawing) m_last_alpha = m_alpha;
	}
	// (and carries on through it until the next list is in, a frame late at times)
	// (Into a cut, three quarters of a list on, slowing to half speed as the cut lands: eased to a
	// stop, the last refreshes before every cut stood still)
	m_replay_older = (cut && alpha < 1) || b.still;
	m_replay_extra = false;
	if (m_replay_older && !m_logic_prev.list.empty() && b.frame - a.frame == a.frame - m_logic_prev.frame) {
		const double c = std::min(alpha, 1.0);
		blend_slots(m_logic_prev, a, 1 + (cut ? c - 0.25 * c * c : 0.5 * (1 - (1 - c) * (1 - c))));
		m_replay_extra = !m_blend_cut;
		// (Carried on, the eye can pass where the game never put it: into a cut where the ship hit
		// a wall in the Super Star Destroyer's tunnels, the eye carried on through the wall, the
		// wall seen from behind and left out, a hole for a picture. Such a picture is the older list
		// as it is, as the arcade shows it.)
		if (m_replay_extra) {
			const view_t view = *m_view;
			const auto done = m_render_done;
			m_extra_crossed = false;
			m_probing = true;
			tgp_render(m_bitmap, m_bitmap.cliprect(), RENDER_BELOW_HUD);
			m_probing = false;
			m_render_done = done;
			*m_view = view;
			if (m_extra_crossed) m_replay_extra = false;
			m_extra_crossed = false;
		}
		if (!cut && m_replay_extra) m_still_carried = b.frame;   // (the list after it catches up from there)
	}
	m_blend_cut = cut;
	if (cut && b.frame != m_cut_frame) m_cut_frame = b.frame;
	// After a cut the game moves the sky into place over a few frames (at most 4): the picture
	// before the cut used to stay until it stopped jumping, a picture held for 2-7 refreshes at
	// every replay's camera cut; now the new view shows at once, its sky where it settles
	// (smooth_sky_shift).
	// (the camera's RAM has the new view from the cut's frame on; the scroll the game writes
	// follows it a frame later, mixed with the old view's, and lands one or two frames after that)
	// Where it lands is too far to move the sky to (the tile layer moves 24 pixels at most, a
	// panorama 160; a cut swings it hundreds, up or down too): the sky as the game has it, as the
	// arcade shows it. The picture before the cut used to stay instead, 1-9 refreshes at a replay's
	// cuts (up to 100 ms with the hold before the cut), mostly for views looking down at the floor
	// with no sky in them.
	m_sky_settling_now = false;
	if (!m_replay_older && m_cut_frame >= 0 && int(m_frame) - 1 <= m_cut_frame + 4) {
		const sky_sample &cur = m_sky_hist[(m_frame - 1) % SKY_HIST];
		m_sky_settling_now = cur.frame == int(m_frame) - 1 && (cur.lands_h != cur.h || cur.lands_v != cur.v) && sky_reaches(cur);
	}
	if (!m_redrawing) {
		// testing: where the 3D is in this picture, on average (the trace's check that each picture
		// lies between its neighbours: a picture blended from the wrong pair stands out)
		const logic_frame &l = m_replay_older ? a : b;
		const bool own = !m_replay_older || m_replay_extra;
		double sum[3] = { 0, 0, 0 };
		int n = 0;
		for (size_t i = 0; i < l.slots.size(); i++) {
			if (l.slots[i].polys.empty()) continue;
			const float *mt = own && i < m_blend_ok.size() && m_blend_ok[i] ? m_blend[i].data() : l.slots[i].mat;
			for (int k = 0; k < 3; k++) sum[k] += mt[9 + k];
			n++;
		}
		for (int k = 0; k < 3; k++) m_pic_place[k] = n ? float(sum[k] / n) : 0;
	}
	const auto render_done = m_render_done;     // emulation state: drawing again mustn't touch it
	const int quads = m_last_quads;
	gpu_parts *const parts = m_parts;
	if (parts && !m_video->separate_overlay_parts && m_logic[m_replay_older ? 0 : 1].above_hud) {
		// Parts cannot composite above-HUD objects. Choose the whole picture before drawing its 3D.
		m_parts = nullptr;
		m_parts_whole = true;
	}
	draw([&] {
		m_render_done = render_done;
		m_last_quads = quads;
		m_replaying = false;
		m_replay_older = false;
		m_replay_extra = false;
		drawn();
	});
	m_parts = parts;
	static const bool log = getenv("M1_LOG_SMOOTH") != nullptr;
	if (log && alpha < 1)
		fprintf(stderr, "R %.2f a=%.2f unmatched %d jumped %d blended %d\n", now, alpha, m_smooth_stats[0], m_smooth_stats[1], m_smooth_stats[2]);
	m_alpha = 1;
	return true;
}

// As a frame starts while the picture on screen is the current one: what it was drawn from, in
// case frames run on without a new picture shown (a scene change held, the hold after a cut) and
// it has to be drawn again (redraw, at new settings while paused). Every frame in play: about
// 300 KB copied (the tile graphics only when they changed).
void model1::keep_still()
{
	still_state &s = m_still;
	s.frame = m_frame;
	s.logic[0] = m_logic[0];
	s.logic[1] = m_logic[1];
	s.logic_prev = m_logic_prev;
	s.cut_frame = m_cut_frame;
	std::copy(std::begin(m_sky_hist), std::end(m_sky_hist), s.sky_hist);
	std::copy(std::begin(m_tile_slide_hist), std::end(m_tile_slide_hist), s.tile_slide_hist);
	s.tile_slides = m_tile_slides;
	s.tile_ram = m_tiles.tile_ram;
	if (s.char_gen != m_tiles.char_gen || s.char_ram.size() != m_tiles.char_ram.size()) {
		s.char_ram = m_tiles.char_ram;
		s.char_gen = m_tiles.char_gen;
	}
	std::copy(std::begin(m_pens), std::end(m_pens), s.pens.begin());
	s.palette = m_paletteram16_ram;
	s.color_xlat = m_color_xlat_ram;
	std::copy(std::begin(m_view->lightparams), std::end(m_view->lightparams), s.lightparams.begin());
	s.light = m_view->light;
	s.spec_enable = m_view->spec_enable;
	if (m_profile->camera_ram) memcpy(s.camera, &m_ram_b[*m_profile->camera_ram], 4);
	s.camera_wide = m_camera_wide;
	s.sky_now = m_sky_now; s.sky_last = m_sky_last;
	s.sky_base = m_sky_base; s.sky_last_tx0 = m_sky_last_tx0;
}

// Exchanges the kept state with the live one (twice: in to draw the kept moment, back out).
void model1::swap_still()
{
	still_state &s = m_still;
	std::swap(m_frame, s.frame);
	std::swap(m_logic[0], s.logic[0]);
	std::swap(m_logic[1], s.logic[1]);
	std::swap(m_logic_prev, s.logic_prev);
	std::swap(m_cut_frame, s.cut_frame);
	std::swap_ranges(std::begin(m_sky_hist), std::end(m_sky_hist), s.sky_hist);
	std::swap_ranges(std::begin(m_tile_slide_hist), std::end(m_tile_slide_hist), s.tile_slide_hist);
	m_tile_slides.swap(s.tile_slides);
	m_tiles.swap_rams(s.tile_ram, s.char_ram);
	m_tiles_updated = ~0ull;                         // decoded again from the RAMs now in place
	std::swap_ranges(std::begin(m_pens), std::end(m_pens), s.pens.begin());
	m_paletteram16_ram.swap(s.palette);
	m_color_xlat_ram.swap(s.color_xlat);
	m_paletteram16 = m_paletteram16_ram.data();
	m_color_xlat = m_color_xlat_ram.data();
	std::swap_ranges(std::begin(m_view->lightparams), std::end(m_view->lightparams), s.lightparams.begin());
	std::swap(m_view->light, s.light);
	std::swap(m_view->spec_enable, s.spec_enable);
	if (m_profile->camera_ram)
		std::swap_ranges(&m_ram_b[*m_profile->camera_ram], &m_ram_b[*m_profile->camera_ram + 4], s.camera);
	std::swap(m_camera_wide, s.camera_wide);
	std::swap(m_sky_now, s.sky_now); std::swap(m_sky_last, s.sky_last);
	std::swap(m_sky_base, s.sky_base); std::swap(m_sky_last_tx0, s.sky_last_tx0);
}

// The blended matrix of every slot in the newer list. Slots pair by position when the two lists
// have the same shape (most of a fight), else by the first object drawn in them. A picture where
// many slots jump is a camera cut: nothing is blended, so parts never come apart.
// The camera's move between two frames, fitted to the paired slots' places (rigid: a turn and a
// shift, least squares, the slots that don't follow it dropped and fitted again). A paired slot far
// off it (over 2% of its depth: paired with another copy of its model) is paired instead with the
// copy that follows the move, when one does; one that none follows, of a model with three or more
// copies in the frame (scenery, not a fighter's part, which moves by itself), is marked -2: drawn
// where the newer frame has it. VF2's (model2_smooth.cpp), here only for runs of copies that
// changed length. The number paired again.
int model1::repair_by_camera(const logic_frame &a, const logic_frame &b, std::vector<int> &pair, const std::vector<char> &changed_run)
{
	struct pt { double x, y, z; };
	auto first = [](const slot &sl) { return sl.polys.empty() ? 0u : sl.polys[0]; };
	// Foreground graphics move independently of the scene camera (the name-entry letters fall).
	const auto foreground = [&](size_t k) {
		return b.slots[k].above_hud || (pair[k] >= 0 && a.slots[pair[k]].above_hud);
	};
	// (SWA) Paired again first by the camera's last move, carried on: the Death Star's surface list
	// changes order as the camera crosses into the next cell, and pairing in order paired most of
	// it with other cells, a fit to those a move matching none (a cut that wasn't, or the cells
	// each blended off by its own error). Each slot pairs with the slot of its model that move
	// takes nearest to it, when one comes within 3% of its depth.
	const cam_move *pv = nullptr;
	double pv_scale = 1;
	if (m_video->separate_parts) {
		for (const cam_move &c : m_cam_move)
			if (c.fit && c.to <= a.frame && c.to >= a.frame - 4 && c.from < c.to && (!pv || c.to > pv->to)) pv = &c;
		if (pv) {
			const double scale = pv_scale = double(b.frame - a.frame) / (pv->to - pv->from);
			auto predicted = [&](const float *pa, const float *pb) {
				double d = 0;
				for (int r = 0; r < 3; r++) {
					const double o = pv->R[r][0] * pa[9] + pv->R[r][1] * pa[10] + pv->R[r][2] * pa[11] + pv->T[r] * scale - pb[9 + r];
					d += o * o;
				}
				return std::sqrt(d) / std::max({ std::fabs(double(pa[11])), std::fabs(double(pb[11])), 1.0 });
			};
			std::unordered_multimap<uint32_t, int> models;
			for (size_t o = 0; o < a.slots.size(); o++)
				if (!a.slots[o].polys.empty() && !a.slots[o].above_hud) models.emplace(first(a.slots[o]), int(o));
			for (size_t k = 0; k < pair.size(); k++) {
				if (b.slots[k].polys.empty() || foreground(k)) continue;
				const float *pb = b.slots[k].mat;
				double best_r = pair[k] >= 0 ? predicted(a.slots[pair[k]].mat, pb) : INFINITY;
				if (best_r <= 0.03) continue;
				int best = -1;
				const auto [from, to] = models.equal_range(first(b.slots[k]));
				for (auto it = from; it != to; ++it) {
					const double r = predicted(a.slots[it->second].mat, pb);
					if (r < best_r && r <= 0.03) best_r = r, best = it->second;
				}
				if (best >= 0) pair[k] = best;
			}
		}
	}
	std::vector<pt> P, Q;
	std::vector<int> K;
	// (SWA: a part held in view where the camera's last move would have carried it far rides with
	// the camera: the cockpit, its radar's blips and sights, two dozen parts near the eye in the
	// Super Star Destroyer's core approach. Fitted with the scaffold the camera flew under, the
	// one big still part there, they outnumbered it whenever the list lacked its flickering
	// beams: the fit was neither's, every part off it, a cut, the picture carried on past the
	// list, then stood a frame and leapt, every 4 lists. They blend by their own places.)
	std::vector<char> held(pair.size(), 0);
	for (size_t k = 0; k < pair.size() && pv; k++) {
		const int q = pair[k];
		if (q < 0 || b.slots[k].polys.empty() || first(a.slots[q]) != first(b.slots[k])) continue;
		const float *pa = a.slots[q].mat, *pb = b.slots[k].mat;
		double off = 0, stay = 0;
		for (int r = 0; r < 3; r++) {
			const double o = pv->R[r][0] * pa[9] + pv->R[r][1] * pa[10] + pv->R[r][2] * pa[11] + pv->T[r] * pv_scale - pa[9 + r];
			off += o * o, stay += (pb[9 + r] - pa[9 + r]) * (pb[9 + r] - pa[9 + r]);
		}
		const double depth = std::max(std::sqrt(double(pa[9]) * pa[9] + double(pa[10]) * pa[10] + double(pa[11]) * pa[11]), 1.0);
		held[k] = off > 0.09 * depth * depth && stay < 0.0625 * off;
	}
	for (size_t k = 0; k < pair.size(); k++) {
		const int q = pair[k];
		if (q < 0 || b.slots[k].polys.empty() || held[k] || foreground(k)) continue;
		const float *pa = a.slots[q].mat, *pb = b.slots[k].mat;
		P.push_back({ pa[9], pa[10], pa[11] });
		Q.push_back({ pb[9], pb[10], pb[11] });
		K.push_back(int(k));
	}
	if (P.empty()) return 0;
	// (SWA's Death Star surface: models that never move by themselves)
	std::vector<char> still(P.size());
	int n_still = 0;
	for (size_t i = 0; i < P.size(); i++) {
		const uint32_t f = first(b.slots[K[i]]);
		n_still += still[i] = m_video->still_model(f);
	}
	double R[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }, T[3] = {};
	std::vector<char> fits(P.size(), 1);
	std::vector<char> use(P.size(), 1);
	auto residual = [&](const pt &p, const pt &q) {
		double o[3];
		for (int r = 0; r < 3; r++) o[r] = R[r][0] * p.x + R[r][1] * p.y + R[r][2] * p.z + T[r];
		const double dx = o[0] - q.x, dy = o[1] - q.y, dz = o[2] - q.z;
		return std::sqrt(dx * dx + dy * dy + dz * dz) / std::max({ std::fabs(p.z), std::fabs(q.z), 1.0 });
	};
	std::vector<double> res(P.size());
	bool planar = false;
	// the best turn for the slots weighted: the orthonormal part of their covariance (Newton's
	// iteration for the polar decomposition), then the shift between the centres
	auto fit = [&](const std::vector<double> &w) {
		double cp[3] = {}, cq[3] = {}, H[3][3] = {}, C[3][3] = {}, n = 0;
		int used = 0;
		for (size_t i = 0; i < P.size(); i++)
			if (w[i] > 0) { cp[0] += w[i] * P[i].x; cp[1] += w[i] * P[i].y; cp[2] += w[i] * P[i].z; cq[0] += w[i] * Q[i].x; cq[1] += w[i] * Q[i].y; cq[2] += w[i] * Q[i].z; n += w[i]; used++; }
		if (used < 4) return false;
		for (int r = 0; r < 3; r++) cp[r] /= n, cq[r] /= n;
		for (size_t i = 0; i < P.size(); i++)
			if (w[i] > 0) {
				const double p[3] = { P[i].x - cp[0], P[i].y - cp[1], P[i].z - cp[2] }, q[3] = { Q[i].x - cq[0], Q[i].y - cq[1], Q[i].z - cq[2] };
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) H[r][c] += w[i] * q[r] * p[c], C[r][c] += w[i] * p[r] * p[c];
			}
		// (SWA's tunnel mouth: every part on the tunnel's axis, one line, and a turn about it fits
		// their places as well as any. The fit came out rolled half a turn, the camera's turn 2
		// degrees: each part blended from there, the tunnel spun, garbled, between the lists. The
		// roll about a line is the one the parts' own axes turn by, as a still model's do. The game
		// also re-turns the tunnel's symmetric cross-sections a quarter turn now and then, every part
		// at once: then the axes' roll is far off the camera's last move, and that move's roll is
		// taken. (The least turn, taken alone, dropped the camera's real roll: the tunnel stepped
		// round at each list.))
		auto settle = [&] {
			const double tr = C[0][0] + C[1][1] + C[2][2];
			if (!(tr > 0)) return;
			double u[3] = { 1, 1, 1 }, l = 0;
			for (int it = 0; it < 50; it++) {
				double v[3];
				for (int r = 0; r < 3; r++) v[r] = C[r][0] * u[0] + C[r][1] * u[1] + C[r][2] * u[2];
				l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
				if (!(l > 0)) return;
				for (int r = 0; r < 3; r++) u[r] = v[r] / l;
			}
			if (tr - l > 1e-4 * l) return;
			double v[3], hv = 0;   // (the line as the newer list has it: H u, its sign the places' order)
			for (int r = 0; r < 3; r++) v[r] = H[r][0] * u[0] + H[r][1] * u[1] + H[r][2] * u[2], hv += v[r] * v[r];
			hv = std::sqrt(hv);
			if (!(hv > 0)) return;
			for (double &x : v) x /= hv;
			{   // the least turn taking u onto v, the roll set below
				const double ax[3] = { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
				const double s = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]), c = u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
				if (c < 0) return;
				const double k[3] = { s > 1e-12 ? ax[0] / s : 0, s > 1e-12 ? ax[1] / s : 0, s > 1e-12 ? ax[2] / s : 0 };
				const double Kk[3][3] = { { 0, -k[2], k[1] }, { k[2], 0, -k[0] }, { -k[1], k[0], 0 } };
				for (int r = 0; r < 3; r++) for (int cc = 0; cc < 3; cc++) R[r][cc] = (r == cc ? c : 0) + s * Kk[r][cc] + (1 - c) * k[r] * k[cc];
			}
			const double Kx[3][3] = { { 0, -v[2], v[1] }, { v[2], 0, -v[0] }, { -v[1], v[0], 0 } };
			// the roll about v that takes R nearest to M: trace(M^T Rot(v, t) R) = A cos t + B sin t + const
			auto toward = [&](const double (&M)[3][3], double (&out)[3][3]) {
				double X[3][3], vXv = 0, B = 0;   // X = R M^T
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) X[r][c] = R[r][0] * M[c][0] + R[r][1] * M[c][1] + R[r][2] * M[c][2];
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) vXv += v[r] * X[r][c] * v[c], B += Kx[r][c] * X[c][r];
				const double t = std::atan2(B, X[0][0] + X[1][1] + X[2][2] - vXv), ct = std::cos(t), st = std::sin(t);
				double turn[3][3];
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) turn[r][c] = (r == c ? ct : 0) + st * Kx[r][c] + (1 - ct) * v[r] * v[c];
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) out[r][c] = turn[r][0] * R[0][c] + turn[r][1] * R[1][c] + turn[r][2] * R[2][c];
			};
			auto angle = [](const double (&X)[3][3], const double (&Y)[3][3]) {   // degrees between two turns
				double t = 0;
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) t += X[r][c] * Y[r][c];
				return std::acos(std::clamp((t - 1) / 2, -1.0, 1.0)) * 180 / M_PI;
			};
			// the turn most of the parts' own axes agree on
			std::vector<std::array<double, 9>> turns;
			for (size_t i = 0; i < P.size(); i++) {
				if (!(w[i] > 0) || first(a.slots[pair[K[i]]]) != first(b.slots[K[i]])) continue;
				const glm::dmat3 ra(glm::make_mat3(a.slots[pair[K[i]]].mat)), rb(glm::make_mat3(b.slots[K[i]].mat));
				if (std::fabs(glm::determinant(ra)) < 1e-12) continue;
				const glm::dmat3 t = rb * glm::inverse(ra), check = glm::transpose(t) * t;
				bool proper = std::fabs(glm::determinant(t) - 1) <= 0.001;
				for (int c = 0; c < 3 && proper; c++)
					for (int r = 0; r < 3; r++) proper &= std::fabs(check[c][r] - (c == r ? 1.0 : 0.0)) <= 0.001;
				if (!proper) continue;
				std::array<double, 9> m;
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) m[3 * r + c] = t[c][r];
				turns.push_back(m);
			}
			auto as = [](const std::array<double, 9> &m, double (&X)[3][3]) { for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) X[r][c] = m[3 * r + c]; };
			int best = -1, most = 0;
			for (size_t j = 0; j < turns.size(); j++) {
				double X[3][3], Y[3][3];
				as(turns[j], X);
				int n = 0;
				for (const auto &o : turns) as(o, Y), n += angle(X, Y) <= 1;
				if (n > most) most = n, best = int(j);
			}
			double out[3][3];
			const double I[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
			bool done = false;
			if (best >= 0 && most * 2 > int(turns.size())) {
				double X[3][3];
				as(turns[best], X);
				toward(X, out);
				// (only a roll the axes make about the line, near the camera's last move)
				const double off = pv ? angle(out, pv->R) : angle(out, I);
				done = angle(out, X) <= 1 && off <= (pv ? 10 : 15);
			}
			if (!done) toward(pv ? pv->R : I, out);
			memcpy(R, out, sizeof R);
			for (int r = 0; r < 3; r++) T[r] = cq[r] - (R[r][0] * cp[0] + R[r][1] * cp[1] + R[r][2] * cp[2]);
		};
		// (scaled to about 1 first: each step only halves a large singular value, and SWA's places,
		// tens of thousands of units, left it 13 after 30 steps, a "turn" that matched nothing: every
		// part off it by many times its depth, each list a cut, its attract unblended)
		double M[3][3], norm = 0;
		for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) norm += H[r][c] * H[r][c];
		if (!(norm > 0)) return false;
		norm = std::sqrt(norm / 3);
		for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) M[r][c] = H[r][c] / norm;
		if (!planar) {
			double Mn[3][3];
			memcpy(Mn, M, sizeof Mn);
			for (int it = 0; it < 60; it++) {
				const double det = Mn[0][0] * (Mn[1][1] * Mn[2][2] - Mn[1][2] * Mn[2][1]) - Mn[0][1] * (Mn[1][0] * Mn[2][2] - Mn[1][2] * Mn[2][0]) + Mn[0][2] * (Mn[1][0] * Mn[2][1] - Mn[1][1] * Mn[2][0]);
				if (std::fabs(det) < 1e-30) return false;
				double C[3][3];   // the inverse's transpose: cofactors / det
				C[0][0] = (Mn[1][1] * Mn[2][2] - Mn[1][2] * Mn[2][1]) / det; C[0][1] = (Mn[1][2] * Mn[2][0] - Mn[1][0] * Mn[2][2]) / det; C[0][2] = (Mn[1][0] * Mn[2][1] - Mn[1][1] * Mn[2][0]) / det;
				C[1][0] = (Mn[0][2] * Mn[2][1] - Mn[0][1] * Mn[2][2]) / det; C[1][1] = (Mn[0][0] * Mn[2][2] - Mn[0][2] * Mn[2][0]) / det; C[1][2] = (Mn[0][1] * Mn[2][0] - Mn[0][0] * Mn[2][1]) / det;
				C[2][0] = (Mn[0][1] * Mn[1][2] - Mn[0][2] * Mn[1][1]) / det; C[2][1] = (Mn[0][2] * Mn[1][0] - Mn[0][0] * Mn[1][2]) / det; C[2][2] = (Mn[0][0] * Mn[1][1] - Mn[0][1] * Mn[1][0]) / det;
				for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) Mn[r][c] = 0.5 * (Mn[r][c] + C[r][c]);
			}
			// (a proper turn: places in a plane, the Death Star's trench, fit its mirror image as
			// well, and the iteration came out at that: the cells' axes turned inside out by it,
			// their faces culled, the trench gone, black, for a picture. Nor one the iteration hadn't
			// settled on: Wing War's "Take control!" floor, 256 tiles in one sloping plane with a
			// plane and controls by them, left it a shear, a row 1.73 long, that fit the tiles'
			// places as well as the move did; each tile's matrix taken back by it lay 150 units off,
			// the floor jumping that far on every few lists and sliding back.)
			const double det = Mn[0][0] * (Mn[1][1] * Mn[2][2] - Mn[1][2] * Mn[2][1]) - Mn[0][1] * (Mn[1][0] * Mn[2][2] - Mn[1][2] * Mn[2][0]) + Mn[0][2] * (Mn[1][0] * Mn[2][1] - Mn[1][1] * Mn[2][0]);
			bool orthonormal = true;
			for (int r = 0; r < 3 && orthonormal; r++)
				for (int c = 0; c < 3; c++)
					orthonormal &= std::fabs(Mn[0][r] * Mn[0][c] + Mn[1][r] * Mn[1][c] + Mn[2][r] * Mn[2][c] - (r == c ? 1.0 : 0.0)) <= 1e-3;
			if (det > 0 && orthonormal) {
				memcpy(R, Mn, sizeof R);
				for (int r = 0; r < 3; r++) T[r] = cq[r] - (R[r][0] * cp[0] + R[r][1] * cp[1] + R[r][2] * cp[2]);
				settle();
				return true;
			}
		}
		{
			// (places nearly in a plane, the Death Star's surface: their covariance nearly singular,
			// the iteration above went off, or came out a mirror. Horn's quaternion, the largest
			// eigenvector of a 4x4, is the best proper turn however they lie.)
			const double (&S)[3][3] = M;   // S[b][a]: q's b by p's a
			double N[4][4] = {
				{ S[0][0] + S[1][1] + S[2][2], S[2][1] - S[1][2], S[0][2] - S[2][0], S[1][0] - S[0][1] },
				{ S[2][1] - S[1][2], S[0][0] - S[1][1] - S[2][2], S[1][0] + S[0][1], S[0][2] + S[2][0] },
				{ S[0][2] - S[2][0], S[1][0] + S[0][1], -S[0][0] + S[1][1] - S[2][2], S[2][1] + S[1][2] },
				{ S[1][0] - S[0][1], S[0][2] + S[2][0], S[2][1] + S[1][2], -S[0][0] - S[1][1] + S[2][2] } };
			double V[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
			for (int sweep = 0; sweep < 30; sweep++)   // (Jacobi's rotations)
				for (int i = 0; i < 3; i++)
					for (int j = i + 1; j < 4; j++) {
						if (std::fabs(N[i][j]) < 1e-15) continue;
						const double th = (N[j][j] - N[i][i]) / (2 * N[i][j]);
						const double t = (th >= 0 ? 1 : -1) / (std::fabs(th) + std::sqrt(th * th + 1));
						const double c = 1 / std::sqrt(t * t + 1), sn = t * c;
						for (int k = 0; k < 4; k++) {
							const double a = N[k][i], b = N[k][j];
							N[k][i] = c * a - sn * b, N[k][j] = sn * a + c * b;
						}
						for (int k = 0; k < 4; k++) {
							const double a = N[i][k], b = N[j][k];
							N[i][k] = c * a - sn * b, N[j][k] = sn * a + c * b;
						}
						for (int k = 0; k < 4; k++) {
							const double a = V[k][i], b = V[k][j];
							V[k][i] = c * a - sn * b, V[k][j] = sn * a + c * b;
						}
					}
			int e = 0;
			for (int i = 1; i < 4; i++) if (N[i][i] > N[e][e]) e = i;
			const double w = V[0][e], x = V[1][e], y = V[2][e], z = V[3][e];
			const double R_[3][3] = {
				{ 1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y) },
				{ 2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x) },
				{ 2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y) } };
			memcpy(R, R_, sizeof R);
			for (int r = 0; r < 3; r++) T[r] = cq[r] - (R[r][0] * cp[0] + R[r][1] * cp[1] + R[r][2] * cp[2]);
			settle();
			return true;
		}
	};
	// (SWA: started from the slots the camera's last move carries on. The surface's cells lie
	// nearly in a plane, and a few still paired with another copy of their model, a cell or two
	// along, steered the first fit off the rest: none came within 2% of it, the pair's cells each
	// unblended, drawn where the newer list has them beside cells blended a quarter of the way,
	// dark slabs across the surface for a picture.)
	auto robust = [&] {
		use = fits;
		if (pv) {
			memcpy(R, pv->R, sizeof R);
			for (int r = 0; r < 3; r++) T[r] = pv->T[r] * pv_scale;
			std::vector<char> carried(P.size());
			size_t n = 0;
			for (size_t i = 0; i < P.size(); i++) n += carried[i] = fits[i] && residual(P[i], Q[i]) <= 0.03;
			if (n >= 8) use = carried;
		}
		for (int pass = 0; pass < 3; pass++) {
			if (!fit(std::vector<double>(use.begin(), use.end()))) return false;
			std::vector<double> sorted;
			for (size_t i = 0; i < P.size(); i++) {
				res[i] = residual(P[i], Q[i]);
				if (fits[i]) sorted.push_back(res[i]);
			}
			std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
			const double med = sorted[sorted.size() / 2];
			for (size_t i = 0; i < P.size(); i++) use[i] = fits[i] && res[i] <= std::max(3 * med, 0.002);
		}
		return true;
	};
	auto still_on = [&] { int n = 0; for (size_t i = 0; i < P.size(); i++) n += still[i] && res[i] <= 0.02; return n; };
	// A few stationary parts at one origin (SWA's globe) cannot fit a camera from their places.
	// Their axes do determine it; fitting the moving ships instead invented cuts on the approach.
	auto stationary_axes = [&] {
		if (m_video->camera_anchors.empty()) return false;
		std::vector<char> anchors(P.size());
		for (size_t i = 0; i < P.size(); i++) {
			const uint32_t f = first(b.slots[K[i]]);
			anchors[i] = std::find(m_video->camera_anchors.begin(), m_video->camera_anchors.end(), first(a.slots[pair[K[i]]])) != m_video->camera_anchors.end() &&
				std::find(m_video->camera_anchors.begin(), m_video->camera_anchors.end(), f) != m_video->camera_anchors.end();
		}
		const auto found = std::find(anchors.begin(), anchors.end(), 1);
		if (found == anchors.end()) return false;
		const size_t at = size_t(found - anchors.begin());
		const float *ma = a.slots[pair[K[at]]].mat, *mb = b.slots[K[at]].mat;
		const glm::dmat3 ra(glm::make_mat3(ma)), rb(glm::make_mat3(mb));
		if (std::fabs(glm::determinant(ra)) < 1e-12) return false;
		const glm::dmat3 turn = rb * glm::inverse(ra);
		const glm::dmat3 check = glm::transpose(turn) * turn;
		if (std::fabs(glm::determinant(turn) - 1) > 0.001) return false;
		for (int c = 0; c < 3; c++)
			for (int r = 0; r < 3; r++)
				if (std::fabs(check[c][r] - (c == r ? 1.0 : 0.0)) > 0.001) return false;
		for (size_t i = 0; i < P.size(); i++)
			if (anchors[i] && (glm::length(glm::dvec3(P[i].x - P[at].x, P[i].y - P[at].y, P[i].z - P[at].z)) > 1 ||
				glm::length(glm::dvec3(Q[i].x - Q[at].x, Q[i].y - Q[at].y, Q[i].z - Q[at].z)) > 1)) return false;
		const glm::dvec3 shift = glm::dvec3(Q[at].x, Q[at].y, Q[at].z) - turn * glm::dvec3(P[at].x, P[at].y, P[at].z);
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) R[r][c] = turn[c][r];
			T[r] = shift[r];
		}
		for (size_t i = 0; i < P.size(); i++) res[i] = residual(P[i], Q[i]);
		use = anchors;
		return true;
	};
	const bool anchored = stationary_axes();
	if (!anchored && (P.size() < 8 || !robust())) return 0;
	if (n_still < 8 && !anchored) n_still = 0;
	// (SWA: fitted again to the Death Star's surface alone when most of it came off the fit. The
	// cockpit's frame, the ships and the far scenery, half the list, are off the camera's move; as
	// the camera crossed into the next cell, the surface's list in another order and a few cells
	// paired with the wrong copy, the fit came off the surface, or under half the slots on it: the
	// move was dropped, dozens of cells drawn unblended, the surface shaking through the cockpit's
	// run. Alone it isn't always better: in the trench, its cells' z crossing 0 beside the camera,
	// the few there steer it. The fit that carries more of the surface is kept.)
	if (!anchored && n_still >= 8 && still_on() * 2 <= n_still) {
		double R0[3][3], T0[3];
		memcpy(R0, R, sizeof R), memcpy(T0, T, sizeof T);
		const std::vector<double> res0 = res;
		const std::vector<char> use0 = use;
		const int on0 = still_on();
		fits = still, planar = true;
		if (!robust() || still_on() <= on0) memcpy(R, R0, sizeof R), memcpy(T, T0, sizeof T), res = res0, use = use0;
		fits.assign(P.size(), 1), planar = false;
	}
	// (SWA: the camera's turn as the still models' own axes give it. The fit above has their places
	// only, and a few far apart with ships among them steer its turn: at the Super Star Destroyer's
	// tunnel end, 18-22 parts, it was half a degree off, the red girders' far ends a few pixels from
	// where either list put them, every picture between the lists, and each list's own picture
	// jumped. A still model's axes turn exactly as the camera does; the turn that carries most of
	// them, with the shift they agree on, is kept if it carries as many as the fit did.)
	bool by_axes = false, axes_alone = false;
	if (!anchored) {
		int on0 = 0, n_axes = 0;
		for (size_t i = 0; i < P.size(); i++) on0 += still[i] && res[i] <= 0.02;
		for (size_t i = 0; i < P.size(); i++) n_axes += still[i] && first(a.slots[pair[K[i]]]) == first(b.slots[K[i]]);
		// (and when the fit kept none: in the core approach the scaffold is the one still part, and
		// the player's shots, chains of 8 segments flying off at 500 a list, outnumbered it: the fit
		// was theirs, a shift of a third of the scaffold's depth, a cut every other pair)
		const bool none_on = on0 == 0;
		double bR[3][3], bT[3];
		int best = 0;
		for (size_t j = 0; j < P.size() && n_axes; j++) {
			if (!still[j] || first(a.slots[pair[K[j]]]) != first(b.slots[K[j]])) continue;
			const glm::dmat3 ra(glm::make_mat3(a.slots[pair[K[j]]].mat)), rb(glm::make_mat3(b.slots[K[j]].mat));
			if (std::fabs(glm::determinant(ra)) < 1e-12) continue;
			const glm::dmat3 turn = rb * glm::inverse(ra), check = glm::transpose(turn) * turn;
			bool proper = std::fabs(glm::determinant(turn) - 1) <= 0.001;
			for (int c = 0; c < 3 && proper; c++)
				for (int r = 0; r < 3; r++) proper &= std::fabs(check[c][r] - (c == r ? 1.0 : 0.0)) <= 0.001;
			if (!proper) continue;
			double tR[3][3], tT[3] = {};
			for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) tR[r][c] = turn[c][r];
			const auto shifted = [&](size_t i, int r) { return (&Q[i].x)[r] - (tR[r][0] * P[i].x + tR[r][1] * P[i].y + tR[r][2] * P[i].z); };
			for (int r = 0; r < 3; r++) tT[r] = shifted(j, r);
			int n = 0;
			double sum[3] = {};
			for (size_t i = 0; i < P.size(); i++) {
				if (!still[i]) continue;
				double o[3];
				for (int r = 0; r < 3; r++) o[r] = shifted(i, r) - tT[r];
				const double d = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) / std::max({ std::fabs(P[i].z), std::fabs(Q[i].z), 1.0 });
				if (d <= 0.002) { n++; for (int r = 0; r < 3; r++) sum[r] += shifted(i, r); }
			}
			if (n > best) {
				best = n;
				memcpy(bR, tR, sizeof bR);
				for (int r = 0; r < 3; r++) bT[r] = sum[r] / n;
			}
		}
		if (best && best >= on0 && (!none_on || best * 2 > n_axes)) {
			memcpy(R, bR, sizeof R), memcpy(T, bT, sizeof T);
			by_axes = true;
			for (size_t i = 0; i < P.size(); i++) res[i] = residual(P[i], Q[i]);
			if (none_on) {
				axes_alone = true;
				for (size_t i = 0; i < P.size(); i++) use[i] = still[i] && res[i] <= 0.002;
			}
		}
	}
	// A cut the parts' moves miss: the camera's own move in a frame, a turn of over 15 degrees or a
	// shift of over 8.5% of the scenery's depth (a game's fastest swing, a knockdown's, turns it 11
	// degrees and shifts it 7.7%). The parts mostly stay close (a cut to the same fighters from
	// another side: TIME OVER's far view to the one from above), and blending them drew views
	// between the two that the game never showed. Close in (the attract's last move, a replay's
	// camera swung in to the fighters) the scenery's depth is small: an ordinary swing passed 8.5%
	// pair after pair, and the close-up went unblended, stepping at the game's 30 a second while
	// the counter said 120. So a shift of 8.5-25% is a cut only out of a still camera (the last
	// pair's under 3%: a fight's camera speeding up from 4-6% to 10% was taken for one) and unlike
	// the last pair's (about as far, the same way: a swing carrying on); over 25%, or a turn over
	// 15 degrees, always. (Attract, 6000 frames: every cut was over 25% or 15 degrees, every swing
	// taken for one under 17%.)
	{
		const double tr = std::clamp((R[0][0] + R[1][1] + R[2][2] - 1) / 2, -1.0, 1.0);
		double mv = 0, dp = 0, d[3] = {};
		int n = 0;
		for (size_t i = 0; i < P.size(); i++)
			if (use[i]) {
				mv += std::sqrt((Q[i].x - P[i].x) * (Q[i].x - P[i].x) + (Q[i].y - P[i].y) * (Q[i].y - P[i].y) + (Q[i].z - P[i].z) * (Q[i].z - P[i].z));
				// (by its distance when a few stationary parts alone give the move: the scaffold's
				// origin crossed the camera's plane 19500 units overhead, its z a few hundred)
				dp += anchored || axes_alone ? std::max(std::sqrt(P[i].x * P[i].x + P[i].y * P[i].y + P[i].z * P[i].z), 1.0)
					: std::max(std::fabs(P[i].z), 1.0);
				d[0] += Q[i].x - P[i].x; d[1] += Q[i].y - P[i].y; d[2] += Q[i].z - P[i].z; n++;
			}
		const double turn = std::acos(tr) * 180 / M_PI;
		if (n) for (double &v : d) v /= n;
		// (pairs can come out of order, the next frame's run ahead while the screen waits: the last
		// pair's move is the one that ended at this pair's older list)
		cam_move *slot = nullptr;
		for (cam_move &c : m_cam_move) if (c.to == b.frame) slot = &c;
		if (!slot) { slot = &m_cam_move[m_cam_move_next]; m_cam_move_next = (m_cam_move_next + 1) % int(std::size(m_cam_move)); }
		const double ratio = dp > 0 ? mv / dp : 0;
		*slot = { a.frame, b.frame, { d[0], d[1], d[2] }, turn, ratio };
		static const cam_move none;
		const cam_move *found = &none;
		for (const cam_move &c : m_cam_move)   // (that one, else the latest a few frames before it)
			if (c.to <= a.frame && c.to >= a.frame - 4 && c.to < b.frame && (found == &none || c.to > found->to)) found = &c;
		const cam_move &pv = *found;
		const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), plen = std::sqrt(pv.d[0] * pv.d[0] + pv.d[1] * pv.d[1] + pv.d[2] * pv.d[2]);
		const double diff = std::sqrt((d[0] - pv.d[0]) * (d[0] - pv.d[0]) + (d[1] - pv.d[1]) * (d[1] - pv.d[1]) + (d[2] - pv.d[2]) * (d[2] - pv.d[2]));
		const bool known = found != &none;
		const bool swing = known && n && diff < 0.5 * std::max(len, plen) && turn < 2 * pv.turn + 3;
		const bool moving = known && pv.ratio > 0.03;
		// (a turn the parts' places fit that their own axes didn't make: close in on a throw the
		// fighters' parts are most of the list, and the thrown one's swing over fit as a turn of
		// the camera's, 21 degrees, while the stage and the thrower kept theirs. The camera's turn
		// turns every part's axes with it, the fighters' too in a frame or two. A fit turned over
		// 5 degrees that the axes didn't follow isn't the camera's: nor is its move.)
		bool turned_all = true;
		if (turn > 5) {
			int with[2] = { 0, 0 }, n_axes = 0;
			for (size_t i = 0; i < P.size(); i++) {
				const float *ma = a.slots[pair[K[i]]].mat, *mb = b.slots[K[i]].mat;
				n_axes++;
				for (int conv = 0; conv < 2; conv++) {
					bool ok = true;
					for (int c = 0; c < 3 && ok; c++) {
						// (the axes as the triples or as the columns of the matrix: whichever the camera's turn turns)
						double u[3], v[3], w[3] = {};
						for (int r = 0; r < 3; r++) { u[r] = conv ? ma[3 * r + c] : ma[3 * c + r]; v[r] = conv ? mb[3 * r + c] : mb[3 * c + r]; }
						for (int r = 0; r < 3; r++) w[r] = R[r][0] * u[0] + R[r][1] * u[1] + R[r][2] * u[2];
						const double lw = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), lv = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
						ok = lw > 0 && lv > 0 && (w[0] * v[0] + w[1] * v[1] + w[2] * v[2]) > 0.985 * lw * lv;   // (within 10 degrees)
					}
					with[conv] += ok;
				}
			}
			turned_all = std::max(with[0], with[1]) * 2 > n_axes;
		}
		m_camera_cut = (turn > 15 && turned_all) || ratio > 0.25 || (ratio > 0.085 && !swing && !moving && turned_all);
		m_camera_sure = known && !m_camera_cut;
		for (size_t i = 0; i < P.size(); i++) m_cam_res[K[i]] = float(res[i]);
		// (a fit most of the paired slots follow carries on to the next pair's)
		int inliers = 0;
		for (size_t i = 0; i < P.size(); i++) inliers += res[i] <= 0.02;
		slot->fit = !m_camera_cut && (inliers * 2 > int(P.size()) || (n_still && still_on() * 2 > n_still));
		memcpy(slot->R, R, sizeof R);
		memcpy(slot->T, T, sizeof T);
	}
	int repaired = 0;
	// (SWA: the Death Star's surface is a list of cells round the camera, in an order that changes
	// as the camera crosses into the next cell: the pairing in order left dozens of them unpaired or
	// paired with another cell, each drawn where the newer list has it while the cells beside it
	// were blended, seams and slabs across the trench in the pictures between. Each such slot is
	// paired with the slot of its model the camera's move carries onto it; one none does (a cell
	// come into the list) is moved with the camera, as scenery: pair -3, m_cam_older.)
	if (m_video->separate_parts && m_camera_sure) {
		// (fitted again by the scenery on it, each by its error over its depth: the far scenery,
		// tens of thousands of units out, steered the fit, and the cells beside the camera came
		// off it by 1-2%, drawn from places a crack apart from their neighbours')
		// (Only a fit that keeps them: in the trench the places' z isn't their depth, crossing 0
		// beside the camera, and the few slots there steered it off every other, none left on it.
		// A fit most slots are off isn't the camera's move: the trench's walls, cells of a few
		// models repeating, fit a move one cell along, and moved by it the walls were blended across
		// a cell and more, a wall missing or a grey slab across the screen.)
		// (Not when the still models' own axes gave the move: it carries them exactly, and the
		// weighted places turned it off them again, the tunnel's girders by half a degree.)
		auto on_it = [&] { int n = 0; for (double r : res) n += r <= 0.02; return n; };
		const int kept = on_it();
		std::vector<double> w(P.size());
		for (size_t i = 0; i < P.size(); i++) {
			const double depth = std::max({ std::fabs(P[i].z), std::fabs(Q[i].z), 200.0 });
			w[i] = res[i] <= 0.02 ? 1 / (depth * depth) : 0;
		}
		const std::vector<double> first_res = res;
		double first_R[3][3], first_T[3];
		memcpy(first_R, R, sizeof R), memcpy(first_T, T, sizeof T);
		if (!anchored && !by_axes && fit(w)) {
			for (size_t i = 0; i < P.size(); i++) res[i] = residual(P[i], Q[i]);
			if (on_it() < kept) res = first_res, memcpy(R, first_R, sizeof R), memcpy(T, first_T, sizeof T);
		}
		for (size_t i = 0; i < P.size(); i++) m_cam_res[K[i]] = float(res[i]);
		if (on_it() * 2 <= int(P.size()) && !(n_still && still_on() * 2 > n_still)) {
			for (cam_move &c : m_cam_move)
				if (c.from == a.frame && c.to == b.frame) c.res = m_cam_res;
			return 0;
		}
		std::unordered_set<uint32_t> scenery;   // (models with a copy the camera's move carries)
		for (size_t k = 0; k < b.slots.size(); k++)
			if (!b.slots[k].polys.empty() && pair[k] >= 0 && m_cam_res[k] >= 0 && m_cam_res[k] <= 0.01f) scenery.insert(first(b.slots[k]));
		// the older matrix the camera's move takes onto the newer one: turn^T (newer - shift)
		if (m_cam_older.size() < b.slots.size()) m_cam_older.resize(b.slots.size());
		auto by_camera = [&](size_t k) {
			const float *pb = b.slots[k].mat;
			auto &pa = m_cam_older[k];
			for (int c = 0; c < 4; c++) {
				double v[3];
				for (int r = 0; r < 3; r++) v[r] = pb[3 * c + r] - (c == 3 ? T[r] : 0);
				for (int r = 0; r < 3; r++) pa[3 * c + r] = float(R[0][r] * v[0] + R[1][r] * v[1] + R[2][r] * v[2]);
			}
		};
		// (each older slot's error off the camera's move the pair before, as it ended)
		const std::vector<float> *before = nullptr;
		for (const cam_move &c : m_cam_move)
			if (c.to == a.frame && c.res.size() == a.slots.size()) before = &c.res;
		// (an older slot off the camera's move the pair before, or not known to be on it)
		auto moving = [&](size_t o) { return !before || o >= before->size() || (*before)[o] < 0 || (*before)[o] > 0.05f; };
		std::vector<char> claimed;      // (older slots paired, made when a ship's copy is looked for)
		std::vector<size_t> ship;       // (ships moved with the camera all the same: none of their model near)
		for (size_t k = 0; k < b.slots.size(); k++) {
			if (b.slots[k].polys.empty() || held[k] || foreground(k)) continue;
			const uint32_t f = first(b.slots[k]);
			// With an exact stationary reference, a paired ship keeps its own motion, however
			// close it is to the camera's. The launch X-wing otherwise slid back each list.
			if (anchored && pair[k] >= 0 && !m_video->still_model(f) && first(a.slots[pair[k]]) == f) {
				m_cam_res[k] = -1;
				m_ship[k] = 1;
				continue;
			}
			if (pair[k] >= 0 && m_cam_res[k] >= 0 && m_cam_res[k] <= 0.02f) {
				by_camera(k);
				// (the fit is by places: a part turning about its own, Wing War's planes spinning on
				// the match screen, sat on the move, and blended from the camera's older pose of it
				// its own turn was lost, the plane held a list and then jumped 22 degrees. Turned off
				// the camera's move by its own (over 5 degrees), it is blended by its own pair.)
				const float *po = a.slots[pair[k]].mat, *pc = m_cam_older[k].data();
				bool own = false;
				for (int c = 0; c < 9 && !own; c += 3) {
					const float lo = po[c] * po[c] + po[c + 1] * po[c + 1] + po[c + 2] * po[c + 2];
					const float lc = pc[c] * pc[c] + pc[c + 1] * pc[c + 1] + pc[c + 2] * pc[c + 2];
					const float dot = po[c] * pc[c] + po[c + 1] * pc[c + 1] + po[c + 2] * pc[c + 2];
					own = lo > 1e-12f && lc > 1e-12f && dot < 0.996f * std::sqrt(lo * lc);
				}
				if (own) m_cam_res[k] = -1;
				// (nor a part the game held in place, the match screen's letters, while the
				// background panned: carried by the pan's move, a list's 0.15 units at 55 deep,
				// they drifted with it and snapped back at each list, shaking.)
				const float *pb = b.slots[k].mat;
				const float depth = std::max(std::sqrt(pb[9] * pb[9] + pb[10] * pb[10] + pb[11] * pb[11]), 1.0f);
				const float stay = std::hypot(pb[9] - po[9], pb[10] - po[10], pb[11] - po[11]);
				const float carried = std::hypot(pc[9] - po[9], pc[10] - po[10], pc[11] - po[11]);
				if (stay <= 1e-4f * depth && carried > 1e-3f * depth) m_cam_res[k] = -1;
				continue;
			}
			const float *pb = b.slots[k].mat;
			const pt q{ pb[9], pb[10], pb[11] };
			int best = -1;
			double bres = pair[k] >= 0 ? std::min(m_cam_res[k] * 0.25, 0.01) : 0.01;
			for (size_t o = 0; o < a.slots.size(); o++)
				if (first(a.slots[o]) == f && int(o) != pair[k] && !a.slots[o].above_hud) {
					const float *pa = a.slots[o].mat;
					const double r = residual({ pa[9], pa[10], pa[11] }, q);
					if (r < bres) bres = r, best = int(o);
				}
			if (best >= 0) {
				pair[k] = best, m_cam_res[k] = float(bres), repaired++;
				if (!claimed.empty()) claimed[best] = 1;
				by_camera(k);
				continue;
			}
			// (a model that never moves by itself, the Death Star's surface, with no copy the camera's
			// move carries onto it: a cell come into the list, or the next one along at a finer model.
			// Paired as a ship with a copy of its model gone from the list, a cell or more away (cells
			// of a model repeat, 2048 and 4096 apart), it was blended across from there, the trench's
			// rim and the surface changing shape for a picture, all through the run. Moved with the
			// camera, every cell is moved by the one move and none parts from its neighbours.)
			if (m_video->still_model(f)) {
				by_camera(k);
				pair[k] = -3, m_cam_res[k] = 0, repaired++;
				continue;
			}
			// (its own model, blending: a ship, moving by itself. One that jumps, moving over 60% of
			// its depth, is another copy of the model, a cell that left the list, or a shot drawn at
			// the newer place anyway: moved with the camera, it lands on that place all the same. So
			// is one off the camera's move whose model has copies on it: the cells' models repeat. And
			// one whose older copy the camera's move carried the pair before: scenery doesn't set
			// off. That was another cell of its model a cell along, the newer one a finer model in
			// the older one's place, the cells nearing the camera (5 polygons to 77-1269) as it
			// crossed into the next: blended over from there, a slab swept across the surface.)
			const float was = before && pair[k] >= 0 ? (*before)[pair[k]] : -1;
			const bool set_off = was >= 0 && was <= 0.02f && m_cam_res[k] > 0.05f;
			if (pair[k] >= 0 && first(a.slots[pair[k]]) == f && !(m_cam_res[k] > 0.05f && scenery.count(f)) && !set_off) {
				const float *pa = a.slots[pair[k]].mat;
				const double dx = pb[9] - pa[9], dy = pb[10] - pa[10], dz = pb[11] - pa[11];
				const double depth = eye_distance(pa, pb);
				if (dx * dx + dy * dy + dz * dz <= 0.36 * depth * depth) continue;
			}
			// (a model with no copy on the camera's move is a ship, moving by itself: a TIE fighter
			// whose parts came in another order, the X-wing ahead. Moved with the camera, as scenery,
			// it was drawn from where the camera's move put it, a TIE closing on the camera from
			// nearer still, each list's pictures sliding back and then jumping on, copies left
			// behind. Paired with the nearest copy of its model, it blends from its own older place:
			// up to its depth away, a TIE passing the camera moving 70% of its depth in a list. A
			// model with copies on the camera's move pairs only with a copy that was off it the pair
			// before, moving by itself too: the TIEs flying alongside the camera are on its move.)
			const bool on_move = scenery.count(f) > 0;
			if (!on_move || before) {
				if (claimed.empty()) {
					claimed.assign(a.slots.size(), 0);
					for (size_t j = 0; j < b.slots.size(); j++)
						if (pair[j] >= 0 && size_t(pair[j]) < claimed.size() && j != k) claimed[pair[j]] = 1;
				}
				int near = -1;
				double nd = 0;
				for (size_t o = 0; o < a.slots.size(); o++) {
					if ((claimed[o] && int(o) != pair[k]) || first(a.slots[o]) != f || a.slots[o].above_hud) continue;
					if (on_move && !(o < before->size() && (*before)[o] > 0.05f)) continue;
					const float *pa = a.slots[o].mat;
					// (nor one the camera's move carried the pair before that's far off it now: scenery
					// doesn't set off. A surface cell a cell along, 30% of its depth off, was paired as a
					// ship and swept across the dark polygon under the surface, a slab for a picture.)
					if (!moving(o) && residual({ pa[9], pa[10], pa[11] }, q) > 0.2) continue;
					const double dx = pb[9] - pa[9], dy = pb[10] - pa[10], dz = pb[11] - pa[11];
					const double depth = eye_distance(pa, pb);
					const double d = dx * dx + dy * dy + dz * dz;
					if (d > (moving(o) ? 0.64 : 0.36) * depth * depth || (near >= 0 && d >= nd)) continue;
					near = int(o), nd = d;
				}
				// (or its own older slot, another model of a ship: the X-wing's models take turns)
				if (near < 0 && !on_move && pair[k] >= 0 && moving(pair[k]) && !scenery.count(first(a.slots[pair[k]]))) {
					const float *pa = a.slots[pair[k]].mat;
					const double dx = pb[9] - pa[9], dy = pb[10] - pa[10], dz = pb[11] - pa[11];
					const double depth = eye_distance(pa, pb);
					if (dx * dx + dy * dy + dz * dz <= 0.64 * depth * depth) near = pair[k];
				}
				if (near >= 0) {
					if (near != pair[k]) repaired++;
					pair[k] = near, claimed[near] = 1, m_ship[k] = 1;
					m_cam_res[k] = std::max(m_cam_res[k], 0.05f);   // (not one the camera's move carries)
					continue;
				}
				if (!on_move) ship.push_back(k);
			}
			by_camera(k);
			pair[k] = -3, m_cam_res[k] = 0, repaired++;
		}
		// (a ship's part with no older copy, a TIE's wings as it nears and its model gets finer, moves
		// with the nearest of the ship's parts paired, one model each, that moved by itself the pair
		// before too, at about its depth and within a fighter's span (400). Moved with the camera,
		// the wings closed on it from nearer still, filling the screen. Surface cells have many
		// models, or none moving near them: a far shot's neighbours, dragged along, tore the surface.)
		for (size_t k : ship) {
			const float *pk = b.slots[k].mat;
			if (b.slots[k].polys.size() != 1 || !before) continue;
			int near = -1;
			double nd = 0;
			for (size_t j = 0; j < b.slots.size(); j++) {
				if (pair[j] < 0 || b.slots[j].polys.size() != 1 || !(m_cam_res[j] > 0.05f) || scenery.count(first(b.slots[j]))) continue;
				if (size_t(pair[j]) >= before->size() || !((*before)[pair[j]] > 0.05f)) continue;
				const float *pj = b.slots[j].mat;
				const double z = std::min(std::fabs(pk[11]), std::fabs(pj[11]));
				const double dx = pk[9] - pj[9], dy = pk[10] - pj[10], dz = pk[11] - pj[11];
				const double d = dx * dx + dy * dy + dz * dz;
				if (std::fabs(dz) <= 0.5 * z && d <= std::min(2.25 * z * z, 400.0 * 400.0) && (near < 0 || d < nd)) near = int(j), nd = d;
			}
			if (near < 0) continue;
			// (its shift only: the part leading may be another model, turned and sized its own way)
			const float *A = a.slots[pair[near]].mat, *B = b.slots[near].mat;
			auto &pa = m_cam_older[k];
			for (int r = 0; r < 12; r++) pa[r] = pk[r] + (r >= 9 ? A[r] - B[r] : 0);
			m_ship[k] = 1;
		}
		std::vector<float> ended = m_cam_res;
		// (a ship moved with the camera wasn't on its move: the next pair's slot isn't set off from it)
		for (size_t k : ship) ended[k] = -1;
		for (cam_move &c : m_cam_move)
			if (c.from == a.frame && c.to == b.frame) c.res = ended;
		m_cam_carried = true;
		return repaired;
	}
	for (size_t i = 0; i < P.size(); i++) {
		const int k = K[i];
		// (only in a run of copies that changed length: VF1's fighters have parts in threes and
		// sixes, a hand's fingers, which move by themselves and pair right in order)
		if (res[i] <= 0.02 || !changed_run[k]) continue;
		const uint32_t f = first(b.slots[k]);
		int best = -1;
		double bres = std::min(res[i] * 0.25, 0.01);
		for (size_t q = 0; q < a.slots.size(); q++)
			if (first(a.slots[q]) == f && int(q) != pair[k]) {
				const float *pa = a.slots[q].mat;
				const double r = residual({ pa[9], pa[10], pa[11] }, Q[i]);
				if (r < bres) bres = r, best = int(q);
			}
		if (best >= 0) pair[k] = best, repaired++;
		else if (res[i] > 0.06) {
			int same = 0;
			for (const auto &o : b.slots) same += first(o) == f;
			if (same >= 3) pair[k] = -2, repaired++;
		}
	}
	return repaired;
}

// A part that turned far between two lists (a strand swinging over, a fast limb): its axes blended
// straight from one to the other shrink towards nothing (half way between two turned 90 degrees
// apart, 0.71 of their length; 180 apart, none), the strand drawn a pixel wide. Turned past 25
// degrees on any axis, its turn is blended as a turn and its axes' lengths as lengths.
static bool swung(const float *pa, const float *pb)
{
	for (int r = 0; r < 9; r += 3) {
		const float la = pa[r] * pa[r] + pa[r + 1] * pa[r + 1] + pa[r + 2] * pa[r + 2];
		const float lb = pb[r] * pb[r] + pb[r + 1] * pb[r + 1] + pb[r + 2] * pb[r + 2];
		const float dot = pa[r] * pb[r] + pa[r + 1] * pb[r + 1] + pa[r + 2] * pb[r + 2];
		if (la > 0 && lb > 0 && dot < 0.906f * std::sqrt(la * lb)) return true;
	}
	return false;
}
// (a matrix's turn and what's left, M = R P: R the nearest turn (its polar part, by averaging it
// with its inverse's transpose), P = R^T M its stretch, however the model's parts are scaled; the
// turn blended as a turn, the stretch straight)
static glm::mat3 polar_turn(glm::mat3 m)
{
	for (int it = 0; it < 20; it++) {
		const float d = glm::determinant(m);
		if (std::fabs(d) < 1e-12f) break;
		m = 0.5f * (m + glm::transpose(glm::inverse(m)));
	}
	return m;
}
static void turn_blend(const float *pa, const float *pb, double alpha, float *out)
{
	const glm::mat3 ma(pa[0], pa[1], pa[2], pa[3], pa[4], pa[5], pa[6], pa[7], pa[8]);
	const glm::mat3 mb(pb[0], pb[1], pb[2], pb[3], pb[4], pb[5], pb[6], pb[7], pb[8]);
	// (only a solid part: a shadow is its fighter pressed flat onto the floor, its axes far from a
	// turn's; taken for one it turned up off the floor)
	auto solid = [](const glm::mat3 &m) {
		const float v = glm::length(m[0]) * glm::length(m[1]) * glm::length(m[2]);
		return v > 0 && std::fabs(glm::determinant(m)) > 0.5f * v;
	};
	if (!solid(ma) || !solid(mb)) return;
	glm::mat3 ra = polar_turn(ma), rb = polar_turn(mb);
	const float da = glm::determinant(ra), db = glm::determinant(rb);
	// (one mirrored and the other not: no turn goes between them, every blend passes through flat;
	// the nearer one's axes as they are. Both mirrored: their turns with an axis flipped)
	if (da * db <= 0) {
		const float *near = alpha < 0.5 ? pa : pb;
		for (int k = 0; k < 9; k++) out[k] = near[k];
		return;
	}
	if (da < 0) { ra[2] = -ra[2]; rb[2] = -rb[2]; }
	const glm::mat3 sa = glm::transpose(ra) * ma, sb = glm::transpose(rb) * mb;
	const glm::quat qa = glm::normalize(glm::quat_cast(ra)), qb = glm::normalize(glm::quat_cast(rb));
	const glm::mat3 m = glm::mat3_cast(glm::slerp(qa, qb, float(alpha))) * (sa + (sb - sa) * float(alpha));
	for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) out[3 * c + r] = m[c][r];
}

// A rigid part's move from one list to the next taken as one motion, a turn about a line and a
// slide along it, and that motion's fraction (or, past 1, more of it) applied to the older place.
// Lerped, a big model turning by the camera (the Tantive IV's hull, its origin thousands of units
// from the part on screen) swung its near side across the view; carried on with the newer turn
// kept, by hundreds of units off it. False when the part isn't rigid (its stretch changed).
static bool rigid_blend(const float *pa, const float *pb, double alpha, float *out)
{
	const glm::mat3 ma(pa[0], pa[1], pa[2], pa[3], pa[4], pa[5], pa[6], pa[7], pa[8]);
	const glm::mat3 mb(pb[0], pb[1], pb[2], pb[3], pb[4], pb[5], pb[6], pb[7], pb[8]);
	const glm::mat3 ra = polar_turn(ma), rb = polar_turn(mb);
	const float da = glm::determinant(ra), db = glm::determinant(rb);
	if (std::fabs(std::fabs(da) - 1) > 0.01f || std::fabs(std::fabs(db) - 1) > 0.01f || da * db <= 0) return false;
	const glm::mat3 sa = glm::transpose(ra) * ma, sb = glm::transpose(rb) * mb;
	for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++)
		if (std::fabs(sa[c][r] - sb[c][r]) > 0.01f * (1 + std::fabs(sa[c][r]))) return false;
	const glm::dmat3 rd = glm::dmat3(rb) * glm::transpose(glm::dmat3(ra));
	const glm::dvec3 ta(pa[9], pa[10], pa[11]), tb(pb[9], pb[10], pb[11]);
	const glm::dvec3 td = tb - rd * ta;
	glm::dquat q = glm::normalize(glm::quat_cast(rd));
	if (q.w < 0) q = -q;
	const double half = std::acos(std::clamp(q.w, -1.0, 1.0));
	glm::dmat3 rs(1.0);
	glm::dvec3 t;
	if (half < 1e-5) t = ta + alpha * td;
	else {
		const glm::dvec3 u = glm::normalize(glm::dvec3(q.x, q.y, q.z));
		const glm::dvec3 par = glm::dot(u, td) * u, perp = td - par;
		const glm::dvec3 c = 0.5 * (perp + glm::cross(u, perp) / std::tan(half));   // a point on the turn's line
		rs = glm::mat3_cast(glm::angleAxis(2 * half * alpha, u));
		t = rs * (ta - c) + c + alpha * par;
	}
	const glm::dmat3 m = rs * glm::dmat3(ma);
	for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) out[3 * c + r] = float(m[c][r]);
	for (int r = 0; r < 3; r++) out[9 + r] = float(t[r]);
	return true;
}

// Keyed extras (renderer-only copies, their transforms relative to their slot's matrix) of each
// blended slot, paired with the nearest of the same key in the older list's slot. SWA's Full
// copies hang on the stars' matrix, the camera's turn alone: blending only that, the copies moved
// with the camera's turn but not its flight, a step each game frame. A copy that moved over 60% of
// its distance (the game moving its object a period on, a different copy) isn't paired.
void model1::pair_extras(const logic_frame &a, const logic_frame &b, const std::vector<int> &pair)
{
	std::unordered_multimap<uint64_t, int> older;
	std::unordered_multimap<uint32_t, int> same_model;
	for (size_t i = 0; i < b.slots.size(); i++) {
		if (!m_blend_ok[i] || pair[i] < 0) continue;
		const auto &to = b.slots[i].extra, &from = a.slots[pair[i]].extra;
		if (to.empty() || from.empty()) continue;
		older.clear();
		same_model.clear();
		for (size_t k = 0; k < from.size(); k++)
			if (from[k].key && from[k].transform) older.emplace(from[k].key, int(k)), same_model.emplace(from[k].polygon, int(k));
		if (older.empty()) continue;
		auto &pairs = m_extra_pair[i];
		pairs.assign(to.size(), -1);
		for (size_t k = 0; k < to.size(); k++) {
			if (!to[k].key || !to[k].transform) continue;
			const auto &tb = *to[k].transform;
			const glm::vec3 vb(tb[9], tb[10], tb[11]);
			float best = INFINITY;
			const auto [first, last] = older.equal_range(to[k].key);
			for (auto it = first; it != last; ++it) {
				const auto &ta = *from[it->second].transform;
				const glm::vec3 va(ta[9], ta[10], ta[11]);
				const float d = glm::length(vb - va);
				if (d < best && d <= 0.6f * std::max({ glm::length(va), glm::length(vb), 1.0f })) best = d, pairs[k] = it->second;
			}
			// (A copy of the same model far nearer than its key's: the game gave the copies other
			// sources (the attract's destroyer manager reordered), and the key's pair, a period away,
			// swept a star cruiser across the screen. The near one is the same copy, or so close
			// that blending to it moves nothing.)
			if (pairs[k] >= 0) {
				const auto [mf, ml] = same_model.equal_range(to[k].polygon);
				for (auto it = mf; it != ml; ++it) {
					if (to[k].owner && from[it->second].owner != to[k].owner) continue;
					const auto &ta = *from[it->second].transform;
					const float d = glm::length(vb - glm::vec3(ta[9], ta[10], ta[11]));
					if (d * 4 < best) best = d * 4, pairs[k] = it->second;
				}
			}
		}
		m_extra_from[i] = &from;
	}
}

// The extra `n` of the slot being drawn: its transform `local` (the newer list's), blended with
// its pair's in the older list as its slot's matrix is.
void model1::smooth_extra(size_t n, const std::array<float, 12> &local, float *out) const
{
	std::copy(local.begin(), local.end(), out);
	if (!m_replaying || (m_replay_older && !m_replay_extra) || m_replay_slot < 0 || m_replay_slot >= int(m_blend_ok.size()) ||
		!m_blend_ok[m_replay_slot] || size_t(m_replay_slot) >= m_extra_pair.size()) return;
	const auto &pairs = m_extra_pair[m_replay_slot];
	const auto it = m_extra_switched.find((uint64_t(m_replay_slot) << 32) | n);
	const std::array<float, 12> *switched = it != m_extra_switched.end() ? &it->second : nullptr;
	if (!switched && (n >= pairs.size() || pairs[n] < 0)) return;
	const auto &from = switched ? *switched : *(*m_extra_from[m_replay_slot])[pairs[n]].transform;
	for (int k = 0; k < 12; k++) out[k] = float(from[k] + (local[k] - from[k]) * m_extra_alpha);
	if (swung(from.data(), local.data())) turn_blend(from.data(), local.data(), m_extra_alpha, out);
}

void model1::blend_slots(const logic_frame &a, const logic_frame &b, double alpha)
{
	m_blend.assign(b.slots.size(), {});
	m_blend_ok.assign(b.slots.size(), 0);
	m_blend_from.assign(b.slots.size(), {});
	m_blend_to.assign(b.slots.size(), {});
	m_blend_light.assign(b.slots.size(), {});
	m_extra_pair.assign(b.slots.size(), {});
	m_extra_from.assign(b.slots.size(), nullptr);
	m_extra_switched.clear();
	m_extra_alpha = alpha;
	m_blend_cut = false;
	m_blend_zooms.clear();
	m_replay_world_turn.reset();
	if (alpha >= 1 && !m_replay_older) return;
	if (a.slots.empty()) return;
	// A view's repeated zoom writes are one projection, not separate object animations.
	// Leave object-specific zooms untouched, and never pair the world with an inset viewport.
	for (const auto &[view, to] : b.zooms) {
		const auto from = a.zooms.find(view);
		if (!to.uniform || from == a.zooms.end() || !from->second.uniform) continue;
		auto &zoom = m_blend_zooms[view];
		for (int axis = 0; axis < 2; axis++)
			zoom[axis] = float(from->second.value[axis] +
				(to.value[axis] - from->second.value[axis]) * std::clamp(alpha, 0.0, 1.0));
	}
	if (m_video->records && a.has_camera && b.has_camera) { blend_by_records(a, b, alpha); return; }
	// pair the slots in order, like a diff: the same first model pairs; a different model in the
	// same place (a hand, a face swapped) pairs too; slots that appeared or went are skipped
	std::vector<int> pair(b.slots.size(), -1);
	auto first = [](const slot &sl) { return sl.polys.empty() ? 0u : sl.polys[0]; };
	size_t i = 0, j = 0;
	const size_t na = a.slots.size(), nb = b.slots.size();
	auto dist = [&](size_t ia, size_t jb) {
		const float *pa = a.slots[ia].mat, *pb = b.slots[jb].mat;
		return double(pb[9] - pa[9]) * (pb[9] - pa[9]) + double(pb[10] - pa[10]) * (pb[10] - pa[10]) + double(pb[11] - pa[11]) * (pb[11] - pa[11]);
	};
	int repaired = 0;
	std::vector<char> changed_run(nb, 0);       // slots of a run that changed length
	while (i < na && j < nb) {
		if (first(a.slots[i]) == first(b.slots[j])) {
			// A run of slots of one model (copies of a piece of scenery): when one of them came or
			// went, pairing in order pairs a copy with the next one along, and the pictures between
			// the frames draw it halfway to that one's place. The shorter run is paired where it
			// lies nearest in the longer one; runs of the same length pair in order. (VF2's fix
			// for its stages' bushes; as there, the rest pair by the diff.)
			const uint32_t f = first(a.slots[i]);
			size_t ra = 1, rb = 1;
			if (f) {
				while (i + ra < na && first(a.slots[i + ra]) == f) ra++;
				while (j + rb < nb && first(b.slots[j + rb]) == f) rb++;
			}
			// (SWA's copies are ships, listed in no steady order: a fighter flying past the camera
			// was paired with one behind it, and every copy's swap taken for a cut. They pair the way
			// that moves them least in all (nearest first swapped two fighters crossing at speed);
			// the rest are new or gone.)
			if (m_video->separate_parts && f && (ra > 1 || rb > 1)) {
				const size_t n = std::min(ra, rb), m = std::max(ra, rb);
				// (copies at one place, as hyperspace's tunnel pieces in a ring, tie on the move; each
				// pairs with the one turned least from it, not its neighbour around the ring)
				auto cost = [&](size_t ks, size_t kl) {
					const size_t ia = ra <= rb ? i + ks : i + kl, jb = ra <= rb ? j + kl : j + ks;
					double turn = 0;
					for (int r = 0; r < 9; r++) turn += std::fabs(double(b.slots[jb].mat[r]) - a.slots[ia].mat[r]);
					return std::sqrt(dist(ia, jb)) + 1e-3 * turn;
				};
				std::vector<int> best(n, -1), cur(n, -1);
				std::vector<char> used(m, 0);
				if (m <= 8) {
					double best_c = -1;
					std::function<void(size_t, double)> search = [&](size_t k, double c) {
						if (best_c >= 0 && c >= best_c) return;
						if (k == n) { best_c = c; best = cur; return; }
						for (size_t l = 0; l < m; l++)
							if (!used[l]) { used[l] = 1; cur[k] = int(l); search(k + 1, c + cost(k, l)); used[l] = 0; }
					};
					search(0, 0);
				} else {
					struct cand { double d; size_t ks, kl; };
					std::vector<cand> c;
					for (size_t ks = 0; ks < n; ks++) for (size_t kl = 0; kl < m; kl++) c.push_back({ cost(ks, kl), ks, kl });
					std::sort(c.begin(), c.end(), [](const cand &x, const cand &y) { return x.d < y.d; });
					for (const cand &x : c)
						if (best[x.ks] < 0 && !used[x.kl]) { used[x.kl] = 1; best[x.ks] = int(x.kl); }
				}
				for (size_t k = 0; k < n; k++) {
					if (ra <= rb) pair[j + best[k]] = int(i + k);
					else pair[j + k] = int(i + best[k]);
				}
				i += ra; j += rb;
				continue;
			}
			if (ra == rb) { for (size_t k = 0; k < ra; k++) pair[j + k] = int(i + k); i += ra; j += rb; continue; }
			for (size_t k = 0; k < rb; k++) changed_run[j + k] = 1;
			const size_t n = std::min(ra, rb), slack = std::max(ra, rb) - n;
			size_t best = 0;
			double best_d = -1;
			for (size_t o = 0; o <= slack && o <= 64; o++) {
				double d = 0;
				for (size_t k = 0; k < n; k++) d += ra > rb ? dist(i + o + k, j + k) : dist(i + k, j + o + k);
				if (best_d < 0 || d < best_d) best_d = d, best = o;
			}
			for (size_t k = 0; k < n; k++) {
				if (ra > rb) pair[j + k] = int(i + best + k);
				else pair[j + best + k] = int(i + k);
			}
			if (best) repaired += int(n);
			i += ra; j += rb;
			continue;
		}
		size_t ka = 1, kb = 1;
		while (i + ka < na && ka <= 8 && first(a.slots[i + ka]) != first(b.slots[j])) ka++;
		while (j + kb < nb && kb <= 8 && first(b.slots[j + kb]) != first(a.slots[i])) kb++;
		const bool a_skip = i + ka < na && ka <= 8, b_skip = j + kb < nb && kb <= 8;
		if (a_skip && (!b_skip || ka <= kb)) i += ka;       // slots in the older list that went
		else if (b_skip) j += kb;                            // slots that are new
		else pair[j++] = int(i++);                           // the same place, a different model
	}
	m_camera_cut = false;
	m_camera_sure = false;
	m_cam_carried = false;
	m_cam_res.assign(nb, -1);
	m_ship.assign(nb, 0);
	repaired += repair_by_camera(a, b, pair, changed_run);
	// A slot carrying keyed copies (SWA's Full fleet and asteroids on the stars' matrix): paired
	// with the older list's carrier of its model. Repaired by the camera's move (its matrix no
	// scenery), its copies went unpaired, drawn where the newer list had them: a step each list.
	const auto carries = [](const slot &s) {
		for (const auto &e : s.extra) if (e.key && e.transform) return true;
		return false;
	};
	for (size_t i = 0; i < b.slots.size(); i++) {
		if ((pair[i] >= 0 && !a.slots[pair[i]].extra.empty()) || b.slots[i].polys.empty() || !carries(b.slots[i])) continue;
		int best = -1;
		for (size_t k = 0; k < a.slots.size(); k++)
			if (!a.slots[k].polys.empty() && first(a.slots[k]) == first(b.slots[i]) && carries(a.slots[k]) &&
				(best < 0 || a.slots[k].extra.size() > a.slots[best].extra.size())) best = int(k);
		if (best >= 0) pair[i] = best, m_cam_res[i] = -1;
	}
	static const bool logp = getenv("M1_LOG_SMOOTH") != nullptr;
	if (logp && repaired && !m_redrawing) fprintf(stderr, "P frame %d repaired %d\n", b.frame, repaired);
	int jumps = 0, paired = 0, missing = 0;
	std::vector<char> jumped(b.slots.size(), 0);
	for (size_t i = 0; i < b.slots.size(); i++) {
		if (pair[i] == -2) continue;                       // (scenery that came into the list: at the newer place)
		if (pair[i] == -1 && !b.slots[i].polys.empty()) missing++;
		if (pair[i] == -1 || b.slots[i].polys.empty()) continue;
		// (scenery the camera's move carries: SWA's surface cells beside the camera, flying low,
		// move several times their depth in a list and blend right as the camera's move does. Each
		// from the older place the fitted move gives: from their own, a hair off it, each cell
		// turned on its own line, cracks opening between them in the pictures between.)
		const bool follows = m_cam_carried && m_cam_res[i] >= 0 && m_cam_res[i] <= 0.02f;
		const float *pa = follows || pair[i] == -3 ? m_cam_older[i].data() : a.slots[pair[i]].mat, *pb = b.slots[i].mat;
		const float dx = pb[9] - pa[9], dy = pb[10] - pa[10], dz = pb[11] - pa[11];
		const float depth = m_video->separate_parts ? eye_distance(pa, pb) : std::max({ std::fabs(pa[11]), std::fabs(pb[11]), 1.0f });
		paired++;
		// a part that moved far, or turned sharply (a cut can keep the parts' places and swing the
		// camera round them: blending two far-apart turns squashes and stretches the shapes)
		bool turned = false;
		float axes_a = 0, axes_b = 0;
		if (m_video->separate_parts)
			for (int r = 0; r < 9; r++) axes_a += pa[r] * pa[r], axes_b += pb[r] * pb[r];
		for (int r = 0; r < 9 && !turned; r += 3) {
			const float la = pa[r] * pa[r] + pa[r + 1] * pa[r + 1] + pa[r + 2] * pa[r + 2];
			const float lb = pb[r] * pb[r] + pb[r + 1] * pb[r + 1] + pb[r + 2] * pb[r + 2];
			const float dot = pa[r] * pb[r] + pa[r + 1] * pb[r + 1] + pa[r + 2] * pb[r + 2];
			// A folding part's axis scaling through zero has no direction to compare.
			if (m_video->separate_parts && (la < 1e-6f * axes_a || lb < 1e-6f * axes_b)) continue;
			if (la > 0 && lb > 0 && dot < 0.77f * std::sqrt(la * lb)) turned = true;     // over ~40 degrees
		}
		// (SWA's shots and passing fighters move 30-50% of their depth in a list as they near the
		// camera, a TIE overtaking it close 70%: a jump there is 80%, or a turn. Blended, a shot
		// passing the camera came through the lens, a fighter's wrong pair swept across the screen:
		// drawn where the newer list has it. At 60% the overtaking TIE stood still a list, then leapt.)
		// (A carrier's own place isn't where its copies are: the stars' matrix passing the camera's
		// plane, its depth near 0, moved over 36% of it each list and the whole fleet stood still,
		// then leapt. Each copy is paired within 60% of its own distance.)
		const float movement_threshold_factor = m_video->separate_parts ? (i < m_ship.size() && m_ship[i] ? 0.64f : 0.36f) : 0.09f;
		const bool moved = !carries(b.slots[i]) && dx * dx + dy * dy + dz * dz > movement_threshold_factor * depth * depth;
		if ((moved || turned) && !follows) {    // fast, or a cut
			jumps++, jumped[i] = 1;
			if (m_video->separate_parts) continue;
		}
		for (int k = 0; k < 12; k++) m_blend[i][k] = float(pa[k] + (pb[k] - pa[k]) * alpha);
		static const bool no_turn = getenv("M1_NO_TURN_BLEND") != nullptr;   // TESTONLY
		if (!(m_video->separate_parts && rigid_blend(pa, pb, alpha, m_blend[i].data())) && !no_turn && swung(pa, pb))
			turn_blend(pa, pb, alpha, m_blend[i].data());
		memcpy(m_blend_from[i].data(), pa, 12 * sizeof(float));
		memcpy(m_blend_to[i].data(), pb, 12 * sizeof(float));
		if (pair[i] >= 0) {
			const slot &sa = a.slots[pair[i]];
			m_blend_light[i] = { sa.light[0], sa.light[1], sa.light[2], sa.has_light ? 1.0f : 0.0f };
		}
		m_blend_ok[i] = 1;
	}
	// A camera cut moves nearly every part at once (fast moves only a few): then, or when many
	// parts can't be paired (another scene), the newer frame is shown whole. A few new parts (a
	// hat knocked off, Jeff's cap and shades) are drawn where the newer frame has them, the rest
	// blended: as a cut, the picture carried on past the newer list, and the fighters' fast-turning
	// limbs came out stretched (a kick that knocked Pai's hat off), or, made rigid, apart.
	// (When the camera's move is known and is no cut, a part jumped only if it moved far off the
	// camera's move: close in (depth under 1, the camera a fighter's width away) its swing past
	// moved most parts over 30%, and fighters spinning in a throw turned most of theirs over 40
	// degrees, each taken for a cut: the picture stood 2 game frames and lurched.)
	int cut_jumps = jumps;
	if (m_camera_sure) {
		cut_jumps = 0;
		// (A part held in view, where the camera's move would have carried it far, rides with the
		// camera: SWA's cockpit, its radar's blips and sights, two dozen parts in the core's
		// approach. They outvoted the scaffold the camera flew under whenever the list lacked its
		// flickering beams: the picture carried on past the list, then stood a frame and leapt.)
		for (size_t i = 0; i < b.slots.size(); i++) {
			if (!m_blend_ok[i] || !(m_cam_res[i] > 0.3f)) continue;
			if (pair[i] >= 0) {
				const float *pa = a.slots[pair[i]].mat, *pb = b.slots[i].mat;
				const float dx = pb[9] - pa[9], dy = pb[10] - pa[10], dz = pb[11] - pa[11];
				const float off = m_cam_res[i] * std::max({ std::fabs(pa[11]), std::fabs(pb[11]), 1.0f });
				if (dx * dx + dy * dy + dz * dz < 0.0625f * off * off) continue;
			}
			cut_jumps++;
		}
		// Moving ships can outnumber the globe and disagree with its camera. Stationary geometry
		// following the known move cannot vote for a cut just because the ships do.
		int stationary = 0, following = 0;
		for (size_t i = 0; i < b.slots.size(); i++)
			if (std::find(m_video->camera_anchors.begin(), m_video->camera_anchors.end(), first(b.slots[i])) != m_video->camera_anchors.end()) {
				stationary++;
				following += m_cam_res[i] >= 0 && m_cam_res[i] <= 0.02f;
			}
		if (stationary && following == stationary) cut_jumps = 0;
	}
	// (SWA's scenes have 3-9 parts: one shot fired was a cut, and two fighters and a shot passing
	// the camera, 3 of 5 parts. Its new and fast parts are drawn where they are; a cut moves nearly all.)
	m_blend_cut = (m_video->separate_parts ? cut_jumps * 4 > paired * 3 : cut_jumps * 2 > paired)
		|| (!m_video->separate_parts && missing * 8 > paired) || m_camera_cut;
	// Carried on past the newer list (blend_slots(older, newer, 1 to 1.5) at a cut, half a game frame
	// on at most): each part's own blend carried on grew the fast-turning ones (a kicking leg up to
	// twice its length) and moved each by itself, apart from the next (made rigid, a hand came off
	// its wrist). Every part is drawn as the newer list has it, all moved on together by the parts'
	// average move between the two lists: the whole picture carries on, nothing comes apart. The
	// parts that moved fast (a camera swinging into a cut, TIME OVER's; a body mid-throw, a kicking
	// leg) are left out of the average, carried with the rest: their own move carried on went into
	// views and poses the game never showed. (The newer list was held as it was until the cut when
	// any part moved fast: one kicking leg, and the picture stood a list before most cuts.)
	// (SWA's parts are ships and shots, each moving by itself: the average of a scene's few parts,
	// two shots flying past at ten times a ship's speed, carried the Tantive IV's hull at their pace
	// into the camera. Each carries on by its own motion, blended so above.)
	if (alpha > 1 && !m_blend_cut && !m_video->separate_parts) {
		double mv[3] = {};
		int n = 0;
		for (size_t i = 0; i < b.slots.size(); i++)
			if (m_blend_ok[i] && !jumped[i]) { for (int k = 0; k < 3; k++) mv[k] += m_blend_to[i][9 + k] - m_blend_from[i][9 + k]; n++; }
		for (size_t i = 0; i < b.slots.size(); i++)
			if (m_blend_ok[i]) {
				memcpy(m_blend[i].data(), m_blend_to[i].data(), 12 * sizeof(float));
				for (int k = 0; k < 3; k++) m_blend[i][9 + k] += float((alpha - 1) * mv[k] / std::max(n, 1));
			}
	}
	if (m_blend_cut) std::fill(m_blend_ok.begin(), m_blend_ok.end(), 0);
	else pair_extras(a, b, pair);
	m_smooth_stats[1] = jumps;
	static const bool logm = getenv("M1_LOG_SMOOTH") != nullptr;
	if (logm && (jumps || missing)) fprintf(stderr, "M jumps %d missing %d paired %d slots %zu/%zu\n", jumps, missing, paired, na, nb);
	for (size_t i = 0; i < b.slots.size(); i++)
		if (!b.slots[i].polys.empty()) m_smooth_stats[m_blend_ok[i] ? 2 : 0]++;
}

// (records) The camera's turn smoothed, as each list comes. The game turns its camera unevenly
// (in a bend, 0.5 degrees a game frame and then 0.06, never made up), so the road's lines jerked
// sideways. An alpha-beta filter: the turn expected at the last list's speed, a part of the miss
// taken in (0.4) and a part into the speed (0.1); a steady turn comes through as it is. Never
// over a degree from the camera's own (a car the camera follows stays near its place; the excess
// half into the speed): what is left is evened out, the camera's sweeps are not. Afresh at a cut,
// and where the camera swings back over a degree.
void model1::smooth_turn(logic_frame &lf, const logic_frame &before)
{
	lf.turn_age = 0;
	lf.turn_hold = 0;
	lf.turn_step = {};
	if (!lf.has_camera) return;
	const glm::mat4 cam = camera_matrix(lf.camera.data());
	const glm::quat q = glm::quat_cast(glm::mat3(cam));
	glm::quat est = q;
	glm::vec3 rate(0);
	lf.turn_age = 1;
	const glm::mat4 before_cam = camera_matrix(before.camera.data());
	const glm::vec3 step = before.has_camera ? turn_vector(q * glm::inverse(glm::quat_cast(glm::mat3(before_cam)))) : glm::vec3(0);
	const glm::vec3 last_step(before.turn_step[0], before.turn_step[1], before.turn_step[2]);
	// (camera_swings) A fast swing's steps over the cut's limit, the step before it at least half as
	// far and within 30 degrees of its axis; the camera's own move still under the limit
	const bool swinging = m_video->camera_swings && before.has_camera && before.turn_age == 2 && glm::length(last_step) * 2 >= glm::length(step)
		&& glm::dot(step, last_step) >= std::cos(glm::radians(30.0f)) * glm::length(step) * glm::length(last_step)
		&& glm::length(glm::vec3(glm::affineInverse(cam)[3]) - glm::vec3(glm::affineInverse(before_cam)[3])) <= m_video->camera_cut_distance;
	if (before.has_camera && before.turn_age > 0 && (swinging || !camera_cut(before_cam, cam, m_video->camera_cut_distance))) {
		lf.turn_age = 2;
		lf.turn_step = { step.x, step.y, step.z };
		if (before.turn_age == 1)                    // the first move after a cut: its speed as it is
			rate = step;
		else {
			constexpr float ALPHA = 0.4f, BETA = 0.1f, LIMIT = glm::radians(1.0f);
			constexpr int TURN_HOLD = 8;
			const glm::vec3 last_rate(before.turn_rate[0], before.turn_rate[1], before.turn_rate[2]);
			// The camera swinging back over a degree from a turn of its own (swaying about a car it keeps
			// in place, after the bridge in the attract drive): its own turn, for a while after the last
			// swing. Evened out, the car swung on screen, also as the swaying slowed.
			const bool swing = glm::length(step) > LIMIT && glm::length(last_step) > LIMIT / 4 && glm::dot(step, last_step) < 0;
			lf.turn_hold = swing ? TURN_HOLD : std::max(before.turn_hold - 1, 0);
			if (lf.turn_hold > 0) {
				lf.turn = { q.w, q.x, q.y, q.z };
				lf.turn_rate = { step.x, step.y, step.z };
				return;
			}
			// Out of a swing, from the camera's speed now: the swing's (as it slowed) ran the turn on
			// ahead of the game's, and every car on screen with it.
			const glm::vec3 from_rate = before.turn_hold > 0 ? step : last_rate;
			const glm::quat expected = turn_quat(from_rate) * glm::quat(before.turn[0], before.turn[1], before.turn[2], before.turn[3]);
			const glm::vec3 miss = turn_vector(q * glm::inverse(expected));
			est = turn_quat(miss * ALPHA) * expected;
			rate = from_rate + miss * BETA;
			const glm::vec3 off = turn_vector(q * glm::inverse(est));
			const float apart = glm::length(off);
			if (apart > LIMIT) {
				const glm::vec3 excess = off * (1 - LIMIT / apart);
				est = turn_quat(excess) * est;
				rate += excess * 0.5f;
			}
		}
	}
	est = glm::normalize(est);
	lf.turn = { est.w, est.x, est.y, est.z };
	lf.turn_rate = { rate.x, rate.y, rate.z };
}

// (records) The cars the camera moves with. Turned with the world, a car the game's camera keeps
// still (it follows the lead car, swaying a little; every car then sways with it) wobbles on
// screen instead. Each car's way from the eye, as drawn and as turned, is measured for how
// unevenly it moves; one moving more evenly as drawn is eased (a quarter a list) to as drawn.
void model1::follow_records(logic_frame &lf, const logic_frame &before)
{
	std::vector<logic_frame::record_way> next;
	if (lf.turn_age == 2) {
		const glm::mat3 raw(camera_matrix(lf.camera.data()));
		const glm::mat3 steer = glm::mat3_cast(glm::quat(lf.turn[0], lf.turn[1], lf.turn[2], lf.turn[3])) * glm::transpose(raw);
		constexpr float KEEP = 0.75f;
		for (const slot &s : lf.slots) {
			if (s.screen_space || !s.camera_follow || s.owner <= 1 || s.polys.empty() || s.mat[11] <= 0) continue;
			if (std::any_of(next.begin(), next.end(), [&](const logic_frame::record_way &r) { return r.owner == s.owner; })) continue;
			logic_frame::record_way r;
			for (const auto &o : before.follows)
				if (o.owner == s.owner) r = o;
			r.owner = s.owner;
			const glm::vec3 at = glm::normalize(glm::vec3(s.mat[9], s.mat[10], s.mat[11]));
			const glm::vec3 turned = lf.turn_hold > 0 ? at : steer * at;
			if (r.seen >= 2) {
				r.raw_err = r.raw_err * KEEP + glm::length(at - 2.0f * r.raw[0] + r.raw[1]) * (1 - KEEP);
				r.steered_err = r.steered_err * KEEP + glm::length(turned - 2.0f * r.steered[0] + r.steered[1]) * (1 - KEEP);
				r.weight = std::clamp(r.weight + (r.raw_err <= r.steered_err ? 0.25f : -0.25f), 0.0f, 1.0f);
			}
			r.raw[1] = r.raw[0];
			r.raw[0] = at;
			r.steered[1] = r.steered[0];
			r.steered[0] = turned;
			r.seen = std::min(r.seen + 1, 2);
			next.push_back(r);
		}
	}
	lf.follows = std::move(next);
}

// A game whose draw records are known (video_traits::records: Virtua Racing). Each matrix in its
// lists came from a record (a car: its body, livery and wheels), from the still world, or from
// neither (the logo), and the camera it was drawn with is kept. So nothing is guessed: each
// record's parts are paired in the order the record drew them (each model's in order when it drew
// a different number); the still world is where the older camera saw it; a part of a record not
// paired (a wheel that changed model) moves with its record's first paired part; parts of no
// record are paired by model, and so is a still-world part that sat in its place on screen while
// the camera moved (the SEGA logo, drawn without the camera). A screen-space overlay
// (video_traits::foreground_objects: the logo) is paired by model whichever record drew it, never
// moves with a record and isn't turned. The still world and animated scenery are converted to
// world space with their list's camera, blended there, and transformed by one interpolated camera.
// The rest (cars, parts of no record such as the speed needle, overlays) is blended on screen, a
// car the camera follows staying put. The camera's filtered turn is applied to the cars, with the
// eased follow weight; a camera_cut isn't blended.
void model1::blend_by_records(const logic_frame &a, const logic_frame &b, double alpha)
{
	auto to_mat = camera_matrix;
	auto from_mat = [](const glm::mat4 &m, float *out) {
		for (int c = 0; c < 3; c++) for (int e = 0; e < 3; e++) out[c * 3 + e] = m[c][e];
		for (int e = 0; e < 3; e++) out[9 + e] = m[3][e];
	};
	auto camera = [&](const logic_frame &l) { return to_mat(l.camera.data()); };
	const glm::mat4 ca = camera(a), cb = camera(b);
	const glm::mat4 ia = glm::affineInverse(ca), ib = glm::affineInverse(cb);
	const glm::mat3 turn = glm::mat3(cb) * glm::transpose(glm::mat3(ca));
	const float angle = std::acos(std::clamp((turn[0][0] + turn[1][1] + turn[2][2] - 1) / 2, -1.0f, 1.0f));
	const float jump = glm::length(glm::vec3(ib[3]) - glm::vec3(glm::affineInverse(ca)[3]));
	// (camera_swings: a swing smooth_turn carried on from a, b's list before it, isn't one)
	m_blend_cut = camera_cut(ca, cb, m_video->camera_cut_distance) && !(m_video->camera_swings && b.turn_age == 2 &&
		((&a == &m_logic[0] && &b == &m_logic[1]) || (&a == &m_logic_prev && &b == &m_logic[0])));
	auto first = [](const slot &sl) { return sl.polys.empty() ? 0u : sl.polys[0]; };
	const std::vector<uint32_t> &overlays = m_video->foreground_objects;
	auto overlay = [&](const slot &sl) { return sl.screen_space ||
		(!sl.polys.empty() && std::find(overlays.begin(), overlays.end(), sl.polys[0]) != overlays.end()); };
	using owners_t = std::unordered_map<uint32_t, std::vector<size_t>>;
	auto by_owner = [](const logic_frame &l) {
		owners_t o;
		for (size_t i = 0; i < l.slots.size(); i++) if (!l.slots[i].polys.empty()) o[l.slots[i].owner].push_back(i);
		return o;
	};
	// each part of y: x's part it is (-1: none), and where x had it on screen
	auto older_views = [&](const logic_frame &x, const logic_frame &y, std::vector<int> &match, std::vector<glm::mat4> &view, std::vector<char> &known) {
		const size_t ny = y.slots.size();
		match.assign(ny, -1);
		view.assign(ny, glm::mat4(1));
		known.assign(ny, 0);
		std::vector<char> by_extra(ny, 0);
		const owners_t ox = by_owner(x), oy = by_owner(y);
		for (const auto &[owner, ys] : oy) {
			auto it = ox.find(owner);
			if (it == ox.end()) continue;
			const std::vector<size_t> &xs = it->second;
			if (owner >= 2 && xs.size() == ys.size()) {
				for (size_t k = 0; k < ys.size(); k++) match[ys[k]] = int(xs[k]);
				continue;
			}
			std::unordered_map<uint32_t, std::vector<size_t>> models;
			for (size_t q : xs) models[first(x.slots[q])].push_back(q);
			std::unordered_map<uint32_t, size_t> nth;
			for (size_t i : ys) {
				const uint32_t f = first(y.slots[i]);
				auto m = models.find(f);
				const size_t k = nth[f]++;
				if (m != models.end() && k < m->second.size()) match[i] = int(m->second[k]);
			}
		}
		// a screen-space overlay (the SEGA logo): its own copy in the older list, whichever record
		// drew it (the game hands it from one to another)
		// Inset models use their own camera, even when their writer carries a world record.
		auto overlay_key = [&](const slot &sl) { return uint64_t(sl.screen_space) << 32 | first(sl); };
		std::unordered_map<uint64_t, std::vector<size_t>> shown;
		for (size_t q = 0; q < x.slots.size(); q++) if (overlay(x.slots[q])) shown[overlay_key(x.slots[q])].push_back(q);
		std::unordered_map<uint64_t, size_t> nth_shown;
		for (size_t i = 0; i < ny; i++) {
			if (!overlay(y.slots[i])) continue;
			const uint64_t f = overlay_key(y.slots[i]);
			auto m = shown.find(f);
			const size_t k = nth_shown[f]++;
			match[i] = m != shown.end() && k < m->second.size() ? int(m->second[k]) : -1;
		}
		const glm::mat4 cx = camera(x), iy = glm::affineInverse(camera(y)), ix = glm::affineInverse(cx);
		std::unordered_multimap<uint64_t, glm::mat4> extra_views;
		for (const auto &old_slot : x.slots) {
			if (old_slot.owner != 1 || old_slot.screen_space) continue;
			for (const auto &object : old_slot.extra) {
				if (object.owner < 2 || !object.transform) continue;
				const uint64_t key = (uint64_t(object.owner) << 32) | object.polygon;
				extra_views.emplace(key, to_mat(old_slot.mat) * to_mat(object.transform->data()));
			}
		}
		std::unordered_map<uint32_t, int> uses;      // each model's parts in both lists
		for (const slot &sl : x.slots) if (!sl.polys.empty()) uses[sl.polys[0]]++;
		for (const slot &sl : y.slots) if (!sl.polys.empty()) uses[sl.polys[0]]++;
		for (size_t i = 0; i < ny; i++) {           // (one a record drew in the older list)
			if (y.slots[i].owner != 1 || match[i] >= 0 || y.slots[i].polys.empty() || uses[y.slots[i].polys[0]] != 2) continue;
			for (size_t q = 0; q < x.slots.size(); q++)
				if (!x.slots[q].polys.empty() && x.slots[q].polys[0] == y.slots[i].polys[0]) match[i] = int(q);
		}
		for (size_t i = 0; i < ny; i++) {
			const slot &sy = y.slots[i];
			if (sy.polys.empty()) continue;
			if (overlay(sy)) {
				if (match[i] >= 0) view[i] = to_mat(x.slots[match[i]].mat), known[i] = 1;
				continue;
			}
			if (sy.owner == 1) {
				// the still world: where the older camera saw it. Unless its model's copy in the older
				// list sat in its place on screen and the camera's move doesn't put it there: a part
				// drawn without the camera (the SEGA logo, which the game draws as it draws the track).
				// A model drawn once in each list that came nearer from its older copy than the
				// camera's move brings it is one too, moving on screen (the GOAL flying in)
				view[i] = cx * iy * to_mat(sy.mat);
				known[i] = 1;
				if (match[i] >= 0) {
					const glm::vec3 at(sy.mat[9], sy.mat[10], sy.mat[11]);
					const float close = 0.01f * std::max(std::fabs(at.z), 0.1f);
					const glm::mat4 own = to_mat(x.slots[match[i]].mat);
					const float by_own = glm::length(glm::vec3(own[3]) - at), by_camera = glm::length(glm::vec3(view[i][3]) - at);
					if (by_camera > close && (by_own <= close || (uses[sy.polys[0]] == 2 && by_own < 0.25f * by_camera))) view[i] = own;
					else match[i] = -1;
				}
				continue;
			}
			// A car drawn by the game now and by the draw-distance copies before (the camera's car
			// too): where its copy was.
			if (match[i] < 0 && sy.owner >= 2) {
				const uint64_t key = (uint64_t(sy.owner) << 32) | sy.polys[0];
				const auto [first_copy, last_copy] = extra_views.equal_range(key);
				if (first_copy != last_copy) {
					view[i] = first_copy->second;
					auto next_copy = first_copy;
					if (++next_copy != last_copy) {
						// A fleet can share both its record and its models; keep each boat at its own place.
						const glm::vec3 at((iy * to_mat(sy.mat))[3]);
						float nearest = std::numeric_limits<float>::infinity();
						for (auto copy = first_copy; copy != last_copy; ++copy) {
							const float distance = glm::length(glm::vec3((ix * copy->second)[3]) - at);
							if (distance < nearest) nearest = distance, view[i] = copy->second;
						}
					}
					known[i] = by_extra[i] = 1;
				}
				if (known[i]) continue;
			}
			if (match[i] < 0) continue;
			view[i] = to_mat(x.slots[match[i]].mat);
			known[i] = 1;
			// a record's part that went far in the world: the record used for another thing
			if (sy.owner >= 2 && glm::length(glm::vec3((ix * view[i])[3]) - glm::vec3((iy * to_mat(sy.mat))[3])) > 20) match[i] = -1, known[i] = 0;
		}
		for (const auto &[owner, ys] : oy) {
			if (owner < 2) continue;
			// (one of its parts placed by its copy first: a part fixed before the camera moves with it)
			int lead = -1;
			for (size_t i : ys) if (by_extra[i]) { lead = int(i); break; }
			if (lead < 0) for (size_t i : ys) if (match[i] >= 0 && !overlay(y.slots[i])) { lead = int(i); break; }
			if (lead < 0) continue;
			// the record's move in the world, taken back from the newer part's place
			const glm::mat4 back = ix * view[lead] * glm::affineInverse(iy * to_mat(y.slots[lead].mat));
			for (size_t i : ys) if (match[i] < 0 && !known[i] && !overlay(y.slots[i])) { view[i] = cx * back * iy * to_mat(y.slots[i].mat); known[i] = 1; }
		}
	};
	std::vector<int> match, match_prev;
	std::vector<glm::mat4> from, prev;
	std::vector<char> known, known_prev;
	older_views(a, b, match, from, known);
	// the list before the older one, a game frame before it: the moves into the older list
	const logic_frame &p = m_logic_prev;
	const float u = float(alpha);
	const bool has_prev = u <= 1 && &a == &m_logic[0] && p.has_camera && !p.list.empty()
		&& p.frame < a.frame && a.frame - p.frame <= 2 * (b.frame - a.frame);
	if (has_prev) older_views(p, a, match_prev, prev, known_prev);
	const float gap = float(b.frame - a.frame) / float(std::max(a.frame - p.frame, 1));
	const size_t nb = b.slots.size();
	const float camera_t = std::clamp(u, 0.0f, 1.0f);
	const glm::quat raw_a = glm::normalize(glm::quat_cast(glm::mat3(ca)));
	const glm::quat raw_b = glm::normalize(glm::quat_cast(glm::mat3(cb)));
	const glm::quat raw_turn = glm::normalize(glm::slerp(raw_a, raw_b, u));
	const glm::vec3 eye = glm::mix(glm::vec3(ia[3]), glm::vec3(ib[3]), u);
	glm::mat4 raw_camera = glm::mat4_cast(raw_turn);
	raw_camera[3] = glm::vec4(-glm::mat3(raw_camera) * eye, 1);
	if (!m_blend_cut) {
		const glm::mat3 world(raw_camera);
		auto &turn = m_replay_world_turn.emplace();
		for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) turn[c * 3 + r] = world[c][r];
	}
	const bool smooth_turn = !m_blend_cut && a.turn_age > 0 && b.turn_age == 2 && !(a.turn_hold > 0 && b.turn_hold > 0);
	glm::quat smooth_camera_turn = raw_turn;
	if (smooth_turn) {
		const glm::quat qa = glm::normalize(glm::quat(a.turn[0], a.turn[1], a.turn[2], a.turn[3]));
		const glm::quat qb = glm::normalize(glm::quat(b.turn[0], b.turn[1], b.turn[2], b.turn[3]));
		smooth_camera_turn = glm::normalize(turn_quat(turn_vector(qb * glm::inverse(qa)) * camera_t) * qa);
	}
	// Steered objects are blended on screen, so the turn they had is the screen blend's.
	const glm::mat3 ra(ca), rb(cb);
	const glm::mat4 steer(glm::mat3_cast(smooth_camera_turn) * glm::inverse(ra + (rb - ra) * camera_t));
	const glm::mat4 previous_inverse = has_prev ? glm::affineInverse(camera(p)) : glm::mat4(1);
	for (size_t i = 0; i < nb; i++) {
		const slot &sb = b.slots[i];
		if (sb.polys.empty() || !known[i]) continue;
		float older_m[12];
		from_mat(from[i], older_m);
		// Only what stays in the world goes through the shared camera: the still world (not a part
		// kept in its place on screen) and animated scenery. Cars the camera follows and parts drawn
		// without a record (the speed needle) stay put on screen; carried through the world, the
		// two cameras' blend swayed them.
		const bool in_world = !overlay(sb) && ((sb.owner == 1 && match[i] < 0) || (sb.owner >= 2 && !sb.camera_follow));
		if (!in_world) {
			for (int k = 0; k < 12; k++) m_blend[i][k] = older_m[k] + (sb.mat[k] - older_m[k]) * u;
			// leaving the older list at its last move's speed, when the two moves are near alike
			if (has_prev && match[i] >= 0 && known_prev[match[i]]) {
				glm::vec3 was = glm::vec3(from[i][3]) - glm::vec3(prev[match[i]][3]);
				const glm::vec3 now(sb.mat[9] - older_m[9], sb.mat[10] - older_m[10], sb.mat[11] - older_m[11]);
				was *= gap;
				if (glm::length(was - now) <= 0.5f * std::max(glm::length(was), glm::length(now)) + 0.02f)
					for (int k = 0; k < 3; k++) m_blend[i][9 + k] += u * (1 - u) * (1 - u) * (was[k] - now[k]);
			}
		} else {
			float world_from[12], world_to[12], world_blend[12];
			const glm::mat4 world_from_mat = ia * from[i];
			const glm::mat4 world_to_mat = ib * to_mat(sb.mat);
			from_mat(world_from_mat, world_from);
			from_mat(world_to_mat, world_to);
			for (int k = 0; k < 12; k++) world_blend[k] = world_from[k] + (world_to[k] - world_from[k]) * u;
			if (swung(world_from, world_to)) turn_blend(world_from, world_to, u, world_blend);
			// Keep the previous pair's velocity in world space, not across two camera frames.
			if (has_prev && match[i] >= 0 && known_prev[match[i]]) {
				const glm::mat4 previous_world = previous_inverse * prev[match[i]];
				const glm::vec3 was = glm::vec3(world_from_mat[3]) - glm::vec3(previous_world[3]);
				const glm::vec3 now(world_to[9] - world_from[9], world_to[10] - world_from[10], world_to[11] - world_from[11]);
				const glm::vec3 scaled_was = was * gap;
				if (glm::length(scaled_was - now) <= 0.5f * std::max(glm::length(scaled_was), glm::length(now)) + 0.02f)
					for (int k = 0; k < 3; k++) world_blend[9 + k] += u * (1 - u) * (1 - u) * (scaled_was[k] - now[k]);
			}
			from_mat(raw_camera * to_mat(world_blend), m_blend[i].data());
		}
		const slot &light_from = match[i] >= 0 ? a.slots[match[i]] : sb;
		memcpy(m_blend_from[i].data(), older_m, sizeof older_m);
		memcpy(m_blend_to[i].data(), sb.mat, sizeof older_m);
		m_blend_light[i] = { light_from.light[0], light_from.light[1], light_from.light[2], light_from.has_light ? 1.0f : 0.0f };
		m_blend_ok[i] = 1;
	}
	// Apply the filtered camera turn only to record-owned objects; the still world already follows
	// the shared raw camera interpolation, and objects the camera follows retain their eased weight.
	if (smooth_turn) {
		for (size_t i = 0; i < nb; i++) {
			const slot &sb = b.slots[i];
			// The still world uses the shared raw camera and parts of no record stay put; only cars take this turn.
			if (sb.polys.empty() || overlay(sb) || sb.owner < 2 || !sb.camera_follow) continue;
			if (!m_blend_ok[i]) {                    // not blended: as it is, but turned too
				memcpy(m_blend[i].data(), sb.mat, sizeof sb.mat);
				memcpy(m_blend_from[i].data(), sb.mat, sizeof sb.mat);
				memcpy(m_blend_to[i].data(), sb.mat, sizeof sb.mat);
				m_blend_light[i] = { sb.light[0], sb.light[1], sb.light[2], sb.has_light ? 1.0f : 0.0f };
				m_blend_ok[i] = 1;
			}
			float w = 0;                             // a car the camera moves with: as drawn
			for (const auto &r : a.follows) if (r.owner == sb.owner) w += r.weight * (1 - camera_t);
			for (const auto &r : b.follows) if (r.owner == sb.owner) w += r.weight * camera_t;
			from_mat((steer * (1 - w) + glm::mat4(w)) * to_mat(m_blend[i].data()), m_blend[i].data());
		}
	}
	static const bool logm = getenv("M1_LOG_SMOOTH") != nullptr;
	if (logm && m_blend_cut && !m_redrawing) fprintf(stderr, "M cut frame %d turn %.1f move %.2f\n", b.frame, glm::degrees(angle), jump);
	if (m_blend_cut) std::fill(m_blend_ok.begin(), m_blend_ok.end(), 0);
	else {
		std::unordered_map<uint64_t, int> extra_slots;
		for (size_t i = 0; i < a.slots.size(); i++) {
			const auto &slot = a.slots[i];
			if (slot.owner != 1 || slot.screen_space) continue;
			for (const auto &object : slot.extra)
				if (object.key && object.transform) extra_slots.emplace(object.key, int(i));
		}
		std::vector<int> extra_match(nb, -1);
		for (size_t i = 0; i < nb; i++) {
			const auto &slot = b.slots[i];
			if (slot.owner != 1 || slot.screen_space) continue;
			for (const auto &object : slot.extra) {
				if (!object.key || !object.transform) continue;
				if (auto old = extra_slots.find(object.key); old != extra_slots.end()) {
					extra_match[i] = old->second;
					break;
				}
			}
		}
		pair_extras(a, b, extra_match);
		// Copies may move to another scenery anchor between lists. Express the older local
		// transform in the blended carrier's older coordinates before interpolating it.
		for (size_t i = 0; i < nb; i++) {
			if (!m_blend_ok[i] || extra_match[i] < 0 || m_extra_pair[i].empty()) continue;
			const glm::mat4 rebase = glm::affineInverse(from[i]) * to_mat(a.slots[extra_match[i]].mat);
			for (size_t n = 0; n < m_extra_pair[i].size(); n++) {
				const int old = m_extra_pair[i][n];
				if (old < 0) continue;
				const auto &local = *(*m_extra_from[i])[old].transform;
				std::array<float, 12> out;
				from_mat(rebase * to_mat(local.data()), out.data());
				m_extra_switched[(uint64_t(i) << 32) | n] = out;
			}
		}
		// A car the game drew before and the draw-distance copies draw now: each copy from the
		// game's part of the same model, in its slot's older place (a part whose model changed,
		// a wheel turning, keeps its place on a part that didn't).
		std::unordered_map<uint64_t, std::vector<size_t>> drawn;
		for (size_t q = 0; q < a.slots.size(); q++) {
			const slot &sa = a.slots[q];
			if (sa.owner >= 2 && !sa.polys.empty() && !overlay(sa)) drawn[(uint64_t(sa.owner) << 32) | sa.polys[0]].push_back(q);
		}
		for (size_t i = 0; i < nb && !drawn.empty(); i++) {
			const slot &sb = b.slots[i];
			if (!m_blend_ok[i] || sb.owner != 1 || sb.screen_space) continue;
			const glm::mat4 parent_back = glm::affineInverse(from[i]);
			std::unordered_map<uint32_t, glm::mat4> moved;   // per car: its older place from its newer
			std::vector<size_t> later;
			for (size_t n = 0; n < sb.extra.size(); n++) {
				const auto &object = sb.extra[n];
				if (!object.key || !object.transform || object.owner < 2) continue;
				if (n < m_extra_pair[i].size() && m_extra_pair[i][n] >= 0) continue;
				const auto it = drawn.find((uint64_t(object.owner) << 32) | object.polygon);
				if (it == drawn.end() || it->second.size() != 1) { later.push_back(n); continue; }
				const glm::mat4 local = to_mat(object.transform->data());
				const glm::mat4 older = parent_back * to_mat(a.slots[it->second[0]].mat);
				if (glm::length(glm::vec3(older[3]) - glm::vec3(local[3])) > 20) continue;
				std::array<float, 12> out;
				from_mat(older, out.data());
				m_extra_switched[(uint64_t(i) << 32) | n] = out;
				moved.emplace(object.owner, older * glm::affineInverse(local));
			}
			for (size_t n : later) {
				const auto &object = sb.extra[n];
				const auto it = moved.find(object.owner);
				if (it == moved.end()) continue;
				std::array<float, 12> out;
				from_mat(it->second * to_mat(object.transform->data()), out.data());
				m_extra_switched[(uint64_t(i) << 32) | n] = out;
			}
		}
	}
	for (size_t i = 0; i < nb; i++)
		if (!b.slots[i].polys.empty()) m_smooth_stats[m_blend_ok[i] ? 2 : 0]++;
}

void model1::smooth_zoom(const projection_view &view, float &x, float &y) const
{
	if (!m_replaying || m_blend_cut || (m_replay_older && !m_replay_extra)) return;
	if (const auto it = m_blend_zooms.find(view); it != m_blend_zooms.end()) {
		x = it->second[0];
		y = it->second[1];
	}
}

// While replaying: the matrix for the object being drawn (the current slot's, blended).
bool model1::smooth_matrix(uint32_t, float *out)
{
	if ((m_replay_older && !m_replay_extra) || m_replay_slot < 0 || m_replay_slot >= int(m_blend_ok.size()) || !m_blend_ok[m_replay_slot]) return false;
	memcpy(out, m_blend[m_replay_slot].data(), 12 * sizeof(float));
	if (m_replay_extra) { m_shade_from = m_shade_to = m_shade_light = nullptr; return true; }   // (its own shading)
	m_shade_from = m_blend_from[m_replay_slot].data();
	m_shade_to = m_blend_to[m_replay_slot].data();
	m_shade_light = m_blend_light[m_replay_slot].data();
	return true;
}

// The game's sky scroll (its routine at the start of vblank) comes from the camera (the RAM in
// game::video_traits::sky_scroll): across, its heading (1/32 pixel, 2048 pixels for a turn); up
// and down, its height (whole pixels). Each is mixed with the last game frame's: halfway across on
// the frames between the game's 30 a second, and a quarter or three quarters up and down; then
// written to the sky map's scroll in whole pixels (h: the heading >> 5; v: a sum >> 1). When a
// write is that sum, the fraction it dropped is kept for smooth motion's sky (worked out again
// from the RAM it read: nothing writes those in between).
model1::sky_scroll model1::sky_scroll_from_ram(bool between) const
{
	const game::sky_camera &cam = *m_video->sky_scroll;
	auto rd = [&](uint32_t x) { return uint16_t(m_ram_b[x - 0x500000] | m_ram_b[x - 0x500000 + 1] << 8); };
	if (cam.layout == game::sky_camera::format::tile_pair) {
		const uint16_t h = rd(cam.heading), v = rd(cam.height);
		const uint16_t hs = between ? uint16_t(h + rd(cam.last_heading)) : h;
		const uint16_t vs = between ? uint16_t(v + rd(cam.last_height)) : v;
		sky_scroll s;
		s.h = uint16_t(((between ? hs >> 1 : hs) & 0x3ff) | (h & (between ? 0x8000 : 0)));
		if (!between) s.h &= 0x1ff;                 // direct path masks the sky's horizontal flags
		s.v = uint16_t(((between ? vs >> 1 : vs) & 0x3ff) | (v & 0xe000));
		// The direct path also carries the layer-disable bit from the game's control word.
		if (!between) s.v |= uint16_t((rd(cam.control) & 4) ? 0x8000 : 0);
		s.hx = float(s.h & 0x1ff) + (between ? (hs & 1) * 0.5f : 0);
		s.vy = float(s.v & 0x3ff) + (between ? (vs & 1) * 0.5f : 0);
		return s;
	}
	uint16_t r1 = rd(cam.heading);
	if (between) r1 = uint16_t(r1 - (int16_t(uint16_t(r1 - rd(cam.last_heading))) >> 1));
	uint16_t r3 = rd(cam.height), r4 = rd(cam.last_height);
	const uint16_t d = uint16_t(r3 - r4);
	if (between) r3 = uint16_t(r3 - (int16_t(d) >> 1));
	else r4 = uint16_t(r4 + (int16_t(d) >> 1) + (d & 1));   // (rounded: the bit shifted out added back)
	const uint16_t sum = uint16_t(r3 + r4);
	sky_scroll s;
	s.h = (r1 >> 5) & 0x3ff;
	s.v = uint16_t((((sum >> 1) + 0x21) & 0x3ff) | (r3 & 0xe000));
	s.hx = float(s.h & 0x1ff) + (r1 & 31) / 32.0f;
	s.vy = float(s.v & 0x3ff) + (sum & 1) * 0.5f;
	return s;
}

// Where the sky lands for the camera in RAM now: its own scroll, unmixed (h the heading >> 5, v as
// the routine's sum of two equal values)
void model1::sky_settled(int &h, int &v) const
{
	if (!m_video->sky_scroll) {         // (no camera known: where the tile chip has it)
		h = m_tiles.tile_r(0x5002) & 0x1ff;
		v = m_tiles.tile_r(0x5006) & 0x3ff;
		return;
	}
	const game::sky_camera &cam = *m_video->sky_scroll;
	auto rd = [&](uint32_t x) { return uint16_t(m_ram_b[x - 0x500000] | m_ram_b[x - 0x500000 + 1] << 8); };
	const bool tiles = cam.layout == game::sky_camera::format::tile_pair;
	h = (tiles ? rd(cam.heading) : rd(cam.heading) >> 5) & 0x1ff;
	v = (rd(cam.height) + (tiles ? 0 : 0x21)) & 0x3ff;
}

// Whether the sky can be drawn where it lands from where the game has it in a frame (the tile
// layer moves 24 pixels at most; a hi-res sky further)
bool model1::sky_reaches(const sky_sample &s) const
{
	const int dh = ((s.lands_h - s.h + 256) & 511) - 256, dv = ((s.lands_v - s.v + 512) & 1023) - 512;
	const double most = m_sky_now ? MAX_SKY_STEP : 24;
	return std::abs(dh) <= most && std::abs(dv) <= most;
}

void model1::sky_scroll_written(uint32_t a)
{
	if (!m_video->sky_scroll) return;   // (no camera known: no fractions, the scroll as written)
	m_sky_between = m_ram_b[m_video->sky_scroll->between - 0x500000] & 1;
	if (m_video->sky_scroll->layout == game::sky_camera::format::tile_pair) m_sky_between = !m_sky_between;
	const sky_scroll s = sky_scroll_from_ram(m_sky_between);
	if (a == 0x70a004) {
		m_sky_read_h = s.h == m_tiles.tile_r(0x5002);         // (anything else written: no fraction)
		m_sky_frac_h = m_sky_read_h ? s.hx - float(s.h & 0x1ff) : 0;
	} else {
		m_sky_read_v = s.v == m_tiles.tile_r(0x5006);
		m_sky_frac_v = m_sky_read_v ? s.vy - float(s.v & 0x3ff) : 0;
	}
	m_sky_written = m_frame;
}

// While replaying: how far to move the sky layer (arcade pixels) from where the tile chip has it
// now to where it was at the moment drawn: the game's own scroll with its fractions, each frame's
// (straight between them, as the 3D's blend; past the newest frame, toward the next one's, worked
// out as the newest ended). At a frame's own moment it is that frame's scroll, whose whole pixels
// are what the game drew. The sky's map x is -hscroll, its y +vscroll (1024 rows, in two maps).
void model1::smooth_sky_shift(float &dx, float &dy, int replay_view) const
{
	dx = dy = 0;
	if (!m_replaying) return;
	// The game writes the sky's scroll two frames after the display list it goes with (at a camera
	// cut the 3D changes at frame C and the sky at C+2): the sky drawn with the list for moment
	// m is the scroll at m+2, which smooth motion, two frames behind the game, has up to the
	// newest frame and the next.
	constexpr double SKY_LAG = 2;
	const double t = m_draw_time + SKY_LAG;
	const int newest = int(m_frame) - 1;
	if (newest < 0) return;
	const sky_sample &cur = m_sky_hist[newest % SKY_HIST];
	if (cur.frame != newest) return;
	const bool replay_sky = replay_view >= 0 && replay_view < int(cur.replay_h.size()) && cur.replay_sky;
	auto heading = [&](const sky_sample &s) {
		return replay_sky && s.replay_sky ? s.replay_h[replay_view] : s.hx;
	};
	// frame f's scroll less the newest's (unwrapped), or false when it's not kept
	auto at = [&](int f, bool horizontal, double &out) {
		if (f < 0 || f > newest || f <= newest - SKY_HIST) return false;
		const sky_sample &s = m_sky_hist[f % SKY_HIST];
		if (s.frame != f) return false;
		const double w = horizontal ? 512 : 1024, d = horizontal ? heading(s) - heading(cur) : s.vy - cur.vy;
		out = d - w * std::round(d / w);
		return true;
	};
	// A step from one frame's scroll to the next is a move, not a jump (a cut), when it's small, or
	// when it carries on at the speed of the step before it: a stage intro's fly-around turns the
	// camera 25-60 pixels a frame, which a fixed 24 took for cuts (the sky then stepped a frame at
	// a time while the 3D glided).
	auto steady = [&](double step, bool have_before, double before) {
		return std::fabs(step) <= 24 || (have_before && std::fabs(step) <= MAX_SKY_STEP && std::fabs(step - before) <= 24);
	};
	auto moment = [&](bool horizontal) {
		const int k = std::min(int(std::floor(t)), newest);
		double fr = t - k;
		double a, b, p;
		if (!at(k, horizontal, a)) return 0.0;
		if (fr <= 0) return a;
		const bool have_p = at(k - 1, horizontal, p);
		// a jump (a cut) isn't crossed: the scroll changes at the frame, as the game's
		if (k < newest) return at(k + 1, horizontal, b) && steady(b - a, have_p, a - p) ? a + (b - a) * fr : a;
		fr = std::min(fr, 1.0);
		if (horizontal ? cur.next_h : cur.next_v) {        // a == 0: the newest frame's
			const double w = horizontal ? 512 : 1024, d = horizontal
				? (replay_sky ? cur.replay_next_h[replay_view] : cur.nx) - heading(cur) : cur.ny - cur.vy;
			b = d - w * std::round(d / w);
			return steady(b, have_p, a - p) ? b * fr : 0.0;
		}
		double pp;
		const bool have_pp = at(k - 2, horizontal, pp);
		return have_p && steady(a - p, have_pp, p - pp) ? a + (a - p) * fr : a;   // else at its speed
	};
	const int h_now = m_tiles.tile_r(0x5002) & 0x1ff, v_now = m_tiles.tile_r(0x5006) & 0x3ff;
	auto wrapped = [](double d, double w) { return d - w * std::round(d / w); };
	double h_t = heading(cur) + moment(true), v_t = cur.vy + moment(false);
	if (m_sky_settling_now) {
		// just after a cut, while the game's mix with the old view's camera moves the sky into
		// place: where it lands
		if (!replay_sky) h_t = cur.lands_h;
		v_t = cur.lands_v;
	}
	dx = float(wrapped(h_now - h_t, 512));               // sample at x + (h_now - h_t)
	dy = float(wrapped(v_t - v_now, 1024));              // and y + (v_t - v_now)
	if ((!replay_sky && std::fabs(dx) > MAX_SKY_STEP) || std::fabs(dy) > MAX_SKY_STEP) dx = dy = 0;
}

void model1::smooth_state(float &alpha, int &older, int &newer, float *place) const
{
	alpha = m_last_alpha;
	if (place) for (int k = 0; k < 3; k++) place[k] = m_pic_place[k];
	older = m_logic[0].list.empty() ? -1 : m_logic[0].frame;
	newer = m_logic[1].list.empty() ? -1 : m_logic[1].frame;
}
