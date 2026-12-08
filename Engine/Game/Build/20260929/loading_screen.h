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
}
