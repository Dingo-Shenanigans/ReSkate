#include "view_offset.h"
#include <algorithm>
#include <cmath>
#include <numbers>

// The camera and field of view arithmetic of view_offset.h, apart from the game's hooks so the tests can build it.
namespace dingosdk::view_offset {
namespace {
using Matrix = std::array<float, 16>;
using Vec = std::array<float, 3>;

Vec row(const Matrix& m, std::size_t r) { return {m[r * 4], m[r * 4 + 1], m[r * 4 + 2]}; }
Vec add(const Vec& a, const Vec& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec scale(const Vec& a, float k) { return {a[0] * k, a[1] * k, a[2] * k}; }
float dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec cross(const Vec& a, const Vec& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
Vec normal(const Vec& a) {
    const float length = std::sqrt(dot(a, a));
    return length > 1e-12f ? scale(a, 1.0f / length) : a;
}
// `a` turned towards `b` by `degrees`, and `b` with it.
void turn(Vec& a, Vec& b, float degrees) {
    if (degrees == 0) return;
    const float radians = degrees * std::numbers::pi_v<float> / 180.0f;
    const float c = std::cos(radians), s = std::sin(radians);
    const Vec turned_a = add(scale(a, c), scale(b, s)), turned_b = add(scale(b, c), scale(a, -s));
    a = turned_a;
    b = turned_b;
}
} // namespace

Matrix moved(const Matrix& camera, const Offset& offset) noexcept {
    // A NaN or infinity anywhere in the offset (turn, move, field of view or zoom) gives the camera back as it was: it would
    // otherwise spread through the whole transform, and the game would draw nothing.
    for (const auto v : offset.turn)
        if (!std::isfinite(v)) return camera;
    for (const auto v : offset.move)
        if (!std::isfinite(v)) return camera;
    if (!std::isfinite(offset.fov) || !std::isfinite(offset.zoom)) return camera;
    Vec right = row(camera, 0), up = row(camera, 1), back = row(camera, 2);
    const auto position = add(add(add(row(camera, 3), scale(right, offset.move[0])), scale(up, offset.move[1])), scale(back, -offset.move[2]));
    // Roll about the back axis (clockwise: the right side down), then pitch about the rolled right (up: up turns towards
    // back), then yaw about the pitched up (right: back turns away from right). Right-handed: right x up = back.
    turn(right, up, -offset.turn[2]);
    turn(up, back, offset.turn[1]);
    turn(back, right, -offset.turn[0]);
    // Kept exactly orthonormal.
    back = normal(back);
    right = normal(add(right, scale(back, -dot(right, back))));
    up = cross(back, right);
    Matrix result = camera;
    for (std::size_t i = 0; i < 3; ++i) {
        result[i] = right[i];
        result[4 + i] = up[i];
        result[8 + i] = back[i];
        result[12 + i] = position[i];
    }
    return result;
}

float field_of_view(float fov, const Offset& offset) noexcept {
    float result = offset.fov > 0 && std::isfinite(offset.fov) ? offset.fov * std::numbers::pi_v<float> / 180.0f : fov;
    if (std::isfinite(offset.zoom) && offset.zoom > 0) result *= offset.zoom;
    return std::isfinite(result) ? std::clamp(result, 0.02f, 3.0f) : fov;
}
} // namespace dingosdk::view_offset
