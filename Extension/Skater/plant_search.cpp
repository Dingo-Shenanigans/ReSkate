#include "plant_search.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Build/20260929/offboard_flight.h"
#include "Extension/World/doorways.h"
#include <atomic>

namespace dingosdk::plant_search {
namespace {
std::atomic<std::uint32_t> dropped{0};
std::atomic<std::uintptr_t> moved_object{0}; // the object of a skater moved since its last look; 0: none
auto openings(std::uintptr_t rays) noexcept {
    return [rays](const Vec& place, const Vec& normal) noexcept { return doorways::in_opening(rays, place, normal); };
}
}

// (For every skater that holds the trick: the local one's alone is changed, in_opening tells by its rays.)
Look look_begins(std::uintptr_t object) noexcept {
    Look look;
    std::uintptr_t rig{}, expected = object;
    if (doorways::active() && memory::peek(object + fields::object_rig, rig) && rig)
        if (!memory::peek(rig + game::build::v20260929::offboard_flight::rig_ray_query, look.rays)) look.rays = 0;
    // (The first look since the skater was moved: the sweep asked for by the last one before is the one answered now, or none.)
    const bool moved = moved_object.compare_exchange_strong(expected, 0, std::memory_order_relaxed);
    if (!look.rays && !moved) return look;
    look.dropped = before_look(object, moved, openings(look.rays));
    return look;
}
void look_ends(std::uintptr_t object, const Look& look) noexcept {
    if (!look.rays) return;
    if (after_look(object, openings(look.rays)) || look.dropped) dropped.fetch_add(1, std::memory_order_relaxed);
}
void say() noexcept {
    // (A line for each time the trick is held toward an opening: it is met every step on the way.)
    static std::uint32_t said{};
    static std::uint64_t said_at{};
    const auto n = dropped.load(std::memory_order_relaxed);
    if (n == said) return;
    const auto now = GetTickCount64();
    if (now - said_at > 2000) logging::log(logging::Level::info, logging::Channel::skater, "Footplants: a doorway's opening was ahead of one: no ground there.");
    said = n, said_at = now;
}
void forget(std::uintptr_t core) noexcept {
    const auto object = object_of(core);
    if (!object) return;
    moved_object.store(object, std::memory_order_relaxed);
    if (Met met; contact(object, met)) drop_contact(object);
}
}
