#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dingosdk {
// Fills empty Tier Manager display strings after the native list is rebuilt.
// Safe when localization is missing in offline development; no-op with intact assets.
bool initialize_graphics_labels(std::uintptr_t base, bool authored_offline = false);
void request_tier_rebuild(bool urgent = false) noexcept;
void consume_pending_tier_rebuild() noexcept;
bool apply_tier_user_setting(std::string_view key, std::string_view value) noexcept;
std::string read_tier_user_setting(std::string_view key) noexcept;
// Live singleplayer TierManager::set_user_setting edits observed from the game itself
// (excluding SDK splitscreen overrides), used to preserve same-session changes before disk flush.
std::vector<std::pair<std::string, std::string>> recorded_singleplayer_tier_settings() noexcept;
}
