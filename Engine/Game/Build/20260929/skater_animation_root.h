#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <cstdint>

// The local skater's animation keeps a root of its own, apart from its physics, and two paths of where that root has
// been (read in the game's code on 2026-12-16). The game's own skater teleport (0x1003750) ends in 0x0ffd220, which
// writes the root's place and rotation at the new place and starts the second path again there. A warp that leaves them
// at the way in has the animation's root carried across the gap over the next frames: the skater seen to rush from one
// doorway to the other, and the path's speed of the whole jump read by the animation as a fall.
//
// The animation's instance key: [core + core_animation] + animation_key. Each frame PostAnimUpdate1 (0x0febe60) reads
// the root, puts each path's present point at a bone of the pose (0x0ea3290), and gives the animation the paths' speeds.
namespace dingosdk::game::build::v20260929::skater_animation_root {
inline constexpr std::uintptr_t core_animation = 0x610, animation_key = 0x48;
// The animation's root components: an object whose table is in place, at this rva. Its slot +0xa0 (this, key) gives a
// slot whose first word, when not zero, holds the component at +0x18.
inline constexpr std::uintptr_t roots_rva = 0x71e3608, roots_find = 0xa0, slot_component = 0x18;
// The component: its layout object at +0x20 (its table's +0xb8 (this, scratch) gives the layout, whose +8 (u32) is the
// root record's offset in the component's data), and the data's offset from the component at +0x1c (u16; 0 none).
inline constexpr std::uintptr_t component_layout = 0x20, layout_get = 0xb8, layout_record = 8, component_data = 0x1c;
// In the root record: the rotation (a quaternion x, y, z, w) at +0x10. Its place is where root_places says.
inline constexpr std::uintptr_t record_rotation = 0x10, record_place = 0x20;
// void* (void* out[2], component): where the root's place is, out[0] + 0x20; and when out[1] is not zero the place is
// kept in two parts, the whole metres at out[1] + 0x20 and the rest at out[0] + 0x20 (any axis farther than
// place_split_above from 0 is split so: whole = floor).
inline constexpr Fingerprint root_places{0xe572d0, {
    0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x40,0x48,
    0x8b,0x72,0x20,0x48,0x8b,0xd9,0x48,0x8b,0xfa,0xba,0xb9,0x2a,0xad,0x93,0x48,0x8b}};
inline constexpr float place_split_above = 20.0f;
// The two paths ("PTMPath", 0x4e0 bytes), each void* (key): found, or made as the game makes them each frame.
inline constexpr Fingerprint first_path{0xe6dac0, {
    0x40,0x57,0x48,0x83,0xec,0x30,0x48,0x8b,0xf9,0x48,0x8b,0x0d,0x28,0x8d,0x40,0x06,
    0x48,0x8b,0xd7,0x48,0x8b,0x01,0xff,0x90,0xa0,0x00,0x00,0x00,0x48,0x8b,0x00,0x48}};
inline constexpr Fingerprint second_path{0xe6dbc0, {
    0x40,0x57,0x48,0x83,0xec,0x30,0x48,0x8b,0xf9,0x48,0x8d,0x54,0x24,0x48,0x48,0x8b,
    0x0d,0x0b,0x8c,0x40,0x06,0x4c,0x8b,0xc7,0x48,0x8b,0x01,0xff,0x90,0xb0,0x00,0x00}};
// A path's points: a vector of (x, y, z, yaw) from +0x10 to +0x18; its speed when it has too few points (a vec4,
// x, y, z and a yaw rate) at +0x440. The yaws are kept in [-pi, pi).
inline constexpr std::uintptr_t path_begin = 0x10, path_end = 0x18, path_speed = 0x440;
inline constexpr std::size_t path_points_most = 1024;
// float (const quaternion*): the yaw the game keeps in the paths (less pi), of a rotation such as the root's.
inline constexpr Fingerprint yaw_of{0x2d72140, {
    0x48,0x83,0xec,0x58,0xc5,0xfa,0x6f,0x05,0x54,0xa4,0x30,0x03,0xc5,0xf8,0x59,0x19,
    0xc5,0xf9,0x70,0xcb,0x55,0xc5,0xf9,0x70,0xc3,0x00,0xc5,0xf0,0x58,0xd0,0xc5,0xf9}};

// The skater's pose ([core + core_pose]; its table at pose_vtable, its +8 the animation's instance, [core + 0x610]): what
// its bones are drawn and read from (read in the game's code on 2026-12-16). A bone's place in the world (bone_world,
// 0x12e08d0, then 0x4892cf0) is the pose's own chain of the bones' turns and places, the whole metres kept at
// [pose + pose_buffer] + pose_buffer_offset (read to be the record root_places gives as out[1]) added for any bone but
// the first, put in the world by the transform at pose + pose_world (four rows: right, up, forward, place). The camera follows a bone so found (0x177e120 writes its
// place as the followed one), so a warp that leaves the pose where it was has the camera chase it across until the
// animation has drawn the pose again. Another transform at pose + pose_world_before, made as the first one.
inline constexpr std::uintptr_t core_pose = 0x608, pose_vtable = 0x61c6168, pose_animation = 8, pose_world = 0x50,
                                pose_world_before = 0x90, pose_buffer = 0xd0, pose_buffer_offset = 0x20;
inline constexpr Fingerprint bone_world{0x12e08d0, {
    0x40,0x53,0x48,0x83,0xec,0x60,0x80,0x79,0x48,0x00,0x49,0x8b,0xd8,0x75,0x24,0xc5,
    0xfc,0x10,0x05,0xe9,0x2d,0x0f,0x05,0xc4,0xc1,0x7c,0x11,0x00,0xc5,0xfc,0x10,0x0d}};
} // namespace dingosdk::game::build::v20260929::skater_animation_root
