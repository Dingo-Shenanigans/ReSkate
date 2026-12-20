#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dingosdk {
// Fills empty Tier Manager display strings after the native list is rebuilt.
// Requires the exact-build authored-offline route; never changes option values on its own.
bool initialize_graphics_labels(std::uintptr_t base, bool authored_offline);

// Pure validators for live TierManager user-setting edits.
bool is_valid_tier_setting_key(std::string_view key) noexcept;
bool is_valid_tier_setting_value(std::string_view value) noexcept;

// Queues a deferred TierManager pipeline update on the client tick thread.
void request_tier_rebuild(bool urgent = false) noexcept;
// Executes any due pending rebuild; returns true if a rebuild actually ran.
bool consume_pending_tier_rebuild() noexcept;
// Applies, reads, or erases a single validated TierManager user setting in-place.
// `mark_dirty` defaults to false so plugin-driven edits are not persisted to DATA.
bool apply_tier_user_setting(std::string_view key, std::string_view value, bool mark_dirty = false) noexcept;
bool erase_tier_user_setting(std::string_view key) noexcept;
std::string read_tier_user_setting(std::string_view key) noexcept;
// Discovered non-Custom global graphics presets from the live TierManager cache.
std::vector<std::string> discovered_graphics_presets();
// Optional display-title override for the Graphics category (empty clears override).
void set_graphics_category_title_override(std::string_view title);
// Live user TierManager::set_user_setting edits observed from the game itself
// (excluding SDK-initiated calls).
std::vector<std::pair<std::string, std::string>> recorded_user_tier_settings() noexcept;
// Queries whether Windows HDR is currently active on the physical monitor at `monitor_index`
// (matching EnumDisplayMonitors ordering) via DXGI IDXGIOutput6::GetDesc1().
bool is_monitor_windows_hdr_enabled(std::size_t monitor_index) noexcept;
}
