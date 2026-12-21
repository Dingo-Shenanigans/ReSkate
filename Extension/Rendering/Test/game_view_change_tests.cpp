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
// The overlay and camera.get must agree with the drawn view even at both limits. A frame
// holding a clamped value still belongs to this zoom, so releasing restores the original.
void projection_matches_clamped_zoom() {
    constexpr auto radians = std::numbers::pi_v<float> / 180.0f;
    const auto check_limit = [&](float degrees, float scale, float limit) {
        Zoomed z;
        const float own = degrees * radians;
        dingosdk::set_drawn_view_change(scale, {});
        const float projected = dingosdk::zoomed_view_fov(degrees);
        check(dingosdk::valid_view_fov(projected) && std::tan(projected * radians / 2) > 0, "A usable projection");
        check(near(projected * radians, limit), "Projected FOV is clamped");
        check(near(step(z, 0x1000, own, scale), limit), "Drawn FOV is clamped");
        check(!step(z, 0x1000, limit, scale), "A held limit is not scaled again");
        check(near(step(z, 0x1000, limit, 1.0f), own), "Release restores the FOV at the limit");
    };
    check_limit(120.0f, 2.0f, 3.1f);
    check_limit(2.0f, 0.25f, 0.01f);
    dingosdk::set_drawn_view_change(1.0f, {});
    check(near(dingosdk::zoomed_view_fov(72.0f), 72.0f), "Unzoomed FOV");
}
// What the overlay is told was put on (drawn): the zoom written, and 1 whenever nothing was: no zoom, no view, a step that
// changed nothing (a zoom asked for at the limit the view is at already), and once the zoom ends.
void the_drawn_zoom_is_what_was_put_on() {
    Zoomed z;
    check(!step(z, 0x1000, 1.0f, 1.0f) && drawn(z) == 1.0f, "No zoom: 1 drawn");
    check(near(step(z, 0x1000, 1.0f, 0.8f), 0.8f) && near(drawn(z), 0.8f), "Zoomed: 0.8 drawn");
    check(!step(z, 0x1000, 0.8f, 0.8f) && near(drawn(z), 0.8f), "Held: still 0.8 drawn");
    check(near(step(z, 0x1000, 0.8f, 1.0f), 1.0f) && drawn(z) == 1.0f, "Let go: 1 drawn");
    Zoomed limit;
    check(!step(limit, 0x1000, dingosdk::view_fov_max_rad, 2.0f), "Wider asked for at the widest: nothing changed");
    check(drawn(limit) == 1.0f, "Nothing changed: 1 drawn");
    Zoomed none;
    check(!step(none, 0, 0.0f, 0.5f) && drawn(none) == 1.0f, "No view: 1 drawn");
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
// The shift asked for is the shift read; and the drawn camera (camera.get, the overlay) is moved by the shift put on the view,
// along its own axes, not by the one asked for.
void the_drawn_camera_takes_the_shift() {
    dingosdk::set_view_shift({0.5f, 0.3f, -0.2f});
    const auto shift = dingosdk::view_shift();
    check(shift[0] == 0.5f && shift[1] == 0.3f && shift[2] == -0.2f, "The shift read is the one set");
    check(dingosdk::drawn_view_shift() == std::array<float, 3>{}, "Asked for, not yet put on: none drawn");
    dingosdk::set_drawn_view_change(1.0f, shift);
    // A camera turned a quarter round (right along -z, up along y, back along x) at (1, 2, 3).
    const std::array<float, 16> world = {0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 2, 3, 1};
    const auto drawn = dingosdk::shift_view_matrix(world);
    check(std::abs(drawn[12] - 0.8f) < 1e-6f && std::abs(drawn[13] - 2.3f) < 1e-6f && std::abs(drawn[14] - 2.5f) < 1e-6f,
          "Moved along its own right, up and back");
    dingosdk::set_view_shift({0, 0, 0});
    dingosdk::set_drawn_view_change(1.0f, {});
    check(dingosdk::shift_view_matrix(world) == world, "No shift: as it is");
}
// The fourth number of each row is nothing the game keeps and is often no number at all: the camera is still shifted, its
// own still told from the one written here, and given back as the shift ends.
void shifts_with_no_number_in_the_fourths() {
    shift::Shifted z;
    shift::Camera c = camera_at(2);
    for (std::size_t i = 3; i < c.size(); i += 4) c[i] = std::nanf("");
    const auto moved = shift::step(z, 0x1000, c, {0, 0.3f, 0});
    check(moved && std::abs((*moved)[16 + 13] - 2.3f) < 1e-5f, "Shifted with no number in the fourths");
    check(!shift::step(z, 0x1000, *moved, {0, 0.3f, 0}), "Its own found again, the fourths no number: left as it is");
    const auto back = shift::step(z, 0x1000, *moved, {0, 0, 0});
    check(back && std::abs((*back)[16 + 13] - 2.0f) < 1e-5f, "The game's own given back");
    shift::Camera broken = c;
    broken[16 + 13] = std::nanf("");
    check(!shift::step(z, 0x1000, broken, {0, 0.3f, 0}), "A number it keeps that is no number: left alone");
}
} // namespace

int main() {
    try {
        zooms_the_games_own_every_frame();
        never_zooms_its_own_zoom();
        gives_the_games_own_back();
        starts_again_on_another_view();
        projection_matches_clamped_zoom();
        shifts_the_games_own_every_frame();
        never_shifts_its_own_shift();
        the_drawn_camera_takes_the_shift();
        shifts_with_no_number_in_the_fourths();
        the_drawn_zoom_is_what_was_put_on();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "game view change tests passed\n";
    return 0;
}
