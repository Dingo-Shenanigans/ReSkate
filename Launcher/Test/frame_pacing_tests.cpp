#include "Launcher/frame_pacing.h"

#include <iostream>
#include <stdexcept>

namespace {

using dingosdk::launcher_gui::FramePacer;
using Duration = FramePacer::Duration;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void first_frame_paints_immediately() {
    FramePacer pacer;
    expect(pacer.wait_duration(Duration{1000}, true, false) == Duration{0},
        "the first frame should paint without waiting");
    expect(pacer.wait_duration(Duration{1000}, false, false) == Duration{0},
        "an unfocused first frame should still paint once");
}

void focused_input_caps_frame_rate_without_blocking_wake() {
    FramePacer pacer;
    pacer.note_frame(Duration{1'000'000});
    pacer.note_input(Duration{1'000'000});

    // A 1000 Hz mouse move 1 ms later must still respect the active frame ceiling.
    pacer.note_input(Duration{1'001'000});
    expect(pacer.wait_duration(Duration{1'001'000}, true, false) == FramePacer::active_interval - Duration{1'000},
        "rapid input must not bypass the active frame ceiling");
    expect(pacer.wait_duration(Duration{1'016'000}, true, false) == Duration{0},
        "frame paints once the active interval has elapsed");
}

void idle_throttles_and_wakes_immediately_on_new_input() {
    FramePacer pacer;
    pacer.note_input(Duration{0});
    pacer.note_frame(Duration{2'000'000});

    // Past input_hold: foreground without animation drops to idle_interval.
    const auto idle_now = Duration{2'020'000};
    expect(!pacer.input_recent(idle_now), "input older than input_hold is no longer recent");
    expect(pacer.target_interval(idle_now, true, false) == FramePacer::idle_interval,
        "idle foreground window should use idle_interval");
    expect(pacer.wait_duration(idle_now, true, false) == FramePacer::idle_interval - Duration{20'000},
        "wait should count down to idle_interval");

    // A click arriving 20 ms after the last frame wakes immediately because 20 ms >= active_interval.
    pacer.note_input(idle_now);
    expect(pacer.wait_duration(idle_now, true, false) == Duration{0},
        "new input after active_interval should paint immediately");
}

void animating_holds_active_cadence_only_while_focused() {
    FramePacer pacer;
    pacer.note_frame(Duration{5'000'000});
    expect(pacer.target_interval(Duration{5'005'000}, true, true) == FramePacer::active_interval,
        "focused animation should keep the active cadence");
    expect(pacer.target_interval(Duration{5'005'000}, false, true) == FramePacer::unfocused_interval,
        "unfocused window should throttle even while animating");
    expect(pacer.wait_duration(Duration{5'050'000}, false, true) == FramePacer::unfocused_interval - Duration{50'000},
        "unfocused wait should target unfocused_interval");
    expect(pacer.wait_duration(Duration{5'250'000}, false, true) == Duration{0},
        "unfocused window paints once unfocused_interval elapses");
}

void non_monotonic_timestamps_fail_safe() {
    FramePacer pacer;
    pacer.note_frame(Duration{10'000'000});
    pacer.note_input(Duration{10'000'000});
    expect(!pacer.input_recent(Duration{9'000'000}), "backward clock must not report recent input");
    expect(pacer.wait_duration(Duration{10'000'000}, true, false) == FramePacer::active_interval,
        "zero elapsed time waits a full active interval");
}

} // namespace

int main() {
    try {
        first_frame_paints_immediately();
        focused_input_caps_frame_rate_without_blocking_wake();
        idle_throttles_and_wakes_immediately_on_new_input();
        animating_holds_active_cadence_only_while_focused();
        non_monotonic_timestamps_fail_safe();
        std::cout << "Launcher frame pacing tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
