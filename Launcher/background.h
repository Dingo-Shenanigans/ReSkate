#pragma once

#include <algorithm>
#include <array>
#include <filesystem>
#include <vector>
#include <string_view>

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
        if (normalized.empty() || std::ranges::find(saved, normalized) != saved.end()) return false;
        saved.push_back(std::move(normalized));
        return true;
    }

    void restore_selection(const std::filesystem::path& path) {
        selected = path.lexically_normal();
        add(selected);
    }

    bool remove(const std::filesystem::path& path) {
        const bool was_selected = selected == path;
        if (was_selected) selected.clear();
        std::erase(saved, path);
        return was_selected;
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
