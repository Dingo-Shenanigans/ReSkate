#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "splitscreen_internal.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Extension/Rendering/graphics_labels.h"
#include <filesystem>
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Game/Build/20260929/localization.h"
#include "Extension/Localization/text_overrides.h"
#include "Extension/Settings/named_settings.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/input_capture.h"
#include "Extension/UI/NativeMenu/native_menu.h"
#include "Extension/Multiplayer/Hud/game_ui_state.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Multiplayer/Session/session.h"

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

namespace detail {

void apply_guest_strings(std::uintptr_t base, bool ready) noexcept {
    if (!base || !ready) return;
    static bool s_strings_applied = false;
    if (s_strings_applied) return;

    static const std::vector<std::pair<std::string, std::string>> quit_texts = {
        {"ID_QUIT_GAME", "Dropout"},
        {"ID_MENU_QUIT", "Dropout"},
        {"ID_MENU_QUIT_GAME", "Dropout"},
        {"ID_MENU_QUITGAME", "Dropout"},
        {"ID_PAUSE_QUIT", "Dropout"},
        {"ID_PAUSE_QUIT_GAME", "Dropout"},
        {"ID_PAUSE_QUITGAME", "Dropout"},
        {"ID_QUIT", "Dropout"},
        {"ID_UI_PAUSE_QUIT", "Dropout"},
        {"ID_UI_PAUSE_QUIT_GAME", "Dropout"},
        {"ID_UI_QUIT_GAME", "Dropout"},
        {"ID_UI_QUIT", "Dropout"},
        {"ID_LEAVE_GAME", "Dropout"},
        {"ID_EXIT_GAME", "Dropout"},
        {"ID_PAUSE_MENU_QUIT", "Dropout"},
        {"ID_PAUSE_MENU_QUIT_GAME", "Dropout"},
        {"ID_OPTIONS_QUIT", "Dropout"},
        {"ID_COMMON_QUIT", "Dropout"},
        {"ID_COMMON_QUIT_GAME", "Dropout"},
        {"ID_GLOBAL_QUIT", "Dropout"},
        {"ID_GLOBAL_QUIT_GAME", "Dropout"},
        {"ID_MAINMENU_QUIT", "Dropout"},
        {"ID_MAINMENU_QUIT_GAME", "Dropout"},
        {"ID_GENERIC_QUIT", "Dropout"}
    };

    const auto err = dingosdk::text_overrides::set("splitscreen_guest", quit_texts);
    if (err.empty()) {
        s_strings_applied = true;
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Applied guest localization: 'Quit Game' -> 'Dropout' via text_overrides.");
    }
}
} // namespace detail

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
    if (c.is_guest) partition_cpu(true);

    // If host process, set up Win32 Job Object for clean process containment (Decision 39)
    if (!c.is_guest) {
        c.job_object = create_child_job_object();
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
                }
                c.ipc_state->host_monitor_index = c.host_monitor_index;
                c.ipc_state->show_fps = c.show_fps;
                c.ipc_state->layout = c.layout;
                c.ipc_state->preserve_aspect_ratio = c.preserve_aspect_ratio;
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
                }
                c.host_monitor_index = c.ipc_state->host_monitor_index;
                c.p1_monitor = c.ipc_state->p1_monitor;
                c.p2_monitor = c.ipc_state->p2_monitor;
                c.hdr_initialized = true;
                c.show_fps = c.ipc_state->show_fps;
                c.layout = c.ipc_state->layout;
                c.preserve_aspect_ratio = c.ipc_state->preserve_aspect_ratio;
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

