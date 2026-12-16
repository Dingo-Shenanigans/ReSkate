#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "splitscreen_pacer_model.h"
#include "splitscreen_internal.h"
#include "Extension/Boot/offline_steam.h"
#include "splitscreen_scaling_model.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Extension/Rendering/graphics_labels.h"
#include <filesystem>
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Extension/Settings/named_settings.h"
#include "Extension/Scripting/lua_startup.h"
#include "Extension/UI/Overlay/overlay.h"

#include <cstdlib>
#include "Extension/UI/Overlay/input_capture.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/World/loading_screen.h"

#include <Windows.h>
#include <XInput.h>

#ifndef PROCESS_POWER_THROTTLING_CURRENT_VERSION
typedef struct _PROCESS_POWER_THROTTLING_STATE {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
} PROCESS_POWER_THROTTLING_STATE, *PPROCESS_POWER_THROTTLING_STATE;
#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace dingosdk::splitscreen {
using namespace detail;

bool init(std::uintptr_t base) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.initialized) return true;

    c.base = base;
    parse_command_line(c);

    // Disable Windows EcoQoS / Power Throttling for foreground-equivalent background execution
    using PFN_SetProcessInformation = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
        auto pfn = reinterpret_cast<PFN_SetProcessInformation>(GetProcAddress(k32, "SetProcessInformation"));
        if (pfn) {
            PROCESS_POWER_THROTTLING_STATE throttling{};
            throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
            throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
            throttling.StateMask = 0;
            pfn(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
        }
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (c.is_guest) {
        const auto read_env_dim = [](const wchar_t* name) noexcept -> int {
            wchar_t buf[32]{};
            const DWORD len = GetEnvironmentVariableW(name, buf, 32);
            if (len == 0 || len >= 32) return 0;
            const unsigned long v = std::wcstoul(buf, nullptr, 10);
            return (v > 0 && v <= 16384UL) ? static_cast<int>(v) : 0;
        };
        const int init_w = read_env_dim(L"RESKATE_WINDOW_WIDTH");
        const int init_h = read_env_dim(L"RESKATE_WINDOW_HEIGHT");
        if (init_w > 0 && init_h > 0) {
            c.last_applied_guest_w = init_w;
            c.last_applied_guest_h = init_h;
        }
        partition_cpu(true);
    }

    // If host process, set up Win32 Job Object for clean process containment (Decision 39)
    if (!c.is_guest) {
        c.job_object = create_child_job_object();

        // Reset ReSkate_Guest.log once per Host launch so guest logs stay scoped
        // to the current session rather than growing unboundedly across runs.
        try {
            const auto log_status = logging::status();
            if (!log_status.directory.empty()) {
                const auto guest_log = log_status.directory / L"ReSkate_Guest.log";
                const HANDLE reset = CreateFileW(
                    guest_log.c_str(),
                    GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr,
                    CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL,
                    nullptr);
                if (reset != INVALID_HANDLE_VALUE) {
                    CloseHandle(reset);
                }
            }
        } catch (...) {}
    }

    // Initialize IPC shared memory block (Slice 1.8 refinement, Decision 56)
    if (!c.is_guest) {
        const auto ss_state = get_splitscreen_graphics_state();
        c.graphics_preset = ss_state.preset;
        c.target_framerate = ss_state.target_framerate;
        c.options_str = ss_state.options_str;
        c.monitor_hdr = ss_state.monitor_hdr;
        c.hdr_initialized = true;
        c.host_monitor_index = static_cast<std::uint32_t>(get_window_monitor_index(c.host_window));
        c.p1_monitor = c.host_monitor_index;
        const auto resolved_mons = ensure_distinct_monitors_for_layout(
            c.p1_monitor, c.p2_monitor, static_cast<std::uint32_t>(enumerate_monitors().size()), c.layout);
        c.p1_monitor = resolved_mons.p1_monitor;
        c.p2_monitor = resolved_mons.p2_monitor;
        c.show_fps = ss_state.show_fps;
        g_show_fps.store(c.show_fps, std::memory_order_relaxed);

        c.ipc_file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SplitscreenIPCState), L"Local\\ReSkateSplitscreenIPC");
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
            if (c.ipc_state) {
                c.ipc_state->magic = 0x53504C54;
                c.ipc_state->version = 1;
                c.ipc_state->sequence = 1;
                strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
                strncpy_s(c.ipc_state->target_framerate, c.target_framerate.c_str(), sizeof(c.ipc_state->target_framerate) - 1);
                strncpy_s(c.ipc_state->options_str, c.options_str.c_str(), sizeof(c.ipc_state->options_str) - 1);
                c.ipc_state->optimize_graphics = c.optimize_graphics;
                for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                    c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
                    c.ipc_state->monitor_layouts[m] = c.monitor_layouts[m];
                }
                c.ipc_state->host_monitor_index = c.host_monitor_index;
                c.ipc_state->p1_monitor = c.p1_monitor;
                c.ipc_state->p2_monitor = c.p2_monitor;
                c.ipc_state->p3_monitor = c.p3_monitor;
                c.ipc_state->p4_monitor = c.p4_monitor;
                c.ipc_state->show_fps = c.show_fps;
                c.ipc_state->layout = c.layout;
                c.ipc_state->preserve_aspect_ratio = false;
                c.ipc_state->audio_mode = c.audio_mode;
                c.ipc_state->audio_inverted = c.audio_inverted;
                c.ipc_state->master_volume = 1.0f;
                c.ipc_state->verbose_logging = c.verbose_logging;
                LARGE_INTEGER pacer_epoch{};
                QueryPerformanceCounter(&pacer_epoch);
                c.ipc_state->pacer_epoch_qpc = pacer_epoch.QuadPart;
                g_pacer_epoch_qpc.store(pacer_epoch.QuadPart, std::memory_order_relaxed);
                log_verbose("[Splitscreen] [Host] IPC mapped and initialized: seq={}, Preset='{}', TargetFPS='{}'",
                    c.ipc_state->sequence, c.ipc_state->graphics_preset, c.ipc_state->target_framerate);
            }
        }
    } else {
        c.ipc_file = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ReSkateSplitscreenIPC");
        if (!c.ipc_file) {
            c.ipc_file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SplitscreenIPCState), L"Local\\ReSkateSplitscreenIPC");
        }
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
            if (c.ipc_state && c.ipc_state->magic == 0x53504C54) {
                c.last_ipc_sequence = c.ipc_state->sequence;
                c.graphics_preset = c.ipc_state->graphics_preset;
                c.target_framerate = c.ipc_state->target_framerate;
                c.options_str = c.ipc_state->options_str;
                c.optimize_graphics = c.ipc_state->optimize_graphics;
                for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                    c.monitor_hdr[m] = c.ipc_state->monitor_hdr[m];
                    c.monitor_layouts[m] = c.ipc_state->monitor_layouts[m];
                }
                c.host_monitor_index = c.ipc_state->host_monitor_index;
                c.layout = c.ipc_state->layout;
                c.p1_monitor = c.ipc_state->p1_monitor;
                c.p2_monitor = (c.layout == Layout::multi_monitor) ? c.ipc_state->p2_monitor : c.p1_monitor;
                c.p3_monitor = (c.layout == Layout::multi_monitor) ? c.ipc_state->p3_monitor : c.p1_monitor;
                c.p4_monitor = (c.layout == Layout::multi_monitor) ? c.ipc_state->p4_monitor : c.p1_monitor;
                c.hdr_initialized = true;
                c.show_fps = c.ipc_state->show_fps;
                c.preserve_aspect_ratio = false;
                c.verbose_logging = c.verbose_logging || c.ipc_state->verbose_logging;
                g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                c.pending_preset_update.store(true, std::memory_order_relaxed);
                c.pending_fps_update.store(true, std::memory_order_relaxed);
                log_verbose("[Splitscreen] [Guest] Initialized from IPC: seq={}, Preset='{}', TargetFPS='{}', ShowFPS={}",
                    c.last_ipc_sequence, c.graphics_preset, c.target_framerate, c.show_fps ? "true" : "false");
            }
        }
    }

    install_focus_hooks();

    c.initialized = true;
    sync_atomics(c);

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Initialized multi-instance splitscreen service (role: {}, slot: {}, pad: {}, layout: {}, verbose: {})",
        c.is_guest ? "Guest" : "Host", c.guest_slot, c.is_guest ? c.guest_pad_slot : c.p1_pad, layout_name(c.layout),
        c.verbose_logging ? "true" : "false");
    logging::log(logging::Level::info, logging::Channel::input,
        "[Splitscreen] Instance {}: Mapping virtual pad 0 -> physical pad {}",
        c.is_guest ? 2 : 1, c.is_guest ? c.guest_pad_slot : c.p1_pad);
    if (c.verbose_logging) {
        const wchar_t* cmd_dbg = GetCommandLineW();
        std::string cmd_str = cmd_dbg ? path_utf8(cmd_dbg) : std::string("null");
        log_verbose("[Splitscreen] [Verbose] Initialized with command line: {}", cmd_str);
    }

    return true;
}

