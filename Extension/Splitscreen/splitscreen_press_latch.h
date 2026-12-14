#pragma once
#include <array>
#include <atomic>
#include <cstdint>

// Menu presses that fall between two frames.
//
// The menus ReSkate draws (the pause menu's Multiplayer and Maps pages, its cards) read the
// controller once a frame and act on a button that is down now and was not last frame. With four
// instances sharing the GPU a frame can take 70 to 540 ms (BUG-007, 2026-12-09: P1's Multiplayer
// and Maps pages at 31 FPS with 1% lows of 5.8 FPS), and a quick tap of the D-pad or A, 50 to 100 ms,
// is pressed and let go between two reads: the menu never sees it and the player presses again.
//
// So a thread of its own samples the pad every few milliseconds and counts each button's presses
// (PressLatchSource). Each reading thread remembers the count it last saw (PressLatchReader): a
// press it has not seen is reported as held for that read, and for any other read within
// `hold_ms` of it (the other menus drawn in the same frame), whether or not the button is still
// down. The next frame then sees it let go, so the press is one edge, never lost and never
// doubled. Reporting a button held a little long is harmless (it is still one press); reporting it
// too short is what lost the presses.
namespace dingosdk::splitscreen {

inline constexpr std::size_t kPressLatchButtons = 18;  // XInput's 16 buttons, then LT and RT
inline constexpr std::uint64_t kPressLatchHoldMs = 5;   // reads closer than this are one frame's
// A thread that has not read for this long starts afresh: what was pressed meanwhile was nobody's
// (a menu opened later must not take the press that opened it). Longer than the worst 4P hitch seen.
inline constexpr std::uint64_t kPressLatchIdleMs = 750;

// Written by the sampling thread, read by any thread.
struct PressLatchSource {
    std::array<std::atomic<std::uint32_t>, kPressLatchButtons> presses{};
    std::uint32_t previous{};  // (the sampling thread's own)

    // One sample of the buttons (bit i: button i down). Counts the ones that went down.
    void sample(std::uint32_t buttons) noexcept {
        const std::uint32_t rising = buttons & ~previous;
        previous = buttons;
        for (std::size_t i = 0; i < kPressLatchButtons; ++i)
            if (rising & (1u << i)) presses[i].fetch_add(1, std::memory_order_relaxed);
    }
    // The sampler stopped (no pad, nobody reading): the next press it sees is a press.
    void reset() noexcept { previous = 0; }
};

// One per reading thread.
struct PressLatchReader {
    std::array<std::uint32_t, kPressLatchButtons> seen{};
    std::array<std::uint64_t, kPressLatchButtons> shown_at{};  // when a press was first reported; 0: not showing
    std::uint64_t last_read{};
    bool primed{};

    // `buttons`: what the pad holds now. Returns it with every press this thread has not seen yet
    // (or saw less than `hold_ms` ago) added as held.
    [[nodiscard]] std::uint32_t apply(std::uint32_t buttons, const PressLatchSource& source, std::uint64_t now_ms,
                                      std::uint64_t hold_ms = kPressLatchHoldMs) noexcept {
        std::uint32_t result = buttons;
        if (primed && now_ms - last_read > kPressLatchIdleMs) primed = false;
        last_read = now_ms;
        for (std::size_t i = 0; i < kPressLatchButtons; ++i) {
            const auto count = source.presses[i].load(std::memory_order_relaxed);
            // (The presses made before this thread first read are not its.)
            if (!primed) { seen[i] = count; shown_at[i] = 0; continue; }
            if (count != seen[i]) {
                seen[i] = count;
                shown_at[i] = now_ms ? now_ms : 1;
            }
            if (shown_at[i]) {
                if (now_ms - shown_at[i] < hold_ms) result |= 1u << i;
                else shown_at[i] = 0;
            }
        }
        primed = true;
        return result;
    }
};

// Guest splitscreen instances are controller-only and spoof foreground focus so they keep
// rendering. Allowing them to call ClipCursor / SetCursorPos / SetPhysicalCursorPos makes
// P2-P4 ping-pong the shared Windows cursor across quadrant borders, which causes P1's hub
// menus to see spurious MouseDelta and clear the D-pad focus ring (BUG-007).
[[nodiscard]] inline constexpr bool guest_blocks_cursor_mutation(bool is_guest) noexcept {
    return is_guest;
}

// Mouse movement outside this instance's client viewport (for example, a cursor resting in
// another quadrant or on another monitor) must not steal focus from controller navigation.
[[nodiscard]] inline constexpr bool pointer_moved_in_viewport(
    float pos_x, float pos_y, float display_w, float display_h, float delta_x, float delta_y) noexcept {
    if (delta_x == 0.0f && delta_y == 0.0f) return false;
    return pos_x >= 0.0f && pos_y >= 0.0f && pos_x < display_w && pos_y < display_h;
}

} // namespace dingosdk::splitscreen
