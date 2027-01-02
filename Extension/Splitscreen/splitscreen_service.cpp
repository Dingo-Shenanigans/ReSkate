#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "splitscreen_internal.h"
#include "Extension/Boot/offline_steam.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Scripting/lua_startup.h"
#include "Extension/UI/Overlay/input_capture.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <vector>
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

namespace dingosdk::splitscreen {
using namespace detail;

bool init(std::uintptr_t base) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.initialized) return true;

    c.base = base;
    parse_command_line(c);

    // Host single-player boot stays untouched: zero Job Object, IPC mapping, focus hooks, or threads.
    if (c.is_guest) {
        using PFN_SetProcessInformation = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
            if (auto pfn = reinterpret_cast<PFN_SetProcessInformation>(GetProcAddress(k32, "SetProcessInformation"))) {
                PROCESS_POWER_THROTTLING_STATE throttling{};
                throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
                throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
                throttling.StateMask = 0;
                pfn(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
            }
        }
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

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

        c.ipc_file = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ReSkateSplitscreenIPC");
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(
                MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
            if (c.ipc_state && c.ipc_state->magic == kIpcMagic && c.ipc_state->version == kIpcVersion) {
                c.last_ipc_sequence = c.ipc_state->sequence;
                c.layout = c.ipc_state->layout;
                c.audio_mode = c.ipc_state->audio_mode;
                c.audio_inverted = c.ipc_state->audio_inverted;
                c.host_monitor_index = c.ipc_state->host_monitor_index;
                for (std::size_t i = 0; i < 4; ++i) c.player_monitors[i] = c.ipc_state->player_monitors[i];
                for (std::size_t m = 0; m < kMaxMonitors; ++m) c.monitor_layouts[m] = c.ipc_state->monitor_layouts[m];
                c.verbose_logging = c.verbose_logging || c.ipc_state->verbose_logging;
            }
        }

        start_protoinput_focus_loop();
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Initialized guest instance (slot: {}, pad: {}, layout: {})",
            c.guest_slot, c.guest_pad_slot, layout_name(c.layout));
    }

    c.initialized = true;
    sync_atomics(c);
    return true;
}

