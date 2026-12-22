#pragma once
#include "Engine/Game/UI/game_view.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

// The camera a world shader's picture is found with (world_shader.cpp, picture_camera): the one the renderer drew it with,
// where the x-ray follows the main view (a shader that asks for the body), and otherwise a guess from the client's cameras
// of the frames before. The view is the one of the depth's own render frame (by number, Extension/Skater/view_frames.h),
// kept with the depth copy (DepthView), so the shader finds the world with the view that depth was drawn with. Read
// again at the draw, it could be a newer frame's than the depth copy the shader reads; judged by how recently it was
// seen, at 60 frames a second one two frames old still passed for a fresh depth's; either way trails drifted or faded as
// the camera panned (the review, 2026-12-04). Kept apart from the D3D12 code so it can be tested without the game
// (Test/picture_camera_tests.cpp).
namespace dingosdk::world_shader::detail {
// A camera as the shader takes it: right, up, back and the eye, three floats each.
using CameraRows = std::array<float, 12>;

// A main view the renderer set up, as the x-ray kept it for its frame.
struct RenderedView {
    std::array<float, 16> camera{}; // world matrix: right, up, back, position rows
    float vertical_fov{};           // degrees
    float near_plane{}, far_plane{}; // metres; 0 when not known
    std::array<float, 2> jitter{};  // the scene's shift that frame: what the picture shows at uv the scene drew at uv + jitter
};

struct PictureCamera {
    CameraRows camera{};
    float focal{}; // pixels, for a picture `height` tall
};

// The picture's camera and its focal length both from the renderer's view, if it is sound; empty otherwise (the caller
// then guesses, with the client's own focal length). Both from the one view: the position from the renderer's and the
// zoom from the client's disagreed for a few frames while the game changed its field of view.
inline std::optional<PictureCamera> rendered_picture_camera(const RenderedView& view, float height) {
    const float focal = view_focal_length(view.vertical_fov, height);
    if (!focal) return std::nullopt;
    const auto& m = view.camera;
    PictureCamera out;
    out.camera = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]};
    for (const float v : out.camera)
        if (!std::isfinite(v)) return std::nullopt;
    out.focal = focal;
    return out;
}

// The renderer's view a depth copy was drawn with, kept with the copy: its camera and focal length for the picture, and
// its planes and field of view for reskate_view. Not known (no view kept for the depth's frame: none seen, one not sound
// or not this client's camera, or the skater off screen and only an older frame's view left), the picture is found with
// the guess and reskate_view says it is not known, instead of giving another frame's planes as this picture's.
struct DepthView {
    bool camera_known{};
    PictureCamera picture{};
    std::array<float, 4> planes{}; // reskate_view: near, far, vertical field of view (radians), 1; all 0 when not known
    std::array<float, 4> jitter{}; // reskate_jitter: the scene's shift (x, y), 0, 1; all 0 when not known
};
// As the depth is copied: the view kept for that depth's own frame (none: empty).
inline DepthView view_for_depth(const std::optional<RenderedView>& view, float height) {
    DepthView out;
    if (!view) return out;
    const auto picture = rendered_picture_camera(*view, height);
    if (!picture) return out;
    out.camera_known = true;
    out.picture = *picture;
    if (std::isfinite(view->jitter[0]) && std::isfinite(view->jitter[1])) out.jitter = {view->jitter[0], view->jitter[1], 0.0f, 1.0f};
    if (view->near_plane > 0.0f && std::isfinite(view->near_plane) && view->far_plane > view->near_plane && std::isfinite(view->far_plane))
        out.planes = {view->near_plane, view->far_plane, view->vertical_fov * 3.14159265f / 180.0f, 1.0f};
    return out;
}
// At either draw (on our list, or inside the game's): the depth copy's own view, else the guess.
inline PictureCamera camera_for_picture(const DepthView& depth, const PictureCamera& guessed) {
    return depth.camera_known ? depth.picture : guessed;
}
} // namespace dingosdk::world_shader::detail
