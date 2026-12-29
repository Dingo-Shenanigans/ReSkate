#pragma once
#include "Extension/AnimationStudio/pose_math.h"
#include "Extension/Multiplayer/Net/protocol.h"
#include <algorithm>

// How the other players are sent a board whose deck's mount a plugin draws at a place of its own
// (reskate.board.set on rig bone 2, which everything seen of the board hangs on): one towed along, say.
//
// A bone travels relative to its parent, and every game and server holds a board's to a metre or two from it
// (limit_bone_reach). With only the mount moved, a board towed on from where the game's own one lies stopped
// that far from there for everyone else. So the rig's place in the world goes along with the mount, and the
// board's entity with them: the same board in the same spot, with every bone near its parent.
namespace dingosdk::board_pose {
// The deck's mount in the frame of the rig's place (rig bone 1).
struct Mount {
    anim_studio::Vec3 position{};
    anim_studio::Quat rotation{0, 0, 0, 1};
};
// How far (metres) a mount is drawn from its own place before the board starts to go along, and when it has
// gone all the way. Nearer (a deck lowered or tipped under the feet) only the mount moves. In between the board
// catches up, so that nothing jumps as a tow begins. 0.5 is the least a server may hold a bone to.
inline constexpr float goes_along_from = 0.25f, goes_along_whole = 0.5f;

// `drawn`: the mount as the plugin has it; `own`: as the game has it.
inline void send_mount(multiplayer::Pose& pose, const Mount& drawn, const Mount& own) noexcept {
    using namespace anim_studio;
    using namespace anim_studio::pose_math;
    if (pose.board.size() < 4) return;
    // The board's entity, then its rig from bone 0.
    auto &entity = pose.board[0], &place = pose.board[2], &mount = pose.board[3];
    const Vec3 moved = sub(drawn.position, own.position);
    const float along = std::clamp((length(moved) - goes_along_from) / (goes_along_whole - goes_along_from), 0.0f, 1.0f);
    mount.position = sub(drawn.position, scaled(moved, along));
    mount.rotation = drawn.rotation;
    if (!(along > 0)) return;
    // The entity lies under the drawn mount as it lay under the game's own, turned with it: it is where the
    // board is heard and is solid.
    const Quat facing = normalised(place.rotation);
    const Quat turn = normalised(multiply(multiply(facing, multiply(drawn.rotation, conjugate(own.rotation))), conjugate(facing)));
    const Vec3 from = add(place.position, rotate(facing, own.position)), to = add(place.position, rotate(facing, drawn.position));
    auto under = entity;
    under.position = add(to, rotate(turn, sub(entity.position, from)));
    under.rotation = normalised(multiply(turn, entity.rotation));
    entity = multiplayer::interpolate(entity, under, along);
    place.position = add(place.position, rotate(facing, scaled(moved, along)));
}
}
