#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

// The camera a world shader's picture is found with (world_shader.cpp, picture_camera): the one the renderer drew it with,
// where the x-ray follows the main view (a shader that asks for the body), and otherwise a guess from the client's cameras
// of the frames before. Kept apart from the D3D12 code so it can be tested without the game
// (Test/picture_camera_tests.cpp).
namespace dingosdk::world_shader::detail {
// A camera as the shader takes it: right, up, back and the eye, three floats each.
using CameraRows = std::array<float, 12>;

// The renderer's main view as the x-ray last saw it.
struct RenderedView {
    std::array<float, 16> camera{}; // world matrix: right, up, back, position rows
    float vertical_fov{};           // degrees
    std::uint64_t age_ms{};         // how long ago it was seen
};

// How old the renderer's view may be and still be this picture's: two and a half frames at the frame time measured, so a
// slow frame rate (below 25 a second, where a fixed 40 ms was under one frame) keeps it every frame instead of going back
// and forth between it and the guess, which would jitter. At least 40 ms; at most 250, so one from before a pause or a
// long hitch is not taken.
inline std::uint64_t rendered_view_limit_ms(double frame_ms) {
    const double limit = std::isfinite(frame_ms) ? frame_ms * 2.5 : 0.0;
    return static_cast<std::uint64_t>(std::clamp(limit, 40.0, 250.0));
}

struct PictureCamera {
    CameraRows camera{};
    float focal{}; // pixels, for a picture `height` tall
};

// The picture's camera and its focal length both from the renderer's view, if it is recent enough and sound; empty
// otherwise (the caller then guesses, with the client's own focal length). Both from the one view: the position from the
// renderer's and the zoom from the client's disagreed for a few frames while the game changed its field of view.
inline std::optional<PictureCamera> rendered_picture_camera(const RenderedView& view, double frame_ms, float height) {
    if (view.age_ms > rendered_view_limit_ms(frame_ms)) return std::nullopt;
    if (!(view.vertical_fov > 1.0f && view.vertical_fov < 175.0f) || !(height > 0.0f)) return std::nullopt;
    const auto& m = view.camera;
    PictureCamera out;
    out.camera = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]};
    for (const float v : out.camera)
        if (!std::isfinite(v)) return std::nullopt;
    out.focal = height / (2.0f * std::tan(view.vertical_fov * 3.14159265f / 360.0f));
    return out;
}
} // namespace dingosdk::world_shader::detail
