#pragma once

#include <algorithm>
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
    // without burning GPU/CPU at full refresh rate.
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

    void clear_input() noexcept {
        has_input = false;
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
        if (input_recent(now)) return active_interval;
        if (!foreground) return unfocused_interval;
        if (animating) return active_interval;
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

    // True when the launcher is currently throttled below active_interval.
    bool idle_pacing(Duration now, bool foreground, bool animating) const noexcept {
        return target_interval(now, foreground, animating) > active_interval;
    }

    // True when the message loop should poll a connected controller between idle frames.
    // Gated to idle pacing and at most once per active_interval so active 60 Hz steering/scrolling
    // keeps real frame DeltaTime and high-rate mouse moves do not spin controller reads.
    bool should_sample_idle_pad(Duration now, bool foreground, bool animating,
                                bool pad_connected, Duration last_pad_sample) const noexcept {
        if (!foreground || !pad_connected) return false;
        if (!idle_pacing(now, foreground, animating)) return false;
        if (wait_duration(now, foreground, animating).count() <= 0) return false;
        return last_pad_sample.count() <= 0 || now >= last_pad_sample + active_interval;
    }

    // How long the message loop may sleep before checking again: matches wait_duration(), except
    // while focused with a connected controller, where sleeps are capped to active_interval (and
    // to the next idle pad sample time when one has already been taken) so short controller presses
    // can be polled without redrawing idle frames.
    Duration loop_wait(Duration now, bool foreground, bool animating, bool pad_connected,
                       Duration last_pad_sample = Duration{0}) const noexcept {
        const auto frame_wait = wait_duration(now, foreground, animating);
        if (frame_wait.count() <= 0 || !foreground || !pad_connected) return frame_wait;
        auto wait = std::min(frame_wait, active_interval);
        if (idle_pacing(now, foreground, animating) && last_pad_sample.count() > 0) {
            const auto next_pad = last_pad_sample + active_interval;
            const auto pad_wait = next_pad > now ? (next_pad - now) : Duration{0};
            if (pad_wait < wait) wait = pad_wait;
        }
        return wait;
    }
};

// Enforces FramePacer::active_interval during Windows' modal WM_SIZE resize loop while ensuring
// the latest client size is always painted when the drag ends or the ceiling elapses.
struct ResizePacer {
    bool pending{};

    void clear_pending() noexcept { pending = false; }

    // Records a non-minimized WM_SIZE. Returns true if the caller should paint now; otherwise
    // `delay_out` receives the remaining delay until the next allowed paint.
    bool on_size(FramePacer& pacer, FramePacer::Duration now, FramePacer::Duration& delay_out) noexcept {
        pacer.note_input(now);
        pending = true;
        const auto wait = pacer.wait_duration(now, true, true);
        if (wait.count() <= 0) {
            pending = false;
            delay_out = FramePacer::Duration{0};
            return true;
        }
        delay_out = wait;
        return false;
    }

    // Called when the resize timer fires. Returns true if the coalesced size should paint now.
    bool on_timer(FramePacer& pacer, FramePacer::Duration now, FramePacer::Duration& delay_out) noexcept {
        if (!pending) {
            delay_out = FramePacer::Duration{0};
            return false;
        }
        const auto wait = pacer.wait_duration(now, true, true);
        if (wait.count() <= 0) {
            pending = false;
            delay_out = FramePacer::Duration{0};
            return true;
        }
        delay_out = wait;
        return false;
    }

    // Called on WM_EXITSIZEMOVE. Returns true if a deferred final size still needs to be painted.
    bool end_size_move() noexcept {
        if (!pending) return false;
        pending = false;
        return true;
    }
};

} // namespace dingosdk::launcher_gui
