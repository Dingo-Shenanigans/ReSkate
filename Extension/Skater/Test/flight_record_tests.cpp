#include "Extension/Skater/air_timing.h"
#include "Extension/Skater/flight_record.h"

#include <Windows.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// Which flight record the trainer's gravity is written to (flight_record.h), on made-up memory laid out as the game's, and
// how fast the animations run in such a flight (air_timing.h).
namespace {
namespace fr = dingosdk::flight_record;
namespace fields = fr::fields;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
template<class T> void put(std::uintptr_t at, const T& value) { std::memcpy(reinterpret_cast<void*>(at), &value, sizeof(value)); }

// A trajectory in pages of its own, so that it can be given back as the game's are.
struct Trajectory {
    void* pages{VirtualAlloc(nullptr, fields::trajectory_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)};
    std::uintptr_t at{reinterpret_cast<std::uintptr_t>(pages)};
    Trajectory(std::uintptr_t context, float down) {
        put(at + fields::trajectory_context, context);
        gravity({0, down, 0});
    }
    ~Trajectory() { free(); }
    Trajectory(const Trajectory&) = delete;
    Trajectory& operator=(const Trajectory&) = delete;
    void gravity(const std::array<float, 3>& value) { put(at + fields::trajectory_gravity, value); }
    void free() {
        if (pages) VirtualFree(pages, 0, MEM_RELEASE);
        pages = nullptr;
    }
};
struct Skater {
    std::vector<std::uint64_t> core_words = std::vector<std::uint64_t>(0x100), known_words = std::vector<std::uint64_t>(0x100), context_words = std::vector<std::uint64_t>(1);
    std::uintptr_t core{reinterpret_cast<std::uintptr_t>(core_words.data())}, known{reinterpret_cast<std::uintptr_t>(known_words.data())},
        context{reinterpret_cast<std::uintptr_t>(context_words.data())};
    Skater() { put(core + fields::core_known_air, known); }
    void follows(std::uintptr_t trajectory) { put(known + fields::state_trajectory, trajectory); }
    fr::Record record() const { return fr::of(core, context); }
};
}

// How long a skater going up at `up`, `high` above where it lands, is in the air at `factor` x the game's gravity.
float airborne(float up, float high, float factor) {
    const float down = -fr::game_gravity * factor;
    return (up + std::sqrt(up * up + 2 * down * high)) / down;
}
bool close_to(float a, float b) { return std::abs(a - b) < 0.001f; }

