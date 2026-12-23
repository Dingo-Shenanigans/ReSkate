#pragma once
#include "Extension/Skater/flight_record.h"
#include <array>
#include <cmath>

// The skater's board on its own, dropped or flung: when the trainer's gravity acts on it, and by how much
// (client_noclip.cpp, loose_board_gravity).
namespace dingosdk::loose_board {
using Vec = std::array<float, 3>;

struct Fall {
    Vec last{};  // how fast the board went after the step before, with what was added then
    bool seen{}; // `last` is one
};
// What to add to the board's speed upward after a physics step of `seconds`, for it to fall at `factor` x the game's gravity.
// `now`: how fast it goes (its bodies' mean). The engine gives every body the game's gravity; what that was too much (or too
// little) is given back after each step in which the board fell freely: gravity changed its speed and little else did. One
// that lies, rolls or is hit is left alone, and so is one in the skater's hand, whose bodies stand at no speed at all.
inline float gravity(Fall& fall, const Vec& now, float seconds, float factor) noexcept {
    const float given = flight_record::game_gravity * seconds;
    const bool freely = fall.seen && std::hypot(now[0] - fall.last[0], now[1] - fall.last[1] - given, now[2] - fall.last[2]) < -0.5f * given;
    const float added = freely ? given * (factor - 1) : 0.0f;
    fall = {{now[0], now[1] + added, now[2]}, true};
    return added;
}
}
