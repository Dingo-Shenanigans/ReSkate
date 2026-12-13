#pragma once

#include <chrono>
#include <cstdint>

// Software frame pacing for the launcher window: caps active redraws to ~60 Hz even when VSync is
// overridden off or the monitor runs at 144-360 Hz, slows down when the window sits idle, and
// idles further while unfocused. Pure timing logic so unit tests can drive it without a window.
namespace dingosdk::launcher_gui {

struct FramePacer {
    using Duration = std::chrono::microseconds;

    // 16 ms (~62.5 Hz) stays clear of a 60 Hz display's 16.67 ms vblank cadence so Present(1, 0)
    // does not miss vblanks on 60 Hz panels, while capping high-Hz displays and VSync-off drivers.
    static constexpr Duration active_interval{16'000};
    // Foreground with no recent input or animation: ~15 Hz keeps the slow background drift smooth
    // and wakes quickly on gamepad input without burning GPU/CPU at full refresh rate.
    static constexpr Duration idle_interval{66'667};
    // Unfocused (not minimized or hidden): 4 Hz keeps progress bars moving while staying near 0%.
    static constexpr Duration unfocused_interval{250'000};
    // Stay at the active cadence for a short tail after the last input so clicks, fades, and
    // scroll inertia finish smoothly.
    static constexpr Duration input_hold{1'500'000};

    Duration last_frame{};
    Duration last_input{};
    bool has_frame{};
    bool has_input{};

    void note_input(Duration now) noexcept {
        last_input = now;
        has_input = true;
    }

    void note_frame(Duration now) noexcept {
        last_frame = now;
        has_frame = true;
    }

    bool input_recent(Duration now) const noexcept {
        if (!has_input || now < last_input) return false;
        return now - last_input < input_hold;
    }

    Duration target_interval(Duration now, bool foreground, bool animating) const noexcept {
        if (!foreground) return unfocused_interval;
        if (animating || input_recent(now)) return active_interval;
        return idle_interval;
    }

    // How long to wait before starting the next frame (0 means paint now).
    Duration wait_duration(Duration now, bool foreground, bool animating) const noexcept {
        if (!has_frame) return Duration{0};
        if (now <= last_frame) return target_interval(now, foreground, animating);
        const auto target = target_interval(now, foreground, animating);
        const auto elapsed = now - last_frame;
        return elapsed >= target ? Duration{0} : target - elapsed;
    }
};

} // namespace dingosdk::launcher_gui
