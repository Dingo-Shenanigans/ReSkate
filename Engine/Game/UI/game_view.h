#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <numbers>
#include <optional>

namespace dingosdk {
struct ViewChange {
    float zoom{1.0f};
    std::array<float, 3> shift{};
    bool operator==(const ViewChange&) const = default;
};

// The camera's world matrix (rows right, up, back, position), vertical FOV in degrees and
// the adjustments already included in both. The camera object can move after the client update.
struct GameView {
    std::array<float, 16> world{};
    float vertical_fov{};
    std::uintptr_t camera{};
    ViewChange change{};
};

// The renderer takes radians. Use the same conversion at the limits and when reading a rendered view.
inline constexpr float view_fov_min_rad = 0.01f, view_fov_max_rad = 3.1f;
inline constexpr float view_degrees(float radians) noexcept { return radians * (180.0f / std::numbers::pi_v<float>); }
inline constexpr float view_fov_min_deg = view_degrees(view_fov_min_rad), view_fov_max_deg = view_degrees(view_fov_max_rad);
inline bool valid_view_fov(float degrees) noexcept {
    return degrees >= view_fov_min_deg && degrees <= view_fov_max_deg;
}
inline float view_focal_length(float degrees, float height) noexcept {
    if (!valid_view_fov(degrees) || !(height > 0)) return 0;
    return height / (2.0f * std::tan(degrees * std::numbers::pi_v<float> / 360.0f));
}

namespace game_view_detail {
inline std::mutex mutex;
inline GameView latest;
inline std::chrono::steady_clock::time_point at;
inline ViewChange drawn;
// Whether drawn holds anything but the default. Only the thread building the views writes drawn.
inline std::atomic<bool> changed{};
} // namespace game_view_detail

// A render update can land between any two client reads. Publish the whole change at once.
// The view hook calls this every frame, so skip the lock the overlay and client tick share
// while nothing is or was changed.
inline void set_drawn_view_change(ViewChange change) noexcept {
    const bool changed = change != ViewChange{};
    if (!changed && !game_view_detail::changed.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(game_view_detail::mutex);
    game_view_detail::drawn = change;
    game_view_detail::changed.store(changed, std::memory_order_relaxed);
}
inline ViewChange drawn_view_change() noexcept {
    std::lock_guard lock(game_view_detail::mutex);
    return game_view_detail::drawn;
}

inline GameView adjusted_game_view(GameView native, ViewChange change) noexcept {
    const float own = native.vertical_fov;
    native.vertical_fov = std::clamp(own * change.zoom, view_fov_min_deg, view_fov_max_deg);
    native.change = change;
    if (own > 0) native.change.zoom = native.vertical_fov / own;
    auto& m = native.world;
    const auto& shift = change.shift;
    for (int axis = 0; axis < 3; ++axis)
        m[12 + axis] += m[axis] * shift[0] + m[4 + axis] * shift[1] + m[8 + axis] * shift[2];
    return native;
}

// Publish the projected view and return the original measurement for Spectate.
inline GameView publish_game_view(const GameView& native) noexcept {
    std::lock_guard lock(game_view_detail::mutex);
    game_view_detail::latest = adjusted_game_view(native, game_view_detail::drawn);
    game_view_detail::at = std::chrono::steady_clock::now();
    return native;
}

// A failed read keeps the whole published snapshot, including the change that produced it.
template <class Read>
GameView refreshed_game_view(const GameView& cached, Read read) noexcept {
    GameView native{};
    native.camera = cached.camera;
    if (!read(native.camera, native.world, native.vertical_fov) || !(native.vertical_fov > 1 && native.vertical_fov < 175)) return cached;
    for (const auto value : native.world)
        if (!std::isfinite(value) || std::abs(value) > 1e7f) return cached;
    return adjusted_game_view(native, drawn_view_change());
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
