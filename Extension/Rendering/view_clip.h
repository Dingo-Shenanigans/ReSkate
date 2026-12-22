#pragma once
#include <algorithm>
#include <array>
#include <cmath>

// How a plugin's world view (world_views.h) is kept to what is in front of its clip plane. Pure: tested in
// Test/view_clip_tests.cpp.
//
// Cut along the plane itself where it can be, with the game's oblique clipping (the projection's near plane made that
// plane, Engine/Game/Build/20260929/world_views.h): nothing behind it is drawn and nothing in front of it is lost, and the
// rest of the view (its shadows, lights and hair) is worked out with the game's own near plane. A near plane pushed out
// metres instead cut the ground and the skater near an opening. Where it cannot be, the near plane is brought out as far
// as the plane lets it everywhere in the view, which leaves some of what is behind the plane drawn where it is seen
// slantwise (with `strict` and an opening, out to the opening's farthest point instead).
namespace dingosdk::view_clip {
using Vec = std::array<float, 3>;
inline float dot(const Vec& a, const Vec& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// The view: its camera's rows (right, up, back: of length one, square to each other) and place; the tangent of half its
// vertical field of view and its shape (width over height); the game's own near and far planes (m).
struct View {
    Vec right{}, up{}, back{}, eye{};
    float tan_half{}, aspect{};
    float near_plane{}, far_plane{};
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
    bool oblique{};               // cut along `plane`, the near plane left at the game's own
    std::array<float, 4> plane{}; // (in the camera's measure: nx, ny, nz, d; dot(n, p) + d >= 0 kept)
    bool nearer{};                // the near plane brought out to `near_plane`
    float near_plane{};
};
// The plane is moved this far out along its normal first: what lies on it (the surface an opening is in, a decal on it, a
// surface that is not quite flat) is cut away whole rather than in specks.
inline constexpr float nudge = 0.015f;
// (A near plane brought out is at most this far: turned almost away from the plane, it would go past all the view draws.)
inline constexpr float farthest_near = 1000.0f;

// `depth_read`: a plugin reads the view's depth, which it reads as made with a plain near plane: not cut obliquely.
inline Cut choose(const View& v, const Plane& p, bool depth_read, bool strict, const Opening& o) noexcept {
    Cut c;
    const Vec& n = p.normal;
    // How far the camera is behind the plane, and how fast the distance in front of it grows along the view at most
    // (along its forward, out to its farthest corner): what is in front of the plane is from behind / reach on.
    const float behind = -dot(n, {v.eye[0] - p.point[0], v.eye[1] - p.point[1], v.eye[2] - p.point[2]});
    const float nz = dot(n, v.back);
    const float reach = -nz + v.tan_half * v.aspect * std::abs(dot(n, v.right)) + v.tan_half * std::abs(dot(n, v.up));
    if (!std::isfinite(behind) || !std::isfinite(reach) || !(behind > 0.0f) || !(reach > 1e-4f)) return c;
    // Oblique, where the game's clipping can take the plane:
    // - the camera behind it by more than the nudge and a little;
    // - the plane facing the way the view looks (nz < 0): the projection's near plane becomes this plane, and a near
    //   plane faces away from the camera; one turned the other way would leave the view's depth backwards;
    // - the plane's far side inside the view's far plane: the game scales the plane by one over its distance to the far
    //   plane's farthest corner, reach - (behind + nudge) / far, which goes to nothing, then below it, where the plane
    //   is seen edge on from far off; the picture would then be nothing or backwards.
    const float far_margin = v.far_plane > 0.0f && std::isfinite(v.far_plane) ? reach - (behind + nudge) / v.far_plane : -1.0f;
    if (!depth_read && behind > nudge + 0.015f && nz < -0.02f && far_margin > 0.05f) {
        const Vec moved{p.point[0] + n[0] * nudge, p.point[1] + n[1] * nudge, p.point[2] + n[2] * nudge};
        c.plane = {dot(n, v.right), dot(n, v.up), nz, dot(n, {v.eye[0] - moved[0], v.eye[1] - moved[1], v.eye[2] - moved[2]})};
        c.oblique = std::isfinite(c.plane[0]) && std::isfinite(c.plane[1]) && std::isfinite(c.plane[2]) && std::isfinite(c.plane[3]);
        if (c.oblique) return c;
        c.plane = {};
    }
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
