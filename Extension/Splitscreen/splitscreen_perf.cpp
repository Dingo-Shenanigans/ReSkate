#include "splitscreen_internal.h"
#include "splitscreen_perf_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/job_system.h"
#include "Extension/Settings/named_settings.h"

#include <Windows.h>
#include <Psapi.h>
#include <TlHelp32.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dingosdk::splitscreen {
namespace detail {
namespace {

struct EngineTelemetryInfo {
    std::string mesh_pool_mb{"default"};
    std::string mesh_pool_env{"unset"};
    std::string texture_pool_mb{"default"};
    std::int32_t job_threads{-1};
    std::string job_max_threads{"default"};
    std::string job_concurrent_threads{"default"};
};

struct CliTelemetryFlags {
    std::optional<std::int64_t> job_max;
    std::optional<std::int64_t> job_conc;
    std::optional<std::int64_t> thread_max;
    std::optional<std::int64_t> thread_proc;
    std::optional<std::int64_t> tex_pool_kb;
    std::optional<std::int64_t> tex_pool_mb;
    std::optional<std::int64_t> render_tex_budget_mb;
};

struct MemoryInfo {
    double working_set_mb{0.0};
    double private_commit_mb{0.0};
};

struct VramInfo {
    bool available{false};
    double usage_mb{0.0};
    double budget_mb{0.0};
    double shared_usage_mb{0.0};
};

struct ProcessTimesInfo {
    std::uint64_t proc_100ns{0};
    std::uint64_t wall_100ns{0};
};

struct PerfState {
    std::mutex mutex;
    bool session_active{false};
    std::uint64_t session_start_ms{0};
    std::uint64_t window_start_ms{0};
    std::uint64_t snapshot_count{0};
    std::uint64_t last_present_ns{0};
    std::uint64_t session_start_proc_100ns{0};
    std::uint64_t session_start_wall_100ns{0};
    std::uint64_t prev_proc_100ns{0};
    std::uint64_t prev_wall_100ns{0};
    double peak_working_set_mb{0.0};
    double peak_private_commit_mb{0.0};
    double peak_vram_usage_mb{0.0};
    std::uint32_t cached_window_width{0};
    std::uint32_t cached_window_height{0};
    std::vector<float> window_samples;
    SessionFrametimeTracker session_tracker;
    PerfContextSnapshot last_ctx{};
    EngineTelemetryInfo cached_engine{};
};

PerfState& perf_state() noexcept {
    static PerfState instance;
    return instance;
}

std::atomic<std::uint32_t> g_swapchain_width{0};
std::atomic<std::uint32_t> g_swapchain_height{0};

std::uint64_t filetime_to_u64(const FILETIME& ft) noexcept {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

CliTelemetryFlags parse_cli_flags() noexcept {
    CliTelemetryFlags flags{};
    try {
        const wchar_t* raw_cmd = GetCommandLineW();
        if (!raw_cmd) return flags;
        const std::string cmd = path_utf8(std::wstring_view(raw_cmd));
        flags.job_max = parse_cli_int_flag(cmd, "-JobManager.MaxWorkerThreads");
        flags.job_conc = parse_cli_int_flag(cmd, "-JobManager.ConcurrentWorkerThreadCount");
        flags.thread_max = parse_cli_int_flag(cmd, "-Thread.MaxProcessorCount");
        flags.thread_proc = parse_cli_int_flag(cmd, "-Thread.ProcessorCount");
        flags.tex_pool_kb = parse_cli_int_flag(cmd, "-TextureStreaming.PoolSize");
        flags.tex_pool_mb = parse_cli_int_flag(cmd, "-TextureStreaming.PoolSizeMB");
        flags.render_tex_budget_mb = parse_cli_int_flag(cmd, "-RenderDevice.TextureStreamingMemoryBudgetMB");
    } catch (...) {}
    return flags;
}

const CliTelemetryFlags& cached_cli_flags() noexcept {
    static const CliTelemetryFlags flags = parse_cli_flags();
    return flags;
}

EngineTelemetryInfo query_engine_telemetry(std::uintptr_t base) noexcept {
    EngineTelemetryInfo info{};
    const auto& cli = cached_cli_flags();

    try {
        wchar_t env_buf[64]{};
        const DWORD env_len = GetEnvironmentVariableW(L"RESKATE_MESH_POOL_MB", env_buf, 64);
        if (env_len > 0 && env_len < 64) {
            info.mesh_pool_env = sanitize_perf_token(path_utf8(std::wstring_view(env_buf, env_len)), "unset");
        }
    } catch (...) {}

    // Live named_setting_value must only be queried from the game update thread (perf_tick).
    try {
        if (const auto ms = named_setting_value("MeshStreaming.PoolSize")) {
            if (const auto kb = parse_uint_prefix(*ms); kb && *kb > 0) {
                info.mesh_pool_mb = std::to_string(*kb / 1024);
            } else {
                info.mesh_pool_mb = sanitize_perf_token(*ms, "default");
            }
        } else if (info.mesh_pool_env != "unset") {
            info.mesh_pool_mb = info.mesh_pool_env;
        }
    } catch (...) {}

    try {
        if (const auto ts2 = named_setting_value("TextureStreaming.PoolSize")) {
            if (const auto kb = parse_uint_prefix(*ts2); kb && *kb >= 8192u) {
                info.texture_pool_mb = std::to_string(*kb / 1024u);
            } else {
                info.texture_pool_mb = sanitize_perf_token(*ts2, "default");
            }
        } else if (const auto ts = named_setting_value("TextureStreaming.PoolSizeMB")) {
            info.texture_pool_mb = sanitize_perf_token(*ts, "default");
        } else if (const auto ts3 = named_setting_value("RenderDevice.TextureStreamingMemoryBudgetMB")) {
            info.texture_pool_mb = sanitize_perf_token(*ts3, "default");
        } else if (cli.tex_pool_kb.has_value() && *cli.tex_pool_kb > 0) {
            const auto v = *cli.tex_pool_kb;
            info.texture_pool_mb = std::to_string(v >= 8192 ? (v / 1024) : v);
        } else if (cli.tex_pool_mb.has_value()) {
            info.texture_pool_mb = std::to_string(*cli.tex_pool_mb);
        } else if (cli.render_tex_budget_mb.has_value()) {
            info.texture_pool_mb = std::to_string(*cli.render_tex_budget_mb);
        }
    } catch (...) {}

    if (base) {
        int jt = 0;
        if (memory::peek(base + addr::job_system::thread_count, jt) && jt > 0 && jt <= 64) {
            info.job_threads = static_cast<std::int32_t>(jt);
        }
    }

    try {
        if (const auto tm = named_setting_value("Thread.MaxProcessorCount")) {
            info.job_max_threads = sanitize_perf_token(*tm, "default");
        } else if (const auto jm = named_setting_value("JobManager.MaxWorkerThreads")) {
            info.job_max_threads = sanitize_perf_token(*jm, "default");
        } else if (cli.thread_max.has_value()) {
            info.job_max_threads = std::to_string(*cli.thread_max);
        } else if (cli.job_max.has_value()) {
            info.job_max_threads = std::to_string(*cli.job_max);
        }

        if (const auto tp = named_setting_value("Thread.ProcessorCount")) {
            info.job_concurrent_threads = sanitize_perf_token(*tp, "default");
        } else if (const auto jc = named_setting_value("JobManager.ConcurrentWorkerThreadCount")) {
            info.job_concurrent_threads = sanitize_perf_token(*jc, "default");
        } else if (cli.thread_proc.has_value()) {
            info.job_concurrent_threads = std::to_string(*cli.thread_proc);
        } else if (cli.job_conc.has_value()) {
            info.job_concurrent_threads = std::to_string(*cli.job_conc);
        }
    } catch (...) {}

    return info;
}

MemoryInfo query_process_memory() noexcept {
    MemoryInfo mem{};
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        constexpr double kBytesPerMb = 1024.0 * 1024.0;
        mem.working_set_mb = static_cast<double>(pmc.WorkingSetSize) / kBytesPerMb;
        mem.private_commit_mb = static_cast<double>(pmc.PrivateUsage) / kBytesPerMb;
    }
    return mem;
}

VramInfo query_dxgi_local_vram() noexcept {
    VramInfo out{};
    const HMODULE dxgi_mod = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi_mod) return out;

