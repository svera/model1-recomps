#include "../src/host/replay_block_codec.h"
#include "../src/host/replay_pages.h"
#include "../src/host/race_replay_file.h"
#include "../src/host/replay_file_store.h"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

int main()
{
	using namespace replay_blocks;
	{
		race_replay_file::detail::progressive_scene_order order;
		std::array<bool, 8> ready{};
		const auto next = [&] { return order.next(ready.size(), [&](size_t i) { return ready[i]; }); };
		assert(next() == 0);
		ready[0] = true;
		order.request(5);
		order.request(7);
		order.prefetch(6);
		assert(next() == 7);
		ready[7] = true;
		assert(next() == 1);
		ready[1] = true;
		order.prefetch(6);
		order.request(4);
		assert(next() == 4);
		ready[4] = true;
		order.request(4);
		assert(next() == 2);
		ready[2] = true;
		order.request(6);
		order.cancel();
		assert(next() == 3);
		ready[3] = true;
		assert(next() == 5);
		ready[5] = true;
		assert(next() == 6);
		ready[6] = true;
		assert(!next());
	}
	builder source;
	std::vector<uint8_t> first(4096, 42), second(4096, 17);
	uint32_t a, b, same;
	assert(source.add_block(first, a).empty());
	assert(source.add_block(second, b).empty());
	assert(source.add_block(first, same).empty());
	assert(a == same && a != b && source.data().blocks.size() == 2);
	const std::vector<uint32_t> one{a, b}, two{b, a}, bad{2};
	assert(source.add_record(one).empty());
	assert(source.add_record(two).empty());
	assert(!source.add_record(bad).empty());
	std::vector<uint8_t> too_large(MAX_BLOCK_BYTES + 1);
	assert(!source.add_block(too_large, same).empty());
	assert(!source.add_block({}, same).empty());

	std::vector<uint8_t> bytes;
	assert(encode(source.data(), bytes).empty());
	archive decoded;
	assert(decode(bytes, decoded).empty());
	assert(decoded.blocks == source.data().blocks && decoded.records == source.data().records);
	assert(decoded.blocks[decoded.records[1][0]] == second);
	assert(decoded.blocks[decoded.records[0][0]] == first);

	{
		builder many;
		uint32_t index = 0;
		for (uint32_t i = 0; i <= 262144; ++i) {
			const std::array<uint8_t, 4> block{
				uint8_t(i), uint8_t(i >> 8), uint8_t(i >> 16), uint8_t(i >> 24)};
			assert(many.add_block(block, index).empty());
		}
		assert(many.add_record(std::span(&index, 1)).empty());
		std::vector<uint8_t> large_file;
		assert(encode(many.data(), large_file).empty());
		archive restored;
		assert(decode(large_file, restored).empty());
		assert(restored.blocks.size() == 262145 && restored.records[0][0] == index);
		assert(restored.blocks[index] == std::vector<uint8_t>({0, 0, 4, 0}));
	}

	const auto reject = [&](const std::vector<uint8_t> &bad_bytes) {
		archive target = decoded;
		assert(!decode(bad_bytes, target).empty());
		assert(target.blocks == decoded.blocks && target.records == decoded.records);
	};
	auto corrupt = bytes;
	corrupt[8] = 3;
	reject(corrupt);
	corrupt = bytes;
	corrupt[0] = 0;
	reject(corrupt);
	corrupt = bytes;
	corrupt[20] ^= 1;
	reject(corrupt);
	for (size_t size = 0; size < bytes.size(); ++size)
		reject(std::vector<uint8_t>(bytes.begin(), bytes.begin() + size));
	auto checksum = [](std::vector<uint8_t> &data) {
		const uint32_t sum = uint32_t(crc32(0, data.data(), data.size() - 4));
		for (int i = 0; i < 4; ++i) data[data.size() - 4 + i] = uint8_t(sum >> (i * 8));
	};
	{
		std::vector<uint8_t> grouped{'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
		for (uint32_t value : {GROUPED_VERSION, 4u, 1u, 2u}) detail::put32(grouped, value);
		std::vector<uint8_t> group0(8192, 0), group1(67, 9);
		std::fill(group0.begin(), group0.begin() + 4096, 42);
		group0[4096] = 3;
		auto add_group = [&](const std::vector<uint8_t> &raw) {
			std::vector<uint8_t> compressed(compressBound(raw.size()));
			uLongf count = compressed.size();
			assert(compress2(compressed.data(), &count, raw.data(), raw.size(), Z_BEST_COMPRESSION) == Z_OK);
			detail::put32(grouped, uint32_t(raw.size()));
			detail::put32(grouped, uint32_t(count));
			detail::put32(grouped, uint32_t(crc32(0, raw.data(), raw.size())));
			grouped.insert(grouped.end(), compressed.begin(), compressed.begin() + count);
		};
		add_group(group0);
		add_group(group1);
		const size_t headers = grouped.size();
		for (uint32_t value : {4096u, detail::GROUPED_BLOCK, UINT32_MAX}) detail::put32(grouped, value);
		const std::vector<uint8_t> plain{1, 2, 3};
		for (uint32_t value : {uint32_t(plain.size()), uint32_t(plain.size()) | detail::RAW_BLOCK,
			uint32_t(crc32(0, plain.data(), plain.size()))}) detail::put32(grouped, value);
		grouped.insert(grouped.end(), plain.begin(), plain.end());
		for (uint32_t value : {4096u, detail::GROUPED_BLOCK, 0u,
			67u, detail::GROUPED_BLOCK | 1u, UINT32_MAX, 4u, 0u, 1u, 2u, 3u})
			detail::put32(grouped, value);
		detail::put32(grouped, 0);
		checksum(grouped);
		archive restored;
		assert(decode(grouped, restored).empty() && restored.records.size() == 1 &&
			restored.records[0] == std::vector<uint32_t>({0, 1, 2, 3}) && restored.blocks[1] == plain);
		std::array<uint8_t, 4096> page;
		assert(replay_pages::read_delta_page(restored, 0, page).empty() &&
			std::equal(page.begin(), page.end(), group0.begin()));
		assert(replay_pages::read_delta_page(restored, 2, page).empty() &&
			page[0] == (42 ^ 3) && page[1] == 42);
		std::array<uint8_t, 67> short_page;
		assert(replay_pages::read_delta_page(restored, 3, short_page).empty() &&
			std::equal(short_page.begin(), short_page.end(), group1.begin()));
		race_replay_file::detail::archive_index index;
		assert(race_replay_file::detail::index_archive(grouped, index).empty());
		archive lazy;
		assert(decode(grouped, lazy, true).empty());
		auto retained_pages = lazy.grouped_pages;
		assert(retained_pages);
		std::array<uint8_t, 4096> raw_page;
		assert(retained_pages->read(2, raw_page).empty() &&
			std::equal(raw_page.begin(), raw_page.end(), group0.begin() + 4096));
		assert(!retained_pages->read(1, raw_page).empty());
		assert(replay_pages::read_delta_page(lazy, 2, page).empty() &&
			page[0] == (42 ^ 3) && page[1] == 42);
		release_staged_blocks(lazy);
		assert(replay_pages::read_delta_page(lazy, 3, short_page).empty() &&
			std::equal(short_page.begin(), short_page.end(), group1.begin()));
		lazy = {};
		std::atomic<bool> concurrent_ok{true};
		std::vector<std::thread> readers;
		for (int i = 0; i < 4; ++i) readers.emplace_back([&, i] {
			for (int n = 0; n < 100; ++n) {
				if (i % 2) {
					std::array<uint8_t, 67> data;
					if (!retained_pages->read(3, data).empty() ||
						!std::equal(data.begin(), data.end(), group1.begin())) concurrent_ok = false;
				} else {
					std::array<uint8_t, 4096> data;
					if (!retained_pages->read(0, data).empty() ||
						!std::equal(data.begin(), data.end(), group0.begin())) concurrent_ok = false;
				}
			}
		});
		for (auto &reader : readers) reader.join();
		assert(concurrent_ok);
		auto bad = grouped;
		bad[32] ^= 0x80;
		checksum(bad);
		assert(!decode(bad, restored).empty());
		assert(decode(bad, lazy, true).empty());
		assert(!lazy.grouped_pages->read(0, raw_page).empty());
		bool rejected = false;
		try {
			(void)replay_pages::read_delta_page(lazy, 0, page);
		} catch (const std::runtime_error &) {
			rejected = true;
		}
		assert(rejected);
		bad = grouped;
		bad[headers + 4] = 1;
		checksum(bad);
		assert(!decode(bad, restored).empty() && !race_replay_file::detail::index_archive(bad, index).empty());
		bad = grouped;
		bad[headers] = 0;
		bad[headers + 1] = 0;
		checksum(bad);
		assert(!decode(bad, restored).empty() && !race_replay_file::detail::index_archive(bad, index).empty());
	}
	{
		builder pages;
		pages.enable_grouped_pages();
		replay_pages::encoder encoder(pages);
		std::array<uint8_t, 4096> page{};
		page[17] = 4;
		uint32_t first_page, next_page;
		assert(encoder.add_page(0, 0, page, first_page).empty());
		page[18] = 8;
		assert(encoder.add_page(0, 0, page, next_page).empty());
		const std::array refs{first_page, next_page};
		assert(pages.add_record(refs).empty());
		std::vector<uint8_t> grouped;
		assert(pages.finish(grouped).empty());
		size_t offset = 8;
		uint32_t version;
		assert(detail::get32(grouped, offset, version) && version == GROUPED_VERSION);
		race_replay_file::detail::archive_index grouped_index;
		assert(race_replay_file::detail::index_archive(grouped, grouped_index).empty());
		assert(grouped_index.blocks[first_page].header.grouped && grouped_index.blocks[next_page].header.grouped);
		archive restored;
		assert(decode(grouped, restored, true).empty());
		std::array<uint8_t, 4096> decoded_page{};
		assert(replay_pages::read_delta_page(restored, next_page, decoded_page).empty() && decoded_page == page);
		auto snapshot = pages.snapshot();
		std::vector<uint8_t> snapshot_file;
		assert(snapshot->finish(snapshot_file).empty() && snapshot_file == grouped);
		uint32_t duplicate;
		assert(pages.add_block(pages.data().blocks[first_page], duplicate, true).empty() && duplicate == first_page);
		assert(pages.finish(grouped).empty());
		assert(race_replay_file::detail::index_archive(grouped, grouped_index).empty());
		assert(!grouped_index.blocks[first_page].header.grouped && grouped_index.blocks[next_page].header.grouped);
		assert(decode(grouped, restored, true).empty());
		assert(replay_pages::read_delta_page(restored, next_page, decoded_page).empty() && decoded_page == page);
	}
#if M1_REPLAY_STAGING_SUPPORTED
	{
		const auto directory = std::filesystem::temp_directory_path() /
			("m1-grouped-save-test-" +
				std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		assert(std::filesystem::create_directory(directory));
		{
			builder staged(directory);
			staged.enable_grouped_pages();
			assert(staged.set_output_directory(directory).empty());
			replay_pages::encoder encoder(staged);
			std::array<uint8_t, 4096> page;
			uint32_t state = 0x12345678, index = 0;
			for (size_t i = 0; i < 200; ++i) {
				for (auto &byte : page) {
					state ^= state << 13;
					state ^= state >> 17;
					state ^= state << 5;
					byte = uint8_t(state);
				}
				assert(encoder.add_page(0, i * page.size(), page, index).empty());
			}
			assert(staged.add_record(std::span(&index, 1)).empty());
			assert(setenv("M1_BENCH_ENOSPC_SAVE", "1", 1) == 0);
			std::vector<uint8_t> file;
			const auto error = staged.finish(file);
			assert(unsetenv("M1_BENCH_ENOSPC_SAVE") == 0);
			assert(error.find("archive write failed") != std::string::npos);
			assert(std::filesystem::is_empty(directory));
		}
		assert(std::filesystem::remove(directory));
	}
#else
	{
		bool rejected = false;
		try {
			builder staged(std::filesystem::temp_directory_path());
		} catch (const std::runtime_error &error) {
			rejected = std::string(error.what()) == "experimental replay staging is unavailable on this platform";
		}
		assert(rejected);
	}
#endif
	{
		auto legacy = bytes;
		legacy[8] = 1;
		checksum(legacy);
		archive restored;
		assert(decode(legacy, restored).empty() && restored.blocks == decoded.blocks);
		race_replay_file::detail::archive_index index;
		assert(race_replay_file::detail::index_archive(legacy, index).empty());
		std::vector<uint8_t> block;
		assert(race_replay_file::detail::decode_indexed_block(legacy, index.blocks[0], block).empty() &&
			block == first);
	}
	{
		builder mixed;
		std::vector<uint8_t> precompressed(1024);
		for (size_t i = 0; i < precompressed.size(); ++i) precompressed[i] = uint8_t(i * 37);
		uint32_t compressed_index, raw_index, duplicate;
		assert(mixed.add_block(first, compressed_index).empty());
		assert(mixed.add_block(precompressed, raw_index).empty());
		assert(mixed.add_block(precompressed, duplicate, true).empty() && duplicate == raw_index);
		const std::array refs{compressed_index, raw_index};
		assert(mixed.add_record(refs).empty());
		std::vector<uint8_t> file;
		assert(encode(mixed.data(), file).empty());
		auto invalid_hints = mixed.data();
		invalid_hints.raw_blocks.pop_back();
		auto preserved_file = file;
		assert(!encode(invalid_hints, file).empty() && file == preserved_file);
		archive restored;
		assert(decode(file, restored).empty() && restored.blocks == mixed.data().blocks);
		assert(restored.raw_blocks == std::vector<uint8_t>({0, 1}));
		race_replay_file::detail::archive_index index;
		assert(race_replay_file::detail::index_archive(file, index).empty());
		assert(!index.blocks[0].header.uncompressed && index.blocks[1].header.uncompressed);
		std::vector<uint8_t> block;
		assert(race_replay_file::detail::decode_indexed_block(file, index.blocks[1], block).empty() &&
			block == precompressed);
		auto bad = file;
		bad[index.blocks[1].offset] ^= 1;
		checksum(bad);
		archive unchanged = restored;
		assert(!decode(bad, unchanged).empty() && unchanged.blocks == restored.blocks);
		assert(!race_replay_file::detail::decode_indexed_block(bad, index.blocks[1], block).empty() &&
			block == precompressed);
		bad = file;
		bad[index.blocks[1].offset - 8] ^= 1;
		checksum(bad);
		assert(!decode(bad, unchanged).empty() && unchanged.blocks == restored.blocks);
		assert(!race_replay_file::detail::index_archive(bad, index).empty());
	}
	corrupt = bytes;
	// The last reference precedes the archive checksum.
	corrupt[corrupt.size() - 8] = 2;
	checksum(corrupt);
	reject(corrupt);
	corrupt = bytes;
	// Corrupt the first compressed block while preserving the outer checksum.
	corrupt[32] ^= 0x80;
	checksum(corrupt);
	reject(corrupt);
	corrupt = bytes;
	corrupt[20] = 0;
	corrupt[21] = 0;
	checksum(corrupt);
	reject(corrupt);
	corrupt = bytes;
	corrupt[12] = 0xff;
	corrupt[13] = 0xff;
	corrupt[14] = 0xff;
	corrupt[15] = 0xff;
	checksum(corrupt);
	reject(corrupt);
	archive invalid = decoded;
	invalid.records[0][0] = 2;
	auto old = bytes;
	assert(!encode(invalid, bytes).empty() && bytes == old);
	{
		replay_blocks::builder pages;
		std::array<uint32_t, 1025> words{};
		words[0] = 0x11223344;
		const std::vector<uint8_t> raw{3, 5, 7};
		const std::array regions{
			replay_pages::region{raw, 1},
			replay_pages::region{{reinterpret_cast<const uint8_t *>(words.data()), sizeof(words)}, 4}};
		const std::array layouts{
			replay_pages::layout{raw.size(), 1}, replay_pages::layout{sizeof(words), 4}};
		size_t first, identical, changed;
		assert(replay_pages::append(pages, regions, first).empty());
		const size_t initial_blocks = pages.data().blocks.size();
		assert(replay_pages::append(pages, regions, identical).empty());
		assert(pages.data().blocks.size() == initial_blocks &&
			pages.data().records[first] == pages.data().records[identical]);
		words[1024] = 0xaabbccdd;
		assert(replay_pages::append(pages, regions, changed).empty());
		assert(pages.data().blocks.size() <= initial_blocks + 3);
		std::vector<uint8_t> file;
		assert(encode(pages.data(), file).empty());
		archive restored;
		assert(decode(file, restored).empty());
		size_t descriptor_offset = 52;
		uint32_t word_table, word_page;
		const auto &manifest = restored.blocks[restored.records[first][0]];
		assert(replay_blocks::detail::get32(manifest, descriptor_offset, word_table));
		size_t table_offset = 0;
		assert(replay_blocks::detail::get32(restored.blocks[word_table], table_offset, word_page));
		std::array<uint8_t, replay_pages::PAGE_BYTES> canonical;
		assert(replay_pages::read_delta_page(restored, word_page, canonical).empty());
		assert(std::equal(canonical.begin(), canonical.begin() + 4,
			std::array<uint8_t, 4>{0x44, 0x33, 0x22, 0x11}.begin()));
		std::vector<std::vector<uint8_t>> values;
		assert(replay_pages::read(restored, changed, layouts, values).empty());
		assert(values[0] == raw && !std::memcmp(values[1].data(), words.data(), sizeof(words)));
		assert(replay_pages::read(restored, first, layouts, values).empty());
		uint32_t last;
		std::memcpy(&last, values[1].data() + 1024 * sizeof(uint32_t), sizeof(last));
		assert(last == 0);
		const auto preserved = values;
		auto bad_pages = restored;
		auto &descriptor = bad_pages.blocks[bad_pages.records[first][0]];
		descriptor[8] = 2;
		assert(!replay_pages::read(bad_pages, first, layouts, values).empty() && values == preserved);
		bad_pages = restored;
		size_t bad_table_offset = 0;
		auto &table = bad_pages.blocks[word_table];
		table[bad_table_offset] = 0xff;
		table[bad_table_offset + 1] = 0xff;
		table[bad_table_offset + 2] = 0xff;
		table[bad_table_offset + 3] = 0xff;
		assert(!replay_pages::read(bad_pages, first, layouts, values).empty() && values == preserved);
		bad_pages = restored;
		auto &wrong_table = bad_pages.blocks[bad_pages.records[first][0]];
		wrong_table[28] = 0xff;
		wrong_table[29] = 0xff;
		wrong_table[30] = 0xff;
		wrong_table[31] = 0xff;
		assert(!replay_pages::read(bad_pages, first, layouts, values).empty() && values == preserved);
		auto wrong_layout = layouts;
		++wrong_layout[1].bytes;
		assert(!replay_pages::read(restored, first, wrong_layout, values).empty() && values == preserved);
	}
	{
		replay_blocks::builder pages;
		replay_pages::encoder compressed(pages);
		std::vector<uint8_t> data(replay_pages::PAGE_BYTES, 0);
		std::array regions{replay_pages::region{data, 1}};
		const std::array layouts{replay_pages::layout{data.size(), 1}};
		std::vector<size_t> records;
		for (uint32_t i = 0; i < 300; ++i) {
			std::memcpy(data.data(), &i, sizeof(i));
			size_t record;
			assert(replay_pages::append(pages, regions, record, &compressed).empty());
			records.push_back(record);
		}
		size_t bytes = 0;
		for (const auto &block : pages.data().blocks) bytes += block.size();
		assert(bytes < 300 * replay_pages::PAGE_BYTES / 4);
		std::vector<std::vector<uint8_t>> values;
		for (const size_t index : {size_t(0), size_t(299), size_t(123)}) {
			assert(replay_pages::read(pages.data(), records[index], layouts, values).empty());
			uint32_t value;
			std::memcpy(&value, values[0].data(), sizeof(value));
			assert(value == index);
		}
		auto bad = pages.data();
		const auto &descriptor = bad.blocks[bad.records[records[0]][0]];
		size_t offset = 32;
		uint32_t table_index, page_index;
		assert(replay_blocks::detail::get32(descriptor, offset, table_index));
		offset = 0;
		assert(replay_blocks::detail::get32(bad.blocks[table_index], offset, page_index));
		bad.blocks[page_index][0] ^= 0xff;
		const auto preserved = values;
		assert(!replay_pages::read(bad, records[0], layouts, values).empty() && values == preserved);
		data.resize(10);
		regions[0].bytes = data;
		size_t short_record;
		assert(replay_pages::append(pages, regions, short_record, &compressed).empty());
		const std::array short_layout{replay_pages::layout{data.size(), 1}};
		assert(replay_pages::read(pages.data(), short_record, short_layout, values).empty() && values[0] == data);
	}
	{
		replay_blocks::builder pages;
		replay_pages::encoder compressed(pages);
		std::vector<uint8_t> data(2048 * replay_pages::PAGE_BYTES, 0);
		const std::array regions{replay_pages::region{data, 1}};
		const std::array layouts{replay_pages::layout{data.size(), 1}};
		size_t last = 0;
		for (uint32_t frame = 0; frame < 129; ++frame) {
			for (uint32_t page = 0; page < 2048; ++page) {
				const uint32_t value = frame * 2048 + page;
				std::memcpy(data.data() + page * replay_pages::PAGE_BYTES, &value, sizeof(value));
			}
			assert(replay_pages::append(pages, regions, last, &compressed).empty());
		}
		size_t stored_bytes = 0;
		for (const auto &block : pages.data().blocks) stored_bytes += block.size();
		assert(stored_bytes < 16 * 1024 * 1024);
		std::vector<std::vector<uint8_t>> values;
		assert(replay_pages::read(pages.data(), last, layouts, values).empty() && values[0] == data);
	}
	{
		builder pages;
		replay_pages::encoder compressed(pages);
		std::vector<uint8_t> data(replay_pages::PAGE_BYTES);
		uint32_t random = 12345;
		for (auto &byte : data) {
			random ^= random << 13;
			random ^= random >> 17;
			random ^= random << 5;
			byte = uint8_t(random);
		}
		const std::array regions{replay_pages::region{data, 1}};
		const std::array layouts{replay_pages::layout{data.size(), 1}};
		std::vector<size_t> records;
		std::vector<std::vector<uint8_t>> expected;
		size_t independent_bytes = 0;
		for (uint32_t frame = 0; frame < 100; ++frame) {
			data[0] = uint8_t(frame);
			std::vector<uint8_t> independent(compressBound(data.size()));
			uLongf count = independent.size();
			assert(compress2(independent.data(), &count, data.data(), data.size(), Z_BEST_SPEED) == Z_OK);
			independent_bytes += count;
			size_t record;
			assert(replay_pages::append(pages, regions, record, &compressed).empty());
			records.push_back(record);
			expected.push_back(data);
		}
		std::vector<uint8_t> file;
		assert(encode(pages.data(), file).empty());
		assert(file.size() < independent_bytes / 4);
		archive restored;
		assert(decode(file, restored).empty());
		std::vector<std::vector<uint8_t>> values;
		for (size_t frame : {size_t(99), size_t(0), size_t(33), size_t(1), size_t(65)})
			assert(replay_pages::read(restored, records[frame], layouts, values).empty() &&
				values[0] == expected[frame]);
		auto page_index = [&](size_t frame) {
			const auto &descriptor = restored.blocks[restored.records[records[frame]][0]];
			size_t offset = 32;
			uint32_t table, page;
			assert(detail::get32(descriptor, offset, table));
			offset = 0;
			assert(detail::get32(restored.blocks[table], offset, page));
			return page;
		};
		const auto full = page_index(0), delta = page_index(1);
		size_t offset = 0;
		uint32_t base;
		assert(detail::get32(restored.blocks[delta], offset, base));
		assert(base == full);
		const auto preserved = values;
		for (uint8_t version : {uint8_t(1), uint8_t(2)}) {
			auto old = restored;
			old.blocks[old.records[records[0]][0]][8] = version;
			assert(replay_pages::read(old, records[0], layouts, values) == "unsupported replay memory version" &&
				values == preserved);
		}
		for (uint32_t invalid_base : {delta, UINT32_MAX - 1, page_index(2)}) {
			auto bad = restored;
			for (size_t i = 0; i < 4; ++i) bad.blocks[delta][i] = uint8_t(invalid_base >> (8 * i));
			assert(!replay_pages::read(bad, records[1], layouts, values).empty() && values == preserved);
		}
		auto bad = restored;
		bad.blocks[full][0] = 0;
		assert(!replay_pages::read(bad, records[1], layouts, values).empty() && values == preserved);
		bad = restored;
		bad.blocks[full].resize(3);
		assert(!replay_pages::read(bad, records[1], layouts, values).empty() && values == preserved);
	}
	{
		builder pages;
		replay_pages::encoder compressed(pages);
		std::vector<uint8_t> geometry(2 * replay_pages::PAGE_BYTES);
		uint32_t random = 6789;
		for (auto &byte : geometry) {
			random ^= random << 13;
			random ^= random >> 17;
			random ^= random << 5;
			byte = uint8_t(random);
		}
		std::vector<size_t> records;
		std::vector<std::vector<uint8_t>> expected;
		for (size_t frame = 0; frame < 80; ++frame) {
			const size_t prefix = 5 + frame % 13;
			std::vector<uint8_t> data(prefix, uint8_t(frame));
			data.insert(data.end(), geometry.begin(), geometry.end());
			data.insert(data.end(), frame % 7 + 1, uint8_t(frame + 1));
			const std::array sections{size_t(0), prefix, prefix + geometry.size(), data.size()};
			const std::array regions{replay_pages::region{data, 1, sections}};
			size_t record;
			assert(replay_pages::append(pages, regions, record, &compressed).empty());
			records.push_back(record);
			expected.push_back(std::move(data));
		}
		std::vector<uint8_t> file;
		assert(encode(pages.data(), file).empty());
		assert(file.size() < geometry.size() * 4);
		archive restored;
		assert(decode(file, restored).empty());
		std::vector<std::vector<uint8_t>> values;
		for (size_t frame : {size_t(79), size_t(0), size_t(32), size_t(1), size_t(65)}) {
			const std::array layouts{replay_pages::layout{expected[frame].size(), 1}};
			assert(replay_pages::read(restored, records[frame], layouts, values).empty() &&
				values[0] == expected[frame]);
		}
		const auto preserved = values;
		const std::array layouts{replay_pages::layout{expected[0].size(), 1}};
		auto bad = restored;
		auto &descriptor = bad.blocks[bad.records[records[0]][0]];
		size_t offset = 32;
		uint32_t table_index;
		assert(detail::get32(descriptor, offset, table_index));
		bad.blocks[table_index][4] = 0;
		assert(!replay_pages::read(bad, records[0], layouts, values).empty() && values == preserved);
		bad = restored;
		bad.blocks[bad.records[records[0]][0]][24] = 0;
		assert(!replay_pages::read(bad, records[0], layouts, values).empty() && values == preserved);
		const std::array invalid_sections{size_t(0), size_t(100), size_t(10)};
		const std::array invalid_regions{replay_pages::region{geometry, 1, invalid_sections}};
		size_t record;
		assert(!replay_pages::append(pages, invalid_regions, record, &compressed).empty());
	}
	{
		replay_blocks::builder pages;
		std::vector<uint8_t> large(4096 * replay_pages::PAGE_BYTES + 1, 0);
		large.back() = 0x7f;
		const std::array regions{replay_pages::region{large, 1}};
		const std::array layouts{replay_pages::layout{large.size(), 1}};
		size_t index;
		assert(replay_pages::append(pages, regions, index).empty());
		std::vector<std::vector<uint8_t>> values;
		assert(replay_pages::read(pages.data(), index, layouts, values).empty() && values[0] == large);
		auto bad = pages.data();
		auto &manifest = bad.blocks[bad.records[index][0]];
		manifest[28] = 1;
		assert(!replay_pages::read(bad, index, layouts, values).empty() && values[0] == large);
	}
	{
		replay_blocks::builder builder;
		const std::array<uint8_t, 4> scene_a{'s', 'c', 'n', '1'}, scene_b{'s', 'c', 'n', '2'};
		uint32_t block_a, block_b;
		assert(builder.add_block(scene_a, block_a).empty());
		assert(builder.add_block(scene_b, block_b).empty());
		assert(builder.add_record(std::span(&block_a, 1)).empty());
		assert(builder.add_record(std::span(&block_b, 1)).empty());
		race_replay_file::recording_data recording;
		recording.game = "vr";
		recording.metadata = {1700000000, 100, 300, 2, 1, 3};
		recording.cheats_used = 5;
		recording.initial_scene_record = 0;
		recording.frames = {
			{.number = 4, .ram_hash = 0x1234, .analog_input = {-1, 0, 1, 2, 3, 4, 5, 6},
				.scene_record = 1, .sound_commands = {{0, 0xb0}, {12, 0x47}}},
			{.number = 8, .ram_hash = 0x5678, .analog_input = {6, 5, 4, 3, 2, 1, 0, -1},
				.scene_record = 1, .sound_commands = {{423, 0xc0}}, .music_volume = 0.5f, .effects_volume = 0.75f}
		};
		recording.sound_checkpoints.push_back({0, std::vector<uint8_t>(20000, 42)});
		std::vector<uint8_t> file;
		assert(race_replay_file::detail::encode_manifest(builder, recording, file).empty());
		std::vector<uint8_t> old_file{'M', '1', 'R', 'B', 'L', 'O', 'C', 'K'};
		detail::put32(old_file, 1);
		detail::put32(old_file, uint32_t(builder.data().blocks.size()));
		detail::put32(old_file, uint32_t(builder.data().records.size()));
		for (const auto &block : builder.data().blocks) {
			std::vector<uint8_t> compressed(compressBound(block.size()));
			uLongf count = compressed.size();
			assert(compress2(compressed.data(), &count, block.data(), block.size(), Z_BEST_SPEED) == Z_OK);
			detail::put32(old_file, uint32_t(block.size()));
			detail::put32(old_file, uint32_t(count));
			detail::put32(old_file, uint32_t(crc32(0, block.data(), block.size())));
			old_file.insert(old_file.end(), compressed.begin(), compressed.begin() + count);
		}
		for (const auto &record : builder.data().records) {
			detail::put32(old_file, uint32_t(record.size()));
			for (uint32_t index : record) detail::put32(old_file, index);
		}
		detail::put32(old_file, uint32_t(crc32(0, old_file.data(), old_file.size())));
		race_replay_file::detail::file_metadata old_metadata;
		assert(race_replay_file::detail::read_metadata(old_file, old_metadata).empty() &&
			old_metadata.game == recording.game && old_metadata.race.best_lap_ticks == recording.metadata.best_lap_ticks);
		race_replay_file::recording_data old_recording;
		assert(race_replay_file::detail::decode_manifest(old_file, old_recording).empty() &&
			old_recording.frames.size() == recording.frames.size());
		auto raw_metadata = builder.data();
		const uint32_t root = raw_metadata.records.back()[0];
		size_t root_offset = 16;
		uint32_t manifest_part;
		assert(detail::get32(raw_metadata.blocks[root], root_offset, manifest_part));
		raw_metadata.raw_blocks[root] = raw_metadata.raw_blocks[manifest_part] = 1;
		std::vector<uint8_t> raw_metadata_file;
		assert(encode(raw_metadata, raw_metadata_file).empty());
		race_replay_file::detail::file_metadata metadata;
		assert(race_replay_file::detail::read_metadata(raw_metadata_file, metadata).empty() &&
			metadata.game == recording.game && metadata.race.best_lap_ticks == recording.metadata.best_lap_ticks);
		race_replay_file::detail::archive_index raw_index;
		assert(race_replay_file::detail::index_archive(raw_metadata_file, raw_index).empty());
		raw_metadata_file[raw_index.blocks[root].offset] ^= 1;
		checksum(raw_metadata_file);
		assert(!race_replay_file::detail::read_metadata(raw_metadata_file, metadata).empty());
		race_replay_file::recording_data decoded;
		assert(race_replay_file::detail::decode_manifest(file, decoded).empty());
		assert(decoded.game == recording.game && decoded.metadata.started_unix_seconds == 1700000000 &&
			decoded.metadata.best_lap_ticks == 100 && decoded.metadata.total_ticks == 300 &&
			decoded.metadata.course == 2 && decoded.metadata.difficulty == 1 && decoded.metadata.laps == 3 &&
			decoded.cheats_used == 5 &&
			decoded.initial_scene_record == recording.initial_scene_record &&
			decoded.frames.size() == recording.frames.size());
		for (size_t i = 0; i < recording.frames.size(); ++i) {
			const auto &a = recording.frames[i], &b = decoded.frames[i];
			assert(a.number == b.number && a.ram_hash == b.ram_hash && a.analog_input == b.analog_input &&
				a.scene_record == b.scene_record && a.sound_commands == b.sound_commands &&
				a.music_volume == b.music_volume && a.effects_volume == b.effects_volume);
		}
		assert(decoded.sound_checkpoints.size() == 1 && decoded.sound_checkpoints[0].position == 0 &&
			decoded.sound_checkpoints[0].state == recording.sound_checkpoints[0].state);
		const auto preserved = decoded.game;
		auto legacy = decoded.blocks;
		legacy.blocks[legacy.records.back()[0]][8] = 2;
		std::vector<uint8_t> legacy_file;
		assert(replay_blocks::encode(legacy, legacy_file).empty());
		assert(!race_replay_file::detail::decode_manifest(legacy_file, decoded).empty() && decoded.game == preserved);
		for (size_t size = 0; size < file.size(); ++size) {
			race_replay_file::recording_data bad;
			assert(!race_replay_file::detail::decode_manifest(
				std::span<const uint8_t>(file.data(), size), bad).empty());
		}
		auto bad_file = file;
		bad_file[8] = 3;
		assert(!race_replay_file::detail::decode_manifest(bad_file, decoded).empty());
		assert(decoded.game == preserved);
		bad_file = file;
		bad_file[0] ^= 1;
		assert(!race_replay_file::detail::decode_manifest(bad_file, decoded).empty());
		assert(decoded.game == preserved);
		auto invalid = recording;
		invalid.frames[1].number = invalid.frames[0].number;
		assert(!race_replay_file::detail::encode_manifest(builder, invalid, file).empty());
		invalid = recording;
		invalid.metadata.course = 3;
		assert(!race_replay_file::detail::encode_manifest(builder, invalid, file).empty());
		invalid = recording;
		invalid.frames[0].sound_commands = {{12, 1}, {11, 2}};
		assert(!race_replay_file::detail::encode_manifest(builder, invalid, file).empty());
		invalid = recording;
		invalid.frames[0].sound_commands = {{424, 1}};
		assert(!race_replay_file::detail::encode_manifest(builder, invalid, file).empty());
		invalid = recording;
		invalid.sound_checkpoints.clear();
		assert(!race_replay_file::detail::encode_manifest(builder, invalid, file).empty());
		invalid = recording;
		invalid.sound_checkpoints[0].position = 1;
		assert(!race_replay_file::detail::encode_manifest(builder, invalid, file).empty());
		const std::vector<std::vector<race_replay::sound_command>> invalid_commands = {
			{{424, 1}}, {{12, 1}, {11, 2}},
			std::vector<race_replay::sound_command>(model1::FRAME_LINES + 1)
		};
		for (auto commands : invalid_commands) {
			std::vector<uint8_t> bytes;
			replay_fields::writer writer(bytes);
			float volume = 1;
			uint32_t count = uint32_t(commands.size());
			writer(volume, volume, count);
			for (auto &command : commands) writer(command.scanline, command.value);
			replay_fields::reader reader(bytes);
			race_replay_file::frame_data bad;
			size_t sound_bytes = 0;
			assert(!race_replay_file::detail::sound_commands(reader, bad, true, sound_bytes));
		}

		const auto dir = std::filesystem::temp_directory_path() /
			("m1-replay-file-store-test-" +
				std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::error_code ec;
		assert(std::filesystem::create_directory(dir, ec) && !ec);
		std::filesystem::path first_path, second_path;
		assert(replay_file_store::save(dir, 1700000000, file, first_path).empty());
		assert(replay_file_store::save(dir, 1700000000, file, second_path).empty());
		assert(first_path != second_path && std::filesystem::is_regular_file(first_path) &&
			std::filesystem::is_regular_file(second_path));
		std::vector<uint8_t> loaded_file;
		assert(replay_file_store::load(first_path, loaded_file).empty() && loaded_file == file);
		race_replay_file::recording_data loaded;
		assert(race_replay_file::detail::decode_manifest(loaded_file, loaded).empty());
		const auto first_bytes = loaded_file;
		auto other = file;
		other[12] ^= 0x20;
		// A failed load never replaces the caller's previous buffer.
		const auto broken = dir / "broken.m1r";
		{
			std::ofstream out(broken, std::ios::binary);
			out.write(reinterpret_cast<const char *>(other.data()), std::streamsize(other.size()));
			assert(out.good());
		}
		assert(replay_file_store::load(broken, loaded_file).empty() && loaded_file == other);
		race_replay_file::recording_data bad_loaded;
		assert(!race_replay_file::detail::decode_manifest(loaded_file, bad_loaded).empty());
		assert(first_bytes == file);
		const auto not_directory = dir / "not-a-directory";
		{
			std::ofstream out(not_directory);
			out << "occupied";
			assert(out.good());
		}
		assert(!replay_file_store::save(not_directory, 1700000000, file, first_path).empty());
		assert(first_path != not_directory / "replay-1700000000-1.m1r");
		const auto tiny = dir / "tiny.m1r";
		{
			std::ofstream out(tiny, std::ios::binary);
			out << "bad";
			assert(out.good());
		}
		const auto unchanged = loaded_file;
		assert(!replay_file_store::load(tiny, loaded_file).empty() && loaded_file == unchanged);
		assert(!replay_file_store::load(dir / "missing.m1r", loaded_file).empty() &&
			loaded_file == unchanged);
		for (const auto &entry : std::filesystem::directory_iterator(dir))
			assert(entry.path().extension() == ".m1r" || entry.path().filename() == "not-a-directory");
		std::filesystem::remove_all(dir, ec);
		assert(!ec);
	}
	std::cout << "Replay blocks: sharing, out-of-order access and invalid archives passed\n";
}
