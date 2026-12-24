#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/20260929/skater_warp_fields.h"
#include <array>
#include <cmath>
#include <cstdint>

// The footplant or the boneless the skater is in, if any (client_noclip.cpp). Either flies the skater by a block of its own
// (skater_warp_fields.h: plant_place on), not by its bodies' speeds or a flight record.
namespace dingosdk::plant_record {
namespace fields = game::build::v20260929::skater_warp_fields;
using Vec = std::array<float, 3>;

struct Plant {
    std::uintptr_t block{}; // 0: in neither
    std::uintptr_t up{};    // the up a footplant turns its board to; 0 in a boneless, which keeps none
    bool planted{};         // its foot is on the ground, which holds the skater up; else it falls
    bool falls() const noexcept { return block && !planted; }
};
// Read from the state in use alone: what the other keeps is left from its last time, and made anew at its next.
inline Plant of(std::uintptr_t core, std::uintptr_t context) noexcept {
    std::uintptr_t now{}, state{}, owner{};
    if (!core || !context || !memory::peek(core + fields::core_state_now, now) || !now || (now & 7)) return {};
    if (!memory::peek(now + game::build::v20260929::launches::state_context, owner) || owner != context) return {};
    Plant plant;
    if (memory::peek(core + fields::core_footplant, state) && state == now) {
        std::uintptr_t object{};
        if (!memory::peek(now + fields::footplant_object, object) || !object || (object & 7)) return {};
        plant.block = object + fields::footplant_block;
        plant.up = object + fields::footplant_up;
    } else if (memory::peek(core + fields::core_boneless, state) && state == now) {
        plant.block = now + fields::boneless_block;
    } else {
        return {};
    }
    std::uint8_t planted{};
    plant.planted = memory::peek(plant.block + fields::plant_planted, planted) && planted != 0;
    return plant;
}
// `v` turned by `angle` (rad) about `axis`, a unit vector, the way a spin along it turns a body.
inline Vec turned_about(const Vec& v, const Vec& axis, float angle) noexcept {
    const float c = std::cos(angle), s = std::sin(angle), along = (1 - c) * (axis[0] * v[0] + axis[1] * v[1] + axis[2] * v[2]);
    return {c * v[0] + s * (axis[1] * v[2] - axis[2] * v[1]) + along * axis[0], c * v[1] + s * (axis[2] * v[0] - axis[0] * v[2]) + along * axis[1],
            c * v[2] + s * (axis[0] * v[1] - axis[1] * v[0]) + along * axis[2]};
}
}
