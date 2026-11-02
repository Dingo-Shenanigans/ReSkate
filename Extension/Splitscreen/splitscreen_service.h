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

Layout get_layout() noexcept;
void set_layout(Layout layout) noexcept;
bool is_preserve_aspect_ratio() noexcept;
void set_preserve_aspect_ratio(bool preserve) noexcept;
AudioMode get_audio_mode() noexcept;
void set_audio_mode(AudioMode mode) noexcept;
std::size_t monitor_count() noexcept;

// Graphics optimization & preset controls (Slice 1.8, Decision 56)
bool is_optimize_graphics() noexcept;
void set_optimize_graphics(bool enabled) noexcept;
std::string get_graphics_preset() noexcept;
void set_graphics_preset(std::string_view preset) noexcept;
std::vector<std::string> get_graphics_presets() noexcept;
void cycle_next_graphics_preset() noexcept;
void set_discovered_presets(const std::vector<std::string>& presets) noexcept;
bool is_show_fps() noexcept;
void set_show_fps(bool show) noexcept;
bool is_hdr_enabled() noexcept;
void set_hdr_enabled(bool enabled) noexcept;

// Instance identity (Slice 1.1)
bool is_guest() noexcept;
std::uint32_t guest_slot() noexcept;

// Focus redirection & background execution (Slice 1.2, Decision 1)
bool is_unfocused_render_enabled() noexcept;
bool is_pad_active() noexcept;
void install_focus_hooks() noexcept;

// Player 2 lifecycle (Slice 1.1, Slice 1.4, Slice 1.7)
bool is_p2_spawned() noexcept;
JoinPromptState get_join_prompt_state() noexcept;
void spawn_p2() noexcept;
void despawn_p2() noexcept;
void dropout() noexcept;
void teleport_p2_to_p1() noexcept;

// Gamepad routing & XInput slot virtualization (Slice 1.3, Decision 4)
// Maps user queries to physical pads; returns false if pad is not connected in splitscreen.
bool remap_pad_slot(unsigned long query_slot, unsigned long& physical_slot) noexcept;
unsigned long query_raw_xinput(unsigned long slot, void* state) noexcept;
void log_xinput_poll(const char* src, unsigned long query_slot, unsigned long physical_slot, unsigned long result, const void* state_ptr = nullptr) noexcept;
std::uint32_t get_player_pad(std::uint32_t player_slot) noexcept;
void set_player_pad(std::uint32_t player_slot, std::uint32_t pad_slot) noexcept;
bool is_pad_connected(std::uint32_t pad_slot) noexcept;
std::uint32_t next_connected_pad(std::uint32_t current_pad) noexcept;

// Status & diagnostics
std::string status_string() noexcept;

} // namespace dingosdk::splitscreen
