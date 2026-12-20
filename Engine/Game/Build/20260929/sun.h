#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <cstddef>
#include <cstdint>

// The sun (the game's outdoor light) as the renderer has it. Read in the game's code 2026-12-19.
//
// Each frame the game works out the outdoor light of every view from the lights in force there, blended, and keeps it
// twice: as it was worked out, and in the view's set of values, which the renderer reads. The second is written only when
// the first changes, so one changed there stays until the level's own light changes.
namespace dingosdk::game::build::v20260929::sun {
// The outdoor lights worked out anew: (self, context), once a frame on the thread that readies the renderer's values.
inline constexpr Fingerprint solve{0x4e54660, {0x48,0x81,0xec,0xc8,0x00,0x00,0x00,0xe8,0x54,0x98,0xfe,0xff,0x8b,0x05,0x4a,0xc3,0x99,0x02,0x89,0x84,0x24,0xe8,0x00,0x00,0x00,0x24,0x3f,0x0f,0xb6,0xc8,0x48,0x8b}};
// One view's, called by it: (key, record, what to do). Not called here: it says where a record keeps the two.
inline constexpr Fingerprint solve_record{0x4dad240, {0x4c,0x8b,0xdc,0x49,0x89,0x73,0x18,0x41,0x56,0x48,0x81,0xec,0x90,0x00,0x00,0x00,0x49,0x8b,0x00,0x48,0x8b,0xf2,0x48,0x8b,0x4a,0x18,0x4d,0x8b,0xf0,0x8b,0x10,0x8b}};
// What the renderer works out from a light (its direction, its brightness as the surfaces take it, what it is told
// apart by), made again: (the view's set of values, the light's values). The game calls it after it writes them.
inline constexpr Fingerprint renew{0x4f9bf80, {0x40,0x53,0x55,0x56,0x57,0x48,0x83,0xec,0x28,0xf7,0x82,0x30,0x01,0x00,0x00,0x00,0x10,0x00,0x00,0x48,0x8b,0xea,0x48,0x8b,0xd9,0x74,0x5a,0x48,0x8b,0x72,0x60,0xe8}};

inline constexpr std::uintptr_t values_pointer = 0x78a4e08; // an object whose +0xb0 is the views' records' owner
inline constexpr std::size_t values_owner = 0xb0;
inline constexpr std::uintptr_t light_id = 0x77f09bc;       // u32: which of the kinds of values the outdoor light is
inline constexpr std::uint32_t most_kinds = 64;             // (the renderer's set has a bit for each)

// The owner's records, one for each view, in a hash map: chains of nodes, the bucket after the last holding the end.
inline constexpr std::size_t owner_map = 0x1ba0;
inline constexpr std::size_t map_buckets = 0x00, map_bucket_count = 0x08, map_count = 0x0c; // pointer, u32, u32
inline constexpr std::size_t node_record = 0x10, node_next = 0x20;
// A record: as worked out, and the view's set (both pointers by kind).
inline constexpr std::size_t record_worked_out = 0x20;
inline constexpr std::size_t record_values = 0x220;

// A light: its table, then its values.
inline constexpr std::uintptr_t light_vtable = 0x637a660;
inline constexpr std::size_t light_values = 0x10;
// In its values. The direction as two angles in degrees: the height over the horizon, and the heading from +z toward +x.
inline constexpr std::size_t color = 0x50;            // float[3], linear
inline constexpr std::size_t height = 0xbc, heading = 0xd4;
inline constexpr std::size_t shadow_height = 0x128, shadow_heading = 0x12c; // in use when shadow_own is set
inline constexpr std::size_t changed = 0x130;         // u32: which of them the game changed (its textures among them)
inline constexpr std::size_t intensity = 0x138;       // float
inline constexpr std::size_t shadow_own = 0x150, enabled = 0x152; // u8
}
