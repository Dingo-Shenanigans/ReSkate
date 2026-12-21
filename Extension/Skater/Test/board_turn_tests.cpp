// The carried board turned with the body drawn, apart from the game: it goes round the hips as the hands do, and only while it
// is in them.
#include "Extension/Skater/board_turn.h"
#include <array>
#include <iostream>
#include <stdexcept>

using namespace dingosdk;
using namespace dingosdk::skater_animation;
namespace {
using anim_studio::Joint;
using anim_studio::Vec3;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
bool near(float a, float b, float e = 1e-4f) { return std::abs(a - b) < e; }
bool near(const Vec3& a, const Vec3& b) { return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]); }

void goes_round_the_hips() {
    const Vec3 hips{10, 1, 5};
    Joint board;
    board.position = {10.4f, 0.8f, 5}; // at the right hand of a skater facing -z
    board.scale = {1, 1, 1};
    const auto quarter = turned_about(board, hips, 1.5707963f);
    check(near(quarter.position, {10, 0.8f, 4.6f}), "A quarter turn left: from the right (+x) to ahead (-z), at its height");
    check(near(anim_studio::rotate(quarter.rotation, {0, 0, -1}), {-1, 0, 0}), "What pointed ahead points left");
    const auto half = turned_about(board, hips, 3.1415927f);
    check(near(half.position, {9.6f, 0.8f, 5}), "Half a turn: the other side");
    const auto none = turned_about(board, hips, 0);
    check(near(none.position, board.position) && none.scale == board.scale, "No turn: where it was");
}
// A hand holding the board stays as far from it, the hand turned with the body and the board with this.
void stays_in_the_hand() {
    const Vec3 hips{-3, 1, 2};
    Joint hand, board;
    hand.position = {-2.7f, 0.9f, 2.1f};
    board.position = {-2.6f, 0.7f, 2.2f};
    const auto apart = [](const Joint& a, const Joint& b) {
        const std::array<Vec3, 1> wrist{a.position}, deck{b.position};
        return hand_from_board(wrist, deck);
    };
    for (const float yaw : {0.6f, -1.4f, 3.0f})
        check(near(apart(turned_about(hand, hips, yaw), turned_about(board, hips, yaw)), apart(hand, board)), "As near the hand as it was");
}
void only_while_in_the_hands() {
    CarriedBoard held;
    check(held.step(0.2f, 1.0) == 1.0f, "In the hands as the body starts to turn: with it at once");
    CarriedBoard lying;
    check(lying.step(0.8f, 1.0) == 0.0f, "Lying on the ground: left there");
    // Let go: eased back, not at once; and between the two distances it stays as it was.
    check(held.step(0.5f, 1.016) == 1.0f && held.carried, "A little further from the wrist: still held");
    const float first = held.step(0.9f, 1.032);
    check(first < 1.0f && first > 0.8f, "Let go: eased");
    double now = 1.032;
    for (int i = 0; i < 12; ++i) held.step(0.9f, now += 0.016);
    check(held.weight == 0.0f, "Then none of the turn");
    check(held.step(0.5f, now += 0.016) == 0.0f, "Not taken up again until nearer");
    for (int i = 0; i < 12; ++i) held.step(0.2f, now += 0.016);
    check(held.weight == 1.0f, "Picked up: all of it again");
    check(held.step(0.9f, now + 5) == 0.0f, "After a pause: where it should be at once");
}
} // namespace

int main() {
    try {
        goes_round_the_hips();
        stays_in_the_hand();
        only_while_in_the_hands();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "board turn tests passed\n";
    return 0;
}
