#include "profile.h"

namespace game::vr {

const profile PROFILE{
	ID, "Virtua Racing", "vr", "games/vr/vr_map.txt",
	"run `make vr` with your roms/vr.zip, or tools/romset.py --game vr",
	// About 3.5 MIPS at 16 MHz. At MAME's 8 cycles the car-update loop straddles a video frame
	// at a drifting point, so some cars are drawn a step behind and jump sideways.
	0x17f0, 0x503002, 18, 4.5, {}, true
};

const io_profile IO_PROFILE{
	{
		"Coin 1", "Coin 2", "Test", "Service", "Start", "VR1 (Red)", "VR2 (Blue)", "VR3 (Yellow)",
		"VR4 (Green)", "", "", "", "Shift Down", "Shift Up", "", "",
		"", "", "", "", "", "", "", ""
	},
	{ "Wheel", "Accelerator", "Brake", "", "", "", "", "" },
	{ "VR_WHEEL", "VR_ACCEL", "VR_BRAKE", "", "", "", "", "" },
	{ 0x80, 0x30, 0x30, 0xff, 0xff, 0xff, 0xff, 0xff },
	{ host_axis::left_x, host_axis::right_trigger, host_axis::left_trigger,
	  host_axis::none, host_axis::none, host_axis::none, host_axis::none, host_axis::none },
	{ analog_kind::centered, analog_kind::pedal, analog_kind::pedal },
	// FE67D4/FE683E clamp the pedals before scaling them to 0-255.
	{ { {}, { 0x38, 0xc0 }, { 0x38, 0xa0 } } }
};

}
