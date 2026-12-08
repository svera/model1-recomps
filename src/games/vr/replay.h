#pragma once

#include "../../host/replay_session.h"

namespace game::vr {
std::unique_ptr<replay_session> make_replay_session(model1 &live, replay_support &source);
}
