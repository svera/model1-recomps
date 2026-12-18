// Sega Model 1 sound board: 68000 at 10 MHz, YM3438 at 8 MHz, two MultiPCMs (315-5560) and an
// i8251 UART on the serial link from the main board. Follows MAME's segam1audio.cpp
// (BSD-3-Clause, copyright-holders: R. Belmont). The 68000 is Musashi, the YM3438 is ymfm.
#pragma once
#include "multipcm.h"
#include "dsbz80.h"
#include "audio_effects_router.h"
#include <deque>
#include <vector>
#include <span>
#include <string>

class m1audio
{
public:
	static constexpr int OUT_RATE = 48000;

	m1audio(const std::vector<uint8_t> &sndcpu, const std::vector<uint8_t> &pcm1, const std::vector<uint8_t> &pcm2,
		std::unique_ptr<audio_effects_router> effects_router = {});
	~m1audio();
	void reset();
	static constexpr size_t MAX_STATE_BYTES = 256 * 1024;
	// Isolated audio playback can omit replies destined for the main CPU.
	std::string save_replay_state(std::vector<uint8_t> &out, bool include_tx_queue = true);
	// Restore only into an isolated board; discard it after any error.
	std::string load_replay_state(std::span<const uint8_t> bytes);
	float music_volume() const { return m_music; }
	float effects_volume() const { return m_effects; }

	// Runs the board for `usec` microseconds, appending stereo samples at OUT_RATE to `out`.
	// Optional effects output excludes music without changing the live mix.
	void run(double usec, std::vector<int16_t> &out, std::vector<int16_t> *effects_out = nullptr);

	// VF plays its music on the first MultiPCM and its effects and voices on the second (the FM
	// chip stays silent): each can be turned down on its own. 1 = as the cabinet.
	void set_volumes(float music, float effects) { m_music = music; m_effects = effects; }

	// Star Wars Arcade's Digital Sound Board: the 68000's serial output also feeds its Z80 (as
	// MAME: every byte, the DSB's program picks out its own commands), and its MPEG playback is
	// mixed in at MAME's gain of 1, under the music volume.
	void attach_dsb(const std::vector<uint8_t> &cpu_rom, const std::vector<uint8_t> &mpeg_rom);
	dsbz80 *dsb() { return m_dsb.get(); }

	// Serial link, one byte at a time (the main board's i8251 paces it).
	void rx_byte(uint8_t b) { m_rx.push_back(b); }
	bool tx_pending() const { return !m_tx.empty(); }
	uint8_t tx_byte() { uint8_t b = m_tx.front(); m_tx.pop_front(); return b; }

	// Musashi's memory callbacks land on the board selected for this slice.
	uint8_t read8(uint32_t a);
	void write8(uint32_t a, uint8_t v);
	uint16_t read16(uint32_t a);
	void write16(uint32_t a, uint16_t v);
	int irq_ack(int level);

	// The sound program's busy loops are skipped with their exact cycles (see watch_hit): on by
	// default, M1_NO_SOUND_IDLE_SKIP=1 or this turns it off. The board's output is the same either way.
	void set_idle_skip(bool on) { m_idle_skip = on; }
	uint64_t idle_cycles_skipped() const { return m_skipped_total; }
	void watch_hit(uint32_t pc);

private:
	struct ym_glue;
	const std::vector<uint8_t> &m_rom, &m_pcm1_rom, &m_pcm2_rom;
	std::vector<uint8_t> m_ram;
	std::vector<uint8_t> m_cpu_context;
	void activate();
	multipcm_device m_pcm1{10000000}, m_pcm2{10000000};
	std::unique_ptr<ym_glue> m_ym;
	std::unique_ptr<dsbz80> m_dsb;
	uint32_t m_bank1 = 0, m_bank2 = 0;
	float m_music = 1, m_effects = 1;
	std::unique_ptr<audio_effects_router> m_effects_router;

	// the board's i8251
	std::deque<uint8_t> m_rx, m_tx;
	int m_rx_latch = -1;
	bool m_uart_mode_next = true;
	uint8_t m_uart_cmd = 0;
	void update_irq();

	// chip output, resampled to OUT_RATE
	double m_pcm_phase = 0, m_ym_phase = 0, m_out_phase = 0;
	double m_68k_carry = 0;
	struct src_buf { std::vector<float> l, r; double pos = 0; } m_pcm_buf, m_effects_buf, m_ym_buf, m_ym_effects_buf, m_dsb_buf;
	static constexpr int DSB_LEAD = 2;
	std::vector<int16_t> m_tmp[8];   // full and effects-only stereo samples from both MultiPCMs

	// busy loops found in the sound program, watched at their first instruction
	struct idle_loop
	{
		enum kind_t { SCAN, SPIN } kind = SCAN;
		uint32_t pc = 0;
		// SCAN: btst #bit,(offset,A4); beq next; ...; next: adda.l #stride,A4; dbra D4,pc
		uint8_t bit = 0;
		int16_t offset = 0;
		uint32_t stride = 0;
		int period = 0;                    // cycles a pass takes, once seen (0: not yet)
		// the last visit: its slice, the cycles run in it then, and the state
		uint64_t slice = 0, changes = 0;
		int at = 0;
		bool empty = false;
		uint32_t regs[17] = {};
	};
	std::vector<idle_loop> m_loops;
	bool m_idle_skip = true;
	uint64_t m_slice = 0;                  // m68k_execute calls so far
	uint64_t m_changes = 0;                // the 68000's writes, and its reads that change something
	int m_skipped = 0;                     // cycles skipped in this slice
	uint64_t m_skipped_total = 0;
	void find_idle_loops();
	template<typename Archive> void replay_state(Archive &ar, bool include_tx_queue);
	void watch_loops();
	bool slot_empty(uint32_t address, int bit) const
	{
		return address >= 0xf00000 && address < 0xf10000 && !((m_ram[address - 0xf00000] >> bit) & 1);
	}
};