void tick([[maybe_unused]] std::uintptr_t base, [[maybe_unused]] std::uintptr_t client, [[maybe_unused]] bool ready, bool skater_live) noexcept {
    if (!original_get_foreground_window) {
        install_focus_hooks();
    }
    if (!g_is_guest.load(std::memory_order_relaxed)) {
        poll_host_xinput_authoritative();
    }
    std::uint32_t spawn_target_slot = 0;
    std::uint32_t spawn_target_pad = 0;
    bool do_restore_host = false;
    bool do_tile_windows = false;
    bool do_check_z_order = false;
    HWND guest_retile_wnd = nullptr;
    bool guest_retile_dirty_style = false;
    RECT guest_target_r{};
    bool guest_apply_res = false;
    int guest_res_w = 0;
    int guest_res_h = 0;
    struct SnapItem {
        HWND wnd{nullptr};
        bool dirty_style{false};
        RECT rect{};
    };
    std::vector<SnapItem> snap_items;
    HWND snap_host_wnd = nullptr;
    bool snap_host_dirty_style = false;
    RECT snap_host_rect{};
    bool verbose_changed = false;
    bool new_verbose_val = false;
    bool scaling_is_guest = false;
    std::uint32_t scaling_active_players = 1;
    bool do_check_stuck_loading_screen = false;
    bool do_perf_tick = false;
    PerfContextSnapshot perf_snap{};
    SplitscreenIPCState* eq_ipc = nullptr;
    std::uint32_t eq_slot = 0;
    std::array<bool, 4> eq_active_slots{true, false, false, false};
    std::string eq_target_fps;
    std::vector<std::uint32_t> requested_dropout_slots;

    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        if (!c.initialized) return;

        c.tick_thread_id = GetCurrentThreadId();
        ++c.tick_count;

        static bool s_was_skater_live = false;
        static std::uint64_t s_skater_live_since_ms = 0;
        static std::uint64_t s_last_stuck_loadscreen_check_ms = 0;
        const bool world_live = ready && skater_live;
        const bool became_live = !s_was_skater_live && world_live;
        s_was_skater_live = world_live;
        if (became_live) {
            s_skater_live_since_ms = GetTickCount64();
            s_last_stuck_loadscreen_check_ms = 0;
        } else if (!world_live) {
            s_skater_live_since_ms = 0;
            s_last_stuck_loadscreen_check_ms = 0;
        } else {
            const std::uint64_t check_now_ms = GetTickCount64();
            if (should_check_stuck_loading_screen(
                    is_splitscreen_active_ctx(c), world_live, check_now_ms,
                    s_skater_live_since_ms, s_last_stuck_loadscreen_check_ms)) {
                s_last_stuck_loadscreen_check_ms = check_now_ms;
                do_check_stuck_loading_screen = true;
            }
        }

        // Self-heal DX12 swapchain aspect ratio drift (e.g. Frostbite recreating the swapchain
        // at full monitor resolution after a map switch or TierManager graphics rebuild), waiting
        // until 2s AFTER Local skater entity available so we never interrupt Frostbite's loading
        // screen dismissal or Park manager wait.
        static std::uint64_t s_last_swapchain_drift_fix_ms = 0;
        const bool has_applied_tile = c.is_guest
            ? (c.last_applied_guest_w > 0 && c.last_applied_guest_h > 0)
            : ((c.windows_tiled || active_guest_count(c) > 0) && c.last_applied_host_w > 0 && c.last_applied_host_h > 0);
        if (has_applied_tile && is_splitscreen_active_ctx(c)) {
            std::uint32_t sc_w = 0;
            std::uint32_t sc_h = 0;
            detail::perf_current_swapchain_size(sc_w, sc_h);
            const std::uint32_t target_w = static_cast<std::uint32_t>(
                c.is_guest ? c.last_applied_guest_w : c.last_applied_host_w);
            const std::uint32_t target_h = static_cast<std::uint32_t>(
                c.is_guest ? c.last_applied_guest_h : c.last_applied_host_h);
            const std::uint64_t now_ms = GetTickCount64();
            if (should_reapply_display_for_swapchain_drift(
                    true, world_live, target_w, target_h, sc_w, sc_h, now_ms, s_last_swapchain_drift_fix_ms,
                    2000u, s_skater_live_since_ms, 2000u)) {
                s_last_swapchain_drift_fix_ms = now_ms;
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] Swapchain drift detected ({}x{} != expected {}x{}); re-applying tiled display resolution.",
                    sc_w, sc_h, target_w, target_h);
                if (c.is_guest) {
                    c.last_applied_guest_w = 0;
                    c.last_applied_guest_h = 0;
                } else {
                    c.last_applied_host_w = 0;
                    c.last_applied_host_h = 0;
                    c.pending_tile_windows.store(true, std::memory_order_relaxed);
                }
            }
        }

        // Guest process operation
        if (c.is_guest) {
            // Check IPC state from Host first so window placement always uses up-to-date layout and monitor indices
            if (!c.ipc_state) {
                if (!c.ipc_file) {
                    c.ipc_file = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ReSkateSplitscreenIPC");
                }
                if (c.ipc_file) {
                    c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
                }
                if (c.ipc_state && c.ipc_state->magic == 0x53504C54) {
                    c.last_ipc_sequence = c.ipc_state->sequence;
                    c.graphics_preset = c.ipc_state->graphics_preset;
                    c.target_framerate = c.ipc_state->target_framerate;
                    c.options_str = c.ipc_state->options_str;
                    c.optimize_graphics = c.ipc_state->optimize_graphics;
                    for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                        c.monitor_hdr[m] = c.ipc_state->monitor_hdr[m];
                    }
                    c.host_monitor_index = c.ipc_state->host_monitor_index;
                    c.hdr_initialized = true;
                    c.show_fps = c.ipc_state->show_fps;
                    c.audio_mode = c.ipc_state->audio_mode;
                    c.audio_inverted = c.ipc_state->audio_inverted;
                    const bool prev_v = c.verbose_logging;
                    c.verbose_logging = c.ipc_state->verbose_logging;
                    if (c.verbose_logging != prev_v) {
                        verbose_changed = true;
                        new_verbose_val = c.verbose_logging;
                    }
                    const std::uint32_t ipc_p2_mon = (c.ipc_state->layout == Layout::multi_monitor)
                        ? c.ipc_state->p2_monitor : c.ipc_state->p1_monitor;
                    const std::uint32_t ipc_p3_mon = (c.ipc_state->layout == Layout::multi_monitor)
                        ? c.ipc_state->p3_monitor : c.ipc_state->p1_monitor;
                    const std::uint32_t ipc_p4_mon = (c.ipc_state->layout == Layout::multi_monitor)
                        ? c.ipc_state->p4_monitor : c.ipc_state->p1_monitor;
                    if (c.layout != c.ipc_state->layout ||
                        c.p1_monitor != c.ipc_state->p1_monitor ||
                        c.p2_monitor != ipc_p2_mon ||
                        c.p3_monitor != ipc_p3_mon ||
                        c.p4_monitor != ipc_p4_mon) {
                        c.layout = c.ipc_state->layout;
                        c.preserve_aspect_ratio = false;
                        c.p1_monitor = c.ipc_state->p1_monitor;
                        c.p2_monitor = ipc_p2_mon;
                        c.p3_monitor = ipc_p3_mon;
                        c.p4_monitor = ipc_p4_mon;
                        c.windows_tiled = false;
                    }
                    if (c.ipc_state->xinput_authoritative) {
                        const std::uint32_t auth_pad = c.ipc_state->player_pads[c.guest_slot];
                        const bool auth_conn = c.ipc_state->player_pad_connected[c.guest_slot];
                        c.guest_pad_slot = auth_conn ? auth_pad : kUnassignedPad;
                    }
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    c.pending_preset_update.store(true, std::memory_order_relaxed);
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                    c.last_active_slots = active_players_mask(c);
                    sync_atomics(c);
                    log_verbose("[Splitscreen] [Guest] IPC initial sync: seq={}, Preset='{}', TargetFPS='{}', ShowFPS={}, PadSlot={}",
                        c.last_ipc_sequence, c.graphics_preset, c.target_framerate, c.show_fps ? "true" : "false", c.guest_pad_slot);
                }
            } else if (c.ipc_state->magic == 0x53504C54) {
                if (c.ipc_state->xinput_authoritative) {
                    const std::uint32_t auth_pad = c.ipc_state->player_pads[c.guest_slot];
                    const bool auth_conn = c.ipc_state->player_pad_connected[c.guest_slot];
                    const std::uint32_t target_slot = auth_conn ? auth_pad : kUnassignedPad;
                    if (c.guest_pad_slot != target_slot) {
                        c.guest_pad_slot = target_slot;
                        sync_atomics(c);
                        log_verbose("[Splitscreen] [Guest] Pad slot updated from IPC: {}", c.guest_pad_slot);
                    }
                }
                if (c.ipc_state->sequence != c.last_ipc_sequence) {
                    log_verbose("[Splitscreen] [Guest] IPC sequence change: {} -> {} (Preset='{}', TargetFPS='{}', ShowFPS={})",
                        c.last_ipc_sequence, c.ipc_state->sequence, c.ipc_state->graphics_preset, c.ipc_state->target_framerate,
                        c.ipc_state->show_fps ? "true" : "false");
                    const auto monitor_for_slot = [](std::uint32_t slot, std::uint32_t p1, std::uint32_t p2, std::uint32_t p3, std::uint32_t p4) noexcept -> std::uint32_t {
                        switch (slot) {
                        case 1u: return p2;
                        case 2u: return p3;
                        case 3u: return p4;
                        default: return p1;
                        }
                    };
                    const std::uint32_t my_old_mon = monitor_for_slot(
                        c.guest_slot, c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor);
                    const std::uint32_t my_new_mon = monitor_for_slot(
                        c.guest_slot, c.ipc_state->p1_monitor, c.ipc_state->p2_monitor, c.ipc_state->p3_monitor, c.ipc_state->p4_monitor);
                    bool hdr_changed = !c.hdr_initialized || (my_old_mon != my_new_mon) ||
                                       (c.layout != c.ipc_state->layout) ||
                                       (c.host_monitor_index != c.ipc_state->host_monitor_index);
                    for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                        if (c.monitor_hdr[m] != c.ipc_state->monitor_hdr[m]) {
                            hdr_changed = true;
                        }
                    }
                    const bool graphics_changed = hdr_changed ||
                        (c.graphics_preset != c.ipc_state->graphics_preset) ||
                        (c.target_framerate != c.ipc_state->target_framerate) ||
                        (c.options_str != c.ipc_state->options_str) ||
                        (c.optimize_graphics != c.ipc_state->optimize_graphics);
                    const bool show_fps_changed = (c.show_fps != c.ipc_state->show_fps);

                    c.last_ipc_sequence = c.ipc_state->sequence;
                    c.graphics_preset = c.ipc_state->graphics_preset;
                    c.target_framerate = c.ipc_state->target_framerate;
                    c.options_str = c.ipc_state->options_str;
                    c.optimize_graphics = c.ipc_state->optimize_graphics;
                    for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                        c.monitor_hdr[m] = c.ipc_state->monitor_hdr[m];
                    }
                    c.host_monitor_index = c.ipc_state->host_monitor_index;
                    c.hdr_initialized = true;
                    c.show_fps = c.ipc_state->show_fps;
                    const auto prev_audio_mode = c.audio_mode;
                    const bool prev_inverted = c.audio_inverted;
                    c.audio_mode = c.ipc_state->audio_mode;
                    c.audio_inverted = c.ipc_state->audio_inverted;
                    const bool prev_v = c.verbose_logging;
                    c.verbose_logging = c.ipc_state->verbose_logging;
                    if (c.verbose_logging != prev_v) {
                        verbose_changed = true;
                        new_verbose_val = c.verbose_logging;
                    }
                    bool mon_layouts_changed = false;
                    for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                        if (c.monitor_layouts[m] != c.ipc_state->monitor_layouts[m]) {
                            c.monitor_layouts[m] = c.ipc_state->monitor_layouts[m];
                            mon_layouts_changed = true;
                        }
                    }
                    if (mon_layouts_changed ||
                        c.layout != c.ipc_state->layout ||
                        c.p1_monitor != c.ipc_state->p1_monitor ||
                        c.p2_monitor != c.ipc_state->p2_monitor ||
                        c.p3_monitor != c.ipc_state->p3_monitor ||
                        c.p4_monitor != c.ipc_state->p4_monitor) {
                        c.layout = c.ipc_state->layout;
                        c.preserve_aspect_ratio = false;
                        c.p1_monitor = c.ipc_state->p1_monitor;
                        c.p2_monitor = c.ipc_state->p2_monitor;
                        c.p3_monitor = c.ipc_state->p3_monitor;
                        c.p4_monitor = c.ipc_state->p4_monitor;
                        c.windows_tiled = false;
                    }
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    if (graphics_changed) {
                        c.pending_preset_update.store(true, std::memory_order_relaxed);
                    }
                    if (show_fps_changed) {
                        c.pending_fps_update.store(true, std::memory_order_relaxed);
                    }
                    sync_atomics(c);
                    const auto cur_active_mask = active_players_mask(c);
                    const bool active_mask_changed = (cur_active_mask != c.last_active_slots);
                    c.last_active_slots = cur_active_mask;
                    if (active_mask_changed) {
                        c.windows_tiled = false;
                    }
                    if (prev_audio_mode != c.audio_mode || prev_inverted != c.audio_inverted || active_mask_changed) {
                        update_audio_routing(c, true);
                    }
                }
            }

            if (!c.windows_tiled || (c.tick_count % 60 == 0)) {
                const HWND my_wnd = find_current_process_window();
                if (my_wnd) {
                    RECT target_r{};
                    const auto monitors = enumerate_monitors();
                    if (!monitors.empty()) {
                        bool active_slots[4]{true, false, false, false};
                        std::uint32_t p_mons[4]{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
                        Layout mon_lays[4]{c.monitor_layouts[0], c.monitor_layouts[1], c.monitor_layouts[2], c.monitor_layouts[3]};
                        if (c.ipc_state) {
                            for (std::size_t s = 0; s < 4; ++s) active_slots[s] = c.ipc_state->active_slots[s];
                            p_mons[0] = c.ipc_state->p1_monitor;
                            p_mons[1] = c.ipc_state->p2_monitor;
                            p_mons[2] = c.ipc_state->p3_monitor;
                            p_mons[3] = c.ipc_state->p4_monitor;
                            for (std::size_t m = 0; m < 4; ++m) mon_lays[m] = c.ipc_state->monitor_layouts[m];
                        }
                        active_slots[c.guest_slot] = true;

                        const auto vps = compute_assigned_viewports_win32(
                            monitors, active_slots, p_mons, c.layout, false, mon_lays);
                        const auto* my_vp = find_viewport_for_slot(vps, c.guest_slot);
                        if (my_vp) {
                            target_r.left = my_vp->global_rect.left;
                            target_r.top = my_vp->global_rect.top;
                            target_r.right = my_vp->global_rect.right;
                            target_r.bottom = my_vp->global_rect.bottom;
                        }
                    }

                    if (target_r.right > target_r.left) {
                        const int target_w = target_r.right - target_r.left;
                        const int target_h = target_r.bottom - target_r.top;
                        if (ready && target_w > 0 && target_h > 0 &&
                            (target_w != c.last_applied_guest_w || target_h != c.last_applied_guest_h)) {
                            guest_apply_res = true;
                            guest_res_w = target_w;
                            guest_res_h = target_h;
                        }
                        RECT cur{};
                        GetWindowRect(my_wnd, &cur);
                        const bool style_dirty = (GetWindowLongPtrW(my_wnd, GWL_STYLE) & WS_CAPTION) != 0 ||
                                                 (GetWindowLongPtrW(my_wnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                        if (!c.windows_tiled || style_dirty ||
                            std::abs(cur.left - target_r.left) > 4 ||
                            std::abs(cur.top - target_r.top) > 4 ||
                            std::abs((cur.right - cur.left) - target_w) > 4 ||
                            std::abs((cur.bottom - cur.top) - target_h) > 4)
                        {
                            guest_retile_wnd = my_wnd;
                            guest_retile_dirty_style = style_dirty || !c.windows_tiled;
                            guest_target_r = target_r;
                            c.windows_tiled = true;
                            sync_atomics(c);
                        }
                    }
                }
            }
            static bool s_guest_was_ready = false;
            if (ready && !s_guest_was_ready) {
                s_guest_was_ready = true;
                c.pending_preset_update.store(true, std::memory_order_relaxed);
                c.pending_fps_update.store(true, std::memory_order_relaxed);
            }
            if (c.pending_preset_update.load(std::memory_order_relaxed) || c.preset_apply_pending) {
                if (apply_profile_container_settings(true)) {
                    c.pending_preset_update.store(false, std::memory_order_relaxed);
                    c.preset_apply_pending = false;
                    c.windows_tiled = false;
                }
            }
            if (c.fps_reapply_ticks > 0) {
                --c.fps_reapply_ticks;
                const std::string& want_fps = c.target_framerate.empty() ? "60 FPS" : c.target_framerate;
                const std::uint32_t fps_int = parse_clamped_target_fps_int(want_fps);
                const char* sim_key = (fps_int < 45u) ? "target_30_sim" : "target_60_sim";
                bool touched_tier = false;
                if (c.fps_reapply_ticks == 2u) {
                    if (read_tier_user_setting("Target Simulation") != sim_key) {
                        touched_tier |= apply_tier_user_setting("Target Simulation", sim_key);
                    }
                    if (read_tier_user_setting("Target Framerate") != "target_uncapped_present_tltr") {
                        touched_tier |= apply_tier_user_setting("Target Framerate", "target_uncapped_present_tltr");
                    }
                }
                const auto cur_freq = named_setting_value("ThreeLaneTimeRegulator.DefaultRenderFrequency");
                if (!cur_freq.has_value() || !float_setting_matches(*cur_freq, 300.0f)) {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "300.0", false);
                }
                if (touched_tier || c.fps_reapply_ticks == 0) {
                    request_scaling_reapply();
                }
            }
            if (c.pending_fps_update.exchange(false)) {
                log_verbose("[Splitscreen] [Guest] Setting PerfOverlay.DrawFps = {}", c.show_fps ? "1" : "0");
                const auto res = change_named_setting("PerfOverlay.DrawFps", c.show_fps ? "1" : "0", false);
                if (res.starts_with("error: ") && !ready) {
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                }
            }

            // Loopback auto-join for Guest (Decision 3)
            if (ready && !multiplayer_session_active()) {
                static std::uint64_t s_last_join_attempt = 0;
                const auto now_ms = current_time_ms();
                if (now_ms - s_last_join_attempt > 1500) {
                    s_last_join_attempt = now_ms;
                    log_verbose("[Splitscreen] [Guest] Attempting loopback join: join 127.0.0.1:25200");
                    const auto join_res = multiplayer::command("join", "127.0.0.1:25200");
                    log_verbose("[Splitscreen] [Guest] Join result: {}", join_res);
                }
            }
        } else {
            // Host process operation:
            if (c.pending_preset_update.load(std::memory_order_relaxed) || c.preset_apply_pending) {
                log_verbose("[Splitscreen] [Host] Consuming pending_preset_update on game tick (active={}, spawning={}, child={})",
                    c.splitscreen_profile_active ? "true" : "false", c.is_spawning.load() ? "true" : "false", c.child_pid);
                if (is_splitscreen_active_ctx(c)) {
                    if (apply_profile_container_settings(true)) {
                        c.pending_preset_update.store(false, std::memory_order_relaxed);
                        c.preset_apply_pending = false;
                        if (c.windows_tiled || c.is_spawning.load() || c.child_process) {
                            do_tile_windows = true;
                        }
                    }
                } else if (c.graphics_overridden) {
                    if (apply_profile_container_settings(false)) {
                        c.pending_preset_update.store(false, std::memory_order_relaxed);
                        c.preset_apply_pending = false;
                    }
                } else {
                    c.pending_preset_update.store(false, std::memory_order_relaxed);
                    c.preset_apply_pending = false;
                }
            }
            if (c.fps_reapply_ticks > 0) {
                --c.fps_reapply_ticks;
                const bool ss_active = is_splitscreen_active_ctx(c);
                const std::string want_fps = ss_active
                    ? (c.target_framerate.empty() ? std::string("60 FPS") : c.target_framerate)
                    : (c.saved_sp_target_framerate.empty() ? std::string("60 FPS") : c.saved_sp_target_framerate);
                const std::uint32_t fps_int = parse_clamped_target_fps_int(want_fps);
                const char* sim_key = (fps_int < 45u) ? "target_30_sim" : "target_60_sim";
                const char* tf_key = ss_active
                    ? "target_uncapped_present_tltr"
                    : ((fps_int < 45u) ? "target_30_present_tltr"
                        : ((fps_int <= 60u) ? "target_60_present_tltr" : "target_uncapped_present_tltr"));
                const char* expected_freq = ss_active
                    ? "300.0"
                    : ((fps_int < 45u) ? "30.0" : ((fps_int <= 60u) ? "60.0" : "300.0"));
                const float expected_hz = ss_active
                    ? 300.0f
                    : ((fps_int < 45u) ? 30.0f : ((fps_int <= 60u) ? 60.0f : 300.0f));
                bool touched_tier = false;
                if (c.fps_reapply_ticks == 2u) {
                    if (read_tier_user_setting("Target Simulation") != sim_key) {
                        touched_tier |= apply_tier_user_setting("Target Simulation", sim_key);
                    }
                    if (read_tier_user_setting("Target Framerate") != tf_key) {
                        touched_tier |= apply_tier_user_setting("Target Framerate", tf_key);
                    }
                }
                const auto cur_freq = named_setting_value("ThreeLaneTimeRegulator.DefaultRenderFrequency");
                if (!cur_freq.has_value() || !float_setting_matches(*cur_freq, expected_hz)) {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", expected_freq, false);
                }
                if (touched_tier || c.fps_reapply_ticks == 0) {
                    request_scaling_reapply();
                }
            }
            if (c.pending_fps_update.exchange(false)) {
                log_verbose("[Splitscreen] [Host] Setting PerfOverlay.DrawFps = {}", c.show_fps ? "1" : "0");
                const auto res = change_named_setting("PerfOverlay.DrawFps", c.show_fps ? "1" : "0", false);
                if (res.starts_with("error: Native settings require the game update thread")) {
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                }
            }
            if (c.pending_restore_host.exchange(false)) {
                do_restore_host = true;
            }
            if (c.pending_tile_windows.exchange(false)) {
                do_tile_windows = true;
            }
            if (c.ipc_state) {
                const std::uint32_t cur_grab_seq = c.ipc_state->grab_sequence;
                if (cur_grab_seq != c.last_seen_grab_sequence) {
                    c.last_seen_grab_sequence = cur_grab_seq;
                    const std::uint32_t grab_id = c.ipc_state->grab_playlist_id;
                    if (grab_id != 0) {
                        apply_music_grab_on_host(grab_id);
                    }
                }
            }
            update_identify_windows(c);
            // 0. Pump message queue for loading placeholder windows if active on this thread
            for (std::size_t s = 0; s < 3; ++s) {
                if (c.banner_windows[s] && IsWindow(c.banner_windows[s])) {
                    MSG msg;
                    while (PeekMessageW(&msg, c.banner_windows[s], 0, 0, PM_REMOVE)) {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                }
            }

            // Check if host splitscreen profile was updated on disk by P1 pause menu
            if (is_splitscreen_active_ctx(c) && c.splitscreen_profile_active && (c.tick_count % 60 == 0)) {
                try {
                    const auto ss_path = splitscreen_profile_container_path();
                    if (!ss_path.empty()) {
                        const auto data_file = ss_path / L"DATA";
                        std::error_code ec;
                        if (std::filesystem::exists(data_file, ec)) {
                            static std::filesystem::file_time_type s_last_write{};
                            const auto cur_write = std::filesystem::last_write_time(data_file, ec);
                            if (!ec) {
                                if (s_last_write == std::filesystem::file_time_type{}) {
                                    s_last_write = cur_write;
                                } else if (cur_write != s_last_write) {
                                    s_last_write = cur_write;
                                    logging::write(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] Host splitscreen profile changed on disk; synchronizing to all active guests");
                                    const auto reskate_root = user_data::root();
                                    for (std::uint32_t s = 1; s <= 3; ++s) {
                                        if (c.guests[s - 1].process || c.guests[s - 1].is_spawning.load(std::memory_order_relaxed)) {
                                            for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                                                const auto guest_account_dir = splitscreen_paths::guest_game_root(reskate_root, static_cast<int>(s)) / L"Skate" / L"data" / L"2" / candidate;
                                                copy_container_directory(ss_path, guest_account_dir);
                                            }
                                        }
                                    }
                                    if (c.ipc_state) {
                                        ++c.ipc_state->sequence;
                                    }
                                }
                            }
                        }
                    }
                } catch (...) {}
            }

            // 1. Collect immediate guest dropout signals requested via IPC and check exited child processes
            if (c.ipc_state) {
                for (std::uint32_t slot = 1u; slot <= 3u; ++slot) {
                    if (c.ipc_state->peer_dropout_requested[slot] != 0u) {
                        c.ipc_state->peer_dropout_requested[slot] = 0u;
                        const auto& g = c.guests[slot - 1u];
                        if (g.process != nullptr || g.is_spawning.load(std::memory_order_relaxed)) {
                            requested_dropout_slots.push_back(slot);
                        }
                    }
                }
            }

            bool any_child_terminated = false;
            for (std::size_t i = 0; i < 3; ++i) {
                if (c.guests[i].process) {
                    DWORD exit_code = 0;
                    if (GetExitCodeProcess(c.guests[i].process, &exit_code) && exit_code != STILL_ACTIVE) {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] Child process for slot {} (PID {}) terminated with code {:#x}", i + 1, c.guests[i].pid, exit_code);
                        CloseHandle(c.guests[i].process);
                        if (c.guests[i].thread) CloseHandle(c.guests[i].thread);
                        c.guests[i].process = nullptr;
                        c.guests[i].thread = nullptr;
                        c.guests[i].pid = 0;
                        c.guests[i].window = nullptr;
                        c.guests[i].is_spawning.store(false);
                        c.guests[i].connected_to_session = false;
                        c.guests[i].initial_teleported = false;
                        any_child_terminated = true;
                    }
                }
            }
            if (any_child_terminated) {
                sync_legacy_child_fields(c);
                c.join_prompt.reset();
                if (c.ipc_state) {
                    c.ipc_state->player_count = static_cast<std::uint32_t>(total_active_players(c));
                    const auto mask = active_players_mask(c);
                    for (std::size_t s = 0; s < 4; ++s) {
                        c.ipc_state->active_slots[s] = mask[s];
                        if (!mask[s]) {
                            c.ipc_state->peer_present_fps_x100[s] = 0;
                            c.ipc_state->peer_work_ms_x100[s] = 0;
                            c.ipc_state->peer_in_world[s] = 0;
                            c.ipc_state->peer_heartbeat_ms[s] = 0;
                            c.ipc_state->peer_dropout_requested[s] = 0;
                        }
                    }
                    ++c.ipc_state->sequence;
                }
                update_audio_routing(c, true);
                if (active_guest_count(c) == 0 && !is_any_guest_spawning(c)) {
                    c.windows_tiled = false;
                    do_restore_host = true;
                } else {
                    do_tile_windows = true;
                }
                sync_atomics(c);
            }

            // Check if any Guest has joined session and is in-world to trigger safe placement (Slice 2.3 / BUG-009)
            if ((c.tick_count % 15 == 0) && ready && multiplayer_session_active()) {
                const auto m = multiplayer::model();
                for (std::size_t i = 0; i < 3; ++i) {
                    const std::uint32_t slot = static_cast<std::uint32_t>(i + 1);
                    const bool peer_in_world = c.ipc_state && c.ipc_state->peer_in_world[slot] != 0;
                    const std::uint64_t expected_id = offline_steam::guest_steam_id(slot);
                    bool slot_connected = false;
                    std::size_t connected_guests = 0;
                    for (const auto& player : m.roster) {
                        if (player.id != m.local_id && player.connected) {
                            ++connected_guests;
                            if (player.id == expected_id) {
                                slot_connected = true;
                            }
                        }
                    }
                    if (!slot_connected && connected_guests >= slot) {
                        slot_connected = true;
                    }
                    if (is_guest_slot_ready_for_initial_teleport(
                            c.guests[i].process != nullptr,
                            c.guests[i].initial_teleported,
                            peer_in_world,
                            slot_connected)) {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] Guest slot {} connected and in-world; triggering safe ground placement", slot);
                        if (detail::try_teleport_guest_to_p1(slot)) {
                            c.guests[i].initial_teleported = true;
                        }
                    }
                }
            }

            if (!do_restore_host && c.windows_tiled && (active_guest_count(c) > 0 || is_any_guest_spawning(c)) && (c.tick_count % 60 == 0)) {
                do_check_z_order = true;

                // Verify child and host window rects and styles periodically to snap back if Frostbite resize occurred
                const auto monitors = enumerate_monitors();
                if (!monitors.empty()) {
                    bool active_slots[4]{true, false, false, false};
                    for (std::size_t i = 0; i < 3; ++i) {
                        active_slots[i + 1] = (c.guests[i].process != nullptr || c.guests[i].is_spawning.load(std::memory_order_relaxed));
                    }
                    const std::uint32_t p_mons[4]{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
                    const auto vps = compute_assigned_viewports_win32(
                        monitors, active_slots, p_mons, c.layout, false, c.monitor_layouts.data());

                    const auto* vp0 = find_viewport_for_slot(vps, 0);
                    if (vp0 && c.host_window && IsWindow(c.host_window)) {
                        const RECT expected_p1{vp0->global_rect.left, vp0->global_rect.top, vp0->global_rect.right, vp0->global_rect.bottom};
                        RECT cur_host{};
                        GetWindowRect(c.host_window, &cur_host);
                        const bool host_style_dirty = (GetWindowLongPtrW(c.host_window, GWL_STYLE) & WS_CAPTION) != 0 ||
                                                      (GetWindowLongPtrW(c.host_window, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                        if (host_style_dirty ||
                            std::abs(cur_host.left - expected_p1.left) > 4 ||
                            std::abs(cur_host.top - expected_p1.top) > 4 ||
                            std::abs((cur_host.right - cur_host.left) - (expected_p1.right - expected_p1.left)) > 4 ||
                            std::abs((cur_host.bottom - cur_host.top) - (expected_p1.bottom - expected_p1.top)) > 4)
                        {
                            snap_host_wnd = c.host_window;
                            snap_host_dirty_style = host_style_dirty;
                            snap_host_rect = expected_p1;
                        }
                    }

                    for (std::size_t i = 0; i < 3; ++i) {
                        const std::uint32_t slot = static_cast<std::uint32_t>(i + 1);
                        if (!active_slots[slot]) continue;

                        const auto* vpk = find_viewport_for_slot(vps, slot);
                        const HWND gw = c.guests[i].window;
                        if (vpk && gw && IsWindow(gw)) {
                            const RECT expected_gk{vpk->global_rect.left, vpk->global_rect.top, vpk->global_rect.right, vpk->global_rect.bottom};
                            RECT cur_gk{};
                            GetWindowRect(gw, &cur_gk);
                            const bool gk_style_dirty = (GetWindowLongPtrW(gw, GWL_STYLE) & WS_CAPTION) != 0 ||
                                                        (GetWindowLongPtrW(gw, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                            if (gk_style_dirty ||
                                std::abs(cur_gk.left - expected_gk.left) > 4 ||
                                std::abs(cur_gk.top - expected_gk.top) > 4 ||
                                std::abs((cur_gk.right - cur_gk.left) - (expected_gk.right - expected_gk.left)) > 4 ||
                                std::abs((cur_gk.bottom - cur_gk.top) - (expected_gk.bottom - expected_gk.top)) > 4)
                            {
                                snap_items.push_back({gw, gk_style_dirty, expected_gk});
                            }
                        }
                    }
                }
            }

            // 2. Multi-Guest Two-Step "Press START to Join" trigger (Slice 1.7, Slice 6.1)
            const bool any_active_disconnected = !c.controller_mgr.all_active_players_connected(active_players_mask(c));
            const std::size_t cur_active_guests = active_guest_count(c);
            if (any_active_disconnected) {
                c.join_prompt.reset();
            } else if (should_poll_start_to_join(c.enabled, ready, cur_active_guests, any_active_disconnected)) {
                const auto xinput_fn = get_xinput_fn();
                const std::uint32_t avail_slot = find_first_available_guest_slot(c);
                if (xinput_fn && avail_slot != 0) {
                    const auto now_ms = current_time_ms();

                    const auto timeout_evt = c.join_prompt.check_timeout(now_ms);
                    if (timeout_evt == JoinPromptEvent::timeout && c.verbose_logging) {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] [Verbose] Join prompt timed out - reset to idle");
                    }

                    const bool online_blocked = is_online_session_blocking_splitscreen();
                    const bool singleplayer_ok = !online_blocked && is_singleplayer_freeskate();

                    for (std::uint32_t pad = 0; pad < 4; ++pad) {
                        if (is_pad_assigned_to_active_player(c, pad)) continue; // Skip pads already assigned

                        XINPUT_STATE state{};
                        DWORD res = ERROR_DEVICE_NOT_CONNECTED;
                        {
                            overlay::detail::OverlayInputAccess access;
                            res = xinput_fn(pad, &state);
                        }
                        const bool connected = (res == ERROR_SUCCESS);
                        if (c.verbose_logging && (c.tick_count % 300 == 0)) {
                            logging::log(logging::Level::info, logging::Channel::runtime,
                                "[Splitscreen] [Verbose] START scan: avail_slot={}, checking Pad {} (connected={}, buttons={:#x})",
                                avail_slot, pad, connected, connected ? state.Gamepad.wButtons : 0);
                        }

                        const auto evt = c.join_prompt.update_slot(
                            pad,
                            connected,
                            connected ? state.Gamepad.wButtons : static_cast<std::uint16_t>(0),
                            now_ms,
                            singleplayer_ok,
                            avail_slot);

                        switch (evt) {
                            case JoinPromptEvent::blocked_by_guard: {
                                overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                                    online_blocked
                                        ? std::string(kOnlineBlocksSplitscreenToast)
                                        : "Splitscreen can only be initiated in singleplayer freeskate.");
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] START pressed on physical Pad {} blocked: {}",
                                    pad, online_blocked ? "online multiplayer session active" : "singleplayer freeskate guard active");
                                break;
                            }
                            case JoinPromptEvent::prompt_arm: {
                                overlay::notify(overlay::NoticeLevel::info, "Splitscreen",
                                    std::format("Player {}: press START again to join", avail_slot + 1));
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] START pressed on physical Pad {} - armed confirm window: 'Player {}: press START again to join'",
                                    pad, avail_slot + 1);
                                break;
                            }
                            case JoinPromptEvent::confirmed: {
                                const std::uint32_t target_slot = c.join_prompt.target_guest_slot();
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] Second START confirmed on physical Pad {} - auto-spawning Player {} (slot {})",
                                    pad, target_slot + 1, target_slot);
                                spawn_target_slot = target_slot;
                                spawn_target_pad = pad;
                                c.join_prompt.complete_spawn_dispatch();
                                break;
                            }
                            case JoinPromptEvent::cancelled: {
                                if (c.verbose_logging) {
                                    logging::log(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] [Verbose] Join prompt cancelled on Pad {} - reset to idle", pad);
                                }
                                break;
                            }
                            case JoinPromptEvent::timeout: {
                                if (c.verbose_logging) {
                                    logging::log(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] [Verbose] Join prompt timed out on Pad {} - reset to idle", pad);
                                }
                                break;
                            }
                            case JoinPromptEvent::none:
                            default:
                                break;
                        }

                        if (spawn_target_slot != 0) {
                            break;
                        }
                    }
                }
            } else if (cur_active_guests >= 3) {
                c.join_prompt.reset();
            }
        }

        update_audio_routing(c);

        scaling_is_guest = c.is_guest;
        scaling_active_players = static_cast<std::uint32_t>(total_active_players(c));

        if (is_splitscreen_active_ctx(c) && c.ipc_state) {
            eq_ipc = c.ipc_state;
            eq_slot = c.is_guest ? c.guest_slot : 0u;
            eq_active_slots = active_players_mask(c);
            eq_target_fps = c.target_framerate;
        }

        if (c.verbose_logging) {
            perf_snap.is_guest = c.is_guest;
            perf_snap.guest_slot = c.guest_slot;
            perf_snap.active_players = scaling_active_players;
            perf_snap.base = c.base;
            perf_snap.hwnd = c.is_guest
                ? find_current_process_window()
                : (c.host_window ? c.host_window : find_current_process_window());
            perf_snap.graphics_preset = c.graphics_preset;
            perf_snap.target_framerate = c.target_framerate;
            perf_snap.optimize_graphics = c.optimize_graphics;
            do_perf_tick = true;
        }
    } // End of c.mutex lock

    for (const std::uint32_t slot : requested_dropout_slots) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Guest slot {} signaled native dropout via IPC; despawning immediately.", slot);
        despawn_guest(slot);
        auto& c = ctx();
        if (c.pending_restore_host.exchange(false)) do_restore_host = true;
        if (c.pending_tile_windows.exchange(false)) do_tile_windows = true;
    }

    if (guest_retile_wnd) {
        if (guest_retile_dirty_style) {
            make_borderless(guest_retile_wnd);
        }
        SetWindowPos(guest_retile_wnd, HWND_TOPMOST,
            guest_target_r.left,
            guest_target_r.top,
            guest_target_r.right - guest_target_r.left,
            guest_target_r.bottom - guest_target_r.top,
            (guest_retile_dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    if (guest_apply_res) {
        if (lua_startup::apply_runtime_display_resolution(
                static_cast<unsigned>(guest_res_w), static_cast<unsigned>(guest_res_h))) {
            auto& c = ctx();
            std::lock_guard lock(c.mutex);
            c.last_applied_guest_w = guest_res_w;
            c.last_applied_guest_h = guest_res_h;
            c.windows_tiled = false;
        }
        request_scaling_reapply();
    }

    if (do_restore_host) {
        auto& c = ctx();
        bool stop_loopback_now = false;
        {
            std::lock_guard lock(c.mutex);
            if (active_guest_count(c) == 0 && !is_any_guest_spawning(c) && !c.is_guest) {
                const bool was_loopback = c.loopback_host_active || ((c.ipc_state != nullptr) && c.ipc_state->host_session_active);
                c.loopback_host_active = false;
                if (c.ipc_state && c.ipc_state->host_session_active) {
                    c.ipc_state->host_session_active = false;
                    c.ipc_state->host_steam_id = 0;
                    c.ipc_state->host_secret = 0;
                    ++c.ipc_state->sequence;
                }
                const auto mp = multiplayer::model();
                const bool hosting_loopback = mp.active && mp.hosting && !mp.public_host && mp.public_lobby == 0;
                stop_loopback_now = hosting_loopback && was_loopback;
            }
        }
        if (stop_loopback_now) {
            logging::write(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] All guests despawned; tearing down local loopback session (127.0.0.1:25200)");
            (void)multiplayer::command("stop");
        }
        set_splitscreen_profile_active(false);
        (void)change_named_setting("PerfOverlay.DrawFps", "0", false);
        restore_cpu();
        destroy_loading_banner(c);
        restore_host_window(c);
        restore_graphics_overrides(c);
        reset_audio_routing();
        perf_emit_summary("session_stop", false);
    }
    if (do_tile_windows) {
        auto& c = ctx();
        tile_windows_edge_to_edge(c);
    }
    if (snap_host_wnd) {
        if (snap_host_dirty_style) {
            make_borderless(snap_host_wnd);
        }
        SetWindowPos(snap_host_wnd, HWND_TOPMOST,
            snap_host_rect.left, snap_host_rect.top,
            snap_host_rect.right - snap_host_rect.left,
            snap_host_rect.bottom - snap_host_rect.top,
            (snap_host_dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    for (const auto& item : snap_items) {
        if (item.wnd && IsWindow(item.wnd)) {
            if (item.dirty_style) {
                make_borderless(item.wnd);
            }
            SetWindowPos(item.wnd, HWND_TOPMOST,
                item.rect.left, item.rect.top,
                item.rect.right - item.rect.left,
                item.rect.bottom - item.rect.top,
                (item.dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
        }
    }
    if (do_check_z_order) {
        auto& c = ctx();
        ensure_splitscreen_z_order(c);
    }
    if (spawn_target_slot != 0) {
        spawn_guest(spawn_target_slot, spawn_target_pad);
    }

    consume_pending_tier_rebuild();

    log_tick_rate();

    if (eq_ipc) {
        pacer_update_equalization_ipc(eq_ipc, eq_slot, eq_active_slots, ready, eq_target_fps);
    }

    if (do_check_stuck_loading_screen && loading_screen::dismiss_if_visible(base, client)) {
        logging::write(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Dismissed stuck loading screen after skater spawn.");
    }

    scaling_tick(scaling_is_guest, scaling_active_players, ready && skater_live);

    if (verbose_changed) {
        perf_on_verbose_toggled(new_verbose_val);
    }
    if (do_perf_tick) {
        perf_tick(perf_snap);
    } else if (!g_verbose_logging.load(std::memory_order_relaxed)) {
        perf_on_verbose_toggled(false);
    }
}

namespace {
bool s_guest_rumble = true;
}

bool is_guest_rumble() noexcept { return s_guest_rumble; }
void set_guest_rumble(bool rumble) noexcept { s_guest_rumble = rumble; }

} // namespace dingosdk::splitscreen
