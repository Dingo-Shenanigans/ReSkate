#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/20260929/skater_warp_fields.h"
#include <array>
#include <cstdint>

// The record a skater on the board follows in the air (client_noclip.cpp, gravity).
namespace dingosdk::flight_record {
namespace fields = game::build::v20260929::skater_warp_fields;

inline constexpr float game_gravity = -9.8f;
// Whether a number reads as a gravity, down: the game's or one of the trainer's.
constexpr bool plausible_gravity(float down) noexcept { return down < -0.1f && down > -250.0f; }

struct Record {
    std::uintptr_t trajectory{}; // 0: none to write
    float gravity{};             // down, as it is now
};
// The skater's own: the trajectory Known Air holds (it keeps it in every state), read again at every step. Taken only while
// it points back at the skater's context and reads as a gravity, straight down.
inline Record of(std::uintptr_t core, std::uintptr_t context) noexcept {
    std::uintptr_t known{}, trajectory{}, owner{};
    std::array<float, 3> gravity{};
    if (!core || !context || !memory::peek(core + fields::core_known_air, known) || !known || (known & 7)) return {};
    if (!memory::peek(known + fields::state_trajectory, trajectory) || !trajectory || (trajectory & 7)) return {};
    if (!memory::peek(trajectory + fields::trajectory_context, owner) || owner != context) return {};
    if (!memory::peek(trajectory + fields::trajectory_gravity, gravity)) return {};
    if (gravity[0] != 0 || gravity[2] != 0 || !plausible_gravity(gravity[1])) return {};
    return {trajectory, gravity[1]};
}
// Another gravity (down) for a flight `t` seconds in: its start and its speed there made such that the skater is where it was
// and as fast, and only falls differently from now on. (The record is read from its start at every step: with the gravity
// alone written, the whole flight so far would be another, and the skater put a metre off after half a second.)
inline void carry(float& start_up, float& speed_up, float from, float to, float t) noexcept {
    speed_up += (from - to) * t;
    start_up -= 0.5f * (from - to) * t * t;
}
}
