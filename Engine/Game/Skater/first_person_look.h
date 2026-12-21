#pragma once
#include <algorithm>
#include <array>
#include <cmath>

// First person looking round with the right stick while the skater is off the board: the view turned from the head's own,
// as the head would turn, by a yaw (about the world's up) and a pitch (about the view's own right), both from the stick, by
// time: at 60 ticks a second as Freecam turns (free_flight.h: 0.0025 radians a tick for each unit of look_x and look_y, 25
// at a full stick), and as fast at any other frame rate. The head turns as far as
// a head does, yaw_most either way of the body and never past pitch_most up or down; the body drawn follows the head round
// (body_turn_start and on, as SnowSkate's snowball aim turns its skater), so the view can go all the way round. On the
// board (or with first person off), the view and the body are eased back together to the game's own, so neither jumps.
namespace dingosdk::first_person {
struct Look {
    float yaw{}, pitch{}; // radians: the view to the left (seen from above, counterclockwise) and up, from the head's own
    float body{};         // radians: the body drawn turned to the left from where the game has it, about the world's up
    bool turning{};       // the body is turning to face the view
};
// (look_rate: radians a second for each unit of look_x and look_y.)
inline constexpr float look_rate = 0.0025f * 60, yaw_most = 1.75f, pitch_most = 1.45f, look_return = 6.0f;
// The body starts to turn once the view is this far round from it, or at once while walking, and turns until it faces the
// view, at these rates (radians a second): SnowSkate's own (snowballs.lua, turn_body).
inline constexpr float body_turn_start = 0.541f, body_turn_rate = 2.6f, body_turn_rate_walking = 4.0f, body_turn_done = 0.005f;
// The look after one tick: `look_x`, `look_y` the stick as Freecam reads it (look_y under 0 is up), `on_foot` whether
// the skater is off the board with the look on (the stick at 0 then leaves the view where it is), `walking` whether the
// skater is moving over the ground, `seconds` the tick.
inline Look step_look(Look look, float look_x, float look_y, bool on_foot, bool walking, float seconds) {
    if (!std::isfinite(look.yaw) || !std::isfinite(look.pitch) || !std::isfinite(look.body)) look = {};
    if (!std::isfinite(seconds) || seconds < 0) seconds = 0;
    // (The body and the view go round together: a whole turn off both changes nothing drawn, and the way back is the short one.)
    constexpr float pi = 3.14159265f;
    if (look.body > pi) look.body -= 2 * pi, look.yaw -= 2 * pi;
    if (look.body < -pi) look.body += 2 * pi, look.yaw += 2 * pi;
    if (!on_foot) {
        const float keep = std::exp(-look_return * std::min(seconds, 0.1f));
        look.yaw *= keep;
        look.pitch *= keep;
        look.body *= keep;
        look.turning = false;
        if (std::abs(look.yaw) < 1e-4f && std::abs(look.pitch) < 1e-4f && std::abs(look.body) < 1e-4f) look = {};
        return look;
    }
    const float turn = look_rate * std::min(seconds, 0.1f);
    if (std::isfinite(look_x))
        look.yaw = std::clamp(look.yaw - std::clamp(look_x, -250.0f, 250.0f) * turn, look.body - yaw_most, look.body + yaw_most);
    if (std::isfinite(look_y)) look.pitch = std::clamp(look.pitch - std::clamp(look_y, -250.0f, 250.0f) * turn, -pitch_most, pitch_most);
    const float apart = look.yaw - look.body;
    if (walking || std::abs(apart) > body_turn_start) look.turning = true;
    if (look.turning) {
        const float most = (walking ? body_turn_rate_walking : body_turn_rate) * std::min(seconds, 0.1f);
        const float step = std::clamp(apart, -most, most);
        look.body += step;
        if (std::abs(apart - step) < body_turn_done) look.turning = false;
    }
    return look;
}
// The camera matrix (rows right, up, back, position; each row's fourth lane left as it is) turned by `look`: its axes
// turned up by the pitch about its own right, then round by the yaw about the world's up; its place turned by the body's
// turn about the world's up through `pivot` (the hips the body turns on), as the head drawn goes round with the body. The
// head's own tilt is kept. The pitch is held so the view never goes past pitch_most from level.
inline std::array<float, 16> looked(std::array<float, 16> m, Look look, const std::array<float, 3>& pivot) {
    if (look.yaw == 0 && look.pitch == 0 && look.body == 0) return m;
    if (!std::isfinite(look.yaw) || !std::isfinite(look.pitch) || !std::isfinite(look.body)) return m;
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
    if (look.body != 0 && std::isfinite(pivot[0]) && std::isfinite(pivot[1]) && std::isfinite(pivot[2])) {
        const V from{m[12] - pivot[0], m[13] - pivot[1], m[14] - pivot[2]};
        const auto to = turn(from, world_up, look.body);
        m[12] = pivot[0] + to[0], m[13] = pivot[1] + to[1], m[14] = pivot[2] + to[2];
    }
    return m;
}
} // namespace dingosdk::first_person
