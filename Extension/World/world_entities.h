#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Native world objects that ReSkate keeps for its plugins: one entity of a world object blueprint
// (a prop, a gate's arch or bolt, a traffic cone) at a full 4x4 transform, as SmokeyDawg58's fork
// spawned its gates, arrows, cones and beacon. Owners say what they want; the client
// tick creates, moves and destroys the native entities in the verified creation scope, a few each
// frame. A level change takes every object away: owners place theirs again in the next world.
namespace dingosdk::world_entities {
// Rows of a 4x4 world transform: right, up and forward axes (with their scale), then position.
using Matrix = std::array<float, 16>;

enum class Status { none, waiting, loading, missing, ready, hidden };

// An object kept on a joint of a skater (of the 395 the animation uses): `player` 0 for the local
// skater, else another player in the session. Its matrix is then in the joint's frame, and it moves
// with the joint every frame; while the joint is not known it waits, and after a second without it a
// shown object is taken away until the joint comes back. `upright`: the object stands level at the
// joint, turned only about world up by the joint's heading, rather than leaning with the joint.
// `turn` false: the object follows the joint's position only; its matrix's rotation is the world's,
// and its position an offset in world axes. `ground` (metres, 0 none): the object's height is the
// floor's within that far below the joint, plus its matrix's height, when there is one (the object's
// own bodies are not floor); else the joint's, as without it.
// `lead` (0 to 1, the local skater's joints only): placed that much of the joint's last motion against the skater
// ahead of it (skater_animation.h joint_led), so it does not trail a joint moving fast against the skater by a
// frame. 0: where the joint was read.
struct Attach {
    std::uint64_t player{};
    std::uint16_t joint{};
    bool upright{};
    bool turn{true};
    float ground{};
    float lead{};
};
// The client physics world, as the runtime gives it (Extension/Objects/ParkEditor/world_pick.cpp;
// Engine/Game/Build/20260929/physics_bodies.h): a body is {world, index | generation << 32}. A
// world object made not `solid` has its bodies ghosted (skaters go through them), found in its
// entity, a few levels down, as the world followed by a body the world says is valid, or by rays
// into its box, which take only the bodies whose owner is that object (detail::own_body).
using Body = std::array<std::uint64_t, 2>;
struct Physics {
    std::uintptr_t (*world)() noexcept{};
    bool (*valid)(const Body&) noexcept{};
    std::uint32_t (*owner)(const Body&) noexcept{};
    bool (*ghost)(const Body&, bool) noexcept{};
    // The floor's height under `from`, down to `depth` metres below it, ignoring `ignored`.
    std::optional<float> (*floor)(const std::array<float, 3>& from, float depth, const std::vector<Body>& ignored) noexcept{};
    // The body a ray from `from` to `to` meets first, and every body of that body's owner (empty
    // when it has more than `most`: the level's, or another shared owner's).
    std::optional<Body> (*hit)(const std::array<float, 3>& from, const std::array<float, 3>& to) noexcept{};
    std::vector<Body> (*owned)(const Body& body, std::size_t most) noexcept{};
    // The physics component a body's owner keeps, or 0 when it keeps none: an ECS owner keeps an id.
    std::uintptr_t (*component)(const Body& body) noexcept{};
    // Test only (objbody): one of the store's per-body setters by name, on a body.
    bool (*test)(std::string_view name, const Body& body) noexcept{};
};
// Test only: the next client tick runs the named per-body setter on every live object's bodies.
void test_bodies(std::string name);
// A set piece: one of the game's own prefab blueprints (a light rig, a menu's backdrop) made in the
// world at a transform, with everything in it (the CAS character light rig is ten spot lights and
// their aiming; a backdrop its meshes, decals and visual environment). Found 2026-11-16: the game's
// blueprint creation makes a prefab as it makes a world object, into a sublevel of its own, when it
// is handed a creation list and the list is initialized after, as the game's own callers do. The
// game lights its menu's character room with such a rig, made by the menu; a set piece is the same
// rig, with no menu. A piece cannot be moved: one given another transform is made again there.
// At most 8 an owner. Only a SpatialPrefabBlueprint is made (a layer crashed the creation).
// False and why when it cannot be kept.
std::string set_piece(std::string_view owner, std::uint32_t id, std::string asset, const Matrix& matrix);
void remove_piece(std::string_view owner, std::uint32_t id);
// Whether the piece is in the world now.
bool piece_ready(std::string_view owner, std::uint32_t id);
void set_physics(const Physics& physics) noexcept;
// Where a skater's joint is in the world now, or empty (set by the runtime: the local skater's pose
// and the session's drawn poses). `lead`: the Attach's (the local skater's joints only). Called on the
// client thread.
using JointSource = std::optional<Matrix> (*)(std::uint64_t player, std::uint16_t joint, float lead) noexcept;
void set_joint_source(JointSource source) noexcept;

// An object of `owner` (a plugin's id). False and why when it cannot be kept.
std::string set(std::string_view owner, std::uint32_t id, std::string asset, const Matrix& matrix, bool hidden,
                std::optional<Attach> attach = std::nullopt, bool solid = true);
void remove(std::string_view owner, std::uint32_t id);
// One of an object's own shader parameters (entity_parameters.h): what its mesh draws with for that
// key, over its blueprint's materials, that other copies of the blueprint do not share. `value` a
// colour (all three, 0 to 1 or brighter) or a number (value[0]); nullopt lets the key go. Kept until
// let go or the object is removed. The keys an object holds are fixed when its first values reach
// it: a key added or let go after has it made again (out of sight a frame or two), so a plugin gives
// every key it will change at once. At most 16 keys an object; the object must be set first.
// False and why.
std::string set_parameter(std::string_view owner, std::uint32_t id, std::uint64_t key, std::optional<std::array<float, 3>> value, bool colour);
void clear(std::string_view owner);
Status status(std::string_view owner, std::uint32_t id);
// Where an object of the owner was last put in the world, as it is drawn: its matrix (its right, up and forward
// rows, scaled, then its place). None while it is not made, or hidden. An attached object's is where its joint
// carried it on the last client tick.
std::optional<Matrix> placed(std::string_view owner, std::uint32_t id);
// Objects of the owner its world shader follows: their places, as placed() gives them, handed on each tick once the
// objects are moved (followed()), so the shader draws on them where they are drawn. The owner's list replaced; empty
// lets them go.
struct Follow {
    std::uint32_t id{};
    std::size_t at{}; // where in the shader's data (float4s)
};
void follow(std::string_view owner, std::vector<Follow> follows);
struct Followed {
    std::string owner;
    std::size_t at{};
    std::optional<Matrix> matrix; // none while the object is not made, or hidden
};
// Each followed object's place now: after tick(), on the same thread, every tick (64 bytes each: whatever reset the
// shader's data, it is there again the next tick).
std::vector<Followed> followed();
// Every shown object of the owner exists in the world.
bool ready(std::string_view owner);
// The names of the world object blueprints the game has loaded now (what `set` can make), those
// starting with `prefix` (ASCII case ignored), sorted, at most `most`. Read from every asset
// domain's named-asset table, only in an active level; kept for 30 s or until the level changes.
std::vector<std::string> blueprints(std::uintptr_t base, std::string_view prefix, std::size_t most, bool meshes_only = false);
// A world object blueprint's mesh box in its own frame (min, max), when it has a mesh and the mesh
// is loaded; empty for one that shows nothing, or that is not loaded. Answers are kept a few seconds
// and searches are rationed (detail::LookupCache), so a box can outlive its blueprint briefly.
using Box = std::array<std::array<float, 3>, 2>;
std::optional<Box> blueprint_bounds(std::uintptr_t base, std::string_view blueprint);
std::size_t count(std::string_view owner);
// The native entities of every owner's objects in the world now (client thread).
std::vector<std::uintptr_t> live_entities();

// Runtime glue (client_tick.cpp, runtime_init.cpp, native_skater.cpp's destroy hook).
void tick(std::uintptr_t base, std::uintptr_t client, bool ready) noexcept;
void before_level_transition(std::uintptr_t base, unsigned next) noexcept;
void entity_destroyed(std::uintptr_t entity) noexcept;

// (No limit on how many objects an owner, or all of them, may have. There was one until 2026-11-17,
// 512 an owner and 1024 in all: a plugin that draws a canopy in 160 pieces, its own gun and the guns
// of the other players, each some thirty pieces, had to ration them, and Zee had it taken out. What
// is left to stop a plugin filling the world is the game's own memory.)
} // namespace dingosdk::world_entities
