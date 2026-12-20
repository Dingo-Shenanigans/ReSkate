#pragma once
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/path_text.h"
#include <atomic>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <string>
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

struct HandleCloser {
    void operator()(void* h) const noexcept {
        if (h) CloseHandle(static_cast<HANDLE>(h));
    }
};

inline std::shared_ptr<void> own_handle(HANDLE h) noexcept {
    return h ? std::shared_ptr<void>(h, HandleCloser{}) : std::shared_ptr<void>{};
}

inline HANDLE raw_handle(const std::shared_ptr<void>& h) noexcept {
    return h ? static_cast<HANDLE>(h.get()) : nullptr;
}

struct GuestInstance {
    std::uint32_t slot{1}; // 1 = P2, 2 = P3, 3 = P4
    std::shared_ptr<void> process;
    std::shared_ptr<void> thread;
    DWORD pid{0};
    HWND window{nullptr};
    std::uint32_t pad_slot{1};
    std::uint32_t monitor_idx{0};
    std::uint64_t spawn_generation{0};
    std::atomic<bool> is_spawning{false};
    bool initial_teleported{false};
};

struct ServiceContext {
    std::recursive_mutex mutex;
    std::uintptr_t base{0};
    bool initialized{false};
    bool host_resources_ready{false};
    bool enabled{false}; // Defaults to false: zero single-player boot hooks/threads/IPC.
    bool verbose_logging{false};
    Layout layout{Layout::horizontal};
    AudioMode audio_mode{AudioMode::full_both};
    bool audio_inverted{false};
    bool audio_initialized{false};
    std::uint64_t last_audio_apply_ms{0};
    float last_applied_left{-1.0f};
    float last_applied_right{-1.0f};
    float last_applied_master_vol{-1.0f};
    bool host_vo_muted_for_spatial{false};
    std::int32_t saved_host_vo_volume{-1};
    std::array<bool, 4> last_active_slots{false, false, false, false};

    ControllerAssignmentManager controller_mgr;

    // Instance role
    bool is_guest{false};
    std::uint32_t guest_slot{0};
    std::uint32_t guest_pad_slot{1};

    // Win32 Job Object for automated child cleanup on Host exit
    HANDLE job_object{nullptr};

    // Active guests (index 0 = P2 / slot 1, 1 = P3 / slot 2, 2 = P4 / slot 3)
    GuestInstance guests[3]{
        {1, {}, {}, 0, nullptr, 1, 0, 0, false, false},
        {2, {}, {}, 0, nullptr, 2, 0, 0, false, false},
        {3, {}, {}, 0, nullptr, 3, 0, 0, false, false}
    };

    // Window management & tiling state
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
    std::atomic<bool> pending_start_loopback{false};
    DWORD tick_thread_id{0};

    // Loading placeholder & monitor identify overlays
    HWND banner_windows[3]{nullptr, nullptr, nullptr};
    std::vector<HWND> identify_windows;
    std::uint64_t identify_until_ms{0};
    std::atomic<bool> pending_identify_monitors{false};

    // Two-step controller join state machine
    JoinPromptStateMachine join_prompt;
    std::uint64_t tick_count{0};

    // Monitor assignments
    std::uint32_t host_monitor_index{0};
    std::array<std::uint32_t, 4> player_monitors{0, 0, 0, 0};
    std::array<Layout, kMaxMonitors> monitor_layouts{Layout::horizontal, Layout::horizontal, Layout::horizontal, Layout::horizontal};

    // Cross-instance IPC shared memory
    HANDLE ipc_file{nullptr};
    SplitscreenIPCState* ipc_state{nullptr};
    bool loopback_host_active{false};
    std::uint32_t last_ipc_sequence{0};
    std::uint32_t last_seen_grab_sequence{0};
};

ServiceContext& ctx() noexcept;

extern std::atomic<PFN_XInputSetState> original_xinput_set_state;
extern std::atomic<PFN_GetForegroundWindow> original_get_foreground_window;
extern std::atomic<PFN_GetActiveWindow> original_get_active_window;
extern std::atomic<PFN_GetFocus> original_get_focus;
extern std::atomic<PFN_IsIconic> original_is_iconic;

// Lock-free atomics for high-frequency engine hooks
extern std::atomic<bool> g_unfocused_render_enabled;
extern std::atomic<bool> g_pad_active;
extern std::atomic<bool> g_is_guest;
extern std::atomic<std::uint32_t> g_guest_slot;
extern std::atomic<bool> g_verbose_logging;
extern std::atomic<std::uint32_t> g_p1_pad;
extern std::atomic<std::uint32_t> g_guest_pad;
extern std::atomic<HWND> g_host_window;
extern std::atomic<bool> g_splitscreen_active;
extern std::atomic<bool> g_splitscreen_enabled;
extern std::atomic<std::uint32_t> g_active_guest_count;
extern std::atomic<AudioMode> g_audio_mode;
extern std::atomic<bool> g_shared_monitor_tile;

inline std::size_t active_guest_count(const ServiceContext& c) noexcept {
    std::size_t count = 0;
    for (const auto& g : c.guests) {
        if (g.process || g.is_spawning.load(std::memory_order_relaxed)) ++count;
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
        if (g.is_spawning.load(std::memory_order_relaxed)) return true;
    }
    return false;
}

inline std::uint32_t find_first_available_guest_slot(const ServiceContext& c) noexcept {
    for (std::size_t i = 0; i < 3; ++i) {
        if (!c.guests[i].process && !c.guests[i].is_spawning.load(std::memory_order_relaxed)) {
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
    return pad < 4 && c.controller_mgr.is_pad_assigned_to_active_player(active_players_mask(c), pad);
}

inline bool is_splitscreen_active_ctx(const ServiceContext& c) noexcept {
    if (c.is_guest) return true;
    for (const auto& g : c.guests) {
        if (g.process || g.is_spawning.load(std::memory_order_relaxed)) return true;
    }
    return false;
}

void sync_atomics(const ServiceContext& c) noexcept;
void ensure_host_resources_locked(ServiceContext& c) noexcept;
void start_local_loopback_host_on_client_thread() noexcept;

template <typename... Args>
void log_verbose(std::format_string<Args...> fmt, Args&&... args) {
    if (!g_verbose_logging.load(std::memory_order_relaxed)) return;
    try {
        logging::log(logging::Level::info, logging::Channel::runtime, fmt, std::forward<Args>(args)...);
    } catch (...) {}
}

// Windows helpers (splitscreen_windows.cpp)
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

} // namespace dingosdk::splitscreen::detail
