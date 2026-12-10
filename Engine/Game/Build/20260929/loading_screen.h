#pragma once
#include <cstdint>
#include "Engine/Game/Build/fingerprint.h"

// The select hook itself is level_loading::loading_screen_select_contract.
namespace dingosdk::game::build::v20260929::loading_screen {
// RimeLoadScreen primary vtable and +0x08 ILoadScreen control vtable.
inline constexpr std::uintptr_t screen_vtable = 0x65a75f0;
inline constexpr std::uintptr_t control_vtable = 0x65a7648;
// RimeLoadScreenConfig TypeInfo.
inline constexpr std::uintptr_t config_type = 0x7767300;
// RimeLoadScreenInfo TypeInfo.
inline constexpr std::uintptr_t info_type = 0x77671e8;

// Client -> owner (+0x558) -> RimeLoadScreen* (+0x20).
inline constexpr std::uintptr_t client_owner_offset = 0x558;
inline constexpr std::uintptr_t owner_screen_offset = 0x20;

// RimeLoadScreen / ILoadScreen control layout used to detect and dismiss a stuck screen.
inline constexpr std::uintptr_t control_interface_offset = 0x08;
inline constexpr std::uintptr_t control_hide_slot_offset = 0x08;
inline constexpr std::uintptr_t entries_begin_offset = 0x20;
inline constexpr std::uintptr_t entries_end_offset = 0x28;
inline constexpr std::uintptr_t entry_tail_state_back_offset = 0x58;
inline constexpr std::uint32_t entry_state_active = 2u;
inline constexpr std::uintptr_t fading_out_offset = 0x96;

// Reason hash passed by LoadScreenControlEntity::event(0x7C7C4365) when gameplay starts.
inline constexpr std::uint32_t hide_reason_gameplay = 0xAA041E8Au;

// RimeLoadScreen::hide(ILoadScreen* iface, uint32_t reason, bool immediate).
inline constexpr Fingerprint hide_contract{0x43d2500, {
    0x48,0x8b,0x41,0x20,0x4c,0x8b,0x49,0x18,0x4c,0x3b,0xc8,0x74,0x68,0x83,0x78,0xa8,
    0x02,0x75,0x62,0x89,0x91,0x80,0x00,0x00,0x00,0x48,0x83,0xc1,0xf8,0x48,0x8b,0x41}};

// WorldPartitionLoadStateProvider (registered on LoadStateManager domain 2|4 = 6, with no .Enabled
// CVar). Slot +0x18 is getState(ILoadStateProvider*), returning 0 while any WorldPartitionAgent
// has unsettled quadrant streamables and 3 once settled.
inline constexpr std::uintptr_t world_partition_provider_vtable = 0x60e97e0;
inline constexpr std::uintptr_t world_partition_get_state_slot_offset = 0x18;
inline constexpr std::uint32_t load_state_fully_loaded = 3u;
inline constexpr Fingerprint world_partition_get_state_contract{0x70cf60, {
    0x48,0x89,0x6c,0x24,0x18,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0x3d,0xbf,0x15,0x1c,
    0x07,0xbd,0x03,0x00,0x00,0x00,0x48,0x85,0xff,0x74,0x63,0x48,0x83,0xc7,0x68,0x48}};

// TransitionManager singleton (g_transitionManager) and state (+0x30: 0 = TransitionedIn,
// 1 = TransitioningOut, 2 = TransitioningIn, 3 = TransitionedOut, 4 = WaitingForWorldQuality).
// TeleportManager waits for state <= 2 before completing post-spawn cleanup.
inline constexpr std::uintptr_t transition_manager_instance = 0x71f3980;
inline constexpr std::uintptr_t transition_manager_state_offset = 0x30;
inline constexpr std::uint32_t transition_manager_max_in_state = 2u;
inline constexpr Fingerprint transition_manager_update_contract{0x688120, {
    0x40,0x53,0x48,0x83,0xec,0x30,0x48,0x8b,0xd9,0x48,0x8b,0x49,0x48,0x48,0x85,0xc9,
    0x74,0x16,0xe8,0xe9,0x51,0xee,0xff,0x84,0xc0,0x74,0x0d,0x48,0x8b,0xcb,0x48,0x83}};
}
