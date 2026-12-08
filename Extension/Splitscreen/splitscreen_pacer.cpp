#include "splitscreen_internal.h"
#include "splitscreen_pacer_model.h"
#include "Engine/Core/Log/logging.h"

#include <Windows.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace dingosdk::splitscreen {
namespace {

struct PacerRuntime {
    HANDLE wait_timer{nullptr};
    bool timer_initialized{false};
    bool high_res_timer{false};
    std::int64_t qpc_freq{0};
    std::int64_t prev_deadline_qpc{0};
    std::int64_t last_release_qpc{0};
    std::int64_t prev_present_release_qpc{0};
    std::uint32_t last_target_x100{0};
    std::uint32_t last_ordinal{0};
    std::uint32_t last_players{0};
    bool was_active{false};

    // Separate lightweight mutex for trackers so stats queries
    // never block on the DX12 Present thread's sleep interval.
    std::mutex work_mutex;
    RollingWorkTracker work_tracker;
    RollingWorkTracker present_tracker;

    ~PacerRuntime() {
        if (wait_timer) {
            CloseHandle(wait_timer);
            wait_timer = nullptr;
        }
    }

    void ensure_initialized() noexcept {
        if (timer_initialized) return;
        timer_initialized = true;
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            qpc_freq = freq.QuadPart;
        }
        wait_timer = CreateWaitableTimerExW(
            nullptr,
            nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_ALL_ACCESS);
        if (wait_timer) {
            high_res_timer = true;
        } else {
            wait_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
            high_res_timer = false;
        }
    }
};

PacerRuntime& pacer_runtime() noexcept {
    static PacerRuntime instance;
    return instance;
}

} // namespace

void pace_present_frame() noexcept {
    auto& pr = pacer_runtime();
    pr.ensure_initialized();

    LARGE_INTEGER arrive_li{};
    if (!QueryPerformanceCounter(&arrive_li)) {
        return;
    }
    const std::int64_t arrive_qpc = arrive_li.QuadPart;

    if (pr.last_release_qpc != 0 && arrive_qpc > pr.last_release_qpc && pr.qpc_freq > 0) {
        const float work_ms = static_cast<float>(
            (static_cast<double>(arrive_qpc - pr.last_release_qpc) * 1000.0) /
            static_cast<double>(pr.qpc_freq));
        std::lock_guard work_lock(pr.work_mutex);
        pr.work_tracker.push(work_ms);
    }

    const bool active =
        detail::g_splitscreen_active.load(std::memory_order_relaxed) ||
        detail::g_is_guest.load(std::memory_order_relaxed);
    const std::uint32_t target_x100 =
        detail::g_pacer_target_fps_x100.load(std::memory_order_relaxed);
    const std::uint32_t effective_x100 =
        detail::g_pacer_effective_fps_x100.load(std::memory_order_relaxed);
    const std::uint32_t pace_x100 = (effective_x100 > 0u) ? effective_x100 : target_x100;
    const std::uint32_t ordinal =
        detail::g_pacer_slot_ordinal.load(std::memory_order_relaxed);
    const std::uint32_t players =
        detail::g_pacer_active_players.load(std::memory_order_relaxed);
    const std::int64_t epoch =
        detail::g_pacer_epoch_qpc.load(std::memory_order_relaxed);

    if (active && players > 1u && pace_x100 > 0u && pr.qpc_freq > 0) {
        const double pace_fps = static_cast<double>(pace_x100) / 100.0;
        const bool topology_changed =
            !pr.was_active ||
            (ordinal != pr.last_ordinal) ||
            (players != pr.last_players);
        const std::int64_t effective_epoch = (epoch != 0) ? epoch : arrive_qpc;

        const bool shared_tile = detail::g_shared_monitor_tile.load(std::memory_order_relaxed);
        const auto step = compute_pacer_deadline(
            arrive_qpc,
            pr.qpc_freq,
            effective_epoch,
            pr.prev_deadline_qpc,
            pace_fps,
            ordinal,
            players,
            topology_changed,
            shared_tile);

        pr.was_active = true;
        pr.last_target_x100 = pace_x100;
        pr.last_ordinal = ordinal;
        pr.last_players = players;
        pr.prev_deadline_qpc = step.deadline_qpc;

        if (step.should_wait && step.wait_ticks > 0) {
            const std::int64_t spin_margin_us = pr.high_res_timer ? 1200 : 2500;
            const std::int64_t sleep_100ns = compute_hybrid_wait_sleep_100ns(
                step.wait_ticks, pr.qpc_freq, spin_margin_us);
            if (sleep_100ns < 0 && pr.wait_timer) {
                LARGE_INTEGER due{};
                due.QuadPart = sleep_100ns;
                if (SetWaitableTimer(pr.wait_timer, &due, 0, nullptr, nullptr, FALSE)) {
                    WaitForSingleObject(pr.wait_timer, 50);
                }
            }
            for (;;) {
                LARGE_INTEGER cur_li{};
                if (!QueryPerformanceCounter(&cur_li) || cur_li.QuadPart >= step.deadline_qpc) {
                    break;
                }
                YieldProcessor();
            }
        }
    } else if (pr.was_active) {
        pr.was_active = false;
        pr.prev_deadline_qpc = 0;
    }

    LARGE_INTEGER release_li{};
    const std::int64_t release_qpc = QueryPerformanceCounter(&release_li) ? release_li.QuadPart : arrive_qpc;
    pr.last_release_qpc = release_qpc;

    if (pr.prev_present_release_qpc != 0 && release_qpc > pr.prev_present_release_qpc && pr.qpc_freq > 0) {
        const float present_ms = static_cast<float>(
            (static_cast<double>(release_qpc - pr.prev_present_release_qpc) * 1000.0) /
            static_cast<double>(pr.qpc_freq));
        std::lock_guard work_lock(pr.work_mutex);
        pr.present_tracker.push(present_ms);
    }
    pr.prev_present_release_qpc = release_qpc;

    if (detail::g_verbose_logging.load(std::memory_order_relaxed)) {
        const auto now_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        detail::perf_record_present_timestamp_ns(now_ns);
    }
}

