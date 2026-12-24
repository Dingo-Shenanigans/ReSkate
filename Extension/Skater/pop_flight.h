#pragma once
#include <algorithm>
#include <cmath>

// How long a Dark Pop's flight lasts (no_bail.cpp, "full flight" and the re-aim).
namespace dingosdk::pop_flight {
inline constexpr float engine_gravity = 9.81f; // m/s^2, down
// A pop at one moment of its flight: its speed up (m/s) and how high over the place it left (m).
struct Rise {
    float up{}, high{};
};
// `seconds` later, having fallen at `fall` (m/s^2, down).
inline Rise after(const Rise& r, float seconds, float fall) noexcept {
    return {r.up - fall * seconds, r.high + r.up * seconds - 0.5f * fall * seconds * seconds};
}
// How long until it is back at the height it left, falling at `fall` from here on; 0 when it is under it.
inline float left(const Rise& r, float fall) noexcept {
    if (r.up <= 0 && r.high <= 0) return 0.0f;
    return (r.up + std::sqrt(r.up * r.up + 2.0f * fall * std::max(0.0f, r.high))) / fall;
}
// The same `elapsed` seconds after it left at `v0` (m/s, up). It has flown at the engine's gravity so far (the physics air
// state) and flies at its curve's from here on, which may be the trainer's.
inline float air_left(float v0, float elapsed, float fall) noexcept { return left(after({v0, 0.0f}, elapsed, engine_gravity), fall); }
}
