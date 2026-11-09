#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include <format>
#include <mutex>
#include <string>

namespace dingosdk::splitscreen {
namespace detail {

PFN_XInputSetState original_xinput_set_state = nullptr;
PFN_GetForegroundWindow original_get_foreground_window = nullptr;
PFN_GetActiveWindow original_get_active_window = nullptr;
PFN_GetFocus original_get_focus = nullptr;
PFN_IsIconic original_is_iconic = nullptr;

// Lock-free atomics for high-frequency engine hooks (window_proc, focus hooks, and XInput polls)
std::atomic<bool> g_unfocused_render_enabled{false};
std::atomic<bool> g_pad_active{true};
std::atomic<bool> g_is_guest{false};
std::atomic<bool> g_verbose_logging{true};
std::atomic<bool> g_show_fps{false};
std::atomic<std::uint32_t> g_p1_pad{0};
std::atomic<std::uint32_t> g_guest_pad{1};
std::atomic<HWND> g_host_window{nullptr};
std::atomic<HWND> g_child_window{nullptr};
std::atomic<HWND> g_backdrop_window{nullptr};
std::atomic<HWND> g_backdrop_window_secondary{nullptr};
std::atomic<HWND> g_banner_window{nullptr};
std::atomic<bool> g_splitscreen_active{false};
std::atomic<AudioMode> g_audio_mode{AudioMode::full_both};

ServiceContext& ctx() noexcept {
    static ServiceContext instance;
    return instance;
}

void sync_atomics(const ServiceContext& c) noexcept {
    const bool unfocused = c.is_guest || c.enabled;
    g_unfocused_render_enabled.store(unfocused, std::memory_order_relaxed);
    g_pad_active.store(c.enabled || c.is_guest, std::memory_order_relaxed);
    g_is_guest.store(c.is_guest, std::memory_order_relaxed);
    g_verbose_logging.store(c.verbose_logging, std::memory_order_relaxed);
    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    g_p1_pad.store(c.p1_pad, std::memory_order_relaxed);
    g_guest_pad.store(c.is_guest ? c.guest_pad_slot : c.p2_pad, std::memory_order_relaxed);
    g_host_window.store(c.host_window, std::memory_order_relaxed);
    g_child_window.store(c.child_window, std::memory_order_relaxed);
    g_backdrop_window.store(c.backdrop_window, std::memory_order_relaxed);
    g_backdrop_window_secondary.store(c.backdrop_window_secondary, std::memory_order_relaxed);
    g_banner_window.store(c.banner_window, std::memory_order_relaxed);
    const bool is_ss = is_splitscreen_active_ctx(c);
    g_splitscreen_active.store(is_ss, std::memory_order_relaxed);
    g_audio_mode.store(c.audio_mode, std::memory_order_relaxed);
    if (unfocused) {
        start_protoinput_focus_loop();
    } else {
        stop_protoinput_focus_loop();
    }
}

} // namespace detail

using namespace detail;

bool is_enabled() noexcept {
    return g_unfocused_render_enabled.load(std::memory_order_relaxed);
}

void set_enabled(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.enabled = enabled;
    sync_atomics(c);
    if (!enabled && c.child_process) {
        despawn_p2();
    }
}

bool is_verbose_logging() noexcept {
    return g_verbose_logging.load(std::memory_order_relaxed);
}

void set_verbose_logging(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.verbose_logging = enabled;
    g_verbose_logging.store(enabled, std::memory_order_relaxed);
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_VERBOSE", enabled ? L"1" : L"0");
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Verbose diagnostic logging {}", enabled ? "ENABLED" : "DISABLED");
}

Layout get_layout() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.layout;
}

std::uint32_t get_player_monitor(std::uint32_t player_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return (player_slot == 0) ? c.p1_monitor : c.p2_monitor;
}

void set_player_monitor(std::uint32_t player_slot, std::uint32_t monitor_idx) noexcept {
    auto& c = ctx();
    if (c.is_guest) return;
    const auto monitors = enumerate_monitors();

    bool should_tile = false;
    {
        std::lock_guard lock(c.mutex);
        const auto resolved = resolve_player_monitors_on_change(
            c.p1_monitor, c.p2_monitor, player_slot, monitor_idx,
            static_cast<std::uint32_t>(monitors.size()), c.layout);
        if (c.p1_monitor == resolved.p1_monitor && c.p2_monitor == resolved.p2_monitor) return;
        c.p1_monitor = resolved.p1_monitor;
        c.p2_monitor = resolved.p2_monitor;
        c.host_monitor_index = c.p1_monitor;

        if (c.ipc_state) {
            c.ipc_state->p1_monitor = c.p1_monitor;
            c.ipc_state->p2_monitor = c.p2_monitor;
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
            }
            ++c.ipc_state->sequence;
        }

        if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            c.pending_preset_update.store(true, std::memory_order_relaxed);
            c.windows_tiled = false;
            should_tile = true;
        }
    }
    if (should_tile) {
        c.pending_tile_windows.store(true, std::memory_order_relaxed);
    }
}

