#pragma once
#include <array>
#include <cmath>

// Telling a place in the world from an offset, for a value the game keeps whose kind is known only by what it reads as.
// An offset (a place in some other frame, or one left at zero) reads near the world's middle. A skater near the middle is
// near it too, so nearness to the skater alone took it for a place, and a warp moved it: the skater was then drawn, and
// followed by the camera, as far from its body as the way out is from the middle.
namespace dingosdk::kept_place {
using Vec = std::array<float, 3>;

inline float length(const Vec& v) noexcept { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
inline bool finite(const Vec& v) noexcept { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

// Whether `v` reads as a place within `most` of `by`: nearer to it than to the world's middle.
inline bool near_to(const Vec& v, const Vec& by, float most) noexcept {
    if (!finite(v) || !finite(by)) return false;
    const float off = length({v[0] - by[0], v[1] - by[1], v[2] - by[2]});
    return off < most && off < length(v);
}

// A place kept in two parts, the whole metres apart (an axis near the middle keeps none): those whole metres once the
// place has gone from `from` to `to`, the rest of it left as it is.
inline Vec whole_moved(const Vec& whole, const Vec& from, const Vec& to) noexcept {
    return {whole[0] + to[0] - from[0], whole[1] + to[1] - from[1], whole[2] + to[2] - from[2]};
}
} // namespace dingosdk::kept_place
