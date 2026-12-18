#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <cstdint>

// Whether a body of the client physics world moves: the game's motion type getter (placement_physics.h's motion_type,
// 0x25d5bf0, read 2026-12-16) takes a body handle {world, u32 index, u32 generation}, reads the world's store at
// world + 0x28 and tests two bit arrays of it by the body's index (a byte at index >> 3, bit index & 7): the first,
// rigid_bodies.h's dynamic_bits, gives 3 (dynamic), else the second gives 2 (keyframed), else 1 (fixed). The pinned
// bytes below are the getter's two reads past its first 16 bytes (which placement_adapters.cpp hooks), compared, never
// called. reskate.world.trace's `moving` reads the two arrays itself for the body of the shape a ray hit
// (rigid_bodies.h's shape_body_indices).
namespace dingosdk::game::build::v20260929::body_motion {
inline constexpr std::uintptr_t keyframed_bits = 0xa20;
// mov r9, [rax+28h]; mov rax, [r9+0A08h]; movzx edx, byte [r8+rax]; shr dl, cl; test dl, 1; jz; mov eax, 3; ret
inline constexpr Fingerprint dynamic_test{0x25d5c00, {
    0xe1,0x07,0x4c,0x8b,0x48,0x28,0x49,0x8b,0x81,0x08,0x0a,0x00,0x00,0x41,0x0f,0xb6,
    0x14,0x00,0xd2,0xea,0xf6,0xc2,0x01,0x74,0x06,0xb8,0x03,0x00,0x00,0x00,0xc3,0x49}};
// mov rax, [r9+0A20h]; movzx edx, byte [r8+rax]; mov eax, 0; shr dl, cl; test dl, 1; setnz al; inc eax; ret
inline constexpr Fingerprint keyframed_test{0x25d5c1f, {
    0x49,0x8b,0x81,0x20,0x0a,0x00,0x00,0x41,0x0f,0xb6,0x14,0x00,0xb8,0x00,0x00,0x00,
    0x00,0xd2,0xea,0xf6,0xc2,0x01,0x0f,0x95,0xc0,0xff,0xc0,0xc3,0xcc,0xcc,0xcc,0xcc}};
} // namespace dingosdk::game::build::v20260929::body_motion
