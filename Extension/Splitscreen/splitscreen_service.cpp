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
    if (c.is_guest) {
        partition_cpu(true);
        for (const auto& opt : {
            "Store", "ID_MENU_STORE",
            "Social", "ID_MENU_SOCIAL",
            "Multiplayer", "Splitscreen",
            "Hub", "ID_MENU_HUB",
            "Mod Options", "Mod Manager",
            "Settings", "ID_MENU_SETTINGS",
            "Experimental Settings", "Experimental", "ID_MENU_EXPERIMENTAL",
            "Report", "ID_MENU_REPORT",
            "Feedback", "ID_MENU_FEEDBACK",
            "Credits", "ID_MENU_CREDITS"
        }) {
            multiplayer::disable_native_menu_option(opt);
        }
    }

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
                }
                c.ipc_state->host_monitor_index = c.host_monitor_index;
                c.ipc_state->p1_monitor = c.p1_monitor;
                c.ipc_state->p2_monitor = c.p2_monitor;
                c.ipc_state->show_fps = c.show_fps;
                c.ipc_state->layout = c.layout;
                c.ipc_state->preserve_aspect_ratio = c.preserve_aspect_ratio;
                c.ipc_state->audio_mode = c.audio_mode;
                c.ipc_state->audio_inverted = c.audio_inverted;
                c.ipc_state->master_volume = 1.0f;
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
                c.layout = c.ipc_state->layout;
                c.p1_monitor = c.ipc_state->p1_monitor;
                c.p2_monitor = (c.layout == Layout::multi_monitor) ? c.ipc_state->p2_monitor : c.p1_monitor;
                c.hdr_initialized = true;
                c.show_fps = c.ipc_state->show_fps;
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
    if (!g_is_guest.load(std::memory_order_relaxed)) {
        poll_host_xinput_authoritative();
    }
    bool should_spawn_p2 = false;
    std::uint32_t spawn_target_slot = 0;
    std::uint32_t spawn_target_pad = 0;
    bool do_restore_host = false;
    bool do_tile_windows = false;
    bool do_check_z_order = false;
    HWND guest_retile_wnd = nullptr;
    bool guest_retile_dirty_style = false;
    RECT guest_target_r{};
    struct SnapItem {
        HWND wnd{nullptr};
        bool dirty_style{false};
        RECT rect{};
    };
    std::vector<SnapItem> snap_items;
    HWND snap_host_wnd = nullptr;
    bool snap_host_dirty_style = false;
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
                    const std::uint32_t ipc_p2_mon = (c.ipc_state->layout == Layout::multi_monitor)
                        ? c.ipc_state->p2_monitor : c.ipc_state->p1_monitor;
                    if (c.layout != c.ipc_state->layout || c.preserve_aspect_ratio != c.ipc_state->preserve_aspect_ratio ||
                        c.p1_monitor != c.ipc_state->p1_monitor || c.p2_monitor != ipc_p2_mon) {
                        c.layout = c.ipc_state->layout;
                        c.preserve_aspect_ratio = c.ipc_state->preserve_aspect_ratio;
                        c.p1_monitor = c.ipc_state->p1_monitor;
                        c.p2_monitor = ipc_p2_mon;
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
                    if (c.layout != c.ipc_state->layout ||
                        c.preserve_aspect_ratio != c.ipc_state->preserve_aspect_ratio ||
                        c.p1_monitor != c.ipc_state->p1_monitor ||
                        c.p2_monitor != c.ipc_state->p2_monitor ||
                        c.p3_monitor != c.ipc_state->p3_monitor ||
                        c.p4_monitor != c.ipc_state->p4_monitor) {
                        c.layout = c.ipc_state->layout;
                        c.preserve_aspect_ratio = c.ipc_state->preserve_aspect_ratio;
                        c.p1_monitor = c.ipc_state->p1_monitor;
                        c.p2_monitor = c.ipc_state->p2_monitor;
                        c.p3_monitor = c.ipc_state->p3_monitor;
                        c.p4_monitor = c.ipc_state->p4_monitor;
                        c.windows_tiled = false;
                    }
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    c.pending_preset_update.store(true, std::memory_order_relaxed);
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                    sync_atomics(c);
                    const auto cur_active_mask = active_players_mask(c);
                    const bool active_mask_changed = (cur_active_mask != c.last_active_slots);
                    c.last_active_slots = cur_active_mask;
                    if (prev_audio_mode != c.audio_mode || prev_inverted != c.audio_inverted || active_mask_changed) {
                        update_audio_routing(c, true);
                    }
                }
            }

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
                        monitors, active_slots, p_mons, c.layout, c.preserve_aspect_ratio, mon_lays);
                    const auto* my_vp = find_viewport_for_slot(vps, c.guest_slot);
                    if (my_vp) {
                        target_r.left = my_vp->global_rect.left;
                        target_r.top = my_vp->global_rect.top;
                        target_r.right = my_vp->global_rect.right;
                        target_r.bottom = my_vp->global_rect.bottom;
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
                const char* tf_key = (want_fps == "30 FPS") ? "target_30_present_tltr" : "target_60_present_tltr";
                const char* sim_key = (want_fps == "30 FPS") ? "target_30_sim" : "target_60_sim";
                (void)apply_tier_user_setting("Target Simulation", sim_key);
                (void)apply_tier_user_setting("Target Framerate", tf_key);
                if (want_fps == "30 FPS") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "30.0", false);
                } else {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "60.0", false);
                }
            }
            // Continuous frame rate clamp enforcement for Guest to prevent unconstrained render loops
            if (ready && (c.tick_count % 30 == 0)) {
                const std::string& want_fps = c.target_framerate.empty() ? "60 FPS" : c.target_framerate;
                const char* expected_freq = (want_fps == "30 FPS") ? "30.0" : "60.0";
                const auto cur_freq = named_setting_value("ThreeLaneTimeRegulator.DefaultRenderFrequency");
                if (!cur_freq.has_value() || !cur_freq->starts_with(expected_freq)) {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", expected_freq, false);
                    const char* tf_key = (want_fps == "30 FPS") ? "target_30_present_tltr" : "target_60_present_tltr";
                    (void)apply_tier_user_setting("Target Framerate", tf_key);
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
                const std::string& want_fps = (!c.target_framerate.empty() && c.target_framerate == "30 FPS") ? "30 FPS" : "60 FPS";
                const char* tf_key = (want_fps == "30 FPS") ? "target_30_present_tltr" : "target_60_present_tltr";
                const char* sim_key = (want_fps == "30 FPS") ? "target_30_sim" : "target_60_sim";
                (void)apply_tier_user_setting("Target Simulation", sim_key);
                (void)apply_tier_user_setting("Target Framerate", tf_key);
                if (want_fps == "30 FPS") {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "30.0", false);
                } else {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "60.0", false);
                }
            }
            if (ready && (c.tick_count % 60 == 0)) {
                const std::string& want_fps = !c.target_framerate.empty() ? c.target_framerate : "60 FPS";
                const char* expected_freq = (want_fps == "30 FPS") ? "30.0" : "60.0";
                const auto cur_freq = named_setting_value("ThreeLaneTimeRegulator.DefaultRenderFrequency");
                if (!cur_freq.has_value() || !cur_freq->starts_with(expected_freq)) {
                    (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", expected_freq, false);
                    const char* tf_key = (want_fps == "30 FPS") ? "target_30_present_tltr" : "target_60_present_tltr";
                    (void)apply_tier_user_setting("Target Framerate", tf_key);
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
            // 0. Pump message queue for loading placeholder and backdrop windows if active on this thread
            for (std::size_t s = 0; s < 3; ++s) {
                if (c.banner_windows[s] && IsWindow(c.banner_windows[s])) {
                    MSG msg;
                    while (PeekMessageW(&msg, c.banner_windows[s], 0, 0, PM_REMOVE)) {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                }
            }
            for (std::size_t m = 0; m < 4; ++m) {
                HWND b_hwnd = c.backdrop_windows[m];
                if (b_hwnd && IsWindow(b_hwnd)) {
                    MSG msg;
                    while (PeekMessageW(&msg, b_hwnd, 0, 0, PM_REMOVE)) {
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
                                    std::wstring local_app(32768, L'\0');
                                    const auto len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app.data(), 32768);
                                    if (len > 0) {
                                        local_app.resize(len);
                                        for (std::uint32_t s = 1; s <= 3; ++s) {
                                            if (c.guests[s - 1].process || c.guests[s - 1].is_spawning.load(std::memory_order_relaxed)) {
                                                for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                                                    const auto guest_account_dir = std::filesystem::path(local_app) / L"ReSkate" / L"Splitscreen" / (L"GuestProfile_" + std::to_wstring(s)) / L"Game" / L"Skate" / L"data" / L"2" / candidate;
                                                    copy_container_directory(ss_path, guest_account_dir);
                                                }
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

            // 1. Check if any child process has terminated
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

            // Check if any Guest has joined session to trigger safe placement (Slice 2.3)
            for (std::size_t i = 0; i < 3; ++i) {
                if (c.guests[i].process && !c.guests[i].initial_teleported && (c.tick_count % 15 == 0) && ready && multiplayer_session_active()) {
                    const auto m = multiplayer::model();
                    std::size_t connected_guest_count = 0;
                    for (const auto& player : m.roster) {
                        if (player.id != m.local_id && player.connected) {
                            ++connected_guest_count;
                        }
                    }
                    if (connected_guest_count > 0) {
                        c.guests[i].initial_teleported = true;
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] Guest slot {} connected to session; triggering safe ground placement", i + 1);
                        teleport_guest_to_p1(static_cast<std::uint32_t>(i + 1));
                    }
                }
            }

            if (!do_restore_host && c.windows_tiled && (active_guest_count(c) > 0 || is_any_guest_spawning(c)) && (c.tick_count % 15 == 0)) {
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
                        monitors, active_slots, p_mons, c.layout, c.preserve_aspect_ratio, c.monitor_layouts.data());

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
            if (any_active_disconnected) {
                c.join_prompt.reset();
            } else if (c.enabled && ready && (active_guest_count(c) < 3) && !is_any_guest_spawning(c)) {
                const auto xinput_fn = get_xinput_fn();
                if (xinput_fn) {
                    const auto now_ms = current_time_ms();

                    const auto timeout_evt = c.join_prompt.check_timeout(now_ms);
                    if (timeout_evt == JoinPromptEvent::timeout && c.verbose_logging) {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] [Verbose] Join prompt timed out - reset to idle");
                    }

                    const bool online_blocked = is_online_session_blocking_splitscreen();
                    const bool singleplayer_ok = !online_blocked && is_singleplayer_freeskate();
                    const std::uint32_t avail_slot = find_first_available_guest_slot(c);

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
            } else if (active_guest_count(c) >= 3 || is_any_guest_spawning(c)) {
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
    for (const auto& item : snap_items) {
        if (item.wnd && IsWindow(item.wnd)) {
            if (item.dirty_style) {
                make_borderless(item.wnd);
            }
            SetWindowPos(item.wnd, HWND_TOPMOST,
                item.rect.left, item.rect.top,
                item.rect.right - item.rect.left,
                item.rect.bottom - item.rect.top,
                (item.dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    }
    if (do_check_z_order) {
        auto& c = ctx();
        ensure_splitscreen_z_order(c);
    }
    if (spawn_target_slot != 0) {
        spawn_guest(spawn_target_slot, spawn_target_pad);
    } else if (should_spawn_p2) {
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
