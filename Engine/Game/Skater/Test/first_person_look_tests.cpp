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
std::array<float, 3> forward(const std::array<float, 16>& m) { return {-m[8], -m[9], -m[10]}; }

// The stick turns it off the board, at Freecam's rate: right (look_x over 0) turns right, up (look_y under 0) looks up.
void the_stick_turns_the_head_off_the_board() {
    auto look = step_look({}, 25, 0, true, 1 / 60.0f);
    check(near(look.yaw, -25 * look_rate) && look.pitch == 0, "A full stick right: a tick's turn at Freecam's rate");
    const auto right = forward(looked(head(), look));
    check(right[0] > 0 && near(right[1], 0), "Turned right, level");
    look = step_look({}, 0, -25, true, 1 / 60.0f);
    check(near(look.pitch, 25 * look_rate), "A full stick up: a tick's look up");
    const auto up = forward(looked(head(), look));
    check(up[1] > 0 && near(up[0], 0), "Looking up, not round");
}
// As far as a head turns, and the view never past pitch_most from level.
void as_far_as_a_head_turns() {
    Look look{};
    for (int i = 0; i < 1000; ++i) look = step_look(look, -25, -25, true, 1 / 60.0f);
    check(near(look.yaw, yaw_most) && near(look.pitch, pitch_most), "Held at the limits");
    auto m = head();
    // (The head already looking up 1 radian: the look can only add what is left to pitch_most.)
    const float a = 1.0f;
    m[4] = 0, m[5] = std::cos(a), m[6] = std::sin(a);
    m[8] = 0, m[9] = -std::sin(a), m[10] = std::cos(a);
    const auto f = forward(looked(m, {0, 1.2f}));
    check(near(std::asin(f[1]), pitch_most, 1e-3f), "Never past pitch_most from level");
}
// Its axes stay square and whole, its place and fourth lanes as they were, and the head's own tilt is kept.
void keeps_its_place_and_tilt() {
    auto m = head();
    // (Tilted 0.3 radians about the way it looks.)
    const float t = 0.3f;
    m[0] = std::cos(t), m[1] = std::sin(t), m[2] = 0;
    m[4] = -std::sin(t), m[5] = std::cos(t), m[6] = 0;
    const auto out = looked(m, {0.8f, 0.4f});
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
    look = step_look(look, 25, 25, false, 1 / 60.0f);
    check(look.yaw < 1.2f && look.yaw > 1.0f && look.pitch > -0.6f, "On the board: eased back, the stick not read");
    for (int i = 0; i < 300; ++i) look = step_look(look, 0, 0, false, 1 / 60.0f);
    check(look.yaw == 0 && look.pitch == 0, "Then the head's own view exactly");
    check(looked(head(), look) == head(), "No look: the matrix as it is");
    look = step_look({std::nanf(""), 0}, 0, 0, true, 1 / 60.0f);
    check(look.yaw == 0 && look.pitch == 0, "No number: started again from none");
}
} // namespace

int main() {
    try {
        the_stick_turns_the_head_off_the_board();
        as_far_as_a_head_turns();
        keeps_its_place_and_tilt();
        eased_back_on_the_board();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "first person look tests passed\n";
    return 0;
}
