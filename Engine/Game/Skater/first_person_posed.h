#pragma once
#include "Engine/Game/Skater/first_person_spring.h"
#include <algorithm>

// First person with a pose of ours on the skater (a plugin's kneel, a clip): such a pose goes on as the skater is handed to
// the renderer, after the animation update the head is read from, so the eyes drawn are elsewhere than the head read says.
// The head is read again before and after the pose goes on, and the view follows the one drawn.
namespace dingosdk::first_person {
// A head: its camera matrix (rows right, up, back, eyes), and where the skater is placed and the hips are.
struct Eyes {
    Matrix head{};
    Vec3 origin{}, hips{};
};
// The eyes moved this far by the pose (metres) are followed wholly; less, by the share of it, so nothing jumps as a pose is
// blended in or out, and one that leaves the head alone (arms) leaves the view as it was.
inline constexpr float posed_whole = 0.15f;
inline float posed_share(const Eyes& before, const Eyes& after) {
    const auto from_origin = [](const Eyes& e) { return subtract({e.head[12], e.head[13], e.head[14]}, e.origin); };
    const float moved = length(subtract(from_origin(after), from_origin(before)));
    return std::isfinite(moved) ? std::clamp(moved / posed_whole, 0.0f, 1.0f) : 0.0f;
}
// The head to follow: the one drawn, `after`. The game's body physics have moved the skater since the head was `read`; that
// step (`before` from `read`) comes in with the share too.
inline Eyes posed_eyes(const Eyes& read, const Eyes& before, const Eyes& after, float share) {
    auto out = after;
    const float rest = 1 - share;
    for (unsigned i = 0; i < 3; ++i) {
        out.head[12 + i] += (read.head[12 + i] - before.head[12 + i]) * rest;
        out.origin[i] += (read.origin[i] - before.origin[i]) * rest;
        out.hips[i] += (read.hips[i] - before.hips[i]) * rest;
    }
    return out;
}
// True first person keeps only a share of the head's quick movement (bob), against the wobble of the game's animation. A
// pose is meant: with it the eyes are kept to, or a kneel leaves the view up in the air behind them.
inline Settings posed_settings(Settings settings, float share) {
    settings.bob += (100 - settings.bob) * share;
    return settings;
}
} // namespace dingosdk::first_person
