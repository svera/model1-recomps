#pragma once

#include "../../machine/audio_effects_router.h"
#include <memory>

namespace game::vr {
std::unique_ptr<audio_effects_router> make_replay_audio(std::span<const uint8_t> rom);
}