void tick([[maybe_unused]] std::uintptr_t base, [[maybe_unused]] std::uintptr_t client, [[maybe_unused]] bool ready) noexcept {
    if (!original_get_foreground_window) {
        install_focus_hooks();
    }
    bool should_spawn_p2 = false;
    bool do_restore_host = false;
    bool do_tile_windows = false;
    bool do_check_z_order = false;
    HWND guest_retile_wnd = nullptr;
    bool guest_retile_dirty_style = false;
    RECT guest_target_r{};
    HWND snap_child_wnd = nullptr;
    bool snap_child_dirty_style = false;
    HWND snap_host_wnd = nullptr;
    bool snap_host_dirty_style = false;
    RECT snap_child_rect{};
    RECT snap_host_rect{};

    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        if (!c.initialized) return;

        c.tick_thread_id = GetCurrentThreadId();
        ++c.tick_count;

        // Guest process operation
        if (c.is_guest) {
            apply_guest_strings(base, ready);
            const HWND my_wnd = find_current_process_window();
            if (my_wnd) {
                RECT target_r{};
                const auto monitors = enumerate_monitors();
                if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
                    const std::size_t m2_idx = (c.p2_monitor < monitors.size()) ? c.p2_monitor : 1;
                    const auto& m2 = monitors[m2_idx];
                    target_r = { m2.left, m2.top, m2.right, m2.bottom };
                } else {
                    const std::size_t mon_idx = (c.p1_monitor < monitors.size()) ? c.p1_monitor : 0;
                    if (mon_idx < monitors.size()) {
                        const auto& mon_rect = monitors[mon_idx];
                        const std::uint32_t screen_w = static_cast<std::uint32_t>(mon_rect.right - mon_rect.left);
                        const std::uint32_t screen_h = static_cast<std::uint32_t>(mon_rect.bottom - mon_rect.top);
                        const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
                        target_r.left = mon_rect.left + static_cast<int>(viewports[1].x);
                        target_r.top = mon_rect.top + static_cast<int>(viewports[1].y);
                        target_r.right = target_r.left + static_cast<int>(viewports[1].width);
                        target_r.bottom = target_r.top + static_cast<int>(viewports[1].height);
                    }
                }

                if (target_r.right > target_r.left) {
                    RECT cur{};
                    GetWindowRect(my_wnd, &cur);
                    if (!c.windows_tiled || (c.tick_count % 15 == 0)) {
                        const bool style_dirty = (GetWindowLongPtrW(my_wnd, GWL_STYLE) & WS_CAPTION) != 0 ||
                                                 (GetWindowLongPtrW(my_wnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                        if (!c.windows_tiled || style_dirty ||
                            std::abs(cur.left - target_r.left) > 4 ||
                            std::abs(cur.top - target_r.top) > 4 ||
                            std::abs((cur.right - cur.left) - (target_r.right - target_r.left)) > 4 ||
                            std::abs((cur.bottom - cur.top) - (target_r.bottom - target_r.top)) > 4)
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
            // Check IPC state from Host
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
                    if (c.layout != c.ipc_state->layout || c.preserve_aspect_ratio != c.ipc_state->preserve_aspect_ratio ||
                        c.p1_monitor != c.ipc_state->p1_monitor || c.p2_monitor != c.ipc_state->p2_monitor) {
                        c.layout = c.ipc_state->layout;
                        c.preserve_aspect_ratio = c.ipc_state->preserve_aspect_ratio;
                        c.p1_monitor = c.ipc_state->p1_monitor;
                        c.p2_monitor = c.ipc_state->p2_monitor;
                        c.windows_tiled = false;
                    }
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    c.pending_preset_update.store(true, std::memory_order_relaxed);
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                    log_verbose("[Splitscreen] [Guest] IPC initial sync: seq={}, Preset='{}', TargetFPS='{}', ShowFPS={}",
                        c.last_ipc_sequence, c.graphics_preset, c.target_framerate, c.show_fps ? "true" : "false");
                }
            } else if (c.ipc_state->magic == 0x53504C54) {
                if (c.ipc_state->sequence != c.last_ipc_sequence) {
                    log_verbose("[Splitscreen] [Guest] IPC sequence change: {} -> {} (Preset='{}', TargetFPS='{}', ShowFPS={})",
                        c.last_ipc_sequence, c.ipc_state->sequence, c.ipc_state->graphics_preset, c.ipc_state->target_framerate,
                        c.ipc_state->show_fps ? "true" : "false");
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
                    if (c.layout != c.ipc_state->layout || c.preserve_aspect_ratio != c.ipc_state->preserve_aspect_ratio ||
                        c.p1_monitor != c.ipc_state->p1_monitor || c.p2_monitor != c.ipc_state->p2_monitor) {
                        c.layout = c.ipc_state->layout;
                        c.preserve_aspect_ratio = c.ipc_state->preserve_aspect_ratio;
                        c.p1_monitor = c.ipc_state->p1_monitor;
                        c.p2_monitor = c.ipc_state->p2_monitor;
                        c.windows_tiled = false;
                    }
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    c.pending_preset_update.store(true, std::memory_order_relaxed);
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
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
                const char* tf_key = (want_fps == "30 FPS") ? "target_30_present_tltr" :
                                     (want_fps == "120 FPS" || want_fps == "Uncapped") ? "target_uncapped_present_tltr" :
                                     "target_60_present_tltr";
                const char* sim_key = (want_fps == "30 FPS") ? "target_30_sim" : "target_60_sim";
                (void)apply_tier_user_setting("Target Simulation", sim_key);
                (void)apply_tier_user_setting("Target Framerate", tf_key);
                if (want_fps == "30 FPS") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "30.0", false);
                } else if (want_fps == "120 FPS") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "120.0", false);
                } else if (want_fps == "Uncapped") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "240.0", false);
                } else {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "60.0", false);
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
                if (c.splitscreen_profile_active || c.is_spawning.load() || c.child_pid != 0 || c.child_process) {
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
                const bool use_ss = c.graphics_overridden || c.splitscreen_profile_active || c.is_spawning.load() || c.child_process;
                const std::string& want_fps = use_ss
                    ? (c.target_framerate.empty() ? "60 FPS" : c.target_framerate)
                    : (c.saved_sp_target_framerate.empty() ? "60 FPS" : c.saved_sp_target_framerate);
                const char* tf_key = (want_fps == "30 FPS") ? "target_30_present_tltr" :
                                     (want_fps == "120 FPS" || want_fps == "Uncapped") ? "target_uncapped_present_tltr" :
                                     "target_60_present_tltr";
                const char* sim_key = (want_fps == "30 FPS") ? "target_30_sim" : "target_60_sim";
                (void)apply_tier_user_setting("Target Simulation", sim_key);
                (void)apply_tier_user_setting("Target Framerate", tf_key);
                if (want_fps == "30 FPS") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "30.0", false);
                } else if (want_fps == "120 FPS") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "120.0", false);
                } else if (want_fps == "Uncapped") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "240.0", false);
                } else {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "60.0", false);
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
            update_identify_windows(c);
            // 0. Pump message queue for loading placeholder and backdrop windows if active on this thread
            if (c.banner_window && IsWindow(c.banner_window)) {
                MSG msg;
                while (PeekMessageW(&msg, c.banner_window, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            if (c.backdrop_window && IsWindow(c.backdrop_window)) {
                MSG msg;
                while (PeekMessageW(&msg, c.backdrop_window, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            if (c.backdrop_window_secondary && IsWindow(c.backdrop_window_secondary)) {
                MSG msg;
                while (PeekMessageW(&msg, c.backdrop_window_secondary, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }

            // Check if host splitscreen profile was updated on disk by P1 pause menu
            if (c.child_process && c.splitscreen_profile_active && (c.tick_count % 60 == 0)) {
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
                                        "[Splitscreen] Host splitscreen profile changed on disk; synchronizing to guest");
                                    std::wstring local_app(32768, L'\0');
                                    const auto len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app.data(), 32768);
                                    if (len > 0) {
                                        local_app.resize(len);
                                        for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                                            const auto guest_account_dir = std::filesystem::path(local_app) / L"ReSkate" / L"Splitscreen" / L"GuestProfile_1" / L"Game" / L"Skate" / L"data" / L"2" / candidate;
                                            copy_container_directory(ss_path, guest_account_dir);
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

            // 1. Check if child process is still alive
            if (c.child_process) {
                DWORD exit_code = 0;
                if (GetExitCodeProcess(c.child_process, &exit_code) && exit_code != STILL_ACTIVE) {
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] Child process (PID {}) terminated with code {:#x}", c.child_pid, exit_code);
                    CloseHandle(c.child_process);
                    if (c.child_thread) CloseHandle(c.child_thread);
                    c.child_process = nullptr;
                    c.child_thread = nullptr;
                    c.child_pid = 0;
                    c.child_window = nullptr;
                    c.is_spawning.store(false);
                    c.join_prompt.reset();
                    c.windows_tiled = false;
                    sync_atomics(c);
                    do_restore_host = true;
                }
            }

            // Check if Guest has joined session to trigger safe placement (Slice 2.3)
            static bool s_guest_initial_teleported = false;
            if (!c.child_process) {
                s_guest_initial_teleported = false;
            } else if (!s_guest_initial_teleported && (c.tick_count % 15 == 0) && ready && multiplayer_session_active()) {
                const auto m = multiplayer::model();
                for (const auto& player : m.roster) {
                    if (player.id != m.local_id && player.connected) {
                        s_guest_initial_teleported = true;
                        logging::write(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] Guest connected to session; triggering safe ground placement");
                        teleport_p2_to_p1();
                        break;
                    }
                }
            }

            if (!do_restore_host && c.windows_tiled && (c.child_process != nullptr || c.is_spawning.load()) && (c.tick_count % 15 == 0)) {
                do_check_z_order = true;
                // Verify child and host window rects and styles periodically to snap back if Frostbite resize occurred
                const auto monitors = enumerate_monitors();
                RECT expected_p1{};
                RECT expected_p2{};
                if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
                    const std::size_t m1_idx = (c.p1_monitor < monitors.size()) ? c.p1_monitor : 0;
                    std::size_t m2_idx = (c.p2_monitor < monitors.size()) ? c.p2_monitor : 1;
                    if (m2_idx == m1_idx && monitors.size() >= 2) {
                        m2_idx = (m1_idx == 0) ? 1 : 0;
                    }
                    const auto& m1 = monitors[m1_idx];
                    const auto& m2 = monitors[m2_idx];
                    expected_p1 = { m1.left, m1.top, m1.right, m1.bottom };
                    expected_p2 = { m2.left, m2.top, m2.right, m2.bottom };
                } else {
                    const std::size_t mon_idx = (c.p1_monitor < monitors.size()) ? c.p1_monitor : 0;
                    if (mon_idx < monitors.size()) {
                        const auto& mon_rect = monitors[mon_idx];
                        const std::uint32_t screen_w = static_cast<std::uint32_t>(mon_rect.right - mon_rect.left);
                        const std::uint32_t screen_h = static_cast<std::uint32_t>(mon_rect.bottom - mon_rect.top);
                        const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
                        expected_p1.left = mon_rect.left + static_cast<int>(viewports[0].x);
                        expected_p1.top = mon_rect.top + static_cast<int>(viewports[0].y);
                        expected_p1.right = expected_p1.left + static_cast<int>(viewports[0].width);
                        expected_p1.bottom = expected_p1.top + static_cast<int>(viewports[0].height);

                        expected_p2.left = mon_rect.left + static_cast<int>(viewports[1].x);
                        expected_p2.top = mon_rect.top + static_cast<int>(viewports[1].y);
                        expected_p2.right = expected_p2.left + static_cast<int>(viewports[1].width);
                        expected_p2.bottom = expected_p2.top + static_cast<int>(viewports[1].height);
                    }
                }

                if (c.child_window && IsWindow(c.child_window) && (expected_p2.right > expected_p2.left)) {
                    RECT cur_child{};
                    GetWindowRect(c.child_window, &cur_child);
                    const bool child_style_dirty = (GetWindowLongPtrW(c.child_window, GWL_STYLE) & WS_CAPTION) != 0 ||
                                                   (GetWindowLongPtrW(c.child_window, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                    if (child_style_dirty ||
                        std::abs(cur_child.left - expected_p2.left) > 4 ||
                        std::abs(cur_child.top - expected_p2.top) > 4 ||
                        std::abs((cur_child.right - cur_child.left) - (expected_p2.right - expected_p2.left)) > 4 ||
                        std::abs((cur_child.bottom - cur_child.top) - (expected_p2.bottom - expected_p2.top)) > 4)
                    {
                        snap_child_wnd = c.child_window;
                        snap_child_dirty_style = child_style_dirty;
                        snap_child_rect = expected_p2;
                    }
                }
                if (c.host_window && IsWindow(c.host_window) && (expected_p1.right > expected_p1.left)) {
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
            }

            // 2. Two-Step "Press START to Join" trigger (Slice 1.7, Decision 55)
            if (c.enabled && !c.child_process && !c.is_spawning.load() && ready) {
                const auto xinput_fn = get_xinput_fn();
                if (xinput_fn) {
                    const auto now_ms = current_time_ms();

                    // Check timeout (5s confirm window)
                    const auto timeout_evt = c.join_prompt.check_timeout(now_ms);
                    if (timeout_evt == JoinPromptEvent::timeout && c.verbose_logging) {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] [Verbose] Join prompt timed out - reset to idle");
                    }

                    const bool singleplayer_ok = is_singleplayer_freeskate();

                    for (std::uint32_t slot = 0; slot < 4; ++slot) {
                        if (slot == c.p1_pad) continue; // Skip Player 1's pad
                        XINPUT_STATE state{};
                        DWORD res = ERROR_DEVICE_NOT_CONNECTED;
                        {
                            overlay::detail::OverlayInputAccess access;
                            res = xinput_fn(slot, &state);
                        }
                        const bool connected = (res == ERROR_SUCCESS);
                        if (c.verbose_logging && (c.tick_count % 300 == 0)) {
                            logging::log(logging::Level::info, logging::Channel::runtime,
                                "[Splitscreen] [Verbose] START scan: P1 pad={}, checking Pad {} (connected={}, buttons={:#x})",
                                c.p1_pad, slot, connected, connected ? state.Gamepad.wButtons : 0);
                        }

                        const auto evt = c.join_prompt.update_slot(
                            slot,
                            connected,
                            connected ? state.Gamepad.wButtons : static_cast<std::uint16_t>(0),
                            now_ms,
                            singleplayer_ok);

                        switch (evt) {
                            case JoinPromptEvent::blocked_by_guard: {
                                overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                                    "Splitscreen can only be initiated in singleplayer freeskate.");
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] START pressed on physical Pad {} blocked: singleplayer freeskate guard active", slot);
                                break;
                            }
                            case JoinPromptEvent::prompt_arm: {
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] START pressed on physical Pad {} - armed confirm window: 'Player 2: press START again to join'", slot);
                                break;
                            }
                            case JoinPromptEvent::confirmed: {
                                c.p2_pad = slot;
                                sync_atomics(c);
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] Second START confirmed on physical Pad {} - auto-spawning Player 2", slot);
                                should_spawn_p2 = true;
                                break;
                            }
                            case JoinPromptEvent::cancelled: {
                                if (c.verbose_logging) {
                                    logging::log(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] [Verbose] Join prompt cancelled on Pad {} - reset to idle", slot);
                                }
                                break;
                            }
                            case JoinPromptEvent::timeout: {
                                if (c.verbose_logging) {
                                    logging::log(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] [Verbose] Join prompt timed out on Pad {} - reset to idle", slot);
                                }
                                break;
                            }
                            case JoinPromptEvent::none:
                            default:
                                break;
                        }

                        if (should_spawn_p2) {
                            break;
                        }
                    }
                }
            } else {
                c.join_prompt.reset();
            }
        }

        update_audio_routing(c);
    } // End of c.mutex lock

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
        return;
    }

    if (do_restore_host) {
        auto& c = ctx();
        (void)change_named_setting("PerfOverlay.DrawFps", "0", false);
        restore_cpu();
        destroy_backdrop_window(c);
        destroy_loading_banner(c);
        restore_host_window(c);
        restore_graphics_overrides(c);
        reset_audio_routing();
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
    if (snap_child_wnd) {
        if (snap_child_dirty_style) {
            make_borderless(snap_child_wnd);
        }
        SetWindowPos(snap_child_wnd, HWND_TOPMOST,
            snap_child_rect.left, snap_child_rect.top,
            snap_child_rect.right - snap_child_rect.left,
            snap_child_rect.bottom - snap_child_rect.top,
            (snap_child_dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (do_check_z_order) {
        auto& c = ctx();
        ensure_splitscreen_z_order(c);
    }
    if (should_spawn_p2) {
        spawn_p2();
    }

    consume_pending_tier_rebuild();

    log_tick_rate();
}

namespace {
std::string s_guest_stance = "Regular";
bool s_guest_invert_y = false;
bool s_guest_rumble = true;
bool s_guest_show_badge = true;
}

std::string get_guest_stance() noexcept { return s_guest_stance; }
void set_guest_stance(std::string_view stance) noexcept { s_guest_stance = std::string(stance); }
bool is_guest_invert_y() noexcept { return s_guest_invert_y; }
void set_guest_invert_y(bool invert) noexcept { s_guest_invert_y = invert; }
bool is_guest_rumble() noexcept { return s_guest_rumble; }
void set_guest_rumble(bool rumble) noexcept { s_guest_rumble = rumble; }
bool is_guest_show_badge() noexcept { return s_guest_show_badge; }
void set_guest_show_badge(bool show) noexcept { s_guest_show_badge = show; }

} // namespace dingosdk::splitscreen
