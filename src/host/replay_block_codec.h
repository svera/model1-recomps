#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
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
constexpr size_t MAX_FILE_BYTES = MAX_TOTAL_BYTES + MAX_BLOCKS * 32 +
	MAX_REFERENCES * 4 + MAX_RECORDS * 4 + 24;

struct archive {
	std::vector<std::vector<uint8_t>> blocks;
	std::vector<std::vector<uint32_t>> records;
	std::vector<uint8_t> raw_blocks;
};

class builder {
public:
	std::string add_block(std::span<const uint8_t> bytes, uint32_t &index, bool already_compressed = false)
	{
		if (bytes.empty() || bytes.size() > MAX_BLOCK_BYTES) return "invalid replay block size";
		const uLong hash = crc32(0, bytes.data(), bytes.size());
		const auto [begin, end] = m_index.equal_range(hash);
		for (auto it = begin; it != end; ++it) {
			const auto &candidate = m_archive.blocks[it->second];
			if (candidate.size() == bytes.size() && std::equal(candidate.begin(), candidate.end(), bytes.begin())) {
				index = it->second;
				if (already_compressed) m_archive.raw_blocks[index] = 1;
				return {};
			}
		}
		if (m_archive.blocks.size() >= MAX_BLOCKS) return "replay block count limit exceeded";
		if (bytes.size() > MAX_TOTAL_BYTES - m_total) return "replay block data limit exceeded";
		try {
			index = uint32_t(m_archive.blocks.size());
			m_archive.blocks.emplace_back(bytes.begin(), bytes.end());
			try {
				m_archive.raw_blocks.push_back(already_compressed);
				try {
					m_index.emplace(hash, index);
				} catch (const std::bad_alloc &) {
					m_archive.raw_blocks.pop_back();
					throw;
				}
			} catch (const std::bad_alloc &) {
				m_archive.blocks.pop_back();
				throw;
			}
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

private:
	archive m_archive;
	std::unordered_multimap<uLong, uint32_t> m_index;
	size_t m_total = 0, m_references = 0;
};

namespace detail {
// The flag describes the outer block; its contents may themselves be compressed.
constexpr uint32_t RAW_BLOCK = 0x80000000u;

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
};

inline std::string read_block_header(std::span<const uint8_t> bytes, size_t &offset, uint32_t version,
	block_header &header)
{
	uint32_t stored;
	if (!get32(bytes, offset, header.raw) || !get32(bytes, offset, stored) ||
		!get32(bytes, offset, header.checksum)) return "truncated replay block header";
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
	if (!header.raw || header.raw > MAX_BLOCK_BYTES || !header.stored ||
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

inline std::string decode(std::span<const uint8_t> bytes, archive &output)
{
	if (bytes.size() < 24 || bytes.size() > MAX_FILE_BYTES) return "invalid replay archive size";
	constexpr uint8_t magic[] = {'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
	if (!std::equal(std::begin(magic), std::end(magic), bytes.begin())) return "invalid replay archive signature";
	size_t offset = 8;
	uint32_t version, block_count, record_count;
	if (!detail::get32(bytes, offset, version) || !detail::get32(bytes, offset, block_count) ||
		!detail::get32(bytes, offset, record_count)) return "truncated replay archive header";
	if (version != 1 && version != VERSION) return "unsupported replay archive version";
	if (block_count > MAX_BLOCKS || record_count > MAX_RECORDS) return "replay archive count limit exceeded";
	size_t checksum_at = bytes.size() - 4;
	uint32_t expected;
	if (!detail::get32(bytes, checksum_at, expected) ||
		crc32(0, bytes.data(), bytes.size() - 4) != expected) return "replay archive checksum differs";
	const auto payload = bytes.first(bytes.size() - 4);
	try {
		archive result;
		if (block_count > (payload.size() - offset) / 12) return "truncated replay blocks";
		result.blocks.reserve(block_count);
		result.raw_blocks.reserve(block_count);
		size_t total = 0, references = 0;
		for (uint32_t i = 0; i < block_count; ++i) {
			detail::block_header header;
			if (auto error = detail::read_block_header(payload, offset, version, header); !error.empty()) return error;
			if (header.raw > MAX_TOTAL_BYTES - total) return "invalid replay block length";
			std::vector<uint8_t> block;
			if (auto error = detail::decode_block(payload.subspan(offset, header.stored), header, block);
				!error.empty()) return error;
			offset += header.stored;
			total += header.raw;
			result.blocks.push_back(std::move(block));
			result.raw_blocks.push_back(header.uncompressed);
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
