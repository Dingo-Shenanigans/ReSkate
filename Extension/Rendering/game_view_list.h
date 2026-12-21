#pragma once
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/world_views.h"
#include <cstdint>

namespace dingosdk::world_views {
// The game's list of views, as its builder fills it.
struct ViewList {
    std::uintptr_t descriptions;
    std::uintptr_t* pointers;
    std::uint32_t count;
};

struct PlayerView {
    std::uintptr_t description{};
    std::uint16_t id{};
    const char* why{}; // only on failure
};

// The renderer uses the id for history. Prefer the documented player id, but a
// single view drawn directly to the game screen is unambiguous even with another
// id. Check the entire list before relying on uniqueness, including on restore.
template <class Read>
PlayerView game_view_in(const ViewList& list, Read read) noexcept {
    namespace build = addr::world_views;
    if (!list.descriptions || !list.pointers) return {0, 0, "the view list is missing its descriptions or pointers"};
    if (!list.count || list.count > build::most_views) return {0, 0, "the view count is out of range"};
    PlayerView selected{};
    unsigned candidates{};
    bool on_screen{};
    for (std::uint32_t i = 0; i < list.count; ++i) {
        const auto d = list.descriptions + i * build::description_size;
        std::uintptr_t pointer{}, target{};
        std::int32_t screen{};
        std::uint16_t id{};
        if (!read(reinterpret_cast<std::uintptr_t>(list.pointers + i), pointer)) return {0, 0, "a view pointer is unreadable"};
        if (pointer != d + build::description_pointer_offset) return {0, 0, "a view pointer does not match its description"};
        if (!read(d + build::description_screen_offset, screen)) return {0, 0, "a view's screen is unreadable"};
        if (screen != 0) continue;
        on_screen = true;
        if (!read(d + build::description_target_offset, target)) return {0, 0, "a view's target is unreadable"};
        if (target) continue;
        if (!read(d + build::description_id_offset, id)) return {0, 0, "a screen view's id is unreadable"};
        if (id == 0 && candidates && selected.id == 0) return {0, 0, "multiple screen views have the player id"};
        if (!candidates || id == 0) selected = {d, id};
        ++candidates;
    }
    if (!candidates) return {0, 0, on_screen ? "all game screen views target textures" : "no view uses the game screen"};
    if (candidates > 1 && selected.id != 0) return {0, 0, "multiple screen views and none has the player id"};
    return selected;
}
} // namespace dingosdk::world_views
