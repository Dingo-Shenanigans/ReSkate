#pragma once
#include <algorithm>
#include <array>
#include <cmath>

// First person looking round with the right stick while the skater is off the board: the view turned from the head's own,
// as the head would turn, by a yaw (about the world's up) and a pitch (about the view's own right), both from the stick at
// Freecam's rate (free_flight.h: 0.0025 radians a unit of look_x and look_y, 25 at a full stick). As far as a head turns:
// yaw_most either way, and never past pitch_most up or down. On the board (or with first person off), eased back to the
// head's own view, so the view never jumps.
namespace dingosdk::first_person {
struct Look {
    float yaw{}, pitch{}; // radians: to the left (seen from above, counterclockwise) and up
};
inline constexpr float look_rate = 0.0025f, yaw_most = 1.75f, pitch_most = 1.45f, look_return = 6.0f;
// The look after one tick: `look_x`, `look_y` the stick as Freecam reads it (look_y under 0 is up), `on_foot` whether
// the stick turns it now, `seconds` the tick.
inline Look step_look(Look look, float look_x, float look_y, bool on_foot, float seconds) {
    if (!std::isfinite(look.yaw) || !std::isfinite(look.pitch)) look = {};
    if (!std::isfinite(seconds) || seconds < 0) seconds = 0;
    if (!on_foot) {
        const float keep = std::exp(-look_return * std::min(seconds, 0.1f));
        look.yaw *= keep;
        look.pitch *= keep;
        if (std::abs(look.yaw) < 1e-4f && std::abs(look.pitch) < 1e-4f) look = {};
        return look;
    }
    if (std::isfinite(look_x)) look.yaw = std::clamp(look.yaw - std::clamp(look_x, -250.0f, 250.0f) * look_rate, -yaw_most, yaw_most);
    if (std::isfinite(look_y)) look.pitch = std::clamp(look.pitch - std::clamp(look_y, -250.0f, 250.0f) * look_rate, -pitch_most, pitch_most);
    return look;
}
// The camera matrix (rows right, up, back, position; each row's fourth lane left as it is) turned by `look`: its axes
// turned up by the pitch about its own right, then round by the yaw about the world's up; its place unchanged. The head's
// own tilt is kept. The pitch is held so the view never goes past pitch_most from level.
inline std::array<float, 16> looked(std::array<float, 16> m, Look look) {
    if (look.yaw == 0 && look.pitch == 0) return m;
    if (!std::isfinite(look.yaw) || !std::isfinite(look.pitch)) return m;
    using V = std::array<float, 3>;
    const auto row = [&](int r) { return V{m[r * 4], m[r * 4 + 1], m[r * 4 + 2]}; };
    const auto put = [&](int r, const V& v) { m[r * 4] = v[0], m[r * 4 + 1] = v[1], m[r * 4 + 2] = v[2]; };
    // (Rodrigues: v turned by `a` about the unit axis k.)
    const auto turn = [](const V& v, const V& k, float a) {
        const float c = std::cos(a), s = std::sin(a), d = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
        const V x{k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0]};
        return V{v[0] * c + x[0] * s + k[0] * d * (1 - c), v[1] * c + x[1] * s + k[1] * d * (1 - c), v[2] * c + x[2] * s + k[2] * d * (1 - c)};
    };
    V right = row(0), up = row(1), back = row(2);
    // (Up by the pitch: the forward, -back, turned toward up; held within pitch_most of level.)
    const float level = std::asin(std::clamp(-back[1], -1.0f, 1.0f));
    const float pitch = std::clamp(level + look.pitch, -pitch_most, pitch_most) - level;
    // (About its right, a turn by the pitch takes the forward, -back, up toward its up.)
    up = turn(up, right, pitch);
    back = turn(back, right, pitch);
    const V world_up{0, 1, 0};
    right = turn(right, world_up, look.yaw);
    up = turn(up, world_up, look.yaw);
    back = turn(back, world_up, look.yaw);
    put(0, right), put(1, up), put(2, back);
    return m;
}
} // namespace dingosdk::first_person
