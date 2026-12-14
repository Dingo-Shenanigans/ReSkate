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

struct GuestInstance {
    std::uint32_t slot{1}; // 1 = Player 2, 2 = Player 3, 3 = Player 4
    HANDLE process{nullptr};
    HANDLE thread{nullptr};
    DWORD pid{0};
    HWND window{nullptr};
    std::uint32_t pad_slot{1};
    std::uint32_t monitor_idx{0};
    std::atomic<bool> is_spawning{false};
    bool connected_to_session{false};
    bool initial_teleported{false};
};

struct ServiceContext {
    std::recursive_mutex mutex;
    std::uintptr_t base{0};
    bool initialized{false};
    bool enabled{true}; // Enabled by default in ReSkate splitscreen mod
    bool verbose_logging{false};
    Layout layout{Layout::horizontal};
    bool preserve_aspect_ratio{false}; // Edge-to-edge tiling is the sole tiling mode
    AudioMode audio_mode{AudioMode::full_both}; // Default to both instances simultaneous stereo audio
    bool audio_inverted{false};
    bool audio_initialized{false};
    std::uint64_t last_audio_apply_ms{0};
    float last_applied_left{-1.0f};
    float last_applied_right{-1.0f};
    float last_applied_master_vol{-1.0f};
    std::array<bool, 4> last_active_slots{false, false, false, false};

    // Controller slot routing (0..3) (Decision 4, Decision 74)
    std::uint32_t p1_pad{0};
    std::uint32_t p2_pad{1};
    std::uint32_t p3_pad{2};
    std::uint32_t p4_pad{3};
    ControllerAssignmentManager controller_mgr;

    // Instance identification and role (Multi-Instance architecture)
    bool is_guest{false};
    std::uint32_t guest_slot{0};
    std::uint32_t guest_pad_slot{1};
    bool loopback_mode{false};

    // Win32 Job Object for automated child process lifecycle (Decision 39)
    HANDLE job_object{nullptr};

    // Multi-instance guest tracking (Slice 6.1, Decisions 9, 74)
    GuestInstance guests[3]{ {1, nullptr, nullptr, 0, nullptr, 1, 0, false, false, false},
                             {2, nullptr, nullptr, 0, nullptr, 2, 0, false, false, false},
                             {3, nullptr, nullptr, 0, nullptr, 3, 0, false, false, false} };

    // Legacy single-guest aliases for backwards compatibility with P2 (guest slot 1)
    HANDLE child_process{nullptr};
    HANDLE child_thread{nullptr};
    DWORD child_pid{0};
    HWND child_window{nullptr};
    std::atomic<bool> is_spawning{false};

    // Window management & tiling tracking (Slice 1.2, Slice 1.9)
    HWND host_window{nullptr};
    RECT original_host_rect{};
    LONG_PTR original_host_style{0};
    LONG_PTR original_host_ex_style{0};
    bool original_placement_saved{false};
    bool windows_tiled{false};
    int last_applied_host_w{0};
    int last_applied_host_h{0};
    int last_applied_guest_w{0};
    int last_applied_guest_h{0};
    std::atomic<bool> pending_restore_host{false};
    std::atomic<bool> pending_tile_windows{false};
    std::atomic<bool> pending_hdr_display_reinit{false};
    DWORD tick_thread_id{0};

    // Temporary loading placeholder windows & monitor identify overlay (Slice 1.4, Slice 6.1, Slice 6.2)
    HWND banner_window{nullptr};
    HWND banner_windows[3]{nullptr, nullptr, nullptr};
    std::vector<HWND> identify_windows;
    std::uint64_t identify_until_ms{0};
    std::atomic<bool> pending_identify_monitors{false};

    // Controller join monitor (Slice 1.7: Two-Step "Press START to Join", Decision 55, Decision 74)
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
    std::string saved_sp_raw_options_str{};
    bool saved_sp_hdr{false};
    std::vector<std::string> discovered_presets;
    bool graphics_overridden{false};
    bool preset_apply_pending{false};
    std::atomic<bool> pending_preset_update{false};
    std::uint32_t fps_reapply_ticks{0};

    // Performance & FPS counter
    bool show_fps{false};
    std::atomic<bool> pending_fps_update{false};

