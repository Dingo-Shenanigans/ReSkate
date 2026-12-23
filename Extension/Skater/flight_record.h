#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/20260929/skater_warp_fields.h"
#include <array>
#include <cstdint>

// The record a skater on the board follows in the air (client_noclip.cpp, gravity).
namespace dingosdk::flight_record {
namespace fields = game::build::v20260929::skater_warp_fields;

struct Record {
    std::uintptr_t trajectory{}; // 0: none to write
    float gravity{};             // down, as it is now
};
// The skater's own: the one trajectory Known Air holds, whatever state the skater is in, read again at every step. It is
// taken only while it points back at the skater's context and reads as a gravity: straight down, the game's or one of the
// trainer's. (Until 2026-12-22 it was looked for among eight trajectories the game had launched, anyone's. One of a skater
// since gone stayed there, and once its memory was given back the read of it failed and ended the look: the gravity
// stayed the game's until new ones had taken its place, which skating on alone never brought about.)
inline Record of(std::uintptr_t core, std::uintptr_t context) noexcept {
    std::uintptr_t known{}, trajectory{}, owner{};
    std::array<float, 3> gravity{};
    if (!core || !context || !memory::peek(core + fields::core_known_air, known) || !known || (known & 7)) return {};
    if (!memory::peek(known + fields::state_trajectory, trajectory) || !trajectory || (trajectory & 7)) return {};
    if (!memory::peek(trajectory + fields::trajectory_context, owner) || owner != context) return {};
    if (!memory::peek(trajectory + fields::trajectory_gravity, gravity)) return {};
    if (gravity[0] != 0 || gravity[2] != 0 || !(gravity[1] < -0.1f) || !(gravity[1] > -250.0f)) return {};
    return {trajectory, gravity[1]};
}
}
