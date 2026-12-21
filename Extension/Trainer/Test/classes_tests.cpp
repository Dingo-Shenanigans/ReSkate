// The search for the game's tuning classes (trainer_classes.cpp), over this process's own memory: a copy
// it finds is written, and memory that was a copy when the search passed it, but is something else by
// the time it writes, is left alone. That is a level unloaded during the search, which takes seconds in
// the game. The search hands each region it has looked through to find_state_objects, so the test's own
// one is where the level goes.
#include "Extension/Trainer/trainer_classes.h"
#include "Extension/Trainer/trainer_gamestate.h"
#include "Engine/Core/Log/logging.h"
#include <windows.h>
#include <array>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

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
bool level_goes{};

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
void search() {
    const auto before = class_searches();
    find_classes();
    for (int i = 0; i < 6000 && (class_searches() == before || finding_classes()); ++i) Sleep(10);
    check(class_searches() == before + 1, "a search finishes");
}
}

namespace dingosdk::trainer {
void find_state_objects(std::uintptr_t start, std::size_t size) noexcept {
    const auto at = reinterpret_cast<std::uintptr_t>(leaving);
    if (level_goes && at >= start && at < start + size) std::memset(leaving, reused, page);
}
bool flip_states_found() noexcept { return false; }
}
namespace dingosdk::logging {
void write(Level, Channel, std::string_view) noexcept {}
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

    // A fresh copy that stays is brought level by the search itself.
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

    if (failures) return 1;
    std::cout << "trainer classes tests passed\n";
    return 0;
}
