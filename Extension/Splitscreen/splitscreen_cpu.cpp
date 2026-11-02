#include "splitscreen_internal.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <cstdint>
#include <vector>
#include <Windows.h>

namespace dingosdk::splitscreen::detail {

// Two Frostbite instances each start a job worker per core and the workers spin, so on a shared
// CPU the one that is not the foreground process (which Windows gives longer time slices) is
// starved. Each instance gets its own half of the logical processors instead. Halves are split
// by index, which keeps hyper-thread siblings together.
static std::atomic<DWORD_PTR> g_original_affinity{0};

DWORD_PTR half_affinity_mask(DWORD_PTR system_mask, bool upper_half) noexcept {
    std::vector<unsigned> bits;
    for (unsigned i = 0; i < sizeof(DWORD_PTR) * 8; ++i)
        if (system_mask & (DWORD_PTR{1} << i)) bits.push_back(i);
    if (bits.size() < 4) return 0;
    const std::size_t split = bits.size() / 2;
    DWORD_PTR mask = 0;
    for (std::size_t i = upper_half ? split : 0; i < (upper_half ? bits.size() : split); ++i)
        mask |= DWORD_PTR{1} << bits[i];
    return mask;
}

void partition_cpu(bool guest) noexcept {
    DWORD_PTR process_mask = 0, system_mask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask)) return;
    DWORD_PTR expected = 0;
    g_original_affinity.compare_exchange_strong(expected, process_mask);
    const DWORD_PTR mask = half_affinity_mask(g_original_affinity.load(), guest);
    if (!mask) return;
    const bool ok = SetProcessAffinityMask(GetCurrentProcess(), mask) != 0;
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] CPU affinity for {}: {:#x} -> {:#x} ({})", guest ? "guest" : "host",
        static_cast<std::uint64_t>(process_mask), static_cast<std::uint64_t>(mask), ok ? "ok" : "failed");
}

void restore_cpu() noexcept {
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
