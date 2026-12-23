#pragma once

#include "replay_block_codec.h"
#include <array>
#include <bit>
#include <cstring>

namespace replay_pages {

constexpr uint32_t VERSION = 3;
constexpr size_t PAGE_BYTES = 4096;
constexpr size_t MAX_REGIONS = 16;
static_assert(std::endian::native == std::endian::little || std::endian::native == std::endian::big);

struct region {
	std::span<const uint8_t> bytes;
	uint32_t word_bytes;
	std::span<const size_t> sections{};
};

struct layout {
	size_t bytes;
	uint32_t word_bytes;
	bool exact = true;
};

inline bool valid_word_size(uint32_t size) { return size == 1 || size == 2 || size == 4 || size == 8; }

class encoder {
public:
	explicit encoder(replay_blocks::builder &builder) : builder(builder) {}

	std::string add_page(size_t region_index, size_t offset, std::span<const uint8_t> page, uint32_t &index,
		size_t section_index = 0)
	{
		auto &sections = regions[region_index];
		if (sections.size() <= section_index) sections.resize(section_index + 1);
		auto &cache = sections[section_index];
		const size_t number = offset / PAGE_BYTES;
		if (cache.indices.size() <= number) {
			cache.indices.resize(number + 1, UINT32_MAX);
			cache.lengths.resize(number + 1, 0);
			cache.anchors.resize(number + 1);
		}
		if (cache.bytes.size() < offset + page.size()) cache.bytes.resize(offset + page.size());
		if (cache.base_bytes.size() < offset + page.size()) cache.base_bytes.resize(offset + page.size());
		if (cache.indices[number] != UINT32_MAX && cache.lengths[number] == page.size() &&
			std::equal(page.begin(), page.end(), cache.bytes.begin() + offset)) {
			index = cache.indices[number];
			return {};
		}
		std::array<uint8_t, PAGE_BYTES + 32> compressed;
		uLongf count = compressed.size();
		if (compress2(compressed.data(), &count, page.data(), page.size(), Z_BEST_SPEED) != Z_OK)
			return "replay page compression failed";
		auto &anchor = cache.anchors[number];
		std::array<uint8_t, PAGE_BYTES> delta;
		std::array<uint8_t, PAGE_BYTES + 32> compressed_delta;
		uLongf delta_count = compressed_delta.size();
		bool use_delta = false;
		if (anchor.index != UINT32_MAX && anchor.length == page.size() && anchor.updates < 32) {
			for (size_t i = 0; i < page.size(); ++i)
				delta[i] = page[i] ^ cache.base_bytes[offset + i];
			if (compress2(compressed_delta.data(), &delta_count, delta.data(), page.size(), Z_BEST_SPEED) != Z_OK)
				return "replay page delta compression failed";
			use_delta = delta_count < count;
		}
		std::vector<uint8_t> stored;
		replay_blocks::detail::put32(stored, use_delta ? anchor.index : UINT32_MAX);
		const auto payload = use_delta ? std::span(compressed_delta.data(), size_t(delta_count))
			: std::span(compressed.data(), size_t(count));
		stored.insert(stored.end(), payload.begin(), payload.end());
		if (auto error = builder.add_block(stored, index, true, uint16_t(page.size())); !error.empty())
			return error;
		if (use_delta) {
			++anchor.updates;
		} else {
			anchor = {index, page.size(), 0};
			std::copy(page.begin(), page.end(), cache.base_bytes.begin() + offset);
		}
		std::copy(page.begin(), page.end(), cache.bytes.begin() + offset);
		cache.indices[number] = index;
		cache.lengths[number] = page.size();
		return {};
	}

private:
	struct page_anchor {
		uint32_t index = UINT32_MAX;
		size_t length = 0;
		unsigned updates = 0;
	};
	struct region_cache {
		std::vector<uint8_t> bytes, base_bytes;
		std::vector<uint32_t> indices;
		std::vector<size_t> lengths;
		std::vector<page_anchor> anchors;
	};
	replay_blocks::builder &builder;
	std::array<std::vector<region_cache>, MAX_REGIONS> regions;
};

inline std::string append(replay_blocks::builder &builder, std::span<const region> regions, size_t &record_index,
	encoder *compressed = nullptr)
{
	if (regions.empty() || regions.size() > MAX_REGIONS) return "invalid replay memory region count";
	size_t total = 0;
	for (const auto &item : regions) {
		if (!valid_word_size(item.word_bytes) || item.bytes.empty() ||
			item.bytes.size() % item.word_bytes || item.bytes.size() > replay_blocks::MAX_TOTAL_BYTES - total)
			return "invalid replay memory region";
		size_t previous = 0;
		for (size_t offset : item.sections) {
			if (offset < previous || offset > item.bytes.size() || offset % item.word_bytes)
				return "invalid replay memory sections";
			previous = offset;
		}
		if (!item.sections.empty() && item.sections.front() != 0) return "invalid replay memory sections";
		total += item.bytes.size();
	}
	try {
		encoder local(builder);
		auto &pages = compressed ? *compressed : local;
		std::vector<uint8_t> descriptor{'M', '1', 'P', 'A', 'G', 'E', 'S', 0};
		replay_blocks::detail::put32(descriptor, VERSION);
		replay_blocks::detail::put32(descriptor, uint32_t(regions.size()));
		for (size_t region_index = 0; region_index < regions.size(); ++region_index) {
			const auto &item = regions[region_index];
			std::vector<uint8_t> table;
			std::vector<uint32_t> tables;
			std::array<uint8_t, PAGE_BYTES> page;
			size_t section = 0, section_begin = 0, page_count = 0;
			for (size_t offset = 0; offset < item.bytes.size();) {
				while (section + 1 < item.sections.size() && item.sections[section + 1] <= offset)
					section_begin = item.sections[++section];
				const size_t end = section + 1 < item.sections.size()
					? item.sections[section + 1] : item.bytes.size();
				const size_t count = std::min(PAGE_BYTES, end - offset);
				if constexpr (std::endian::native == std::endian::little)
					std::memcpy(page.data(), item.bytes.data() + offset, count);
				else
					for (size_t i = 0; i < count; ++i)
						page[i] = item.bytes[offset + (i / item.word_bytes) * item.word_bytes +
							item.word_bytes - 1 - i % item.word_bytes];
				uint32_t index;
				const auto bytes = std::span(page.data(), count);
				const auto error = pages.add_page(region_index, offset - section_begin, bytes, index, section);
				if (!error.empty()) return error;
				replay_blocks::detail::put32(table, index);
				replay_blocks::detail::put32(table, uint32_t(count));
				++page_count;
				offset += count;
				if (table.size() == replay_blocks::MAX_BLOCK_BYTES || offset == item.bytes.size()) {
					if (auto error = builder.add_block(table, index); !error.empty()) return error;
					tables.push_back(index);
					table.clear();
				}
			}
			replay_blocks::detail::put32(descriptor, uint32_t(item.bytes.size()));
			replay_blocks::detail::put32(descriptor, item.word_bytes);
			replay_blocks::detail::put32(descriptor, uint32_t(page_count));
			replay_blocks::detail::put32(descriptor, uint32_t(tables.size()));
			for (uint32_t index : tables) replay_blocks::detail::put32(descriptor, index);
		}
		uint32_t descriptor_index;
		if (auto error = builder.add_block(descriptor, descriptor_index); !error.empty()) return error;
		const size_t index = builder.data().records.size();
		if (auto error = builder.add_record(std::span(&descriptor_index, 1)); !error.empty()) return error;
		record_index = index;
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay memory pages";
	}
}

inline std::string inflate_page(std::span<const uint8_t> stored, std::span<uint8_t> page)
{
	uLongf size = page.size();
	uLong source = stored.size();
	if (uncompress2(page.data(), &size, stored.data(), &source) != Z_OK ||
		size != page.size() || source != stored.size()) return "invalid compressed replay page";
	return {};
}

inline std::string read_delta_page(const replay_blocks::archive &archive, uint32_t index,
	std::span<uint8_t> page)
{
	if (index >= archive.blocks.size() || page.empty() || page.size() > PAGE_BYTES)
		return "invalid replay delta page";
	const auto &stored = replay_blocks::block(archive, index);
	size_t offset = 0;
	uint32_t base;
	if (!replay_blocks::detail::get32(stored, offset, base)) return "truncated replay page base";
	if (auto error = inflate_page(std::span(stored).subspan(offset), page); !error.empty()) return error;
	if (base == UINT32_MAX) return {};
	// Bases must be earlier, full pages: no chains, cycles, or unbounded seek work.
	if (base >= index) return "invalid replay page base reference";
	const auto &anchor = replay_blocks::block(archive, base);
	offset = 0;
	uint32_t parent;
	if (!replay_blocks::detail::get32(anchor, offset, parent) || parent != UINT32_MAX)
		return "invalid replay page base";
	std::array<uint8_t, PAGE_BYTES> inflated;
	const auto bytes = std::span(inflated.data(), page.size());
	if (auto error = inflate_page(std::span(anchor).subspan(offset), bytes); !error.empty()) return error;
	for (size_t i = 0; i < page.size(); ++i) page[i] ^= bytes[i];
	return {};
}

template<typename BeginRegion, typename VisitPage>
std::string visit(const replay_blocks::archive &archive, size_t record_index,
	std::span<const layout> layouts, BeginRegion begin_region, VisitPage visit_page)
{
	if (layouts.empty() || layouts.size() > MAX_REGIONS || record_index >= archive.records.size() ||
		archive.records[record_index].size() != 1 || archive.records[record_index][0] >= archive.blocks.size())
		return "invalid replay memory record";
	const auto &descriptor = replay_blocks::block(archive, archive.records[record_index][0]);
	constexpr uint8_t magic[] = {'M', '1', 'P', 'A', 'G', 'E', 'S', 0};
	if (descriptor.size() < 16 || descriptor.size() > replay_blocks::MAX_BLOCK_BYTES ||
		!std::equal(std::begin(magic), std::end(magic), descriptor.begin()))
		return "invalid replay memory descriptor";
	size_t offset = 8, total = 0;
	uint32_t version, count;
	if (!replay_blocks::detail::get32(descriptor, offset, version) ||
		!replay_blocks::detail::get32(descriptor, offset, count)) return "truncated replay memory descriptor";
	if (version != VERSION) return "unsupported replay memory version";
	if (count != layouts.size()) return "replay memory region count differs";
	try {
		size_t region = 0;
		for (const auto &expected : layouts) {
			uint32_t bytes, word, tables, stored_pages;
			if (!replay_blocks::detail::get32(descriptor, offset, bytes) ||
				!replay_blocks::detail::get32(descriptor, offset, word) ||
				!replay_blocks::detail::get32(descriptor, offset, stored_pages) ||
				!replay_blocks::detail::get32(descriptor, offset, tables))
				return "truncated replay memory region";
			if (!bytes || !valid_word_size(word) || word != expected.word_bytes || bytes % word ||
				(expected.exact ? bytes != expected.bytes : bytes > expected.bytes) ||
				bytes > replay_blocks::MAX_TOTAL_BYTES - total)
				return "invalid replay memory region size";
			total += bytes;
			const size_t minimum_pages = (size_t(bytes) + PAGE_BYTES - 1) / PAGE_BYTES;
			const size_t pages = stored_pages;
			if (pages < minimum_pages || pages > bytes / word) return "invalid replay page count";
			constexpr size_t entry_bytes = 8;
			const size_t per_table = replay_blocks::MAX_BLOCK_BYTES / entry_bytes;
			if (tables != (pages + per_table - 1) / per_table ||
				tables > (descriptor.size() - offset) / 4) return "invalid replay page table count";
			if (auto error = begin_region(region, bytes, word); !error.empty()) return error;
			size_t pos = 0;
			for (uint32_t i = 0; i < tables; ++i) {
				uint32_t table_index;
				if (!replay_blocks::detail::get32(descriptor, offset, table_index) ||
					table_index >= archive.blocks.size()) return "invalid replay page table reference";
				const auto &table = replay_blocks::block(archive, table_index);
				const size_t remaining_pages = pages - size_t(i) * per_table;
				const size_t entries = std::min(per_table, remaining_pages);
				if (table.size() != entries * entry_bytes) return "invalid replay page table length";
				size_t cursor = 0;
				for (size_t j = 0; j < entries; ++j) {
					uint32_t page_index;
					if (!replay_blocks::detail::get32(table, cursor, page_index) ||
						page_index >= archive.blocks.size()) return "invalid replay page reference";
					uint32_t length;
					if (!replay_blocks::detail::get32(table, cursor, length))
						return "truncated replay page length";
					const size_t page_bytes = length;
					if (!page_bytes || page_bytes > PAGE_BYTES || page_bytes > bytes - pos || page_bytes % word)
						return "invalid replay page length";
					if (auto error = visit_page(region, pos, page_index, page_bytes, word); !error.empty())
						return error;
					pos += page_bytes;
				}
			}
			if (pos != bytes) return "incomplete replay memory region";
			++region;
		}
		if (offset != descriptor.size()) return "unexpected replay memory descriptor data";
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay memory pages";
	}
}

inline std::string read(const replay_blocks::archive &archive, size_t record_index,
	std::span<const layout> layouts, std::vector<std::vector<uint8_t>> &output)
{
	std::vector<std::vector<uint8_t>> result;
	const auto error = visit(archive, record_index, layouts,
		[&](size_t, size_t bytes, uint32_t) -> std::string {
			result.emplace_back(bytes);
			return {};
		},
		[&](size_t region, size_t pos, uint32_t index, size_t bytes, uint32_t word) -> std::string {
			std::array<uint8_t, PAGE_BYTES> inflated;
			const auto page = std::span(inflated.data(), bytes);
			if (auto error = read_delta_page(archive, index, page); !error.empty()) return error;
			if constexpr (std::endian::native == std::endian::little)
				std::memcpy(result[region].data() + pos, page.data(), bytes);
			else
				for (size_t k = 0; k < bytes; ++k)
					result[region][pos + k] = page[(k / word) * word + word - 1 - k % word];
			return {};
		});
	if (error.empty()) output = std::move(result);
	return error;
}

}
