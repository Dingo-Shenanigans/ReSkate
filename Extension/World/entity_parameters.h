#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>

// A world object's own shader parameters (reskate.entities.set_parameter): values its mesh draws
// with, over what its blueprint's materials hold, that no other copy of the blueprint shares. A
// number or a colour, by the key the shader knows it by (a 64-bit ParamDb key, as the game's
// materials list their numbers). The game does the same for its own meshes that change as they run
// (a conveyor track's offset): a state of the values attached once to the mesh's render entity,
// then written again in place. A static model (a world object made from a blueprint) does not draw what is
// written in place: its new values are a new state, attached in place of the one it had
// (Engine/Game/Build/20260929/entity_parameters.h).
//
// The keys an object holds are fixed when they are attached: a key added later, or one let go, has the object
// made again with the keys held then (world_entities.cpp).
namespace dingosdk::world_entities::parameters {
struct Value {
    std::array<float, 3> value{};
    bool colour{}; // all three; else a number, value[0]
    bool operator==(const Value&) const = default;
};
using Values = std::map<std::uint64_t, Value>;
// At most this many keys on one object.
inline constexpr std::size_t most = 16;

// What one live object holds (client thread).
struct Held {
    std::uintptr_t component{};   // what keeps its render entity's handle, once found: its mesh component, or the object
    bool model{};                 // the object itself (a static model: the handle in it), not a mesh component
    std::uint32_t render{};       // the render entity the state was attached to
    std::array<std::uint64_t, 4> state{}; // the state's handle (the game's is 8 bytes; room kept)
    bool attached{};
    Values applied;               // what the state holds now
    std::uint64_t first{}, next_look{};
    std::uint64_t attached_at{};  // when its first state was attached (a static model is made again only a while after)
    bool told{};                  // the search's failure logged
};
enum class Result { done, waiting, remake, failed };
// Client thread, in the verified creation scope. The object's mesh given `wanted`: attached the
// first time (its keys then fixed), then given its new values without being made again. remake: the keys differ
// from those attached, or its render entity was made again (a static model at most four times a second, else
// waiting), so the object must be made again; waiting: its mesh is not found yet, or it has no render entity now;
// failed: `why`. `blueprint`: the object's world object blueprint, whose mesh tells its mesh component from another's.
Result apply(std::uintptr_t base, std::uintptr_t entity, std::uintptr_t blueprint, Held& held, const Values& wanted, std::uint64_t now,
             std::string& why) noexcept;
// Whether what an attached state went on still holds it: its render entity the same one (the game may make it again,
// and the new one has no state). True when nothing is attached. A few reads, no call. Client thread.
bool current(std::uintptr_t base, const Held& held) noexcept;
// Its state's handle let go (the object destroyed). Client thread.
void release(std::uintptr_t base, Held& held) noexcept;
// Whether this build's calls are those read (their first bytes), once.
bool verified(std::uintptr_t base) noexcept;
} // namespace dingosdk::world_entities::parameters
