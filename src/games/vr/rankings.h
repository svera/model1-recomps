#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace game::vr {

// Three 24-entry course tables and their current-record pointers in the arcade's battery RAM.
class rankings
{
	static constexpr size_t records = 0xe000, records_size = 0x6c0;
	static constexpr std::array<size_t, 3> pointers{0xe6c0, 0xe6c4, 0xe6cc};
	static constexpr size_t marker = 0xe6d0;
	static constexpr char signature[] = "S-RAM CHECK OK !!";
	static constexpr size_t data_size = records_size + pointers.size() * 4;
	using data = std::array<uint8_t, data_size>;

	static bool valid(std::span<const uint8_t> bytes)
	{
		if (bytes.size() != data_size) return false;
		for (size_t course = 0; course < pointers.size(); ++course) {
			const size_t i = records_size + course * 4;
			const uint32_t address = uint32_t(bytes[i]) | uint32_t(bytes[i + 1]) << 8 |
				uint32_t(bytes[i + 2]) << 16 | uint32_t(bytes[i + 3]) << 24;
			const uint32_t base = 0x40e000 + uint32_t(course) * 0x240;
			if (address < base || address >= base + 0x240 || (address - base) % 0x18) return false;
		}
		return true;
	}

	static bool initialized(const std::vector<uint8_t> &ram)
	{
		return ram.size() >= marker + sizeof signature &&
			std::memcmp(ram.data() + marker, signature, sizeof signature) == 0;
	}

	static std::optional<data> read(const std::vector<uint8_t> &ram)
	{
		if (!initialized(ram)) return {};
		data result;
		std::copy_n(ram.begin() + records, records_size, result.begin());
		for (size_t i = 0; i < pointers.size(); ++i)
			std::copy_n(ram.begin() + pointers[i], 4, result.begin() + records_size + i * 4);
		if (!valid(result)) return {};
		return result;
	}

	static void write(std::vector<uint8_t> &ram, const data &saved)
	{
		std::copy_n(saved.begin(), records_size, ram.begin() + records);
		for (size_t i = 0; i < pointers.size(); ++i)
			std::copy_n(saved.begin() + records_size + i * 4, 4, ram.begin() + pointers[i]);
	}

	static uint32_t word(const std::vector<uint8_t> &ram, size_t i)
	{
		return uint32_t(ram[i]) | uint32_t(ram[i + 1]) << 8 |
			uint32_t(ram[i + 2]) << 16 | uint32_t(ram[i + 3]) << 24;
	}

public:
	bool load(int mode, std::span<const uint8_t> bytes)
	{
		if (mode < 0 || mode > 1 || !valid(bytes)) return false;
		data saved;
		std::copy(bytes.begin(), bytes.end(), saved.begin());
		m_saved[mode] = saved;
		return true;
	}

	// Call before a boot after changing the EEPROM mode. A missing table is initialized by the ROM.
	void prepare(std::vector<uint8_t> &ram, int mode)
	{
		if (mode < 0 || mode > 1 || ram.size() < marker + sizeof signature) return;
		if (m_active == mode) return;
		if (m_active >= 0) capture(ram);
		else if (!m_saved[0] && !m_saved[1]) m_saved[0] = read(ram); // Existing shared rankings belong to Normal.
		m_active = mode;
		if (m_saved[mode]) {
			m_pending = !initialized(ram);
			m_restore = m_pending;
			if (!m_pending) write(ram, *m_saved[mode]);
		} else if (read(ram)) {
			ram[marker] = 0; // FE69F0 rebuilds the selected mode's arcade defaults at boot.
			m_pending = true;
			m_restore = false;
		} else {
			if (initialized(ram))
				fprintf(stderr, "VR: invalid ranking pointers in NVRAM; cannot initialize rankings safely\n");
			m_pending = true;
			m_restore = false;
		}
	}

	void capture(std::vector<uint8_t> &ram)
	{
		if (m_active < 0) return;
		if (auto current = read(ram)) {
			if (m_restore) {
				write(ram, *m_saved[m_active]);
				m_pending = m_restore = false;
				return;
			}
			// The arcade seeds five-lap times even in its 20-lap mode.
			if (m_pending && m_active == 1) {
				for (size_t entry = records; entry < records + records_size; entry += 0x18)
					for (size_t field : {size_t(4), size_t(0x10)}) {
						const uint32_t time = word(ram, entry + field);
						if (time > std::numeric_limits<uint32_t>::max() / 4) {
							fprintf(stderr, "VR: invalid Grand Prix default ranking time\n");
							return;
						}
					}
				for (size_t entry = records; entry < records + records_size; entry += 0x18)
					for (size_t field : {size_t(4), size_t(0x10)}) {
						const uint32_t time = word(ram, entry + field) * 4;
						for (int b = 0; b < 4; ++b) ram[entry + field + b] = uint8_t(time >> (8 * b));
					}
				current = read(ram);
			}
			m_saved[m_active] = *current;
			m_pending = false;
		}
	}

	bool pending() const { return m_pending; }
	std::vector<uint8_t> saved(int mode) const
	{
		if (mode < 0 || mode > 1 || !m_saved[mode]) return {};
		return {m_saved[mode]->begin(), m_saved[mode]->end()};
	}

private:
	std::array<std::optional<data>, 2> m_saved;
	int m_active = -1;
	bool m_pending = false;
	bool m_restore = false;
};

}
