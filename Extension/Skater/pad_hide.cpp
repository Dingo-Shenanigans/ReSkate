#include "pad_hide.h"
#include "launches.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/Input/native_menu_observation.h"
#include "Engine/Game/Input/plugin_input_policy.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <map>
#include <mutex>
#include <string>

namespace dingosdk::pad_hide {
namespace {
constexpr std::size_t most_chords = 16;
constexpr std::uint8_t trigger_held = 30; // XINPUT_GAMEPAD_TRIGGER_THRESHOLD
// A pad not read for longer than this (gone and back, or the game not polling it) is taken to have held nothing then.
constexpr std::uint32_t gap_ms = 250;
// A pad not read for longer than this keeps nothing any more (gone, or another taken up): long past a hitch of the game,
// so a button held through one stays kept, but a pad that does not come back does not keep the filter in for good (while
// it is in, plugins' input leases and captures are refused).
constexpr std::uint32_t kept_most_ms = 3000;
// A pad's slot (overlay.h GamepadValues), changed whole in one word: what it held at its last read and the chords'
// buttons kept from the game until let go of (18 bits each: XInput's buttons and the two triggers), and when that read
// was (28 bits of the tick count, in ms; 0 never).
struct Pad {
    std::uint32_t down{}, kept{}, at{};
};
constexpr std::uint64_t bits18 = 0x3ffff, bits28 = 0xfffffff;
std::uint64_t packed(const Pad& p) noexcept { return (p.down & bits18) | (p.kept & bits18) << 18 | (p.at & bits28) << 36; }
Pad unpacked(std::uint64_t v) noexcept {
    return {static_cast<std::uint32_t>(v & bits18), static_cast<std::uint32_t>(v >> 18 & bits18), static_cast<std::uint32_t>(v >> 36 & bits28)};
}
std::uint32_t now_ms() noexcept { return static_cast<std::uint32_t>(GetTickCount64() & bits28) | 1u; }
// Whether the pad was read in the last `ms`. (A read stamped by another thread just after `now` was taken is too, not 74
// hours old.)
bool read_within(const Pad& p, std::uint32_t now, std::uint32_t ms) noexcept {
    const auto age = (now - p.at) & bits28;
    return p.at && (age <= ms || age >= bits28 + 1 - ms);
}
bool fresh(const Pad& p, std::uint32_t now) noexcept { return read_within(p, now, gap_ms); }
struct Control {
    std::mutex mutex;
    std::map<std::string, Hidden, std::less<>> hidden;
    std::atomic<bool> lt{}, rt{}, left_x{}, right_stick{}, l3{}, r3{};
    std::atomic<std::uint16_t> buttons{};
    std::array<std::atomic<std::uint32_t>, most_chords> chords{}; // every plugin's, each once, 0 past the last
    std::array<std::atomic<std::uint64_t>, overlay::gamepad_slots> pads{};
    // No plugin hides anything: the filter stays only while a chord's button is still kept from the game, held since it was
    // (given back then, the game took it for one pressed: Start opened its menu).
    std::atomic<bool> idle{true};
};
Control& control() {
    static auto* value = new Control; // process lifetime: the game polls its pad until exit
    return *value;
}
// Whether a pad still keeps a chord's button, read in the last kept_most_ms: one held through a hitch of the game is kept
// at its next read too (counted only if read in the last 250 ms, the filter went in the hitch and Start reached the game).
bool any_kept(const Control& c) noexcept {
    const auto now = now_ms();
    for (const auto& slot : c.pads)
        if (const auto p = unpacked(slot.load(std::memory_order_acquire)); p.kept && read_within(p, now, kept_most_ms)) return true;
    return false;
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
    const std::uint32_t held = pad.buttons | (pad.left_trigger > trigger_held ? chord_left_trigger : 0u) |
        (pad.right_trigger > trigger_held ? chord_right_trigger : 0u);
    std::uint32_t kept = 0;
    // (Followed in the game's menus too, so a button held as one closes is not taken for one pressed.)
    if (user < c.pads.size()) {
        auto& slot = c.pads[user];
        const auto now = now_ms();
        auto value = slot.load(std::memory_order_acquire);
        for (;;) {
            const auto p = unpacked(value);
            // (After a gap the pad held nothing then: a button pressed alone then is the game's. One it kept before the
            // gap stays kept while it is still held, as ever until let go of: forgotten in a hitch of the game, Start held
            // on after LB was let go of opened the pause menu.)
            const bool live = fresh(p, now);
            const auto was = live ? p.down : 0u;
            // (Looking only: the keystroke's button taken as pressed now, with what the pad held at its last read.)
            kept = chords_kept(c, pad.look_only ? was | held : held, was, p.kept);
            if (pad.look_only || slot.compare_exchange_weak(value, packed({held, kept, now}), std::memory_order_acq_rel, std::memory_order_acquire))
                break;
        }
    }
    // (Nothing hidden and nothing kept any more: the filter goes, unless a plugin hides something again meanwhile.)
    if (c.idle.load(std::memory_order_acquire) && !pad.look_only && !kept && !any_kept(c)) {
        std::unique_lock lock(c.mutex, std::try_to_lock);
        if (lock && c.idle.load(std::memory_order_acquire) && !any_kept(c)) DingoSDKOverlaySetGamepadFilter(nullptr);
    }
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
// Whether a chord is one: two buttons or more.
bool chord_of_two(std::uint32_t chord) noexcept { return std::popcount(chord) >= 2; }
void publish(Control& c) {
    Hidden all;
    std::array<std::uint32_t, most_chords> chords{};
    std::size_t count = 0;
    for (const auto& [owner, h] : c.hidden) {
        for (const auto chord : h.chords)
            if (chord_of_two(chord) && count < most_chords && std::find(chords.begin(), chords.begin() + count, chord) == chords.begin() + count)
                chords[count++] = chord;
        all.left_trigger = all.left_trigger || h.left_trigger;
        all.right_trigger = all.right_trigger || h.right_trigger;
        all.left_x_grinding = all.left_x_grinding || h.left_x_grinding;
        all.right_stick = all.right_stick || h.right_stick;
        all.left_stick_click = all.left_stick_click || h.left_stick_click;
        all.right_stick_click = all.right_stick_click || h.right_stick_click;
        all.buttons = static_cast<std::uint16_t>(all.buttons | h.buttons);
    }
    for (std::size_t i = 0; i < most_chords; ++i) c.chords[i].store(chords[i], std::memory_order_release);
    c.buttons.store(all.buttons, std::memory_order_release);
    c.lt.store(all.left_trigger, std::memory_order_release);
    c.rt.store(all.right_trigger, std::memory_order_release);
    c.left_x.store(all.left_x_grinding, std::memory_order_release);
    c.right_stick.store(all.right_stick, std::memory_order_release);
    c.l3.store(all.left_stick_click, std::memory_order_release);
    c.r3.store(all.right_stick_click, std::memory_order_release);
    c.idle.store(c.hidden.empty(), std::memory_order_release);
    // (Nothing hidden: still there while a chord's button is kept, until it is let go of; filter_pad gives it back then.)
    if (!c.hidden.empty()) DingoSDKOverlaySetGamepadFilter(&filter_pad);
    else if (!any_kept(c)) DingoSDKOverlaySetGamepadFilter(nullptr);
}
} // namespace

bool available() noexcept { return launches::available(); }
const char* hide(std::string_view owner, Hidden hidden) {
    if (!available()) return "hiding pad controls is unavailable for this game build";
    if (hidden.left_x_grinding) (void)launches::grinding(); // the physics steps followed from now on
    auto& c = control();
    std::lock_guard lock(c.mutex);
    // (Every plugin's chords together, each once: at most most_chords.)
    std::array<std::uint32_t, most_chords> seen{};
    std::size_t count = 0;
    bool over = false;
    const auto add = [&](const Hidden& h) {
        for (const auto chord : h.chords) {
            if (!chord_of_two(chord) || std::find(seen.begin(), seen.begin() + count, chord) != seen.begin() + count) continue;
            if (count == most_chords) over = true;
            else seen[count++] = chord;
        }
    };
    for (const auto& [name, h] : c.hidden)
        if (name != owner) add(h);
    add(hidden);
    if (over) return "all plugins' chords together are at most 16";
    if (hidden.any()) c.hidden.insert_or_assign(std::string(owner), hidden);
    else if (const auto found = c.hidden.find(owner); found != c.hidden.end()) c.hidden.erase(found);
    publish(c);
    return nullptr;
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
