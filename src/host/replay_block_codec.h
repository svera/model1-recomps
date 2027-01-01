#pragma once

#ifndef M1_REPLAY_STAGING_SUPPORTED
#if defined(_WIN32) || defined(__ANDROID__)
#define M1_REPLAY_STAGING_SUPPORTED 0
#else
#define M1_REPLAY_STAGING_SUPPORTED 1
#endif
#endif
#if M1_REPLAY_STAGING_SUPPORTED
#include "replay_stage_io.h"
#endif
#include <algorithm>
#include <array>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <ctime>
#include <filesystem>
#if M1_REPLAY_STAGING_SUPPORTED
#include <fcntl.h>
#include <unistd.h>
#endif
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <chrono>
#include <thread>
#include <zlib.h>

namespace replay_blocks {

// This container stores canonical byte blocks, not native scene packets. The
// caller defines and versions the contents of each block separately.
constexpr size_t MAX_BLOCK_BYTES = 16 * 1024;
constexpr size_t MAX_TOTAL_BYTES = size_t(1024) * 1024 * 1024;
constexpr size_t MAX_BLOCKS = 2097152;
constexpr size_t MAX_RECORDS = 1000000;
constexpr size_t MAX_REFERENCES = 16000000;
constexpr uint32_t VERSION = 2;
constexpr uint32_t GROUPED_VERSION = 3;
constexpr size_t MAX_FILE_BYTES = MAX_TOTAL_BYTES + MAX_BLOCKS * 32 +
	MAX_REFERENCES * 4 + MAX_RECORDS * 4 + 24;

class grouped_page_loader;

struct archive {
	mutable std::vector<std::vector<uint8_t>> blocks;
	std::function<std::string(size_t, std::vector<uint8_t> &)> staged_loader;
	mutable std::vector<uint32_t> loaded_blocks;
	std::vector<std::vector<uint32_t>> records;
	std::vector<uint8_t> raw_blocks;
	std::shared_ptr<grouped_page_loader> grouped_pages;
};

struct grouped_page {
	uint32_t group = UINT32_MAX, size = 0, anchor = UINT32_MAX;
};

struct compressed_group {
	uint32_t size = 0, checksum = 0;
	std::vector<uint8_t> bytes;
};

struct grouped_output {
	std::vector<grouped_page> pages;
	std::vector<compressed_group> groups;
};

inline thread_local bool reading_staged_scene = false;

inline std::string staged_test_delay(const char *variable)
{
	const char *value = std::getenv(variable);
	if (!value) return {};
	char *end = nullptr;
	errno = 0;
	const unsigned long microseconds = std::strtoul(value, &end, 10);
	if (errno || end == value || *end || microseconds > 1000000)
		return std::string("invalid benchmark latency: ") + variable;
#if M1_REPLAY_STAGING_SUPPORTED
	timespec remaining{time_t(microseconds / 1000000), long((microseconds % 1000000) * 1000)};
	while (nanosleep(&remaining, &remaining) != 0) {
		if (errno != EINTR) return std::string("benchmark delay failed: ") + strerror(errno);
	}
#else
	std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
#endif
	return {};
}


inline const std::vector<uint8_t> &block(const archive &a, size_t index)
{
	if (a.staged_loader && a.blocks[index].empty()) {
		std::vector<uint8_t> data;
		if (auto error = a.staged_loader(index, data); !error.empty()) throw std::runtime_error(error);
		a.loaded_blocks.push_back(uint32_t(index));
		a.blocks[index] = std::move(data);
	}
	return a.blocks[index];
}
inline void release_staged_blocks(const archive &a)
{
	for (uint32_t index : a.loaded_blocks) std::vector<uint8_t>().swap(a.blocks[index]);
	a.loaded_blocks.clear();
}

class builder {
public:
	builder() : builder(std::filesystem::path()) {}
	explicit builder(const std::filesystem::path &directory) : disk(!directory.empty())
	{
		if (!disk) return;
#if M1_REPLAY_STAGING_SUPPORTED
		const std::string name = (directory / "stage-XXXXXX").string();
		std::vector<char> path(name.begin(), name.end());
		path.push_back('\0');
		fd = mkstemp(path.data());
		if (fd < 0) throw std::runtime_error(std::string("cannot create staging file: ") + strerror(errno));
		if (unlink(path.data()) != 0) {
			const int error = errno;
			close(fd);
			throw std::runtime_error(std::string("cannot unlink staging file: ") + strerror(error));
		}
		m_archive.staged_loader = [this](size_t index, std::vector<uint8_t> &data) {
			return read_block(uint32_t(index), data);
		};
#else
		throw std::runtime_error("experimental replay staging is unavailable on this platform");
#endif
	}
#if M1_REPLAY_STAGING_SUPPORTED
	builder(const std::filesystem::path &directory, std::shared_ptr<replay_stage_io::client> client)
		: disk(true), stage_client(std::move(client))
	{
		if (!stage_client) throw std::invalid_argument("replay storage helper is unavailable");
		if (auto error = stage_client->start(directory); !error.empty()) throw std::runtime_error(error);
		m_archive.staged_loader = [this](size_t index, std::vector<uint8_t> &data) {
			return read_block(uint32_t(index), data);
		};
	}
#endif
	~builder() {
#if M1_REPLAY_STAGING_SUPPORTED
		if (fd >= 0) close(fd);
		if (!output_temp.empty()) {
			if (stage_client) {
				if (auto error = stage_client->discard_output(); !error.empty())
					fprintf(stderr, "replay temporary output cleanup failed: %s\n", error.c_str());
			} else unlink(output_temp.c_str());
		}
#endif
	}
	builder(const builder &) = delete;
	builder &operator=(const builder &) = delete;