    // Per-monitor HDR settings
    bool hdr_initialized{false};
    std::array<bool, kMaxMonitors> monitor_hdr{false, false, false, false};
    std::uint32_t host_monitor_index{0};
    std::uint32_t p1_monitor{0};
    std::uint32_t p2_monitor{0};
    std::uint32_t p3_monitor{0};
    std::uint32_t p4_monitor{0};
    std::array<Layout, kMaxMonitors> monitor_layouts{Layout::horizontal, Layout::horizontal, Layout::horizontal, Layout::horizontal};
    bool splitscreen_profile_active{false};

    // Cross-instance IPC (Slice 1.8 refinement)
    HANDLE ipc_file{nullptr};
    SplitscreenIPCState* ipc_state{nullptr};
    bool loopback_host_active{false};
    std::uint32_t last_ipc_sequence{0};
    std::uint32_t last_seen_grab_sequence{0};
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
extern std::atomic<std::uint32_t> g_guest_slot;
extern std::atomic<bool> g_verbose_logging;
extern std::atomic<bool> g_show_fps;
extern std::atomic<std::uint32_t> g_p1_pad;
extern std::atomic<std::uint32_t> g_guest_pad;
extern std::atomic<HWND> g_host_window;
extern std::atomic<HWND> g_child_window;
extern std::atomic<HWND> g_banner_window;
extern std::atomic<bool> g_splitscreen_active;
extern std::atomic<std::uint32_t> g_active_guest_count;
extern std::atomic<AudioMode> g_audio_mode;
extern std::atomic<std::uint32_t> g_pacer_target_fps_x100;
extern std::atomic<std::uint32_t> g_pacer_effective_fps_x100;
extern std::atomic<std::uint32_t> g_pacer_slot_ordinal;
extern std::atomic<std::uint32_t> g_pacer_active_players;
extern std::atomic<std::int64_t> g_pacer_epoch_qpc;
extern std::atomic<bool> g_shared_monitor_tile;

inline void sync_legacy_child_fields(ServiceContext& c) noexcept {
    c.child_process = c.guests[0].process;
    c.child_thread = c.guests[0].thread;
    c.child_pid = c.guests[0].pid;
    c.child_window = c.guests[0].window;
    c.banner_window = c.banner_windows[0];
    c.is_spawning.store(c.guests[0].is_spawning.load() || c.guests[1].is_spawning.load() || c.guests[2].is_spawning.load());
}

inline std::size_t active_guest_count(const ServiceContext& c) noexcept {
    std::size_t count = 0;
    for (const auto& g : c.guests) {
        if (g.process != nullptr || g.is_spawning.load()) {
            ++count;
        }
    }
    return count;
}

inline std::size_t total_active_players(const ServiceContext& c) noexcept {
    if (c.is_guest) {
        if (c.ipc_state && c.ipc_state->player_count >= 1 && c.ipc_state->player_count <= 4) {
            return c.ipc_state->player_count;
        }
        return 2;
    }
    return 1 + active_guest_count(c);
}

inline bool is_any_guest_spawning(const ServiceContext& c) noexcept {
    for (const auto& g : c.guests) {
        if (g.is_spawning.load()) return true;
    }
    return c.is_spawning.load();
}

inline std::uint32_t find_first_available_guest_slot(const ServiceContext& c) noexcept {
    for (std::size_t i = 0; i < 3; ++i) {
        if (c.guests[i].process == nullptr && !c.guests[i].is_spawning.load()) {
            return static_cast<std::uint32_t>(i + 1);
        }
    }
    return 0;
}

inline std::array<bool, 4> active_players_mask(const ServiceContext& c) noexcept {
    if (c.is_guest) {
        if (c.ipc_state) {
            std::array<bool, 4> mask{
                c.ipc_state->active_slots[0],
                c.ipc_state->active_slots[1],
                c.ipc_state->active_slots[2],
                c.ipc_state->active_slots[3]
            };
            if (c.guest_slot < 4) mask[c.guest_slot] = true;
            return mask;
        }
        std::array<bool, 4> mask{true, false, false, false};
        if (c.guest_slot < 4) mask[c.guest_slot] = true;
        return mask;
    }
    return {
        true,
        c.guests[0].process != nullptr || c.guests[0].is_spawning.load(std::memory_order_relaxed),
        c.guests[1].process != nullptr || c.guests[1].is_spawning.load(std::memory_order_relaxed),
        c.guests[2].process != nullptr || c.guests[2].is_spawning.load(std::memory_order_relaxed)
    };
}

inline bool is_pad_assigned_to_active_player(const ServiceContext& c, std::uint32_t pad) noexcept {
    if (pad >= 4) return false;
    if (c.controller_mgr.is_pad_assigned_to_active_player(active_players_mask(c), pad)) {
        return true;
    }
    return false;
}

inline bool is_splitscreen_active_ctx(const ServiceContext& c) noexcept {
    if (c.is_guest) return true;
    for (const auto& g : c.guests) {
        if (g.process != nullptr || g.is_spawning.load()) return true;
    }
    return (c.child_process != nullptr) || c.is_spawning.load();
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
void create_loading_banner_window(ServiceContext& c, const ViewportRect& vp, int monitor_left, int monitor_top, std::uint32_t slot = 1) noexcept;
void destroy_loading_banner_for_slot(ServiceContext& c, std::uint32_t slot) noexcept;
void destroy_loading_banner(ServiceContext& c) noexcept;
void update_identify_windows(ServiceContext& c) noexcept;
void destroy_identify_windows(ServiceContext& c) noexcept;

// Focus helpers (splitscreen_focus.cpp)
void start_protoinput_focus_loop() noexcept;
void stop_protoinput_focus_loop() noexcept;

// CPU helpers (splitscreen_cpu.cpp)
void partition_cpu(bool guest) noexcept;
void restore_cpu() noexcept;
void log_tick_rate() noexcept;

// Performance telemetry helpers (splitscreen_perf.cpp)
struct PerfContextSnapshot {
    bool is_guest{false};
    std::uint32_t guest_slot{0};
    std::uint32_t active_players{1};
    std::uintptr_t base{0};
    HWND hwnd{nullptr};
    std::string graphics_preset;
    std::string target_framerate;
    bool optimize_graphics{true};
};
void perf_tick(const PerfContextSnapshot& snap) noexcept;
void perf_on_verbose_toggled(bool enabled) noexcept;
void perf_emit_summary(std::string_view reason, bool flush_log = false) noexcept;
void perf_record_present_timestamp_ns(std::uint64_t now_ns) noexcept;
void perf_current_swapchain_size(std::uint32_t& out_w, std::uint32_t& out_h) noexcept;

// Multi-instance engine resource scaling helpers (splitscreen_scaling.cpp)
std::uint32_t query_logical_core_count_scaling() noexcept;
std::uint64_t query_physical_vram_budget_mb() noexcept;
void trim_process_working_set(std::string_view reason, bool is_transition) noexcept;
void scaling_tick(bool is_guest, std::uint32_t active_players, bool ready) noexcept;
void request_scaling_reapply() noexcept;

// Graphics helpers (splitscreen_graphics.cpp)
bool detect_system_hdr() noexcept;
std::size_t resolve_target_monitor_index_for_slot(const ServiceContext& c, std::uint32_t slot) noexcept;
std::size_t resolve_target_monitor_index(const ServiceContext& c, bool for_guest) noexcept;
bool resolve_hdr_for_slot(const ServiceContext& c, std::uint32_t slot) noexcept;
bool resolve_hdr_for_role(const ServiceContext& c, bool for_guest) noexcept;
void restore_graphics_overrides(ServiceContext& c) noexcept;

// Input helpers (splitscreen_input.cpp)
PFN_XInputGetState get_xinput_fn() noexcept;
DWORD WINAPI hooked_xinput_set_state(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration);
void poll_host_xinput_authoritative(bool force_probe_empty = false) noexcept;
void update_host_controller_assignments(ServiceContext& c) noexcept;

// Audio helpers (splitscreen_audio.cpp)
void update_audio_routing(ServiceContext& c, bool force = false) noexcept;
void reset_audio_routing() noexcept;
bool query_wasapi_master_volume(float& out_volume) noexcept;
bool apply_wasapi_master_volume(float volume) noexcept;
void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept;
void apply_music_grab_on_host(std::uint32_t playlist_id) noexcept;

// Spawn helpers (splitscreen_spawn.cpp)
HANDLE create_child_job_object() noexcept;
void parse_command_line(ServiceContext& c) noexcept;
bool is_singleplayer_freeskate() noexcept;
void begin_guest_dropout_exit(unsigned next_state) noexcept;
bool try_teleport_guest_to_p1(std::uint32_t slot) noexcept;

// Pacer equalization helpers (splitscreen_pacer.cpp)
void pacer_update_equalization_ipc(
    SplitscreenIPCState* ipc,
    std::uint32_t my_slot,
    const std::array<bool, 4>& active_slots,
    bool ready,
    std::string_view target_framerate) noexcept;

} // namespace dingosdk::splitscreen::detail
