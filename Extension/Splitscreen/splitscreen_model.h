#pragma once
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dingosdk::splitscreen {

[[nodiscard]] constexpr bool guest_blocks_cursor_mutation(bool is_guest) noexcept {
    return is_guest;
}

[[nodiscard]] constexpr bool pointer_moved_in_viewport(
    float mouse_x, float mouse_y, float display_w, float display_h, float delta_x, float delta_y) noexcept {
    if (delta_x == 0.0f && delta_y == 0.0f) return false;
    return display_w > 0.0f && display_h > 0.0f &&
           mouse_x >= 0.0f && mouse_y >= 0.0f &&
           mouse_x < display_w && mouse_y < display_h;
}

// Guest pause-menu tab lockdown for build 20260929: drops Hub, Store, Social,
// SkatePass, and ReSkate's host-only tabs while preserving Map and Player
// Customization. Fails closed when a tab label cannot be read (empty string).
inline bool is_tab_allowed_for_guest(std::string_view tab_name, bool is_plugin_tab = false) noexcept {
    if (is_plugin_tab) return true;
    if (tab_name.empty()) return false;
    std::string lower(tab_name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("store") != std::string_view::npos ||
        lower.find("shop") != std::string_view::npos ||
        lower.find("social") != std::string_view::npos ||
        lower.find("hub") != std::string_view::npos ||
        lower.find("multiplayer") != std::string_view::npos ||
        lower.find("splitscreen") != std::string_view::npos ||
        lower.find("mod options") != std::string_view::npos ||
        lower.find("mod manager") != std::string_view::npos ||
        lower.find("skatepass") != std::string_view::npos ||
        lower.find("skate.pass") != std::string_view::npos) {
        return false;
    }
    return true;
}

inline bool is_settings_row_allowed_for_guest(std::string_view row_name) noexcept {
    std::string lower(row_name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("skatepedia") != std::string_view::npos) return true;
    if (lower.find("drop out") != std::string_view::npos ||
        lower.find("drop_out") != std::string_view::npos ||
        lower.find("dropout") != std::string_view::npos ||
        lower.find("log out") != std::string_view::npos ||
        lower.find("log_out") != std::string_view::npos ||
        lower.find("logout") != std::string_view::npos ||
        lower.find("quit") != std::string_view::npos) {
        return true;
    }
    return false;
}

inline bool is_side_menu_keyword(std::string_view str) noexcept {
    if (str.empty() || str.size() > 128) return false;
    if (str.find('/') != std::string_view::npos || str.find('\\') != std::string_view::npos) return false;
    std::string lower(str);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // Keep ID_SETTINGS* / ID_MENU_SETTINGS* keys so non-English locales still identify side-menu items.
    if (lower.starts_with("id_icon_") || lower.starts_with("id_prompt_")) {
        return false;
    }
    return lower.find("skatepedia") != std::string_view::npos ||
           lower.find("quit") != std::string_view::npos ||
           lower.find("drop out") != std::string_view::npos ||
           lower.find("drop_out") != std::string_view::npos ||
           lower.find("dropout") != std::string_view::npos ||
           lower.find("log out") != std::string_view::npos ||
           lower.find("log_out") != std::string_view::npos ||
           lower.find("logout") != std::string_view::npos ||
           lower.find("settings") != std::string_view::npos ||
           lower.find("experimental") != std::string_view::npos ||
           lower.find("report") != std::string_view::npos ||
           lower.find("feedback") != std::string_view::npos ||
           lower.find("credits") != std::string_view::npos ||
           lower.find("account") != std::string_view::npos ||
           lower.find("legal") != std::string_view::npos ||
           lower.find("accessibility") != std::string_view::npos ||
           lower.find("support") != std::string_view::npos;
}

inline bool is_side_menu_list(const std::vector<std::vector<std::string>>& elem_strings) noexcept {
    unsigned matching_items = 0;
    bool has_anchor_item = false;
    for (const auto& strings : elem_strings) {
        bool item_matched = false;
        for (const auto& s : strings) {
            if (is_settings_row_allowed_for_guest(s)) {
                has_anchor_item = true;
            }
            if (is_side_menu_keyword(s)) {
                item_matched = true;
            }
        }
        if (item_matched) ++matching_items;
    }
    return has_anchor_item && matching_items >= 2;
}

// In build 20260929, the unmodified 5-tab pause menu is
// [Map, ID_MENU_HUB, <icon-only customization>, ID_MENU_STORE, ID_MENU_SOCIAL].
// Identify the single icon-only customization tab only when all three stock
// anchors (Hub, Store, Social) and exactly one empty-label tab are present.
inline std::optional<unsigned> find_stock_customization_tab_index(
    const std::vector<std::string>& labels,
    const std::vector<std::string>& infos) noexcept {
    if (labels.size() != 5 || infos.size() != 5) return std::nullopt;
    bool has_hub = false, has_store = false, has_social = false;
    unsigned empty_count = 0;
    unsigned empty_idx = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (labels[i] == "ID_MENU_HUB") has_hub = true;
        else if (labels[i] == "ID_MENU_STORE") has_store = true;
        else if (labels[i] == "ID_MENU_SOCIAL") has_social = true;
        else if (labels[i].empty() && infos[i].empty()) {
            ++empty_count;
            empty_idx = i;
        }
    }
    if (has_hub && has_store && has_social && empty_count == 1) {
        return empty_idx;
    }
    return std::nullopt;
}

// Allowlist semantics inside a confirmed side-menu list: keep only rows that match an allowed entry.
inline bool is_guest_side_menu_row_blocked(const std::vector<std::string>& strings) noexcept {
    for (const auto& s : strings) {
        if (is_settings_row_allowed_for_guest(s)) {
            return false;
        }
    }
    return true;
}

} // namespace dingosdk::splitscreen