    using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
#pragma warning(push)
#pragma warning(disable: 4191)
    const auto create_factory = reinterpret_cast<PFN_CreateDXGIFactory1>(
        GetProcAddress(dxgi_mod, "CreateDXGIFactory1"));
#pragma warning(pop)
    if (!create_factory) return out;

    IDXGIFactory1* factory = nullptr;
    if (FAILED(create_factory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
        return out;
    }

    std::uint64_t best_dedicated = 0;
    std::uint64_t best_usage = 0;
    bool found_usage = false;
    constexpr double kBytesPerMb = 1024.0 * 1024.0;

    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        if (!adapter) continue;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            IDXGIAdapter3* adapter3 = nullptr;
            if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3) {
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                    const bool has_usage = info.CurrentUsage > 0;
                    const bool better =
                        (has_usage && (!found_usage || info.CurrentUsage > best_usage)) ||
                        (!found_usage && !has_usage && info.Budget > 0 && desc.DedicatedVideoMemory > best_dedicated);
                    if (better) {
                        found_usage = has_usage;
                        best_usage = info.CurrentUsage;
                        best_dedicated = desc.DedicatedVideoMemory;
                        out.available = true;
                        out.usage_mb = static_cast<double>(info.CurrentUsage) / kBytesPerMb;
                        out.budget_mb = static_cast<double>(info.Budget) / kBytesPerMb;
                        DXGI_QUERY_VIDEO_MEMORY_INFO non_local{};
                        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local))) {
                            out.shared_usage_mb = static_cast<double>(non_local.CurrentUsage) / kBytesPerMb;
                        } else {
                            out.shared_usage_mb = 0.0;
                        }
                    }
                }
                adapter3->Release();
            }
        }
        adapter->Release();
        adapter = nullptr;
    }

    factory->Release();
    return out;
}

