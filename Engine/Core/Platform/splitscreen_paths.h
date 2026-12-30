#pragma once

#include <climits>
#include <cstdint>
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

inline bool parse_guest_env_flag(std::wstring_view value) noexcept {
    return value == L"1";
}

inline std::optional<int> parse_strict_positive_int(std::wstring_view token) noexcept {
    if (token.empty()) return std::nullopt;
    int value = 0;
    for (const wchar_t ch : token) {
        if (ch < L'0' || ch > L'9') return std::nullopt;
        const int digit = static_cast<int>(ch - L'0');
        if (value > (INT_MAX - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
    }
    return value;
}

// Advances through Windows command-line tokens, stripping double quotes around quoted segments.
inline bool next_cmdline_token(std::wstring_view cmdline, std::size_t& pos, std::wstring& out) {
    out.clear();
    while (pos < cmdline.size() && (cmdline[pos] == L' ' || cmdline[pos] == L'\t')) {
        ++pos;
    }
    if (pos >= cmdline.size()) return false;
    bool in_quotes = false;
    while (pos < cmdline.size()) {
        const wchar_t ch = cmdline[pos];
        if (ch == L'"') {
            in_quotes = !in_quotes;
            ++pos;
            continue;
        }
        if (!in_quotes && (ch == L' ' || ch == L'\t')) {
            break;
        }
        out.push_back(ch);
        ++pos;
    }
    return true;
}

inline std::optional<int> parse_guest_slot(std::wstring_view cmdline) noexcept {
    try {
        std::size_t pos = 0;
        std::wstring token;
        // Skip argv[0] (the executable path) so folders named "-splitscreen-guest" never misclassify hosts.
        if (!next_cmdline_token(cmdline, pos, token)) {
            return std::nullopt;
        }
        bool has_guest_flag = false;
        std::optional<int> parsed_slot;
        while (next_cmdline_token(cmdline, pos, token)) {
            if (token == L"-splitscreen-guest") {
                has_guest_flag = true;
            } else if (token == L"-slot") {
                std::wstring value;
                if (next_cmdline_token(cmdline, pos, value)) {
                    if (const auto n = parse_strict_positive_int(value)) {
                        parsed_slot = *n;
                    }
                }
            }
        }
        if (!has_guest_flag) return std::nullopt;
        return clamp_guest_slot(parsed_slot.value_or(min_guest_slot));
    } catch (...) {
        return std::nullopt;
    }
}

inline std::filesystem::path guest_profile_root(const std::filesystem::path& base, int slot) {
    return base / L"Splitscreen" / (L"GuestProfile_" + std::to_wstring(clamp_guest_slot(slot)));
}

inline std::filesystem::path guest_game_root(const std::filesystem::path& base, int slot) {
    return guest_profile_root(base, slot) / L"Game";
}

#if defined(_WIN32)
inline bool env_is_guest() noexcept {
    wchar_t guest_val[16]{};
    const DWORD len = GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_GUEST", guest_val, 16);
    if (len == 0 || len >= 16) return false;
    return parse_guest_env_flag(std::wstring_view(guest_val, len));
}

inline bool is_guest_process() noexcept {
    if (env_is_guest()) return true;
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
    if (env_is_guest()) {
        wchar_t slot_val[16]{};
        const DWORD len = GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_SLOT", slot_val, 16);
        if (len > 0 && len < 16) {
            if (const auto parsed = parse_strict_positive_int(std::wstring_view(slot_val, len))) {
                return clamp_guest_slot(*parsed);
            }
        }
        return min_guest_slot;
    }
    return std::nullopt;
}
#endif

} // namespace dingosdk::splitscreen_paths