void tick(std::uintptr_t, std::uintptr_t, bool ready, bool skater_live) noexcept {
    // Fast path for normal single-player / online play: zero polling, locks, or hooks.
    auto& c_fast = ctx();
    const bool is_guest_now = g_is_guest.load(std::memory_order_relaxed);
    const bool ss_active_now = g_splitscreen_active.load(std::memory_order_relaxed);
    const bool unfocused_now = g_unfocused_render_enabled.load(std::memory_order_relaxed);
    const bool enabled_now = g_splitscreen_enabled.load(std::memory_order_relaxed);
    const bool pending_restore = c_fast.pending_restore_host.load(std::memory_order_relaxed);
    const bool pending_loopback = c_fast.pending_start_loopback.load(std::memory_order_acquire);
    if (!is_guest_now && !ss_active_now && !unfocused_now && !enabled_now && !pending_restore && !pending_loopback) {
        return;
    }

    // Lightweight solo START-to-join poll: zero focus hooks, DXGI changes, IPC, threads, or audio changes.
    if (!is_guest_now && !ss_active_now && !unfocused_now && !pending_restore && !pending_loopback) {
        std::uint32_t solo_spawn_pad = kUnassignedPad;
        {
            auto& c = ctx();
            std::lock_guard lock(c.mutex);
            if (!c.initialized || !c.enabled || !ready) return;
            c.tick_thread_id = GetCurrentThreadId();
            const auto xinput_fn = get_xinput_fn();
            if (!xinput_fn) return;
            const auto now_ms = current_time_ms();
            (void)c.join_prompt.check_timeout(now_ms);
            const bool online_blocked = is_online_session_blocking_splitscreen();
            const bool singleplayer_ok = !online_blocked && is_singleplayer_freeskate();
            std::array<bool, 4> connected{};
            std::array<std::uint16_t, 4> buttons{};
            for (std::uint32_t pad = 0; pad < 4; ++pad) {
                XINPUT_STATE state{};
                DWORD res = ERROR_DEVICE_NOT_CONNECTED;
                { overlay::detail::OverlayInputAccess access; res = xinput_fn(pad, &state); }
                if (res == ERROR_SUCCESS) {
                    connected[pad] = true;
                    buttons[pad] = state.Gamepad.wButtons;
                }
            }
            (void)c.controller_mgr.update({true, false, false, false}, connected);
            const std::uint32_t p1_pad = c.controller_mgr.get_player_pad(0);
            g_p1_pad.store(p1_pad, std::memory_order_relaxed);
            for (std::uint32_t pad = 0; pad < 4; ++pad) {
                if (pad == p1_pad) continue;
                const auto evt = c.join_prompt.update_slot(
                    pad, connected[pad], buttons[pad], now_ms, singleplayer_ok, 1u);
                if (evt == JoinPromptEvent::blocked_by_guard) {
                    overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                        online_blocked ? std::string(kOnlineBlocksSplitscreenToast)
                                       : "Splitscreen can only be initiated in singleplayer freeskate.");
                } else if (evt == JoinPromptEvent::prompt_arm) {
                    overlay::notify(overlay::NoticeLevel::info, "Splitscreen",
                        "Player 2: press START again to join");
                } else if (evt == JoinPromptEvent::confirmed) {
                    solo_spawn_pad = pad;
                    c.join_prompt.complete_spawn_dispatch();
                    break;
                }
            }
        }
        if (solo_spawn_pad != kUnassignedPad) spawn_guest(1u, solo_spawn_pad);
        return;
    }

    if (c_fast.pending_start_loopback.exchange(false, std::memory_order_acq_rel)) {
        start_local_loopback_host_on_client_thread();
    }

    if (!g_is_guest.load(std::memory_order_relaxed)) {
        poll_host_xinput_authoritative();
    } else if (!original_get_foreground_window.load(std::memory_order_acquire)) {
        install_focus_hooks();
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
    bool guest_try_join = false;
    std::uint64_t join_host_id = 0;
    std::uint64_t join_secret = 0;
    std::uint16_t join_port = 0;
    std::array<std::uint8_t, 16> join_token{};
    std::uint32_t join_guest_slot = 1;
    std::vector<std::uint32_t> requested_dropout_slots;
    std::vector<std::uint32_t> teleport_slots;
    struct SnapItem { HWND wnd{}; bool dirty_style{}; RECT rect{}; };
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

        if (c.is_guest) {
            if (!c.ipc_state) {
                if (!c.ipc_file) c.ipc_file = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ReSkateSplitscreenIPC");
                if (c.ipc_file) {
                    c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(
                        MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
                }
            }
            if (c.ipc_state && c.ipc_state->magic == kIpcMagic && c.ipc_state->version == kIpcVersion) {
                if (c.guest_slot >= 1u && c.guest_slot <= 3u) {
                    c.ipc_state->peer_in_world[c.guest_slot] = (ready && skater_live) ? 1u : 0u;
                }
                if (c.ipc_state->xinput_authoritative && c.guest_slot < 4u) {
                    const std::uint32_t auth_pad = c.ipc_state->player_pads[c.guest_slot];
                    const bool auth_conn = c.ipc_state->player_pad_connected[c.guest_slot];
                    const std::uint32_t target_slot = auth_conn ? auth_pad : kUnassignedPad;
                    if (c.guest_pad_slot != target_slot) {
                        c.guest_pad_slot = target_slot;
                        sync_atomics(c);
                    }
                }
                if (c.ipc_state->sequence != c.last_ipc_sequence) {
                    c.last_ipc_sequence = c.ipc_state->sequence;
                    const auto prev_audio_mode = c.audio_mode;
                    const bool prev_inverted = c.audio_inverted;
                    c.audio_mode = c.ipc_state->audio_mode;
                    c.audio_inverted = c.ipc_state->audio_inverted;
                    c.verbose_logging = c.ipc_state->verbose_logging;
                    c.host_monitor_index = c.ipc_state->host_monitor_index;
                    bool layout_changed = (c.layout != c.ipc_state->layout);
                    c.layout = c.ipc_state->layout;
                    for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                        if (c.monitor_layouts[m] != c.ipc_state->monitor_layouts[m]) {
                            c.monitor_layouts[m] = c.ipc_state->monitor_layouts[m];
                            layout_changed = true;
                        }
                    }
                    for (std::size_t i = 0; i < 4; ++i) {
                        if (c.player_monitors[i] != c.ipc_state->player_monitors[i]) {
                            c.player_monitors[i] = c.ipc_state->player_monitors[i];
                            layout_changed = true;
                        }
                    }
                    if (layout_changed) c.windows_tiled = false;
                    sync_atomics(c);
                    const auto cur_mask = active_players_mask(c);
                    const bool mask_changed = (cur_mask != c.last_active_slots);
                    c.last_active_slots = cur_mask;
                    if (mask_changed) c.windows_tiled = false;
                    if (prev_audio_mode != c.audio_mode || prev_inverted != c.audio_inverted || mask_changed) {
                        update_audio_routing(c, true);
                    }
                }

                if (ready && !multiplayer_session_active() &&
                    c.ipc_state->host_session_active && c.ipc_state->host_loopback_port != 0 &&
                    c.ipc_state->host_steam_id != 0) {
                    static std::uint64_t s_last_join_attempt = 0;
                    const auto now_ms = current_time_ms();
                    if (now_ms - s_last_join_attempt > 1500) {
                        s_last_join_attempt = now_ms;
                        guest_try_join = true;
                        join_guest_slot = c.guest_slot;
                        join_host_id = c.ipc_state->host_steam_id;
                        join_secret = c.ipc_state->host_secret;
                        join_port = c.ipc_state->host_loopback_port;
                        std::memcpy(join_token.data(), c.ipc_state->host_loopback_token, 16);
                    }
                }
            }

            if (!c.windows_tiled || (c.tick_count % 60 == 0)) {
                if (const HWND my_wnd = find_current_process_window()) {
                    const auto monitors = enumerate_monitors();
                    if (!monitors.empty()) {
                        bool active_slots[4]{true, false, false, false};
                        if (c.ipc_state) {
                            for (std::size_t s = 0; s < 4; ++s) active_slots[s] = c.ipc_state->active_slots[s];
                        }
                        if (c.guest_slot < 4u) active_slots[c.guest_slot] = true;
                        const auto vps = compute_assigned_viewports_win32(
                            monitors, active_slots, c.player_monitors.data(), c.layout, c.monitor_layouts.data());
                        if (const auto* my_vp = find_viewport_for_slot(vps, c.guest_slot)) {
                            const RECT target_r{my_vp->global_rect.left, my_vp->global_rect.top,
                                                my_vp->global_rect.right, my_vp->global_rect.bottom};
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
                                std::abs((cur.bottom - cur.top) - target_h) > 4) {
                                guest_retile_wnd = my_wnd;
                                guest_retile_dirty_style = style_dirty || !c.windows_tiled;
                                guest_target_r = target_r;
                                c.windows_tiled = true;
                                sync_atomics(c);
                            }
                        }
                    }
                }
            }
        } else {
            if (c.pending_restore_host.exchange(false)) do_restore_host = true;
            if (c.pending_tile_windows.exchange(false)) do_tile_windows = true;
            if (c.ipc_state) {
                const std::uint32_t cur_grab_seq = c.ipc_state->grab_sequence;
                if (cur_grab_seq != c.last_seen_grab_sequence) {
                    c.last_seen_grab_sequence = cur_grab_seq;
                    if (c.ipc_state->grab_playlist_id != 0) {
                        apply_music_grab_on_host(c.ipc_state->grab_playlist_id);
                    }
                }
                for (std::uint32_t slot = 1u; slot <= 3u; ++slot) {
                    if (c.ipc_state->peer_dropout_requested[slot] != 0u) {
                        c.ipc_state->peer_dropout_requested[slot] = 0u;
                        const auto& g = c.guests[slot - 1u];
                        if (g.process || g.is_spawning.load(std::memory_order_relaxed)) {
                            requested_dropout_slots.push_back(slot);
                        }
                    }
                }
            }
            update_identify_windows(c);
            for (HWND banner : c.banner_windows) {
                if (banner && IsWindow(banner)) {
                    MSG msg;
                    while (PeekMessageW(&msg, banner, 0, 0, PM_REMOVE)) {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                }
            }

            bool any_child_terminated = false;
            for (std::size_t i = 0; i < 3; ++i) {
                if (const HANDLE proc = raw_handle(c.guests[i].process)) {
                    DWORD exit_code = 0;
                    if (GetExitCodeProcess(proc, &exit_code) && exit_code != STILL_ACTIVE) {
                        ++c.guests[i].spawn_generation;
                        c.guests[i].process.reset();
                        c.guests[i].thread.reset();
                        c.guests[i].pid = 0;
                        c.guests[i].window = nullptr;
                        c.guests[i].is_spawning.store(false, std::memory_order_relaxed);
                        c.guests[i].initial_teleported = false;
                        any_child_terminated = true;
                    }
                }
            }
            if (any_child_terminated) {
                c.join_prompt.reset();
                if (c.ipc_state) {
                    c.ipc_state->player_count = static_cast<std::uint32_t>(total_active_players(c));
                    const auto mask = active_players_mask(c);
                    for (std::size_t s = 0; s < 4; ++s) {
                        c.ipc_state->active_slots[s] = mask[s];
                        if (!mask[s]) {
                            c.ipc_state->peer_in_world[s] = 0;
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
                            if (player.id == expected_id) slot_connected = true;
                        }
                    }
                    if (!slot_connected && connected_guests >= slot) slot_connected = true;
                    if (is_guest_slot_ready_for_initial_teleport(
                            c.guests[i].process != nullptr,
                            c.guests[i].initial_teleported,
                            peer_in_world,
                            slot_connected)) {
                        teleport_slots.push_back(slot);
                    }
                }
            }

            if (!do_restore_host && c.windows_tiled && is_splitscreen_active_ctx(c) && (c.tick_count % 60 == 0)) {
                do_check_z_order = true;
                const auto monitors = enumerate_monitors();
                if (!monitors.empty()) {
                    bool active_slots[4]{true, false, false, false};
                    for (std::size_t i = 0; i < 3; ++i) {
                        active_slots[i + 1] = (c.guests[i].process != nullptr ||
                                               c.guests[i].is_spawning.load(std::memory_order_relaxed));
                    }
                    const auto vps = compute_assigned_viewports_win32(
                        monitors, active_slots, c.player_monitors.data(), c.layout, c.monitor_layouts.data());
                    if (const auto* vp0 = find_viewport_for_slot(vps, 0); vp0 && c.host_window && IsWindow(c.host_window)) {
                        const RECT exp{vp0->global_rect.left, vp0->global_rect.top, vp0->global_rect.right, vp0->global_rect.bottom};
                        RECT cur{};
                        GetWindowRect(c.host_window, &cur);
                        const bool dirty = (GetWindowLongPtrW(c.host_window, GWL_STYLE) & WS_CAPTION) != 0 ||
                                           (GetWindowLongPtrW(c.host_window, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                        if (dirty || std::abs(cur.left - exp.left) > 4 || std::abs(cur.top - exp.top) > 4 ||
                            std::abs((cur.right - cur.left) - (exp.right - exp.left)) > 4 ||
                            std::abs((cur.bottom - cur.top) - (exp.bottom - exp.top)) > 4) {
                            snap_host_wnd = c.host_window;
                            snap_host_dirty_style = dirty;
                            snap_host_rect = exp;
                        }
                    }
                    for (std::size_t i = 0; i < 3; ++i) {
                        const std::uint32_t slot = static_cast<std::uint32_t>(i + 1);
                        if (!active_slots[slot]) continue;
                        const auto* vpk = find_viewport_for_slot(vps, slot);
                        const HWND gw = c.guests[i].window;
                        if (vpk && gw && IsWindow(gw)) {
                            const RECT exp{vpk->global_rect.left, vpk->global_rect.top, vpk->global_rect.right, vpk->global_rect.bottom};
                            RECT cur{};
                            GetWindowRect(gw, &cur);
                            const bool dirty = (GetWindowLongPtrW(gw, GWL_STYLE) & WS_CAPTION) != 0 ||
                                               (GetWindowLongPtrW(gw, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
                            if (dirty || std::abs(cur.left - exp.left) > 4 || std::abs(cur.top - exp.top) > 4 ||
                                std::abs((cur.right - cur.left) - (exp.right - exp.left)) > 4 ||
                                std::abs((cur.bottom - cur.top) - (exp.bottom - exp.top)) > 4) {
                                snap_items.push_back({gw, dirty, exp});
                            }
                        }
                    }
                }
            }

            const bool any_active_disconnected = !c.controller_mgr.all_active_players_connected(active_players_mask(c));
            const std::size_t cur_active_guests = active_guest_count(c);
            if (any_active_disconnected || cur_active_guests >= 3) {
                c.join_prompt.reset();
            } else if (should_poll_start_to_join(c.enabled, ready, cur_active_guests, any_active_disconnected)) {
                const auto xinput_fn = get_xinput_fn();
                const std::uint32_t avail_slot = find_first_available_guest_slot(c);
                if (xinput_fn && avail_slot != 0) {
                    const auto now_ms = current_time_ms();
                    (void)c.join_prompt.check_timeout(now_ms);
                    const bool online_blocked = is_online_session_blocking_splitscreen();
                    const bool singleplayer_ok = !online_blocked && is_singleplayer_freeskate();
                    for (std::uint32_t pad = 0; pad < 4; ++pad) {
                        if (is_pad_assigned_to_active_player(c, pad)) continue;
                        XINPUT_STATE state{};
                        DWORD res = ERROR_DEVICE_NOT_CONNECTED;
                        { overlay::detail::OverlayInputAccess access; res = xinput_fn(pad, &state); }
                        const bool connected = (res == ERROR_SUCCESS);
                        const auto evt = c.join_prompt.update_slot(
                            pad, connected, connected ? state.Gamepad.wButtons : std::uint16_t{0},
                            now_ms, singleplayer_ok, avail_slot);
                        if (evt == JoinPromptEvent::blocked_by_guard) {
                            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                                online_blocked ? std::string(kOnlineBlocksSplitscreenToast)
                                               : "Splitscreen can only be initiated in singleplayer freeskate.");
                        } else if (evt == JoinPromptEvent::prompt_arm) {
                            overlay::notify(overlay::NoticeLevel::info, "Splitscreen",
                                std::format("Player {}: press START again to join", avail_slot + 1));
                        } else if (evt == JoinPromptEvent::confirmed) {
                            spawn_target_slot = c.join_prompt.target_guest_slot();
                            spawn_target_pad = pad;
                            c.join_prompt.complete_spawn_dispatch();
                            break;
                        }
                    }
                }
            }
        }

        update_audio_routing(c);
    }

    if (guest_try_join) {
        const auto res = multiplayer::join_local_loopback(
            offline_steam::guest_steam_id(join_guest_slot),
            join_host_id, join_secret, join_port, join_token);
        log_verbose("[Splitscreen] [Guest] join_local_loopback(port={}) -> {}", join_port, res);
    }

    for (const std::uint32_t slot : requested_dropout_slots) {
        despawn_guest(slot);
        auto& c = ctx();
        if (c.pending_restore_host.exchange(false)) do_restore_host = true;
        if (c.pending_tile_windows.exchange(false)) do_tile_windows = true;
    }

    for (const std::uint32_t slot : teleport_slots) {
        if (detail::try_teleport_guest_to_p1(slot)) {
            auto& c = ctx();
            std::lock_guard lock(c.mutex);
            if (slot >= 1 && slot <= 3) c.guests[slot - 1].initial_teleported = true;
        }
    }

    if (guest_retile_wnd) {
        if (guest_retile_dirty_style) make_borderless(guest_retile_wnd);
        SetWindowPos(guest_retile_wnd, HWND_TOPMOST,
            guest_target_r.left, guest_target_r.top,
            guest_target_r.right - guest_target_r.left,
            guest_target_r.bottom - guest_target_r.top,
            (guest_retile_dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (guest_apply_res && lua_startup::apply_runtime_display_resolution(
            static_cast<unsigned>(guest_res_w), static_cast<unsigned>(guest_res_h))) {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        c.last_applied_guest_w = guest_res_w;
        c.last_applied_guest_h = guest_res_h;
        c.windows_tiled = false;
    }

    if (do_restore_host) {
        auto& c = ctx();
        bool stop_loopback_now = false;
        bool stop_focus_now = false;
        {
            std::lock_guard lock(c.mutex);
            if (active_guest_count(c) == 0 && !is_any_guest_spawning(c) && !c.is_guest) {
                const bool was_loopback = c.loopback_host_active ||
                                          (c.ipc_state && c.ipc_state->host_session_active);
                c.loopback_host_active = false;
                if (c.ipc_state) {
                    c.ipc_state->host_session_active = false;
                    c.ipc_state->host_steam_id = 0;
                    c.ipc_state->host_secret = 0;
                    c.ipc_state->host_loopback_port = 0;
                    std::memset(c.ipc_state->host_loopback_token, 0, sizeof(c.ipc_state->host_loopback_token));
                    ++c.ipc_state->sequence;
                }
                stop_loopback_now = was_loopback && multiplayer::is_local_loopback_session();
                stop_focus_now = true;
            }
        }
        if (stop_loopback_now) (void)multiplayer::command("stop");
        restore_cpu();
        destroy_loading_banner(c);
        restore_host_window(c);
        reset_audio_routing();
        if (stop_focus_now) stop_protoinput_focus_loop();
    }
    if (do_tile_windows) tile_windows_edge_to_edge(ctx());
    if (snap_host_wnd) {
        if (snap_host_dirty_style) make_borderless(snap_host_wnd);
        SetWindowPos(snap_host_wnd, HWND_TOPMOST, snap_host_rect.left, snap_host_rect.top,
            snap_host_rect.right - snap_host_rect.left, snap_host_rect.bottom - snap_host_rect.top,
            (snap_host_dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    for (const auto& item : snap_items) {
        if (item.wnd && IsWindow(item.wnd)) {
            if (item.dirty_style) make_borderless(item.wnd);
            SetWindowPos(item.wnd, HWND_TOPMOST, item.rect.left, item.rect.top,
                item.rect.right - item.rect.left, item.rect.bottom - item.rect.top,
                (item.dirty_style ? SWP_FRAMECHANGED : 0) | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
        }
    }
    if (do_check_z_order) ensure_splitscreen_z_order(ctx());
    if (spawn_target_slot != 0) spawn_guest(spawn_target_slot, spawn_target_pad);
    log_tick_rate();
}

namespace {
std::atomic<bool> s_guest_rumble{true};
}

bool is_guest_rumble() noexcept { return s_guest_rumble.load(std::memory_order_relaxed); }
void set_guest_rumble(bool rumble) noexcept { s_guest_rumble.store(rumble, std::memory_order_relaxed); }

} // namespace dingosdk::splitscreen
