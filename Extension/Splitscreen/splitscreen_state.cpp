#include "splitscreen_internal.h"
#include "splitscreen_pacer_model.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include <cmath>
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
std::atomic<std::uint32_t> g_guest_slot{0};
std::atomic<bool> g_verbose_logging{false};
std::atomic<bool> g_show_fps{false};
std::atomic<std::uint32_t> g_p1_pad{0};
std::atomic<std::uint32_t> g_guest_pad{1};
std::atomic<HWND> g_host_window{nullptr};
std::atomic<HWND> g_child_window{nullptr};
std::atomic<HWND> g_banner_window{nullptr};
std::atomic<bool> g_splitscreen_active{false};
std::atomic<std::uint32_t> g_active_guest_count{0};
std::atomic<AudioMode> g_audio_mode{AudioMode::full_both};
std::atomic<std::uint32_t> g_pacer_target_fps_x100{6000};
std::atomic<std::uint32_t> g_pacer_effective_fps_x100{6000};
std::atomic<std::uint32_t> g_pacer_slot_ordinal{0};
std::atomic<std::uint32_t> g_pacer_active_players{1};
std::atomic<std::int64_t> g_pacer_epoch_qpc{0};
std::atomic<bool> g_shared_monitor_tile{false};

ServiceContext& ctx() noexcept {
    static ServiceContext instance;
    return instance;
}

void sync_atomics(const ServiceContext& c) noexcept {
    const bool is_ss = is_splitscreen_active_ctx(c);
    const bool unfocused = c.is_guest || c.enabled || is_ss;
    g_unfocused_render_enabled.store(unfocused, std::memory_order_relaxed);
    g_pad_active.store(unfocused, std::memory_order_relaxed);
    g_is_guest.store(c.is_guest, std::memory_order_relaxed);
    g_guest_slot.store(c.guest_slot, std::memory_order_relaxed);
    g_verbose_logging.store(c.verbose_logging, std::memory_order_relaxed);
    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    g_p1_pad.store(c.p1_pad, std::memory_order_relaxed);
    g_guest_pad.store(c.is_guest ? c.guest_pad_slot : c.p2_pad, std::memory_order_relaxed);
    g_host_window.store(c.host_window, std::memory_order_relaxed);
    g_child_window.store(c.child_window, std::memory_order_relaxed);
    g_banner_window.store(c.banner_window, std::memory_order_relaxed);
    g_splitscreen_active.store(is_ss, std::memory_order_relaxed);
    g_active_guest_count.store(static_cast<std::uint32_t>(active_guest_count(c)), std::memory_order_relaxed);
    g_audio_mode.store(c.audio_mode, std::memory_order_relaxed);

    const double target_fps = parse_pacer_target_fps(c.target_framerate);
    const std::uint32_t target_x100 = (target_fps > 0.0)
        ? static_cast<std::uint32_t>(std::lround(target_fps * 100.0))
        : 0u;
    g_pacer_target_fps_x100.store(target_x100, std::memory_order_relaxed);
    if (!is_ss) {
        g_pacer_effective_fps_x100.store(target_x100, std::memory_order_relaxed);
    }

    const auto pacer_assign = compute_pacer_slot_assignment(
        active_players_mask(c), c.is_guest ? c.guest_slot : 0u);
    g_pacer_slot_ordinal.store(pacer_assign.slot_ordinal, std::memory_order_relaxed);
    g_pacer_active_players.store(pacer_assign.active_players, std::memory_order_relaxed);
    if (c.ipc_state && c.ipc_state->pacer_epoch_qpc != 0) {
        g_pacer_epoch_qpc.store(c.ipc_state->pacer_epoch_qpc, std::memory_order_relaxed);
    }

    bool shared_tile = false;
    if (is_ss) {
        const auto mask = active_players_mask(c);
        const std::uint32_t my_slot = c.is_guest ? ((c.guest_slot < 4u) ? c.guest_slot : 1u) : 0u;
        const std::array<std::uint32_t, 4> mons = (c.is_guest && c.ipc_state)
            ? std::array<std::uint32_t, 4>{
                c.ipc_state->p1_monitor,
                c.ipc_state->p2_monitor,
                c.ipc_state->p3_monitor,
                c.ipc_state->p4_monitor}
            : std::array<std::uint32_t, 4>{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
        const Layout eff_layout = (c.is_guest && c.ipc_state) ? c.ipc_state->layout : c.layout;
        if (eff_layout != Layout::multi_monitor) {
            std::uint32_t active_cnt = 0u;
            for (bool b : mask) {
                if (b) ++active_cnt;
            }
            shared_tile = (active_cnt > 1u);
        } else {
            std::uint32_t same_mon_cnt = 0u;
            for (std::uint32_t s = 0u; s < 4u; ++s) {
                if ((mask[s] || s == my_slot) && mons[s] == mons[my_slot]) {
                    ++same_mon_cnt;
                }
            }
            shared_tile = (same_mon_cnt > 1u);
        }
    }
    g_shared_monitor_tile.store(shared_tile, std::memory_order_relaxed);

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
    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        c.verbose_logging = enabled;
        g_verbose_logging.store(enabled, std::memory_order_relaxed);
        SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_VERBOSE", enabled ? L"1" : L"0");
        if (!c.is_guest && c.ipc_state) {
            c.ipc_state->verbose_logging = enabled;
            ++c.ipc_state->sequence;
        }
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Verbose diagnostic logging {}", enabled ? "ENABLED" : "DISABLED");
    }
    perf_on_verbose_toggled(enabled);
}

