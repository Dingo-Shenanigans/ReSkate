#pragma once
#include "Extension/Skater/flight_record.h"
#include <array>
#include <cmath>

// The skater's board on its own, dropped or flung: when the trainer's gravity acts on it, and by how much
// (client_noclip.cpp, loose_board_gravity).
namespace dingosdk::loose_board {
using Vec = std::array<float, 3>;

struct Fall {
    Vec last{};   // how fast the board went after the step looked at before, with what was added then
    bool seen{};  // `last` is one
    int missed{}; // the steps since that were not looked at
};
// How fast the middle of the board's mass goes, from its bodies' speeds and one over their masses. (Most of them weigh next
// to nothing. The plain mean goes round the middle of a spinning board, and a fast one was not seen to fall.)
template <std::size_t N>
Vec middle(const std::array<Vec, N>& speeds, const std::array<float, N>& inverse_masses) noexcept {
    Vec sum{};
    float mass = 0;
    for (std::size_t i = 0; i < N; ++i) {
        const float own = inverse_masses[i] > 0 ? 1 / inverse_masses[i] : 0.0f;
        for (std::size_t a = 0; a < 3; ++a) sum[a] += speeds[i][a] * own;
        mass += own;
    }
    for (auto& a : sum) a /= mass; // (none: no number, and no fall)
    return sum;
}
// What to add to the board's speed upward after a physics step of `seconds`, for it to fall at `factor` x the game's gravity.
// `now`: how fast it goes (middle). The engine gives every body the game's gravity; what that was too much (or too
// little) is given back after each step in which the board fell freely: gravity changed its speed and little else did. One
// that lies, rolls or is hit is left alone, and so is one in the skater's hand, whose bodies stand at no speed at all.
inline float gravity(Fall& fall, const Vec& now, float seconds, float factor) noexcept {
    if (!std::isfinite(now[0]) || !std::isfinite(now[1]) || !std::isfinite(now[2])) {
        fall = {};
        return 0.0f;
    }
    const float one = flight_record::game_gravity * seconds, given = one * static_cast<float>(1 + fall.missed);
    const bool freely = fall.seen && std::hypot(now[0] - fall.last[0], now[1] - fall.last[1] - given, now[2] - fall.last[2]) < -0.5f * one;
    const float added = freely ? given * (factor - 1) : 0.0f;
    fall = {{now[0], now[1] + added, now[2]}, true};
    return added;
}
}
