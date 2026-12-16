#include "splitscreen_internal.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <cstdint>
#include <vector>
#include <Windows.h>
#include <timeapi.h>

namespace dingosdk::splitscreen::detail {

// Two Frostbite instances each start a job worker per core. On systems with >=16 logical threads,
// disjoint halves of processors are assigned to keep instances from competing for time slices.
// On systems with <16 logical threads, partitioning affinity starves Frostbite's worker threads and
// drops tick rate below 60 Hz (causing slow motion); instead, high-resolution timer periods (1ms),
// disabling Windows EcoQoS power throttling, and elevating process priority to ABOVE_NORMAL ensure
// neither instance is starved regardless of which window has OS focus.
static std::atomic<DWORD_PTR> g_original_affinity{0};

void partition_cpu(bool guest) noexcept {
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
}

void restore_cpu() noexcept {
    timeEndPeriod(1);
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    const DWORD_PTR original = g_original_affinity.exchange(0);
    if (original) SetProcessAffinityMask(GetCurrentProcess(), original);
}

// Verbose only: game ticks per second and which process Windows really has in front.
void log_tick_rate() noexcept {
    if (!g_verbose_logging.load(std::memory_order_relaxed)) return;
    static unsigned s_ticks = 0;
    static ULONGLONG s_since = 0;
    const auto now = GetTickCount64();
    if (!s_since) s_since = now;
    ++s_ticks;
    if (now - s_since < 5000) return;
    DWORD foreground_pid = 0;
    if (original_get_foreground_window) {
        if (const HWND fg = original_get_foreground_window()) GetWindowThreadProcessId(fg, &foreground_pid);
    }
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] [Verbose] PID {} ({}): {:.1f} ticks/s, real foreground PID {}", GetCurrentProcessId(),
        g_is_guest.load() ? "guest" : "host", s_ticks * 1000.0 / static_cast<double>(now - s_since), foreground_pid);
    s_ticks = 0;
    s_since = now;
}

} // namespace dingosdk::splitscreen::detail
