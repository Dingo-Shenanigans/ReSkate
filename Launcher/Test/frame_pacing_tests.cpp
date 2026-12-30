#include "Launcher/frame_pacing.h"
#include "Launcher/gamepad_input.h"

#include <imgui.h>

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

using dingosdk::launcher_gui::FramePacer;
using dingosdk::launcher_gui::PadFeed;
using dingosdk::launcher_gui::PadState;
using dingosdk::launcher_gui::ResizePacer;
using Duration = FramePacer::Duration;

constexpr std::uint16_t button_b = 0x2000;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct ImGuiScope {
    ImGuiContext* ctx{};
    ImGuiScope() {
        ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 720);
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        unsigned char* pixels{};
        int w{}, h{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    }
    ~ImGuiScope() {
        if (ctx) ImGui::DestroyContext(ctx);
    }
};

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

    const auto idle_now = Duration{2'020'000};
    expect(!pacer.input_recent(idle_now), "input older than input_hold is no longer recent");
    expect(pacer.target_interval(idle_now, true, false) == FramePacer::idle_interval,
        "idle foreground window should use idle_interval");
    expect(pacer.wait_duration(idle_now, true, false) == FramePacer::idle_interval - Duration{20'000},
        "wait should count down to idle_interval");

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

void unfocused_direct_input_wakes_and_focus_loss_clears_old_input() {
    FramePacer pacer;
    pacer.note_frame(Duration{7'000'000});
    pacer.note_input(Duration{7'000'000});
    pacer.clear_input();
    expect(pacer.target_interval(Duration{7'050'000}, false, false) == FramePacer::unfocused_interval,
        "clearing input on focus loss drops immediately to unfocused_interval");

    pacer.note_input(Duration{7'050'000});
    expect(pacer.target_interval(Duration{7'050'000}, false, false) == FramePacer::active_interval,
        "direct input on an unfocused window should wake to active_interval");
    expect(pacer.wait_duration(Duration{7'050'000}, false, false) == Duration{0},
        "unfocused wheel/drop after active_interval should paint immediately");
    expect(pacer.target_interval(Duration{8'600'000}, false, false) == FramePacer::unfocused_interval,
        "unfocused window returns to unfocused_interval once input_hold expires");
}

void non_monotonic_timestamps_fail_safe() {
    FramePacer pacer;
    pacer.note_frame(Duration{10'000'000});
    pacer.note_input(Duration{10'000'000});
    expect(!pacer.input_recent(Duration{9'000'000}), "backward clock must not report recent input");
    expect(pacer.wait_duration(Duration{10'000'000}, true, false) == FramePacer::active_interval,
        "zero elapsed time waits a full active interval");
}

// Checklist #1: A short controller press after idle hold expires reaches ImGui exactly once.
void short_controller_press_after_idle_reaches_imgui_once() {
    ImGuiScope imgui;
    FramePacer pacer;
    PadFeed feed(false);
    auto& io = ImGui::GetIO();

    // Establish connected idle pad and let input_hold expire.
    Duration now{0};
    PadState idle_pad;
    idle_pad.connected = true;
    auto paint_frame = [&](Duration at, const PadState& state, float dt) {
        pacer.note_frame(at);
        io.DeltaTime = dt;
        const bool active = feed.update(io, state, 1.0f);
        if (active) pacer.note_input(at);
        ImGui::NewFrame();
        feed.after_new_frame();
        ImGui::Begin("##w", nullptr, ImGuiWindowFlags_NoDecoration);
        const bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        ImGui::End();
        ImGui::Render();
        return esc;
    };

    paint_frame(Duration{0}, idle_pad, 1.0f / 60.0f);
    // Advance past input_hold (2.0 s) and paint an idle frame.
    const Duration idle_frame_at{2'000'000};
    paint_frame(idle_frame_at, idle_pad, 1.0f / 15.0f);
    expect(!pacer.input_recent(idle_frame_at), "input_hold has expired");

    // Simulate B held from 10 ms to 50 ms after the idle frame, driving FramePacer's real
    // should_sample_idle_pad() + loop_wait() + sample_idle() flow.
    int escapes = 0;
    int idle_paints_before_press = 0;
    now = idle_frame_at;
    Duration last_paint = idle_frame_at;
    Duration last_sample = idle_frame_at;

    // Verify should_sample_idle_pad() refuses while active or before active_interval elapses.
    expect(!pacer.should_sample_idle_pad(idle_frame_at + Duration{4'000}, true, false, true, last_sample),
        "high-rate wake inside active_interval must not spin controller reads");
    expect(!pacer.should_sample_idle_pad(idle_frame_at + Duration{20'000}, true, true, true, last_sample),
        "active animating cadence must not call sample_idle()");
    expect(!pacer.should_sample_idle_pad(idle_frame_at + Duration{20'000}, false, false, true, last_sample),
        "unfocused window must not call sample_idle()");
    expect(pacer.should_sample_idle_pad(idle_frame_at + Duration{16'000}, true, false, true, last_sample),
        "idle pacing allows sample_idle() once active_interval has elapsed");

    for (int step = 0; step < 12; ++step) {
        const auto wait = pacer.loop_wait(now, true, false, true, last_sample);
        if (wait.count() > 0) now += wait;
        const auto rel_ms = (now - idle_frame_at).count() / 1000;
        PadState current = idle_pad;
        if (rel_ms >= 10 && rel_ms <= 50) current.buttons = button_b;

        auto frame_wait = pacer.wait_duration(now, true, false);
        if (pacer.should_sample_idle_pad(now, true, false, true, last_sample)) {
            const float sdt = static_cast<float>((now - last_sample).count()) * 1e-6f;
            last_sample = now;
            if (feed.sample_idle(current, sdt)) {
                pacer.note_input(now);
                frame_wait = pacer.wait_duration(now, true, false);
            }
        }
        if (frame_wait.count() == 0) {
            if (rel_ms < 10) ++idle_paints_before_press;
            const float fdt = static_cast<float>((now - last_paint).count()) * 1e-6f;
            last_paint = now;
            last_sample = now;
            if (paint_frame(now, current, fdt)) ++escapes;
        }
    }
    expect(idle_paints_before_press == 0, "no extra idle frames painted before the press");
    expect(escapes == 1, "B press 10-50 ms after idle frame must reach ImGui Escape exactly once");

    // Also verify an ultra-short tap caught by sample_idle and released before paint() still reaches ImGui once.
    const Duration tap_idle{5'000'000};
    paint_frame(tap_idle, idle_pad, 1.0f / 15.0f);
    PadState b_down = idle_pad;
    b_down.buttons = button_b;
    expect(feed.sample_idle(b_down, 0.012f), "sample_idle catches transient B press");
    // Released before paint() runs at +16 ms:
    int tap_escapes = 0;
    if (paint_frame(tap_idle + Duration{16'000}, idle_pad, 0.016f)) ++tap_escapes;
    if (paint_frame(tap_idle + Duration{32'000}, idle_pad, 0.016f)) ++tap_escapes;
    expect(tap_escapes == 1, "latched press released before paint still delivers Escape exactly once");
}

// Checklist #2: First stick movement, trackpad swipe, and scroll after idle don't inherit full idle DeltaTime.
void first_movement_and_scroll_after_idle_are_bounded() {
    auto measure_pointer_step = [](bool trackpad, bool via_sample_idle) {
        ImGuiScope imgui;
        PadFeed feed(trackpad);
        auto& io = ImGui::GetIO();
        io.MousePos = ImVec2(400, 300);

        PadState rest;
        rest.connected = true;
        // Let stick rest settle over 0.4 s at 60 Hz.
        for (int i = 0; i < 25; ++i) {
            io.DeltaTime = 1.0f / 60.0f;
            feed.update(io, rest, 1.0f);
            ImGui::NewFrame();
            feed.after_new_frame();
            ImGui::EndFrame();
        }
        // Simulate either a direct idle-frame tilt or an idle wake caught by sample_idle().
        PadState tilted = rest;
        tilted.right_x = 32767;
        if (via_sample_idle) {
            expect(feed.sample_idle(tilted, PadFeed::active_sample_dt),
                "sample_idle detects first stick deflection");
            io.DeltaTime = 1.0f / 15.0f;
        } else {
            io.DeltaTime = 1.0f / 15.0f;
        }
        feed.update(io, tilted, 1.0f);
        ImGui::NewFrame();
        feed.after_new_frame();
        const float moved = io.MousePos.x - 400.0f;
        ImGui::EndFrame();
        return moved;
    };

    for (bool via_sample_idle : {false, true}) {
        const float stick_px = measure_pointer_step(false, via_sample_idle);
        const float trackpad_px = measure_pointer_step(true, via_sample_idle);
        expect(stick_px > 18.0f && stick_px <= 25.0f,
            "first right-stick move after idle must match ~23 px active step, not ~93 px idle jump");
        expect(trackpad_px > 38.0f && trackpad_px <= 45.0f,
            "first trackpad swipe after idle must match ~43 px active step, not ~173 px idle jump");
    }

    // Left stick scrolling after idle.
    {
        ImGuiScope imgui;
        PadFeed feed(false);
        auto& io = ImGui::GetIO();
        io.MousePos = ImVec2(100, 100);
        PadState rest;
        rest.connected = true;
        float scroll_after = 0.0f;
        auto run_scroll_frame = [&](const PadState& state, float dt) {
            io.DeltaTime = dt;
            feed.update(io, state, 1.0f);
            ImGui::NewFrame();
            feed.after_new_frame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 200));
            ImGui::Begin("##scroll", nullptr, ImGuiWindowFlags_NoDecoration);
            for (int r = 0; r < 40; ++r) ImGui::Text("Row %d", r);
            scroll_after = ImGui::GetScrollY();
            ImGui::End();
            ImGui::Render();
        };
        run_scroll_frame(rest, 1.0f / 60.0f);
        run_scroll_frame(rest, 1.0f / 60.0f);

        PadState scroll_down = rest;
        scroll_down.left_y = -32767;
        run_scroll_frame(scroll_down, 1.0f / 15.0f);
        expect(scroll_after > 15.0f && scroll_after <= 22.0f,
            "first left-stick scroll after idle must match ~20 px active step, not ~80 px idle jump");
    }
}

// Checklist #3: Inactive focused search field returns to idle rate and wakes promptly on next key.
void focused_search_field_returns_to_idle_and_wakes_on_key() {
    ImGuiScope imgui;
    FramePacer pacer;
    auto& io = ImGui::GetIO();
    std::array<char, 64> buf{};

    Duration now{0};
    pacer.note_input(now);
    auto run_search_frame = [&](Duration at, bool focus_now) {
        pacer.note_frame(at);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 120));
        if (focus_now) ImGui::SetNextWindowFocus();
        ImGui::Begin("##browse", nullptr, ImGuiWindowFlags_NoDecoration);
        if (focus_now) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##search", "Search mods", buf.data(), buf.size());
        ImGui::End();
        ImGui::Render();
    };

    run_search_frame(Duration{0}, true);
    run_search_frame(Duration{16'000}, false);
    run_search_frame(Duration{32'000}, false);
    expect(io.WantTextInput, "search field is genuinely focused (WantTextInput is true)");

    // Launcher animating predicate excludes WantTextInput; only active mouse drag/download/pad keeps 60 Hz.
    const bool animating = ImGui::IsAnyMouseDown();
    const Duration at_10s{10'000'000};
    expect(!animating, "inactive focused search field is not considered animating");
    expect(pacer.target_interval(at_10s, true, animating) == FramePacer::idle_interval,
        "focused search box left alone must return to 15 Hz idle_interval");

    // Next key arrives 20 ms after an idle frame: wakes immediately.
    pacer.note_frame(at_10s);
    const Duration key_at = at_10s + Duration{20'000};
    pacer.note_input(key_at);
    expect(pacer.wait_duration(key_at, true, animating) == Duration{0},
        "keypress in focused search box wakes immediately once active_interval has passed");
}

// Checklist #4: Interactive resizing respects active ceiling and paints the final client size.
void interactive_resizing_respects_ceiling_and_paints_final_size() {
    FramePacer pacer;
    ResizePacer resize;

    int paints = 0;
    std::uint32_t painted_w = 0, painted_h = 0;
    std::uint32_t latest_w = 0, latest_h = 0;
    Duration timer_due{-1};

    auto do_paint = [&](Duration at) {
        pacer.note_frame(at);
        resize.clear_pending();
        timer_due = Duration{-1};
        painted_w = latest_w;
        painted_h = latest_h;
        ++paints;
    };

    // Feed a WM_SIZE every 4 ms for 1 full second (250 events).
    for (int i = 0; i < 250; ++i) {
        const Duration now{i * 4'000};
        if (timer_due.count() >= 0 && now >= timer_due) {
            FramePacer::Duration delay{};
            if (resize.on_timer(pacer, now, delay)) do_paint(now);
            else if (delay.count() > 0) timer_due = now + delay;
            else timer_due = Duration{-1};
        }
        latest_w = 1000u + static_cast<std::uint32_t>(i);
        latest_h = 700u + static_cast<std::uint32_t>(i);
        FramePacer::Duration delay{};
        if (resize.on_size(pacer, now, delay)) {
            do_paint(now);
        } else {
            timer_due = now + delay;
        }
    }
    expect(paints >= 60 && paints <= 63,
        "250 WM_SIZE events at 4 ms intervals must be paced to the ~60 Hz active ceiling");

    // Final WM_SIZE arrives only 4 ms after the previous paint, then drag ends (WM_EXITSIZEMOVE).
    const Duration prev_paint = pacer.last_frame;
    const Duration final_size_at = prev_paint + Duration{4'000};
    latest_w = 1555;
    latest_h = 888;
    FramePacer::Duration delay{};
    expect(!resize.on_size(pacer, final_size_at, delay),
        "WM_SIZE inside active_interval defers paint");
    expect(painted_w != 1555, "deferred final size has not painted yet");
    expect(resize.end_size_move(), "WM_EXITSIZEMOVE requests final paint for coalesced size");
    do_paint(final_size_at + Duration{1'000});
    expect(painted_w == 1555 && painted_h == 888, "final client size is painted when resize drag ends");
}

} // namespace

int main() {
    try {
        first_frame_paints_immediately();
        focused_input_caps_frame_rate_without_blocking_wake();
        idle_throttles_and_wakes_immediately_on_new_input();
        animating_holds_active_cadence_only_while_focused();
        unfocused_direct_input_wakes_and_focus_loss_clears_old_input();
        non_monotonic_timestamps_fail_safe();
        short_controller_press_after_idle_reaches_imgui_once();
        first_movement_and_scroll_after_idle_are_bounded();
        focused_search_field_returns_to_idle_and_wakes_on_key();
        interactive_resizing_respects_ceiling_and_paints_final_size();
        std::cout << "Launcher frame pacing tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
