#pragma once
#include "Engine/Game/UI/game_view.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

// The plugins' changes to the player's own view: its zoom (reskate.camera.zoom) and its shift (reskate.camera.shift).
// Extension/Rendering/world_views.cpp puts them on the view as the game builds its list each frame. The game sets the
// view's field of view and camera from its camera as it builds the list, and its setters leave a value they already have
// alone: so a value found that is not the one written here last is the game's own, and the one written here is never
// changed again. The game's own is given back as the change ends.
namespace dingosdk::zoomed_view {
struct Zoomed {
    std::uintptr_t view{};
    float own{}, written{};
};
// This frame's: `view` the player's own (0 none), `fov` its field of view now (radians), `zoom` the plugins' (1 none). The
// field of view to set, or none to leave it as it is.
inline std::optional<float> step(Zoomed& z, std::uintptr_t view, float fov, float zoom) noexcept {
    if (zoom == 1.0f && !z.view) return std::nullopt;
    if (!view || !(fov >= view_fov_min_rad && fov <= view_fov_max_rad)) {
        z = {};
        return std::nullopt;
    }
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
    if (!view || !sound(now)) {
        z = {};
        return std::nullopt;
    }
    if (view != z.view) z = {view, now, now};
    else if (!same(now, z.written)) z.own = now;
    const Camera want = none ? z.own : moved(z.own, offset);
    if (none) z = {};
    else z.written = want;
    if (same(want, now)) return std::nullopt;
    return want;
}
} // namespace dingosdk::shifted_view
