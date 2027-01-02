#include "Engine/Game/Skater/first_person_look.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace dingosdk::first_person;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
bool near(float a, float b, float e = 1e-4f) { return std::abs(a - b) < e; }
// A head looking along -z from (1, 2, 3): rows right (+x), up (+y), back (+z), position; the fourth lanes 7 (kept as they are).
std::array<float, 16> head() { return {1, 0, 0, 7, 0, 1, 0, 7, 0, 0, 1, 7, 1, 2, 3, 1}; }
// The hips the body turns on, under the head.
constexpr std::array<float, 3> pivot{1, 1, 3};
std::array<float, 3> forward(const std::array<float, 16>& m) { return {-m[8], -m[9], -m[10]}; }

// The stick turns it off the board, at Freecam's rate: right (look_x over 0) turns right, up (look_y under 0) looks up.
void the_stick_turns_the_head_off_the_board() {
    auto look = step_look({}, 25, 0, true, false, 1 / 60.0f);
    check(near(look.yaw, -25 * look_rate / 60) && look.pitch == 0, "A full stick right: a tick's turn at Freecam's rate");
    const auto right = forward(looked(head(), look, pivot));
    check(right[0] > 0 && near(right[1], 0), "Turned right, level");
    look = step_look({}, 0, -25, true, false, 1 / 60.0f);
    check(near(look.pitch, 25 * look_rate / 60), "A full stick up: a tick's look up");
    const auto up = forward(looked(head(), look, pivot));
    check(up[1] > 0 && near(up[0], 0), "Looking up, not round");
}
// The same turn in the same time at any frame rate, and at 60 a second Freecam's.
void as_fast_at_any_frame_rate() {
    for (const int rate : {30, 60, 144, 240}) {
        Look look{};
        for (int i = 0; i < rate / 6; ++i) look = step_look(look, 25, -10, true, false, 1.0f / static_cast<float>(rate));
        const float seconds = static_cast<float>(rate / 6) / static_cast<float>(rate);
        check(near(look.yaw, -25 * 0.0025f * 60 * seconds, 1e-3f) && near(look.pitch, 10 * 0.0025f * 60 * seconds, 1e-3f), "As far in the same time");
    }
}
// On foot with the stick at rest (a menu or the chat has the input): the view stays where it was turned.
void stays_with_the_stick_at_rest() {
    Look look{0.4f, -0.3f};
    for (int i = 0; i < 300; ++i) look = step_look(look, 0, 0, true, false, 1 / 60.0f);
    check(look.yaw == 0.4f && look.pitch == -0.3f && look.body == 0, "Not eased back while on foot");
}
// As far as a head turns from the body, and the view never past pitch_most from level.
void as_far_as_a_head_turns() {
    Look look{};
    // (Faster than the body turns: the head goes to its limit, and the body comes round after it.)
    for (int i = 0; i < 30; ++i) look = step_look(look, -250, -25, true, false, 1 / 60.0f);
    check(near(look.yaw - look.body, yaw_most, 0.05f) && look.body > 0.5f, "The head held at its limit from the body, the body coming round");
    for (int i = 0; i < 1000; ++i) look = step_look(look, 0, -25, true, false, 1 / 60.0f);
    check(near(look.pitch, pitch_most), "Held at the pitch's limit");
    auto m = head();
    // (The head already looking up 1 radian: the look can only add what is left to pitch_most.)
    const float a = 1.0f;
    m[4] = 0, m[5] = std::cos(a), m[6] = std::sin(a);
    m[8] = 0, m[9] = -std::sin(a), m[10] = std::cos(a);
    const auto f = forward(looked(m, {0, 1.2f}, pivot));
    check(near(std::asin(f[1]), pitch_most, 1e-3f), "Never past pitch_most from level");
}
// The body stays while the head turns a little; past body_turn_start it turns, at SnowSkate's rate, until it faces the view.
// Walking, it turns to the view at once, faster. The view can go all the way round.
void the_body_follows_the_head() {
    Look look{};
    for (int i = 0; i < 5; ++i) look = step_look(look, -25, 0, true, false, 1 / 60.0f);
    check(near(look.yaw, 5 * 25 * look_rate / 60) && look.body == 0 && !look.turning, "A little: the head alone");
    look = {body_turn_start + 0.1f, 0, 0, false};
    look = step_look(look, 0, 0, true, false, 0.1f);
    check(look.turning && near(look.body, body_turn_rate * 0.1f), "Past the start: turning, at its rate");
    for (int i = 0; i < 120; ++i) look = step_look(look, 0, 0, true, false, 1 / 60.0f);
    check(!look.turning && near(look.body, look.yaw, 0.01f), "Then facing the view, and still");
    look = step_look({0.2f, 0, 0, false}, 0, 0, true, true, 0.01f);
    check(look.turning && near(look.body, body_turn_rate_walking * 0.01f), "Walking: at once, faster");
    look = {};
    for (int i = 0; i < 2000; ++i) look = step_look(look, -250, 0, true, false, 1 / 60.0f);
    check(std::abs(look.body) <= 3.1416f + body_turn_rate / 60 && std::abs(look.yaw - look.body) <= yaw_most + 1e-4f, "Round and round: kept within one turn");
}
// The head goes round with the body: its place turned about the hips by the body's turn, its axes by the whole yaw.
void the_head_goes_round_with_the_body() {
    const auto m = head();
    const auto out = looked(m, {1.0f, 0, 1.0f, false}, pivot);
    // (The head at (1, 2, 3), straight over the hips at (1, 1, 3): the body's turn leaves it where it is.)
    check(near(out[12], 1) && near(out[13], 2) && near(out[14], 3), "Over the hips: in place");
    const std::array<float, 3> behind{1, 1, 3.5f}; // the hips half a metre behind the head
    const auto round = looked(m, {1.5708f, 0, 1.5708f, false}, behind);
    // (A quarter turn to the left about the hips: the head, 0.5 m along -z of them, goes to 0.5 m along -x of them.)
    check(near(round[12], 0.5f, 1e-3f) && near(round[13], 2) && near(round[14], 3.5f, 1e-3f), "Round the hips by the body's turn");
    const auto f = forward(round);
    check(near(f[0], -1, 1e-3f) && near(f[2], 0, 1e-3f), "Looking where the whole yaw says");
}
// Its axes stay square and whole, its place and fourth lanes as they were, and the head's own tilt is kept.
void keeps_its_place_and_tilt() {
    auto m = head();
    // (Tilted 0.3 radians about the way it looks.)
    const float t = 0.3f;
    m[0] = std::cos(t), m[1] = std::sin(t), m[2] = 0;
    m[4] = -std::sin(t), m[5] = std::cos(t), m[6] = 0;
    const auto out = looked(m, {0.8f, 0.4f}, pivot);
    for (int r = 0; r < 3; ++r) {
        float l = 0;
        for (int c = 0; c < 3; ++c) l += out[r * 4 + c] * out[r * 4 + c];
        check(near(l, 1, 1e-4f), "Each axis a unit");
        for (int q = r + 1; q < 3; ++q) {
            float d = 0;
            for (int c = 0; c < 3; ++c) d += out[r * 4 + c] * out[q * 4 + c];
            check(near(d, 0, 1e-4f), "The axes square");
        }
    }
    check(out[12] == 1 && out[13] == 2 && out[14] == 3, "Its place as it was");
    check(out[3] == 7 && out[7] == 7 && out[11] == 7 && out[15] == 1, "The fourth lanes as they were");
    // (The tilt about the way it looks: the right axis's height against the flat right.)
    const auto f = forward(out);
    const std::array<float, 3> flat{-f[2], 0, f[0]};
    const float l = std::sqrt(flat[0] * flat[0] + flat[2] * flat[2]);
    const float roll = std::asin(std::clamp(out[1], -1.0f, 1.0f));
    check(l > 0 && near(roll, std::asin(std::sin(t) * std::cos(0.4f)), 0.05f) && roll > 0.1f, "The head's own tilt kept");
}
// On the board (or no stick), eased back to the head's own view and then exactly it.
void eased_back_on_the_board() {
    Look look{1.2f, -0.6f};
    look = step_look(look, 25, 25, false, false, 1 / 60.0f);
    check(look.yaw < 1.2f && look.yaw > 1.0f && look.pitch > -0.6f, "On the board: eased back, the stick not read");
    for (int i = 0; i < 300; ++i) look = step_look(look, 0, 0, false, false, 1 / 60.0f);
    check(look.yaw == 0 && look.pitch == 0, "Then the head's own view exactly");
    look = step_look({2.5f, 0.3f, 2.0f, true}, 0, 0, false, false, 1 / 60.0f);
    check(look.body < 2.0f && !look.turning && std::abs(look.yaw - look.body) < 0.5f, "On the board: the body eased back with the view");
    for (int i = 0; i < 300; ++i) look = step_look(look, 0, 0, false, false, 1 / 60.0f);
    check(look.body == 0 && look.yaw == 0, "Then the game's own body exactly");
    check(looked(head(), look, pivot) == head(), "No look: the matrix as it is");
    look = step_look({std::nanf(""), 0}, 0, 0, true, false, 1 / 60.0f);
    check(look.yaw == 0 && look.pitch == 0, "No number: started again from none");
}
// The head level, `yaw` round to the left.
std::array<float, 16> headed(float yaw) {
    return {std::cos(yaw), 0, -std::sin(yaw), 0, 0, 1, 0, 0, std::sin(yaw), 0, std::cos(yaw), 0, 0, 0, 0, 1};
}
float off_by(float a, float b) { return std::remainder(a - b, 2 * 3.14159265f); }
// Forward after a look round, to either side or behind: the view stays where the player put it while the skater comes round to
// it by either side, his head swaying as it walks, and the body drawn ends up facing it too.
void setting_off_holds_the_view() {
    for (const float yaw : {0.4f, -0.9f, 1.7f, -2.4f, 3.0f, 3.6f})
        for (const float side : {1.0f, -1.0f}) {
            if (std::abs(yaw) < hold_behind && side * yaw < 0) continue; // (he takes the short way, but for behind)
            Look look{yaw, 0, std::abs(yaw) > 1 ? yaw : 0};
            Hold hold;
            float facing = 1.0f;
            const float view = facing + yaw;
            (void)hold_view(look, hold, headed(facing), false);
            float to_go = std::remainder(yaw, 2 * 3.14159265f);
            if (to_go * side < 0) to_go += side * 2 * 3.14159265f;
            for (int i = 0; i < 300; ++i) {
                const float step = std::clamp(to_go, -7.0f / 60, 7.0f / 60);
                facing += step, to_go -= step;
                const float sway = 0.04f * std::sin(static_cast<float>(i) * 0.2f);
                look = hold_view(look, hold, headed(facing + sway), true);
                look = step_look(look, 0, 0, true, true, 1 / 60.0f);
                check(std::abs(off_by(facing + sway + look.yaw, view)) < 0.09f, "The view where the player put it");
            }
            check(std::abs(look.yaw) < 0.05f && std::abs(look.body) < 0.05f, "The skater come round, nothing left of the look");
        }
}
// Without a look, standing still, or turned away from it, the view goes with the head as before.
void otherwise_the_view_goes_with_the_head() {
    Hold hold;
    Look look{};
    for (int i = 0; i < 60; ++i) look = hold_view(look, hold, headed(0.1f * static_cast<float>(i)), true);
    check(look.yaw == 0 && look.body == 0, "No look: steering turns the view");
    look = {1, 0, 0.5f};
    for (int i = 0; i < 10; ++i) look = hold_view(look, hold, headed(0.1f * static_cast<float>(i)), false);
    check(look.yaw == 1 && look.body == 0.5f, "Standing: the look left alone");
    for (int i = 8; i > -20; --i) look = hold_view(look, hold, headed(0.1f * static_cast<float>(i)), true);
    check(near(look.yaw, 1 + hold_sway, 1e-3f), "Sent the other way: held for the sway, then with the head");
    look = {1, 0, 0};
    hold = {};
    (void)hold_view(look, hold, headed(0), true);
    look = hold_view(look, hold, headed(2), true);
    check(look.yaw == 1, "A respawn is not a turn");
}
} // namespace

int main() {
    try {
        the_stick_turns_the_head_off_the_board();
        as_fast_at_any_frame_rate();
        stays_with_the_stick_at_rest();
        as_far_as_a_head_turns();
        the_body_follows_the_head();
        the_head_goes_round_with_the_body();
        keeps_its_place_and_tilt();
        eased_back_on_the_board();
        setting_off_holds_the_view();
        otherwise_the_view_goes_with_the_head();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "first person look tests passed\n";
    return 0;
}
