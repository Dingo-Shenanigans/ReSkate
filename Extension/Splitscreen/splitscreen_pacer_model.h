#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

namespace dingosdk::splitscreen {

inline constexpr std::size_t kPacerWorkWindowSize = 90;
inline constexpr std::uint64_t kPacerPeerStaleMs = 2500u;
inline constexpr std::uint32_t kPacerMinTargetFps = 30u;
inline constexpr std::uint32_t kPacerMaxTargetFps = 240u;
inline constexpr double kPacerMaxCeilingFps = 260.0;
inline constexpr double kPacerMinCeilingFps = 24.0;

struct PeerPacerSample {
    double present_fps{0.0};
    double work_ms{0.0};
    bool in_world{false};
    bool fresh{false};
};

struct EqualizedPacerResult {
    double ceiling_fps{0.0};
    double min_peer_fps{0.0};
    std::uint32_t ready_peers{0};
    bool lag_protection{false};
};

// Computes the Dynamic Fair-Share Equalization ceiling across all active in-world instances
// (Equalized Target+): pulls faster peers down only enough to eliminate GPU/CPU queue starvation
// when any peer lags below target, and floats all peers upward in tight lockstep above target.
[[nodiscard]] inline EqualizedPacerResult compute_equalized_pacer_fps(
    double target_fps,
    const std::array<bool, 4>& active_slots,
    const std::array<PeerPacerSample, 4>& peers,
    double prev_ceiling_fps,
    double max_ceiling_fps = kPacerMaxCeilingFps) noexcept
{
    if (target_fps <= 0.0 || !std::isfinite(target_fps)) {
        return {0.0, 0.0, 0u, false};
    }
    const double default_cap = (std::max)(kPacerMaxCeilingFps, target_fps);
    const double cap_max = (max_ceiling_fps >= target_fps && std::isfinite(max_ceiling_fps))
        ? max_ceiling_fps : default_cap;

    std::uint32_t active_count = 0u;
    std::uint32_t ready_peers = 0u;
    double min_fps = 0.0;
    double min_lag_fps = 0.0;
    double min_work_fps = 0.0;
    bool all_have_work_fps = true;
    for (std::size_t s = 0; s < 4; ++s) {
        if (!active_slots[s]) continue;
        ++active_count;
        const auto& p = peers[s];
        if (p.in_world && p.fresh && std::isfinite(p.present_fps) && p.present_fps >= 5.0) {
            double lag_fps = p.present_fps;
            if (std::isfinite(p.work_ms) && p.work_ms >= 0.5) {
                const double work_fps = 1000.0 / p.work_ms;
                min_work_fps = (ready_peers == 0u) ? work_fps : (std::min)(min_work_fps, work_fps);
                // Break self-throttling feedback ONLY when the peer is actually sitting on the prior
                // pacer ceiling (p.present_fps >= prev_ceiling_fps - 3.0) and its busy work rate
                // clears present rate by +5 FPS (tapering near target_fps). If a peer is far below
                // prev_ceiling_fps (e.g. P1 at 41 FPS while ceiling is 54 FPS), it is genuinely
                // GPU-starved by faster peers and MUST keep lag protection engaged.
                const bool pacer_bound = (prev_ceiling_fps > 0.0 && prev_ceiling_fps < target_fps &&
                    p.present_fps >= (prev_ceiling_fps - 3.0));
                const double clearance = std::clamp((target_fps - p.present_fps) * 0.75, 1.5, 5.0);
                if (pacer_bound && p.present_fps < (target_fps - 1.0) && work_fps > (p.present_fps + clearance)) {
                    lag_fps = (std::min)(target_fps, work_fps);
                }
            } else {
                all_have_work_fps = false;
            }
            min_fps = (ready_peers == 0u) ? p.present_fps : (std::min)(min_fps, p.present_fps);
            min_lag_fps = (ready_peers == 0u) ? lag_fps : (std::min)(min_lag_fps, lag_fps);
            ++ready_peers;
        }
    }

    if (active_count <= 1u) {
        return {0.0, min_fps, ready_peers, false};
    }
    if (ready_peers < 2u) {
        return {target_fps, min_fps, ready_peers, false};
    }

    bool lag_protection = false;
    double raw_ceiling = target_fps;
    bool snap_recovery = false;
    bool smooth_recovery = false;
    if (min_lag_fps < (target_fps - 1.0)) {
        lag_protection = true;
        raw_ceiling = std::clamp(min_lag_fps + 2.0, kPacerMinCeilingFps, target_fps);
    } else {
        lag_protection = false;
        if (prev_ceiling_fps > 0.0 && prev_ceiling_fps < target_fps && min_fps < target_fps) {
            raw_ceiling = target_fps;
            if (all_have_work_fps && min_work_fps >= (target_fps * 1.20)) {
                snap_recovery = true;
            } else {
                smooth_recovery = true;
            }
        } else {
            const double margin = (std::max)(4.0, min_fps * 0.06);
            raw_ceiling = std::clamp(min_fps + margin, target_fps, cap_max);
        }
    }

    double quantized = std::round(prev_ceiling_fps / 2.0) * 2.0;
    if (prev_ceiling_fps <= 0.0 || !std::isfinite(prev_ceiling_fps) || snap_recovery) {
        quantized = std::round(raw_ceiling / 2.0) * 2.0;
    } else if (smooth_recovery) {
        const double delta = (std::min)(4.0, (raw_ceiling - prev_ceiling_fps) * 0.40);
        const double stepped = prev_ceiling_fps + (std::max)(2.0, delta);
        quantized = std::round((std::min)(raw_ceiling, stepped) / 2.0) * 2.0;
    } else if (std::fabs(raw_ceiling - prev_ceiling_fps) >= 1.1) {
        const double alpha = (raw_ceiling < prev_ceiling_fps) ? 0.45 : 0.55;
        const double smoothed = prev_ceiling_fps + alpha * (raw_ceiling - prev_ceiling_fps);
        quantized = std::round(smoothed / 2.0) * 2.0;
    }
    quantized = std::clamp(quantized, kPacerMinCeilingFps, cap_max);

    return {quantized, min_fps, ready_peers, lag_protection};
}

// Parses custom numeric target FPS strings (e.g. "30 FPS", "144 FPS", "240") clamped to [30, 240].
[[nodiscard]] inline std::uint32_t parse_clamped_target_fps_int(std::string_view fps_str) noexcept {
    std::size_t pos = 0;
    while (pos < fps_str.size() && (fps_str[pos] < '0' || fps_str[pos] > '9')) {
        ++pos;
    }
    if (pos >= fps_str.size()) return 60u;
    std::size_t end = pos;
    while (end < fps_str.size() && fps_str[end] >= '0' && fps_str[end] <= '9') {
        ++end;
    }
    std::uint32_t parsed = 0u;
    const auto res = std::from_chars(fps_str.data() + pos, fps_str.data() + end, parsed);
    if (res.ec != std::errc{} || res.ptr == fps_str.data() + pos) {
        return 60u;
    }
    return std::clamp(parsed, kPacerMinTargetFps, kPacerMaxTargetFps);
}

// Parses UI target framerate strings ("30 FPS", "60 FPS", "144 FPS", "240 FPS", "Uncapped").
// Returns 0.0 when pacing should be disabled ("Uncapped" / "Unlimited").
[[nodiscard]] inline double parse_pacer_target_fps(std::string_view fps_str) noexcept {
    if (fps_str.find("Uncapped") != std::string_view::npos ||
        fps_str.find("uncapped") != std::string_view::npos ||
        fps_str.find("Unlimited") != std::string_view::npos ||
        fps_str.find("unlimited") != std::string_view::npos) {
        return 0.0;
    }
    return static_cast<double>(parse_clamped_target_fps_int(fps_str));
}

struct PacerSlotAssignment {
    std::uint32_t slot_ordinal{0};
    std::uint32_t active_players{1};
};

// Maps active instance slots into dense ordinal [0 .. active_players - 1]
// so phase staggering stays evenly spaced even after middle slots drop out.
[[nodiscard]] constexpr PacerSlotAssignment compute_pacer_slot_assignment(
    const std::array<bool, 4>& active_slots,
    std::uint32_t my_slot) noexcept
{
    const std::uint32_t clamped_slot = (my_slot < 4u) ? my_slot : 0u;
    std::uint32_t total = 0u;
    std::uint32_t ordinal = 0u;
    for (std::uint32_t i = 0u; i < 4u; ++i) {
        const bool is_active = active_slots[i] || (i == clamped_slot);
        if (!is_active) continue;
        if (i < clamped_slot) {
            ++ordinal;
        }
        ++total;
    }
    if (total == 0u) total = 1u;
    return {ordinal, total};
}

// Exact mathematical floor division for den > 0 (handles negative num properly).
[[nodiscard]] constexpr std::int64_t floor_div_i64(std::int64_t num, std::int64_t den) noexcept {
    if (den <= 0) return 0;
    std::int64_t q = num / den;
    const std::int64_t r = num % den;
    if (r != 0 && ((r < 0) != (den < 0))) {
        --q;
    }
    return q;
}

struct PacerStepResult {
    std::int64_t deadline_qpc{0};
    std::int64_t wait_ticks{0};
    bool should_wait{false};
    bool overran{false};
};

// Computes the next phase-staggered DXGI Present deadline on the shared QPC epoch grid.
// When coalesce_present is true (shared-monitor tiles), phase_ticks = 0 so instances align
// their Present flips into a single DWM VBlank composition pass instead of N separate passes.
[[nodiscard]] inline PacerStepResult compute_pacer_deadline(
    std::int64_t qpc_now,
    std::int64_t qpc_freq,
    std::int64_t epoch_qpc,
    std::int64_t prev_deadline_qpc,
    double target_fps,
    std::uint32_t slot_ordinal,
    std::uint32_t active_players,
    bool config_changed,
    bool coalesce_present = false) noexcept
{
    if (qpc_freq <= 0 || target_fps <= 0.0 || !std::isfinite(target_fps)) {
        return {qpc_now, 0, false, false};
    }

    std::int64_t period_ticks = static_cast<std::int64_t>(
        std::llround(static_cast<double>(qpc_freq) / target_fps));
    if (period_ticks < 1) period_ticks = 1;

    const std::uint32_t clamped_players =
        (active_players >= 1u && active_players <= 4u) ? active_players : 1u;
    const std::uint32_t clamped_ordinal =
        (slot_ordinal < clamped_players) ? slot_ordinal : 0u;
    const std::int64_t phase_ticks = (!coalesce_present && clamped_players > 1u)
        ? ((period_ticks * static_cast<std::int64_t>(clamped_ordinal)) /
           static_cast<std::int64_t>(clamped_players))
        : 0;
    const std::int64_t origin = epoch_qpc + phase_ticks;

    const auto snap_grid_le = [origin, period_ticks](std::int64_t t) noexcept -> std::int64_t {
        return origin + floor_div_i64(t - origin, period_ticks) * period_ticks;
    };

    if (prev_deadline_qpc <= 0 || config_changed) {
        const std::int64_t snapped = snap_grid_le(qpc_now);
        const std::int64_t candidate = snapped + period_ticks;
        const std::int64_t wait_ticks = candidate - qpc_now;
        return {candidate, wait_ticks, wait_ticks > 0, false};
    }

    std::int64_t candidate = prev_deadline_qpc + period_ticks;
    if (qpc_now >= candidate) {
        const std::int64_t snapped = snap_grid_le(qpc_now);
        return {snapped, 0, false, true};
    }

    if (candidate - qpc_now > period_ticks) {
        candidate = snap_grid_le(qpc_now) + period_ticks;
    }

    const std::int64_t wait_ticks = candidate - qpc_now;
    return {candidate, wait_ticks, wait_ticks > 0, false};
}

struct FrameWorkStats {
    float avg_ms{0.0f};
    float p99_ms{0.0f};
    std::uint32_t sample_count{0};
    bool valid{false};
};

// Fixed-capacity rolling tracker of uncapped busy frame work time (excluding pacer sleep).
class RollingWorkTracker {
public:
    void push(float work_ms) noexcept {
        if (!std::isfinite(work_ms) || work_ms <= 0.0f || work_ms > 500.0f) {
            return;
        }
        samples_[head_] = work_ms;
        head_ = (head_ + 1) % kPacerWorkWindowSize;
        if (count_ < kPacerWorkWindowSize) {
            ++count_;
        }
    }

