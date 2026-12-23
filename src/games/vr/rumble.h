#pragma once
#include <cstdint>

namespace game::vr {

class drive_rumble
{
public:
	void reset() { force = 0; }
	void update(uint32_t handler, uint16_t left_surface, uint16_t right_surface,
		uint8_t contact, uint8_t impact)
	{
		// FF2345 runs the crash animation; FE74DB tests bit 1 of both front
		// wheel surfaces before generating the 46/36 rough-ground effect.
		if (handler == 0xff2345) force = 15;
		else if (handler != 0xfe8e18) force = 0;
		else if (contact) force = 15;
		else if (impact) force = 10;
		else force = (!(left_surface & 2) || !(right_surface & 2)) ? 6 : 0;
	}
	uint16_t amplitude() const { return uint16_t(force * 65535u / 15); }

private:
	uint8_t force = 0;
};

}
