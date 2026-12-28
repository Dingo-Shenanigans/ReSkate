#include "Extension/Skater/loose_board.h"
#include <cstdio>

// The skater's board on its own under the trainer's gravity (loose_board.h), stepped as the engine does: the game's gravity
// on it every step, and what the rule adds after.
namespace {
using namespace dingosdk;
using loose_board::Vec;
int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) std::printf("FAILED: %s\n", what), ++failures;
}
constexpr float g = flight_record::game_gravity;

void dropped() {
    for (const float seconds : {1.0f / 30, 1.0f / 60}) {
        for (const float factor : {0.02f, 0.165f, 0.8f, 2.0f, 20.0f}) {
            loose_board::Fall fall;
            for (int i = 0; i < 10; ++i) expect(loose_board::gravity(fall, {}, seconds, factor) == 0, "in the hand: left alone");
            float up = 0, high = 1;
            const auto step = [&] {
                up += g * seconds, high += up * seconds;
                const bool down = high < 0;
                if (down) high = 0, up = up < -1 ? -0.4f * up : 0;
                const float added = loose_board::gravity(fall, {0, up, 0}, seconds, factor);
                expect(!down || added == 0, "nothing in the step it lands");
                up += added;
                return down;
            };
            for (int i = 1; !step(); ++i)
                expect(std::abs(up - g * factor * seconds * static_cast<float>(i)) < 0.001f * (1 + std::abs(up)), "dropped: as fast as the trainer's gravity makes it");
            if (factor > 2) continue; // (a step of twenty times the gravity is longer than the bounces)
            for (int i = 0; i < 20000 && (up != 0 || high > 0); ++i) step();
            expect(up == 0 && high == 0, "it bounces and comes to rest");
            for (int i = 0; i < 60; ++i) step();
            expect(up == 0 && high == 0, "lying: left alone");
        }
    }
}
// Thrown spinning: a deck and two trucks of light and heavy bodies going round the middle of their mass. Falls the same.
void spinning() {
    constexpr std::array<float, 9> inverse_masses{1e4f, 1e4f, 1e4f, 1e4f, 1e4f, 1e4f, 0.36f, 0.36f, 0.167f};
    constexpr std::array<int, 9> piece{0, 0, 1, 1, 2, 2, 0, 1, 2};
    constexpr float truck = 1 / 0.36f, deck = 1 / 0.167f, above = 0.09f; // (the deck this far over the trucks, m)
    constexpr std::array<Vec, 3> places{{{0.2f, -above * deck / (deck + 2 * truck), 0}, {-0.2f, -above * deck / (deck + 2 * truck), 0},
                                         {0, above * 2 * truck / (deck + 2 * truck), 0}}};
    for (const float seconds : {1.0f / 30, 1.0f / 60}) {
        for (const float spin : {0.0f, 10.0f, 40.0f}) {
            loose_board::Fall fall;
            constexpr float factor = 0.165f;
            float up = 3, t = 0;
            for (; t < 2; t += seconds) {
                up += g * seconds;
                std::array<Vec, 9> speeds{};
                for (std::size_t i = 0; i < speeds.size(); ++i) {
                    const auto& at = places[static_cast<std::size_t>(piece[i])];
                    const float x = at[0] * std::cos(spin * t) - at[1] * std::sin(spin * t), y = at[0] * std::sin(spin * t) + at[1] * std::cos(spin * t);
                    speeds[i] = {4 - spin * y, up + spin * x, 0};
                }
                up += loose_board::gravity(fall, loose_board::middle(speeds, inverse_masses), seconds, factor);
            }
            expect(std::abs(up - (3 + g * factor * t)) < 0.4f, "spinning: as fast"); // (the first step is the game's)
        }
    }
    const auto none = loose_board::middle(std::array<Vec, 9>{}, std::array<float, 9>{});
    loose_board::Fall fall{{}, true};
    expect(loose_board::gravity(fall, none, 1.0f / 30, 0.165f) == 0 && !fall.seen, "no masses: nothing, and not kept as seen");
}
// Steps not looked at while it falls: made up for with the next. Lying meanwhile, it is owed nothing.
void missed() {
    constexpr float seconds = 1.0f / 30, factor = 0.165f;
    loose_board::Fall fall;
    float up = 0;
    (void)loose_board::gravity(fall, {}, seconds, factor);
    for (int i = 1; i <= 30; ++i) {
        up += g * seconds;
        if (i % 7 == 0 || i % 11 == 0) { ++fall.missed; continue; }
        up += loose_board::gravity(fall, {0, up, 0}, seconds, factor);
    }
    expect(std::abs(up - g * factor) < 0.001f, "steps missed: made up for");
    fall = {{}, true, 1};
    expect(loose_board::gravity(fall, {}, seconds, factor) == 0 && fall.missed == 0, "lying: nothing");
}
void not_falling() {
    const auto over = [](auto&& speed) { // (what a second of it adds)
        float all = 0;
        for (const float seconds : {1.0f / 30, 1.0f / 60}) {
            loose_board::Fall fall;
            for (float t = 0; t < 1; t += seconds) all += std::abs(loose_board::gravity(fall, speed(t), seconds, 0.165f));
        }
        return all;
    };
    expect(over([](float) { return Vec{5, 0, 0}; }) == 0, "rolling on the flat");
    expect(over([](float t) { return Vec{-g * 0.43f * t, g * 0.25f * t, 0}; }) == 0, "rolling down a hill of thirty degrees");
    expect(over([](float) { return Vec{0, NAN, 0}; }) == 0, "no number: nothing");
}
}

int main() {
    dropped();
    spinning();
    missed();
    not_falling();
    if (!failures) std::puts("loose board tests passed");
    return failures != 0;
}
