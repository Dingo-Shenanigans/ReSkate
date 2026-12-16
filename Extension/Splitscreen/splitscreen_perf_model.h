#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dingosdk::splitscreen {

inline constexpr std::uint64_t kPerfReportIntervalMs = 3000;
inline constexpr std::size_t kPerfMaxExactSessionSamples = 65536;

struct FrametimeStats {
    std::uint64_t sample_count{0};
    double avg_fps{0.0};
    double low_1pct_fps{0.0};
    double mean_ms{0.0};
    double low_1pct_ms{0.0};
    double max_ms{0.0};
};

// Computes FPS, 1% low FPS (average of the slowest ceil(N/100) frames), mean frame time, and max spike.
inline FrametimeStats compute_frametime_stats(std::span<const float> frame_times_ms) noexcept {
    std::vector<float> valid;
    valid.reserve(frame_times_ms.size());
    for (const float v : frame_times_ms) {
        if (v > 0.0f && std::isfinite(v)) {
            valid.push_back(v);
        }
    }
    if (valid.empty()) {
        return {};
    }

    std::sort(valid.begin(), valid.end());
    const std::size_t n = valid.size();

    double sum = 0.0;
    for (const float v : valid) {
        sum += static_cast<double>(v);
    }

    FrametimeStats stats{};
    stats.sample_count = static_cast<std::uint64_t>(n);
    stats.mean_ms = sum / static_cast<double>(n);
    stats.avg_fps = (stats.mean_ms > 0.0) ? (1000.0 / stats.mean_ms) : 0.0;
    stats.max_ms = static_cast<double>(valid.back());

    const std::size_t slowest_count = (std::max)(std::size_t{1}, (n + 99) / 100);
    double slowest_sum = 0.0;
    for (std::size_t i = n - slowest_count; i < n; ++i) {
        slowest_sum += static_cast<double>(valid[i]);
    }
    stats.low_1pct_ms = slowest_sum / static_cast<double>(slowest_count);
    stats.low_1pct_fps = (stats.low_1pct_ms > 0.0) ? (1000.0 / stats.low_1pct_ms) : 0.0;
    return stats;
}

// Bounded-memory session frametime accumulator. Keeps exact samples up to kPerfMaxExactSessionSamples,
// then transitions seamlessly to a two-tier fixed histogram so long sessions stay O(1) memory.
class SessionFrametimeTracker {
public:
    static constexpr std::size_t kFineBinCount = 800;    // [0, 200) ms in 0.25 ms steps
    static constexpr double kFineBinWidthMs = 0.25;
    static constexpr double kFineMaxMs = 200.0;

    static constexpr std::size_t kCoarseBinCount = 1000; // [200, 2200) ms in 2.0 ms steps
    static constexpr double kCoarseBinWidthMs = 2.0;
    static constexpr double kCoarseMaxMs = 2200.0;

    void reset(bool release_memory = false) noexcept {
        total_frames_ = 0;
        total_ms_ = 0.0;
        max_ms_ = 0.0;
        exact_samples_.clear();
        if (release_memory) {
            std::vector<float>().swap(exact_samples_);
        }
        using_histogram_ = false;
        bins_fine_.fill(0);
        bins_coarse_.fill(0);
        overflow_count_ = 0;
        overflow_sum_ms_ = 0.0;
    }

    void add_sample(float dt_ms) noexcept {
        if (!(dt_ms > 0.0f) || !std::isfinite(dt_ms)) {
            return;
        }
        const double ms = static_cast<double>(dt_ms);
        ++total_frames_;
        total_ms_ += ms;
        if (ms > max_ms_) {
            max_ms_ = ms;
        }

        if (!using_histogram_) {
            if (exact_samples_.size() < kPerfMaxExactSessionSamples) {
                exact_samples_.push_back(dt_ms);
                return;
            }
            for (const float prev : exact_samples_) {
                add_to_histogram(static_cast<double>(prev));
            }
            std::vector<float>().swap(exact_samples_);
            using_histogram_ = true;
        }
        add_to_histogram(ms);
    }