	std::string add_block(std::span<const uint8_t> bytes, uint32_t &index, bool already_compressed = false,
		uint16_t page_size = 0)
	{
		if (cancelled()) return "replay storage was cancelled";
		if (bytes.empty() || bytes.size() > MAX_BLOCK_BYTES) return "invalid replay block size";
		if (page_size && (!already_compressed || page_size > 4096 || bytes.size() <= 4))
			return "invalid grouped replay page";
		const uLong hash = crc32(0, bytes.data(), bytes.size());
		const auto [begin, end] = m_index.equal_range(hash);
		for (auto it = begin; it != end; ++it) {
			const uint32_t candidate = it->second;
			if (disk) {
				if (lengths[candidate] != bytes.size()) continue;
				std::vector<uint8_t> previous;
				if (auto error = read_block(candidate, previous); !error.empty()) return error;
				if (!std::equal(previous.begin(), previous.end(), bytes.begin())) continue;
			} else {
				const auto &previous = m_archive.blocks[candidate];
				if (previous.size() != bytes.size() ||
					!std::equal(previous.begin(), previous.end(), bytes.begin())) continue;
			}
			index = candidate;
			if (already_compressed) m_archive.raw_blocks[index] = 1;
			if (page_sizes[index] != page_size) page_sizes[index] = 0;
			return {};
		}
		if (m_archive.blocks.size() >= MAX_BLOCKS) return "replay block count limit exceeded";
		if (bytes.size() > MAX_TOTAL_BYTES - m_total) return "replay block data limit exceeded";
		try {
			index = uint32_t(m_archive.blocks.size());
			if (disk) {
				if ((std::getenv("M1_BENCH_ENOSPC_STAGE") && m_total >= 512 * 1024) ||
					(std::getenv("M1_BENCH_FAIL_PENDING") && !std::getenv("M1_BENCH_REAL_DISK_FULL"))) {
					errno = ENOSPC;
					return std::string("staging write failed: ") + strerror(errno);
				}
				if (pending.size() + bytes.size() > write_batch_bytes)
					if (auto error = flush_staging(); !error.empty()) return error;
				pending.insert(pending.end(), bytes.begin(), bytes.end());
				m_archive.blocks.emplace_back();
				offsets.push_back(m_total);
				lengths.push_back(uint32_t(bytes.size()));
			} else m_archive.blocks.emplace_back(bytes.begin(), bytes.end());
			m_archive.raw_blocks.push_back(already_compressed);
			page_sizes.push_back(page_size);
			m_index.emplace(hash, index);
			m_total += bytes.size();
			return {};
		} catch (const std::bad_alloc &) {
			return "could not allocate replay block";
		}
	}

	std::string add_record(std::span<const uint32_t> blocks)
	{
		if (m_archive.records.size() >= MAX_RECORDS || blocks.size() > MAX_REFERENCES - m_references)
			return "replay record limit exceeded";
		for (uint32_t index : blocks)
			if (index >= m_archive.blocks.size()) return "invalid replay block reference";
		try {
			m_archive.records.emplace_back(blocks.begin(), blocks.end());
			m_references += blocks.size();
			return {};
		} catch (const std::bad_alloc &) {
			return "could not allocate replay record";
		}
	}

