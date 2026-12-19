#pragma once
#include <algorithm>
#include <array>
#include <cmath>

// The speed a board may have a physics step after a warp. A warp leaves the rider out of place against its board for a
// few steps, and the game gives the board a share of the rider's catching up as it lands: 2 to 3 m/s in one step, after
// every warp, which added up between two doorways that face each other.
namespace dingosdk::warp_speed {
using Vec = std::array<float, 3>;
inline constexpr float gravity = 9.81f;
inline constexpr float gain_most = 0.4f; // m/s in one step: a push, a pump or a slope gives less; over it, all of the gain is taken back

// What to multiply the level part of `now` by, the board's velocity a step after it went at `before` and since `drop` m
// lower: 1 unless it has gained more along the ground than all its speed before and the drop can give it. (The upright
// part is left: a pop is no gain of this kind.)
inline float held(const Vec& before, const Vec& now, float drop) noexcept {
    const float had = before[0] * before[0] + before[1] * before[1] + before[2] * before[2];
    const float level = std::sqrt(now[0] * now[0] + now[2] * now[2]);
    if (!std::isfinite(had) || !std::isfinite(level) || !std::isfinite(drop) || level < 1.0f) return 1.0f;
    const float could = std::sqrt(had + 2 * gravity * std::clamp(drop, 0.0f, 5.0f));
    return level > could + gain_most ? could / level : 1.0f;
}
} // namespace dingosdk::warp_speed
