// The sound board's busy-loop skipping: a sound program with both loop shapes (a scan of
// mostly empty slots, a spin on the YM's timer A) and a serial interrupt sends the same bytes
// and plays the same samples with the skipping on and off, and the skipping does skip.
#include "../src/machine/m1audio.h"
#include "../src/games/vr/replay_audio.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <stdexcept>

class second_pcm_effects final : public audio_effects_router
{
public:
	void reset() override {}
	void ram_written(uint32_t, std::span<const uint8_t>) override {}
	uint32_t pcm_mask(unsigned chip) const override { return chip == 0 ? 0u : ~0u; }
	bool include_fm() const override { return false; }
};

static const uint16_t program[] = {
	// 0x400
	0x2a7c, 0x00f0, 0x0100,          // movea.l #$f00100,A5    the slots, 12 bytes apart
	0x7e00,                          // moveq #0,D7
	0x7c00,                          // moveq #0,D6
	0x13fc, 0x0024, 0x00d0, 0x0001,  // YM timer A = $3c0, then load, enable and reset it
	0x13fc, 0x00f0, 0x00d0, 0x0003,
	0x13fc, 0x0027, 0x00d0, 0x0001,
	0x13fc, 0x0015, 0x00d0, 0x0003,
	0x46fc, 0x2000,                  // move.w #$2000,SR
	// 0x42e main:
	0x284d,                          // movea.l A5,A4
	0x383c, 0x001b,                  // move.w #27,D4
	// 0x434 scan:
	0x082c, 0x0000, 0x0000,          // btst #0,(0,A4)
	0x6700, 0x000a,                  // beq.w next
	0x5246,                          // addq.w #1,D6
	0x08ac, 0x0000, 0x0000,          // bclr #0,(0,A4)
	// 0x446 next:
	0xd9fc, 0x0000, 0x000c,          // adda.l #12,A4
	0x51cc, 0xffe6,                  // dbra D4,scan
	// 0x450 spin:
	0x207c, 0x00d0, 0x0001,          // movea.l #$d00001,A0
	0x1010,                          // move.b (A0),D0
	0xe248,                          // lsr.w #1,D0
	0x64f4,                          // bcc.s spin
	0x13fc, 0x0027, 0x00d0, 0x0001,  // reset timer A's flag
	0x13fc, 0x0015, 0x00d0, 0x0003,
	0x5287,                          // addq.l #1,D7
	0x0807, 0x0002,                  // btst #2,D7
	0x6708,                          // beq.s +8
	0x08f9, 0x0000, 0x00f0, 0x0148,  // bset #0,($f00148).l   fill slot 6
	0x13c6, 0x00c2, 0x0001,          // move.b D6,($c20001).l  send
	0x13c7, 0x00c2, 0x0001,          // move.b D7,($c20001).l
	0x6000, 0xffa4,                  // bra.w main
	// 0x48c the UART's interrupt:
	0x1a39, 0x00c2, 0x0001,          // move.b ($c20001).l,D5
	0x08f9, 0x0000, 0x00f0, 0x0124,  // bset #0,($f00124).l   fill slot 3
	0x4e73,                          // rte
};

struct result { std::vector<uint8_t> tx; std::vector<int16_t> out; uint64_t skipped; };

static result play(bool skip)
{
	std::vector<uint8_t> rom(0x40000), pcm1, pcm2;
	auto put32 = [&](size_t a, uint32_t v) { rom[a] = v >> 24; rom[a + 1] = v >> 16; rom[a + 2] = v >> 8; rom[a + 3] = v; };
	put32(0, 0xf0fff0);
	put32(4, 0x400);
	put32(0x68, 0x48c);   // autovector 2
	for (size_t i = 0; i < sizeof program / sizeof *program; i++) {
		rom[0x400 + i * 2] = program[i] >> 8;
		rom[0x401 + i * 2] = uint8_t(program[i]);
	}
	result r;
	{
		m1audio board(rom, pcm1, pcm2);
		board.reset();
		board.set_idle_skip(skip);
		std::unique_ptr<m1audio> restored;
		std::vector<int16_t> restored_out, expected_out;
		for (int i = 0; i < 3000; i++) {
			if (i == 1500) {
				std::vector<uint8_t> state;
				assert(board.save_replay_state(state).empty());
				restored = std::make_unique<m1audio>(rom, pcm1, pcm2);
				restored->reset();
				assert(restored->load_replay_state(state).empty());
				restored->set_idle_skip(skip);
			}
			if (i % 37 == 0) board.rx_byte(uint8_t(i));
			if (restored && i % 37 == 0) restored->rx_byte(uint8_t(i));
			const size_t before = r.out.size();
			board.run(20 + (i * 7919) % 180, r.out);   // uneven slices, 20-200 us
			while (board.tx_pending()) r.tx.push_back(board.tx_byte());
			if (restored) {
				restored->run(20 + (i * 7919) % 180, restored_out);
				expected_out.insert(expected_out.end(), r.out.begin() + before, r.out.end());
				while (restored->tx_pending()) restored->tx_byte();
			}
		}
		assert(restored_out == expected_out);
		r.skipped = board.idle_cycles_skipped();
	}
	return r;
}

