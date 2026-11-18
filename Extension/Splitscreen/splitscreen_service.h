#pragma once
#include "splitscreen_model.h"
#include <cstdint>
#include <string>

namespace dingosdk::splitscreen {

// Native initialization
bool init(std::uintptr_t base) noexcept;

// Per-frame tick hook (invoked from client tick)
void tick(std::uintptr_t base, std::uintptr_t client, bool ready) noexcept;

// State control
bool is_enabled() noexcept;
void set_enabled(bool enabled) noexcept;
bool is_verbose_logging() noexcept;
void set_verbose_logging(bool enabled) noexcept;

// Player monitor assignment for splitscreen layouts (Horizontal, Vertical, Multi-Monitor)
std::uint32_t get_player_monitor(std::uint32_t player_slot) noexcept;
void set_player_monitor(std::uint32_t player_slot, std::uint32_t monitor_idx) noexcept;

Layout get_layout() noexcept;
void set_layout(Layout layout) noexcept;
Layout get_monitor_layout(std::size_t monitor_index) noexcept;
void set_monitor_layout(std::size_t monitor_index, Layout layout) noexcept;
bool is_preserve_aspect_ratio() noexcept;
void set_preserve_aspect_ratio(bool preserve) noexcept;
AudioMode get_audio_mode() noexcept;
void set_audio_mode(AudioMode mode) noexcept;
bool is_audio_inverted() noexcept;
void set_audio_inverted(bool inverted) noexcept;
void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept;
std::size_t monitor_count() noexcept;

struct MonitorInfo {
    std::size_t index{0};
    std::string name;
    std::uint32_t width{0};
    std::uint32_t height{0};
    bool is_primary{false};
};

std::vector<MonitorInfo> get_monitors_info() noexcept;
void identify_monitors() noexcept;
std::uint32_t get_primary_monitor() noexcept;

// Graphics optimization & preset controls (Slice 1.8, Decision 56)
struct SplitscreenGraphicsState {
    std::string preset{"Low"};          // Low, Medium, High, Ultra, Custom
    std::string target_framerate{"60 FPS"}; // 30 FPS, 60 FPS, 120 FPS, Uncapped
    std::string options_str;            // Full TierManagerUserSettings ("Name;value|Name;value")
    std::array<bool, kMaxMonitors> monitor_hdr{false, false, false, false}; // Per-monitor HDR (Monitor 1..4)
    bool show_fps{false};
};

SplitscreenGraphicsState get_splitscreen_graphics_state(bool force_disk_load = false) noexcept;
void set_splitscreen_graphics_state(const SplitscreenGraphicsState& state) noexcept;
void apply_splitscreen_graphics_preset(std::string_view preset) noexcept;
void reset_splitscreen_graphics_to_defaults() noexcept;
bool apply_profile_container_settings(bool splitscreen) noexcept;
bool splitscreen_apply_tier_setting(std::string_view key, std::string_view value) noexcept;
std::string splitscreen_read_tier_setting(std::string_view key) noexcept;

bool is_optimize_graphics() noexcept;
void set_optimize_graphics(bool enabled) noexcept;
std::string get_graphics_preset() noexcept;
void set_graphics_preset(std::string_view preset) noexcept;
std::vector<std::string> get_graphics_presets() noexcept;
std::string get_target_framerate() noexcept;
void set_target_framerate(std::string_view fps) noexcept;
void cycle_next_graphics_preset() noexcept;
void set_discovered_presets(const std::vector<std::string>& presets) noexcept;
bool is_show_fps() noexcept;
void set_show_fps(bool show) noexcept;
bool is_hdr_enabled() noexcept;
void set_hdr_enabled(bool enabled) noexcept;
bool is_monitor_hdr_enabled(std::size_t monitor_index) noexcept;
bool is_monitor_windows_hdr_enabled(std::size_t monitor_index) noexcept;
void set_monitor_hdr_enabled(std::size_t monitor_index, bool enabled) noexcept;
bool is_splitscreen_profile_active() noexcept;
bool is_editing_splitscreen_profile_in_sp() noexcept;
void set_editing_splitscreen_profile_in_sp(bool editing) noexcept;
void set_splitscreen_profile_active(bool active) noexcept;
void prepare_guest_data_container(std::uint32_t slot, bool want_hdr, std::string_view preset, std::string_view options_str = {}) noexcept;

// Instance identity (Slice 1.1)
bool is_guest() noexcept;
std::uint32_t guest_slot() noexcept;
bool is_splitscreen_active() noexcept;

// Focus redirection & background execution (Slice 1.2, Decision 1)
bool is_unfocused_render_enabled() noexcept;
bool is_pad_active() noexcept;
void install_focus_hooks() noexcept;

// Player lifecycle & multi-instance expansion (Slice 1.1, Slice 1.4, Slice 1.7, Slice 6.1)
bool is_p2_spawned() noexcept;
bool is_guest_spawned(std::uint32_t slot) noexcept;
std::uint32_t active_guest_count() noexcept;
std::uint32_t active_player_count() noexcept;
JoinPromptState get_join_prompt_state() noexcept;
std::uint32_t get_join_prompt_armed_slot() noexcept;
std::uint32_t get_join_prompt_target_player() noexcept;
void spawn_p2() noexcept;
void despawn_p2() noexcept;
void spawn_guest(std::uint32_t slot, std::uint32_t pad_slot = 0) noexcept;
void despawn_guest(std::uint32_t slot) noexcept;
void despawn_all_guests() noexcept;
void dropout() noexcept;
void teleport_p2_to_p1() noexcept;
void teleport_guest_to_p1(std::uint32_t slot) noexcept;

// Gamepad routing & XInput slot virtualization (Slice 1.3, Decision 4)
// Maps user queries to physical pads; returns false if pad is not connected in splitscreen.
bool remap_pad_slot(unsigned long query_slot, unsigned long& physical_slot) noexcept;
unsigned long query_raw_xinput(unsigned long slot, void* state) noexcept;
bool read_shared_xinput_state(unsigned long physical_slot, void* out_state, unsigned long& out_result) noexcept;
bool read_shared_xinput_capabilities(unsigned long physical_slot, void* out_caps, unsigned long& out_result) noexcept;
void log_xinput_poll(const char* src, unsigned long query_slot, unsigned long physical_slot, unsigned long result, const void* state_ptr = nullptr) noexcept;
std::uint32_t get_player_pad(std::uint32_t player_slot) noexcept;
void set_player_pad(std::uint32_t player_slot, std::uint32_t pad_slot) noexcept;
void set_guest_pad(std::uint32_t pad_slot) noexcept;
bool is_pad_connected(std::uint32_t pad_slot) noexcept;
std::uint32_t next_connected_pad(std::uint32_t current_pad) noexcept;

// Guest player preferences (Decision 59, Decision 36)
std::string get_guest_stance() noexcept;
void set_guest_stance(std::string_view stance) noexcept;
bool is_guest_invert_y() noexcept;
void set_guest_invert_y(bool invert) noexcept;
bool is_guest_rumble() noexcept;
void set_guest_rumble(bool rumble) noexcept;
bool is_guest_show_badge() noexcept;
void set_guest_show_badge(bool show) noexcept;

// Customization / CAS (Slice 4.3 - R3 maximize removed per user directive)
bool is_in_cas() noexcept;
inline bool is_cas_maximized() noexcept { return false; }
inline void set_cas_maximized(bool) noexcept {}
inline bool toggle_cas_maximized() noexcept { return false; }
inline void handle_cas_gamepad_buttons(std::uint16_t) noexcept {}

// Status & diagnostics
std::string status_string() noexcept;

// Multiplayer Session Sync helpers (Phase 2, Decision 3; Phase 7, Decision 89)
void record_host_session(std::uint64_t steam_id, std::uint64_t secret, std::uint16_t port) noexcept;
void clear_host_session() noexcept;
void get_host_session_info(std::uint64_t& out_steam_id, std::uint64_t& out_secret) noexcept;
bool is_online_session_blocking_splitscreen() noexcept;

} // namespace dingosdk::splitscreen
