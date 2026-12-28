#pragma once
#include <algorithm>
#include <array>
#include <cmath>

// How a plugin's world view (world_views.h) is kept to what is in front of its clip plane: its near plane is brought out
// as far as the plane lets it everywhere in the view, so nothing in front of the plane is lost, and the rest of the view
// (its shadows, lights and hair) is worked out with that near plane as the game works out its own. Some of what is
// behind the plane may still be drawn where it is seen slantwise; with `strict` and an opening, the near plane goes out
// to the opening's farthest point along the view instead, and what is in front of the plane nearer than that is lost.
// Pure: tested in Test/view_clip_tests.cpp.
namespace dingosdk::view_clip {
using Vec = std::array<float, 3>;
inline float dot(const Vec& a, const Vec& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// The view: its camera's rows (right, up, back: of length one, square to each other) and place; the tangent of half its
// vertical field of view and its shape (width over height); the game's own near plane (m).
struct View {
    Vec right{}, up{}, back{}, eye{};
    float tan_half{}, aspect{};
    float near_plane{};
};
// The plane: a point on it and its normal (of length one), which points at what is drawn.
struct Plane {
    Vec point{}, normal{};
};
// (strict) The opening the view looks through: its middle and its half width and half height as vectors.
struct Opening {
    bool known{};
    Vec middle{}, right{}, up{};
};
struct Cut {
    bool nearer{}; // the near plane brought out to `near_plane`
    float near_plane{};
};
// (A near plane brought out is at most this far: turned almost away from the plane, it would go past all the view draws.)
inline constexpr float farthest_near = 1000.0f;

inline Cut choose(const View& v, const Plane& p, bool strict, const Opening& o) noexcept {
    Cut c;
    const Vec& n = p.normal;
    // How far the camera is behind the plane, and how fast the distance in front of it grows along the view at most
    // (along its forward, out to its farthest corner): what is in front of the plane is from behind / reach on.
    const float behind = -dot(n, {v.eye[0] - p.point[0], v.eye[1] - p.point[1], v.eye[2] - p.point[2]});
    const float wide = v.tan_half * v.aspect, high = v.tan_half;
    const float reach = -dot(n, v.back) + wide * std::abs(dot(n, v.right)) + high * std::abs(dot(n, v.up));
    if (!std::isfinite(behind) || !std::isfinite(reach) || !(behind > 0.0f) || !(reach > 1e-4f)) return c;
    c.near_plane = std::clamp(behind / reach, v.near_plane, std::max(v.near_plane, farthest_near));
    // (Strict: as far as the opening's farthest point along the view. Seen slantwise, the back of the wall behind the far
    // side lies past the nearest one over most of the opening.)
    if (strict && o.known) {
        const Vec ahead{-v.back[0], -v.back[1], -v.back[2]};
        const float farthest = dot(ahead, {o.middle[0] - v.eye[0], o.middle[1] - v.eye[1], o.middle[2] - v.eye[2]}) + std::abs(dot(ahead, o.right)) +
                               std::abs(dot(ahead, o.up));
        if (std::isfinite(farthest) && farthest > c.near_plane) c.near_plane = std::min(farthest, farthest_near);
    }
    c.nearer = c.near_plane > v.near_plane;
    return c;
}
}