    void reset() noexcept {
        head_ = 0;
        count_ = 0;
    }

    [[nodiscard]] FrameWorkStats compute() const noexcept {
        if (count_ < 5) {
            return {0.0f, 0.0f, static_cast<std::uint32_t>(count_), false};
        }
        std::array<float, kPacerWorkWindowSize> sorted{};
        double sum = 0.0;
        for (std::size_t i = 0; i < count_; ++i) {
            const float v = samples_[i];
            sorted[i] = v;
            sum += static_cast<double>(v);
        }
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count_));
        const std::size_t raw_idx = static_cast<std::size_t>(std::floor(static_cast<double>(count_) * 0.99));
        const std::size_t p99_idx = (raw_idx < count_) ? raw_idx : (count_ - 1);
        return {
            static_cast<float>(sum / static_cast<double>(count_)),
            sorted[p99_idx],
            static_cast<std::uint32_t>(count_),
            true
        };
    }

private:
    std::array<float, kPacerWorkWindowSize> samples_{};
    std::size_t head_{0};
    std::size_t count_{0};
};

// Converts remaining QPC ticks into negative 100-ns waitable timer duration, reserving spin_margin_us.
[[nodiscard]] inline std::int64_t compute_hybrid_wait_sleep_100ns(
    std::int64_t remaining_ticks,
    std::int64_t qpc_freq,
    std::int64_t spin_margin_us) noexcept
{
    if (remaining_ticks <= 0 || qpc_freq <= 0) {
        return 0;
    }
    const std::int64_t margin_us = (spin_margin_us > 0) ? spin_margin_us : 0;
    const std::int64_t remaining_us = static_cast<std::int64_t>(
        (static_cast<double>(remaining_ticks) * 1000000.0) / static_cast<double>(qpc_freq));
    if (remaining_us <= margin_us) {
        return 0;
    }
    return -(remaining_us - margin_us) * 10;
}

} // namespace dingosdk::splitscreen
