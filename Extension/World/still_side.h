#pragma once

// Of two bodies in contact, the one world_holes' contact pass looks at: the still side, against a mover (Extension/World/
// world_holes.cpp). How much a body moves: 2 dynamic (moved by contacts: a board, a ragdoll), 1 keyframed (moved by the
// game or by ReSkate: the skater's capsule on foot, a moving level piece, a guarded collision copy), 0 fixed (the level).
// The one that moves more is the mover. Two that move alike are nothing to it, but for two keyframed ones of which one is
// guarded (guarded_bodies.h): that one is the still side, so the skater on foot meets it only where it is kept, as anything
// else does. Pure: tested in Test/still_side_tests.cpp.
namespace dingosdk::world_holes {
enum class Still : unsigned char { neither, first, second };
inline constexpr int motion(bool dynamic, bool keyframed) noexcept { return dynamic ? 2 : keyframed ? 1 : 0; }
inline constexpr Still still_side(int motion_a, int motion_b, bool guarded_a = false, bool guarded_b = false) noexcept {
    if (motion_a != motion_b) return motion_a > motion_b ? Still::second : Still::first;
    if (motion_a == 1 && guarded_a != guarded_b) return guarded_a ? Still::first : Still::second;
    return Still::neither;
}
}