    void add_batch(std::span<const float> samples) noexcept {
        for (const float s : samples) {
            add_sample(s);
        }
    }

    std::uint64_t count() const noexcept { return total_frames_; }
    bool using_histogram() const noexcept { return using_histogram_; }

    FrametimeStats compute_stats() const noexcept {
        if (total_frames_ == 0) {
            return {};
        }
        if (!using_histogram_) {
            return compute_frametime_stats(exact_samples_);
        }

        FrametimeStats stats{};
        stats.sample_count = total_frames_;
        stats.mean_ms = total_ms_ / static_cast<double>(total_frames_);
        stats.avg_fps = (stats.mean_ms > 0.0) ? (1000.0 / stats.mean_ms) : 0.0;
        stats.max_ms = max_ms_;

        std::uint64_t remaining = (std::max)(std::uint64_t{1}, (total_frames_ + 99) / 100);
        std::uint64_t taken_total = 0;
        double slowest_sum = 0.0;

        if (remaining > 0 && overflow_count_ > 0) {
            const std::uint64_t take = (std::min)(remaining, overflow_count_);
            const double avg_overflow = overflow_sum_ms_ / static_cast<double>(overflow_count_);
            slowest_sum += static_cast<double>(take) * avg_overflow;
            taken_total += take;
            remaining -= take;
        }

        for (std::size_t i = kCoarseBinCount; i-- > 0 && remaining > 0;) {
            const std::uint64_t cnt = bins_coarse_[i];
            if (cnt == 0) continue;
            const std::uint64_t take = (std::min)(remaining, cnt);
            const double midpoint = kFineMaxMs + (static_cast<double>(i) + 0.5) * kCoarseBinWidthMs;
            slowest_sum += static_cast<double>(take) * midpoint;
            taken_total += take;
            remaining -= take;
        }

        for (std::size_t i = kFineBinCount; i-- > 0 && remaining > 0;) {
            const std::uint64_t cnt = bins_fine_[i];
            if (cnt == 0) continue;
            const std::uint64_t take = (std::min)(remaining, cnt);
            const double midpoint = (static_cast<double>(i) + 0.5) * kFineBinWidthMs;
            slowest_sum += static_cast<double>(take) * midpoint;
            taken_total += take;
            remaining -= take;
        }

        if (taken_total > 0) {
            stats.low_1pct_ms = slowest_sum / static_cast<double>(taken_total);
            stats.low_1pct_fps = (stats.low_1pct_ms > 0.0) ? (1000.0 / stats.low_1pct_ms) : 0.0;
        }
        return stats;
    }

private:
    void add_to_histogram(double ms) noexcept {
        if (ms < kFineMaxMs) {
            const double scaled = std::floor(ms / kFineBinWidthMs);
            const std::size_t idx = (scaled <= 0.0)
                ? 0u
                : (std::min)(kFineBinCount - 1, static_cast<std::size_t>(scaled));
            ++bins_fine_[idx];
        } else if (ms < kCoarseMaxMs) {
            const double scaled = std::floor((ms - kFineMaxMs) / kCoarseBinWidthMs);
            const std::size_t idx = (scaled <= 0.0)
                ? 0u
                : (std::min)(kCoarseBinCount - 1, static_cast<std::size_t>(scaled));
            ++bins_coarse_[idx];
        } else {
            ++overflow_count_;
            overflow_sum_ms_ += ms;
        }
    }

    std::uint64_t total_frames_{0};
    double total_ms_{0.0};
    double max_ms_{0.0};
    std::vector<float> exact_samples_;
    bool using_histogram_{false};
    std::array<std::uint64_t, kFineBinCount> bins_fine_{};
    std::array<std::uint64_t, kCoarseBinCount> bins_coarse_{};
    std::uint64_t overflow_count_{0};
    double overflow_sum_ms_{0.0};
};

struct ProcessCpuStats {
    double total_cpu_percent{0.0};  // Normalized [0, 100]% across all logical cores
    double single_core_percent{0.0}; // 100% = 1 full logical core
    double cores_used{0.0};          // Equivalent full cores consumed
};

