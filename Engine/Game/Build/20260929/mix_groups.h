#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <cstddef>
#include <cstdint>

// The game's mix groups: the tree every sound's loudness goes through (each belongs to one, the groups to others above
// them). Read in the game's code and data 2026-12-19.
namespace dingosdk::game::build::v20260929::mix_groups {
// The groups worked out anew, each sound update: (the mixer system, the time since the last). First what the active
// mixers set, then each group's values from its parent's, for the groups marked changed (and those whose parent is, while
// it is). The game holds its audio lock as it calls it.
inline constexpr Fingerprint update{0x151b130, {0x48,0x89,0x4c,0x24,0x08,0x53,0x55,0x56,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x58,0x80,0xb9,0x9c,0x1a,0x00,0x00,0x00,0x48,0x8b,0xf1,0xc5,0xf8,0x29,0x74}};

// The mixer system (its constructor: 0x150f0a0).
inline constexpr std::size_t system_groups = 0x1a88;      // pointers to the groups
inline constexpr std::size_t system_group_size = 0x1a90;  // u32
inline constexpr std::size_t system_group_count = 0x1a98; // u32
inline constexpr std::uint32_t group_size = 0x208;

// A group.
inline constexpr std::size_t group_asset = 0x00;  // its MixGroup
inline constexpr std::size_t group_parent = 0x08; // the group above it
inline constexpr std::size_t group_marks = 0x20;  // u8
inline constexpr std::uint8_t mark_changed = 0x20; // worked out in the next update, and cleared by it once at rest
// Its gain, the first of its values (dB): the parent's, its own and the mixers' offset together, when they are added. The
// offset can be kept between two limits, as 0x151ae10 works the gain out (0x151b0b9: no less than the first, then no more
// than the second); no group of the game's data has them.
inline constexpr std::size_t gain_limited = 0x5c; // u8
inline constexpr std::size_t gain_least = 0x60, gain_most = 0x64; // float
inline constexpr std::size_t gain_joined = 0x6c;  // u32: how the three go together
inline constexpr std::uint32_t joined_added = 0;

inline constexpr std::size_t asset_name = 0x18;   // const char*
// The group over all of the game's own background: the city's and the parks' beds, water, weather and what is placed in the
// world to be heard. Music, voices, menus, the skaters and the boards are under others.
inline constexpr const char* ambience = "AMBIANCE";
}
