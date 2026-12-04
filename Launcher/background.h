#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <string_view>
#include <vector>

namespace dingosdk::launcher_gui::detail {
enum class BackgroundMode { legacy, shuffle, original, custom };

struct BackgroundOption {
    BackgroundMode mode;
    const char* key;
    const char* label;
    const wchar_t* resource;
};

inline constexpr std::array background_options{
    BackgroundOption{BackgroundMode::shuffle, "shuffle", "Random on startup", nullptr},
    BackgroundOption{BackgroundMode::original, "original", "Original", L"LAUNCHER_BACKGROUND"},
    BackgroundOption{BackgroundMode::custom, "custom", "Custom image", nullptr},
};

struct BackgroundImages {
    std::vector<std::filesystem::path> saved;
    std::filesystem::path selected;

    bool add(const std::filesystem::path& path) {
        auto normalized = path.lexically_normal();
        if (normalized.empty() || find(normalized) != saved.end()) return false;
        saved.push_back(std::move(normalized));
        return true;
    }

    void restore_selection(const std::filesystem::path& path) {
        const auto normalized = path.lexically_normal();
        if (const auto existing = find(normalized); existing != saved.end()) {
            selected = *existing;
        } else {
            if (!normalized.empty()) saved.push_back(normalized);
            selected = normalized;
        }
    }

    bool remove(const std::filesystem::path& path) {
        const auto existing = find(path.lexically_normal());
        if (existing == saved.end()) return false;
        const bool was_selected = selected == *existing;
        if (was_selected) selected.clear();
        saved.erase(existing);
        return was_selected;
    }

private:
    std::vector<std::filesystem::path>::iterator find(const std::filesystem::path& path) {
        return std::ranges::find_if(saved, [&](const auto& item) {
            return CompareStringOrdinal(item.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
    }
};

constexpr const BackgroundOption& background_option(BackgroundMode mode) {
    for (const auto& candidate : background_options)
        if (candidate.mode == mode) return candidate;
    return background_options.front();
}

constexpr BackgroundMode parse_background(std::string_view key) {
    if (key.empty()) return BackgroundMode::legacy;
    for (const auto& candidate : background_options)
        if (candidate.key == key) return candidate.mode;
    return BackgroundMode::shuffle;
}
}
