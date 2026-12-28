#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace dingosdk::game::build::v20260929::world_partition {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// Where the game loads the detailed world (Extension/Rendering/world_detail.h). Read in the game's
// code 2026-12-14.
//
// The detailed world is the world partition's: quadrants loaded round a list of agents, at most 16,
// each a place. The game makes one that follows its camera ("CameraAgent"), one a player
// ("Player_<id>"), and ones that stay where they are put: "Teleport" (its teleport loads where the
// player is going before moving them) and "DingoInMenuFocusAgent". Each update the partition asks
// each agent where it is (0x53ee1f0): one of the kind that stays put keeps the transform it has, and
// has its quadrants chosen again when that is more than half a metre from where it last was. So an
// agent of that kind whose transform is written before the update is followed by the game.
//
// The partitions, one a realm: [partitions] the client's.
inline constexpr std::uintptr_t partitions = 0x78ce530;
inline constexpr std::uintptr_t partition_agents_in_use_offset = 0x60; // u64: a bit for each of the 16 places taken
inline constexpr std::uintptr_t partition_ready_offset = 0x98;         // null until the level's quadrants are there
inline constexpr unsigned most_agents = 16;
// update(partition): returns at once while the level's quadrants are not there.
inline constexpr Fingerprint update_contract{0x53ee400, {
    0x41,0x56,0x48,0x81,0xec,0x80,0x00,0x00,0x00,0x48,0x8b,0x05,0xb0,0x5f,0xdd,0x01,
    0x48,0x33,0xc4,0x48,0x89,0x44,0x24,0x58,0x48,0x83,0xb9,0x98,0x00,0x00,0x00,0x00}};
// create_agent(partition, name, parameters) -> agent. A name already there is the game's own
// breakpoint: remove_agent first, as the game's teleport does. remove_agent does nothing for a name
// that is not there.
inline constexpr Fingerprint create_agent_contract{0x53e5ac0, {
    0x40,0x56,0x57,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x28,0x48,0x8b,0x05,0x86,0x98,
    0x4e,0x02,0x49,0x8b,0xf0,0x4c,0x8b,0xf2,0x48,0x8b,0xf9,0x48,0x85,0xc0,0x75,0x1a}};
inline constexpr Fingerprint remove_agent_contract{0x53ea230, {
    0x48,0x89,0x74,0x24,0x20,0x57,0x41,0x55,0x41,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,
    0x79,0x78,0x4c,0x8d,0x79,0x68,0x4c,0x8b,0xe9,0x48,0x85,0xff,0x0f,0x84,0x23,0x02}};
// The parameters: the realm (0 the client's), the kind (0 stays where it is put), a transform (four
// rows, the position last) taken only when the byte after it is set, a player's id (0xff none), and
// which of the level's roles it loads as (0 the camera's and the menu focus's, 1 the players' and the
// teleport's). The transform is copied into the agent whole; the agent that follows the camera has the
// camera's transform written into it whole each update (as the game's camera manager gives it,
// 0x53ee1f0), so its rows are as the camera's: right, up, back. Where the quadrants are chosen only the
// position is read (0x53ee920). create_agent reads the parameters up to the role's end.
inline constexpr std::size_t parameters_size = 0x68;
inline constexpr std::uintptr_t parameters_realm_offset = 0x00;
inline constexpr std::uintptr_t parameters_kind_offset = 0x04;
inline constexpr std::uintptr_t parameters_transform_offset = 0x10;
inline constexpr std::uintptr_t parameters_transform_given_offset = 0x50;
inline constexpr std::uintptr_t parameters_player_offset = 0x60;
inline constexpr std::uintptr_t parameters_role_offset = 0x64;
inline constexpr std::int32_t kind_placed = 0;
inline constexpr std::int32_t no_player = 0xff;
// An agent.
inline constexpr std::uintptr_t agent_vtable = 0x67ea790;
inline constexpr std::uintptr_t agent_realm_offset = 0x10;
inline constexpr std::uintptr_t agent_kind_offset = 0x20;
inline constexpr std::uintptr_t agent_transform_offset = 0x30; // 0x40 bytes (its name is not in it: the partition's map of names has it)
inline constexpr std::uintptr_t agent_place_offset = 0x7c;     // u8: its bit in the partition's places taken
// The game's string, one pointer to its characters: make(out, characters, length).
inline constexpr Fingerprint make_string_contract{0x1584dd0, {
    0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x6c,0x24,0x20,0x56,0x48,0x83,0xec,0x20,0x41,
    0x8b,0xd8,0x48,0x8b,0xea,0x48,0x8b,0xf1,0x45,0x85,0xc0,0x75,0x1a,0x48,0x8d,0x05}};

// What the game streams meshes and textures for besides its camera (a guess from the code, 2026-12-14: read where it
// is set and where it is copied on, not where it is used). The game's view manager ([view_manager]) keeps a second
// transform for its view, with a switch: set(manager, transform, 0, 0, field of view in degrees or -1) and
// clear(manager, 0, 0), its vtable's slots 0x10 and 0x18. The game's only caller read is its in-menu focus, which
// sets it right after making its agent in the partition, and clears it when it removes that agent. One for a view.
inline constexpr std::uintptr_t view_manager = 0x75cbc48;
inline constexpr std::uintptr_t view_manager_set_slot = 0x10;
inline constexpr std::uintptr_t view_manager_clear_slot = 0x18;
// Both find the view it is kept in with the manager's vtable's +0x98 (manager, 0, 0; null for none), which keeps the
// transform at +0x170 (0x40 bytes, as given), the field of view (radians) at +0x1b0 and the switch at +0x1b4 (u8).
inline constexpr std::uintptr_t view_manager_view_slot = 0x98;
inline constexpr std::uintptr_t second_view_transform_offset = 0x170;
inline constexpr std::uintptr_t second_view_on_offset = 0x1b4;
inline constexpr Fingerprint set_second_view_contract{0x2f130e0, {
    0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x01,0x45,0x8b,0xd0,0x48,0x8b,0xda,0x45,
    0x8b,0xc1,0x41,0x8b,0xd2,0xff,0x90,0x98,0x00,0x00,0x00,0x48,0x85,0xc0,0x74,0x36}};
inline constexpr Fingerprint clear_second_view_contract{0x2f0abd0, {
    0x48,0x83,0xec,0x28,0x48,0x8b,0x01,0xff,0x90,0x98,0x00,0x00,0x00,0x48,0x85,0xc0,
    0x74,0x07,0xc6,0x80,0xb4,0x01,0x00,0x00,0x00,0x48,0x83,0xc4,0x28,0xc3,0xcc,0xcc}};

inline constexpr std::array<Fingerprint, 6> contracts{update_contract, create_agent_contract, remove_agent_contract, make_string_contract,
    set_second_view_contract, clear_second_view_contract};
}
