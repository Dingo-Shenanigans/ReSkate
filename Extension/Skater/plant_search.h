#pragma once
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/20260929/plant_search.h"
#include "Engine/Game/Build/20260929/skater_warp_fields.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

// The ground the game finds ahead for a footplant while the trick is held in the air (plant_search.h of the build). A doorway's
// opening (doorways.h) is a surface to its sweep, though the level is opened there and the skater goes through: the skater
// planted on nothing, and at the end of it was pushed off along that surface's normal, which out of the other end is back into
// the surface it came out of. What the sweep meets in an opening is made nothing met, so the trick goes on through it.
namespace dingosdk::plant_search {
namespace fields = game::build::v20260929::plant_search;
using Vec = std::array<float, 3>;

struct Met {
    Vec place{}, normal{};
};
template<class T> bool put(std::uintptr_t at, const T& value) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(at), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool met_at(std::uintptr_t place, std::uintptr_t normal, Met& out) noexcept {
    if (!memory::peek(place, out.place) || !memory::peek(normal, out.normal)) return false;
    for (std::size_t a = 0; a < 3; ++a)
        if (!std::isfinite(out.place[a]) || !std::isfinite(out.normal[a])) return false;
    return true;
}
// What the sweep met, waiting to be taken; false when it met nothing or is not done.
inline bool answer(std::uintptr_t object, Met& out) noexcept {
    std::uint8_t in{};
    float time{};
    return memory::peek(object + fields::answer_in, in) && in && memory::peek(object + fields::answer_time, time) && time >= 0 &&
           met_at(object + fields::answer_place, object + fields::answer_normal, out);
}
inline void drop_answer(std::uintptr_t object) noexcept { (void)put(object + fields::answer_time, fields::nothing_met); }
// The contact taken; false when there is none.
inline bool contact(std::uintptr_t object, Met& out) noexcept {
    std::uint8_t known{};
    return memory::peek(object + fields::contact_known, known) && known &&
           met_at(object + fields::contact_place, object + fields::contact_normal, out);
}
inline void drop_contact(std::uintptr_t object) noexcept {
    (void)put(object + fields::contact_known, std::uint8_t{0});
    (void)put(object + fields::plant_begins, std::uint8_t{0});
}
// Before the game takes the answer: one a sweep found from where the skater was before it was moved (`moved`) is nothing met,
// and so is one in an opening (`in_opening`, of a place and a normal). True when it was an opening's.
template<class InOpening> bool before_look(std::uintptr_t object, bool moved, const InOpening& in_opening) noexcept {
    Met met;
    if (!answer(object, met)) return false;
    const bool opening = !moved && in_opening(met.place, met.normal);
    if (moved || opening) drop_answer(object);
    return opening;
}
// And after: a contact that was no answer before (from the one ray the game casts itself, or an edge near another contact).
template<class InOpening> bool after_look(std::uintptr_t object, const InOpening& in_opening) noexcept {
    Met met;
    if (!contact(object, met) || !in_opening(met.place, met.normal)) return false;
    drop_contact(object);
    return true;
}
// The footplant's object of the skater with this core; 0: not read.
inline std::uintptr_t object_of(std::uintptr_t core) noexcept {
    namespace warp_fields = game::build::v20260929::skater_warp_fields;
    std::uintptr_t state{}, object{};
    if (!core || !memory::peek(core + warp_fields::core_footplant, state) || !state || (state & 7) ||
        !memory::peek(state + warp_fields::footplant_object, object) || (object & 7))
        return 0;
    return object;
}
// Physics threads: around the game's look of a skater's footplant object. The one hook on that function calls them (no_bail.cpp,
// placement_update: Dark Pop's hold is on it too).
struct Look {
    std::uintptr_t rays{}; // the skater's ray query while a pair of doorways is held; 0: not known
    bool dropped{};
};
Look look_begins(std::uintptr_t object) noexcept;
void look_ends(std::uintptr_t object, const Look& look) noexcept;
// Client thread, every tick while a pair of doorways is held: a line in the log when an opening was ahead of a footplant.
void say() noexcept;
// Physics thread, a skater in the air moved to somewhere else (its core): the ground found ahead of where it was is dropped,
// and what a sweep still under way from there finds.
void forget(std::uintptr_t core) noexcept;
}