Layout get_layout() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.layout;
}

std::uint32_t get_player_monitor(std::uint32_t player_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (player_slot == 0 && !is_splitscreen_active_ctx(c) && c.p1_monitor == 0 && c.host_monitor_index == 0) {
        const auto cur_mon = static_cast<std::uint32_t>(get_window_monitor_index(c.host_window));
        if (cur_mon != 0) {
            c.host_monitor_index = cur_mon;
            c.p1_monitor = cur_mon;
        }
    }
    switch (player_slot) {
        case 0: return c.p1_monitor;
        case 1: return c.p2_monitor;
        case 2: return c.p3_monitor;
        case 3: return c.p4_monitor;
        default: return 0;
    }
}

void set_player_monitor(std::uint32_t player_slot, std::uint32_t monitor_idx) noexcept {
    auto& c = ctx();
    if (c.is_guest) return;
    const auto monitors = enumerate_monitors();
    const std::uint32_t max_mon = monitors.empty() ? 0 : static_cast<std::uint32_t>(monitors.size() - 1);
    const std::uint32_t clamped = std::min(monitor_idx, max_mon);

    bool should_tile = false;
    {
        std::lock_guard lock(c.mutex);
        bool changed = false;
        switch (player_slot) {
            case 0:
                if (c.p1_monitor != clamped) { c.p1_monitor = clamped; c.host_monitor_index = clamped; changed = true; }
                break;
            case 1:
                if (c.p2_monitor != clamped) { c.p2_monitor = clamped; changed = true; }
                break;
            case 2:
                if (c.p3_monitor != clamped) { c.p3_monitor = clamped; changed = true; }
                break;
            case 3:
                if (c.p4_monitor != clamped) { c.p4_monitor = clamped; changed = true; }
                break;
            default:
                break;
        }
        if (!changed) return;

        if (c.ipc_state) {
            c.ipc_state->p1_monitor = c.p1_monitor;
            c.ipc_state->p2_monitor = c.p2_monitor;
            c.ipc_state->p3_monitor = c.p3_monitor;
            c.ipc_state->p4_monitor = c.p4_monitor;
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
            }
            ++c.ipc_state->sequence;
        }

        if (c.child_process || c.windows_tiled || c.is_spawning.load() || active_guest_count(c) > 0) {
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
    {
        std::lock_guard lock(c.mutex);
        const auto monitors = enumerate_monitors();
        const auto resolved = ensure_distinct_monitors_for_layout(
            c.p1_monitor, c.p2_monitor, static_cast<std::uint32_t>(monitors.size()), layout);
        if (c.layout == layout && c.p1_monitor == resolved.p1_monitor && c.p2_monitor == resolved.p2_monitor) return;
        c.layout = layout;
        c.p1_monitor = resolved.p1_monitor;
        c.p2_monitor = resolved.p2_monitor;
        c.host_monitor_index = c.p1_monitor;

        if (!c.is_guest && c.ipc_state) {
            c.ipc_state->layout = layout;
            c.ipc_state->p1_monitor = c.p1_monitor;
            c.ipc_state->p2_monitor = c.p2_monitor;
            c.ipc_state->p3_monitor = c.p3_monitor;
            c.ipc_state->p4_monitor = c.p4_monitor;
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
                c.ipc_state->monitor_layouts[m] = c.monitor_layouts[m];
            }
            ++c.ipc_state->sequence;
        }
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load() || active_guest_count(c) > 0) {
            // Defer tiling to the service tick so pending_preset_update applies per-monitor HDR
            // before tile_windows_edge_to_edge moves the Host window and re-initializes the swapchain.
            c.pending_preset_update.store(true, std::memory_order_relaxed);
            c.pending_tile_windows.store(true, std::memory_order_relaxed);
        }
    }
}

