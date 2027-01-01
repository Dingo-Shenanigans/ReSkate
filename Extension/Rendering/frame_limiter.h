#pragma once
#include <dxgi1_6.h>

namespace dingosdk::frame_limiter {

inline constexpr int cap_off = 0;
inline constexpr int cap_match_monitor = -1;
inline constexpr int min_custom_fps = 30;
inline constexpr int max_custom_fps = 500;

// Sets the active frame rate cap: 0 = off, -1 = match detected monitor refresh rate,
// or [30, 500] = explicit FPS limit. Out-of-range values are clamped.
void set_cap(int cap) noexcept;
int cap() noexcept;

// Last detected refresh rate (Hz) of the swapchain's monitor; defaults to 60 until observed.
int detected_refresh_hz() noexcept;

// Effective FPS target (0 when disabled, detected_refresh_hz() when matching monitor).
int effective_fps() noexcept;

// Called after Present succeeds on the outermost swapchain call to pace the next frame.
void pace(IDXGISwapChain* chain) noexcept;

} // namespace dingosdk::frame_limiter
