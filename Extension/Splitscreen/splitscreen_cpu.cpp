#include "splitscreen_internal.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <cstdint>
#include <Windows.h>
#include <timeapi.h>

namespace dingosdk::splitscreen::detail {

static std::atomic<DWORD_PTR> g_original_affinity{0};

void partition_cpu(bool guest) noexcept {
    try {
        timeBeginPeriod(1);

#if defined(PROCESS_POWER_THROTTLING_CURRENT_VERSION)
        PROCESS_POWER_THROTTLING_STATE power_throttling{};
        power_throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        power_throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
        power_throttling.StateMask = 0;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power_throttling, sizeof(power_throttling));
#endif

        SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

        DWORD_PTR process_mask = 0, system_mask = 0;
        if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask)) return;
        DWORD_PTR expected = 0;
        g_original_affinity.compare_exchange_strong(expected, process_mask);
        const DWORD_PTR mask = half_affinity_mask(system_mask, guest);
        if (!mask) {
            if (process_mask != system_mask && system_mask != 0) {
                SetProcessAffinityMask(GetCurrentProcess(), system_mask);
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] CPU affinity restored to full system mask for {}: {:#x} -> {:#x}",
                    guest ? "guest" : "host",
                    static_cast<std::uint64_t>(process_mask), static_cast<std::uint64_t>(system_mask));
            }
            return;
        }
        const bool ok = SetProcessAffinityMask(GetCurrentProcess(), mask) != 0;
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] CPU affinity for {}: {:#x} -> {:#x} ({})", guest ? "guest" : "host",
            static_cast<std::uint64_t>(process_mask), static_cast<std::uint64_t>(mask), ok ? "ok" : "failed");
    } catch (...) {}
}

void restore_cpu() noexcept {
    timeEndPeriod(1);
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    const DWORD_PTR original = g_original_affinity.exchange(0);
    if (original) SetProcessAffinityMask(GetCurrentProcess(), original);
}

void log_tick_rate() noexcept {
    if (!g_verbose_logging.load(std::memory_order_relaxed)) return;
    static std::atomic<unsigned> s_ticks{0};
    static std::atomic<ULONGLONG> s_since{0};
    const auto now = GetTickCount64();
    ULONGLONG expected = 0;
    s_since.compare_exchange_strong(expected, now, std::memory_order_acq_rel);
    const unsigned ticks = s_ticks.fetch_add(1, std::memory_order_relaxed) + 1;
    const ULONGLONG since = s_since.load(std::memory_order_acquire);
    if (now - since < 5000) return;
    if (!s_since.compare_exchange_strong(expected = since, now, std::memory_order_acq_rel)) return;
    s_ticks.store(0, std::memory_order_relaxed);
    DWORD foreground_pid = 0;
    if (const auto fg_fn = original_get_foreground_window.load(std::memory_order_acquire)) {
        if (const HWND fg = fg_fn()) GetWindowThreadProcessId(fg, &foreground_pid);
    }
    try {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] [Verbose] PID {} ({}): {:.1f} ticks/s, real foreground PID {}", GetCurrentProcessId(),
            g_is_guest.load(std::memory_order_relaxed) ? "guest" : "host",
            ticks * 1000.0 / static_cast<double>(now - since), foreground_pid);
    } catch (...) {}
}

} // namespace dingosdk::splitscreen::detail
