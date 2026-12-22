#pragma once
#include <array>
#include <cstdint>
#include <string_view>

// Pad controls kept from the game, as plugins ask (reskate.input.hide). A hidden trigger reads to
// the game as let go; the left stick's left/right, hidden "while grinding", reads as centred only
// while the skater grinds (launches.h), so it reaches the game again at the pop; the right stick
// reads centred and the stick clicks and any hidden buttons up, whatever the skater does. A chord's button pressed while
// the rest of its chord is held reads up (a trigger let go) until it is let go of, even once the plugin gives its chords
// back: Start too, which pressed alone or before the rest reaches the game as ever. Each pad is followed on its own (an
// XInput slot, or a PlayStation pad the game reads itself), and one not read for a quarter of a second is taken to have
// held nothing then (a button kept before stays kept while it is held: a hitch of the game does not give it back), and
// one not read for 3 s keeps nothing any more (gone, or another pad taken up); a
// hidden or kept button's keystrokes (XInputGetKeystroke) are kept from the game too, its repeats and
// its letting go with them. ReSkate's own reads, and so the plugins' reskate.input.gamepad, still see them all. Nothing
// is kept from the game while one of its menus is open.
namespace dingosdk::pad_hide {
// A chord's bits: XInput's buttons, and these for the triggers (held past XInput's threshold).
inline constexpr std::uint32_t chord_left_trigger = 0x10000, chord_right_trigger = 0x20000;
struct Hidden {
    bool left_trigger{}, right_trigger{}, left_x_grinding{};
    bool right_stick{}, left_stick_click{}, right_stick_click{};
    // XInput's button bits (the face buttons, the bumpers, the d-pad, Back) that read to the game as up.
    std::uint16_t buttons{};
    // Up to four chords of two to four buttons each; 0 for none. All plugins' together, each once, at most 16.
    std::array<std::uint32_t, 4> chords{};
    bool any() const noexcept {
        bool chord = false;
        for (const auto c : chords) chord = chord || c != 0;
        return left_trigger || right_trigger || left_x_grinding || right_stick || left_stick_click || right_stick_click || buttons != 0 || chord;
    }
};
// Requires launches::available().
bool available() noexcept;
// Null, or why nothing was changed (the chords one too many).
const char* hide(std::string_view owner, Hidden hidden);
// Whatever the plugin hid.
void release(std::string_view owner);
}
