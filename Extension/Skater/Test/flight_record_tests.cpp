#include "Extension/Skater/flight_record.h"

#include <Windows.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// Which flight record the trainer's gravity is written to (flight_record.h), on made-up memory laid out as the game's.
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

int main() {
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
