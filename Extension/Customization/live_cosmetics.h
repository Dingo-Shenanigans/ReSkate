#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace dingosdk::live_cosmetics {
// Installs the level-load observation hook on Frostbite's collection bundle
// loader (0x550500). Safe to call once at runtime init.
bool install(std::uintptr_t base) noexcept;

// Runs queued live-load / wear requests on the client thread.
void tick() noexcept;

// True when the collection loader hook and cosmetics_manager are ready for live loads.
bool ready() noexcept;

// Resets cached items.toc path after a full live_mods merge refreshes Win32/items.
void note_items_toc_reset() noexcept;

// Queues loading a disabled mod's Win32/items.toc + CAS assets mid-level.
void request_load_mod(std::string mod_folder);

// Queues equipping a live-injected item (by Own_* name) via outfit_overlay.
void request_wear_item(std::string item_name);

// Queues a status report to the log / console.
std::string status();

// Monotonically increases whenever a live cosmetic pack finishes mounting into the catalog.
std::uint64_t catalog_revision() noexcept;

// Builds a background index of enabled Thunderstore cosmetic packs -> item asset names.
void warm_item_packages() noexcept;
bool item_index_is_ready() noexcept;

// Queues live-loading a cached single-item .rcos file (from P2P transfer).
void request_load_cached_item(std::string item_lower, std::filesystem::path file_path);

// Total bytes written to transient streamed CAS/TOC/SB files this session.
std::uint64_t transient_bytes() noexcept;

// Visibility policy for streamed cosmetics when dressing remote skaters.
void update_streamed_cosmetics_policy(bool enabled, bool friends_only,
                                      std::vector<std::uint64_t> friend_ids,
                                      std::vector<std::uint64_t> ignored_ids);
bool streamed_cosmetics_allowed_for(std::uint64_t player) noexcept;
std::uint64_t streamed_cosmetics_policy_revision() noexcept;

// Checks whether an item (leaf or full name, case-insensitive) is in cosmetics_manager's catalog.
bool is_catalog_item_installed(std::string_view item_name);

// True when an item was mounted from a P2P stream (hidden from local wardrobe/inventory).
bool is_streamed_item(std::string_view item_name) noexcept;

// Deterministically extracts a single item from an enabled mod into a packed .rcos blob.
bool extract_item_blob(const std::string& item_name,
                       std::vector<std::byte>& out_blob,
                       std::string& error,
                       std::string* out_mod_folder = nullptr);

// Strictly validates an incoming decoded TOC + CAS payload.
bool validate_decoded_item(std::span<const std::byte> toc_bytes,
                           std::span<const std::byte> cas_bytes,
                           std::string& error);

// Loaded BundleRefTable asset pointers from live-injected bundles, queried by
// preset_lookup_guard when the stock table returns null.
std::vector<void*> fallback_bundle_ref_tables();
} // namespace dingosdk::live_cosmetics