void air_timing_tests() {
    namespace air = dingosdk::air_timing;
    constexpr float seconds = 1.0f / 30;
    // A step of the game's: `up` the speed when it wrote the countdown, a step before the one it is read in.
    const auto step = [](air::Plan& plan, float countdown, float up, float factor, float landing) {
        air::step(plan, seconds, countdown, up + fr::game_gravity * factor * seconds, factor, landing);
    };
    // A flight launched with the gravity on: timed as the same jump is at the game's own.
    for (const float factor : {0.5f, 2.0f}) {
        air::Plan plan;
        step(plan, 0, 0, factor, factor);
        expect(plan.rate == 1, "on the ground: the game's own rate");
        const float launched = airborne(4, 0, factor);
        step(plan, launched, 4, factor, factor);
        expect(close_to(plan.rate, factor), "a jump on the flat takes 1/g as long");
        step(plan, launched - seconds, 4, factor, factor);
        expect(close_to(plan.rate, factor), "one rate for the whole flight");
        step(plan, 0, 4, factor, factor);
        expect(plan.rate == 1, "landed: the game's own again");
        // Landings planned with a gravity of their own: the countdown is that one's, the drop the same.
        step(plan, airborne(4, 1, 1.5f), 4, factor, 1.5f);
        expect(close_to(plan.rate, airborne(4, 1, 1) / airborne(4, 1, factor)), "planned with another gravity than the fall's");
        // Planned again further on, lower down: from there.
        step(plan, airborne(2, 6, factor), 2, factor, factor);
        expect(close_to(plan.rate, airborne(2, 6, 1) / airborne(2, 6, factor)), "a new plan in the air: a rate for it");
    }
    // A jump step by step, in the game's order: the countdown a step older than the speed, the first one a step in.
    for (const float factor : {0.5f, 2.0f, 3.0f}) {
        for (const float length : {1.0f / 30, 1.0f / 60}) {
            const float g = fr::game_gravity * factor, whole = airborne(3, 0, factor);
            air::Plan plan;
            air::step(plan, length, 0, 0, factor, factor);
            float countdown = 0;
            for (int i = 1; static_cast<float>(i) * length < whole; ++i) {
                const float t = static_cast<float>(i) * length;
                air::step(plan, length, countdown, 3 + g * t, factor, factor);
                countdown = whole - t;
                if (i < 2) continue;
                const float up = 3 + g * length, high = 3 * length + 0.5f * g * length * length;
                expect(close_to(plan.rate, airborne(up, high, 1) / airborne(up, high, factor)), "timed from where the countdown was written");
            }
        }
    }
    // Another gravity in mid-air, or the first: the game's own rate until the next plan is made with it.
    for (const float before : {0.0f, 0.5f}) {
        air::Plan plan;
        if (before != 0) {
            step(plan, 0, 0, before, before);
            step(plan, airborne(4, 0, before), 4, before, before);
        }
        step(plan, 0.5f, 4, 2, 2);
        expect(plan.rate == 1, "gravity changed in the air: the game's own rate");
        step(plan, 0.5f - seconds, 4, 2, 2);
        expect(plan.rate == 1, "and for as long as that plan goes on");
        step(plan, airborne(3, 5, 2), 3, 2, 2);
        expect(close_to(plan.rate, airborne(3, 5, 1) / airborne(3, 5, 2)), "the next plan: a rate for it");
    }
    // The next plan sooner than the one under way would have it (more gravity now): seen too.
    {
        air::Plan plan;
        const float planned = airborne(4, 5, 1.5f), again = airborne(1, 5, 3);
        step(plan, 0, 0, 1.5f, 1.5f);
        step(plan, planned, 4, 1.5f, 1.5f);
        step(plan, planned - seconds, 1, 3, 3);
        expect(plan.rate == 1 && again < planned - seconds * 2 - 0.05f, "more gravity in the air: the game's own rate");
        step(plan, again, 1, 3, 3);
        expect(close_to(plan.rate, airborne(1, 5, 1) / again), "a new plan that lands sooner: a rate for it");
        step(plan, again - seconds * 2, 1, 3, 3);
        expect(close_to(plan.rate, airborne(1, 5, 1) / again), "a step missed is no new plan");
    }
    // Up to somewhere the game's own gravity would not let the skater reach: by the time to the top, no jump in the rate.
    {
        const auto onto = [&](float high) {
            air::Plan plan;
            step(plan, 0, 0, 0.5f, 0.5f);
            step(plan, airborne(4, -high, 0.5f), 4, 0.5f, 0.5f);
            return plan.rate;
        };
        const float top = 16 / (2 * -fr::game_gravity); // (0.816 m: what 4 m/s reaches)
        expect(close_to(onto(top + 0.1f), 4 / -fr::game_gravity / airborne(4, -(top + 0.1f), 0.5f)), "higher than the game's gravity goes");
        expect(std::abs(onto(top - 0.001f) - onto(top + 0.001f)) < 0.02f, "about as just below it");
    }
    // The countdown standing still: the game's own rate after a tenth of a second of steps, not of a pause.
    air::Plan plan;
    step(plan, 0, 0, 2, 2);
    step(plan, 0.5f, 4, 2, 2);
    const float rate = plan.rate;
    for (int i = 0; i < 300; ++i) air::step(plan, 0, 0.5f, 4, 2, 2);
    expect(rate != 1 && plan.rate == rate, "paused in the air: the flight's rate still");
    for (int i = 0; i < 4; ++i) step(plan, 0.5f, 4, 2, 2);
    expect(plan.rate == 1, "stood still: the game's own");
    // Nothing to work a rate out from, and the ends of the range.
    for (const float none : {INFINITY, -INFINITY, NAN}) {
        step(plan, 0, 0, 2, 2);
        step(plan, 0.3f, 4, 2, 2);
        expect(plan.rate != 1, "a rate to begin with");
        step(plan, 1, none, 2, 2);
        expect(plan.rate == 1, "a new plan and no speed: the game's own rate");
    }
    for (const auto& [factor, most] : {std::array<float, 2>{0.05f, 0.25f}, {20, 4}}) {
        step(plan, 0, 0, factor, factor);
        step(plan, airborne(2, 0, factor), 2, factor, factor);
        expect(plan.rate == most, "never under a quarter nor over four times");
    }
}

