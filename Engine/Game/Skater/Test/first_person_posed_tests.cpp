#include "Engine/Game/Skater/first_person_posed.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace dingosdk::first_person;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
Eyes standing() {
    Eyes e;
    e.head = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 1.6f, 0, 1};
    e.hips = {0, 0.9f, 0};
    return e;
}
Eyes lowered(float by) {
    auto e = standing();
    e.head[13] -= by;
    e.hips[1] -= by;
    return e;
}
// A kneel 0.8 m down in a fifth of a second and up again: the view stays at the eyes drawn, True first person or not.
void a_kneel_is_followed_down_and_up() {
    for (const bool stabilize : {true, false}) {
        Settings settings;
        settings.stabilize = stabilize;
        FrameSpring spring;
        const auto game = standing();
        float last = 1.6f, furthest = 0, step = 0, lowest = 2;
        for (int i = 0; i < 180; ++i) {
            const float t = static_cast<float>(i) / 60;
            const float u = std::clamp(std::min(t - 0.5f, 2.0f - t) / 0.2f, 0.0f, 1.0f);
            const auto drawn = lowered(0.8f * u * u * (3 - 2 * u));
            spring.begin(t);
            // (As the render does: the head the game has first, then the one drawn.)
            (void)spring.sample(game.head, settings, game.origin);
            const float share = posed_share(game, drawn);
            const auto eyes = posed_eyes(game, game, drawn, share);
            const auto view = spring.sample(eyes.head, posed_settings(settings, share), eyes.origin);
            furthest = std::max(furthest, std::abs(view[13] - drawn.head[13]));
            step = std::max(step, std::abs(view[13] - last));
            lowest = std::min(lowest, view[13]);
            last = view[13];
        }
        check(furthest < 0.12f, "The view stays with the eyes");
        check(std::abs(lowest - 0.8f) < 0.01f, "All the way down");
        check(step < 0.16f, "Without a jump");
    }
}
// A pose that leaves the head where it is leaves the view and its settings as they were.
void a_pose_of_the_arms_changes_nothing() {
    const auto e = standing();
    const float share = posed_share(e, e);
    check(share == 0, "Nothing moved: no share");
    auto read = e;
    read.head[12] = read.origin[0] = read.hips[0] = 0.07f; // (the physics moved the skater 7 cm after the read)
    const auto out = posed_eyes(read, e, e, share);
    check(out.head == read.head && out.origin == read.origin && out.hips == read.hips, "The head as it was read");
    Settings settings;
    check(posed_settings(settings, share).bob == settings.bob, "The settings as they were");
}
// Moved whole, the head drawn is the one followed, wherever the read one was.
void moved_whole_is_the_head_drawn() {
    const auto before = standing(), after = lowered(0.5f);
    auto read = before;
    read.head[12] = read.origin[0] = 0.07f;
    const float share = posed_share(before, after);
    check(share == 1, "Past posed_whole: all of it");
    const auto out = posed_eyes(read, before, after, share);
    check(out.head == after.head && out.origin == after.origin && out.hips == after.hips, "The head drawn");
}
} // namespace

int main() {
    try {
        a_kneel_is_followed_down_and_up();
        a_pose_of_the_arms_changes_nothing();
        moved_whole_is_the_head_drawn();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "first person posed tests passed\n";
    return 0;
}
