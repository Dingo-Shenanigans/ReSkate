#include "Extension/Skater/pad_hide.h"
#include "Extension/Skater/launches.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/Input/native_menu_observation.h"
#include <Windows.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <string>

namespace {
dingosdk::overlay::GamepadFilter filter{};
}
namespace dingosdk::launches {
bool available() noexcept { return true; }
bool grinding() noexcept { return true; }
}
extern "C" void DingoSDKOverlaySetGamepadFilter(dingosdk::overlay::GamepadFilter value) { filter = value; }

int main() {
    using namespace dingosdk;
    namespace menu = dingosdk::native_menu_observation;
    const overlay::GamepadValues physical{0x1010, 200, 180, 22000, -21000, 25000, -26000};
    pad_hide::hide("plugin", {true, true, true, true, false, false, 0x1010});
    assert(filter);
    const auto verify = [&](menu::State state, std::uint64_t age, bool hidden) {
        menu::publish(state, GetTickCount64() - age);
        auto pad = physical;
        filter(0, pad);
        assert((pad.buttons & 0x0010) != 0);
        assert((pad.buttons & 0x1000) == (hidden ? 0 : 0x1000));
        assert((pad.left_trigger == 0) == hidden);
    };
    verify(menu::State::closed, 0, true);
    verify(menu::State::open, 0, false);
    verify(menu::State::unknown, 0, true);
    verify(menu::State::open, 101, true);
    pad_hide::release("plugin");
    assert(!filter);

    // Chords: Start pressed while LB is held is kept from the game until it is let go of; alone, or before LB, it is not (LB
    // pressed after it is, as the chord's last).
    menu::publish(menu::State::closed, GetTickCount64());
    pad_hide::Hidden chord{};
    chord.chords = {0x0110, 0, 0, 0};
    pad_hide::hide("chord", chord);
    assert(filter);
    const auto read = [&](std::uint16_t buttons, std::uint8_t lt = 0) {
        overlay::GamepadValues pad{buttons, lt, 0, 0, 0, 0, 0};
        filter(0, pad);
        return pad;
    };
    assert(read(0).buttons == 0);
    assert(read(0x0010).buttons == 0x0010); // Start alone
    assert(read(0x0110).buttons == 0x0010); // LB after it: LB kept, Start still the game's
    assert(read(0).buttons == 0);
    assert(read(0x0100).buttons == 0x0100); // LB held first...
    assert(read(0x0110).buttons == 0x0100); // ...then Start: kept
    assert(read(0x0010).buttons == 0);      // LB let go of: Start still kept until it is
    assert(read(0).buttons == 0);
    assert(read(0x0010).buttons == 0x0010); // and alone again, the game's
    assert(read(0).buttons == 0);
    assert(read(0x0110).buttons == 0);      // both at once: both kept
    assert(read(0x0100).buttons == 0);
    assert(read(0).buttons == 0);
    // Another pad's buttons are its own.
    assert(read(0x0100).buttons == 0x0100);
    {
        overlay::GamepadValues pad{0x0010, 0, 0, 0, 0, 0, 0};
        filter(1, pad);
        assert(pad.buttons == 0x0010);
    }
    assert(read(0x0110).buttons == 0x0100);
    assert(read(0).buttons == 0);
    // In the game's menus nothing is kept, but what is held is followed.
    menu::publish(menu::State::open, GetTickCount64());
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0110);
    menu::publish(menu::State::closed, GetTickCount64());
    assert(read(0x0110).buttons == 0x0100);
    assert(read(0).buttons == 0);
    // A trigger in a chord: let go to the game.
    chord.chords = {0x0100 | pad_hide::chord_left_trigger, 0, 0, 0};
    pad_hide::hide("chord", chord);
    assert(read(0x0100).buttons == 0x0100);
    {
        const auto pad = read(0x0100, 200);
        assert(pad.buttons == 0x0100 && pad.left_trigger == 0);
    }
    assert(read(0x0100, 20).left_trigger == 20); // under the threshold: let go of
    assert(read(0).buttons == 0);
    pad_hide::release("chord");
    assert(!filter);

    const auto read_on = [&](unsigned user, std::uint16_t buttons, std::uint8_t lt = 0, std::uint8_t rt = 0) {
        overlay::GamepadValues pad{buttons, lt, rt, 0, 0, 0, 0};
        if (filter) filter(user, pad);
        return pad;
    };
    const auto look = [&](unsigned user, std::uint16_t button) {
        overlay::GamepadValues pad{button, 0, 0, 0, 0, 0, 0};
        pad.look_only = true;
        filter(user, pad);
        return pad.buttons;
    };
    pad_hide::Hidden lb_start{};
    lb_start.chords = {0x0110, 0, 0, 0};
    // Given back while Start is kept: still kept until it is let go of, then the filter goes. (Given back at once, the game
    // took Start, still held, for one pressed.)
    assert(pad_hide::hide("chord", lb_start) == nullptr);
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0100);
    pad_hide::release("chord");
    assert(filter);
    assert(read(0x0110).buttons == 0x0100);
    assert(read(0x0010).buttons == 0); // LB let go of: Start still kept
    assert(filter);
    assert(read(0).buttons == 0);
    assert(!filter);
    // The same with hide(nil).
    assert(pad_hide::hide("chord", lb_start) == nullptr);
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0100);
    assert(pad_hide::hide("chord", {}) == nullptr);
    assert(filter);
    assert(read(0x0100).buttons == 0x0100); // Start let go of
    assert(!filter);
    // Two plugins' chords: each its own, and one given back leaves the other's.
    pad_hide::Hidden rb_back{};
    rb_back.chords = {0x0220, 0, 0, 0};
    assert(pad_hide::hide("one", lb_start) == nullptr);
    assert(pad_hide::hide("two", rb_back) == nullptr);
    assert(read(0x0200).buttons == 0x0200);
    assert(read(0x0220).buttons == 0x0200);
    assert(read(0).buttons == 0);
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0100);
    assert(read(0).buttons == 0);
    pad_hide::release("one");
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0110); // no longer a chord
    assert(read(0).buttons == 0);
    assert(read(0x0200).buttons == 0x0200);
    assert(read(0x0220).buttons == 0x0200);
    assert(read(0).buttons == 0);
    pad_hide::release("two");
    assert(!filter);
    // Three and four buttons: Start kept only with all the rest held.
    pad_hide::Hidden three{};
    three.chords = {0x0310, 0x0100 | 0x0200 | pad_hide::chord_left_trigger | 0x0020, 0, 0};
    assert(pad_hide::hide("three", three) == nullptr);
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0110); // RB not held
    assert(read(0).buttons == 0);
    assert(read(0x0300).buttons == 0x0300);
    assert(read(0x0310).buttons == 0x0300);
    assert(read(0x0110).buttons == 0x0100); // RB let go of: Start still kept
    assert(read(0).buttons == 0);
    {
        assert(read_on(0, 0x0300, 200).buttons == 0x0300);
        const auto pad = read_on(0, 0x0320, 200);
        assert(pad.buttons == 0x0300 && pad.left_trigger == 200); // Back the four's last
    }
    assert(read(0).buttons == 0);
    pad_hide::release("three");
    assert(!filter);
    // The right trigger in a chord.
    pad_hide::Hidden rt{};
    rt.chords = {0x0200 | pad_hide::chord_right_trigger, 0, 0, 0};
    assert(pad_hide::hide("rt", rt) == nullptr);
    assert(read_on(0, 0x0200).buttons == 0x0200);
    assert(read_on(0, 0x0200, 0, 200).right_trigger == 0);
    assert(read_on(0, 0x0200, 0, 20).right_trigger == 20);
    assert(read_on(0, 0).buttons == 0);
    pad_hide::release("rt");
    assert(!filter);
    // A PlayStation pad the game reads itself is followed apart from the XInput pads.
    assert(pad_hide::hide("chord", lb_start) == nullptr);
    assert(read_on(overlay::gamepad_hid_slot, 0x0100).buttons == 0x0100);
    assert(read_on(0, 0).buttons == 0);
    assert(read_on(overlay::gamepad_hid_slot, 0x0110).buttons == 0x0100);
    assert(read_on(0, 0x0010).buttons == 0x0010);
    assert(read_on(0, 0).buttons == 0);
    assert(read_on(overlay::gamepad_hid_slot, 0).buttons == 0);
    // A keystroke's button asked about alone: what the pad holds now is not changed by it.
    assert(read(0x0100).buttons == 0x0100);
    assert(look(0, 0x0010) == 0);           // Start pressed with LB held: kept
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0).buttons == 0);
    assert(look(0, 0x0010) == 0x0010);      // alone: the game's
    assert(look(0, 0x0100) == 0x0100);      // LB looked at: not followed, so...
    assert(read(0x0110).buttons == 0);      // ...LB and Start come as pressed at once: both kept
    assert(read(0).buttons == 0);
    // A pad not read for a while: what it held then is not taken as still held.
    assert(read(0x0100).buttons == 0x0100);
    Sleep(300);
    assert(read(0x0110).buttons == 0); // both taken as pressed now: both kept
    // A kept button stays kept across a gap (a hitch of the game) while it is still held: LB let go of meanwhile, Start
    // held on is not the game's.
    Sleep(300);
    assert(read(0x0010).buttons == 0);
    assert(read(0).buttons == 0);
    // Nothing kept before a gap: a button pressed alone after it is the game's.
    Sleep(300);
    assert(read(0x0010).buttons == 0x0010);
    assert(read(0).buttons == 0);
    // LB + Start held through a hitch, the chord given back before the pad is read again: Start is still kept, the filter
    // with it, until it is let go of.
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0100);
    Sleep(300);
    pad_hide::release("chord");
    assert(filter);
    assert(read(0x0110).buttons == 0x0100);
    assert(read(0x0010).buttons == 0);
    assert(read(0).buttons == 0);
    assert(!filter);
    // A pad gone while a button is kept, another pad taken up: the filter goes once the gone one has not been read for 3 s,
    // not kept in for good.
    assert(pad_hide::hide("chord", lb_start) == nullptr);
    assert(read(0x0100).buttons == 0x0100);
    assert(read(0x0110).buttons == 0x0100);
    pad_hide::release("chord");
    assert(filter);
    assert(read_on(1, 0).buttons == 0);
    assert(filter);
    Sleep(3100);
    assert(read_on(1, 0).buttons == 0);
    assert(!filter);
    // All plugins' chords together are at most 16, each counted once.
    for (int p = 0; p < 4; ++p) {
        pad_hide::Hidden h{};
        for (int k = 0; k < 4; ++k) h.chords[static_cast<std::size_t>(k)] = 0x0100u | (0x1000u << (p % 4)) | (1u << k);
        assert(pad_hide::hide("p" + std::to_string(p), h) == nullptr);
    }
    {
        pad_hide::Hidden again{};
        again.chords = {0x0100u | 0x1000u | 1u, 0, 0, 0}; // one already kept: taken
        assert(pad_hide::hide("again", again) == nullptr);
        pad_hide::Hidden more{};
        more.chords = {0x0220, 0, 0, 0};
        assert(pad_hide::hide("more", more) != nullptr);
        assert(read(0x0200).buttons == 0x0200);
        assert(read(0x0220).buttons == 0x0220); // refused: not a chord
        assert(read(0).buttons == 0);
    }
    for (const char* name : {"p0", "p1", "p2", "p3", "again"}) pad_hide::release(name);
    assert(!filter);
}
