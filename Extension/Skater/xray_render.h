#pragma once
#include "Engine/Game/Abi/linear_transform.h"
#include <array>
#include <cstdint>
#include <vector>

// The local skater as the renderer draws it (Engine/Game/Build/20260929/skater_render.h): the
// skinning matrices its mesh was drawn with and the camera of the same picture, so the x-ray's
// skeleton (xray.h) lies exactly where the game draws the skater. Two hooks that only observe: the skinned
// draw packets, and the main view's camera.
namespace dingosdk::xray {
// Requires the validated build: verifies the layout and prepares both hooks, which patches nothing.
bool start_render(std::uintptr_t image_base) noexcept;
// Client tick: enable both hooks on first use. Once installed they pass calls straight through
// whenever no local render objects are followed.
bool enable_render_hooks() noexcept;
// Client tick: while `wanted` (a plugin draws the x-ray), which render objects are the local skater's
// (no_bail.h no_bail_skater), riding and walking; otherwise both hooks pass every call straight on.
void follow_render(bool wanted) noexcept;

struct Picture {
    std::vector<game::LinearTransform> skin; // each render bone's skinning matrix: from model space into the world
    std::array<float, 16> camera{};          // the camera's world matrix: right, up, back, position rows
    float vertical_fov{};                    // degrees
    float near_plane{}, far_plane{};         // the view's near and far planes' distances (metres)
};
// Render thread: the latest picture's, while the renderer draws the local skater.
bool latest_picture(Picture& picture) noexcept;
// Render thread: only the latest skinning matrices (reusing caller capacity, zero per-frame allocs).
bool latest_skin(std::vector<game::LinearTransform>& skin) noexcept;
// A main view the renderer set up: its camera, field of view and planes.
struct MainView {
    std::array<float, 16> camera{}; // world matrix: right, up, back, position rows
    float vertical_fov{};           // degrees
    float near_plane{}, far_plane{}; // metres; 0 when not known
    // The scene's shift that frame, on the picture: what the picture shows at a place uv (0 to 1, down the picture) the
    // scene drew at uv + jitter. 0 0 while the renderer shifts it none.
    std::array<float, 2> jitter{};
};
// Any thread: the frame number of the main view the renderer set up last (0: none since the hooks went on). Every
// main view the renderer sets up gets the next number, sound or not, so a frame whose view was not kept has none.
std::uint64_t main_view_frame() noexcept;
// That frame's main view, if it was sound and this client's camera, and is still kept (the last 16).
bool main_view_of(std::uint64_t frame, MainView& view) noexcept;
// Client tick: while true (and followed, follow_render), the local skater's draw packets go out
// not visible, so this screen does not draw it; while hidden there is no picture.
void hide_skater(bool hidden) noexcept;
}
