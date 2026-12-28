#pragma once
#include "xray_skeleton.h"
#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

// The local skater's x-ray, for plugins (reskate.skater.xray, the draw handler's d:skeleton): skate.'s
// own skeleton mesh (xray_skeleton.h) posed by the renderer's skinning matrices as it drew the skater
// (xray_render.h), seen by the camera of that same picture. The overlay draws it, each body in the
// colour a plugin gives it (Extension/UI/Overlay/xray_overlay.cpp).
//
// The renderer's two hooks go in once any plugin keeps the x-ray ready, hides the skater or has views of
// the world (watch_views), and stay for the session; the picture is read only while one draws it.
namespace dingosdk::xray {
// Requires the validated build: prepares the renderer's hooks, which patches nothing.
bool start(std::uintptr_t image_base) noexcept;
bool available() noexcept;
// Client thread: a plugin wants the x-ray ready (true) or no longer (false). The mesh is read in the
// background the first time.
void prepare(std::string_view owner, bool on);
// Client thread: the renderer's hooks in, for the cameras its views are drawn with (world_views::added_camera). Tried once.
void watch_views() noexcept;
// Client thread, every tick: the hooks on while any plugin keeps it ready; the picture read while it
// was drawn lately.
void tick() noexcept;

// The skeleton as the renderer last drew the skater, in world space, with that picture's camera.
struct Pose {
    std::array<float, 16> camera{}; // world matrix: right, up, back, position rows
    float vertical_fov{};           // degrees
    float near_plane{}, far_plane{}; // the view's (metres; 0 when not known)
    std::vector<game::Vec3> positions, normals; // one per vertex
    std::vector<game::LinearTransform> skin;    // each render bone's skinning matrix, rest pose into the world
    std::shared_ptr<const SkeletonMesh> mesh;   // its triangles, and each vertex's body
};
// Render thread, as a plugin draws it: false while there is no picture of the skater.
bool latest(Pose& pose);
// Render thread: the latest bone skinning matrices and static skeleton mesh for GPU skinning.
bool latest_skin(std::vector<game::LinearTransform>& skin, std::shared_ptr<const SkeletonMesh>& mesh);
// The renderer's main views by frame number, with or without the skater in the picture.
struct View {
    std::array<float, 16> camera{}; // world matrix: right, up, back, position rows
    float vertical_fov{};           // degrees
    float near_plane{}, far_plane{}; // metres; 0 when not known
    std::array<float, 2> jitter{};  // the scene's shift that frame (xray_render.h's MainView)
};
// Any thread: the frame number of the main view the renderer set up last (0: none yet). Taken as a list records the
// barrier that finishes the world's depth, it names that depth's frame.
std::uint64_t view_frame() noexcept;
// That frame's view, if it was sound and this client's camera, and is still kept. False otherwise.
bool view_of_frame(std::uint64_t frame, View& view);
// Client thread: the local skater not drawn on this screen while any plugin asks (reskate.skater.hide),
// through the same renderer hook. False when the renderer's hooks are unavailable.
bool hide(std::string_view owner, bool on);
}
