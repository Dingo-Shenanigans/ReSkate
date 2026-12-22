#include "pad_hide.h"
#include "launches.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/Input/native_menu_observation.h"
#include "Engine/Game/Input/plugin_input_policy.h"
#include <Windows.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>

namespace dingosdk::pad_hide {
namespace {
constexpr std::size_t most_chords = 16;
constexpr std::uint8_t trigger_held = 30; // XINPUT_GAMEPAD_TRIGGER_THRESHOLD
struct Control {
    std::mutex mutex;
    std::map<std::string, Hidden, std::less<>> hidden;
    std::atomic<bool> lt{}, rt{}, left_x{}, right_stick{}, l3{}, r3{};
    std::atomic<std::uint16_t> buttons{};
    std::array<std::atomic<std::uint32_t>, most_chords> chords{}; // every plugin's, 0 past the last
    // Each pad's (XInput's four): what was held at its last read, and the chords' buttons kept from the game until let go of.
    std::array<std::atomic<std::uint32_t>, 4> down{}, kept{};
};
Control& control() {
    static auto* value = new Control; // process lifetime: the game polls its pad until exit
    return *value;
}
// A chord's button just pressed, with all of the chord held now (its others before it, or pressed with it), is kept until
// it is let go of; one held before the rest is not, nor anything once let go of.
std::uint32_t chords_kept(const Control& c, std::uint32_t held, std::uint32_t was, std::uint32_t kept) noexcept {
    kept &= held;
    const auto pressed = held & ~was;
    if (!pressed) return kept;
    for (const auto& slot : c.chords) {
        const auto chord = slot.load(std::memory_order_acquire);
        if (!chord) break;
        if ((held & chord) == chord) kept |= pressed & chord;
    }
    return kept;
}
// Any thread the game polls its pad from.
void filter_pad(unsigned user, overlay::GamepadValues& pad) noexcept {
    auto& c = control();
    // (Followed in the game's menus too, so a button held as one closes is not taken for one pressed.)
    const auto held = pad.buttons | (pad.left_trigger > trigger_held ? chord_left_trigger : 0u) |
        (pad.right_trigger > trigger_held ? chord_right_trigger : 0u);
    const auto at = user & 3u;
    const auto kept = chords_kept(c, held, c.down[at].exchange(held, std::memory_order_acq_rel), c.kept[at].load(std::memory_order_acquire));
    c.kept[at].store(kept, std::memory_order_release);
    if (native_menu_observation::known_open(GetTickCount64())) return;
    if (c.lt.load(std::memory_order_acquire)) pad.left_trigger = 0;
    if (c.rt.load(std::memory_order_acquire)) pad.right_trigger = 0;
    if (c.left_x.load(std::memory_order_acquire) && launches::grinding()) pad.left_x = 0;
    if (c.right_stick.load(std::memory_order_acquire)) pad.right_x = pad.right_y = 0;
    if (c.l3.load(std::memory_order_acquire)) pad.buttons &= static_cast<std::uint16_t>(~0x0040u); // XINPUT_GAMEPAD_LEFT_THUMB
    if (c.r3.load(std::memory_order_acquire)) pad.buttons &= static_cast<std::uint16_t>(~0x0080u); // XINPUT_GAMEPAD_RIGHT_THUMB
    pad.buttons &= static_cast<std::uint16_t>(~(c.buttons.load(std::memory_order_acquire) & ~input::menu_button));
    pad.buttons &= static_cast<std::uint16_t>(~(kept & 0xffffu));
    if (kept & chord_left_trigger) pad.left_trigger = 0;
    if (kept & chord_right_trigger) pad.right_trigger = 0;
}
void publish(Control& c) {
    Hidden all;
    std::size_t chords = 0;
    for (const auto& [owner, h] : c.hidden) {
        for (const auto chord : h.chords)
            if (chord && chords < most_chords) c.chords[chords++].store(chord, std::memory_order_release);
        all.left_trigger = all.left_trigger || h.left_trigger;
        all.right_trigger = all.right_trigger || h.right_trigger;
        all.left_x_grinding = all.left_x_grinding || h.left_x_grinding;
        all.right_stick = all.right_stick || h.right_stick;
        all.left_stick_click = all.left_stick_click || h.left_stick_click;
        all.right_stick_click = all.right_stick_click || h.right_stick_click;
        all.buttons = static_cast<std::uint16_t>(all.buttons | h.buttons);
    }
    for (std::size_t i = chords; i < most_chords; ++i) c.chords[i].store(0, std::memory_order_release);
    // (Not read while nothing is kept: what is held is known afresh once something is.)
    if (c.hidden.empty()) for (std::size_t i = 0; i < c.down.size(); ++i) {
        c.down[i].store(0, std::memory_order_release);
        c.kept[i].store(0, std::memory_order_release);
    }
    c.buttons.store(all.buttons, std::memory_order_release);
    c.lt.store(all.left_trigger, std::memory_order_release);
    c.rt.store(all.right_trigger, std::memory_order_release);
    c.left_x.store(all.left_x_grinding, std::memory_order_release);
    c.right_stick.store(all.right_stick, std::memory_order_release);
    c.l3.store(all.left_stick_click, std::memory_order_release);
    c.r3.store(all.right_stick_click, std::memory_order_release);
    DingoSDKOverlaySetGamepadFilter(c.hidden.empty() ? nullptr : &filter_pad);
}
} // namespace

bool available() noexcept { return launches::available(); }
void hide(std::string_view owner, Hidden hidden) {
    if (!available()) return;
    if (hidden.left_x_grinding) (void)launches::grinding(); // the physics steps followed from now on
    auto& c = control();
    std::lock_guard lock(c.mutex);
    if (hidden.any()) c.hidden.insert_or_assign(std::string(owner), hidden);
    else if (const auto found = c.hidden.find(owner); found != c.hidden.end()) c.hidden.erase(found);
    publish(c);
}
void release(std::string_view owner) {
    auto& c = control();
    std::lock_guard lock(c.mutex);
    if (const auto found = c.hidden.find(owner); found != c.hidden.end()) {
        c.hidden.erase(found);
        publish(c);
    }
}
}