void set_layout(Layout layout) noexcept {
    auto& c = ctx();
    bool should_tile_now = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.layout == layout) return;
        c.layout = layout;

        const auto monitors = enumerate_monitors();
        const auto resolved = ensure_distinct_monitors_for_layout(
            c.p1_monitor, c.p2_monitor, static_cast<std::uint32_t>(monitors.size()), layout);
        c.p1_monitor = resolved.p1_monitor;
        c.p2_monitor = resolved.p2_monitor;
        c.host_monitor_index = c.p1_monitor;

        if (!c.is_guest && c.ipc_state) {
            c.ipc_state->layout = layout;
            c.ipc_state->p1_monitor = c.p1_monitor;
            c.ipc_state->p2_monitor = c.p2_monitor;
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
            }
            ++c.ipc_state->sequence;
        }
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            c.pending_preset_update.store(true, std::memory_order_relaxed);
            if (c.tick_thread_id != 0 && GetCurrentThreadId() != c.tick_thread_id) {
                c.pending_tile_windows.store(true, std::memory_order_relaxed);
            } else {
                should_tile_now = true;
            }
        }
    }
    if (should_tile_now) {
        tile_windows_edge_to_edge(c);
    }
}

bool is_preserve_aspect_ratio() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.preserve_aspect_ratio;
}

void set_preserve_aspect_ratio(bool preserve) noexcept {
    auto& c = ctx();
    bool should_tile_now = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.preserve_aspect_ratio == preserve) return;
        c.preserve_aspect_ratio = preserve;
        SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_ASPECT", preserve ? L"1" : L"0");
        if (!c.is_guest && c.ipc_state) {
            c.ipc_state->preserve_aspect_ratio = preserve;
            ++c.ipc_state->sequence;
        }
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            c.pending_preset_update.store(true, std::memory_order_relaxed);
            if (c.tick_thread_id != 0 && GetCurrentThreadId() != c.tick_thread_id) {
                c.pending_tile_windows.store(true, std::memory_order_relaxed);
            } else {
                should_tile_now = true;
            }
        }
    }
    if (should_tile_now) {
        tile_windows_edge_to_edge(c);
    }
}

AudioMode get_audio_mode() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.audio_mode;
}

void set_audio_mode(AudioMode mode) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.audio_mode == mode) return;
    c.audio_mode = mode;
    g_audio_mode.store(mode, std::memory_order_relaxed);
    const auto name = audio_mode_name(mode);
    const std::wstring wide_name(name.begin(), name.end());
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO", wide_name.c_str());
    if (c.ipc_state) {
        c.ipc_state->audio_mode = mode;
        ++c.ipc_state->sequence;
    }
    update_audio_routing(c, true);
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Audio mode changed to {}", name);
}

std::size_t monitor_count() noexcept {
    return enumerate_monitors().size();
}

bool is_guest() noexcept {
    return g_is_guest.load(std::memory_order_relaxed);
}

std::uint32_t guest_slot() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.guest_slot;
}

bool is_unfocused_render_enabled() noexcept {
    return g_unfocused_render_enabled.load(std::memory_order_relaxed);
}

bool is_pad_active() noexcept {
    return g_pad_active.load(std::memory_order_relaxed);
}

bool is_p2_spawned() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return true;
    if (c.is_spawning.load()) return true;
    if (!c.child_process) return false;
    DWORD exit_code = 0;
    return GetExitCodeProcess(c.child_process, &exit_code) && (exit_code == STILL_ACTIVE);
}

bool is_splitscreen_active() noexcept {
    return g_splitscreen_active.load(std::memory_order_relaxed);
}

std::string status_string() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    const char* role = c.is_guest ? "Guest (Instance 2)" : "Host (Instance 1)";
    const char* p2_status = c.is_spawning.load() ? "Spawning..." : (c.child_process ? "Running" : (c.join_prompt.is_armed() ? "Armed (Press START again)" : "Idle"));
    const bool active_hdr = resolve_hdr_for_role(c, c.is_guest);
    return std::format(
        "Multi-Instance [{}] | P1: Pad {} | P2: Pad {} ({}) | Layout: {} | Aspect: {} | OptGraphics: {} | HDR: {} | FPS: {} | Audio: {}",
        role, c.p1_pad + 1, c.p2_pad + 1, p2_status, layout_name(c.layout),
        c.preserve_aspect_ratio ? "16:9 Preserved" : "Fill Screen",
        c.optimize_graphics ? c.graphics_preset : "Disabled",
        active_hdr ? "Enabled" : "Disabled",
        c.show_fps ? "On" : "Off",
        audio_mode_name(c.audio_mode));
}

void record_host_session(std::uint64_t steam_id, std::uint64_t secret, std::uint16_t port) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (!c.ipc_file) {
        c.ipc_file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            sizeof(SplitscreenIPCState), L"Local\\ReSkateSplitscreenIPC");
    }
    if (c.ipc_file && !c.ipc_state) {
        c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(
            MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
    }
    if (c.ipc_state) {
        c.ipc_state->host_steam_id = steam_id;
        c.ipc_state->host_secret = secret;
        c.ipc_state->host_port = port;
        c.ipc_state->host_session_active = true;
        ++c.ipc_state->sequence;
        log_verbose("[Splitscreen] [Session] Recorded host session into IPC: steam_id={:#x}, secret={:#x}, port={}",
            steam_id, secret, port);
    }
}

void get_host_session_info(std::uint64_t& out_steam_id, std::uint64_t& out_secret) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (!c.ipc_state) {
        if (!c.ipc_file) {
            c.ipc_file = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ReSkateSplitscreenIPC");
        }
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(
                MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
        }
    }
    if (c.ipc_state && c.ipc_state->magic == 0x53504C54) {
        out_steam_id = c.ipc_state->host_steam_id;
        out_secret = c.ipc_state->host_secret;
    }
}

} // namespace dingosdk::splitscreen
