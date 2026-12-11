#pragma once

#include <cstdint>
#include <span>

class audio_effects_router
{
public:
	virtual ~audio_effects_router() = default;
	virtual void reset() = 0;
	// Address is the last byte written; ram is the sound board's 64 KiB RAM.
	virtual void ram_written(uint32_t address, std::span<const uint8_t> ram) = 0;
	// Bit n includes voice n of the selected MultiPCM in the effects mix.
	virtual uint32_t pcm_mask(unsigned chip) const = 0;
	virtual bool include_fm() const = 0;
};