FrameWorkTimeSummary get_frame_work_stats() noexcept {
    auto& pr = pacer_runtime();
    std::lock_guard work_lock(pr.work_mutex);
    const auto stats = pr.work_tracker.compute();
    return {stats.avg_ms, stats.p99_ms, stats.valid};
}

FrameWorkTimeSummary get_frame_present_stats() noexcept {
    auto& pr = pacer_runtime();
    std::lock_guard work_lock(pr.work_mutex);
    const auto stats = pr.present_tracker.compute();
    return {stats.avg_ms, stats.p99_ms, stats.valid};
}

namespace detail {

namespace {

void reset_pacer_trackers() noexcept {
    auto& pr = pacer_runtime();
    std::lock_guard work_lock(pr.work_mutex);
    pr.work_tracker.reset();
    pr.present_tracker.reset();
}

} // namespace

void pacer_update_equalization_ipc(
    SplitscreenIPCState* ipc,
    std::uint32_t my_slot,
    const std::array<bool, 4>& active_slots,
    bool ready,
    std::string_view target_framerate) noexcept
{
    if (!ipc || my_slot >= 4u) return;

    static std::uint64_t s_last_update_ms = 0;
    static double s_prev_ceiling_fps = 0.0;
    static double s_last_logged_ceiling_fps = 0.0;
    static double s_last_target_fps = 0.0;
    static std::uint32_t s_last_active_mask = 0;

    std::uint32_t active_mask = 0;
    for (std::size_t s = 0; s < 4; ++s) {
        if (active_slots[s]) {
            active_mask |= (1u << s);
        }
    }
    if (active_mask != s_last_active_mask) {
        s_last_active_mask = active_mask;
        s_prev_ceiling_fps = 0.0;
        s_last_logged_ceiling_fps = 0.0;
        reset_pacer_trackers();
    }

    const std::uint64_t now_tick_ms = GetTickCount64();
    if (s_last_update_ms != 0 && now_tick_ms >= s_last_update_ms && (now_tick_ms - s_last_update_ms) < 250u) {
        return;
    }
    s_last_update_ms = now_tick_ms;

    const auto present_stats = get_frame_present_stats();
    const auto work_stats = get_frame_work_stats();

    const double local_present_fps = (present_stats.valid && present_stats.avg_ms > 0.1f)
        ? (1000.0 / static_cast<double>(present_stats.avg_ms))
        : 0.0;
    const double local_work_ms = (work_stats.valid && work_stats.avg_ms > 0.01f)
        ? static_cast<double>(work_stats.avg_ms)
        : 0.0;

    ipc->peer_present_fps_x100[my_slot] = static_cast<std::uint32_t>(
        std::clamp(std::lround(local_present_fps * 100.0), 0l, 100000l));
    ipc->peer_work_ms_x100[my_slot] = static_cast<std::uint32_t>(
        std::clamp(std::lround(local_work_ms * 100.0), 0l, 100000l));
    ipc->peer_in_world[my_slot] = ready ? 1u : 0u;
    ipc->peer_heartbeat_ms[my_slot] = now_tick_ms;

    std::array<PeerPacerSample, 4> peers{};
    for (std::size_t s = 0; s < 4; ++s) {
        const std::uint64_t hb = ipc->peer_heartbeat_ms[s];
        peers[s].present_fps = static_cast<double>(ipc->peer_present_fps_x100[s]) / 100.0;
        peers[s].work_ms = static_cast<double>(ipc->peer_work_ms_x100[s]) / 100.0;
        peers[s].in_world = (ipc->peer_in_world[s] != 0u);
        peers[s].fresh = (hb != 0u && now_tick_ms >= hb && (now_tick_ms - hb) <= kPacerPeerStaleMs);
    }

    const double target_fps = parse_pacer_target_fps(target_framerate);
    if (s_last_target_fps <= 0.0 || std::fabs(target_fps - s_last_target_fps) >= 1.0) {
        s_last_target_fps = target_fps;
        s_prev_ceiling_fps = 0.0;
    }
    const auto res = compute_equalized_pacer_fps(target_fps, active_slots, peers, s_prev_ceiling_fps);
    s_prev_ceiling_fps = res.ceiling_fps;

    const std::uint32_t eff_x100 = (res.ceiling_fps > 0.0)
        ? static_cast<std::uint32_t>(std::lround(res.ceiling_fps * 100.0))
        : 0u;
    g_pacer_effective_fps_x100.store(eff_x100, std::memory_order_relaxed);

    if (g_verbose_logging.load(std::memory_order_relaxed) && res.ceiling_fps > 0.0 &&
        (s_last_logged_ceiling_fps <= 0.0 || std::fabs(res.ceiling_fps - s_last_logged_ceiling_fps) >= 2.0)) {
        s_last_logged_ceiling_fps = res.ceiling_fps;
        std::uint32_t active_total = 0;
        for (bool b : active_slots) {
            if (b) ++active_total;
        }
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] [Pacer] Equalized ceiling -> {:.0f} FPS (min_peer={:.1f}, target={:.0f}, ready={}/{}, mode={})",
            res.ceiling_fps,
            res.min_peer_fps,
            target_fps,
            res.ready_peers,
            active_total,
            res.lag_protection ? "protect" : "elastic");
    }
}

} // namespace detail

} // namespace dingosdk::splitscreen
