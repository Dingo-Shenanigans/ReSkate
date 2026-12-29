// The search for the game's tuning classes (trainer_classes.cpp), over this process's own memory: a copy
// it finds is written, and memory that was a copy when the search passed it, but is something else by
// the time it writes, is left alone. That is a level unloaded during the search, which takes seconds in
// the game. The search hands each part it has looked through to find_state_objects, so the test's own
// one is where the level goes, and where a search is told to stop. And how long the trainer waits before
// it searches again (trainer_search_wait.h).
#include "Extension/Trainer/trainer_classes.h"
#include "Extension/Trainer/trainer_gamestate.h"
#include "Extension/Trainer/trainer_search_wait.h"
#include "Engine/Core/Log/logging.h"
#include <windows.h>
#include <array>
#include <atomic>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {
using namespace dingosdk::trainer;
int failures = 0;
void check(bool condition, const std::string &message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}
constexpr std::size_t page = 0x1000, copy_at = 0x100;
// What a freed copy's memory holds next: pointers and flags, no number of the class's.
constexpr std::uint8_t reused = 0x11;
std::uint8_t *staying{}, *leaving{};
bool level_goes{}, stop_here{};
std::atomic<int> parts{}; // handed over since the last search began
// The next line of the log is held back, and with it the lock its writer has.
std::atomic<bool> hold_line{};
HANDLE line_held{}, line_goes_on{};