static void effects_only_capture()
{
	struct mix { std::vector<int16_t> live, effects; size_t capture_start = 0; };
	auto render = [](float music, float effects, int start, bool routing = true) {
		std::vector<uint8_t> rom(0x40000), pcm1(0x200, 0x18), pcm2(0x200, 0x28);
		rom[1] = 0xf0; rom[2] = 0xff; rom[3] = 0xf0;
		rom[6] = 1; rom[0x100] = 0x60; rom[0x101] = 0xfe;
		for (auto *pcm : {&pcm1, &pcm2}) {
			std::fill_n(pcm->begin(), 12, 0);
			(*pcm)[1] = 1;       // sample at 0x100, looping for 256 samples
			(*pcm)[5] = 0xff;
			(*pcm)[8] = 0xf0;
			(*pcm)[10] = 0x0f;
		}
		std::unique_ptr<audio_effects_router> route;
		if (routing) route = std::make_unique<second_pcm_effects>();
		m1audio board(rom, pcm1, pcm2, std::move(route));
		board.reset();
		board.set_volumes(music, effects);
		for (uint32_t chip : {0xc40000u, 0xc60000u}) {
			board.write8(chip + 3, 0);
			auto reg = [&](uint8_t index, uint8_t value) {
				board.write8(chip + 5, index);
				board.write8(chip + 1, value);
			};
			reg(0, 0);
			reg(1, 0);
			reg(2, 0);
			reg(3, 0x10);
			reg(5, 1);
			reg(4, 0x80);
		}
		mix output;
		for (int i = 0; i < 200; i++) {
			if (i == start) output.capture_start = output.live.size();
			board.run(20 + (i * 7919) % 180, output.live, i >= start ? &output.effects : nullptr);
		}
		return output;
	};
	const auto full = render(1, 1, 0), muted = render(0, 1, 0);
	assert(!full.live.empty() && full.effects.size() == full.live.size());
	assert(std::any_of(full.effects.begin(), full.effects.end(), [](int16_t sample) { return sample != 0; }));
	assert(full.live != full.effects);
	assert(full.effects == muted.live && full.effects == muted.effects);
	const auto disabled = render(1, 1, 200), late = render(1, 1, 50);
	assert(disabled.live == full.live && disabled.effects.empty());
	assert(render(1, 1, 200, false).live == full.live);
	assert(late.live == full.live);
	assert(late.effects == std::vector<int16_t>(full.effects.begin() + late.capture_start, full.effects.end()));
	const auto quiet = render(1, 0.5f, 0), quiet_muted = render(0, 0.5f, 0), silent = render(1, 0, 0);
	assert(quiet.effects == quiet_muted.live && quiet.effects != full.effects);
	assert(std::all_of(silent.effects.begin(), silent.effects.end(), [](int16_t sample) { return sample == 0; }));
	assert(std::any_of(silent.live.begin(), silent.live.end(), [](int16_t sample) { return sample != 0; }));
	puts("m1audio effects capture: music excluded, live mix unchanged, late capture and effects volume passed");
}

static void routing_boundaries()
{
	std::vector<uint8_t> rom(0x1000), pcm1, pcm2;
	auto write32 = [](std::vector<uint8_t> &data, size_t a, uint32_t v) {
		data[a] = v >> 24; data[a + 1] = v >> 16; data[a + 2] = v >> 8; data[a + 3] = v;
	};
	write32(rom, 0x58a, 0xa00); write32(rom, 0x58e, 0x9f6);
	write32(rom, 0x592, 0xa20); write32(rom, 0x596, 0xa00);
	rom[0xa00] = rom[0xa20] = 1;
	write32(rom, 0xa08, 0xb00); write32(rom, 0xa28, 0xb20);
	auto router = game::vr::make_replay_audio(rom);
	std::vector<uint8_t> ram(0x10000);
	write32(ram, 0x402, 0xb00);
	router->ram_written(0xf00405, ram);
	assert((router->pcm_mask(0) & 1u) == 0 && (router->pcm_mask(1) & 1u) != 0);
	write32(ram, 0x402, 0xb20);
	router->ram_written(0xf00405, ram);
	assert((router->pcm_mask(0) & 1u) != 0);
	write32(ram, 0xb02, 0xb00);
	router->ram_written(0xf00b05, ram);
	assert((router->pcm_mask(1) & 1u) == 0);
	router->reset();
	assert((router->pcm_mask(1) & 1u) != 0 && router->include_fm());

	m1audio board(rom, pcm1, pcm2);
	std::vector<int16_t> live, effects;
	bool rejected = false;
	try { board.run(20, live, &effects); }
	catch (const std::logic_error &) { rejected = true; }
	assert(rejected && live.empty() && effects.empty());
}

