#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <numbers>
#include <optional>

namespace dingosdk {
// The active camera as the client last updated it: its world matrix (rows: right, up,
// back, position) and vertical field of view in degrees. Written on the client thread,
// read by the overlay to place things over the world. `camera` is the camera object itself:
// the game moves its own camera after the client update, so the overlay reads the matrix
// from it again when it draws (a freecam or noclip camera is already final here).
struct GameView {
    std::array<float, 16> world{};
    float vertical_fov{};
    std::uintptr_t camera{};
};
namespace game_view_detail {
inline std::mutex mutex;
inline GameView latest;
inline std::chrono::steady_clock::time_point at;
inline std::atomic<float> zoom{1.0f};
// (Each its own atomic, as the zoom: read as each frame's views are built, with no lock shared with publish_game_view. A
// frame may take one axis from a tick before the others; the shift is set once a tick and eased by its plugin.)
inline std::array<std::atomic<float>, 3> shift{};
// What was put on the game's view as it was last built (change_game_view): its field of view's scale and its shift.
inline std::atomic<float> drawn_zoom{1.0f};
inline std::array<std::atomic<float>, 3> drawn_shift{};
} // namespace game_view_detail
inline void publish_game_view(const GameView &view) noexcept {
    std::lock_guard lock(game_view_detail::mutex);
    game_view_detail::latest = view;
    game_view_detail::at = std::chrono::steady_clock::now();
}
// The plugins' zoom (reskate.camera.zoom): the view the game draws has its field of view times this (1: none). Set on
// the client thread each tick; the game's view takes it as the frame's views are built (Extension/Rendering/world_views.h).
// What places things over the picture by the camera takes what was put on it (drawn_view_zoom, drawn_view_shift below),
// not what was asked: none while the game's view could not be found or changed.
inline void set_view_zoom(float zoom) noexcept { game_view_detail::zoom.store(zoom, std::memory_order_relaxed); }
inline float view_zoom() noexcept { return game_view_detail::zoom.load(std::memory_order_relaxed); }
// The renderer takes radians. Keep the same limits when projecting the drawn view in degrees.
inline constexpr float view_fov_min_rad = 0.01f, view_fov_max_rad = 3.1f;
inline constexpr float view_fov_min_deg = view_fov_min_rad * (180.0f / std::numbers::pi_v<float>);
inline constexpr float view_fov_max_deg = view_fov_max_rad * (180.0f / std::numbers::pi_v<float>);
inline bool valid_view_fov(float degrees) noexcept {
    return degrees >= view_fov_min_deg && degrees <= view_fov_max_deg;
}
// What was put on the game's view as it was last built (change_game_view, as each frame's views are built): the field of
// view's scale drawn (its new over its own, so at the limits too) and the shift drawn; 1 and none when nothing was.
inline void set_drawn_view_change(float zoom, const std::array<float, 3>& shift) noexcept {
    game_view_detail::drawn_zoom.store(zoom, std::memory_order_relaxed);
    for (std::size_t i = 0; i < 3; ++i) game_view_detail::drawn_shift[i].store(shift[i], std::memory_order_relaxed);
}
inline float drawn_view_zoom() noexcept { return game_view_detail::drawn_zoom.load(std::memory_order_relaxed); }
inline std::array<float, 3> drawn_view_shift() noexcept {
    std::array<float, 3> shift{};
    for (std::size_t i = 0; i < 3; ++i) shift[i] = game_view_detail::drawn_shift[i].load(std::memory_order_relaxed);
    return shift;
}
inline float zoomed_view_fov(float degrees) noexcept {
    return std::clamp(degrees * drawn_view_zoom(), view_fov_min_deg, view_fov_max_deg);
}
// And the plugins' shift (reskate.camera.shift): the view the game draws moved along its camera's own right, up and back by
// this (metres; all 0: none). The same threads as the zoom.
inline void set_view_shift(const std::array<float, 3>& shift) noexcept {
    for (std::size_t i = 0; i < 3; ++i) game_view_detail::shift[i].store(shift[i], std::memory_order_relaxed);
}
inline std::array<float, 3> view_shift() noexcept {
    std::array<float, 3> shift{};
    for (std::size_t i = 0; i < 3; ++i) shift[i] = game_view_detail::shift[i].load(std::memory_order_relaxed);
    return shift;
}
// A camera's world matrix (rows right, up, back, position) as drawn: moved by the shift put on the game's view.
inline std::array<float, 16> shift_view_matrix(std::array<float, 16> world) noexcept {
    const auto shift = drawn_view_shift();
    for (int axis = 0; axis < 3; ++axis) world[12 + axis] += world[axis] * shift[0] + world[4 + axis] * shift[1] + world[8 + axis] * shift[2];
    return world;
}
// Nothing while the camera has not updated recently (loading, no local camera).
inline std::optional<GameView> latest_game_view(std::chrono::milliseconds max_age = std::chrono::milliseconds(250)) noexcept {
    std::lock_guard lock(game_view_detail::mutex);
    if (game_view_detail::at == std::chrono::steady_clock::time_point{} ||
        std::chrono::steady_clock::now() - game_view_detail::at > max_age)
        return std::nullopt;
    return game_view_detail::latest;
}
} // namespace dingosdk
