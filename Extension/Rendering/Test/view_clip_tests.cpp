#include "Extension/Rendering/view_clip.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace dingosdk::view_clip;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
bool near(float value, float want, float within = 1e-4f) { return std::abs(value - want) <= within; }

// A wall's opening in the plane z = 0, what is drawn on its far side (z > 0); the camera 2 m behind it, looking at it.
View facing_the_wall() {
    View v;
    v.right = {1, 0, 0}, v.up = {0, 1, 0}, v.back = {0, 0, -1}, v.eye = {0, 1, -2};
    v.tan_half = 0.6f, v.aspect = 16.0f / 9.0f;
    v.near_plane = 0.1f, v.far_plane = 1000.0f;
    return v;
}
const Plane wall{{0, 0, 0}, {0, 0, 1}};

// Behind the plane and looking at it: cut along it, nudged out, the near plane left alone.
void cuts_along_the_plane() {
    const auto c = choose(facing_the_wall(), wall, false, false, {});
    check(c.oblique, "Behind the plane, looking at it: cut along it");
    check(!c.nearer, "Cut along it: the near plane is the game's own");
    check(near(c.plane[0], 0) && near(c.plane[1], 0) && near(c.plane[2], -1), "The plane's normal in the camera's measure");
    check(near(c.plane[3], -(2.0f + nudge)), "The plane nudged out along its normal");
    // A point 1 m past the wall, straight ahead, is kept; one just short of the nudged plane is not.
    const auto kept = [&](float z) { return c.plane[2] * -(z + 2.0f) + c.plane[3] >= 0; }; // (camera z is -back: ahead is -z)
    check(kept(1.0f), "What is past the plane is kept");
    check(!kept(nudge * 0.5f), "What lies on the plane is cut");
}
// A view whose depth a plugin reads: its near plane brought out instead, as far as the plane lets it.
void depth_read_brings_the_near_plane_out() {
    const auto c = choose(facing_the_wall(), wall, true, false, {});
    check(!c.oblique, "Depth read: not cut obliquely");
    check(c.nearer && near(c.near_plane, 2.0f), "Depth read: the near plane at the plane, straight ahead");
}
// In front of the plane: nothing to keep out.
void in_front_of_the_plane_nothing() {
    auto v = facing_the_wall();
    v.eye = {0, 1, 3};
    const auto c = choose(v, wall, false, false, {});
    check(!c.oblique && !c.nearer, "In front of the plane: the view as it is");
}
// Looking along the wall: the plane does not face the way the view looks, and is not taken for its near plane.
void looking_along_the_plane_brings_the_near_plane_out() {
    auto v = facing_the_wall();
    v.right = {0, 0, -1}, v.back = {-1, 0, 0};
    const auto c = choose(v, wall, false, false, {});
    check(!c.oblique, "Along the plane: not cut obliquely");
    check(c.nearer && near(c.near_plane, 2.0f / (0.6f * 16.0f / 9.0f)), "Along the plane: the near plane where its edge meets it");
}
// Seen nearly edge on from far off through a narrow view: cut along it only while its far side stays inside the far plane.
void the_far_plane_bounds_the_cut() {
    auto v = facing_the_wall();
    const float c = 0.05f, s = std::sqrt(1 - c * c);
    v.back = {-s, 0, -c}, v.right = {-c, 0, s}, v.up = {0, 1, 0};
    v.tan_half = 0.02f, v.aspect = 1.0f;
    v.eye = {0, 1, -10};
    check(choose(v, wall, false, false, {}).oblique, "Far plane far enough: cut along it");
    v.far_plane = 200.0f;
    const auto cut = choose(v, wall, false, false, {});
    check(!cut.oblique && cut.nearer, "Its far side past the far plane: the near plane brought out instead");
    v.far_plane = std::numeric_limits<float>::infinity();
    check(!choose(v, wall, false, false, {}).oblique, "A far plane that is no number: not cut obliquely");
}
// Strict, with an opening: out to the opening's farthest point along the view.
void strict_reaches_the_openings_far_point() {
    auto v = facing_the_wall();
    Opening o{true, {0, 1, 0}, {0.5f, 0, 0}, {0, 0, 0.3f}};
    const auto c = choose(v, wall, true, true, o);
    check(c.nearer && near(c.near_plane, 2.3f), "Strict: as far as the opening's farthest point along the view");
}
// No number anywhere: nothing is cut, nothing brought out.
void no_number_no_cut() {
    auto v = facing_the_wall();
    v.eye = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    const auto c = choose(v, wall, false, false, {});
    check(!c.oblique && !c.nearer, "A camera that is no number: the view as it is");
}
}

int main() {
    try {
        cuts_along_the_plane();
        depth_read_brings_the_near_plane_out();
        in_front_of_the_plane_nothing();
        looking_along_the_plane_brings_the_near_plane_out();
        the_far_plane_bounds_the_cut();
        strict_reaches_the_openings_far_point();
        no_number_no_cut();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "view clip tests passed\n";
    return 0;
}