std::size_t spec_index(std::string_view key) {
    for (std::size_t c = 0; c < class_count; ++c)
        if (key == class_specs[c].key) return c;
    std::cerr << "no class " << key << '\n';
    ExitProcess(1);
}
std::size_t field_index(const ClassSpec &spec, std::string_view name) {
    for (std::size_t i = spec.first; i < static_cast<std::size_t>(spec.first) + spec.count; ++i)
        if (name == class_fields[i].name) return i;
    std::cerr << "no field " << name << '\n';
    ExitProcess(1);
}
std::uint8_t *new_page() {
    auto *result = static_cast<std::uint8_t *>(VirtualAlloc(nullptr, page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!result) { std::cerr << "no memory\n"; ExitProcess(1); }
    return result;
}
float number(const std::uint8_t *copy, std::size_t field) {
    float value{};
    std::memcpy(&value, copy + copy_at + class_fields[field].offset, sizeof(value));
    return value;
}
void set_number(std::uint8_t *copy, std::size_t field, float value) {
    std::memcpy(copy + copy_at + class_fields[field].offset, &value, sizeof(value));
}
void fill(std::uint8_t *copy, const ClassSpec &spec) {
    std::memset(copy, 0, page);
    for (std::size_t i = spec.first; i < static_cast<std::size_t>(spec.first) + spec.count; ++i) set_number(copy, i, class_fields[i].stock);
}
bool untouched(const std::uint8_t *memory) {
    for (std::size_t i = 0; i < page; ++i)
        if (memory[i] != reused) return false;
    return true;
}
void walk() {
    parts = 0;
    find_classes();
    for (int i = 0; i < 6000 && finding_classes(); ++i) Sleep(10);
    check(!finding_classes(), "the walk finishes");
}
void search() {
    const auto before = class_searches();
    walk();
    (void)apply_classes();
    check(class_searches() == before + 1, "the client took the result");
}
template <class T> void store(std::uint8_t *at, T value) { std::memcpy(at, &value, sizeof(value)); }
void handoff(const ClassSpec &spec, std::size_t carve, float wanted) {
    const auto push = field_index(class_specs[spec_index("push")], "MaxPushSpeedLight");
    static constexpr float native[]{0.25f, 0.85f, 2.356f, 1.5f, 0.7f, 4.0f, 8.5f, 9.5f, 0.45f, 0.15f, 7.2f, 12.0f, 0.9f, 0, 6.25f};
    auto *mirror = new_page();
    const auto speed = [&] {
        float value{};
        std::memcpy(&value, mirror + 5 * sizeof(float), sizeof(value));
        return value;
    };
    want_class_value(push, 6.0f);
    (void)apply_classes();
    fill(staying, spec);
    fill(leaving, spec);
    std::memcpy(mirror, native, sizeof(native));
    const auto before = class_searches();
    walk();
    check(number(staying, carve) == class_fields[carve].stock && number(leaving, carve) == class_fields[carve].stock &&
          speed() == native[5], "the worker writes neither of two copies nor a native one");
    // Both have been seen. The first is given to something else before the client takes the result.
    std::memset(leaving, reused, page);
    stop_finding_classes();
    (void)apply_classes();
    (void)refresh_classes(210000);
    check(untouched(leaving) && number(staying, carve) == class_fields[carve].stock && speed() == native[5] &&
          class_searches() == before, "leaving the level discards even a completed walk without writing either copy");

    fill(leaving, spec);
    walk();
    std::memset(leaving, reused, page);
    std::memset(mirror, reused, page);
    (void)apply_classes();
    check(untouched(leaving) && untouched(mirror) && number(staying, carve) == wanted,
          "the client rechecks each copy, including native ones, even without a stop");
    std::memcpy(mirror, native, sizeof(native));
    search();
    check(speed() == 6.0f, "a fresh native copy gets the chosen speed");
    std::memset(mirror, reused, page);
    want_class_value(push, class_fields[push].stock);
    (void)apply_classes();
    check(untouched(mirror), "a known native copy is checked again on a settings change");
    VirtualFree(mirror, 0, MEM_RELEASE);
}
void gates() {
    auto *memory = new_page();
    auto *value = reinterpret_cast<float *>(memory + copy_at);
    store(memory + copy_at - 12, 0x00010300u);
    store(memory + copy_at + 8, 0x2419u);
    *value = flip_gate_stock;
    search();
    want_flip_gate(0.25f);
    (void)apply_classes();
    search();
    check(*value == 0.25f, "a gate remembers a custom value through a search");
    want_flip_gate(flip_gate_off);
    (void)apply_classes();
    check(*value == flip_gate_off, "the trainer can change its own value");
    *value = flip_gate_stock;
    want_flip_gate(0.25f);
    (void)apply_classes();
    check(*value == 0.25f, "the game can put its number back");
    *value = 9.25f;
    want_flip_gate(flip_gate_off);
    (void)apply_classes();
    check(*value == 9.25f, "the same surrounding words do not authorise changing a different expression");
    *value = flip_gate_stock;
    (void)refresh_classes(350000);
    check(*value == flip_gate_stock, "the reused gate was forgotten");
    want_flip_gate(flip_gate_stock);
    (void)apply_classes();
    VirtualFree(memory, 0, MEM_RELEASE);
}
void curves() {
    flip_speed_in_use(true);
    check(!refresh_classes(400000, true), "the skater's live flip state needs no curves");
    check(refresh_classes(401000, false), "without that state the missing curves call for a search");

    // A push class gives the search the curve type. The fifth of the eight curves beside it
    // controls flip speed, and has its largest output at the last point.
    auto *memory = new_page();
    fill(memory, class_specs[spec_index("push")]);
    constexpr std::uint32_t counts[]{3, 3, 3, 4, 3, 2, 4, 4};
    constexpr float first[]{0.4f, 0.65f, 0, 0, 0.05f, 1, 0, 0};
    for (std::size_t i = 0; i < 8; ++i) {
        auto *curve = memory + 0x400 + i * 0x40;
        auto *points = memory + 0x808 + i * 0x100;
        store(memory + 0x300 + i * 8, curve);
        store(curve, memory + 0x200);
        store(curve + 0x18, points);
        store(points - 4, counts[i]);
        store(points + 0xc, i == 1 ? 0.35f : 0.0f);
        for (unsigned j = 0; j < counts[i]; ++j) store(points + j * 0x1c + 0x14, first[i] + static_cast<float>(j));
    }
    store(memory + copy_at + 0x10, memory + 0x400);
    auto *points = memory + 0xc08;
    auto *owner = memory + 0x500;
    const auto output = [&](unsigned i) {
        float value{};
        std::memcpy(&value, points + i * 0x1c + 0x14, sizeof(value));
        return value;
    };
    search();
    want_flip_speed(0.5f);
    (void)apply_classes();
    check(output(0) == 0.025f && output(2) == 2.05f * 0.5f, "a live curve is scaled");
    want_flip_speed(1);
    (void)apply_classes();
    check(output(0) == first[4] && output(2) == 2.05f, "the original outputs are restored");

    std::array<std::uint8_t, 48> other{};
    other.fill(reused);
    std::memcpy(points, other.data(), other.size());
    want_flip_speed(0.5f);
    (void)apply_classes();
    check(!std::memcmp(points, other.data(), other.size()), "the last output alone cannot authorise writing the first two");

    // A fresh copy is scaled on the client. Restoring only the last point must not fool the periodic check.
    store(points + 0x14, first[4]);
    store(points + 0x1c + 0x14, 1.05f);
    walk();
    check(output(0) == first[4], "the worker leaves a fresh curve alone");
    (void)apply_classes();
    check(output(0) == 0.025f, "the new curve gets the chosen speed");
    std::memcpy(points, other.data(), other.size());
    store(points + 2 * 0x1c + 0x14, 2.05f);
    (void)refresh_classes(402000, false);
    check(!std::memcmp(points, other.data(), other.size()), "a refresh leaves reused points alone too");

    // The live state is back before the next search. The old scale must not reach the new curve.
    want_flip_speed(1);
    (void)apply_classes();
    store(points + 0x14, first[4]);
    store(points + 0x1c + 0x14, 1.05f);
    search();
    check(output(0) == first[4], "a search never reapplies a speed that was cleared while the curves were gone");
    want_flip_speed(0.5f);
    (void)apply_classes();
    store(owner + 0x18, std::uintptr_t{});
    want_flip_speed(1);
    (void)apply_classes();
    check(output(0) == 0.025f, "a curve that has let go of its points cannot write them");
    flip_speed_in_use(false);
    VirtualFree(memory, 0, MEM_RELEASE);
}
void waits() {
    constexpr auto shortest = SearchWait::shortest_ms, longest = SearchWait::longest_ms;
    SearchWait w;
    std::uint64_t now = 1000000;
    w.asked(1);
    check(!w.over(now + 10 * longest, 1), "none while one is asked for or running");
    w.ended(now, 7);
    check(!w.over(now + shortest - 1, 7) && w.over(now + shortest, 7), "it brought something new: the shortest wait");
    // Something the game does not have: never found, and lost each time it is looked at.
    std::uint64_t waited = shortest;
    for (int i = 0; i < 12; ++i) {
        now += waited;
        check(w.over(now, 7), "the wait is over");
        w.asked(7);
        w.ended(now, 7);
        waited = std::min(waited * 2, longest);
        check(!w.over(now + waited - 1, 7) && w.over(now + waited, 7), "nothing new: twice the wait, up to the longest");
    }
    check(waited == longest, "the longest is reached");
    // A respawn: something the last search still saw is gone.
    check(!w.over(now + shortest - 1, 5) && w.over(now + shortest, 5), "something more is gone: the shortest wait");
    now += shortest;
    w.asked(5);
    w.ended(now, 9);
    check(w.over(now + shortest, 9), "and what came for it puts the wait back");
    w.ended(now + 1, 9);
    check(w.ended_at == now, "a search ends once");

    SearchSchedule initial;
    initial.missing.asked(3);
    initial.observe(true, true); // the first skater and a missing value during the delay at map entry
    initial.started();
    check(!initial.due(now, 9) && !initial.pending(), "the first walk covers requests made before it began");
    initial.observe(true, false);
    check(!initial.due(now + 1, 9), "a missing value waits");
    initial.observe(false, false);
    check(!initial.due(now + shortest, 9), "a value that came back in the meantime needs no walk");
    initial.missing.asked(9);
    initial.started();
    initial.observe(false, true);
    initial.observe(false, false);
    now += 60000;
    check(!initial.due(now, 9) && initial.due(now + shortest, 9), "a skater created during the walk still gets a search");

    SearchSchedule searches;
    searches.missing = w;
    searches.missing.ended_at = now;
    searches.missing.wait = longest;
    searches.lost = true;
    check(!searches.due(now + shortest, 9), "the same missing object can wait");
    searches.respawn = true;
    check(searches.due(now + shortest, 9), "a new skater with unchanged addresses need not wait minutes for it");
    searches.started();
    now += shortest + 23000;
    check(!searches.due(now, 9) && !searches.pending(), "one walk served both requests");
    searches.respawn = true;
    check(!searches.due(now + shortest, 9) && searches.due(now + 2 * shortest, 9), "repeated bails still back off");
    check(searches.missing.wait == longest, "the wait for the missing object is unchanged");
}
}

