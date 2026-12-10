#pragma once
#include "Extension/World/plugin_lights.h"
#include "Extension/World/world_entities_contract.h"
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// What plugin_lights.cpp keeps of the lights plugins made, apart from the game so the tests can run it (Extension/Plugins/
// Test/plugin_tests.cpp): which lights are made, in which renderer and level, what a change asks of the renderer, and when
// a light is forgotten. It calls the renderer it is given: the game's (plugin_lights.cpp), or the tests' own, which writes
// down every call.
namespace dingosdk::plugin_lights {
// What a change sends the renderer: the fields of the light's info marked in its words A and B (Engine/Game/Build/<build>/
// light_tables.h). None when nothing but where the light is changed.
struct Marks {
    std::uint32_t a{}, b{};
    explicit operator bool() const noexcept { return a || b; }
};
// The marks for a light that was `was` and is to be `now`.
Marks marks(const Light& was, const Light& now) noexcept;

// The game's light renderer, as the ledger calls it. Each call says whether it went through.
class Renderer {
public:
    virtual ~Renderer() = default;
    // A light made as `light` says, every field of its info marked: its ID (its kind in the top three bits), or 0.
    virtual std::uint32_t make(std::uintptr_t renderer, const Light& light) = 0;
    // The light's fields that `marks` names changed to `light`'s (asked only when one is marked).
    virtual bool change(std::uintptr_t renderer, std::uint32_t id, const Light& light, Marks marks) = 0;
    virtual bool move(std::uintptr_t renderer, std::uint32_t id, const std::array<float, 16>& transform) = 0;
    virtual bool destroy(std::uintptr_t renderer, std::uint32_t id) = 0;
    // A warning for ReSkate's log.
    virtual void warn(const std::string& line) = 0;
};
// Where the client is: its light renderer now (0 while it has none) and how many times it has left a level
// (Extension/World/level_loading.h level_changes()).
struct Now {
    std::uintptr_t renderer{};
    std::uint64_t level{};
};

class Ledger {
public:
    // `owner`'s light `name` made, changed or moved as `light` says, or taken away (none). Empty, or why not.
    std::string set(Renderer& game, Now now, std::string_view owner, std::string_view name, const std::optional<Light>& light);
    // Every light of `owner`'s taken away (its plugin stopped): how many.
    std::size_t clear(Renderer& game, Now now, std::string_view owner);
    // The lights made in a renderer or a level that is not the one of now forgotten: how many.
    std::size_t forget(Now now);
    // Told of each of the client's transitions, before the game's own handler runs: lights are made from a level's start
    // (Level active, Sublevel active) until the client leaves it, as the world's objects are (WorldObjectLifetime), and
    // never once the game shuts down. When `next` ends the world, every light is destroyed there and then, in the world
    // still live: the light renderer outlives the level (the same one after a travel), and a light of no entity's is
    // taken away by nothing else. How many were.
    std::size_t before_transition(Renderer& game, Now now, unsigned next);
    std::size_t size() const noexcept { return made_.size(); }

private:
    struct Made {
        std::uintptr_t renderer{};
        std::uint64_t level{}; // the level count when it was made: another now, and it is the level's no more
        std::uint32_t id{};
        Light light;
    };
    // Whether a light made is still the current renderer's and level's.
    static bool current(const Made& m, Now now) noexcept { return m.renderer == now.renderer && m.level == now.level; }
    // How many lights cast shadows.
    std::size_t shadowed() const noexcept;
    // Takes a light away, from the renderer and the level it was made in. One of another renderer or level is only
    // forgotten: a renderer made since never had it, and in one kept its ID may be another light's by now.
    static void destroy(Renderer& game, Now now, const Made& m);
    std::map<std::pair<std::string, std::string>, Made, std::less<>> made_;
    std::uint32_t failures_{};
    world_entities::detail::WorldObjectLifetime lifetime_;
};
// How many times the renderer may fail to make, change or move a light (a fault, caught) before it is asked for none of
// those again: one that faults every frame is not called every frame for as long as a plugin keeps asking.
inline constexpr std::uint32_t most_failures = 8;
} // namespace dingosdk::plugin_lights
