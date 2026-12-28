#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <cstdint>

// The local skater's on-foot "ProxySkater": a capsule body in the game's physics world (1.8 m tall, 0.5 m round)
// that a drive pulls toward the skater's last motion target each step, and from which the on-foot states take the
// place they start the next target from (read statically 2026-12-15, Skate.exe 0x1005200, 0x10030b0, 0x48318a0):
//   capsule body -> context+0x8e0 (its place less 0.5 up, each step) -> the on-foot target (0x48318a0)
//   -> rig+0x4750 -> the drive's target (PostAnimUpdate2, 0x10030b0 -> 0x1045490) -> the capsule body.
// A warp that leaves the capsule behind is pulled back to it over a few steps. The game's own teleport
// (0x1003750) snaps it first with snap_capsule.
namespace dingosdk::game::build::v20260929::skater_proxy {
// The proxy, in the skater's core ([rig wrapper+0x4630]).
inline constexpr std::uintptr_t core_proxy = 0x890;
// The capsule's place before the drive moved it (a vec4), and its velocity toward the drive's target (both in the
// core; the game works them out again each step).
inline constexpr std::uintptr_t core_place_before = 0x4b0, core_velocity = 0x4c0;
// void (proxy*, const vec4* place, u8 hard): the capsule put at place + its height offset (0.5 up), its velocity
// made zero, the drive's target put there. hard = 1 sets the body's place (0x25db570), as the game's teleport does.
inline constexpr Fingerprint snap_capsule{0x1045d20, {
    0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x81,0xec,0x90,0x00,
    0x00,0x00,0xc4,0xe2,0x79,0x18,0x81,0xbc,0x01,0x00,0x00,0xc5,0xf8,0x59,0x05,0xcd}};
// void (proxy*, vec4* out): the capsule body's place less its height offset (what goes to context+0x8e0).
inline constexpr Fingerprint capsule_place{0x10446f0, {
    0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x40,0x48,
    0x8b,0xf9,0x48,0x8b,0xda,0x48,0x83,0xc1,0x08,0xe8,0x62,0x35,0x59,0x01,0x84,0xc0}};
}
