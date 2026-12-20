#include "Extension/Rendering/game_view_change.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace dingosdk::zoomed_view;
namespace shift = dingosdk::shifted_view;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
bool near(std::optional<float> value, float want) { return value && std::abs(*value - want) < 1e-5f; }

// The game sets its view's field of view again every frame: each frame is zoomed from the game's own.
void zooms_the_games_own_every_frame() {
    Zoomed z;
    check(!step(z, 0x1000, 1.0f, 1.0f), "No zoom: the view left alone");
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f), "Zoomed from the game's own");
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f), "The game set its own again: zoomed from it again");
    check(near(step(z, 0x1000, 1.2f, 0.5f), 0.6f), "The game's own changed: zoomed from the new one");
}
// The game leaves its view as it was (its setter has nothing new): what was written here is never zoomed again.
void never_zooms_its_own_zoom() {
    Zoomed z;
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f), "Zoomed");
    check(!step(z, 0x1000, 0.8f, 0.8f), "Its own zoom found again: left as it is, not zoomed twice");
    check(near(step(z, 0x1000, 0.8f, 0.5f), 0.5f), "A new zoom is on the game's own, not on the zoomed one");
}
// The zoom ends: the game's own given back, unless the game set it itself.
void gives_the_games_own_back() {
    Zoomed z;
    (void)step(z, 0x1000, 1.0f, 0.8f);
    check(near(step(z, 0x1000, 0.8f, 1.0f), 1.0f), "The game's own given back");
    check(!step(z, 0x1000, 1.0f, 1.0f), "And then left alone");
    (void)step(z, 0x1000, 1.0f, 0.8f);
    check(!step(z, 0x1000, 1.0f, 1.0f), "The game set its own: nothing to give back");
}
// Another view, or none, or a field of view that is no number: started again from what is there.
void starts_again_on_another_view() {
    Zoomed z;
    (void)step(z, 0x1000, 1.0f, 0.8f);
    check(near(step(z, 0x2000, 0.8f, 0.5f), 0.4f), "Another view: its own is what it has");
    check(!step(z, 0, 0.0f, 0.5f), "No view: nothing");
    check(!step(z, 0x2000, std::nanf(""), 0.5f), "No number: nothing");
    check(near(step(z, 0x2000, 1.0f, 0.5f), 0.5f), "Then from the view's own again");
}
// A camera looking along -z from (1, 2, 3), its origin at (1, 0, 0): its rows right, up, back and position.
shift::Camera camera_at(float y) {
    shift::Camera c{};
    const float world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, y, 3, 1};
    for (int i = 0; i < 16; ++i) c[16 + i] = c[i] = world[i];
    c[12] = 0; // (measured from the origin)
    c[32] = 1;
    return c;
}
// The game sets its camera every frame: each frame moved from the game's own, along the camera's own axes.
void shifts_the_games_own_every_frame() {
    shift::Shifted z;
    check(!shift::step(z, 0x1000, camera_at(2), {0, 0, 0}), "No shift: the camera left alone");
    auto set = shift::step(z, 0x1000, camera_at(2), {0, 0.3f, 0.5f});
    check(set && std::abs((*set)[16 + 13] - 2.3f) < 1e-5f && std::abs((*set)[16 + 14] - 3.5f) < 1e-5f, "Moved up and back, in the world");
    check(std::abs((*set)[13] - 2.3f) < 1e-5f && std::abs((*set)[12] - 0.0f) < 1e-5f, "And measured from the origin");
    check(std::abs((*set)[32] - 1.0f) < 1e-6f, "The origin as it was");
    set = shift::step(z, 0x1000, camera_at(2.5f), {0, 0.3f, 0});
    check(set && std::abs((*set)[16 + 13] - 2.8f) < 1e-5f, "The game moved its own: moved from the new one");
}
// What was written here is never moved again, and the game's own comes back as the shift ends.
void never_shifts_its_own_shift() {
    shift::Shifted z;
    const auto moved = *shift::step(z, 0x1000, camera_at(2), {0, 0.3f, 0});
    check(!shift::step(z, 0x1000, moved, {0, 0.3f, 0}), "Its own found again: left as it is");
    const auto back = shift::step(z, 0x1000, moved, {0, 0, 0});
    check(back && std::abs((*back)[16 + 13] - 2.0f) < 1e-5f, "The game's own given back");
    check(!shift::step(z, 0x1000, camera_at(2), {0, 0, 0}), "And then left alone");
    shift::Camera broken = camera_at(2);
    broken[5] = std::nanf("");
    check(!shift::step(z, 0x1000, broken, {0, 0.3f, 0}), "A camera that is no number: left alone");
}
} // namespace

int main() {
    try {
        zooms_the_games_own_every_frame();
        never_zooms_its_own_zoom();
        gives_the_games_own_back();
        starts_again_on_another_view();
        shifts_the_games_own_every_frame();
        never_shifts_its_own_shift();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "game view change tests passed\n";
    return 0;
}
