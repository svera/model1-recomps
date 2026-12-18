#include "replay_audio.h"
#include <stdexcept>
#include <unordered_map>

namespace game::vr {
namespace {

class replay_audio final : public audio_effects_router
{
public:
	explicit replay_audio(std::span<const uint8_t> rom)
	{
		// Command handlers distinguish music from effects; descriptors identify initial sequences.
		if (rom.size() < 0x982) throw std::runtime_error("VR replay audio: sound command table is missing");
		const auto read32 = [rom](size_t a) {
			return uint32_t(rom[a]) << 24 | uint32_t(rom[a + 1]) << 16 |
				uint32_t(rom[a + 2]) << 8 | rom[a + 3];
		};
		for (size_t a = 0x58a; a < 0x982; a += 8) {
			const size_t descriptor = read32(a);
			const uint32_t handler = read32(a + 4);
			if (handler != 0x9f6 && handler != 0xa00 && handler != 0xa5e) continue;
			if (descriptor >= rom.size() || rom.size() - descriptor < 2 ||
				size_t(rom[descriptor]) > (rom.size() - descriptor - 2) / 14)
				throw std::runtime_error("VR replay audio: invalid sound track descriptor");
			for (size_t track = 0; track < rom[descriptor]; ++track) {
				const uint32_t sequence = read32(descriptor + 8 + track * 14);
				if (sequence >= rom.size())
					throw std::runtime_error("VR replay audio: invalid sound sequence");
				const bool music = handler == 0x9f6;
				auto [entry, inserted] = sequences.emplace(sequence, music);
				if (!inserted && entry->second != music)
					throw std::runtime_error("VR replay audio: ambiguous sound sequence");
			}
		}
	}

	void reset() override { music_voices[0] = music_voices[1] = 0; }
	void ram_written(uint32_t address, std::span<const uint8_t> ram) override
	{
		// Reclassify only when the track's sequence pointer has been fully written.
		if (address < 0xf00400 || address >= 0xf01200 || (address & 0x3f) != 5) return;
		const uint32_t track = (address - 0xf00400) / 0x40;
		const size_t a = (address & ~0x3fu) - 0xf00000 + 2;
		const uint32_t sequence = uint32_t(ram[a]) << 24 | uint32_t(ram[a + 1]) << 16 |
			uint32_t(ram[a + 2]) << 8 | ram[a + 3];
		const auto entry = sequences.find(sequence);
		if (entry == sequences.end()) return; // retain ownership through release tails
		const uint32_t voice = 1u << (track % 28);
		if (entry->second) music_voices[track / 28] |= voice;
		else music_voices[track / 28] &= ~voice;
	}
	uint32_t pcm_mask(unsigned chip) const override { return ~music_voices[chip]; }
	bool include_fm() const override { return true; }
	std::vector<uint32_t> save_state() const override { return {music_voices[0], music_voices[1]}; }
	bool load_state(std::span<const uint32_t> state) override
	{
		if (state.size() != 2 || (state[0] | state[1]) >> 28) return false;
		music_voices[0] = state[0];
		music_voices[1] = state[1];
		return true;
	}

private:
	std::unordered_map<uint32_t, bool> sequences;
	uint32_t music_voices[2]{};
};

}

std::unique_ptr<audio_effects_router> make_replay_audio(std::span<const uint8_t> rom)
{
	return std::make_unique<replay_audio>(rom);
}
}