	const archive &data() const { return m_archive; }
	void enable_grouped_pages() { grouped_pages = true; }
	std::string finish(std::vector<uint8_t> &output);
	std::string finish_stream();
	std::string finish_stream(const std::filesystem::path &directory);
	std::string set_output_directory(std::filesystem::path directory)
	{
		if (!disk || directory.empty()) return "invalid streamed replay directory";
		stream_directory = std::move(directory);
		return {};
	}
	std::string publish(const std::filesystem::path &dir, int64_t started, std::filesystem::path &path)
	{
#if M1_REPLAY_STAGING_SUPPORTED
		if (started <= 0 || output_temp.empty() || !output_ready) return "invalid streamed replay publication";
		if (stage_client) {
			if (dir != stream_directory) return "streamed replay output directory differs from publication directory";
			auto error = stage_client->publish_output(started, path);
			if (error.empty()) { output_temp.clear(); output_ready = false; }
			return error;
		}
		std::error_code ec;
		if (!std::filesystem::equivalent(std::filesystem::path(output_temp).parent_path(), dir, ec))
			return "streamed replay output directory differs from publication directory" +
				(ec ? ": " + ec.message() : "");
		for (unsigned i = 1; i < UINT32_MAX; ++i) {
			const auto destination = dir / ("replay-" + std::to_string(started) + "-" + std::to_string(i) + ".m1r");
			if (link(output_temp.c_str(), destination.c_str()) == 0) {
				path = destination;
				if (unlink(output_temp.c_str()) != 0)
					return "replay saved at " + destination.string() + " but temporary unlink failed: " + strerror(errno);
				output_temp.clear();
				output_ready = false;
				int directory = open(dir.c_str(), O_RDONLY);
				if (directory < 0) return std::string("directory open failed: ") + strerror(errno);
				int result = fsync(directory), saved = errno;
				if (close(directory) != 0 && result == 0) return std::string("directory close failed: ") + strerror(errno);
				if (result != 0) return std::string("directory sync failed: ") + strerror(saved);
				return {};
			}
			if (errno != EEXIST) return std::string("replay publication failed: ") + strerror(errno);
		}
		return "replay filename limit reached";
#else
		return "experimental replay staging is unavailable on this platform";
#endif
	}
	size_t staged_bytes() const { return disk ? m_total : 0; }
	size_t staging_reads() const { return read_count; }
	size_t staging_writes() const { return write_count; }
	size_t staging_cache_hits() const { return block_cache_hits; }
	size_t staging_cache_bytes() const { return block_cache_bytes; }
	bool cancelled() const {
#if M1_REPLAY_STAGING_SUPPORTED
		return stage_client && stage_client->is_cancelled();
#else
		return false;
#endif
	}
	size_t dedup_index_estimate() const
	{
		return m_index.bucket_count() * sizeof(void *) +
			m_index.size() * (sizeof(decltype(m_index)::value_type) + 2 * sizeof(void *));
	}
	std::string flush_test_batch() { return flush_staging(); }
	size_t snapshot_metadata_bytes() const
	{
		size_t bytes = m_archive.blocks.capacity() * sizeof(m_archive.blocks[0]) +
			m_archive.records.capacity() * sizeof(m_archive.records[0]) + m_archive.raw_blocks.capacity() +
			page_sizes.capacity() * sizeof(page_sizes[0]) +
			offsets.capacity() * sizeof(offsets[0]) + lengths.capacity() * sizeof(lengths[0]) + pending.capacity();
		for (const auto &record : m_archive.records) bytes += record.capacity() * sizeof(uint32_t);
		if (!disk) for (const auto &block : m_archive.blocks) bytes += block.capacity();
		return bytes;
	}
	std::shared_ptr<builder> snapshot() const
	{
		if (snapshot_metadata_bytes() > 128 * 1024 * 1024)
			throw std::runtime_error("staged replay snapshot memory limit exceeded");
		return std::shared_ptr<builder>(new builder(*this, snapshot_tag{}));
	}

private:
	std::string prepare_groups(grouped_output &output);
	struct snapshot_tag {};
	builder(const builder &source, snapshot_tag)
		: m_archive(source.m_archive), page_sizes(source.page_sizes), grouped_pages(source.grouped_pages),
		  m_total(source.m_total), m_references(source.m_references),
		  pending(source.pending), flushed_bytes(source.flushed_bytes), disk(source.disk),
		  offsets(source.offsets), lengths(source.lengths)
#if M1_REPLAY_STAGING_SUPPORTED
		  , stage_client(source.stage_client)
#endif
	{
		if (!disk) return;
#if M1_REPLAY_STAGING_SUPPORTED
		m_archive.staged_loader = [this](size_t index, std::vector<uint8_t> &data) {
			return read_block(uint32_t(index), data);
		};
		if (!stage_client) {
			fd = dup(source.fd);
			if (fd < 0) throw std::runtime_error(std::string("cannot duplicate staging file: ") + strerror(errno));
		}
#else
		throw std::runtime_error("experimental replay staging is unavailable on this platform");
#endif
	}
	std::string flush_staging()
	{
#if M1_REPLAY_STAGING_SUPPORTED
		size_t written = 0;
		while (written < pending.size()) {
			if (auto error = staged_test_delay("M1_BENCH_WRITE_DELAY_US"); !error.empty()) return error;
			ssize_t count;
			if (stage_client) {
				size_t amount = 0;
				if (auto error = stage_client->write(flushed_bytes + written,
					std::span(pending).subspan(written), amount); !error.empty()) return error;
				count = ssize_t(amount);
			} else count = pwrite(fd, pending.data() + written, pending.size() - written,
				off_t(flushed_bytes + written));
			if (count < 0 && errno == EINTR) continue;
			if (count < 0) return std::string("staging write failed: ") + strerror(errno);
			if (count == 0) return "staging write failed: no progress";
			written += size_t(count);
			++write_count;
		}
		flushed_bytes += written;
		pending.clear();
		return {};
#else
		return "experimental replay staging is unavailable on this platform";
#endif
	}

