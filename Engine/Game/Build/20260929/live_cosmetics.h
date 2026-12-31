#pragma once
#include <array>
#include <cstdint>

namespace dingosdk::game::build::v20260929::live_cosmetics {
// Loads a bundle of DelmarItemCollectionAsset(s) into the given compartment and
// registers their DelmarItemAsset(s) in cosmetics_manager:
// (loader, bundle_name, eastl::vector<eastl::string>* collections, uint16_t compartment, int handle, uint8_t flag)
inline constexpr std::uintptr_t load_collection_bundle = 0x550500;
inline constexpr std::array<unsigned char, 32> load_collection_bundle_prefix{
    0x40,0x55,0x53,0x56,0x57,0x41,0x56,0x41,0x57,0x48,0x8b,0xec,0x48,0x83,0xec,0x68,
    0x8b,0x7d,0x58,0x4c,0x8b,0xf1,0x48,0x8b,0x0d,0x03,0x7a,0xc5,0x06,0x45,0x0f,0xb7};

// Resolves a named loaded asset in a compartment:
// (uint16_t compartment, const char* name, void* type_tag, int flags) -> void* asset
inline constexpr std::uintptr_t resolve_asset = 0x41b5800;
// Type tag passed to resolve_asset by load_collection_bundle (&DAT_14722ea28).
inline constexpr std::uintptr_t asset_type_tag = 0x722ea28;

// Registers resolved DelmarItemCollectionAsset* array into cosmetics_manager:
// (void* cosmetics_mgr, void** array_ptr, uint8_t flag)
inline constexpr std::uintptr_t register_named = 0x557c40;

// Dynamic bundle streamer (used by FUN_140477c50) that allocates a fresh compartment per bundle.
inline constexpr std::uintptr_t bundle_streamer_table = 0x73c7cb0;
inline constexpr std::uintptr_t bundle_streamer_offset = 0x714d180;
inline constexpr std::uintptr_t init_bundle_request = 0x2b55f80;
inline constexpr std::uintptr_t destroy_request_string = 0x1586050;
inline constexpr std::uintptr_t request_bundle_mount = 0x2b60220;
inline constexpr std::uintptr_t is_bundle_mounted = 0x2b60080;
inline constexpr std::uintptr_t get_bundle_compartment = 0x2b5b520;
inline constexpr std::uintptr_t release_bundle_handle = 0x2b61220;
inline constexpr std::uintptr_t kick_bundle_manager = 0x41ef0d0;
} // namespace dingosdk::game::build::v20260929::live_cosmetics
