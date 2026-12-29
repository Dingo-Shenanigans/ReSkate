#pragma once
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
namespace dingosdk::overlay::detail {
extern thread_local unsigned overlay_input_access;
struct OverlayInputAccess {
    OverlayInputAccess() { ++overlay_input_access; }
    ~OverlayInputAccess() { --overlay_input_access; }
};
// The WM_INPUT packet the window procedure has already noted (note_raw_mouse_packet)
// while that message is handled on this thread; the game reading the same packet
// through GetRawInputData is then not noted a second time.
extern thread_local HRAWINPUT noted_raw_input;
bool block_polled_input();
// SDK menus and prompts keep their own input. Gameplay captures cannot take
// Start/Options or Escape away from the player.
bool trusted_polled_capture();
// Atomic host-owned flags only; safe under the input publication gate.
bool trusted_capture_flags() noexcept;
bool block_polled_key(unsigned key);
// Current upstream report writers/lifecycle permit passive raw publication.
bool passive_source_available() noexcept;
bool challenge_menu_key(int key) noexcept;
// A key kept from the game now (hide_game_keys); never for ReSkate's own reads.
bool key_hidden(unsigned key) noexcept;
bool challenge_panel_owns_input() noexcept;
// How the game read its controllers while a card held its input (prompt_input_active), for the
// log when the hold ends: which of the ways the overlay can keep input from it the game used.
struct PromptReads {
    unsigned xinput{}, xinput_other_thread{}, direct_input{}, hid{}, raw{};
};
PromptReads take_prompt_reads() noexcept;
// For the same log: whose code XInput's entry points lead to first now ("ReSkate.dll" while
// the capture's hooks are the first there). Another program's hook put in front of them
// (Steam's or Discord's overlay) can answer the game itself and never come here.
std::string xinput_entry_owners();
// Puts the capture back in front of such a hook (it hooks that hook's function). Cheap when
// there is nothing to do; called about once a second while a controller is being read.
void keep_xinput_capture_first();
// Keeps the game's input from it while a menu of ReSkate's is open. What cannot be hooked is said in the log and passed
// over: the game then reads that input behind a menu too, which is better than a game that does not start.
void install_input_capture();
// Skate's controller mode registers the mouse with RIDEV_NOLEGACY, which stops
// the Windows cursor from moving. While the overlay owns the pointer the mouse
// is registered without it; the game's own registration returns on close.
// Call on the game window's thread, with whether the overlay owns the pointer
// (owns_menu_cursor); does nothing when nothing changed.
void sync_raw_mouse_registration(bool overlay_owns_pointer);
// One raw mouse packet, from whichever path the game read it (WM_INPUT,
// GetRawInputData or GetRawInputBuffer).
void note_raw_mouse_packet(const RAWMOUSE& mouse);
void note_raw_mouse_packet(const RAWMOUSE& mouse, bool overlay_owns_pointer);
// The game window's input messages (keys, mouse), for the input-mode log (input_capture.cpp).
void note_input_message(UINT message, WPARAM wp) noexcept;
// The player worked the controls just now (overlay.h controls_touched_at).
void note_controls() noexcept;
// A controller's state as it was read: `slot` 0 to 3 the XInput users, 4 ReSkate's own reads
// (read_gamepad), 5 a joystick a plugin reads; `axes` the sticks (-1 to 1) and triggers (0 to 1).
void note_pad(std::size_t slot, std::uint32_t buttons, const std::array<float, 6>& axes) noexcept;
extern std::atomic<ULONGLONG> controls_at;
}