inline ProcessCpuStats compute_process_cpu_delta(
    std::uint64_t prev_proc_100ns,
    std::uint64_t curr_proc_100ns,
    std::uint64_t prev_wall_100ns,
    std::uint64_t curr_wall_100ns,
    std::uint32_t logical_cores) noexcept
{
    if (logical_cores == 0 || curr_wall_100ns <= prev_wall_100ns || curr_proc_100ns < prev_proc_100ns) {
        return {};
    }
    const std::uint64_t delta_proc = curr_proc_100ns - prev_proc_100ns;
    const std::uint64_t delta_wall = curr_wall_100ns - prev_wall_100ns;
    const double single_core = 100.0 * static_cast<double>(delta_proc) / static_cast<double>(delta_wall);
    const double cores_used = single_core / 100.0;
    const double total_pct = std::clamp(single_core / static_cast<double>(logical_cores), 0.0, 100.0);
    return {total_pct, single_core, cores_used};
}

inline std::string format_instance_label(bool is_guest, std::uint32_t guest_slot) {
    if (!is_guest) {
        return "P1";
    }
    const std::uint32_t slot = (guest_slot >= 1 && guest_slot <= 3) ? guest_slot : 1u;
    return std::format("P{}", slot + 1);
}

inline bool is_ascii_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

inline std::string sanitize_perf_token(std::string_view text, std::string_view fallback = "unknown") {
    while (!text.empty() && is_ascii_space(text.front())) text.remove_prefix(1);
    while (!text.empty() && is_ascii_space(text.back())) text.remove_suffix(1);
    if (text.empty()) {
        return std::string(fallback);
    }
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        if (is_ascii_space(ch) || ch == '=') {
            out.push_back('_');
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

inline std::optional<std::uint32_t> parse_uint_prefix(std::string_view text) noexcept {
    while (!text.empty() && is_ascii_space(text.front())) text.remove_prefix(1);
    if (text.empty()) return std::nullopt;
    std::uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), val);
    if (ec != std::errc{}) return std::nullopt;
    return val;
}

inline std::optional<std::int64_t> parse_cli_int_flag(std::string_view cmdline, std::string_view flag_name) noexcept {
    if (cmdline.empty() || flag_name.empty() || flag_name.size() > cmdline.size()) {
        return std::nullopt;
    }
    auto eq_ci = [](char a, char b) noexcept {
        const char la = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a;
        const char lb = (b >= 'A' && b <= 'Z') ? static_cast<char>(b - 'A' + 'a') : b;
        return la == lb;
    };

    std::optional<std::int64_t> result;
    const std::size_t limit = cmdline.size() - flag_name.size();
    for (std::size_t i = 0; i <= limit; ++i) {
        if (i > 0 && !is_ascii_space(cmdline[i - 1])) {
            continue;
        }
        bool matched = true;
        for (std::size_t j = 0; j < flag_name.size(); ++j) {
            if (!eq_ci(cmdline[i + j], flag_name[j])) {
                matched = false;
                break;
            }
        }
        if (!matched) {
            continue;
        }
        std::size_t pos = i + flag_name.size();
        if (pos >= cmdline.size() || (!is_ascii_space(cmdline[pos]) && cmdline[pos] != '=')) {
            continue;
        }
        while (pos < cmdline.size() && is_ascii_space(cmdline[pos])) ++pos;
        if (pos < cmdline.size() && cmdline[pos] == '=') {
            ++pos;
            while (pos < cmdline.size() && is_ascii_space(cmdline[pos])) ++pos;
        }
        if (pos >= cmdline.size()) {
            continue;
        }
        std::int64_t parsed = 0;
        const auto [ptr, ec] = std::from_chars(cmdline.data() + pos, cmdline.data() + cmdline.size(), parsed);
        if (ec != std::errc{}) {
            continue;
        }
        if (ptr != cmdline.data() + cmdline.size() && !is_ascii_space(*ptr)) {
            continue;
        }
        result = parsed;
    }
    return result;
}