ProcessTimesInfo query_process_times() noexcept {
    ProcessTimesInfo info{};
    FILETIME wall_ft{};
    GetSystemTimePreciseAsFileTime(&wall_ft);
    info.wall_100ns = filetime_to_u64(wall_ft);

    FILETIME created_ft{}, exited_ft{}, kernel_ft{}, user_ft{};
    if (GetProcessTimes(GetCurrentProcess(), &created_ft, &exited_ft, &kernel_ft, &user_ft)) {
        info.proc_100ns = filetime_to_u64(kernel_ft) + filetime_to_u64(user_ft);
    }
    return info;
}

std::uint32_t query_logical_core_count() noexcept {
    DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (count == 0) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        count = si.dwNumberOfProcessors;
    }
    return (count > 0) ? static_cast<std::uint32_t>(count) : 1u;
}

std::uint32_t query_os_thread_count() noexcept {
    std::uint32_t count = 0;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        const DWORD self_pid = GetCurrentProcessId();
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            if (pe.th32ProcessID == self_pid) {
                count = static_cast<std::uint32_t>(pe.cntThreads);
                break;
            }
        }
        CloseHandle(snap);
    }
    return count;
}

std::uint64_t query_process_affinity_mask() noexcept {
    DWORD_PTR proc_mask = 0;
    DWORD_PTR sys_mask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask)) {
        return static_cast<std::uint64_t>(proc_mask);
    }
    return 0;
}

std::pair<std::uint32_t, std::uint32_t> query_window_dimensions(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return {0, 0};
    RECT rc{};
    if (GetClientRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
        return {static_cast<std::uint32_t>(rc.right - rc.left), static_cast<std::uint32_t>(rc.bottom - rc.top)};
    }
    if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
        return {static_cast<std::uint32_t>(rc.right - rc.left), static_cast<std::uint32_t>(rc.bottom - rc.top)};
    }
    return {0, 0};
}

} // namespace

