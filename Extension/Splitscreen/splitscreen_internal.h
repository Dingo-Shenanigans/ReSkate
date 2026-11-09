#pragma once
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/path_text.h"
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
    bool audio_inverted{false};
    bool audio_initialized{false};
    std::uint64_t last_audio_apply_ms{0};
    float last_applied_left{-1.0f};
    float last_applied_right{-1.0f};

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

    // Window management & tiling tracking (Slice 1.2, Slice 1.9)
    HWND host_window{nullptr};
    HWND child_window{nullptr};
    RECT original_host_rect{};
    LONG_PTR original_host_style{0};
    LONG_PTR original_host_ex_style{0};
    bool original_placement_saved{false};
    bool windows_tiled{false};
    std::atomic<bool> pending_restore_host{false};
    std::atomic<bool> pending_tile_windows{false};
    DWORD tick_thread_id{0};

    // Temporary loading placeholder window on Viewport 2 & full-monitor backing layer (Slice 1.4, Slice 1.9)
    HWND banner_window{nullptr};
    HWND backdrop_window{nullptr};
    HWND backdrop_window_secondary{nullptr};
    std::vector<HWND> identify_windows;
    std::uint64_t identify_until_ms{0};
    std::atomic<bool> pending_identify_monitors{false};

    // Controller join monitor (Slice 1.7: Two-Step "Press START to Join", Decision 55)
    JoinPromptStateMachine join_prompt;
    std::uint64_t tick_count{0};

    // Graphics optimization (Slice 1.8, Decision 56)
    bool optimize_graphics{true};
    std::string graphics_preset{};
    std::string target_framerate{};
    std::string options_str{};
    std::string saved_sp_preset{};
    std::string saved_sp_target_framerate{};
    std::string saved_sp_options_str{};
    bool saved_sp_hdr{false};
    std::vector<std::string> discovered_presets;
    bool graphics_overridden{false};
    bool preset_apply_pending{false};
    std::atomic<bool> pending_preset_update{false};
    std::uint32_t fps_reapply_ticks{0};
    std::vector<std::pair<std::string, std::string>> saved_graphics_settings;
    std::string saved_tier_user_settings;

    // Performance & FPS counter
    bool show_fps{false};
    std::atomic<bool> pending_fps_update{false};

    // Per-monitor HDR settings
    bool hdr_initialized{false};
    std::array<bool, kMaxMonitors> monitor_hdr{false, false, false, false};
    std::uint32_t host_monitor_index{0};
    std::uint32_t p1_monitor{0};
    std::uint32_t p2_monitor{1};
    bool splitscreen_profile_active{false};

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
extern std::atomic<HWND> g_backdrop_window_secondary;
extern std::atomic<HWND> g_banner_window;
extern std::atomic<bool> g_splitscreen_active;
extern std::atomic<AudioMode> g_audio_mode;

inline bool is_splitscreen_active_ctx(const ServiceContext& c) noexcept {
    return c.is_guest || (c.child_process != nullptr) || c.is_spawning.load() || c.splitscreen_profile_active;
}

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
std::size_t get_window_monitor_index(HWND hwnd) noexcept;
void make_borderless(HWND hwnd) noexcept;
void tile_windows_edge_to_edge(ServiceContext& c) noexcept;
void ensure_splitscreen_z_order(ServiceContext& c) noexcept;
void restore_host_window(ServiceContext& c) noexcept;
HWND get_effective_game_window() noexcept;
void destroy_loading_banner(ServiceContext& c) noexcept;
void destroy_backdrop_window(ServiceContext& c) noexcept;
void update_identify_windows(ServiceContext& c) noexcept;
void destroy_identify_windows(ServiceContext& c) noexcept;

// Focus helpers (splitscreen_focus.cpp)
void start_protoinput_focus_loop() noexcept;
void stop_protoinput_focus_loop() noexcept;

// CPU helpers (splitscreen_cpu.cpp)
void partition_cpu(bool guest) noexcept;
void restore_cpu() noexcept;
void log_tick_rate() noexcept;

// Graphics helpers (splitscreen_graphics.cpp)
bool detect_system_hdr() noexcept;
std::size_t resolve_target_monitor_index(const ServiceContext& c, bool for_guest) noexcept;
bool resolve_hdr_for_role(const ServiceContext& c, bool for_guest) noexcept;
void apply_graphics_overrides(ServiceContext& c) noexcept;
void restore_graphics_overrides(ServiceContext& c) noexcept;

// Input helpers (splitscreen_input.cpp)
PFN_XInputGetState get_xinput_fn() noexcept;
DWORD WINAPI hooked_xinput_set_state(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration);

// Audio helpers (splitscreen_audio.cpp)
void update_audio_routing(ServiceContext& c, bool force = false) noexcept;
void reset_audio_routing() noexcept;
bool is_center_mix_music_active() noexcept;
void process_music_stream(void* buffer, std::uint32_t frames, std::uint32_t channels) noexcept;

// Spawn helpers (splitscreen_spawn.cpp)
HANDLE create_child_job_object() noexcept;
void parse_command_line(ServiceContext& c) noexcept;
bool is_singleplayer_freeskate() noexcept;

} // namespace dingosdk::splitscreen::detail