	std::string read_block(uint32_t index, std::vector<uint8_t> &output) const
	{
#if M1_REPLAY_STAGING_SUPPORTED
		if (reading_staged_scene && std::getenv("M1_BENCH_FAIL_READ")) {
			errno = EIO;
			return std::string("staging read failed: ") + strerror(errno);
		}
		output.resize(lengths[index]);
		if (offsets[index] >= flushed_bytes) {
			const size_t offset = offsets[index] - flushed_bytes;
			if (offset > pending.size() || output.size() > pending.size() - offset)
				return "invalid buffered staging block";
			std::copy_n(pending.data() + offset, output.size(), output.data());
			return {};
		}
		if (reading_staged_scene && !std::getenv("M1_BENCH_NO_READ_CACHE"))
			return read_cached(offsets[index], output);
		size_t done = 0;
		while (done < output.size()) {
			if (reading_staged_scene)
				if (auto error = staged_test_delay("M1_BENCH_READ_DELAY_US"); !error.empty()) return error;
			ssize_t count;
			if (stage_client) {
				size_t amount = 0;
				if (auto error = stage_client->read(offsets[index] + done,
					std::span(output).subspan(done), amount, reading_staged_scene); !error.empty()) return error;
				count = ssize_t(amount);
			} else count = pread(fd, output.data() + done, output.size() - done,
				off_t(offsets[index] + done));
			if (count < 0 && errno == EINTR) continue;
			if (count < 0) return std::string("staging read failed: ") + strerror(errno);
			if (count == 0) return "staging read failed: unexpected end of file";
			done += size_t(count);
			++read_count;
		}
		return {};
#else
		return "experimental replay staging is unavailable on this platform";
#endif
	}
	std::string read_cached(size_t offset, std::span<uint8_t> output) const
	{
#if M1_REPLAY_STAGING_SUPPORTED
		size_t done = 0;
		while (done < output.size()) {
			const size_t position = offset + done;
			const size_t page = position / read_ahead_bytes * read_ahead_bytes;
			if (position >= flushed_bytes) return "staging read failed: unexpected end of file";
			const size_t available = std::min(read_ahead_bytes, flushed_bytes - page);
			const size_t within = position - page;
			const size_t count = std::min(output.size() - done, available - within);
			auto found = block_cache_index.find(page);
			if (found != block_cache_index.end() && found->second->bytes.size() < within + count) {
				block_cache_bytes -= found->second->bytes.size();
				block_cache.erase(found->second);
				block_cache_index.erase(found);
				found = block_cache_index.end();
			}
			if (found == block_cache_index.end()) {
				std::vector<uint8_t> bytes(available);
				size_t read = 0;
				while (read < bytes.size()) {
					if (auto error = staged_test_delay("M1_BENCH_READ_DELAY_US"); !error.empty()) return error;
					ssize_t amount;
					if (stage_client) {
						size_t count = 0;
						if (auto error = stage_client->read(page + read, std::span(bytes).subspan(read),
							count, reading_staged_scene); !error.empty()) return error;
						amount = ssize_t(count);
					} else amount = pread(fd, bytes.data() + read, bytes.size() - read, off_t(page + read));
					if (amount < 0 && errno == EINTR) continue;
					if (amount < 0) return std::string("staging read failed: ") + strerror(errno);
					if (amount == 0) return "staging read failed: unexpected end of file";
					read += size_t(amount);
					++read_count;
				}
				while (!block_cache.empty() && block_cache_bytes + bytes.size() > block_cache_limit) {
					block_cache_bytes -= block_cache.back().bytes.size();
					block_cache_index.erase(block_cache.back().offset);
					block_cache.pop_back();
				}
				block_cache.push_front({page, std::move(bytes)});
				try {
					found = block_cache_index.emplace(page, block_cache.begin()).first;
				} catch (const std::bad_alloc &) {
					block_cache.pop_front();
					throw;
				}
				block_cache_bytes += found->second->bytes.size();
			} else {
				++block_cache_hits;
				block_cache.splice(block_cache.begin(), block_cache, found->second);
			}
			std::copy_n(found->second->bytes.data() + within, count, output.data() + done);
			done += count;
		}
		return {};
#else
		return "experimental replay staging is unavailable on this platform";
#endif
	}
	struct cached_block {
		size_t offset;
		std::vector<uint8_t> bytes;
	};
	archive m_archive;
	std::vector<uint16_t> page_sizes;
	bool grouped_pages = false;
	std::unordered_multimap<uLong, uint32_t> m_index;
	size_t m_total = 0, m_references = 0;
	static constexpr size_t write_batch_bytes = 256 * 1024;
	std::vector<uint8_t> pending;
	size_t flushed_bytes = 0;
	bool disk = false;
#if M1_REPLAY_STAGING_SUPPORTED
	int fd = -1;
#endif
	std::vector<size_t> offsets;
	std::vector<uint32_t> lengths;
#if M1_REPLAY_STAGING_SUPPORTED
	std::shared_ptr<replay_stage_io::client> stage_client;
#endif
	mutable size_t read_count = 0;
	static constexpr size_t block_cache_limit = 8 * 1024 * 1024;
	static constexpr size_t read_ahead_bytes = 64 * 1024;
	mutable std::list<cached_block> block_cache;
	mutable std::unordered_map<size_t, std::list<cached_block>::iterator> block_cache_index;
	mutable size_t block_cache_bytes = 0, block_cache_hits = 0;
	size_t write_count = 0;
	std::string output_temp;
#if M1_REPLAY_STAGING_SUPPORTED
	bool output_ready = false;
#endif
	std::filesystem::path stream_directory;
};

namespace detail {
// The flag describes the outer block; its contents may themselves be compressed.
constexpr uint32_t RAW_BLOCK = 0x80000000u;
constexpr uint32_t GROUPED_BLOCK = 0x40000000u;
constexpr size_t MAX_GROUP_BYTES = 64 * 1024;

inline void put32(std::vector<uint8_t> &out, uint32_t value)
{
	for (int i = 0; i < 4; ++i) out.push_back(uint8_t(value >> (i * 8)));
}

inline bool get32(std::span<const uint8_t> in, size_t &offset, uint32_t &value)
{
	if (offset > in.size() || in.size() - offset < 4) return false;
	value = 0;
	for (int i = 0; i < 4; ++i) value |= uint32_t(in[offset++]) << (i * 8);
	return true;
}

struct block_header {
	uint32_t raw = 0, stored = 0, checksum = 0;
	bool uncompressed = false;
	bool grouped = false;
	uint32_t group = 0;
};

struct group_header {
	size_t offset = 0;
	uint32_t raw = 0, stored = 0, checksum = 0;
};

inline std::string read_groups(std::span<const uint8_t> bytes, size_t &offset, uint32_t block_count,
	std::vector<group_header> &groups)
{
	uint32_t count;
	if (!get32(bytes, offset, count) || count > block_count || count > (bytes.size() - offset) / 12)
		return "invalid replay group count";
	groups.reserve(count);
	size_t total = 0;
	for (uint32_t i = 0; i < count; ++i) {
		group_header group;
		if (!get32(bytes, offset, group.raw) || !get32(bytes, offset, group.stored) ||
			!get32(bytes, offset, group.checksum) || !group.raw || group.raw > MAX_GROUP_BYTES ||
			!group.stored || group.stored > compressBound(group.raw) || group.stored > bytes.size() - offset ||
			group.raw > MAX_TOTAL_BYTES - total)
			return "invalid replay group";
		group.offset = offset;
		offset += group.stored;
		total += group.raw;
		groups.push_back(group);
	}
	return {};
}

inline std::string read_block_header(std::span<const uint8_t> bytes, size_t &offset, uint32_t version,
	block_header &header)
{
	uint32_t stored;
	if (!get32(bytes, offset, header.raw) || !get32(bytes, offset, stored) ||
		!get32(bytes, offset, header.checksum)) return "truncated replay block header";
	if (version == GROUPED_VERSION && (stored & GROUPED_BLOCK)) {
		if ((stored & RAW_BLOCK) || !header.raw || header.raw > 4096) return "invalid grouped replay page";
		header.grouped = true;
		header.group = stored & ~GROUPED_BLOCK;
		return {};
	}
	header.uncompressed = version >= 2 && (stored & RAW_BLOCK);
	header.stored = header.uncompressed ? stored & ~RAW_BLOCK : stored;
	if (!header.raw || header.raw > MAX_BLOCK_BYTES || !header.stored ||
		(header.uncompressed ? header.stored != header.raw : header.stored > compressBound(header.raw)) ||
		header.stored > bytes.size() - offset) return "invalid replay block length";
	return {};
}

inline std::string decode_block(std::span<const uint8_t> data, const block_header &header,
	std::vector<uint8_t> &block)
{
	if (header.grouped || !header.raw || header.raw > MAX_BLOCK_BYTES || !header.stored ||
		(header.uncompressed ? header.stored != header.raw : header.stored > compressBound(header.raw)) ||
		data.size() != header.stored) return "invalid replay block length";
	block.resize(header.raw);
	if (header.uncompressed) {
		std::copy(data.begin(), data.end(), block.begin());
	} else {
		uLongf destination = header.raw;
		uLong source = header.stored;
		if (uncompress2(block.data(), &destination, data.data(), &source) != Z_OK ||
			destination != header.raw || source != header.stored) return "invalid replay block data";
	}
	if (crc32(0, block.data(), block.size()) != header.checksum) return "invalid replay block data";
	return {};
}
}

inline std::string encode(const archive &source, std::vector<uint8_t> &output)
{
	if (source.blocks.size() > MAX_BLOCKS || source.records.size() > MAX_RECORDS)
		return "replay archive count limit exceeded";
	if (!source.raw_blocks.empty() && source.raw_blocks.size() != source.blocks.size())
		return "invalid replay block storage hints";
	size_t total = 0, references = 0;
	for (const auto &block : source.blocks) {
		if (block.empty() || block.size() > MAX_BLOCK_BYTES || block.size() > MAX_TOTAL_BYTES - total)
			return "invalid replay block size";
		total += block.size();
	}
	for (const auto &record : source.records) {
		if (record.size() > MAX_REFERENCES - references) return "replay reference limit exceeded";
		references += record.size();
		for (uint32_t index : record)
			if (index >= source.blocks.size()) return "invalid replay block reference";
	}
	try {
		std::vector<uint8_t> bytes{'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
		detail::put32(bytes, VERSION);
		detail::put32(bytes, uint32_t(source.blocks.size()));
		detail::put32(bytes, uint32_t(source.records.size()));
		for (size_t i = 0; i < source.blocks.size(); ++i) {
			const auto &block = source.blocks[i];
			bool raw = !source.raw_blocks.empty() && source.raw_blocks[i];
			std::vector<uint8_t> compressed;
			uLongf count = 0;
			if (!raw) {
				compressed.resize(compressBound(block.size()));
				count = compressed.size();
				if (compress2(compressed.data(), &count, block.data(), block.size(), Z_BEST_SPEED) != Z_OK)
					return "replay block compression failed";
				raw = count >= block.size();
			}
			detail::put32(bytes, uint32_t(block.size()));
			detail::put32(bytes, raw ? uint32_t(block.size()) | detail::RAW_BLOCK : uint32_t(count));
			detail::put32(bytes, uint32_t(crc32(0, block.data(), block.size())));
			if (raw) bytes.insert(bytes.end(), block.begin(), block.end());
			else bytes.insert(bytes.end(), compressed.begin(), compressed.begin() + count);
		}
		for (const auto &record : source.records) {
			detail::put32(bytes, uint32_t(record.size()));
			for (uint32_t index : record) detail::put32(bytes, index);
		}
		detail::put32(bytes, uint32_t(crc32(0, bytes.data(), bytes.size())));
		output = std::move(bytes);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay archive";
	}
}

inline std::string builder::prepare_groups(grouped_output &output)
{
	try {
		grouped_output result;
		result.pages.resize(m_archive.blocks.size());
		std::vector<uint8_t> group, block;
		size_t grouped_bytes = 0;
		group.reserve(detail::MAX_GROUP_BYTES);
		auto flush = [&]() -> std::string {
			if (group.empty()) return {};
			compressed_group item;
			item.size = uint32_t(group.size());
			item.checksum = uint32_t(crc32(0, group.data(), group.size()));
			item.bytes.resize(compressBound(group.size()));
			uLongf count = item.bytes.size();
			if (compress2(item.bytes.data(), &count, group.data(), group.size(), Z_DEFAULT_COMPRESSION) != Z_OK)
				return "replay group compression failed";
			item.bytes.resize(count);
			result.groups.push_back(std::move(item));
			group.clear();
			return {};
		};
		for (uint32_t i = 0; i < page_sizes.size(); ++i) {
			if (cancelled()) return "replay storage was cancelled";
			const size_t size = page_sizes[i];
			if (!size || size > MAX_TOTAL_BYTES - grouped_bytes) continue;
			if (disk) {
				block.resize(lengths[i]);
				if (auto error = read_cached(offsets[i], block); !error.empty()) return error;
			} else block = m_archive.blocks[i];
			size_t offset = 0;
			uint32_t anchor;
			if (!detail::get32(block, offset, anchor) || (anchor != UINT32_MAX && anchor >= i))
				return "invalid replay page base";
			if (group.size() + size > detail::MAX_GROUP_BYTES)
				if (auto error = flush(); !error.empty()) return error;
			const size_t start = group.size();
			group.resize(start + size);
			uLongf count = size;
			uLong input = block.size() - offset;
			if (uncompress2(group.data() + start, &count, block.data() + offset, &input) != Z_OK ||
				count != size || input != block.size() - offset)
				return "invalid compressed replay page";
			result.pages[i] = {uint32_t(result.groups.size()), uint32_t(size), anchor};
			grouped_bytes += size;
		}
		if (auto error = flush(); !error.empty()) return error;
		output = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay groups";
	}
}

inline std::string builder::finish(std::vector<uint8_t> &output)
{
	if (!disk && !grouped_pages) return encode(m_archive, output);
	if (disk)
		if (auto error = flush_staging(); !error.empty()) return error;
	if (disk && !stream_directory.empty()) {
		output.clear();
		return finish_stream(stream_directory);
	}
	try {
		grouped_output grouped;
		if (grouped_pages)
			if (auto error = prepare_groups(grouped); !error.empty()) return error;
		std::vector<uint8_t> bytes{'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
		detail::put32(bytes, grouped_pages ? GROUPED_VERSION : VERSION);
		detail::put32(bytes, uint32_t(m_archive.blocks.size()));
		detail::put32(bytes, uint32_t(m_archive.records.size()));
		if (grouped_pages) {
			detail::put32(bytes, uint32_t(grouped.groups.size()));
			for (const auto &group : grouped.groups) {
				detail::put32(bytes, group.size);
				detail::put32(bytes, uint32_t(group.bytes.size()));
				detail::put32(bytes, group.checksum);
				bytes.insert(bytes.end(), group.bytes.begin(), group.bytes.end());
			}
		}
		std::vector<uint8_t> block;
		for (uint32_t i = 0; i < m_archive.blocks.size(); ++i) {
			if (cancelled()) return "replay storage was cancelled";
			if (grouped_pages && grouped.pages[i].group != UINT32_MAX) {
				const auto &page = grouped.pages[i];
				detail::put32(bytes, page.size);
				detail::put32(bytes, detail::GROUPED_BLOCK | page.group);
				detail::put32(bytes, page.anchor);
				continue;
			}
			if (disk) {
				if (auto error = read_block(i, block); !error.empty()) return error;
			} else block = m_archive.blocks[i];
			bool raw = m_archive.raw_blocks[i];
			std::vector<uint8_t> compressed;
			uLongf count = 0;
			if (!raw) {
				compressed.resize(compressBound(block.size()));
				count = compressed.size();
				if (compress2(compressed.data(), &count, block.data(), block.size(), Z_BEST_SPEED) != Z_OK)
					return "replay block compression failed";
				raw = count >= block.size();
			}
			detail::put32(bytes, uint32_t(block.size()));
			detail::put32(bytes, raw ? uint32_t(block.size()) | detail::RAW_BLOCK : uint32_t(count));
			detail::put32(bytes, uint32_t(crc32(0, block.data(), block.size())));
			if (raw) bytes.insert(bytes.end(), block.begin(), block.end());
			else bytes.insert(bytes.end(), compressed.begin(), compressed.begin() + count);
		}
		for (const auto &record : m_archive.records) {
			detail::put32(bytes, uint32_t(record.size()));
			for (uint32_t index : record) detail::put32(bytes, index);
		}
		detail::put32(bytes, uint32_t(crc32(0, bytes.data(), bytes.size())));
		output = std::move(bytes);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay archive";
	}
}

inline std::string builder::finish_stream()
{
	return "streamed replay output directory is unavailable";
}

inline std::string builder::finish_stream(const std::filesystem::path &directory)
{
#if M1_REPLAY_STAGING_SUPPORTED
	if (!disk || directory.empty() || !output_temp.empty()) return "invalid streamed replay output";
	if (auto error = flush_staging(); !error.empty()) return error;
	int dest = -1;
	if (stage_client) {
		if (auto error = stage_client->create_output(directory, output_temp); !error.empty()) return error;
	} else {
		std::error_code ec;
		std::filesystem::create_directories(directory, ec);
		if (ec || !std::filesystem::is_directory(directory, ec))
			return "cannot use replay output directory " + directory.string() +
				(ec ? ": " + ec.message() : ": not a directory");
		output_temp = (directory / "final-XXXXXX").string();
		dest = mkstemp(output_temp.data());
		if (dest < 0) {
			const int failure = errno;
			output_temp.clear();
			return std::string("temporary output creation failed: ") + strerror(failure);
		}
	}
	std::string error;
	try {
		std::vector<uint8_t> pending;
		pending.reserve(256 * 1024);
		uLong checksum = crc32(0, nullptr, 0);
		size_t written_total = 0;
		auto flush = [&]() -> std::string {
			if (std::getenv("M1_BENCH_ENOSPC_SAVE") && written_total >= 256 * 1024) {
				errno = ENOSPC;
				return std::string("archive write failed: ") + strerror(errno);
			}
			size_t offset = 0;
			while (offset < pending.size()) {
				ssize_t count;
				if (stage_client) {
					size_t amount = 0;
					if (auto error = stage_client->write_output(std::span(pending).subspan(offset),
						amount); !error.empty()) return error;
					count = ssize_t(amount);
				} else count = write(dest, pending.data() + offset, pending.size() - offset);
				if (count < 0 && errno == EINTR) continue;
				if (count <= 0) return std::string("archive write failed: ") + strerror(count ? errno : EIO);
				offset += size_t(count);
			}
			written_total += offset;
			pending.clear();
			return {};
		};
		auto append = [&](std::span<const uint8_t> bytes, bool checksummed = true) -> std::string {
			if (written_total > MAX_FILE_BYTES || pending.size() > MAX_FILE_BYTES - written_total ||
				bytes.size() > MAX_FILE_BYTES - written_total - pending.size())
				return "replay archive size limit exceeded";
			if (checksummed) checksum = crc32(checksum, bytes.data(), bytes.size());
			if (pending.size() + bytes.size() > 256 * 1024)
				if (auto error = flush(); !error.empty()) return error;
			pending.insert(pending.end(), bytes.begin(), bytes.end());
			return {};
		};
		auto word = [&](uint32_t value, bool checksummed = true) -> std::string {
			std::array<uint8_t, 4> bytes{};
			for (int i = 0; i < 4; ++i) bytes[i] = uint8_t(value >> (i * 8));
			return append(bytes, checksummed);
		};
		auto write_archive = [&]() -> std::string {
			grouped_output grouped;
			if (grouped_pages)
				if (auto error = prepare_groups(grouped); !error.empty()) return error;
			constexpr uint8_t magic[] = {'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
			if (auto error = append(magic); !error.empty()) return error;
			for (auto value : {grouped_pages ? GROUPED_VERSION : VERSION,
				uint32_t(m_archive.blocks.size()), uint32_t(m_archive.records.size())})
				if (auto error = word(value); !error.empty()) return error;
			if (grouped_pages) {
				if (auto error = word(uint32_t(grouped.groups.size())); !error.empty()) return error;
				for (const auto &group : grouped.groups) {
					if (cancelled()) return "replay storage was cancelled";
					for (auto value : {group.size, uint32_t(group.bytes.size()), group.checksum})
						if (auto error = word(value); !error.empty()) return error;
					if (auto error = append(group.bytes); !error.empty()) return error;
				}
			}
			std::vector<uint8_t> block;
			for (uint32_t i = 0; i < m_archive.blocks.size(); ++i) {
				if (cancelled()) return "replay storage was cancelled";
				if (grouped_pages && grouped.pages[i].group != UINT32_MAX) {
					const auto &page = grouped.pages[i];
					for (auto value : {page.size, detail::GROUPED_BLOCK | page.group, page.anchor})
						if (auto error = word(value); !error.empty()) return error;
					continue;
				}
				if (auto error = read_block(i, block); !error.empty()) return error;
				bool raw = m_archive.raw_blocks[i];
				std::vector<uint8_t> compressed;
				uLongf count = 0;
				if (!raw) {
					compressed.resize(compressBound(block.size()));
					count = compressed.size();
					if (compress2(compressed.data(), &count, block.data(), block.size(), Z_BEST_SPEED) != Z_OK)
						return "replay block compression failed";
					raw = count >= block.size();
				}
				for (auto value : {uint32_t(block.size()),
					raw ? uint32_t(block.size()) | detail::RAW_BLOCK : uint32_t(count),
					uint32_t(crc32(0, block.data(), block.size()))})
					if (auto error = word(value); !error.empty()) return error;
				const auto payload = raw ? std::span<const uint8_t>(block) :
					std::span<const uint8_t>(compressed.data(), size_t(count));
				if (auto error = append(payload); !error.empty()) return error;
			}
			for (const auto &record : m_archive.records) {
				if (cancelled()) return "replay storage was cancelled";
				if (auto error = word(uint32_t(record.size())); !error.empty()) return error;
				for (size_t i = 0; i < record.size(); ++i) {
					if ((i & 4095) == 0 && cancelled()) return "replay storage was cancelled";
					if (auto error = word(record[i]); !error.empty()) return error;
				}
			}
			if (auto error = word(uint32_t(checksum), false); !error.empty()) return error;
			return flush();
		};
		error = write_archive();
		if (error.empty() && stage_client) error = stage_client->finish_output();
		else if (error.empty() && fsync(dest) != 0) error = std::string("archive sync failed: ") + strerror(errno);
	} catch (const std::bad_alloc &) {
		error = "could not allocate replay archive";
	}
	if (!stage_client && close(dest) != 0 && error.empty()) error = std::string("archive close failed: ") + strerror(errno);
	if (!error.empty()) {
		if (stage_client) {
			if (auto cleanup = stage_client->discard_output(); !cleanup.empty())
				return error + "; temporary replay cleanup unconfirmed: " + cleanup;
		} else if (unlink(output_temp.c_str()) != 0)
			return error + "; temporary replay cleanup failed: " + strerror(errno);
		output_temp.clear();
	} else output_ready = true;
	return error;
#else
	return "experimental replay staging is unavailable on this platform";
#endif
}

class grouped_page_loader {
	struct cache_entry {
		uint32_t group;
		std::vector<uint8_t> bytes;
	};
public:
	std::vector<compressed_group> groups;
	std::vector<grouped_page> pages;
	std::vector<uint32_t> offsets;

	size_t retained_bytes() const
	{
		size_t bytes = sizeof(*this) + cache_limit + groups.capacity() * sizeof(compressed_group) +
			pages.capacity() * sizeof(grouped_page) + offsets.capacity() * sizeof(uint32_t);
		for (const auto &group : groups) bytes += group.bytes.capacity();
		return bytes;
	}

	std::string read(size_t index, std::span<uint8_t> output)
	{
		if (index >= pages.size() || pages[index].group >= groups.size())
			return "invalid grouped replay page";
		const auto &page = pages[index];
		if (output.size() != page.size) return "invalid grouped replay page length";
		std::lock_guard lock(mutex);
		auto found = lookup.find(page.group);
		if (found == lookup.end()) {
			const auto &group = groups[page.group];
			std::vector<uint8_t> decoded(group.size);
			uLongf count = decoded.size();
			uLong input = group.bytes.size();
			if (uncompress2(decoded.data(), &count, group.bytes.data(), &input) != Z_OK ||
				count != group.size || input != group.bytes.size() ||
				crc32(0, decoded.data(), decoded.size()) != group.checksum)
				return "invalid replay group data";
			while (!cache.empty() && cache_bytes + decoded.size() > cache_limit) {
				cache_bytes -= cache.back().bytes.size();
				lookup.erase(cache.back().group);
				cache.pop_back();
			}
			cache.push_front({page.group, std::move(decoded)});
			found = lookup.emplace(page.group, cache.begin()).first;
			cache_bytes += cache.front().bytes.size();
		} else cache.splice(cache.begin(), cache, found->second);
		const auto &decoded = found->second->bytes;
		if (offsets[index] > decoded.size() || page.size > decoded.size() - offsets[index])
			return "truncated grouped replay page";
		std::copy_n(decoded.data() + offsets[index], page.size, output.data());
		return {};
	}

	std::string load(size_t index, std::vector<uint8_t> &output)
	{
		if (index >= pages.size() || pages[index].group >= groups.size())
			return "invalid grouped replay page";
		const auto &page = pages[index];
		std::vector<uint8_t> decoded(page.size);
		if (auto error = read(index, decoded); !error.empty()) return error;
		std::vector<uint8_t> result;
		detail::put32(result, page.anchor);
		result.resize(4 + compressBound(page.size));
		uLongf count = result.size() - 4;
		if (compress2(result.data() + 4, &count, decoded.data(), page.size,
			Z_BEST_SPEED) != Z_OK) return "grouped replay page compression failed";
		result.resize(4 + count);
		output = std::move(result);
		return {};
	}
private:
	static constexpr size_t cache_limit = 8 * 1024 * 1024;
	std::list<cache_entry> cache;
	std::unordered_map<uint32_t, std::list<cache_entry>::iterator> lookup;
	size_t cache_bytes = 0;
	std::mutex mutex;
};

inline std::string decode(std::span<const uint8_t> bytes, archive &output, bool lazy_groups = false)
{
	if (bytes.size() < 24 || bytes.size() > MAX_FILE_BYTES) return "invalid replay archive size";
	constexpr uint8_t magic[] = {'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
	if (!std::equal(std::begin(magic), std::end(magic), bytes.begin())) return "invalid replay archive signature";
	size_t offset = 8;
	uint32_t version, block_count, record_count;
	if (!detail::get32(bytes, offset, version) || !detail::get32(bytes, offset, block_count) ||
		!detail::get32(bytes, offset, record_count)) return "truncated replay archive header";
	if (version != 1 && version != VERSION && version != GROUPED_VERSION)
		return "unsupported replay archive version";
	if (block_count > MAX_BLOCKS || record_count > MAX_RECORDS) return "replay archive count limit exceeded";
	size_t checksum_at = bytes.size() - 4;
	uint32_t expected;
	if (!detail::get32(bytes, checksum_at, expected) ||
		crc32(0, bytes.data(), bytes.size() - 4) != expected) return "replay archive checksum differs";
	const auto payload = bytes.first(bytes.size() - 4);
	try {
		archive result;
		std::vector<detail::group_header> groups;
		if (version == GROUPED_VERSION)
			if (auto error = detail::read_groups(payload, offset, block_count, groups); !error.empty()) return error;
		std::shared_ptr<grouped_page_loader> loader;
		if (lazy_groups && !groups.empty()) {
			loader = std::make_shared<grouped_page_loader>();
			loader->pages.resize(block_count);
			loader->offsets.resize(block_count);
			loader->groups.reserve(groups.size());
			for (const auto &group : groups) {
				compressed_group copy{group.raw, group.checksum, {}};
				copy.bytes.assign(payload.begin() + group.offset, payload.begin() + group.offset + group.stored);
				loader->groups.push_back(std::move(copy));
			}
		}
		if (block_count > (payload.size() - offset) / 12) return "truncated replay blocks";
		result.blocks.reserve(block_count);
		result.raw_blocks.reserve(block_count);
		size_t total = 0, references = 0;
		size_t group_pos = 0;
		uint32_t current_group = UINT32_MAX;
		std::vector<uint8_t> group_data;
		for (uint32_t i = 0; i < block_count; ++i) {
			detail::block_header header;
			if (auto error = detail::read_block_header(payload, offset, version, header); !error.empty()) return error;
			std::vector<uint8_t> block;
			if (header.grouped) {
				if (header.group >= groups.size() || (header.checksum != UINT32_MAX && header.checksum >= i))
					return "invalid grouped replay reference";
				if (header.group != current_group) {
					if ((current_group == UINT32_MAX && header.group != 0) ||
						(current_group != UINT32_MAX &&
							(header.group != current_group + 1 || group_pos != groups[current_group].raw)))
						return "invalid replay group order";
					current_group = header.group;
					group_pos = 0;
					if (!loader) {
						const auto &group = groups[current_group];
						group_data.resize(group.raw);
						uLongf size = group.raw;
						uLong source = group.stored;
						if (uncompress2(group_data.data(), &size, payload.data() + group.offset, &source) != Z_OK ||
							size != group.raw || source != group.stored ||
							crc32(0, group_data.data(), group_data.size()) != group.checksum)
							return "invalid replay group data";
					}
				}
				if (header.raw > groups[current_group].raw - group_pos) return "truncated grouped replay page";
				if (loader) {
					loader->pages[i] = {header.group, header.raw, header.checksum};
					loader->offsets[i] = uint32_t(group_pos);
				} else {
					detail::put32(block, header.checksum);
					const size_t max_size = compressBound(header.raw);
					block.resize(4 + max_size);
					uLongf size = max_size;
					if (compress2(block.data() + 4, &size, group_data.data() + group_pos, header.raw,
						Z_BEST_SPEED) != Z_OK) return "grouped replay page compression failed";
					block.resize(4 + size);
				}
				group_pos += header.raw;
			} else {
				if (auto error = detail::decode_block(payload.subspan(offset, header.stored), header, block);
					!error.empty()) return error;
				offset += header.stored;
			}
			if (block.size() > MAX_TOTAL_BYTES - total) return "invalid replay block length";
			total += block.size();
			result.blocks.push_back(std::move(block));
			result.raw_blocks.push_back(header.grouped || header.uncompressed);
		}
		if (!groups.empty() &&
			(current_group != groups.size() - 1 || group_pos != groups.back().raw))
			return "incomplete replay groups";
		if (loader) {
			result.grouped_pages = loader;
			result.staged_loader = [loader](size_t index, std::vector<uint8_t> &block) {
				return loader->load(index, block);
			};
		}
		if (record_count > (payload.size() - offset) / 4) return "truncated replay records";
		result.records.reserve(record_count);
		for (uint32_t i = 0; i < record_count; ++i) {
			uint32_t count;
			if (!detail::get32(payload, offset, count) || count > MAX_REFERENCES - references ||
				count > (payload.size() - offset) / 4) return "invalid replay record length";
			std::vector<uint32_t> record;
			record.reserve(count);
			for (uint32_t j = 0; j < count; ++j) {
				uint32_t index;
				if (!detail::get32(payload, offset, index) || index >= result.blocks.size())
					return "invalid replay block reference";
				record.push_back(index);
			}
			references += count;
			result.records.push_back(std::move(record));
		}
		if (offset != payload.size()) return "unexpected data in replay archive";
		output = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay archive";
	}
}

}
