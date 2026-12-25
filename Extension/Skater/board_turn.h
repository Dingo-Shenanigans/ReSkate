#pragma once
#include "Extension/AnimationStudio/anim_core.h"
#include "Extension/AnimationStudio/pose_math.h"
#include <algorithm>
#include <cmath>
#include <span>

// The board in the skater's hands going round with the body drawn turned (skater_animation.h, turn_drawn_body). The board is an
// entity of its own with its own rig, so turning the skater's Hips left it where the game's own hands were. Only what is worked
// out, apart from the game; skater_animation.cpp reads and writes the poses.
namespace dingosdk::skater_animation {
// A place in the world turned by `yaw` radians to the left about the world's up through `pivot`; its scale as it is.
inline anim_studio::Joint turned_about(anim_studio::Joint placed, const anim_studio::Vec3& pivot, float yaw) noexcept {
    using namespace anim_studio;
    const Quat turn{0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f)};
    placed.position = pose_math::add(pivot, rotate(turn, pose_math::sub(placed.position, pivot)));
    placed.rotation = normalised(multiply(turn, placed.rotation));
    return placed;
}
// How near a hand joint (the wrist) is to the nearest of the board's bones, both in the world, in metres.
inline float hand_from_board(std::span<const anim_studio::Vec3> hands, std::span<const anim_studio::Vec3> board) noexcept {
    float nearest = 1e9f;
    for (const auto& hand : hands)
        for (const auto& bone : board) nearest = std::min(nearest, anim_studio::pose_math::length(anim_studio::pose_math::sub(hand, bone)));
    return nearest;
}
// Whether the board is in the hands, and how much of the body's turn it takes: all of it while it is, none once it is let go
// (lying on the ground, thrown down, under the feet), eased between the two so it does not jump as it is picked up or dropped.
struct CarriedBoard {
    // In the hands from `take` of a wrist, until past `leave`. (Lying by a skater who stands, a board is further than that
    // from the wrists.)
    static constexpr float take = 0.45f, leave = 0.6f, ease_seconds = 0.15f;
    bool carried{};
    float weight{};
    double at{-1};
    // `distance` as hand_from_board has it, at `now` (seconds). After a pause (nothing turned) it starts where it should be.
    float step(float distance, double now) noexcept {
        const bool fresh = at < 0 || now < at || now - at > 0.25;
        carried = distance < (carried && !fresh ? leave : take);
        const float to = carried ? 1.0f : 0.0f;
        const float most = fresh ? 1.0f : static_cast<float>(now - at) / ease_seconds;
        weight = std::clamp(to, weight - most, weight + most);
        at = now;
        return weight;
    }
};
} // namespace dingosdk::skater_animation
