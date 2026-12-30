#pragma once

namespace dingosdk::multiplayer {
// Whether other players who have no skater yet wait for theirs, because the game holds a black screen until the models
// round the local skater are loaded, and theirs would be among them (Extension/World/load_wait_policy.h, SkaterHold).
// Those who have one keep it. Said every tick by the client tick (Runtime/client_tick.cpp). The client thread's alone.
inline bool new_skaters_wait{};
}
