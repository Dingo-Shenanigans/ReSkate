#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <array>
#include <cstdint>

namespace dingosdk::game::build::v20260929::camera_cut {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// The game's own "cut" of its camera (Extension/Skater/camera_carry.h). Read in the game's code
// 2026-12-14.
//
// The camera the game shows (engine.h's camera_vtable) names what updates it at +0x180, which names
// the camera back at +0x138. A byte of that manager at +0x141 is the cut: 0x17288d0 sets it and does
// nothing else (the camera's handler of the event named "Cut" calls it), and the manager's update
// (0x1728a50) reads it at 0x1728f10, hands it to every part of the camera as it works out the view,
// and clears it at 0x1729051. With it set, the parts that ease the camera (its position's and its
// rotation's lag, and the pull behind what it follows) start again from where they mean to be, so the
// camera is there at once. Where the update does nothing (the game paused) the byte waits for the
// next one that does.
inline constexpr std::uintptr_t camera_manager_offset = 0x180; // camera: its manager
inline constexpr std::uintptr_t manager_camera_offset = 0x138; // manager: the camera back
inline constexpr std::uintptr_t manager_cut_offset = 0x141;    // manager: u8, the cut asked for
inline constexpr Fingerprint request_contract{0x17288d0, {
    0xc6,0x81,0x41,0x01,0x00,0x00,0x01,0xc3,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,
    0x88,0x91,0x58,0x01,0x00,0x00,0xc3,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc}};
inline constexpr Fingerprint update_contract{0x1728a50, {
    0x4c,0x8b,0xdc,0x48,0x81,0xec,0xd8,0x02,0x00,0x00,0x48,0x8b,0x05,0x5f,0xb9,0xa9,
    0x05,0x48,0x33,0xc4,0x48,0x89,0x84,0x24,0xa0,0x02,0x00,0x00,0x49,0x89,0x5b,0x18}};
// Where that update reads the byte (lea r14, [rdi+0x141]; cmp byte [r14], 0) and where it clears it
// (mov byte [rbx], 0).
inline constexpr std::uintptr_t update_reads_cut = 0x1728f10;
inline constexpr std::array<unsigned char, 11> update_reads_cut_bytes{0x4c,0x8d,0xb7,0x41,0x01,0x00,0x00,0x41,0x80,0x3e,0x00};
inline constexpr std::uintptr_t update_clears_cut = 0x1729051;
inline constexpr std::array<unsigned char, 3> update_clears_cut_bytes{0xc6,0x03,0x00};

// Where the camera keeps the way it looks, outside its matrix (read in the game's code
// 2026-12-15). A cut leaves these as they are: the camera's dampers start again, but about the same facing.
//
// The manager names a root at +0x68, which holds four stacks. A stack's entries (0x28 bytes each, from the pointer at
// +0x20 to the one at +0x28) each name a node at +0x10, and a node gives its children through two calls of its table
// (how many, and the one at an index). Two kinds of node keep a yaw:
// - the skater's follower: its yaw now at +0x1e8 and the yaw it is going to at +0x1f8 (pitches at +0x1ec and +0x1fc),
//   radians in the world, the same as a heading (atan2 of forward's x and z), each within pi;
// - the free yaw and pitch (a stick's or the mouse's): its yaw at +0xe8, pitch at +0xec. A byte of its data (the
//   node's +0x10) at +0xe6 says whether they are about the world's axes (0) or about what it is given. Its yaw's sign
//   and unit against a heading were not read: they are told from its value beside the camera's own heading.
inline constexpr std::uintptr_t camera_world_offset = 0x50;   // camera: its rows (right, up, back, place)
inline constexpr std::uintptr_t manager_root_offset = 0x68;
inline constexpr std::uintptr_t root_vtable = 0x6255538;
inline constexpr std::array<std::uintptr_t, 4> root_stack_offsets{0x398, 0x3a0, 0x3a8, 0x3b0};
inline constexpr std::uintptr_t stack_begin_offset = 0x20, stack_end_offset = 0x28, entry_size = 0x28, entry_node_offset = 0x10;
inline constexpr std::uintptr_t node_data_offset = 0x10;
inline constexpr std::uintptr_t node_count_slot = 0x18, node_child_slot = 0x20; // in a node's table
inline constexpr std::array<std::uintptr_t, 3> follower_vtables{0x6082490, 0x6081390, 0x60802f8};
inline constexpr std::uintptr_t follower_yaw_offset = 0x1e8, follower_ideal_yaw_offset = 0x1f8;
inline constexpr std::uintptr_t free_vtable = 0x6259208;
inline constexpr std::uintptr_t free_yaw_offset = 0xe8, free_data_relative_offset = 0xe6;
inline constexpr Fingerprint follower_contract{0x4c08a0, {
    0x48,0x8b,0xc4,0x48,0x89,0x58,0x18,0x48,0x89,0x70,0x20,0x57,0x41,0x54,0x41,0x55,
    0x41,0x56,0x41,0x57,0x48,0x81,0xec,0xb0,0x00,0x00,0x00,0xc5,0xf8,0x29,0x70,0xc8}};
inline constexpr Fingerprint free_contract{0x175cd10, {
    0x40,0x53,0x56,0x57,0x41,0x54,0x41,0x56,0x48,0x81,0xec,0x40,0x02,0x00,0x00,0x4c,
    0x8d,0xa1,0xe8,0x00,0x00,0x00,0x48,0x8b,0xd9,0x48,0x8b,0x49,0x20,0x49,0x8b,0xf0}};
}