void perf_tick(const PerfContextSnapshot& snap) noexcept {
    if (!g_verbose_logging.load(std::memory_order_relaxed)) {
        perf_emit_summary("verbose_disabled", false);
        return;
    }

    const std::uint64_t now_ms = current_time_ms();
    bool need_start = false;
    bool player_count_changed = false;

    {
        auto& ps = perf_state();
        std::lock_guard lock(ps.mutex);
        if (!ps.session_active) {
            need_start = true;
        } else if (snap.active_players != ps.last_ctx.active_players) {
            player_count_changed = true;
        }
    }

    if (player_count_changed) {
        perf_emit_summary("player_count_change", false);
        need_start = true;
    }

    if (need_start) {
        const EngineTelemetryInfo engine_info = query_engine_telemetry(snap.base);
        const ProcessTimesInfo times = query_process_times();
        auto& ps = perf_state();
        std::lock_guard lock(ps.mutex);
        if (!ps.session_active) {
            ps.session_active = true;
            ps.session_start_ms = now_ms;
            ps.window_start_ms = now_ms;
            ps.snapshot_count = 0;
            ps.session_tracker.reset(false);
            ps.window_samples.clear();
            if (ps.window_samples.capacity() < 512) {
                ps.window_samples.reserve(512);
            }
            ps.last_present_ns = 0;
            ps.session_start_proc_100ns = times.proc_100ns;
            ps.session_start_wall_100ns = times.wall_100ns;
            ps.prev_proc_100ns = times.proc_100ns;
            ps.prev_wall_100ns = times.wall_100ns;
            ps.peak_working_set_mb = 0.0;
            ps.peak_private_commit_mb = 0.0;
            ps.peak_vram_usage_mb = 0.0;
            ps.cached_window_width = 0;
            ps.cached_window_height = 0;
            ps.last_ctx = snap;
            ps.cached_engine = engine_info;
        }
        return;
    }

    std::vector<float> window_batch;
    double window_sec = 0.0;
    std::uint64_t sample_index = 0;
    std::uint64_t prev_proc = 0;
    std::uint64_t prev_wall = 0;

    {
        auto& ps = perf_state();
        std::lock_guard lock(ps.mutex);
        if (!ps.session_active) {
            return;
        }
        ps.last_ctx = snap;
        if (now_ms <= ps.window_start_ms || (now_ms - ps.window_start_ms) < kPerfReportIntervalMs) {
            return;
        }
        window_sec = static_cast<double>(now_ms - ps.window_start_ms) / 1000.0;
        ps.window_start_ms = now_ms;
        window_batch.swap(ps.window_samples);
        if (ps.window_samples.capacity() < 512) {
            ps.window_samples.reserve(512);
        }
        prev_proc = ps.prev_proc_100ns;
        prev_wall = ps.prev_wall_100ns;
        ++ps.snapshot_count;
        sample_index = ps.snapshot_count;
    }

    const EngineTelemetryInfo engine_info = query_engine_telemetry(snap.base);
    const MemoryInfo mem = query_process_memory();
    const VramInfo vram = query_dxgi_local_vram();
    const ProcessTimesInfo times = query_process_times();
    const std::uint32_t logical_cores = query_logical_core_count();
    const std::uint32_t os_threads = query_os_thread_count();
    const std::uint64_t affinity = query_process_affinity_mask();
    auto [win_w, win_h] = query_window_dimensions(snap.hwnd);

    const FrametimeStats ft = compute_frametime_stats(window_batch);
    const ProcessCpuStats cpu = compute_process_cpu_delta(
        prev_proc, times.proc_100ns, prev_wall, times.wall_100ns, logical_cores);

    {
        auto& ps = perf_state();
        std::lock_guard lock(ps.mutex);
        if (!ps.session_active) {
            return;
        }
        ps.session_tracker.add_batch(window_batch);
        ps.prev_proc_100ns = times.proc_100ns;
        ps.prev_wall_100ns = times.wall_100ns;
        ps.cached_engine = engine_info;
        ps.peak_working_set_mb = (std::max)(ps.peak_working_set_mb, mem.working_set_mb);
        ps.peak_private_commit_mb = (std::max)(ps.peak_private_commit_mb, mem.private_commit_mb);
        if (vram.available) {
            ps.peak_vram_usage_mb = (std::max)(ps.peak_vram_usage_mb, vram.usage_mb);
        }
        if (win_w > 0 && win_h > 0) {
            ps.cached_window_width = win_w;
            ps.cached_window_height = win_h;
        } else {
            win_w = ps.cached_window_width;
            win_h = ps.cached_window_height;
        }
    }

    try {
        PerfSnapshotData data{};
        data.sample_index = sample_index;
        data.instance_label = format_instance_label(snap.is_guest, snap.guest_slot);
        data.pid = static_cast<std::uint32_t>(GetCurrentProcessId());
        data.active_players = snap.active_players;
        data.window_seconds = window_sec;
        data.frametime = ft;
        data.working_set_mb = mem.working_set_mb;
        data.private_commit_mb = mem.private_commit_mb;
        data.vram_available = vram.available;
        data.vram_usage_mb = vram.usage_mb;
        data.vram_budget_mb = vram.budget_mb;
        data.shared_vram_mb = vram.shared_usage_mb;
        data.mesh_pool_mb = engine_info.mesh_pool_mb;
        data.mesh_pool_env = engine_info.mesh_pool_env;
        data.texture_pool_mb = engine_info.texture_pool_mb;
        data.cpu = cpu;
        data.logical_cores = logical_cores;
        data.os_thread_count = os_threads;
        data.job_threads = engine_info.job_threads;
        data.job_max_threads = engine_info.job_max_threads;
        data.job_concurrent_threads = engine_info.job_concurrent_threads;
        data.affinity_mask = affinity;
        data.window_width = win_w;
        data.window_height = win_h;
        data.swapchain_width = g_swapchain_width.load(std::memory_order_relaxed);
        data.swapchain_height = g_swapchain_height.load(std::memory_order_relaxed);
        data.graphics_preset = snap.graphics_preset.empty() ? std::string("Low") : snap.graphics_preset;
        data.target_fps = static_cast<std::uint32_t>(parse_target_fps_value(snap.target_framerate));
        data.auto_optimizer = snap.optimize_graphics;

        logging::write(logging::Level::info, logging::Channel::runtime, format_perf_snapshot_line(data));
    } catch (...) {}
}

