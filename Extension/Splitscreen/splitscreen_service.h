#pragma once
#include "splitscreen_model.h"
#include <cstdint>
#include <string>
#include <vector>

namespace dingosdk::splitscreen {

// Native initialization (zero hooks/threads/IPC allocated on Host until splitscreen activates).
bool init(std::uintptr_t base) noexcept;

// Per-frame tick hook (fast-path return when inactive on Host).
void tick(std::uintptr_t base, std::uintptr_t client, bool ready, bool skater_live = true) noexcept;

// State control
bool is_enabled() noexcept;
void set_enabled(bool enabled) noexcept;
bool is_verbose_logging() noexcept;
void set_verbose_logging(bool enabled) noexcept;

// Monitors and window layouts
struct MonitorInfo {
    std::size_t index{0};
    std::string name;
    std::uint32_t width{0};
    std::uint32_t height{0};
    bool is_primary{false};
};

std::uint32_t get_player_monitor(std::uint32_t player_slot) noexcept;
void set_player_monitor(std::uint32_t player_slot, std::uint32_t monitor_idx) noexcept;
Layout get_layout() noexcept;
void set_layout(Layout layout) noexcept;
Layout get_monitor_layout(std::size_t monitor_index) noexcept;
void set_monitor_layout(std::size_t monitor_index, Layout layout) noexcept;
std::size_t monitor_count() noexcept;
std::vector<MonitorInfo> get_monitors_info() noexcept;
void identify_monitors() noexcept;
std::uint32_t get_primary_monitor() noexcept;

// Audio routing
AudioMode get_audio_mode() noexcept;
void set_audio_mode(AudioMode mode) noexcept;
bool is_audio_inverted() noexcept;
void set_audio_inverted(bool inverted) noexcept;
void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept;

// Instance identity
bool is_guest() noexcept;
std::uint32_t guest_slot() noexcept;
bool is_splitscreen_active() noexcept;

// Focus redirection & background execution
bool is_unfocused_render_enabled() noexcept;
bool is_pad_active() noexcept;
bool is_shared_monitor_tile() noexcept;
void install_focus_hooks() noexcept;

// Player lifecycle (slot 1..3 for P2..P4)
bool is_guest_spawned(std::uint32_t slot) noexcept;
std::uint32_t active_guest_count() noexcept;
std::uint32_t active_player_count() noexcept;
void spawn_guest(std::uint32_t slot, std::uint32_t pad_slot = 0) noexcept;
void despawn_guest(std::uint32_t slot) noexcept;
void despawn_all_guests() noexcept;
void dropout() noexcept;
void teleport_guest_to_p1(std::uint32_t slot) noexcept;

// Gamepad routing & XInput slot virtualization
bool remap_pad_slot(unsigned long query_slot, unsigned long& physical_slot) noexcept;
unsigned long query_raw_xinput(unsigned long slot, void* state) noexcept;
bool read_shared_xinput_state(unsigned long physical_slot, void* out_state, unsigned long& out_result) noexcept;
bool read_shared_xinput_capabilities(unsigned long physical_slot, void* out_caps, unsigned long& out_result) noexcept;
void log_xinput_poll(const char* src, unsigned long query_slot, unsigned long physical_slot, unsigned long result, const void* state_ptr = nullptr) noexcept;
std::uint32_t get_player_pad(std::uint32_t player_slot) noexcept;
void set_player_pad(std::uint32_t player_slot, std::uint32_t pad_slot) noexcept;
bool is_pad_connected(std::uint32_t pad_slot) noexcept;

// Guest preferences & CAS detection
bool is_guest_rumble() noexcept;
void set_guest_rumble(bool rumble) noexcept;
bool is_in_cas() noexcept;

// Session guard & lifecycle notifications
bool is_online_session_blocking_splitscreen() noexcept;
void before_level_transition(std::uintptr_t base, unsigned next) noexcept;
void on_window_closing() noexcept;

} // namespace dingosdk::splitscreen
