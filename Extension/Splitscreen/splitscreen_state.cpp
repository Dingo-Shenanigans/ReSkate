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
std::atomic<HWND> g_banner_window{nullptr};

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
    g_banner_window.store(c.banner_window, std::memory_order_relaxed);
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

void set_layout(Layout layout) noexcept {
    auto& c = ctx();
    bool should_tile = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.layout == layout) return;
        c.layout = layout;
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            should_tile = true;
        }
    }
    if (should_tile) {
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
    bool should_tile = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.preserve_aspect_ratio == preserve) return;
        c.preserve_aspect_ratio = preserve;
        SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_ASPECT", preserve ? L"1" : L"0");
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            should_tile = true;
        }
    }
    if (should_tile) {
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
    const auto name = audio_mode_name(mode);
    const std::wstring wide_name(name.begin(), name.end());
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO", wide_name.c_str());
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

std::string status_string() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    const char* role = c.is_guest ? "Guest (Instance 2)" : "Host (Instance 1)";
    const char* p2_status = c.is_spawning.load() ? "Spawning..." : (c.child_process ? "Running" : (c.join_prompt.is_armed() ? "Armed (Press START again)" : "Idle"));
    return std::format(
        "Multi-Instance [{}] | P1: Pad {} | P2: Pad {} ({}) | Layout: {} | Aspect: {} | OptGraphics: {} | HDR: {} | FPS: {} | Audio: {}",
        role, c.p1_pad + 1, c.p2_pad + 1, p2_status, layout_name(c.layout),
        c.preserve_aspect_ratio ? "16:9 Preserved" : "Fill Screen",
        c.optimize_graphics ? c.graphics_preset : "Disabled",
        c.hdr_enabled ? "Enabled" : "Disabled",
        c.show_fps ? "On" : "Off",
        audio_mode_name(c.audio_mode));
}

} // namespace dingosdk::splitscreen
