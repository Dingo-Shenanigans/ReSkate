#pragma once
#include <atomic>

namespace dingosdk {
// The game's window, as the overlay found it setting up (Extension/UI/Overlay): for features outside the overlay that
// bring the game back to the front (Extension/Rendering/export_videos.cpp, after its folder picker). Any thread.
namespace game_window_detail {
inline std::atomic<void*> window{};
} // namespace game_window_detail
inline void publish_game_window(void* window) noexcept { game_window_detail::window.store(window, std::memory_order_release); }
inline void* game_window() noexcept { return game_window_detail::window.load(std::memory_order_acquire); }
} // namespace dingosdk