void perf_on_verbose_toggled(bool enabled) noexcept {
    if (!enabled) {
        perf_emit_summary("verbose_disabled", false);
        return;
    }
    auto& ps = perf_state();
    std::lock_guard lock(ps.mutex);
    ps.last_present_ns = 0;
}

void perf_emit_summary(std::string_view reason, bool flush_log) noexcept {
    bool had_session = false;
    std::uint64_t session_start_ms = 0;
    std::uint64_t snapshot_count = 0;
    std::uint64_t start_proc = 0;
    std::uint64_t start_wall = 0;
    double peak_ws = 0.0;
    double peak_commit = 0.0;
    double peak_vram = 0.0;
    std::uint32_t cached_win_w = 0;
    std::uint32_t cached_win_h = 0;
    PerfContextSnapshot ctx_snap{};
    EngineTelemetryInfo engine_info{};
    FrametimeStats ft{};

    {
        auto& ps = perf_state();
        std::lock_guard lock(ps.mutex);
        if (!ps.session_active) {
            return;
        }
        had_session = true;
        ps.session_active = false;
        ps.session_tracker.add_batch(ps.window_samples);
        ft = ps.session_tracker.compute_stats();
        ps.session_tracker.reset(true);
        std::vector<float>().swap(ps.window_samples);
        ps.last_present_ns = 0;

        session_start_ms = ps.session_start_ms;
        snapshot_count = ps.snapshot_count;
        start_proc = ps.session_start_proc_100ns;
        start_wall = ps.session_start_wall_100ns;
        peak_ws = ps.peak_working_set_mb;
        peak_commit = ps.peak_private_commit_mb;
        peak_vram = ps.peak_vram_usage_mb;
        cached_win_w = ps.cached_window_width;
        cached_win_h = ps.cached_window_height;
        ctx_snap = ps.last_ctx;
        engine_info = ps.cached_engine;
    }

    if (!had_session || (ft.sample_count == 0 && snapshot_count == 0)) {
        return;
    }

    const std::uint64_t now_ms = current_time_ms();
    const double duration_s = (now_ms >= session_start_ms)
        ? static_cast<double>(now_ms - session_start_ms) / 1000.0
        : 0.0;

    const MemoryInfo mem = query_process_memory();
    const VramInfo vram = query_dxgi_local_vram();
    const ProcessTimesInfo times = query_process_times();
    const std::uint32_t logical_cores = query_logical_core_count();
    const std::uint32_t os_threads = query_os_thread_count();
    const std::uint64_t affinity = query_process_affinity_mask();
    auto [win_w, win_h] = query_window_dimensions(ctx_snap.hwnd);
    if (win_w == 0 || win_h == 0) {
        win_w = cached_win_w;
        win_h = cached_win_h;
    }

    const ProcessCpuStats avg_cpu = compute_process_cpu_delta(
        start_proc, times.proc_100ns, start_wall, times.wall_100ns, logical_cores);

    try {
        PerfSummaryData summary{};
        summary.reason = std::string(reason);
        summary.instance_label = format_instance_label(ctx_snap.is_guest, ctx_snap.guest_slot);
        summary.pid = static_cast<std::uint32_t>(GetCurrentProcessId());
        summary.active_players = ctx_snap.active_players;
        summary.duration_seconds = duration_s;
        summary.snapshot_count = snapshot_count;
        summary.frametime = ft;
        summary.working_set_mb = mem.working_set_mb;
        summary.peak_working_set_mb = (std::max)(peak_ws, mem.working_set_mb);
        summary.private_commit_mb = mem.private_commit_mb;
        summary.peak_private_commit_mb = (std::max)(peak_commit, mem.private_commit_mb);
        summary.vram_available = vram.available;
        summary.vram_usage_mb = vram.usage_mb;
        summary.peak_vram_usage_mb = vram.available ? (std::max)(peak_vram, vram.usage_mb) : peak_vram;
        summary.vram_budget_mb = vram.budget_mb;
        summary.shared_vram_mb = vram.shared_usage_mb;
        summary.mesh_pool_mb = engine_info.mesh_pool_mb;
        summary.mesh_pool_env = engine_info.mesh_pool_env;
        summary.texture_pool_mb = engine_info.texture_pool_mb;
        summary.avg_cpu_percent = avg_cpu.total_cpu_percent;
        summary.logical_cores = logical_cores;
        summary.os_thread_count = os_threads;
        summary.job_threads = engine_info.job_threads;
        summary.job_max_threads = engine_info.job_max_threads;
        summary.job_concurrent_threads = engine_info.job_concurrent_threads;
        summary.affinity_mask = affinity;
        summary.window_width = win_w;
        summary.window_height = win_h;
        summary.swapchain_width = g_swapchain_width.load(std::memory_order_relaxed);
        summary.swapchain_height = g_swapchain_height.load(std::memory_order_relaxed);
        summary.graphics_preset = ctx_snap.graphics_preset.empty() ? std::string("Low") : ctx_snap.graphics_preset;
        summary.target_fps = static_cast<std::uint32_t>(parse_target_fps_value(ctx_snap.target_framerate));
        summary.auto_optimizer = ctx_snap.optimize_graphics;

        logging::write(logging::Level::info, logging::Channel::runtime, format_perf_summary_line(summary));
        if (flush_log) {
            logging::flush();
        }
    } catch (...) {}
}

