#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <array>
#include <cstdint>

namespace dingosdk::game::build::v20260929::load_waits {
// What holds the screen black after a teleport, a session marker and the replay editor until the
// world round the skater is loaded.
//
// The load flow manager keeps a list of waits. Each asks for a quality (0 none, 1 low, 2 medium,
// 3 high) of some parts of the world (bits) and has a time limit. Its update(manager, seconds), once a
// frame on the client thread, asks every provider how far its part is, keeps the lowest answer for
// each bit, and ends a wait when the lowest of its bits is at the quality it asks for, or when its
// limit is over; a limit of 0 or less never is. Waits are added and taken out under the manager's
// lock, from the thread that makes or drops them.
//
// Two of the waits hold the screen: the teleport manager's, before the skater is moved, and the
// transition manager's, before the picture comes back. Both take the quality and the limit from a
// transition asset. The ones for session markers and the replay editor ask for high and 60 s, and
// where one part stays short of high for good the whole minute is spent in front of a black screen.
//
// The providers: rendering, mesh streaming and texture streaming (bits 1 and 2), mesh virtual
// textures (2) and the world partition (2 and 4), the only one with bit 4: 0 while a section of the
// map round the skater is still to come, else 3.
inline constexpr Fingerprint update{0x56ee50, {
    0x4c,0x8b,0xdc,0x55,0x49,0x8d,0x6b,0x98,0x48,0x81,0xec,0x60,0x01,0x00,0x00,0x48,
    0x8b,0x05,0x5a,0x55,0xc5,0x06,0x48,0x33,0xc4,0x48,0x89,0x45,0x10,0x49,0x89,0x5b}};
// The manager: its lock (a CRITICAL_SECTION), the providers, the waits and the lowest answers (pairs
// of bit and quality), each a begin and an end.
inline constexpr std::uint32_t manager_lock = 0x10, providers_begin = 0x40, providers_end = 0x48, waits_begin = 0x60,
                               waits_end = 0x68, answers_begin = 0x80, answers_end = 0x88;
// A wait: the quality it asks for, whether it is over and whether its limit ended it (bytes), and the
// limit (float seconds).
inline constexpr std::uint32_t wait_quality = 0x34, wait_over = 0x38, wait_timed_out = 0x39, wait_limit = 0x3c;
// A provider's virtual functions: const char* name(provider), u32 quality(provider).
inline constexpr std::uint32_t provider_name = 0x8, provider_quality = 0x18;
inline constexpr std::uint32_t part_world = 2, part_sections = 4;
inline constexpr std::uint32_t quality_none = 0, quality_low = 1, quality_high = 3;
// What the mesh and texture streaming providers answer from, two copies of it written in turn; the low
// bit of a counter says which holds. Meshes: {bytes enabled, forced loads done, all done; float share
// loaded at +4}, 8 bytes a copy. Textures: {u32 wanted at +8, loaded at +0xc, waiting at +0x10}, 0x18
// bytes a copy; their share is loaded / (loaded + waiting), all of them when none is wanted. Loaded can
// go below zero for a moment, and the share then reads as all of them. Read from:
//   mesh_share_use (the provider's quality): mov rdx, [rip + mesh_streaming] / mov ecx, [rdx + counter] /
//     nop / and ecx, 1 / mov r8, [rdx + rcx*8 + copies]
//   texture_share_use (the same): mov rdx, [rip + texture_streaming] / mov ecx, [rdx + counter] / nop /
//     and ecx, 1 / lea rcx, [rcx + rcx*2] / lea rcx, [rcx*8 + copies] / add rcx, rdx
//   texture_counts_use (FUN_1405f0b40): cmp [rcx + 8], 0 / je / mov edx, [rcx + 0xc] / mov ecx, [rcx + 0x10]
inline constexpr const char* mesh_provider = "MeshStreamingLoadStateProvider";
inline constexpr const char* texture_provider = "TextureStreamingLoadStateProvider";
inline constexpr std::uint32_t mesh_streaming = 0x7703180, mesh_counter = 0x11ab008, mesh_copies = 0x11ab00c,
                               mesh_copy_size = 8, mesh_enabled = 0, mesh_forced_done = 1, mesh_all_done = 2,
                               mesh_share = 4;
inline constexpr std::uint32_t texture_streaming = 0x76e92e0, texture_counter = 0x24e598, texture_copies = 0x24e59c,
                               texture_copy_size = 0x18, textures_wanted = 8, textures_loaded = 0xc, textures_waiting = 0x10;
inline constexpr std::uint32_t mesh_share_use = 0x5efe5e, texture_share_use = 0x5eff1c, texture_counts_use = 0x5f0b40;
inline constexpr std::array<std::uint8_t, 0x19> mesh_share_use_bytes{
    0x48,0x8b,0x15,0x1b,0x33,0x11,0x07,0x8b,0x8a,0x08,0xb0,0x1a,0x01,0x90,0x83,0xe1,0x01,0x4c,0x8b,0x84,
    0xca,0x0c,0xb0,0x1a,0x01};
inline constexpr std::array<std::uint8_t, 0x20> texture_share_use_bytes{
    0x48,0x8b,0x15,0xbd,0x93,0x0f,0x07,0x8b,0x8a,0x98,0xe5,0x24,0x00,0x90,0x83,0xe1,0x01,0x48,0x8d,0x0c,
    0x49,0x48,0x8d,0x0c,0xcd,0x9c,0xe5,0x24,0x00,0x48,0x03,0xca};
inline constexpr std::array<std::uint8_t, 0xc> texture_counts_use_bytes{
    0x83,0x79,0x08,0x00,0x74,0x23,0x8b,0x51,0x0c,0x8b,0x49,0x10};
// The managers with the two waits, and where each keeps its wait. Read from:
//   managers_use (the game's update): mov rcx, [rip + transition_manager] / test / je / ... /
//     call FUN_140688120 / mov rcx, [rip + teleport_manager] / mov rbp, ... / test / je / call FUN_1405677a0
//   transition_wait_use (FUN_140688120): push rbx / sub rsp, 0x30 / mov rbx, rcx / mov rcx, [rcx + 0x48] / test
//   teleport_wait_use (FUN_1405677a0, waiting for quality): mov rcx, [rdi + 0x58] / test / je
inline constexpr std::uint32_t teleport_manager = 0x71ee790, transition_manager = 0x71f3980;
inline constexpr std::uint32_t teleport_wait = 0x58, transition_wait = 0x48;
inline constexpr std::uint32_t managers_use = 0x9357ef, transition_wait_use = 0x688120, teleport_wait_use = 0x567aaf;
inline constexpr std::array<std::uint8_t, 0x39> managers_use_bytes{
    0x48,0x8b,0x0d,0x8a,0xe1,0x8b,0x06,0x48,0x85,0xc9,0x74,0x17,0xc5,0xf8,0x57,0xc0,0xc4,0xe1,0xfb,0x2a,
    0x45,0x00,0xc5,0xfb,0x59,0xce,0xc5,0xf3,0x5a,0xc9,0xe8,0x0e,0x29,0xd5,0xff,0x48,0x8b,0x0d,0x77,0x8f,
    0x8b,0x06,0x48,0x8b,0x6c,0x24,0x50,0x48,0x85,0xc9,0x74,0x05,0xe8,0x78,0x1f,0xc3,0xff};
inline constexpr std::array<std::uint8_t, 0x10> transition_wait_use_bytes{
    0x40,0x53,0x48,0x83,0xec,0x30,0x48,0x8b,0xd9,0x48,0x8b,0x49,0x48,0x48,0x85,0xc9};
inline constexpr std::array<std::uint8_t, 0xd> teleport_wait_use_bytes{
    0x48,0x8b,0x4f,0x58,0x48,0x85,0xc9,0x0f,0x84,0x74,0x01,0x00,0x00};
}