Layout get_monitor_layout(std::size_t monitor_index) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (monitor_index < kMaxMonitors) {
        return c.monitor_layouts[monitor_index];
    }
    return Layout::horizontal;
}

void set_monitor_layout(std::size_t monitor_index, Layout layout) noexcept {
    auto& c = ctx();
    if (monitor_index >= kMaxMonitors) return;
    {
        std::lock_guard lock(c.mutex);
        if (c.monitor_layouts[monitor_index] == layout) return;
        c.monitor_layouts[monitor_index] = layout;
        if (!c.is_guest && c.ipc_state) {
            c.ipc_state->monitor_layouts[monitor_index] = layout;
            ++c.ipc_state->sequence;
        }
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load() || active_guest_count(c) > 0) {
            // Defer tiling so pending_preset_update updates HDR before swapchain re-init.
            c.pending_preset_update.store(true, std::memory_order_relaxed);
            c.pending_tile_windows.store(true, std::memory_order_relaxed);
        }
    }
}

bool is_preserve_aspect_ratio() noexcept {
    return false;
}

void set_preserve_aspect_ratio([[maybe_unused]] bool preserve) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.preserve_aspect_ratio = false;
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_ASPECT", L"0");
    if (!c.is_guest && c.ipc_state) {
        c.ipc_state->preserve_aspect_ratio = false;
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

void update_map_switch_state(bool active, std::int32_t active_slot, std::uint64_t world, std::string_view map_label) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest || !c.ipc_state) return;
    c.ipc_state->map_switch_world = world;
    c.ipc_state->map_switch_active_slot = active_slot;
    std::memset(c.ipc_state->map_switch_destination, 0, sizeof(c.ipc_state->map_switch_destination));
    if (!map_label.empty()) {
        const std::size_t n = (std::min)(map_label.size(), sizeof(c.ipc_state->map_switch_destination) - 1);
        std::memcpy(c.ipc_state->map_switch_destination, map_label.data(), n);
    }
    c.ipc_state->map_switch_active = active;
}

MapSwitchStatus get_map_switch_status() noexcept {
    MapSwitchStatus out{};
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (!c.ipc_state || c.ipc_state->magic != 0x53504C54) return out;
    out.active = c.ipc_state->map_switch_active;
    out.active_slot = c.ipc_state->map_switch_active_slot;
    out.world = c.ipc_state->map_switch_world;
    if (c.ipc_state->map_switch_destination[0] != '\0') {
        const std::size_t max_len = sizeof(c.ipc_state->map_switch_destination) - 1;
        out.map_label.assign(c.ipc_state->map_switch_destination,
            strnlen(c.ipc_state->map_switch_destination, max_len));
    }
    return out;
}

bool is_unfocused_render_enabled() noexcept {
    return g_unfocused_render_enabled.load(std::memory_order_relaxed);
}

bool is_pad_active() noexcept {
    return g_pad_active.load(std::memory_order_relaxed);
}

bool is_shared_monitor_tile() noexcept {
    return g_shared_monitor_tile.load(std::memory_order_relaxed);
}

bool is_guest_spawned(std::uint32_t slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return true;
    if (slot < 1 || slot > 3) return false;
    const auto& g = c.guests[slot - 1];
    if (g.is_spawning.load()) return true;
    if (!g.process) return false;
    DWORD exit_code = 0;
    return GetExitCodeProcess(g.process, &exit_code) && (exit_code == STILL_ACTIVE);
}

bool is_p2_spawned() noexcept {
    return is_guest_spawned(1);
}

std::uint32_t active_guest_count() noexcept {
    return g_active_guest_count.load(std::memory_order_relaxed);
}

std::uint32_t active_player_count() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return static_cast<std::uint32_t>(total_active_players(c));
}

bool is_splitscreen_active() noexcept {
    return g_splitscreen_active.load(std::memory_order_relaxed);
}

std::string status_string() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    const char* role = c.is_guest ? "Guest" : "Host";
    const std::size_t active_cnt = total_active_players(c);
    return std::format("{} (P{}) | {}P | Layout: {} | Pad {}",
        role, c.is_guest ? (c.guest_slot + 1) : 1, active_cnt, layout_name(c.layout),
        c.is_guest ? (c.guest_pad_slot + 1) : (c.p1_pad + 1));
}

void record_host_session(std::uint64_t steam_id, std::uint64_t secret, std::uint16_t port) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return;
    c.loopback_host_active = true;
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

void clear_host_session() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return;
    c.loopback_host_active = false;
    if (c.ipc_state) {
        c.ipc_state->host_session_active = false;
        c.ipc_state->host_steam_id = 0;
        c.ipc_state->host_secret = 0;
        ++c.ipc_state->sequence;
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