void perf_record_present_timestamp_ns(std::uint64_t now_ns) noexcept {
    if (!g_verbose_logging.load(std::memory_order_relaxed)) {
        return;
    }
    auto& ps = perf_state();
    std::lock_guard lock(ps.mutex);
    if (ps.last_present_ns != 0 && now_ns > ps.last_present_ns) {
        const float dt_ms = static_cast<float>(static_cast<double>(now_ns - ps.last_present_ns) / 1e6);
        if (dt_ms > 0.0f && std::isfinite(dt_ms)) {
            if (ps.window_samples.capacity() < 512) {
                ps.window_samples.reserve(512);
            }
            ps.window_samples.push_back(dt_ms);
        }
    }
    ps.last_present_ns = now_ns;
}

void perf_current_swapchain_size(std::uint32_t& out_w, std::uint32_t& out_h) noexcept {
    out_w = g_swapchain_width.load(std::memory_order_relaxed);
    out_h = g_swapchain_height.load(std::memory_order_relaxed);
}

} // namespace detail

void record_present_frame(std::uint32_t swapchain_width, std::uint32_t swapchain_height) noexcept {
    detail::g_swapchain_width.store(swapchain_width, std::memory_order_relaxed);
    detail::g_swapchain_height.store(swapchain_height, std::memory_order_relaxed);
}

void on_window_closing() noexcept {
    detail::perf_emit_summary("window_close", true);
}

} // namespace dingosdk::splitscreen
