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

// A skater this near the world's middle has parts of its own that are nearer to the middle than to it (a body is within two
// metres of its root). Only what is left at zero is told from a place there.
inline constexpr float in_the_middle = 3.5f;

// Whether `v` reads as a place within `most` of `by`: nearer to it than to the world's middle.
inline bool near_to(const Vec& v, const Vec& by, float most) noexcept {
    if (!finite(v) || !finite(by)) return false;
    const float off = length({v[0] - by[0], v[1] - by[1], v[2] - by[2]});
    const float out = length(v);
    return off < most && (off < out || (length(by) < in_the_middle && out > 0.01f));
}

// How far `whole` is from the whole metres kept apart of a place `of` (the most of any axis), or -1 where it does not read as
// them. An axis farther than `above` from the middle keeps its whole metres, a nearer one none, so `whole` is not a place
// near `of`: (21, 0, 0) is what is kept of (21.4, 1.2, 15.3). None kept on any axis: not told. (At `above` an axis may have
// just gone over it, or not yet.)
inline float whole_off(const Vec& whole, const Vec& of, float above) noexcept {
    constexpr float most = 3.0f; // (a step or two behind)
    if (!finite(whole) || !finite(of)) return -1.0f;
    float off = 0.0f;
    bool any = false;
    for (int a = 0; a < 3; ++a) {
        const float apart = std::abs(whole[a] - std::floor(of[a]));
        if (whole[a] == 0.0f && std::abs(of[a]) <= above + most) continue;
        if (std::abs(of[a]) <= above - most || apart > most) return -1.0f;
        off = off < apart ? apart : off;
        any = true;
    }
    return any ? off : -1.0f;
}

// A place kept in two parts, the whole metres apart (an axis near the middle keeps none): those whole metres once the
// place has gone from `from` to `to`, the rest of it left as it is.
inline Vec whole_moved(const Vec& whole, const Vec& from, const Vec& to) noexcept {
    return {whole[0] + to[0] - from[0], whole[1] + to[1] - from[1], whole[2] + to[2] - from[2]};
}
} // namespace dingosdk::kept_place
