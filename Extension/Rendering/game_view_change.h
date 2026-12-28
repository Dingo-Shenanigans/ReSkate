#pragma once
#include "Engine/Game/UI/game_view.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

// Each step proposes a change on a copy of the last successful state. ViewAdjustment
// below commits it only after writing the view, and observes the game's own setters
// during the native build even when they leave the same value in memory.
namespace dingosdk::zoomed_view {
struct Zoomed {
    std::uintptr_t view{};
    float own{}, written{};
};
// This frame's: `view` the player's own (0 none), `fov` its field of view now (radians), `zoom` the plugins' (1 none). The
// field of view to set, or none to leave it as it is.
inline std::optional<float> step(Zoomed& z, std::uintptr_t view, float fov, float zoom) noexcept {
    if (zoom == 1.0f && !z.view) return std::nullopt;
    if (!view || !(fov >= view_fov_min_rad && fov <= view_fov_max_rad)) return std::nullopt;
    if (view != z.view) z = {view, fov, fov};
    else if (fov != z.written) z.own = fov;
    const float want = zoom == 1.0f ? z.own : std::clamp(z.own * zoom, view_fov_min_rad, view_fov_max_rad);
    if (zoom == 1.0f) z = {};
    else z.written = want;
    if (want == fov) return std::nullopt;
    return want;
}
// The zoom put on the view after a step: the field of view written over the game's own (so at the renderer's limits too);
// 1 while none is (no zoom, no view, or nothing changed: a zoom asked for at a limit the view is already at).
inline float drawn(const Zoomed& z) noexcept { return z.view && z.own > 0 ? z.written / z.own : 1.0f; }
} // namespace dingosdk::zoomed_view

namespace dingosdk::shifted_view {
// The view's camera as the game lays it out (Engine/Game/Build/20260929/world_views.h): its matrix with the position
// measured from an origin, the same with the position in the world (rows right, up, back, position), and the origin.
using Camera = std::array<float, 36>;
// The numbers the game keeps: three a row of its nine (the fourth is nothing it keeps, and often no number at all, as
// add_views found, 2026-12-14). Only these are checked, and only these tell one camera from another.
inline bool kept(std::size_t i) noexcept { return i % 4 != 3; }
inline bool sound(const Camera& c) noexcept {
    for (std::size_t i = 0; i < c.size(); ++i)
        if (kept(i) && !std::isfinite(c[i])) return false;
    return true;
}
inline bool same(const Camera& a, const Camera& b) noexcept {
    for (std::size_t i = 0; i < a.size(); ++i)
        if (kept(i) && a[i] != b[i]) return false;
    return true;
}
struct Shifted {
    std::uintptr_t view{};
    Camera own{}, written{};
    std::array<float, 3> offset{};
};
// The camera moved by `offset` (metres along its own right, up and back).
inline Camera moved(Camera camera, const std::array<float, 3>& offset) noexcept {
    for (int axis = 0; axis < 3; ++axis) {
        const float d = camera[16 + 0 + axis] * offset[0] + camera[16 + 4 + axis] * offset[1] + camera[16 + 8 + axis] * offset[2];
        camera[12 + axis] += d;      // (measured from the origin)
        camera[16 + 12 + axis] += d; // (in the world)
    }
    return camera;
}
// This frame's: `view` the player's own (0 none), `now` its camera now, `offset` the plugins' (all 0: none). The camera to
// set, or none to leave it as it is.
inline std::optional<Camera> step(Shifted& z, std::uintptr_t view, const Camera& now, const std::array<float, 3>& offset) noexcept {
    const bool none = offset[0] == 0.0f && offset[1] == 0.0f && offset[2] == 0.0f;
    if (none && !z.view) return std::nullopt;
    if (!view || !sound(now)) return std::nullopt;
    if (view != z.view) z = {view, now, now};
    else if (!same(now, z.written)) z.own = now;
    const Camera want = none ? z.own : moved(z.own, offset);
    if (none) z = {};
    else {
        z.written = want;
        z.offset = offset;
    }
    if (same(want, now)) return std::nullopt;
    return want;
}
} // namespace dingosdk::shifted_view

namespace dingosdk::world_views {
struct ViewAdjustment {
    using Camera = shifted_view::Camera;
    zoomed_view::Zoomed zoom;
    shifted_view::Shifted main, copy;

    std::uintptr_t description() const noexcept {
        return zoom.view ? zoom.view : main.view ? main.view : copy.view;
    }

    // Calls from the game's builder are new input even when the setter itself sees no
    // difference. The description copy can come from another camera field. Only treat
    // an unchanged copy as fresh too when the game supplied that same pose.
    void native_fov() noexcept { zoom = {}; }
    void native_camera(const Camera* input) noexcept {
        main = {};
        if (input && copy.view && shifted_view::same(*input, copy.written)) copy = {};
    }

    template <class Write>
    void apply_zoom(std::uintptr_t view, float fov, float scale, Write write) {
        if (!view || !(fov >= view_fov_min_rad && fov <= view_fov_max_rad)) return;
        if (zoom.view && fov != zoom.written) zoom = {};
        auto next = zoom;
        const auto set = zoomed_view::step(next, view, fov, scale);
        if (!set || write(*set)) zoom = next;
    }

    template <class WriteMain, class WriteCopy>
    void apply_shift(std::uintptr_t view, const Camera* camera, const Camera* other, const std::array<float, 3>& offset,
                     WriteMain write_main, WriteCopy write_copy) {
        if (!view) return;
        const bool have_main = camera && shifted_view::sound(*camera);
        const bool have_copy = other && shifted_view::sound(*other);
        if (have_main && main.view && !shifted_view::same(*camera, main.written)) main = {};
        if (have_copy && copy.view && !shifted_view::same(*other, copy.written)) copy = {};
        if (!have_main || !have_copy) return;

        auto next_main = main, next_copy = copy;
        const auto first = shifted_view::step(next_main, view, *camera, offset);
        const auto second = shifted_view::step(next_copy, view, *other, offset);
        if ((first && !shifted_view::sound(*first)) || (second && !shifted_view::sound(*second))) return;
        if (first && !write_main(*first)) return;
        if (second && !write_copy(*second)) {
            // If even rollback failed, remember exactly which side moved. Projection
            // follows the main camera and the next build can retry the other side.
            if (first && !write_main(*camera)) main = next_main;
            return;
        }
        main = next_main;
        copy = next_copy;
    }

    ViewChange drawn() const noexcept { return {zoomed_view::drawn(zoom), main.offset}; }
};

// The game can omit the player's view or rotate through several descriptions. A saved
// address is only a key. All reads and writes use the player description verified in
// this build's list. Never evict an outstanding restore to make room for another one.
template <std::size_t N>
struct ViewAdjustments {
    std::array<ViewAdjustment, N> entries{};
    ViewAdjustment* find(std::uintptr_t view) noexcept {
        for (auto& entry : entries)
            if (entry.description() == view) return &entry;
        return nullptr;
    }
    ViewAdjustment* for_build(std::uintptr_t view, ViewChange requested) noexcept {
        if (!view) return nullptr;
        if (auto* entry = find(view)) return entry;
        return requested == ViewChange{} ? nullptr : find(0);
    }
};
} // namespace dingosdk::world_views
