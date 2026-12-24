#include "Extension/Skater/pop_flight.h"
#include <cmath>
#include <cstdio>

// How long a Dark Pop has left in the air (pop_flight.h), against the flight itself: its first ticks at the engine's gravity,
// the rest at the curve's.
namespace {
namespace pop = dingosdk::pop_flight;
int failures = 0;
void expect(bool ok, const char* what, float a = 0, float b = 0) {
    if (!ok) std::printf("FAILED: %s (%g, %g)\n", what, a, b), ++failures;
}
void back_down_when_it_says() {
    for (const float launch : {3.0f, 5.5f, 8.0f, 12.0f})
        for (const float factor : {0.165f, 0.5f, 1.0f, 1.5f, 2.0f, 5.0f})
            for (const float first : {0.0f, 1.0f / 60, 0.05f, 0.1f, 0.2f}) {
                constexpr double dt = 1e-4;
                const float fall = 9.8f * factor;
                double up = launch, high = 0, at = 0;
                for (; at < first; at += dt) high += up * dt - 0.5 * 9.81 * dt * dt, up -= 9.81 * dt;
                const float left = pop::air_left(launch, first, fall);
                double after = 0;
                while (high > 0 || after == 0) high += up * dt - 0.5 * fall * dt * dt, up -= fall * dt, after += dt;
                expect(std::abs(left - static_cast<float>(after)) < 0.005f, "back down when it says", left, static_cast<float>(after));
            }
}
void as_before_at_the_games_gravity() {
    for (const float launch : {3.0f, 8.0f, 12.0f})
        for (const float elapsed : {0.0f, 0.05f, 0.2f})
            expect(std::abs(pop::air_left(launch, elapsed, pop::engine_gravity) - (2 * launch / pop::engine_gravity - elapsed)) < 0.001f, "the whole flight less what has passed");
}
// The gravity changed on the way, up or down: from there on it falls at the new one.
void another_gravity_on_the_way() {
    for (const float launch : {3.0f, 8.0f, 12.0f})
        for (const float first : {0.165f, 1.0f, 2.0f})
            for (const float then : {0.5f, 1.0f, 1.5f, 5.0f})
                for (const float part : {0.2f, 0.5f, 0.9f}) {
                    constexpr double dt = 1e-4;
                    const float before = 9.8f * first, fall = 9.8f * then, until = part * pop::left({launch, 0}, before);
                    double up = launch, high = 0, at = 0;
                    for (; at < until; at += dt) high += up * dt - 0.5 * before * dt * dt, up -= before * dt;
                    const float left = pop::left(pop::after({launch, 0}, until, before), fall);
                    double after = 0;
                    while (high > 0) high += up * dt - 0.5 * fall * dt * dt, up -= fall * dt, after += dt;
                    expect(std::abs(left - static_cast<float>(after)) < 0.01f, "back down when it says, the gravity changed", left, static_cast<float>(after));
                }
}
// Asked late, the pop already back at its height or under it (a drop): down in the next moment, never a number that is none.
void late() {
    const float left = pop::air_left(3.0f, 2.0f, 9.8f);
    expect(std::isfinite(left) && left > -0.001f && left < 0.001f, "nothing left", left);
}
}
int main() {
    back_down_when_it_says();
    as_before_at_the_games_gravity();
    another_gravity_on_the_way();
    late();
    if (!failures) std::puts("pop flight tests passed");
    return failures != 0;
}
