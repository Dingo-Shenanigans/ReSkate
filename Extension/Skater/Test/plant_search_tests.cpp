#include "Extension/Skater/plant_search.h"

#include <cstdio>
#include <limits>
#include <vector>

// The ground found ahead for a footplant (plant_search.h), on made-up memory laid out as the game's.
namespace {
namespace ps = dingosdk::plant_search;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
struct Object {
    std::vector<std::uint64_t> words = std::vector<std::uint64_t>(0x60);
    std::uintptr_t at{reinterpret_cast<std::uintptr_t>(words.data())};
    template<class T> void set(std::uintptr_t offset, const T& value) { std::memcpy(reinterpret_cast<void*>(at + offset), &value, sizeof(value)); }
    template<class T> T get(std::uintptr_t offset) const {
        T value;
        std::memcpy(&value, reinterpret_cast<const void*>(at + offset), sizeof(value));
        return value;
    }
};
}

int main() {
    Object object;
    ps::Met met;
    object.set(0x00, ps::Vec{1, 2, 3});
    object.set(0x20, ps::Vec{0, 1, 0});
    object.set(0x30, 0.5f);
    expect(!ps::answer(object.at, met), "a sweep not done yet: no answer");
    object.set(0x100, std::uint8_t{1});
    expect(ps::answer(object.at, met) && met.place == ps::Vec{1, 2, 3} && met.normal == ps::Vec{0, 1, 0}, "done: where it met, and what it faces");
    object.set(0x30, 0.0f);
    expect(ps::answer(object.at, met), "met at once");
    ps::drop_answer(object.at);
    expect(!ps::answer(object.at, met) && object.get<float>(0x30) == -1.0f, "dropped: as when nothing is met");
    expect(object.get<std::uint8_t>(0x100) == 1, "and still done, so no ray is cast in its place");
    object.set(0x30, std::numeric_limits<float>::quiet_NaN());
    expect(!ps::answer(object.at, met), "a time not a number: none");
    object.set(0x30, 0.5f);
    object.set(0x04, std::numeric_limits<float>::infinity());
    expect(!ps::answer(object.at, met), "a place not finite: none");

    object.set(0x130, ps::Vec{4, 5, 6});
    object.set(0x160, ps::Vec{1, 0, 0});
    object.set(0x297, std::uint8_t{1});
    expect(!ps::contact(object.at, met), "no contact taken");
    object.set(0x295, std::uint8_t{1});
    object.set(0x296, std::uint8_t{1});
    expect(ps::contact(object.at, met) && met.place == ps::Vec{4, 5, 6} && met.normal == ps::Vec{1, 0, 0}, "the contact taken");
    ps::drop_contact(object.at);
    expect(!ps::contact(object.at, met) && !object.get<std::uint8_t>(0x296), "dropped: no contact, and no footplant begun by it");
    expect(object.get<std::uint8_t>(0x297) == 1, "one under way left alone");

    // Around a look: an opening at 1, 2, 3 alone.
    const auto opening = [](const ps::Vec& place, const ps::Vec&) noexcept { return place == ps::Vec{1, 2, 3}; };
    object.set(0x00, ps::Vec{1, 2, 3});
    object.set(0x30, 0.5f);
    expect(ps::before_look(object.at, false, opening) && !ps::answer(object.at, met), "an opening ahead: nothing met");
    expect(!ps::before_look(object.at, false, opening), "and nothing more to drop");
    object.set(0x00, ps::Vec{1, 2, 9});
    object.set(0x30, 0.5f);
    expect(!ps::before_look(object.at, false, opening) && ps::answer(object.at, met), "ground beside it: met as ever");
    expect(!ps::before_look(object.at, true, opening) && !ps::answer(object.at, met), "the same ground, found from where the skater was before: nothing met");
    object.set(0x295, std::uint8_t{1});
    object.set(0x296, std::uint8_t{1});
    expect(!ps::after_look(object.at, opening) && ps::contact(object.at, met), "a contact beside it: kept");
    object.set(0x130, ps::Vec{1, 2, 3});
    expect(ps::after_look(object.at, opening) && !ps::contact(object.at, met) && !object.get<std::uint8_t>(0x296), "one taken in it: none");

    // The object of a skater's core.
    Object state;
    std::vector<std::uint64_t> core(0x100);
    const auto core_at = reinterpret_cast<std::uintptr_t>(core.data());
    expect(!ps::object_of(core_at) && !ps::object_of(0), "no footplant state: none");
    std::memcpy(reinterpret_cast<void*>(core_at + 0x378), &state.at, sizeof(state.at));
    expect(!ps::object_of(core_at), "a state without its object: none");
    state.set(0x48, object.at);
    expect(ps::object_of(core_at) == object.at, "its object");
    state.set(0x48, object.at + 4);
    expect(!ps::object_of(core_at), "one off its alignment: none");

    expect(!ps::answer(0, met) && !ps::contact(0, met), "no object: nothing");
    if (!failures) std::puts("plant search tests passed");
    return failures != 0;
}
