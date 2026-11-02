#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "splitscreen_internal.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Game/Build/20260929/localization.h"
#include "Extension/Settings/named_settings.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/input_capture.h"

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
    namespace loc = game::build::v20260929::localization;
    if (!base || !ready) return;

    static bool s_strings_applied = false;
    static bool s_gave_up = false;
    static unsigned s_attempts = 0;

    if (s_strings_applied || s_gave_up) return;

    // Retry with backoff every 30 ticks to avoid thrashing game memory during startup
    auto& c = ctx();
    if (c.tick_count % 30 != 0) return;

    constexpr unsigned kMaxAttempts = 30;
    if (++s_attempts > kMaxAttempts) {
        s_gave_up = true;
        log_verbose("[Splitscreen] [Verbose] Guest string localization override timed out after {} attempts", kMaxAttempts);
        return;
    }

    const auto matches = [&](std::uintptr_t rva, const auto& prefix) {
        std::array<unsigned char, 19> code{};
        return memory::peek_bytes(base + rva, code.data(), code.size()) &&
               std::memcmp(code.data(), prefix.data(), code.size()) == 0;
    };
    if (!matches(loc::override_store, loc::override_store_prefix) ||
        !matches(loc::override_set, loc::override_set_prefix)) {
        s_gave_up = true;
        log_verbose("[Splitscreen] [Verbose] Localization prefix check failed, skipping guest string overrides");
        return;
    }

    std::uintptr_t loaded = 0;
    if (!memory::peek(base + loc::database_loaded, loaded) || !loaded) return;
    std::uintptr_t table = 0;
    if (!memory::peek(base + loc::databases, table) || !table) return;
    std::int32_t last = 0;
    if (!memory::peek(base + loc::database_last, last) || last < 0 || last > 1024) return;

    std::uintptr_t database = 0;
    for (std::int32_t i = 0; table && i <= last && i < 64; ++i) {
        std::uint32_t in_use = 0;
        if (!memory::peek(table + 16 * i, in_use)) continue;
        if (in_use) continue;
        std::uintptr_t entry = 0;
        if (!memory::peek(table + 16 * i + 8, entry) || !entry) continue;
        if (memory::peek(entry + 0x10, database) && database) break;
    }
    if (!database) return;

    const auto store_fn = reinterpret_cast<std::uintptr_t (*)()>(base + loc::override_store);
    const auto set_fn = reinterpret_cast<bool (*)(std::uintptr_t, const char*, const char*, int)>(base + loc::override_set);
    const std::uintptr_t store = store_fn();
    if (!store) return;

    constexpr const char* quit_ids[] = {
        "ID_QUIT_GAME",
        "ID_MENU_QUIT",
        "ID_MENU_QUIT_GAME",
        "ID_MENU_QUITGAME",
        "ID_PAUSE_QUIT",
        "ID_PAUSE_QUIT_GAME",
        "ID_PAUSE_QUITGAME",
        "ID_QUIT",
        "ID_UI_PAUSE_QUIT",
        "ID_UI_PAUSE_QUIT_GAME",
        "ID_UI_QUIT_GAME",
        "ID_UI_QUIT",
        "ID_LEAVE_GAME",
        "ID_EXIT_GAME",
        "ID_PAUSE_MENU_QUIT",
        "ID_PAUSE_MENU_QUIT_GAME",
        "ID_OPTIONS_QUIT",
        "ID_COMMON_QUIT",
        "ID_COMMON_QUIT_GAME",
        "ID_GLOBAL_QUIT",
        "ID_GLOBAL_QUIT_GAME",
        "ID_MAINMENU_QUIT",
        "ID_MAINMENU_QUIT_GAME",
        "ID_GENERIC_QUIT"
    };

    unsigned count = 0;
    for (const char* id : quit_ids) {
        if (set_fn(store, id, "Dropout", 0)) {
            ++count;
        }
    }
    if (count > 0) {
        s_strings_applied = true;
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Applied guest localization: 'Quit Game' -> 'Dropout' ({} string IDs overridden)", count);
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
        c.ipc_file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SplitscreenIPCState), L"Local\\ReSkateSplitscreenIPC");
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
            if (c.ipc_state) {
                c.ipc_state->magic = 0x53504C54;
                c.ipc_state->version = 1;
                c.ipc_state->sequence = 1;
                strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
                c.ipc_state->optimize_graphics = c.optimize_graphics;
                c.ipc_state->hdr_enabled = is_hdr_enabled();
                c.ipc_state->show_fps = c.show_fps;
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
                c.optimize_graphics = c.ipc_state->optimize_graphics;
                c.hdr_enabled = c.ipc_state->hdr_enabled;
                c.show_fps = c.ipc_state->show_fps;
                g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                c.pending_preset_update.store(true, std::memory_order_relaxed);
                c.pending_fps_update.store(true, std::memory_order_relaxed);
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
    HWND guest_retile_wnd = nullptr;
    RECT guest_target_r{};
    HWND snap_child_wnd = nullptr;
    HWND snap_host_wnd = nullptr;
    RECT snap_child_rect{};
    RECT snap_host_rect{};

    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        if (!c.initialized) return;

        ++c.tick_count;

        // Guest process operation
        if (c.is_guest) {
            apply_guest_strings(base, ready);
            const HWND my_wnd = find_current_process_window();
            if (my_wnd) {
                RECT target_r{};
                const auto monitors = enumerate_monitors();
                if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
                    const auto& m2 = monitors[1];
                    target_r = { m2.left, m2.top, m2.right, m2.bottom };
                } else {
                    const HMONITOR mon = MonitorFromWindow(my_wnd, MONITOR_DEFAULTTOPRIMARY);
                    MONITORINFO mi{sizeof(MONITORINFO)};
                    if (GetMonitorInfoW(mon, &mi)) {
                        const std::uint32_t screen_w = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
                        const std::uint32_t screen_h = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
                        const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
                        target_r.left = mi.rcMonitor.left + static_cast<int>(viewports[1].x);
                        target_r.top = mi.rcMonitor.top + static_cast<int>(viewports[1].y);
                        target_r.right = target_r.left + static_cast<int>(viewports[1].width);
                        target_r.bottom = target_r.top + static_cast<int>(viewports[1].height);
                    }
                }

                if (target_r.right > target_r.left) {
                    RECT cur{};
                    GetWindowRect(my_wnd, &cur);
                    if (!c.windows_tiled || (c.tick_count % 15 == 0)) {
                        if (!c.windows_tiled ||
                            std::abs(cur.left - target_r.left) > 2 ||
                            std::abs(cur.top - target_r.top) > 2 ||
                            std::abs((cur.right - cur.left) - (target_r.right - target_r.left)) > 2 ||
                            std::abs((cur.bottom - cur.top) - (target_r.bottom - target_r.top)) > 2)
                        {
                            guest_retile_wnd = my_wnd;
                            guest_target_r = target_r;
                            c.windows_tiled = true;
                            sync_atomics(c);
                        }
                    }
                }
            }
            // Check IPC state from Host
            if (c.ipc_state && c.ipc_state->magic == 0x53504C54) {
                if (c.ipc_state->sequence != c.last_ipc_sequence) {
                    c.last_ipc_sequence = c.ipc_state->sequence;
                    c.graphics_preset = c.ipc_state->graphics_preset;
                    c.optimize_graphics = c.ipc_state->optimize_graphics;
                    c.hdr_enabled = c.ipc_state->hdr_enabled;
                    c.show_fps = c.ipc_state->show_fps;
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    c.pending_preset_update.store(true, std::memory_order_relaxed);
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                }
            }
            if (c.pending_preset_update.exchange(false) || c.preset_apply_pending) {
                if (c.optimize_graphics) {
                    apply_graphics_overrides(c);
                } else if (c.graphics_overridden) {
                    restore_graphics_overrides(c);
                }
            }
            if (c.pending_fps_update.exchange(false)) {
                (void)change_named_setting("PerfOverlay.DrawFps", c.show_fps ? "1" : "0", false);
            }
        } else {
            // Host process operation:
            if (c.pending_preset_update.exchange(false) || c.preset_apply_pending) {
                if ((c.is_spawning.load() || c.child_pid != 0 || c.child_process) && c.optimize_graphics) {
                    apply_graphics_overrides(c);
                } else if (c.graphics_overridden) {
                    restore_graphics_overrides(c);
                }
            }
            if (c.pending_fps_update.exchange(false)) {
                (void)change_named_setting("PerfOverlay.DrawFps", c.show_fps ? "1" : "0", false);
            }
            if (c.pending_restore_host.exchange(false)) {
                do_restore_host = true;
            }
            if (c.pending_tile_windows.exchange(false)) {
                do_tile_windows = true;
            }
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
                } else if (c.windows_tiled && (c.tick_count % 15 == 0)) {
                    // Verify child and host window rects periodically to snap back if Frostbite resize occurred
                    const auto monitors = enumerate_monitors();
                    RECT expected_p1{};
                    RECT expected_p2{};
                    if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
                        const auto& m1 = monitors[0];
                        const auto& m2 = monitors[1];
                        expected_p1 = { m1.left, m1.top, m1.right, m1.bottom };
                        expected_p2 = { m2.left, m2.top, m2.right, m2.bottom };
                    } else if (c.host_window && IsWindow(c.host_window)) {
                        const HMONITOR monitor = MonitorFromWindow(c.host_window, MONITOR_DEFAULTTOPRIMARY);
                        MONITORINFO mi{sizeof(MONITORINFO)};
                        if (GetMonitorInfoW(monitor, &mi)) {
                            const std::uint32_t screen_w = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
                            const std::uint32_t screen_h = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
                            const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
                            expected_p1.left = mi.rcMonitor.left + static_cast<int>(viewports[0].x);
                            expected_p1.top = mi.rcMonitor.top + static_cast<int>(viewports[0].y);
                            expected_p1.right = expected_p1.left + static_cast<int>(viewports[0].width);
                            expected_p1.bottom = expected_p1.top + static_cast<int>(viewports[0].height);

                            expected_p2.left = mi.rcMonitor.left + static_cast<int>(viewports[1].x);
                            expected_p2.top = mi.rcMonitor.top + static_cast<int>(viewports[1].y);
                            expected_p2.right = expected_p2.left + static_cast<int>(viewports[1].width);
                            expected_p2.bottom = expected_p2.top + static_cast<int>(viewports[1].height);
                        }
                    }

                    if (c.child_window && IsWindow(c.child_window) && (expected_p2.right > expected_p2.left)) {
                        RECT cur_child{};
                        GetWindowRect(c.child_window, &cur_child);
                        if (std::abs(cur_child.left - expected_p2.left) > 2 ||
                            std::abs(cur_child.top - expected_p2.top) > 2 ||
                            std::abs((cur_child.right - cur_child.left) - (expected_p2.right - expected_p2.left)) > 2 ||
                            std::abs((cur_child.bottom - cur_child.top) - (expected_p2.bottom - expected_p2.top)) > 2)
                        {
                            snap_child_wnd = c.child_window;
                            snap_child_rect = expected_p2;
                        }
                    }
                    if (c.host_window && IsWindow(c.host_window) && (expected_p1.right > expected_p1.left)) {
                        RECT cur_host{};
                        GetWindowRect(c.host_window, &cur_host);
                        if (std::abs(cur_host.left - expected_p1.left) > 2 ||
                            std::abs(cur_host.top - expected_p1.top) > 2 ||
                            std::abs((cur_host.right - cur_host.left) - (expected_p1.right - expected_p1.left)) > 2 ||
                            std::abs((cur_host.bottom - cur_host.top) - (expected_p1.bottom - expected_p1.top)) > 2)
                        {
                            snap_host_wnd = c.host_window;
                            snap_host_rect = expected_p1;
                        }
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
                                overlay::notify(overlay::NoticeLevel::info, "Splitscreen",
                                    "Player 2: press START again to join");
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
    } // End of c.mutex lock

    if (guest_retile_wnd) {
        make_borderless(guest_retile_wnd);
        SetWindowPos(guest_retile_wnd, HWND_TOP,
            guest_target_r.left,
            guest_target_r.top,
            guest_target_r.right - guest_target_r.left,
            guest_target_r.bottom - guest_target_r.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return;
    }

    if (do_restore_host) {
        auto& c = ctx();
        c.show_fps = false;
        g_show_fps.store(false, std::memory_order_relaxed);
        (void)change_named_setting("PerfOverlay.DrawFps", "0", false);
        restore_cpu();
        destroy_backdrop_window(c);
        destroy_loading_banner(c);
        restore_graphics_overrides(c);
        restore_host_window(c);
    }
    if (do_tile_windows) {
        auto& c = ctx();
        tile_windows_edge_to_edge(c);
    }
    if (snap_child_wnd) {
        make_borderless(snap_child_wnd);
        SetWindowPos(snap_child_wnd, HWND_TOP,
            snap_child_rect.left, snap_child_rect.top,
            snap_child_rect.right - snap_child_rect.left,
            snap_child_rect.bottom - snap_child_rect.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (snap_host_wnd) {
        make_borderless(snap_host_wnd);
        SetWindowPos(snap_host_wnd, HWND_TOP,
            snap_host_rect.left, snap_host_rect.top,
            snap_host_rect.right - snap_host_rect.left,
            snap_host_rect.bottom - snap_host_rect.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (should_spawn_p2) {
        spawn_p2();
    }

    log_tick_rate();
}

} // namespace dingosdk::splitscreen