// Another gravity in mid-flight: the skater where it was and as fast, whatever the change, and falling with the new one after.
void carry_tests() {
    const auto place = [](float start, float speed, float g, float t) { return start + speed * t + 0.5f * g * t * t; };
    for (const auto& [from, to] : {std::array<float, 2>{-9.8f, -19.6f}, {-9.8f * 0.165f, -9.8f}, {-9.8f, -9.8f * 0.165f}, {-9.8f, -196.0f}}) {
        for (const float t : {1.0f / 60, 0.5f, 2.0f}) {
            float start = 20, speed = 5;
            const float at = place(start, speed, from, t), fast = speed + from * t;
            fr::carry(start, speed, from, to, t);
            expect(std::abs(place(start, speed, to, t) - at) < 0.002f, "carried on from where it was");
            expect(std::abs(speed + to * t - fast) < 0.002f, "and as fast");
        }
    }
    float start = 3, speed = 4;
    fr::carry(start, speed, -9.8f, -19.6f, 0);
    expect(start == 3 && speed == 4, "at the start of a flight: only the gravity");
}

int main() {
    air_timing_tests();
    carry_tests();
    Skater skater;
    expect(!skater.record().trajectory, "no trajectory yet: none");

    Trajectory first(skater.context, -9.8f);
    skater.follows(first.at);
    expect(skater.record().trajectory == first.at && skater.record().gravity == -9.8f, "the skater's own, at the game's gravity");
    first.gravity({0, -9.8f * 0.165f, 0});
    expect(skater.record().trajectory == first.at && skater.record().gravity == -9.8f * 0.165f, "and at one of the trainer's");

    // Not written: what does not read as a gravity (none launched yet, sideways, up, far too strong, no number).
    for (const auto& other : {std::array<float, 3>{0, 0, 0}, {1, -9.8f, 0}, {0, -9.8f, 1}, {0, 9.8f, 0}, {0, -300.0f, 0}, {0, NAN, 0}}) {
        first.gravity(other);
        expect(!skater.record().trajectory, "what is no gravity is left alone");
    }
    first.gravity({0, -9.8f, 0});

    // The trajectory made anew, the old one's memory given back: the new one, at once.
    Trajectory second(skater.context, -9.8f);
    skater.follows(second.at);
    first.free();
    expect(skater.record().trajectory == second.at, "made anew: the new one, the old one's memory gone");

    // Other skaters launched and gone, however many: the skater's own all the same.
    for (int i = 0; i < 20; ++i) {
        Skater other;
        Trajectory theirs(other.context, -9.8f);
        other.follows(theirs.at);
        expect(other.record().trajectory == theirs.at && skater.record().trajectory == second.at, "each skater its own");
    }

    // No pointers, though what is there would read as a record: none.
    put(skater.known + 4 + fields::state_trajectory, second.at);
    put(skater.core + fields::core_known_air, skater.known + 4);
    expect(!skater.record().trajectory, "a state off its alignment: none");
    put(skater.core + fields::core_known_air, skater.known);
    skater.follows(second.at);
    expect(skater.record().trajectory == second.at, "and the skater's own again");

    // One that is another's, or in memory given back: none, and nothing thrown.
    Skater other;
    put(second.at + fields::trajectory_context, other.context);
    expect(!skater.record().trajectory, "another skater's is not taken");
    put(second.at + fields::trajectory_context, std::uintptr_t{0});
    expect(!fr::of(skater.core, 0).trajectory, "no context: none, though the record has none either");
    put(second.at + 4 + fields::trajectory_context, skater.context);
    put(second.at + 4 + fields::trajectory_gravity, std::array<float, 3>{0, -9.8f, 0});
    skater.follows(second.at + 4);
    expect(!skater.record().trajectory, "a trajectory off its alignment: none");
    skater.follows(second.at);
    second.free();
    expect(!skater.record().trajectory, "memory given back: none");
    skater.follows(3);
    expect(!skater.record().trajectory, "no pointer: none");
    put(skater.core + fields::core_known_air, std::uintptr_t{0});
    expect(!skater.record().trajectory && !fr::of(0, skater.context).trajectory, "no skater: none");

    if (!failures) std::puts("flight record tests passed");
    return failures != 0;
}
