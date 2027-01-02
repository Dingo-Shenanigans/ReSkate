#include "frame_limiter.h"
#include <Windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace dingosdk::frame_limiter {
namespace {

std::atomic<int> configured_cap{cap_off};
std::atomic<int> refresh_hz{60};

int sanitize_cap(int raw) noexcept {
    if (raw == cap_off) return cap_off;
    if (raw < 0) return cap_match_monitor;
    return std::clamp(raw, min_custom_fps, max_custom_fps);
}

std::int64_t qpc_frequency() noexcept {
    static const std::int64_t freq = []() noexcept {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? f.QuadPart : 10'000'000;
    }();
    return freq;
}

std::int64_t qpc_now() noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

void update_monitor_refresh(IDXGISwapChain* chain) noexcept {
    if (!chain) return;
    thread_local std::uintptr_t last_chain = 0;
    thread_local std::uint64_t last_probe_ms = 0;

    const auto now_ms = GetTickCount64();
    const auto chain_addr = reinterpret_cast<std::uintptr_t>(chain);
    if (chain_addr == last_chain && now_ms - last_probe_ms < 500) return;

    last_chain = chain_addr;
    last_probe_ms = now_ms;

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(chain->GetDesc(&desc)) || !desc.OutputWindow) return;
    const HMONITOR monitor = MonitorFromWindow(desc.OutputWindow, MONITOR_DEFAULTTONEAREST);
    if (!monitor) return;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return;
    if (dm.dmDisplayFrequency >= 30 && dm.dmDisplayFrequency <= 1000) {
        refresh_hz.store(static_cast<int>(dm.dmDisplayFrequency), std::memory_order_relaxed);
    }
}

} // namespace

void set_cap(int cap) noexcept {
    configured_cap.store(sanitize_cap(cap), std::memory_order_relaxed);
}

int cap() noexcept {
    return configured_cap.load(std::memory_order_relaxed);
}

int detected_refresh_hz() noexcept {
    return refresh_hz.load(std::memory_order_relaxed);
}

int effective_fps() noexcept {
    const int c = configured_cap.load(std::memory_order_relaxed);
    if (c == cap_off) return 0;
    if (c == cap_match_monitor) return refresh_hz.load(std::memory_order_relaxed);
    return c;
}

void pace(IDXGISwapChain* chain) noexcept {
    update_monitor_refresh(chain);

    static thread_local std::int64_t next_deadline = 0;
    static thread_local int last_fps = 0;

    const int fps = effective_fps();
    if (fps <= 0) {
        next_deadline = 0;
        last_fps = 0;
        return;
    }

    const std::int64_t freq = qpc_frequency();
    const std::int64_t period_ticks = std::max<std::int64_t>(
        1, static_cast<std::int64_t>(std::llround(static_cast<double>(freq) / static_cast<double>(fps))));

    std::int64_t now = qpc_now();
    if (last_fps != fps || next_deadline == 0) {
        last_fps = fps;
        next_deadline = now + period_ticks;
        return;
    }

    struct TimerHandle {
        HANDLE handle{};
        TimerHandle() noexcept
            : handle(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {}
        ~TimerHandle() {
            if (handle) CloseHandle(handle);
        }
        TimerHandle(const TimerHandle&) = delete;
        TimerHandle& operator=(const TimerHandle&) = delete;
    };
    static thread_local TimerHandle timer;
    const std::int64_t spin_slack_ticks = (freq * 15) / 10000; // 1.5 ms

    while (now < next_deadline) {
        const std::int64_t remaining = next_deadline - now;
        if (timer.handle && remaining > spin_slack_ticks) {
            const std::int64_t wait_100ns = ((remaining - spin_slack_ticks) * 10'000'000LL) / freq;
            if (wait_100ns > 0) {
                LARGE_INTEGER due{};
                due.QuadPart = -wait_100ns;
                if (SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE)) {
                    WaitForSingleObject(timer.handle, INFINITE);
                } else {
                    _mm_pause();
                }
            } else {
                _mm_pause();
            }
        } else {
            _mm_pause();
        }
        now = qpc_now();
    }

    const std::int64_t following = next_deadline + period_ticks;
    next_deadline = following > now ? following : now + period_ticks;
}

} // namespace dingosdk::frame_limiter
