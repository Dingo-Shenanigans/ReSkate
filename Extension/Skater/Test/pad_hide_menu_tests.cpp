#include "Extension/Skater/pad_hide.h"
#include "Extension/Skater/launches.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/Input/native_menu_observation.h"
#include <Windows.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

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
}
