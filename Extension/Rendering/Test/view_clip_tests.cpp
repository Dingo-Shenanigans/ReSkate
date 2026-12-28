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
bool near(float value, float want, float within = 1e-3f) { return std::abs(value - want) <= within; }

// A wall in the plane z = 0, what is drawn on its far side (z > 0); the camera 2 m behind it, looking at it.
View facing_the_wall() {
    View v;
    v.right = {1, 0, 0}, v.up = {0, 1, 0}, v.back = {0, 0, -1}, v.eye = {0, 1, -2};
    v.tan_half = 0.6f, v.aspect = 16.0f / 9.0f;
    v.near_plane = 0.1f;
    return v;
}
const Plane wall{{0, 0, 0}, {0, 0, 1}};
// The same camera 2 m to the side as well, looking at the wall's opening slantwise (45 degrees), and the opening: 1 m
// by 0.6 m, in the wall.
const float half_root = std::sqrt(0.5f);
View slantwise() {
    auto v = facing_the_wall();
    v.eye = {-2, 1, -2};
    v.back = {-half_root, 0, -half_root}, v.right = {half_root, 0, -half_root};
    return v;
}
const Opening opening{true, {0, 1, 0}, {0.5f, 0, 0}, {0, 0.3f, 0}};
const float wide = 0.6f * 16.0f / 9.0f;
const float least = 2.0f / (half_root * (1.0f + wide)); // (behind / reach, slantwise)
const float farthest = 4.0f * half_root + 0.5f * half_root;

// Behind the plane and looking at it: the near plane at the plane.
void the_near_plane_comes_out_to_the_plane() {
    const auto c = choose(facing_the_wall(), wall, false, {});
    check(c.nearer && near(c.near_plane, 2.0f), "Looking straight at the plane: the near plane at it");
}
// In front of the plane: nothing to keep out.
void in_front_of_the_plane_nothing() {
    auto v = facing_the_wall();
    v.eye = {0, 1, 3};
    const auto c = choose(v, wall, false, {});
    check(!c.nearer, "In front of the plane: the view as it is");
}
// Looking along the wall: only as far as the view's edge meets it.
void looking_along_the_plane() {
    auto v = facing_the_wall();
    v.right = {0, 0, -1}, v.back = {-1, 0, 0};
    const auto c = choose(v, wall, false, {});
    check(c.nearer && near(c.near_plane, 2.0f / wide), "Along the plane: the near plane where its edge meets it");
}
// Slantwise: where the view's nearest edge meets the plane; strict, out to the opening's farthest point along the view.
void strict_reaches_the_openings_far_point() {
    const auto plain = choose(slantwise(), wall, false, opening);
    check(plain.nearer && near(plain.near_plane, least), "Slantwise: where the view's nearest edge meets the plane");
    const auto c = choose(slantwise(), wall, true, opening);
    check(c.nearer && near(c.near_plane, farthest), "Strict: as far as the opening's farthest point along the view");
    check(near(choose(slantwise(), wall, true, {}).near_plane, least), "Strict with no opening known: as without");
}
// A camera that is no number: the near plane is not brought out.
void no_number_no_cut() {
    auto v = facing_the_wall();
    v.eye = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    check(!choose(v, wall, true, opening).nearer, "A camera that is no number: the view as it is");
}
}

int main() {
    try {
        the_near_plane_comes_out_to_the_plane();
        in_front_of_the_plane_nothing();
        looking_along_the_plane();
        strict_reaches_the_openings_far_point();
        no_number_no_cut();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "view clip tests passed\n";
    return 0;
}