struct PerfSnapshotData {
    std::uint64_t sample_index{0};
    std::string instance_label{"P1"};
    std::uint32_t pid{0};
    std::uint32_t active_players{1};
    double window_seconds{0.0};
    FrametimeStats frametime{};
    double working_set_mb{0.0};
    double private_commit_mb{0.0};
    bool vram_available{false};
    double vram_usage_mb{0.0};
    double vram_budget_mb{0.0};
    double shared_vram_mb{0.0};
    std::string mesh_pool_mb{"default"};
    std::string mesh_pool_env{"unset"};
    std::string texture_pool_mb{"default"};
    ProcessCpuStats cpu{};
    std::uint32_t logical_cores{1};
    std::uint32_t os_thread_count{0};
    std::int32_t job_threads{-1};
    std::string job_max_threads{"default"};
    std::string job_concurrent_threads{"default"};
    std::uint64_t affinity_mask{0};
    std::uint32_t window_width{0};
    std::uint32_t window_height{0};
    std::uint32_t swapchain_width{0};
    std::uint32_t swapchain_height{0};
    std::string graphics_preset{"unknown"};
    std::uint32_t target_fps{60};
    bool auto_optimizer{false};
};

struct PerfSummaryData {
    std::string reason{"session_stop"};
    std::string instance_label{"P1"};
    std::uint32_t pid{0};
    std::uint32_t active_players{1};
    double duration_seconds{0.0};
    std::uint64_t snapshot_count{0};
    FrametimeStats frametime{};
    double working_set_mb{0.0};
    double peak_working_set_mb{0.0};
    double private_commit_mb{0.0};
    double peak_private_commit_mb{0.0};
    bool vram_available{false};
    double vram_usage_mb{0.0};
    double peak_vram_usage_mb{0.0};
    double vram_budget_mb{0.0};
    double shared_vram_mb{0.0};
    std::string mesh_pool_mb{"default"};
    std::string mesh_pool_env{"unset"};
    std::string texture_pool_mb{"default"};
    double avg_cpu_percent{0.0};
    std::uint32_t logical_cores{1};
    std::uint32_t os_thread_count{0};
    std::int32_t job_threads{-1};
    std::string job_max_threads{"default"};
    std::string job_concurrent_threads{"default"};
    std::uint64_t affinity_mask{0};
    std::uint32_t window_width{0};
    std::uint32_t window_height{0};
    std::uint32_t swapchain_width{0};
    std::uint32_t swapchain_height{0};
    std::string graphics_preset{"unknown"};
    std::uint32_t target_fps{60};
    bool auto_optimizer{false};
};

inline std::string format_perf_snapshot_line(const PerfSnapshotData& d) {
    const std::string vram_mb = d.vram_available ? std::format("{:.1f}", d.vram_usage_mb) : std::string("na");
    const std::string vram_budget_mb = d.vram_available ? std::format("{:.1f}", d.vram_budget_mb) : std::string("na");
    const std::string shared_vram_mb = d.vram_available ? std::format("{:.1f}", d.shared_vram_mb) : std::string("na");
    const std::string job_threads = (d.job_threads >= 0) ? std::to_string(d.job_threads) : std::string("na");

    return std::format(
        "[Splitscreen Perf] sample={} instance={} pid={} players={} window_s={:.2f} "
        "frames={} avg_fps={:.1f} low1_fps={:.1f} mean_ms={:.2f} low1_ms={:.2f} max_ms={:.2f} "
        "ws_mb={:.1f} commit_mb={:.1f} vram_mb={} vram_budget_mb={} shared_vram_mb={} "
        "mesh_pool_mb={} mesh_env={} tex_pool_mb={} "
        "cpu_pct={:.1f} cpu_cores={:.2f}/{} threads={} job_threads={} job_max={} job_conc={} affinity={:#x} "
        "window={}x{} swapchain={}x{} preset={} target_fps={} auto_opt={}",
        d.sample_index,
        sanitize_perf_token(d.instance_label, "P1"),
        d.pid,
        d.active_players,
        d.window_seconds,
        d.frametime.sample_count,
        d.frametime.avg_fps,
        d.frametime.low_1pct_fps,
        d.frametime.mean_ms,
        d.frametime.low_1pct_ms,
        d.frametime.max_ms,
        d.working_set_mb,
        d.private_commit_mb,
        vram_mb,
        vram_budget_mb,
        shared_vram_mb,
        sanitize_perf_token(d.mesh_pool_mb, "default"),
        sanitize_perf_token(d.mesh_pool_env, "unset"),
        sanitize_perf_token(d.texture_pool_mb, "default"),
        d.cpu.total_cpu_percent,
        d.cpu.cores_used,
        d.logical_cores,
        d.os_thread_count,
        job_threads,
        sanitize_perf_token(d.job_max_threads, "default"),
        sanitize_perf_token(d.job_concurrent_threads, "default"),
        d.affinity_mask,
        d.window_width,
        d.window_height,
        d.swapchain_width,
        d.swapchain_height,
        sanitize_perf_token(d.graphics_preset, "unknown"),
        d.target_fps,
        d.auto_optimizer ? "on" : "off");
}

