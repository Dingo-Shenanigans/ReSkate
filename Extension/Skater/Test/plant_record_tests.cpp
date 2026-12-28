#include "Extension/Skater/plant_record.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// The footplant or the boneless a warp takes the skater out of (plant_record.h), on made-up memory laid out as the game's, and
// which of its values the warp carries (skater_warp_fields.h).
namespace {
namespace pr = dingosdk::plant_record;
namespace fields = pr::fields;
using fields::Kind, fields::Object;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
template<class T> void put(std::uintptr_t at, const T& value) { std::memcpy(reinterpret_cast<void*>(at), &value, sizeof(value)); }

struct Skater {
    std::vector<std::uint64_t> core_words = std::vector<std::uint64_t>(0x100), context_words = std::vector<std::uint64_t>(1), riding_words = std::vector<std::uint64_t>(0x40),
                               footplant_words = std::vector<std::uint64_t>(0x40), boneless_words = std::vector<std::uint64_t>(0x40), object_words = std::vector<std::uint64_t>(0x100);
    static std::uintptr_t of(std::vector<std::uint64_t>& words) { return reinterpret_cast<std::uintptr_t>(words.data()); }
    std::uintptr_t core{of(core_words)}, context{of(context_words)}, riding{of(riding_words)}, footplant{of(footplant_words)}, boneless{of(boneless_words)}, object{of(object_words)};
    Skater() {
        for (const auto state : {riding, footplant, boneless}) put(state + 8, context);
        put(core + 0x378, footplant);
        put(core + 0x380, boneless);
        put(footplant + 0x48, object);
        now(riding);
    }
    void now(std::uintptr_t state) { put(core + 0x3b0, state); }
    void foot(std::uintptr_t block, std::uint8_t down) { put(block + 0x40, down); }
    pr::Plant plant() const { return pr::of(core, context); }
};
}

int main() {
    Skater skater;
    skater.foot(skater.object + 0x240, 1); // (kept from the last footplant)
    expect(!skater.plant().block && !skater.plant().planted && !skater.plant().falls(), "riding: in neither, whatever is kept of the last");

    skater.now(skater.footplant);
    expect(skater.plant().block == skater.object + 0x240 && skater.plant().up == skater.object + 0x150, "a footplant: its object's block and its up");
    expect(skater.plant().planted && !skater.plant().falls(), "its foot down");
    skater.foot(skater.object + 0x240, 0);
    expect(!skater.plant().planted && skater.plant().falls(), "and off the ground");

    skater.now(skater.boneless);
    expect(skater.plant().block == skater.boneless + 0x50 && !skater.plant().up && !skater.plant().planted, "a boneless: its state's own block, no up kept");
    skater.foot(skater.boneless + 0x50, 1);
    expect(skater.plant().planted, "the boneless's foot down");

    // Not taken: another skater's, no object, no pointer.
    put(skater.boneless + 8, skater.context + 8);
    expect(!skater.plant().block, "a state of another skater's: none");
    skater.now(skater.footplant);
    for (const std::uintptr_t object : {std::uintptr_t{0}, skater.object + 4}) {
        put(skater.footplant + 0x48, object);
        expect(!skater.plant().block && !skater.plant().up, "a footplant without its object: none");
    }
    put(skater.footplant + 0x48, skater.object);
    expect(skater.plant().block, "and with it again");
    put(skater.footplant + 8, std::uintptr_t{0});
    expect(!pr::of(skater.core, 0).block, "no context: none, though the state has none either");
    put(skater.footplant + 4 + 8, skater.context);
    put(skater.footplant + 4 + 0x48, skater.object);
    put(skater.core + 0x378, skater.footplant + 4);
    skater.now(skater.footplant + 4);
    expect(!skater.plant().block, "a state off its alignment: none");
    skater.now(0);
    expect(!skater.plant().block && !pr::of(0, skater.context).block, "no state, no skater: none");

    // What the warp carries of it: the place moved, the three after it and the up turned, the foot and its time left.
    std::array<Kind, 4> kinds{};
    std::array<int, 4> seen{};
    int ups = 0;
    for (const auto& f : fields::fields) {
        if (f.object == Object::plant_up) ups += f.offset == 0 && f.count == 1 && f.kind == Kind::direction && f.board;
        if (f.object != Object::plant) continue;
        expect(f.board, "on the board alone");
        for (std::uint32_t i = 0; i < f.count; ++i) {
            const auto at = f.offset + i * f.stride;
            expect(at % 0x10 == 0 && at < fields::plant_planted, "a vector of the block");
            if (at % 0x10 == 0 && at < fields::plant_planted) kinds[at / 0x10] = f.kind, ++seen[at / 0x10];
        }
    }
    expect(seen == std::array<int, 4>{1, 1, 1, 1}, "each vector once");
    expect(kinds == std::array<Kind, 4>{Kind::place, Kind::direction, Kind::direction, Kind::direction}, "the place moved, the rest turned");
    expect(ups == 1, "the up turned, once");

    // A footplant's up turned as leveling out turns the skater: from upside down, a bit at a time, to upright; and what lies
    // along the axis left as it is.
    const pr::Vec axis{0.6f, 0, 0.8f};
    pr::Vec up{0, -1, 0};
    for (int i = 0; i < 30; ++i) up = pr::turned_about(up, axis, std::acos(-1.0f) / 30);
    expect(std::hypot(up[0], up[1] - 1, up[2]) < 0.001f, "upside down, then upright");
    const auto along = pr::turned_about(axis, axis, 1.0f);
    expect(std::hypot(along[0] - axis[0], along[1] - axis[1], along[2] - axis[2]) < 0.001f, "the axis stays");
    const auto turned = pr::turned_about({1, 0, 0}, {0, 0, 1}, std::acos(0.0f));
    expect(std::hypot(turned[0], turned[1] - 1, turned[2]) < 0.001f, "the way a spin turns");

    if (!failures) std::puts("plant record tests passed");
    return failures != 0;
}
