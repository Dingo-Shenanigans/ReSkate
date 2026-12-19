#include "Extension/Rendering/view_zoom.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace dingosdk::zoomed_view;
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
} // namespace

int main() {
    try {
        zooms_the_games_own_every_frame();
        never_zooms_its_own_zoom();
        gives_the_games_own_back();
        starts_again_on_another_view();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "view zoom tests passed\n";
    return 0;
}
