#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>

// The plugins' zoom on the player's own view (reskate.camera.zoom; Extension/Rendering/world_views.cpp puts it on the view
// as the game builds its list each frame). The game sets the view's field of view from its camera as it builds the list,
// and its setter leaves a value it already has alone: so a value found that is not the one written here last is the
// game's own, and the one written here is never zoomed again. The game's own is given back as the zoom ends.
namespace dingosdk::zoomed_view {
struct Zoomed {
    std::uintptr_t view{};
    float own{}, written{};
};
// This frame's: `view` the player's own (0 none), `fov` its field of view now (radians), `zoom` the plugins' (1 none). The
// field of view to set, or none to leave it as it is.
inline std::optional<float> step(Zoomed& z, std::uintptr_t view, float fov, float zoom) noexcept {
    if (zoom == 1.0f && !z.view) return std::nullopt;
    if (!view || !(fov > 0.01f && fov < 3.1f)) {
        z = {};
        return std::nullopt;
    }
    if (view != z.view) z = {view, fov, fov};
    else if (fov != z.written) z.own = fov;
    const float want = zoom == 1.0f ? z.own : std::clamp(z.own * zoom, 0.01f, 3.1f);
    if (zoom == 1.0f) z = {};
    else z.written = want;
    if (want == fov) return std::nullopt;
    return want;
}
} // namespace dingosdk::zoomed_view