inline std::string format_perf_summary_line(const PerfSummaryData& d) {
    const std::string vram_mb = d.vram_available ? std::format("{:.1f}", d.vram_usage_mb) : std::string("na");
    const std::string peak_vram_mb = d.vram_available ? std::format("{:.1f}", d.peak_vram_usage_mb) : std::string("na");
    const std::string vram_budget_mb = d.vram_available ? std::format("{:.1f}", d.vram_budget_mb) : std::string("na");
    const std::string shared_vram_mb = d.vram_available ? std::format("{:.1f}", d.shared_vram_mb) : std::string("na");
    const std::string job_threads = (d.job_threads >= 0) ? std::to_string(d.job_threads) : std::string("na");

    return std::format(
        "[Splitscreen Perf Summary] reason={} instance={} pid={} players={} duration_s={:.2f} samples={} "
        "frames={} avg_fps={:.1f} low1_fps={:.1f} mean_ms={:.2f} low1_ms={:.2f} max_ms={:.2f} "
        "ws_mb={:.1f} peak_ws_mb={:.1f} commit_mb={:.1f} peak_commit_mb={:.1f} "
        "vram_mb={} peak_vram_mb={} vram_budget_mb={} shared_vram_mb={} "
        "mesh_pool_mb={} mesh_env={} tex_pool_mb={} "
        "avg_cpu_pct={:.1f} cores={} threads={} job_threads={} job_max={} job_conc={} affinity={:#x} "
        "window={}x{} swapchain={}x{} preset={} target_fps={} auto_opt={}",
        sanitize_perf_token(d.reason, "session_stop"),
        sanitize_perf_token(d.instance_label, "P1"),
        d.pid,
        d.active_players,
        d.duration_seconds,
        d.snapshot_count,
        d.frametime.sample_count,
        d.frametime.avg_fps,
        d.frametime.low_1pct_fps,
        d.frametime.mean_ms,
        d.frametime.low_1pct_ms,
        d.frametime.max_ms,
        d.working_set_mb,
        d.peak_working_set_mb,
        d.private_commit_mb,
        d.peak_private_commit_mb,
        vram_mb,
        peak_vram_mb,
        vram_budget_mb,
        shared_vram_mb,
        sanitize_perf_token(d.mesh_pool_mb, "default"),
        sanitize_perf_token(d.mesh_pool_env, "unset"),
        sanitize_perf_token(d.texture_pool_mb, "default"),
        d.avg_cpu_percent,
        d.logical_cores,
        d.os_thread_count,
        job_threads,
        sanitize_perf_token(d.job_max_threads, "default"),
        sanitize_perf_token(d.job_concurrent_threads, "default"),
        d.affinity_mask,
        d.window_width,
        d.window_height,
        d.swapchain_width,
        d.swapchain_height,
        sanitize_perf_token(d.graphics_preset, "unknown"),
        d.target_fps,
        d.auto_optimizer ? "on" : "off");
}

} // namespace dingosdk::splitscreen