static void vr_effects_with_roms(const char *dir)
{
	auto read = [dir](const char *name) {
		std::ifstream file(std::string(dir) + "/" + name, std::ios::binary);
		assert(file);
		return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {});
	};
	auto rom = read("sndcpu.bin"), pcm1 = read("pcm1.bin"), pcm2 = read("pcm2.bin");
	struct mix { std::vector<int16_t> live, effects; };
	auto render = [&](int music, bool engine, int effect, bool filtered = true, bool queued_replies = false,
		bool pending_command = false) {
		m1audio board(rom, pcm1, pcm2, filtered ? game::vr::make_replay_audio(rom)
			: std::make_unique<second_pcm_effects>());
		board.reset();
		mix output;
		std::unique_ptr<m1audio> restored;
		mix regenerated;
		size_t restored_start = 0;
		auto command = [&](uint8_t cmd, uint8_t value) {
			board.rx_byte(cmd);
			board.rx_byte(value);
		};
		for (int slice = 0; slice < 30000; ++slice) {
			if (slice == 3000) { output.live.clear(); output.effects.clear(); }
			if (slice == 3000 && music) command(0xb0, uint8_t(music));
			if (slice == 6000 && engine) command(0xc0, 0x40);
			if (slice == 9000 && effect) command(0xb0, uint8_t(effect));
			if (slice == 10000) {
				std::vector<uint8_t> state;
				if (pending_command) command(0xb0, 0x47);
				if (queued_replies) {
					while (board.tx_pending()) board.tx_byte();
					board.write8(0xc20001, 0xa5);
					std::vector<uint8_t> full_state;
					assert(board.save_replay_state(full_state).empty());
					{
						m1audio full(rom, pcm1, pcm2, game::vr::make_replay_audio(rom));
						full.reset();
						assert(full.load_replay_state(full_state).empty());
						assert(full.tx_pending() && full.tx_byte() == 0xa5 && !full.tx_pending());
					}
					assert(board.tx_pending() && board.tx_byte() == 0xa5);
					for (int i = 0; i < 5000; ++i) board.write8(0xc20001, uint8_t(i));
					assert(!board.save_replay_state(state).empty());
				}
				assert(board.save_replay_state(state, !queued_replies).empty());
				restored = std::make_unique<m1audio>(rom, pcm1, pcm2, filtered ? game::vr::make_replay_audio(rom)
					: std::make_unique<second_pcm_effects>());
				restored->reset();
				assert(!restored->load_replay_state(std::span(state).first(state.size() - 1)).empty());
				assert(restored->load_replay_state(state).empty());
				if (queued_replies) assert(board.tx_pending() && !restored->tx_pending());
				restored_start = output.live.size();
			}
			board.run(63, output.live, &output.effects);
			if (restored) restored->run(63, regenerated.live, &regenerated.effects);
		}
		assert(regenerated.live == std::vector<int16_t>(output.live.begin() + restored_start, output.live.end()));
		assert(regenerated.effects == std::vector<int16_t>(output.effects.begin() + restored_start, output.effects.end()));
		if (queued_replies)
			for (int i = 0; i < 5000; ++i) assert(board.tx_pending() && board.tx_byte() == uint8_t(i));
		return output;
	};
	auto audible = [](const std::vector<int16_t> &audio) {
		return std::any_of(audio.begin(), audio.end(), [](int16_t sample) { return sample != 0; });
	};
	const auto idle = render(0, false, 0);
	for (int song : {1, 11}) {
		const auto music = render(song, false, 0);
		assert(music.live != idle.live);
		assert(music.effects == idle.effects);
	}
	const auto bass = render(11, false, 0, false), unfiltered_idle = render(0, false, 0, false);
	assert(bass.effects != unfiltered_idle.effects);
	const auto engine = render(1, true, 0), shared = render(11, false, 0x47);
	assert(audible(engine.effects) && engine.effects != idle.effects);
	const auto pending = render(1, true, 0, true, false, true);
	const auto queued = render(1, true, 0, true, true, true);
	assert(queued.live == pending.live && queued.effects == pending.effects);
	assert(audible(shared.effects) && shared.effects != idle.effects);
	const auto unfiltered = render(11, false, 0x47, false);
	assert(shared.live == unfiltered.live);
	const auto fm = render(0, false, 0x28);
	assert(audible(fm.effects) && fm.effects != idle.effects);
	puts("VR ROM audio: both-chip music muted, engine retained, shared effects voices and FM retained, live mix unchanged");
}

int main(int argc, char **argv)
{
	effects_only_capture();
	routing_boundaries();
	if (argc == 2) vr_effects_with_roms(argv[1]);
	const result on = play(true), off = play(false);
	assert(off.skipped == 0);
	assert(on.skipped > 0);
	assert(on.tx.size() > 100);
	assert(on.tx == off.tx);
	assert(on.out == off.out);
	std::printf("m1audio idle skip: %zu bytes sent, %llu cycles skipped, same as without\n",
		on.tx.size(), (unsigned long long)on.skipped);
	return 0;
}
