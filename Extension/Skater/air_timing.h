#pragma once
#include "Extension/Skater/flight_record.h"
#include <algorithm>
#include <cmath>

// How fast the skater's clips run in the air with another gravity, so that its animations come out at the game's own timing
// (client_noclip.cpp, "Air animations at the game's timing"), from the countdown to the landing the game plans.
namespace dingosdk::air_timing {
struct Plan {
    float countdown{-1}; // the one seen last
    float still{};       // how long it has not moved, s
    float factor{};      // the gravity then, x the game's; 0: none seen
    float rate{1};       // for all of the game's timing
};
// A physics step of `seconds` (0 while the game is paused) with the skater falling at `factor`. `up`: its speed upward after
// it; `countdown`: as the game wrote it after the step before; `landing`: the gravity the plan is made with.
inline void step(Plan& plan, float seconds, float countdown, float up, float factor, float landing) noexcept {
    // A new plan (the countdown set again, not run down by the step): the rate for this flight, from the drop it plans for.
    const bool planned = plan.countdown <= 0 || countdown > plan.countdown + 0.05f || countdown < plan.countdown - seconds - 0.05f;
    plan.still = countdown == plan.countdown ? plan.still + seconds : 0.0f;
    plan.countdown = countdown;
    // Another gravity than the plan under way was made with, landed, or the countdown has stood still (a bail, another
    // state): the game's own rate, until the next plan.
    if (factor != plan.factor || !(countdown > 0) || plan.still > 0.1f) {
        plan.factor = factor;
        plan.rate = 1;
        return;
    }
    if (!planned || !(countdown > 0.02f)) return;
    using flight_record::game_gravity;
    up -= game_gravity * factor * seconds; // (as it was when the countdown was written)
    const float drop = up * countdown + 0.5f * game_gravity * landing * countdown * countdown;
    // The time to come down that far with a gravity of g x the game's. (Up to somewhere that gravity would not let it reach:
    // the time to the top.)
    const auto flight = [&](float g) {
        const float root = up * up + 2.0f * game_gravity * g * drop;
        return (up + std::sqrt(root > 0 ? root : 0.0f)) / (-game_gravity * g);
    };
    const float stock = flight(1.0f), real = flight(factor);
    const float rate = stock / real;
    plan.rate = stock > 0 && real > 0 && std::isfinite(rate) ? std::clamp(rate, 0.25f, 4.0f) : 1.0f;
}
}
