#pragma once
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <Windows.h>
#include <XInput.h>

namespace dingosdk::splitscreen::detail {

using PFN_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using PFN_XInputSetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
using PFN_GetForegroundWindow = HWND(WINAPI*)();
using PFN_GetActiveWindow = HWND(WINAPI*)();
using PFN_GetFocus = HWND(WINAPI*)();
using PFN_IsIconic = BOOL(WINAPI*)(HWND);

struct ServiceContext {
    std::recursive_mutex mutex;
    std::uintptr_t base{0};
    bool initialized{false};
    bool enabled{true}; // Enabled by default in ReSkate splitscreen mod
    bool verbose_logging{true};
    Layout layout{Layout::horizontal};
    bool preserve_aspect_ratio{true}; // Default to 16:9 preserved (undistorted aspect ratio)
    AudioMode audio_mode{AudioMode::full_both}; // Default to both instances simultaneous stereo audio

    // Controller slot routing (0..3)
    std::uint32_t p1_pad{0};
    std::uint32_t p2_pad{1};

    // Instance identification and role (Multi-Instance architecture)
    bool is_guest{false};
    std::uint32_t guest_slot{0};
    std::uint32_t guest_pad_slot{1};
    bool loopback_mode{false};

    // Win32 Job Object for automated child process lifecycle (Decision 39)
    HANDLE job_object{nullptr};

    // Secondary process tracking (Slice 1.1)
    HANDLE child_process{nullptr};
    HANDLE child_thread{nullptr};
    DWORD child_pid{0};
    std::atomic<bool> is_spawning{false};

    // Window management & tiling tracking (Slice 1.2)
    HWND host_window{nullptr};
    HWND child_window{nullptr};
    RECT original_host_rect{};
    LONG_PTR original_host_style{0};
    bool original_placement_saved{false};
    bool windows_tiled{false};
    std::atomic<bool> pending_restore_host{false};
    std::atomic<bool> pending_tile_windows{false};

    // Temporary loading placeholder window on Viewport 2 (Slice 1.4, Decision 41)
    HWND banner_window{nullptr};
    HWND backdrop_window{nullptr};

    // Controller join monitor (Slice 1.7: Two-Step "Press START to Join", Decision 55)
    JoinPromptStateMachine join_prompt;
    std::uint64_t tick_count{0};

    // Graphics optimization (Slice 1.8, Decision 56)
    bool optimize_graphics{true};
    std::string graphics_preset{"Low"};
    std::vector<std::string> discovered_presets;
    bool graphics_overridden{false};
    bool preset_apply_pending{false};
    std::atomic<bool> pending_preset_update{false};
    std::vector<std::pair<std::string, std::string>> saved_graphics_settings;

    // Performance & FPS counter
    bool show_fps{false};
    std::atomic<bool> pending_fps_update{false};

    // HDR Inheritance
    bool hdr_enabled{false};

    // Cross-instance IPC (Slice 1.8 refinement)
    HANDLE ipc_file{nullptr};
    SplitscreenIPCState* ipc_state{nullptr};
    std::uint32_t last_ipc_sequence{0};
};

ServiceContext& ctx() noexcept;

extern PFN_XInputSetState original_xinput_set_state;
extern PFN_GetForegroundWindow original_get_foreground_window;
extern PFN_GetActiveWindow original_get_active_window;
extern PFN_GetFocus original_get_focus;
extern PFN_IsIconic original_is_iconic;

// Lock-free atomics for high-frequency engine hooks (window_proc, focus hooks, and XInput polls)
extern std::atomic<bool> g_unfocused_render_enabled;
extern std::atomic<bool> g_pad_active;
extern std::atomic<bool> g_is_guest;
extern std::atomic<bool> g_verbose_logging;
extern std::atomic<bool> g_show_fps;
extern std::atomic<std::uint32_t> g_p1_pad;
extern std::atomic<std::uint32_t> g_guest_pad;
extern std::atomic<HWND> g_host_window;
extern std::atomic<HWND> g_child_window;
extern std::atomic<HWND> g_backdrop_window;
extern std::atomic<HWND> g_banner_window;

void sync_atomics(const ServiceContext& c) noexcept;

template <typename... Args>
void log_verbose(std::format_string<Args...> fmt, Args&&... args) {
    auto& c = ctx();
    if (!c.verbose_logging) return;
    try {
        logging::log(logging::Level::info, logging::Channel::runtime, fmt, std::forward<Args>(args)...);
    } catch (...) {}
}

// Windows management helpers (splitscreen_windows.cpp)
HWND find_current_process_window() noexcept;
HWND find_child_process_window(DWORD child_pid) noexcept;
std::vector<RECT> enumerate_monitors() noexcept;
void make_borderless(HWND hwnd) noexcept;
void tile_windows_edge_to_edge(ServiceContext& c) noexcept;
void restore_host_window(ServiceContext& c) noexcept;
HWND get_effective_game_window() noexcept;
void destroy_loading_banner(ServiceContext& c) noexcept;
void destroy_backdrop_window(ServiceContext& c) noexcept;

// Focus helpers (splitscreen_focus.cpp)
void start_protoinput_focus_loop() noexcept;
void stop_protoinput_focus_loop() noexcept;

// CPU helpers (splitscreen_cpu.cpp)
DWORD_PTR half_affinity_mask(DWORD_PTR system_mask, bool upper_half) noexcept;
void partition_cpu(bool guest) noexcept;
void restore_cpu() noexcept;
void log_tick_rate() noexcept;

// Graphics helpers (splitscreen_graphics.cpp)
bool detect_system_hdr() noexcept;
void apply_graphics_overrides(ServiceContext& c) noexcept;
void restore_graphics_overrides(ServiceContext& c) noexcept;

// Input helpers (splitscreen_input.cpp)
PFN_XInputGetState get_xinput_fn() noexcept;
DWORD WINAPI hooked_xinput_set_state(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration);

// Spawn helpers (splitscreen_spawn.cpp)
HANDLE create_child_job_object() noexcept;
void parse_command_line(ServiceContext& c) noexcept;
bool is_singleplayer_freeskate() noexcept;

} // namespace dingosdk::splitscreen::detail
