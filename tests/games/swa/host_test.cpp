#include "../../../src/host/game_host.h"
#include "../../../src/host/regions.h"
#include "../../../src/games/swa/profile.h"
#include <cassert>
#include <cstdio>

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s regions-dir\n", argv[0]);
		return 2;
	}
	model1 machine(load_regions(argv[1], game::swa::ID));
	auto host = make_game_host();
	assert(!host->in_attract_mode());
	bool pc_mode = false;
	host_context context{machine, "", "", pc_mode, [] {}, {}, {}, [] {}};
	host->start(context);
	machine.enable_sound();
	machine.reset();
	machine.set_drawing(false);
	machine.run_cpu = [&](int cycles) { machine.cpu().run(cycles); };
	unsigned seen = 0;
	for (int frame = 0; frame < 20000; frame++) {
		machine.run_frame();
		machine.m_audio_out.clear();
		const int sequence = machine.read8(0x40f008);
		if (sequence >= 1 && sequence <= 9) seen |= 1u << sequence;
		assert(host->in_attract_mode() == (sequence >= 1 && sequence <= 9));
	}
	assert(seen == 0x3fe);
	const auto items = host->game_menu_items();
	assert(items.size() == 5 && items.front().label == "Invert flight Y" &&
		items.back().label == "Advertise sound");
	assert(host->menu_closed() == game_host::restart::none);
	auto press = [&](uint8_t buttons) {
		machine.m_inputs[0] = uint8_t(~buttons);
		for (int f = 0; f < 10; f++) { machine.run_frame(); machine.m_audio_out.clear(); }
		machine.m_inputs[0] = 0xff;
		for (int f = 0; f < 120; f++) { machine.run_frame(); machine.m_audio_out.clear(); }
	};
	press(0x04);
	assert(machine.in_test_menu_mode() && !host->in_attract_mode());
	machine.reset();
	for (int f = 0; f < 1300; f++) { machine.run_frame(); machine.m_audio_out.clear(); }
	assert(host->in_attract_mode());
	press(0x01);
	press(0x01);
	press(0x10);
	assert(machine.read8(0x40f008) >= 11 && !host->in_attract_mode());
	for (int sequence : {10, 11, 12, 13, 14}) {
		machine.write8(0x40f008, uint8_t(sequence));
		assert(!host->in_attract_mode());
	}
	puts("SWA host: complete attract cycle, test menu and credited play passed");
}
