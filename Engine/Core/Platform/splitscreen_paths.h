#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <Windows.h>
#endif

// Shared path and command-line slot helpers for splitscreen guest instances.
// Guests share the Host's user_data::root() for common caches (shaders, catalog, variants)
// while keeping their per-instance game saves, offline profile DB, and plugin storage
// under <user_data_root>\Splitscreen\GuestProfile_<slot>.
namespace dingosdk::splitscreen_paths {

inline constexpr int min_guest_slot = 1;
inline constexpr int max_guest_slot = 3;

inline int clamp_guest_slot(int slot) noexcept {
    if (slot < min_guest_slot) return min_guest_slot;
    if (slot > max_guest_slot) return max_guest_slot;
    return slot;
}

inline std::optional<int> parse_guest_slot(std::wstring_view cmdline) noexcept {
    if (cmdline.find(L"-splitscreen-guest") == std::wstring_view::npos) {
        return std::nullopt;
    }
    const auto slot_pos = cmdline.find(L"-slot ");
    if (slot_pos == std::wstring_view::npos) {
        return min_guest_slot;
    }
    std::size_t idx = slot_pos + 6;
    while (idx < cmdline.size() && cmdline[idx] == L' ') {
        ++idx;
    }
    if (idx >= cmdline.size() || cmdline[idx] < L'0' || cmdline[idx] > L'9') {
        return min_guest_slot;
    }
    int parsed = 0;
    while (idx < cmdline.size() && cmdline[idx] >= L'0' && cmdline[idx] <= L'9') {
        if (parsed <= max_guest_slot) {
            parsed = parsed * 10 + static_cast<int>(cmdline[idx] - L'0');
        }
        ++idx;
    }
    return clamp_guest_slot(parsed);
}

inline std::filesystem::path guest_profile_root(const std::filesystem::path& base, int slot) {
    return base / L"Splitscreen" / (L"GuestProfile_" + std::to_wstring(clamp_guest_slot(slot)));
}

inline std::filesystem::path guest_game_root(const std::filesystem::path& base, int slot) {
    return guest_profile_root(base, slot) / L"Game";
}

#if defined(_WIN32)
inline bool is_guest_process() noexcept {
    wchar_t guest_val[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_GUEST", guest_val, 16) > 0 && guest_val[0] == L'1') {
        return true;
    }
    const wchar_t* cmd = GetCommandLineW();
    return cmd && parse_guest_slot(cmd).has_value();
}

inline std::optional<int> current_guest_slot() noexcept {
    const wchar_t* cmd = GetCommandLineW();
    if (cmd) {
        if (const auto slot = parse_guest_slot(cmd)) {
            return slot;
        }
    }
    wchar_t guest_val[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_GUEST", guest_val, 16) > 0 && guest_val[0] == L'1') {
        return min_guest_slot;
    }
    return std::nullopt;
}
#endif

} // namespace dingosdk::splitscreen_paths