namespace dingosdk::trainer {
void find_state_objects(std::uintptr_t start, std::size_t size) noexcept {
    const auto at = reinterpret_cast<std::uintptr_t>(leaving);
    ++parts;
    if (level_goes && at >= start && at < start + size) std::memset(leaving, reused, page);
    if (stop_here) stop_finding_classes();
}
bool flip_states_found() noexcept { return false; }
}
namespace dingosdk::logging {
void write(Level, Channel, std::string_view) noexcept {
    if (!hold_line.exchange(false)) return;
    SetEvent(line_held);
    WaitForSingleObject(line_goes_on, 60000);
}
}

int main() {
    const auto c = spec_index("onboard_speedmodel");
    const auto &spec = class_specs[c];
    const auto carve = field_index(spec, "CarveFrictionGrowResponsiveness");
    constexpr float wanted = 0.2975f, wanted_later = 0.5f;
    staying = new_page();
    leaving = new_page();
    fill(staying, spec);
    fill(leaving, spec);

    // Found with the game's own numbers, then written.
    search();
    want_class_value(carve, wanted);
    (void)apply_classes();
    check(number(staying, carve) == wanted && number(leaving, carve) == wanted, "both copies are written");

    // A new level: one copy is fresh, and goes again while the search runs.
    fill(leaving, spec);
    level_goes = true;
    search();
    level_goes = false;
    check(untouched(leaving), "memory that was a copy when the search passed it is not written once it is something else");
    check(number(staying, carve) == wanted, "a copy that stays keeps what was written");
    want_class_value(carve, wanted_later);
    (void)apply_classes();
    check(number(staying, carve) == wanted_later, "and is still known");
    check(untouched(leaving), "the one that went is not");

    // A fresh copy that stays is brought level on the next client tick.
    fill(leaving, spec);
    search();
    check(number(leaving, carve) == wanted_later, "a fresh copy gets what the older ones hold");

    // The game puts its own numbers back: written again, but only where the rest is a copy's too.
    fill(staying, spec);
    fill(leaving, spec);
    set_number(leaving, field_index(spec, "CarveFrictionDecayResponsiveness"), 123.0f); // not the game's, not ours
    const auto carve_before = number(leaving, carve);
    (void)refresh_classes(100000);
    check(number(staying, carve) == wanted_later, "a copy the game put back is written again");
    check(number(leaving, carve) == carve_before, "memory that only shares the one number looked at is not written");
    (void)refresh_classes(200000);
    check(number(staying, carve) == wanted_later && number(leaving, carve) == carve_before, "nor later");

    handoff(spec, carve, wanted_later);
    // Told to stop: at once, not counted, and what it had found is not written.
    fill(staying, spec);
    fill(leaving, spec);
    auto finished = class_searches();
    stop_here = true;
    parts = 0;
    find_classes();
    for (int i = 0; i < 6000 && finding_classes(); ++i) Sleep(10);
    stop_here = false;
    check(!finding_classes() && class_searches() == finished, "a search that is stopped ends, and is not counted");
    check(parts == 1, "it reads no further");
    check(number(staying, carve) == class_fields[carve].stock && number(leaving, carve) == class_fields[carve].stock, "and writes nothing");
    // Resume on a new level, then stop the next walk as it waits for the lock to look up the curve type.
    search();
    finished = class_searches();
    fill(staying, spec);
    fill(leaving, spec);
    line_held = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    line_goes_on = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    hold_line = true;
    std::thread writer([] { (void)refresh_classes(300000); }); // it writes both copies again, and says so with the lock held
    check(WaitForSingleObject(line_held, 60000) == WAIT_OBJECT_0, "the lock is held");
    hold_line = false;
    fill(leaving, spec);
    parts = 0;
    find_classes();
    for (int before = -1; before != parts; Sleep(250)) before = parts;
    stop_finding_classes();
    SetEvent(line_goes_on);
    writer.join();
    for (int i = 0; i < 6000 && finding_classes(); ++i) Sleep(10);
    check(!finding_classes() && class_searches() == finished, "one that is stopped as it waits for the lock is not counted either");
    check(number(leaving, carve) == class_fields[carve].stock, "and writes nothing");
    stop_finding_classes(); // (none is running)
    search();
    check(number(staying, carve) == wanted_later && number(leaving, carve) == wanted_later, "the next one goes to the end");

    CloseHandle(line_held);
    CloseHandle(line_goes_on);
    gates();
    curves();
    // A copy that begins in one part of a region and ends in the next.
    constexpr std::size_t part = 1u << 20;
    auto *region = static_cast<std::uint8_t *>(VirtualAlloc(nullptr, 3 * part, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    check(region != nullptr, "memory for the test");
    if (region) {
        auto *across = region + part - copy_at - class_fields[carve].offset; // (its carve number is the next part's first)
        for (std::size_t i = spec.first; i < static_cast<std::size_t>(spec.first) + spec.count; ++i) set_number(across, i, class_fields[i].stock);
        search();
        check(number(across, carve) == wanted_later, "a copy that lies across two parts is found");
        VirtualFree(region, 0, MEM_RELEASE);
    }
    waits();

    if (failures) return 1;
    std::cout << "trainer classes tests passed\n";
    return 0;
}
