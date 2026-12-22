#pragma once

#include <array>
#include <cmath>

// The skater's board through the doorways on its own (doorways::step_loose): the rules of the physics step round it
// (client_noclip's loose_board_step), pure, so the tests use them as the game does (Test/loose_crossing_tests.cpp).
namespace dingosdk::doorways::loose {
using Point = std::array<float, 3>;
inline float apart(const Point& a, const Point& b) noexcept {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}
// By the skater: within 1.2 m of their pelvis and less than 0.75 m below it (in their hands, under them, or by them where
// they lie). It is not taken through then: the skater's own crossing may take it along.
inline bool by_skater(const Point& board, const Point& hips) noexcept {
    return apart(board, hips) < 1.2f && hips[1] - board[1] < 0.75f;
}
// Just after a body went through, the game may put it back where it came from for a step. It is put out again only where
// it jumped since the last look (`last` to `now`), farther than 0.5 m and what `speed` covers in `seconds`, toward where
// it went in (nearer `before`, its place before the crossing, than `after`, the one it was put at), the two well apart.
// One that only moves on, however fast, is left: taken for put back once nearer its old place, a board flying round from
// one doorway back into the other was carried through again from in front of the way in, behind the way out.
inline bool put_back(const Point& last, const Point& now, const Point& before, const Point& after, float speed, float seconds) noexcept {
    return apart(after, before) > 0.5f && apart(now, last) > 0.5f + speed * seconds && apart(now, before) < apart(now, after);
}
}
