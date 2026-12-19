#include "Extension/Skater/kept_place.h"
#include "Extension/Skater/warp_speed.h"

#include <cstdio>
#include <limits>

// Telling a place in the world from an offset, for what the game keeps of a skater that is moved (kept_place.h).
namespace {
using namespace dingosdk::kept_place;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
bool close(const Vec& a, const Vec& b) { return length({a[0] - b[0], a[1] - b[1], a[2] - b[2]}) < 1e-4f; }
} // namespace

int main() {
    // A skater 11 m from the world's middle: near enough to it that an offset is within every reach.
    const Vec near_middle{-9.6f, 0.9f, 5.4f};
    for (const float most : {30.0f, 60.0f}) {
        expect(!near_to({0, 0, 0}, near_middle, most), "a place left at zero is none");
        expect(!near_to({0.3f, 1.1f, -0.2f}, near_middle, most), "an offset of a metre is no place");
        expect(near_to({-9.1f, 0.1f, 5.9f}, near_middle, most), "the skater's own place is one near the middle too");
    }
    // Far from it, as before: the skater's own are taken, offsets and what is elsewhere are not.
    const Vec far_off{310.0f, 12.0f, -540.0f};
    expect(near_to({311.0f, 12.9f, -541.0f}, far_off, 3.0f), "the skater's own place far from the middle");
    expect(near_to({290.0f, 12.0f, -550.0f}, far_off, 30.0f), "a place 22 m behind it");
    expect(!near_to({290.0f, 12.0f, -550.0f}, far_off, 3.0f), "not one out of reach");
    expect(!near_to({0, 0, 0}, far_off, 60.0f), "nor one left at zero");
    // In the middle itself.
    expect(!near_to({0, 0, 0}, {0.5f, 0, 0}, 3.0f), "one left at zero, the skater half a metre from the middle");
    expect(near_to({0.5f, 0, 0}, {0.5f, 0, 0}, 3.0f), "the skater's own there");
    expect(!near_to({std::numeric_limits<float>::quiet_NaN(), 0, 0}, far_off, 60.0f), "not a number");
    expect(!near_to(far_off, {0, std::numeric_limits<float>::infinity(), 0}, 60.0f), "the skater's place not known");

    // Kept in two parts: the whole metres and the rest come to the new place, whichever axes were kept.
    const Vec to{114.9f, 6.0f, -25.6f};
    for (const Vec& from : {near_middle, far_off, Vec{4.0f, 1.0f, 88.5f}}) {
        Vec whole{};
        for (int a = 0; a < 3; ++a) whole[a] = std::abs(from[a]) > 20.0f ? std::floor(from[a]) : 0.0f;
        const Vec moved = whole_moved(whole, from, to);
        expect(close({moved[0] + from[0] - whole[0], moved[1] + from[1] - whole[1], moved[2] + from[2] - whole[2]}, to), "the two parts make the new place");
    }

    // The board's speed a step after a warp (warp_speed.h).
    using dingosdk::warp_speed::held;
    const auto level = [](const Vec& before, const Vec& now, float drop) { return now[2] * held(before, now, drop); };
    expect(level({0, -1.67f, 7.21f}, {-0.18f, -1.79f, 9.41f}, 0.06f) < 7.6f, "2.2 m/s more on landing is held");
    expect(level({0, -1.67f, 9.35f}, {-0.27f, -1.61f, 12.35f}, 0.06f) < 9.8f, "3 m/s more on landing is held");
    expect(held({0, -0.3f, 7.2f}, {0, 0, 7.4f}, 0) == 1.0f, "a push's is not");
    expect(held({0, 0, 7.2f}, {0, 4.0f, 7.2f}, 0) == 1.0f, "nor a pop");
    expect(held({0, -8.0f, 3.0f}, {0, -2.0f, 8.0f}, 0.2f) == 1.0f, "nor a fall landed on a slope");
    expect(held({0, 0, 9.0f}, {0, 0, 4.0f}, 0) == 1.0f, "nor a speed lost");
    expect(held({0, 0, 0}, {0, 0, 0.5f}, 0) == 1.0f, "nor a start from a standstill");

    if (!failures) std::printf("kept place tests passed\n");
    return failures ? 1 : 0;
}
