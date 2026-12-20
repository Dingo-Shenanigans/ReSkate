#include "entity_parameters.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/entity_parameters.h"
#include "Engine/Game/Build/20260929/skater_entities.h"
#include "Engine/Game/Build/supported_build.h"
#include <Windows.h>
#include <cstring>
#include <format>
#include <set>
#include <utility>
#include <vector>

namespace dingosdk::world_entities::parameters {
namespace {
constexpr std::uint64_t model_remake_ms = 250; // a static model given another render entity is made again at most this often
namespace p = addr::entity_parameters;
template<class T> T get(std::uintptr_t at) { T v{}; memory::peek(at, v); return v; }

template<std::size_t N> bool same_prefix(std::uintptr_t base, std::uintptr_t rva, const std::array<unsigned char, N>& expected) noexcept {
    std::array<unsigned char, N> actual{};
    return memory::peek_bytes(base + rva, actual.data(), N) && actual == expected;
}

// A mesh component: its vtable, its constructed byte and a render entity's id.
bool mesh_component(std::uintptr_t base, std::uintptr_t at) noexcept {
    return get<std::uintptr_t>(at) == base + p::mesh_component_vtable && get<std::uint8_t>(at + p::mesh_component_constructed) == 1 &&
           get<std::uint32_t>(at + p::mesh_component_render_entity) != 0;
}
// The handle of the render entity of what holds it (held.component): a static model's own, or a mesh component's.
std::size_t handle_offset(const Held& held) noexcept { return held.model ? p::static_model_render_entity : p::mesh_component_render_entity; }
// Whether what holds it still holds a render entity.
bool holds(std::uintptr_t base, const Held& held) noexcept {
    if (!held.component) return false;
    if (!held.model) return mesh_component(base, held.component);
    return get<std::uintptr_t>(held.component) == base + p::static_model_vtable && get<std::uint32_t>(held.component + p::static_model_render_entity) != 0;
}
// The mesh a component's render entity is made from.
std::uintptr_t component_mesh(std::uintptr_t at) noexcept {
    return get<std::uintptr_t>(get<std::uintptr_t>(at + p::mesh_component_data) + p::mesh_data_mesh) & ~p::mesh_data_mesh_flag;
}
// The blueprint's mesh, and the loaded mesh it holds (either may be what the component keeps).
std::array<std::uintptr_t, 2> blueprint_meshes(std::uintptr_t blueprint) noexcept {
    namespace e = addr::skater_entities;
    const auto asset = get<std::uintptr_t>(get<std::uintptr_t>(blueprint + e::object_data_offset) + e::object_data_mesh_offset);
    return {asset, asset ? get<std::uintptr_t>(asset + e::mesh_asset_loaded_offset) : 0};
}
// The entity's mesh component. Not inside the entity (seen in game, 2026-12-17: none in a prop's first 16 KB; its
// components are kept elsewhere): looked for in the entity (its first 16 KB, the pointers in its first 1 KB followed) and
// in what it points to, two pointers down (2 KB, then half a kilobyte each). One is the object's when its owner pointer
// (+0x18, the one its render entity's place is read through) leads back into the entity; else when it is the only one
// made from the blueprint's mesh (every object of that blueprint draws it: two of them are not told apart); else when it
// is the only one found at all. `seen`: what was found, for the log.
std::uintptr_t find_component(std::uintptr_t base, std::uintptr_t entity, std::uintptr_t blueprint, std::string& seen) {
    const auto meshes = blueprint_meshes(blueprint);
    const auto heap = [&](std::uintptr_t v) { return v > 0x10000 && v < 0x7ff000000000 && (v & 7) == 0 && (v < base || v >= base + supported_build::game_image_size); };
    struct Node { std::uintptr_t at; unsigned depth; };
    std::vector<Node> queue{{entity, 0}};
    std::set<std::uintptr_t> looked{entity}, found;
    std::vector<std::uintptr_t> words;
    std::uintptr_t owned{}, meshed{}, only{};
    std::size_t meshed_count{};
    // (At most 768 places looked in: those queued once that many are not, the ones queued before them still are.)
    for (std::size_t next = 0; next < queue.size(); ++next) {
        const auto [node, depth] = queue[next];
        const std::size_t count = depth == 0 ? 0x800 : depth == 1 ? 0x100 : 0x40;
        words.assign(count, 0);
        std::size_t readable = 0;
        for (; readable < count; readable += 0x40)
            if (!memory::peek_bytes(node + readable * 8, words.data() + readable, 0x40 * 8)) break;
        for (std::size_t i = 0; i < readable; ++i) {
            const auto v = words[i];
            if (v == base + p::mesh_component_vtable) {
                const auto at = node + i * 8;
                if (!mesh_component(base, at) || !found.insert(at).second) continue;
                const auto mesh = component_mesh(at);
                const auto owner = get<std::uintptr_t>(at + p::mesh_component_owner);
                const bool by_mesh = mesh && (mesh == meshes[0] || mesh == meshes[1]);
                const bool by_owner = (owner >= entity && owner < entity + 0x4000) || get<std::uintptr_t>(owner) == entity;
                if (seen.size() < 600)
                    seen += std::format("{:#x} (depth {}, +{:#x}: mesh {:#x}, owner {:#x}{}); ", at, depth, at - node, mesh, owner,
                                        by_mesh ? ", the blueprint's mesh" : by_owner ? ", the entity's" : "");
                if (by_owner && !owned) owned = at;
                if (by_mesh && !meshed_count++) meshed = at;
                only = at;
                continue;
            }
            if (depth < 2 && (depth == 0 ? i < 0x80 : true) && queue.size() < 768 && heap(v) && looked.insert(v).second) queue.push_back({v, depth + 1});
        }
    }
    if (seen.size() < 600) seen += std::format("the blueprint's mesh {:#x} / {:#x}; {} places looked in", meshes[0], meshes[1], looked.size());
    if (owned) return owned;
    if (meshed_count == 1) return meshed;
    return found.size() == 1 ? only : 0;
}
// What vtables of the game's are in the entity's first 4 KB, for the log when no mesh is found.
std::string vtables_in(std::uintptr_t base, std::uintptr_t entity) {
    std::array<std::uintptr_t, 0x200> words{};
    if (!memory::peek(entity, words)) return "unreadable";
    std::string out;
    std::set<std::uintptr_t> seen;
    for (std::size_t i = 0; i < words.size() && seen.size() < 24; ++i) {
        const auto v = words[i];
        if (v < base + p::vtables_from || v >= base + p::vtables_to || !seen.insert(v).second) continue;
        out += std::format("+{:#x}={:#x} ", i * 8, v - base);
    }
    return out.empty() ? "none" : out;
}

struct ArenaContext {
    void* slot;
    std::uint32_t flags;
};
struct Arena {
    std::uintptr_t take, context, next, end, grow;
};
// The block's space: room for 16 keys many times over (the game's own take gives nothing more).
struct alignas(16) Space {
    alignas(16) std::array<std::uint64_t, 2> slot{};
    alignas(16) std::array<unsigned char, 0x2000> data{};
};

using Begin = void(__fastcall*)(std::uintptr_t* out, Arena* arena, std::uint32_t keys);
using Insert = void(__fastcall*)(std::uintptr_t* out, std::uint64_t key, const float* value);
using Finish = void(__fastcall*)(std::uintptr_t* out, std::uintptr_t* block, std::uintptr_t arena);
using Create = std::uintptr_t(__fastcall*)(std::uintptr_t service, void* handle, std::uintptr_t block, std::uint32_t, std::uint64_t, std::uint8_t, std::uint8_t);
using Assign = void(__fastcall*)(void* handle, std::uintptr_t from);
using Release = void(__fastcall*)(void* handle);
using Lookup = std::uintptr_t(__fastcall*)(std::uintptr_t service, std::uint32_t id);
using Write = void(__fastcall*)(std::uintptr_t state, std::uintptr_t block);
using Attach = void(__fastcall*)(void* render, void* state, std::uint32_t priority, std::uint8_t layer, std::uint64_t, std::uint32_t);
using Remove = void(__fastcall*)(std::uintptr_t service, std::uint32_t render, const void* state, bool only_held);

// The block of `values` in `space` (0: it did not fit). No C++ objects here: the calls are guarded.
std::uintptr_t build(std::uintptr_t base, const std::uint64_t* keys, const float (*values)[4], std::uint32_t count, Space& space, ArenaContext& context,
                     Arena& arena) {
    context = {space.slot.data(), p::arena_flags};
    arena = {base + p::arena_take, reinterpret_cast<std::uintptr_t>(&context), reinterpret_cast<std::uintptr_t>(space.data.data()),
             reinterpret_cast<std::uintptr_t>(space.data.data() + space.data.size()), p::arena_grow};
    std::uintptr_t out[4]{};
    // Its key table is hashed by a mask of its size: a power of two, room for the most keys at half full.
    reinterpret_cast<Begin>(base + p::block_begin)(out, &arena, static_cast<std::uint32_t>(2 * most));
    for (std::uint32_t i = 0; i < count; ++i) {
        auto* a = reinterpret_cast<Arena*>(out[0]);
        // (A value is 16 bytes, 16-aligned, to the game's insert.)
        if (a) a->next = (a->next + 15) & ~static_cast<decltype(a->next)>(15);
        if (!a || a->next + 16 > a->end) return 0;
        auto* slot = reinterpret_cast<float*>(a->next);
        a->next += 16;
        std::memcpy(slot, values[i], 16);
        reinterpret_cast<Insert>(base + p::block_insert)(out, keys[i], slot);
    }
    std::uintptr_t block{};
    reinterpret_cast<Finish>(base + p::block_finish)(out, &block, out[0]);
    return block;
}
// A new state of `values`, its handle in `state`, attached to the render entity whose handle is at `render`. False: the
// block did not fit. (Guarded by its callers, who let go of what a fault leaves in `made`.)
bool attach_new(std::uintptr_t base, std::uintptr_t service, std::uintptr_t render, std::uint64_t* made, std::uint64_t* state, const std::uint64_t* keys,
                const float (*values)[4], std::uint32_t count) {
    Space space;
    ArenaContext context{};
    Arena arena{};
    const auto block = build(base, keys, values, count, space, context, arena);
    if (!block) return false;
    const auto handle = reinterpret_cast<Create>(base + p::state_create)(service, made, block, 0, 0, 0, 0);
    reinterpret_cast<Assign>(base + p::handle_assign)(state, handle);
    alignas(16) std::uint64_t done[4]{};
    std::memcpy(done, made, sizeof done);
    std::memset(made, 0, sizeof done); // (let go of once, whatever comes of it)
    reinterpret_cast<Release>(base + p::handle_release)(done);
    reinterpret_cast<Attach>(base + p::render_entity_attach)(reinterpret_cast<void*>(render), state, p::attach_priority, p::attach_layer, 0, 0);
    return true;
}
bool release_guarded(std::uintptr_t base, std::uint64_t* state) noexcept {
    __try {
        reinterpret_cast<Release>(base + p::handle_release)(state);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// 1 done, 0 the block did not fit, -1 a fault.
int attach_guarded(std::uintptr_t base, std::uintptr_t service, std::uintptr_t render, std::uint64_t* state, const std::uint64_t* keys,
                   const float (*values)[4], std::uint32_t count) noexcept {
    alignas(16) std::uint64_t made[4]{};
    __try {
        return attach_new(base, service, render, made, state, keys, values, count) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (made[0]) release_guarded(base, made);
    return -1;
}
int write_guarded(std::uintptr_t base, std::uintptr_t service, const std::uint64_t* state, const std::uint64_t* keys, const float (*values)[4],
                  std::uint32_t count) noexcept {
    __try {
        Space space;
        ArenaContext context{};
        Arena arena{};
        const auto block = build(base, keys, values, count, space, context, arena);
        if (!block) return 0;
        const auto vtable = *reinterpret_cast<const std::uintptr_t*>(service);
        const auto lookup = *reinterpret_cast<const Lookup*>(vtable + p::service_state_slot);
        const auto target = lookup(service, static_cast<std::uint32_t>(state[0]));
        if (!target) return 2;
        reinterpret_cast<Write>(base + p::state_write)(target, block);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
// New values for a static model's render entity (`render` where its id is kept, `id` the one its state went on): a new
// state with them attached, the one in `state` taken off and let go; `state` holds the new one. 1 done, 0 the block did not
// fit, 3 its render entity is another by now, or gone (nothing done), -1 a fault. A fault leaves `state` with one reference
// of its own, the old one or the new, and what is not in it let go of.
int swap_guarded(std::uintptr_t base, std::uintptr_t service, std::uintptr_t renderer, std::uintptr_t render, std::uint32_t id, std::uint64_t* state,
                 const std::uint64_t* keys, const float (*values)[4], std::uint32_t count) noexcept {
    alignas(16) std::uint64_t made[4]{}, fresh[4]{}, old[4]{};
    int result = -1;
    __try {
        if (!id || *reinterpret_cast<const std::uint32_t*>(render) != id) return 3;
        if (!attach_new(base, service, render, made, fresh, keys, values, count)) return 0;
        std::memcpy(old, state, sizeof old);
        std::memcpy(state, fresh, sizeof fresh);
        std::memset(fresh, 0, sizeof fresh);
        reinterpret_cast<Remove>(base + p::render_entity_remove)(renderer, id, old, true);
        result = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (made[0]) release_guarded(base, made);
    if (fresh[0]) release_guarded(base, fresh);
    if (old[0]) release_guarded(base, old);
    return result;
}
// An object of the game's: its vtable in the game's image.
bool object(std::uintptr_t base, std::uintptr_t at) noexcept {
    const auto vtable = at ? get<std::uintptr_t>(at) : 0;
    return vtable >= base && vtable < base + supported_build::game_image_size;
}
} // namespace

bool current(std::uintptr_t base, const Held& held) noexcept {
    if (!held.attached) return true;
    // (A static model with no render entity, out of sight or loading, still counts as held: it is made again only once
    // the game gave it another, never while it has none.)
    if (held.model && get<std::uintptr_t>(held.component) == base + p::static_model_vtable &&
        get<std::uint32_t>(held.component + p::static_model_render_entity) == 0)
        return true;
    return holds(base, held) && get<std::uint32_t>(held.component + handle_offset(held)) == held.render;
}

bool verified(std::uintptr_t base) noexcept {
    static std::uintptr_t checked{};
    static bool ok{};
    if (checked == base) return ok;
    checked = base;
    ok = same_prefix(base, p::block_begin, p::block_begin_prefix) && same_prefix(base, p::block_insert, p::block_insert_prefix) &&
         same_prefix(base, p::block_finish, p::block_finish_prefix) && same_prefix(base, p::arena_take, p::arena_take_prefix) &&
         same_prefix(base, p::state_create, p::state_create_prefix) && same_prefix(base, p::handle_assign, p::handle_assign_prefix) &&
         same_prefix(base, p::handle_release, p::handle_release_prefix) && same_prefix(base, p::state_write, p::state_write_prefix) &&
         same_prefix(base, p::render_entity_attach, p::render_entity_attach_prefix) &&
         same_prefix(base, p::render_entity_remove, p::render_entity_remove_prefix);
    return ok;
}

Result apply(std::uintptr_t base, std::uintptr_t entity, std::uintptr_t blueprint, Held& held, const Values& wanted, std::uint64_t now,
             std::string& why) noexcept {
    try {
        // (Held as wanted: unless the game made its render entity again, which takes no state with it.)
        if (wanted == held.applied) {
            if (current(base, held)) return Result::done;
            return held.model && now - held.attached_at < model_remake_ms ? Result::waiting : Result::remake;
        }
        if (!verified(base)) {
            why = "this game build's parameter calls differ";
            static bool told{};
            if (!std::exchange(told, true)) logging::log(logging::Level::error, logging::Channel::runtime, "World objects: parameters: {}.", why);
            return Result::failed;
        }
        const auto service = get<std::uintptr_t>(base + p::param_service);
        if (!object(base, service)) return Result::waiting;
        // The keys are fixed once attached: other keys, a new object.
        if (held.attached) {
            bool same_keys = wanted.size() == held.applied.size();
            for (auto a = wanted.cbegin(), b = held.applied.cbegin(); same_keys && a != wanted.end(); ++a, ++b) same_keys = a->first == b->first;
            if (!same_keys) return Result::remake;
            if (!current(base, held)) return held.model && now - held.attached_at < model_remake_ms ? Result::waiting : Result::remake;
            // (A static model with no render entity now: nothing to give them to. The game gives it another, and it is made
            // again with them then.)
            if (held.model && !holds(base, held)) return Result::waiting;
        } else {
            if (!held.first) held.first = now;
            if (now < held.next_look) return Result::waiting;
            std::string seen;
            // A world object is a static model: its render entity is its own. Another kind, its mesh component.
            if (get<std::uintptr_t>(entity) == base + p::static_model_vtable) {
                held.component = entity;
                held.model = true;
                if (!holds(base, held)) held.component = 0; // (its render entity not made yet)
            } else if (!holds(base, held)) {
                // (A few searches a tick, each up to 768 places read: many objects given values at once are looked for
                // over a few ticks, not in one.)
                static std::uint64_t search_tick{};
                static unsigned searches{};
                if (now != search_tick) search_tick = now, searches = 0;
                if (++searches > 4) return Result::waiting;
                held.model = false;
                held.component = find_component(base, entity, blueprint, seen);
                if (held.component)
                    logging::log(logging::Level::info, logging::Channel::runtime, "World objects: the mesh for parameters of entity {:#x}: {:#x} ({}).",
                                 entity, held.component, seen);
            }
            if (!held.component) {
                held.next_look = now + 500;
                // (A static model whose render entity is not made yet, out of sight or still loading, is waited for:
                // it makes one itself, and its handle is where it is looked for.)
                if (held.model) return Result::waiting;
                if (now - held.first > 3000 && !held.told) {
                    held.told = true;
                    logging::log(logging::Level::warning, logging::Channel::runtime,
                                 "World objects: no mesh of its blueprint's found for parameters in entity {:#x} (mesh components: {}; vtables: {}).",
                                 entity, seen.empty() ? "none" : seen, vtables_in(base, entity));
                }
                if (now - held.first > 3000) { why = "the object has no mesh found to give parameters to"; return Result::failed; }
                return Result::waiting;
            }
        }
        std::uint64_t keys[most]{};
        float values[most][4]{};
        std::uint32_t count{};
        for (const auto& [key, v] : wanted) {
            if (count == most) break; // (set_parameter keeps no more)
            keys[count] = key;
            for (std::size_t i = 0; i < 4; ++i) values[count][i] = !v.colour ? v.value[0] : i < 3 ? v.value[i] : 1.f;
            ++count;
        }
        const auto render = held.component + handle_offset(held);
        // (The one a state is put on and taken off by: the game's own attach reads the same pointer.)
        const auto renderer = get<std::uintptr_t>(base + p::render_service);
        if ((!held.attached || held.model) && !object(base, renderer)) return Result::waiting;
        int result{};
        if (!held.attached) {
            result = attach_guarded(base, service, render, held.state.data(), keys, values, count);
            if (result == 1) {
                held.attached = true;
                held.attached_at = now;
                held.render = get<std::uint32_t>(render);
                logging::log(logging::Level::info, logging::Channel::runtime, "World objects: {} parameter(s) attached to entity {:#x} (mesh {:#x}).",
                             count, entity, held.component);
            }
        } else if (held.model) {
            // (Its render entity reads its states only when they change: Engine's entity_parameters.h.)
            result = swap_guarded(base, service, renderer, render, held.render, held.state.data(), keys, values, count);
            if (result == 3) return Result::waiting; // (made again with them on a later tick, as above)
        } else {
            result = write_guarded(base, service, held.state.data(), keys, values, count);
        }
        if (result == 1) { held.applied = wanted; return Result::done; }
        why = result == 0   ? "the parameters could not be built"
              : result == 2 ? "the object's parameter state is gone"
                            : "the game refused the parameters (a fault was caught)";
        logging::log(logging::Level::error, logging::Channel::runtime, "World objects: parameters on entity {:#x}: {}.", entity, why);
        return Result::failed;
    } catch (...) {
        why = "parameters failed";
        return Result::failed;
    }
}

void release(std::uintptr_t base, Held& held) noexcept {
    // (Whatever the state holds: an attach that failed after the state was assigned holds it unattached.)
    if (held.state[0]) release_guarded(base, held.state.data());
    held = {};
}
} // namespace dingosdk::world_entities::parameters
