#include "owned_bodies.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/image_identity.h"
#include "Engine/Game/Build/20260929/body_motion.h"
#include "Engine/Game/Build/20260929/collision_copy.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/no_bail.h"
#include "Engine/Game/Build/20260929/park_editor.h"
#include "Engine/Game/Build/20260929/physics_bodies.h"
#include "Engine/Game/Build/20260929/remote_collision.h"
#include "Engine/Game/Build/20260929/rigid_bodies.h"
#include "Engine/Game/Build/20260929/skater_state.h"
#include "Engine/Game/World/body_hit_identity.h"
#include "Engine/Game/World/body_contact_read.h"
#include "Engine/Game/World/body_shape_categories.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Skater/no_bail.h"
#include "Extension/World/guarded_bodies.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Objects/ParkEditor/park_editor_surface.h"
#include <Windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <format>

namespace dingosdk::owned_bodies {
namespace {
using namespace owned_body;
namespace r = addr::rigid_bodies;
namespace pb = addr::physics_bodies;
namespace c = addr::remote_collision;
namespace e = addr::engine;
namespace k = addr::skater_state;
using V4 = std::array<float, 4>;
using NativeHandle = body_hit_identity::NativeHandle;
static_assert(sizeof(NativeHandle) == 16);
using World = std::uintptr_t (*)(std::uintptr_t);
using Allocate = NativeHandle* (*)(std::uintptr_t, NativeHandle*);
using CapsuleCall = NativeHandle* (*)(std::uintptr_t, NativeHandle*, const NativeHandle*, const float*, const float*, float);
using SetInt = void (*)(NativeHandle*, int);
using SetFloat = void (*)(NativeHandle*, float);
using Touch = void (*)(NativeHandle*);
using SetMask = void (*)(NativeHandle*, const std::uint32_t*);
using SetOwner = void (*)(NativeHandle*, const NativeHandle*);
using SetVector = void (*)(NativeHandle*, const float*);
using Valid = bool (*)(const NativeHandle*);
using Synchronize = std::uintptr_t (*)(NativeHandle*, std::uintptr_t);
struct Api {
    std::uintptr_t base{};
    World world{};
    Allocate allocate{};
    CapsuleCall capsule{};
    SetInt motion{};
    SetFloat inverse_mass{};
    Touch clear{}, wake{};
    SetMask categories{}, collides{};
    SetOwner owner{};
    SetVector com{}, transform{}, linear{}, angular{}, force{}, torque{}, inertia{}, clear_force{}, clear_torque{};
    Valid body_valid{}, shape_valid{};
};
struct Watch { std::uintptr_t address{}; std::size_t size{}; std::array<unsigned char, 16> bytes{}; };
// capture() lists the board's bodies, then the skeleton's from this one, as noclip does.
constexpr std::size_t first_rig_wrapper = 1, wrapper_count = 32;
static_assert(wrapper_count > k::board_body_count && wrapper_count - k::board_body_count + first_rig_wrapper <= k::rig_body_count);
struct Anchor {
    std::uintptr_t client{}, context{}, entity{}, core{}, skater_context{}, rig{}, world{}, state{};
    std::array<Watch, 128> watches{};
    std::size_t count{};
    std::array<std::uintptr_t, wrapper_count> wrappers{};
    bool same(const Anchor& b) const noexcept {
        return client == b.client && context == b.context && entity == b.entity && core == b.core &&
            skater_context == b.skater_context && rig == b.rig && world == b.world && state == b.state;
    }
};
struct Clock {
    SRWLOCK lock = SRWLOCK_INIT;
    std::atomic<std::uint64_t> sequence{};
    NoBailSkater owner{};
    std::uintptr_t game_context{}, world{}, state{};
    std::uint64_t serial{}, observed{};
    double time{};
    float seconds{};
};
struct Slot {
    std::uint64_t owner{};
    Handle handle{};
    Definition definition{};
    Anchor anchor{};
    NativeHandle body{};
    std::array<NativeHandle, maximum_capsules> shapes{};
    std::size_t made{};
    bool attempted{}, body_observed{}, active{}, retained{}, quarantined{}, creation_failed{};
    // A setter that failed or ran unqualified bars re-activation for good. quarantined alone
    // cannot say so: the next clean park recomputes it from the allocation.
    bool reuse_barred{};
    // The world generation the body was last activated in, and the one it was cleanly parked
    // in (0 when that park cannot be re-activated), with the step clock's sequence at the park.
    std::uint64_t active_world{}, parked_world{}, parked_serial{};
    AllocationProgress allocation{};
    Sample latest{};
    Mailbox mailbox{};
};
struct Service {
    SRWLOCK lock = SRWLOCK_INIT;
    Api api{};
    std::array<Slot, retained_capacity> slots{};
    std::atomic<Synchronize> original{};
    std::atomic<bool> hooked{};
    bool hook_attempted{}, initialization_requested{};
    std::uintptr_t base{}, client{}, world{}, state{}, context{};
    DWORD thread{};
    bool eligible{};
    std::uint64_t generation{}, world_generation{}, tick_at{}, command_sequence{};
};
// Static fixed storage exists before any hook can run. Physics callbacks never construct
// a function-local singleton, allocate, format text, call Lua or wait for a lock.
Service service;
Clock clock_feed;
// The physics-step listener reads its world through this reader, published by initialize()
// once the reader's bytes have been compared.
std::atomic<World> clock_world{};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
struct LastError { DWORD value = GetLastError(); ~LastError() { SetLastError(value); } };
struct Locked { SRWLOCK& lock; explicit Locked(SRWLOCK& value) : lock(value) { AcquireSRWLockExclusive(&lock); } ~Locked() { ReleaseSRWLockExclusive(&lock); } };
template<class T> bool peek(std::uintptr_t at, T& value) noexcept { return memory::peek_bytes(at, &value, sizeof(value)); }
bool pointer(std::uintptr_t p) noexcept { return p >= 0x10000 && p < memory::highest_user_address - 0x20000; }
bool watched(const Anchor& a) noexcept {
    if (!a.count || a.count > a.watches.size()) return false;
    for (std::size_t i = 0; i < a.count; ++i) {
        const auto& w = a.watches[i];
        std::array<unsigned char, 16> bytes{};
        if (!w.size || w.size > bytes.size() || !memory::peek_bytes(w.address, bytes.data(), w.size) || bytes != w.bytes) return false;
    }
    return true;
}
struct ReadFailure {};
struct Reader {
    Anchor& anchor;
    template<class T> T get(std::uintptr_t at) {
        static_assert(sizeof(T) <= 16);
        T value{};
        if (!pointer(at) || !peek(at, value) || anchor.count == anchor.watches.size()) throw ReadFailure{};
        auto& watch = anchor.watches[anchor.count++];
        watch.address = at;
        watch.size = sizeof(T);
        std::memcpy(watch.bytes.data(), &value, sizeof(T));
        return value;
    }
    std::uintptr_t ptr(std::uintptr_t at) { return get<std::uintptr_t>(at); }
};
void require(bool value) { if (!value) throw ReadFailure{}; }
bool native_world(World call, std::uintptr_t context, std::uintptr_t& out) noexcept {
    __try { out = call(context); return pointer(out); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool valid_handle(Valid call, const NativeHandle& h) noexcept {
    __try { return pointer(h.world) && h.index != 0xffffffffU && call(&h); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool allocate(const Api& a, std::uintptr_t world, NativeHandle& out) noexcept {
    __try { return a.allocate(world, &out) == &out && out.world == world && valid_handle(a.body_valid, out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool set_int(SetInt call, NativeHandle& h, int value) noexcept {
    __try { call(&h, value); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool scalar(SetFloat call, NativeHandle& h, float value) noexcept {
    __try { call(&h, value); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool vector(SetVector call, NativeHandle& h, const float* value) noexcept {
    __try { call(&h, value); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool touch(Touch call, NativeHandle& h) noexcept {
    __try { call(&h); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool mask(SetMask call, NativeHandle& h, std::uint32_t value) noexcept {
    __try { call(&h, &value); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool clear_owner(SetOwner call, NativeHandle& h) noexcept {
    __try { const NativeHandle none{h.world, 0xffffffffU, 0}; call(&h, &none); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool capsule(const Api& a, Slot& slot, std::size_t index) noexcept {
    const auto& definition = slot.definition.capsules[index];
    alignas(16) const V4 bottom{definition.a[0], definition.a[1], definition.a[2], 0};
    alignas(16) const V4 top{definition.b[0], definition.b[1], definition.b[2], 0};
    __try {
        auto& shape = slot.shapes[index];
        return a.capsule(slot.anchor.world, &shape, &slot.body, bottom.data(), top.data(), definition.radius) == &shape &&
            shape.world == slot.anchor.world && valid_handle(a.shape_valid, shape);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool matches(std::uintptr_t base, const game::build::Fingerprint& f) noexcept {
    std::array<unsigned char, 32> actual{};
    return memory::peek_bytes(base + f.rva, actual.data(), actual.size()) && actual == f.bytes;
}
bool resolve(std::uintptr_t base, Api& a) noexcept {
    if (!supported_build::running_image_matches(base)) return false;
    for (const auto* f : {&c::physics_world, &c::allocate_body, &c::create_capsule, &c::set_motion_type,
        &c::set_body_980, &c::clear_body_aa0, &c::set_categories, &c::set_collides_with, &c::set_shape_owner,
        &c::set_center_of_mass, &c::set_transform, &c::set_linear_velocity, &c::set_angular_velocity,
        &c::wake_body, &c::body_valid, &c::shape_valid, &r::linear_force, &r::angular_torque,
        &r::set_inertia_ratio, &r::overwrite_force, &r::overwrite_torque, &r::synchronizer}) if (!matches(base, *f)) return false;
    a.base = base;
    a.world = reinterpret_cast<World>(base + c::physics_world.rva);
    a.allocate = reinterpret_cast<Allocate>(base + c::allocate_body.rva);
    a.capsule = reinterpret_cast<CapsuleCall>(base + c::create_capsule.rva);
    a.motion = reinterpret_cast<SetInt>(base + c::set_motion_type.rva);
    a.inverse_mass = reinterpret_cast<SetFloat>(base + c::set_body_980.rva);
    a.clear = reinterpret_cast<Touch>(base + c::clear_body_aa0.rva);
    a.wake = reinterpret_cast<Touch>(base + c::wake_body.rva);
    a.categories = reinterpret_cast<SetMask>(base + c::set_categories.rva);
    a.collides = reinterpret_cast<SetMask>(base + c::set_collides_with.rva);
    a.owner = reinterpret_cast<SetOwner>(base + c::set_shape_owner.rva);
    a.com = reinterpret_cast<SetVector>(base + c::set_center_of_mass.rva);
    a.transform = reinterpret_cast<SetVector>(base + c::set_transform.rva);
    a.linear = reinterpret_cast<SetVector>(base + c::set_linear_velocity.rva);
    a.angular = reinterpret_cast<SetVector>(base + c::set_angular_velocity.rva);
    a.force = reinterpret_cast<SetVector>(base + r::linear_force.rva);
    a.torque = reinterpret_cast<SetVector>(base + r::angular_torque.rva);
    a.inertia = reinterpret_cast<SetVector>(base + r::set_inertia_ratio.rva);
    a.clear_force = reinterpret_cast<SetVector>(base + r::overwrite_force.rva);
    a.clear_torque = reinterpret_cast<SetVector>(base + r::overwrite_torque.rva);
    a.body_valid = reinterpret_cast<Valid>(base + c::body_valid.rva);
    a.shape_valid = reinterpret_cast<Valid>(base + c::shape_valid.rva);
    return true;
}
bool client_context(const Anchor& a) noexcept {
    std::uint32_t index{}, phase{};
    std::uintptr_t tls{}, current{}, context{};
    std::uint8_t active{};
    return peek(a.client + r::client_context, context) && context == a.context &&
        peek(a.client + r::client_phase, phase) && (phase == 13 || phase == 21) &&
        peek(service.base + e::tls_index, index) && index <= 4095 &&
        peek(static_cast<std::uintptr_t>(__readgsqword(0x58)) + std::uintptr_t{index} * sizeof(std::uintptr_t), tls) && pointer(tls) &&
        peek(tls + r::tls_active, active) && active && peek(tls + r::tls_context, current) && current == a.context;
}
bool capture(Anchor& a) noexcept {
    try {
        a = {};
        a.client = service.client;
        Reader reader{a};
        const auto ptr = [&](std::uintptr_t at) { return reader.ptr(at); };
        const auto u32 = [&](std::uintptr_t at) { return reader.get<std::uint32_t>(at); };
        const auto u8 = [&](std::uintptr_t at) { return reader.get<std::uint8_t>(at); };
        require(ptr(a.client) == service.base + e::client_vtable);
        a.context = ptr(a.client + r::client_context);
        const auto phase = u32(a.client + r::client_phase);
        require(phase == 13 || phase == 21);
        const auto offset = u32(service.base + e::context_player_manager_offset);
        require(offset <= 0x1000000);
        const auto manager = ptr(a.context + offset);
        require(ptr(manager) == service.base + e::local_player_manager_vtable);
        const auto begin = ptr(manager + r::player_begin), end = ptr(manager + r::player_end);
        require(pointer(begin) && end == begin + sizeof(std::uintptr_t));
        const auto player = ptr(begin);
        require(ptr(player) == service.base + e::local_player_vtable && ptr(player + r::player_context) == a.context &&
            u8(player + r::player_local) == 1 && u8(player + r::player_remote) == 0);
        a.entity = ptr(player + r::player_entity);
        const auto handle = ptr(player + r::player_handle);
        require(ptr(a.entity) == service.base + e::skater_entity_vtable && ptr(a.entity + r::entity_context) == a.context &&
            ptr(a.entity + r::entity_player) == player && ptr(handle) == a.entity + r::entity_handle_target && u8(a.entity + r::entity_teleport) == 0);
        const auto collection = ptr(a.entity + r::entity_collection), component = ptr(a.entity + r::entity_component);
        require(ptr(collection) == a.entity && ptr(component) == service.base + e::skater_component_vtable && ptr(component + r::component_collection) == collection);
        a.core = ptr(component + r::component_core);
        a.skater_context = ptr(a.core + r::core_context);
        a.rig = ptr(a.core + r::core_rig);
        require(ptr(a.core) == service.base + addr::no_bail::bail_core_vtable && ptr(a.rig) == a.skater_context && ptr(a.rig + r::rig_core) == a.core);
        const auto board = ptr(ptr(a.core + k::board_holder_offset) + k::board_physics_offset), rig = ptr(a.rig + k::rig_physics_offset);
        require(ptr(board) == service.base + k::board_physics_vtable && ptr(rig) == service.base + k::rig_physics_vtable);
        const auto board_parts = ptr(board + k::physics_bodies_offset), rig_parts = ptr(rig + k::physics_bodies_offset);
        require(u32(board_parts) == k::board_body_count && u32(rig_parts) == k::rig_body_count);
        // The wrappers a pending command may be produced on: the same 32 bodies noclip drives
        // (client_source_spawn_internal.h's parts), the board's 9 and then the skeleton's velocity
        // parts 1 to 23, and the list the in-game runs used. The skeleton's body 0 and bodies 24
        // and 25 are not in it. A command is produced once, at the first listed wrapper the
        // synchronizer meets in the step after the command's epoch, so the list needs wrappers
        // that are synchronized every step, not every body.
        for (std::size_t i = 0; i < a.wrappers.size(); ++i) {
            const bool on_board = i < k::board_body_count;
            const auto part = on_board ? board_parts + i * k::physics_body_size :
                rig_parts + (i - k::board_body_count + first_rig_wrapper) * k::physics_body_size;
            require(ptr(part + k::body_owner_offset) == (on_board ? board : rig));
            a.wrappers[i] = part + k::body_owner_offset;
        }
        require(client_context(a) && native_world(service.api.world, a.context, a.world));
        require(peek(a.world + pb::store_offset, a.state) && pointer(a.state));
        return watched(a) && client_context(a);
    } catch (...) { return false; }
}
void physics_step(const NoBailSkater& owner, float seconds, bool) noexcept {
    const auto sequence = clock_feed.sequence.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::uintptr_t context{}, world{}, state{};
    const auto world_call = clock_world.load(std::memory_order_acquire);
    if (!world_call || !calibrated(seconds) || !peek(owner.entity + r::entity_context, context) || !pointer(context) ||
        !native_world(world_call, context, world) || !peek(world + pb::store_offset, state) || !pointer(state) ||
        !TryAcquireSRWLockExclusive(&clock_feed.lock)) return;
    auto& f = clock_feed;
    if (f.owner.entity != owner.entity || f.owner.core != owner.core || f.owner.context != owner.context || f.owner.rig != owner.rig ||
        f.game_context != context || f.world != world || f.state != state) f.time = 0;
    f.owner = owner;
    f.serial = sequence;
    f.time += seconds;
    f.seconds = seconds;
    f.observed = GetTickCount64();
    f.game_context = context;
    f.world = world;
    f.state = state;
    ReleaseSRWLockExclusive(&f.lock);
}
bool clock(const Anchor& a, Epoch& epoch) noexcept {
    if (!TryAcquireSRWLockShared(&clock_feed.lock)) return false;
    const auto& f = clock_feed;
    const bool ok = f.owner.base == service.base && f.owner.entity == a.entity && f.owner.core == a.core &&
        f.owner.context == a.skater_context && f.owner.rig == a.rig && f.game_context == a.context && f.world == a.world && f.state == a.state &&
        f.serial && f.serial == f.sequence.load(std::memory_order_acquire) && GetTickCount64() - f.observed < 250 &&
        calibrated(f.seconds) && std::isfinite(f.time);
    if (ok) { epoch.serial = f.serial; epoch.time = f.time; epoch.seconds = f.seconds; }
    ReleaseSRWLockShared(&clock_feed.lock);
    float h{};
    return ok && peek(a.skater_context + r::context_seconds, h) && calibrated(h);
}
bool allocated(std::uintptr_t state, std::uint32_t index, bool dynamic = false) noexcept {
    std::uint32_t capacity{}, again{}, bits{}, check_bits{}, dynamic_bits{}, dynamic_check{};
    std::uintptr_t source{}, check{}, dynamics{}, dynamics_again{};
    const auto word = std::uintptr_t{index >> 5} * sizeof(std::uint32_t);
    const auto bit = 1U << (index & 31U);
    if (!peek(state + r::body_capacity, capacity) || !capacity || capacity > 1048576 || index >= capacity ||
        !peek(state + r::allocated_bits, source) || !pointer(source) || !peek(source + word, bits) || !(bits & bit)) return false;
    if (dynamic && (!peek(state + r::dynamic_bits, dynamics) || !pointer(dynamics) || !peek(dynamics + word, dynamic_bits) || !(dynamic_bits & bit))) return false;
    return peek(state + r::body_capacity, again) && again == capacity && peek(state + r::allocated_bits, check) && check == source &&
        peek(source + word, check_bits) && check_bits == bits && (!dynamic || (peek(state + r::dynamic_bits, dynamics_again) &&
        dynamics_again == dynamics && peek(dynamics + word, dynamic_check) && dynamic_check == dynamic_bits));
}
bool anchor_current(const Anchor& a) noexcept {
    std::uintptr_t world{}, state{};
    return watched(a) && client_context(a) && native_world(service.api.world, a.context, world) && world == a.world &&
        peek(world + pb::store_offset, state) && state == a.state && watched(a);
}
bool body_current(const Slot& s, bool dynamic = false) noexcept {
    return s.body_observed && anchor_current(s.anchor) && s.body.world == s.anchor.world && allocated(s.anchor.state, s.body.index, dynamic) &&
        valid_handle(service.api.body_valid, s.body) && anchor_current(s.anchor) && allocated(s.anchor.state, s.body.index, dynamic);
}
bool array4(std::uintptr_t state, std::uintptr_t offset, std::uint32_t index, V4& value, std::uintptr_t& source) noexcept {
    std::uintptr_t check{};
    if (!peek(state + offset, source) || !pointer(source) || !peek(source + std::uintptr_t{index} * sizeof(V4), value) ||
        !peek(state + offset, check) || check != source) return false;
    for (float v : value) if (!std::isfinite(v) || std::abs(v) > 1000000) return false;
    return true;
}
bool configured(const Slot& s) noexcept {
    const auto& d = s.definition;
    V4 ratio{}, again{};
    std::uintptr_t source{}, source_again{}, masses{}, masses_again{};
    float inverse{}, inverse_again{};
    const V4 expected{d.mass / d.inertia[0], d.mass / d.inertia[1], d.mass / d.inertia[2], 0};
    return array4(s.anchor.state, r::inertia_ratio_array, s.body.index, ratio, source) && ratio == expected &&
        peek(s.anchor.state + r::inverse_mass_array, masses) && pointer(masses) && peek(masses + std::uintptr_t{s.body.index} * 4, inverse) && inverse == 1.f / d.mass &&
        array4(s.anchor.state, r::inertia_ratio_array, s.body.index, again, source_again) && source == source_again && ratio == again &&
        peek(s.anchor.state + r::inverse_mass_array, masses_again) && masses_again == masses &&
        peek(masses + std::uintptr_t{s.body.index} * 4, inverse_again) && inverse_again == inverse;
}
// The collides-with mask of a preset, and 0 for any value that is not one, which valid() has
// already refused. A body's own mask is its slot's preset's; 0 is a parked or not yet armed shape.
std::uint32_t collision_mask(CollisionPreset preset) noexcept {
    switch (preset) {
    case CollisionPreset::world: return r::safe_world_collisions;
    case CollisionPreset::camera: return r::camera_solid_collisions;
    }
    return 0;
}
std::uint32_t collision_mask(const Slot& s) noexcept { return collision_mask(s.definition.collision); }

// A shape can have a zero mask during setup or parking. arm() must see the requested
// mask even before it marks the slot active.
enum class ShapeCheck { handle_only, allow_zero, armed };
bool shape_current(const Slot& s, std::size_t i, ShapeCheck check = ShapeCheck::armed) noexcept {
    if (i >= s.made || !body_current(s) || s.shapes[i].world != s.anchor.world || !valid_handle(service.api.shape_valid, s.shapes[i])) return false;
    if (check == ShapeCheck::handle_only) return anchor_current(s.anchor);
    std::uintptr_t owners{}, categories{}, with{};
    std::uint32_t owner{}, category{}, collides{};
    const auto offset = std::uintptr_t{s.shapes[i].index} * 4;
    return peek(s.anchor.state + pb::body_owner_offset, owners) && pointer(owners) && peek(owners + offset, owner) &&
        owner == r::unassigned_shape_owner &&
        peek(s.anchor.state + r::shape_categories, categories) && pointer(categories) && peek(categories + offset, category) && category == r::safe_categories &&
        peek(s.anchor.state + r::shape_collides, with) && pointer(with) && peek(with + offset, collides) &&
        (collides == 0 ? check == ShapeCheck::allow_zero : collides == collision_mask(s)) && body_current(s);
}
bool shapes_current(const Slot& s, ShapeCheck check) noexcept {
    for (std::size_t i = 0; i < s.made; ++i) if (!shape_current(s, i, check)) return false;
    return true;
}
bool pool_current(const Slot& s, bool dynamic = false) noexcept {
    if (!body_current(s, dynamic) || s.made != s.definition.count || !configured(s)) return false;
    const auto check = dynamic || s.active ? ShapeCheck::armed : ShapeCheck::allow_zero;
    return shapes_current(s, check) && body_current(s, dynamic);
}
bool producer_owner(const Slot& s, const NativeHandle& incoming) noexcept {
    if (!pool_current(s, true) || incoming.world != s.anchor.world || !allocated(s.anchor.state, incoming.index) || !valid_handle(service.api.body_valid, incoming)) return false;
    return pool_current(s, true) && allocated(s.anchor.state, incoming.index) && valid_handle(service.api.body_valid, incoming);
}
bool pending_zero(const Slot& s) noexcept {
    V4 force{}, torque{};
    std::uintptr_t a{}, b{};
    return array4(s.anchor.state, r::pending_force, s.body.index, force, a) && force == V4{} &&
        array4(s.anchor.state, r::pending_torque, s.body.index, torque, b) && torque == V4{};
}
bool park(Slot& s) noexcept {
    s.mailbox.cancel();
    if (!body_current(s)) return false;
    for (std::size_t i = 0; i < s.made; ++i)
        if (!shape_current(s, i, ShapeCheck::allow_zero) || !mask(service.api.categories, s.shapes[i], 0) ||
            !shape_current(s, i, ShapeCheck::allow_zero) || !mask(service.api.collides, s.shapes[i], 0) ||
            !shape_current(s, i, ShapeCheck::allow_zero)) return false;
    for (std::size_t i = 0; i < s.made; ++i) {
        std::uintptr_t categories{}, with{};
        std::uint32_t category{}, collides{};
        const auto offset = std::uintptr_t{s.shapes[i].index} * 4;
        if (!body_current(s) || !peek(s.anchor.state + r::shape_categories, categories) || !pointer(categories) ||
            !peek(categories + offset, category) || category != 0 || !peek(s.anchor.state + r::shape_collides, with) || !pointer(with) ||
            !peek(with + offset, collides) || collides != 0 || !shape_current(s, i, ShapeCheck::allow_zero)) return false;
    }
    alignas(16) const V4 zero{};
    if (allocated(s.anchor.state, s.body.index, true) && (!vector(service.api.clear_force, s.body, zero.data()) || !body_current(s) ||
        !vector(service.api.clear_torque, s.body, zero.data()) || !body_current(s))) return false;
    return pending_zero(s) && vector(service.api.linear, s.body, zero.data()) && body_current(s) &&
        vector(service.api.angular, s.body, zero.data()) && body_current(s) && set_int(service.api.motion, s.body, 2) && body_current(s) && pending_zero(s);
}
// The one body that carries the local skater, if any (followed_rig is non-zero). It is written
// under the exclusive service.lock, and the motion callback reads it under a shared try, so no
// claim on the skater is needed: every end goes through end_follow() under the exclusive lock (a
// retired body, stop_follow, a refused call, follow_check or the lease), and the target the
// callback fills is a copy on its own stack. Only the client thread writes the deadline, which a
// renewal moves under the shared lock.
struct Follow {
    std::uint64_t owner{};
    Handle handle{};
    std::size_t slot{};
    body_follow::Attachment attachment{};
    std::atomic<std::uint64_t> deadline{};
};
// Why a follow ended, kept per slot until its owner's next call for that handle reports it, so
// one owner's end is never overwritten by another's before it is read.
struct Ended { std::uint64_t owner{}; Handle handle{}; body_follow::Reason reason{}; };
Follow follow_record;
std::array<Ended, retained_capacity> follow_ended{};
std::atomic<std::uint64_t> follow_steps{}, follow_skipped{}, follow_ends{};
// The running counts as they stood when the last follow ended, for follow_stats(): a start in the
// same tick zeroes the running ones before the client tick logs the end.
std::atomic<std::uint64_t> follow_ended_steps{}, follow_ended_skipped{};
std::atomic<body_follow::Reason> follow_last_reason{};
// Set by the motion callback when it sees the followed skater's teleport byte. The callback only
// skips; the client thread ends the follow on its next check, because a teleport may be over
// before the next tick's capture() would have seen it.
std::atomic<bool> follow_teleport_seen{};
// Locked's shared form. Without wait it only tries, for the motion callback, which never blocks.
struct SharedLock {
    SRWLOCK& lock;
    bool held{};
    SharedLock(SRWLOCK& value, bool wait) noexcept : lock(value) {
        if (wait) AcquireSRWLockShared(&lock);
        held = wait || TryAcquireSRWLockShared(&lock) != 0;
    }
    ~SharedLock() { if (held) ReleaseSRWLockShared(&lock); }
};
// Caller holds service.lock exclusively. report leaves why for the owner's next call; an end the
// caller is told about at once, or one the owner asked for, leaves nothing.
void end_follow(body_follow::Reason why, bool report) noexcept {
    if (!followed_rig.load(std::memory_order_relaxed)) return;
    follow_ended_steps.store(follow_steps.load(std::memory_order_relaxed), std::memory_order_relaxed);
    follow_ended_skipped.store(follow_skipped.load(std::memory_order_relaxed), std::memory_order_relaxed);
    followed_rig.store(0, std::memory_order_release);
    auto& f = follow_record;
    if (f.slot < follow_ended.size()) follow_ended[f.slot] = report ? Ended{f.owner, f.handle, why} : Ended{};
    follow_last_reason.store(why, std::memory_order_relaxed);
    follow_ends.fetch_add(1, std::memory_order_relaxed);
    f.owner = 0;
    f.handle = {};
    f.slot = 0;
    f.attachment = {};
    f.deadline.store(0, std::memory_order_relaxed);
    follow_teleport_seen.store(false, std::memory_order_relaxed);
}
void retire(Slot& s, bool may_park) noexcept {
    if (followed_rig.load(std::memory_order_relaxed) && follow_record.handle == s.handle) end_follow(body_follow::Reason::body_unavailable, true);
    s.mailbox.cancel();
    const bool parked = may_park && park(s);
    s.active = false;
    s.retained = true;
    s.quarantined = s.allocation.quarantine(parked);
    s.latest = {};
    // No qualified native destructor exists. This slot is never given to another owner and
    // its old handles are never adopted, even after a level reload. Only its own VM may
    // re-activate it, under a new handle, and only after a clean park in the world generation
    // it was activated in: a body held active across a generation change is never a candidate.
    const bool reusable = parked && !s.quarantined && s.active_world && s.active_world == service.world_generation;
    s.parked_world = reusable ? service.world_generation : 0;
    s.parked_serial = reusable ? clock_feed.sequence.load(std::memory_order_acquire) : 0;
}
bool command_clock(const Slot& s, Epoch& out) noexcept {
    out.world = s.latest.epoch.world;
    out.body = s.handle.generation;
    return clock(s.anchor, out);
}
void produce(NativeHandle* incoming_pointer, std::uintptr_t wrapper) noexcept {
    if (!service.hooked.load(std::memory_order_acquire) || !TryAcquireSRWLockExclusive(&service.lock)) return;
    for (auto& s : service.slots) {
        if (!s.active || !s.mailbox.pending) continue;
        // Each pending command expires by its own deadline; one still in time goes on to its wrapper.
        s.mailbox.expire(GetTickCount64());
        if (!s.mailbox.pending) continue;
        if (std::find(s.anchor.wrappers.begin(), s.anchor.wrappers.end(), wrapper) == s.anchor.wrappers.end()) continue;
        NativeHandle incoming{};
        Epoch current{};
        if (!peek(reinterpret_cast<std::uintptr_t>(incoming_pointer), incoming) || !producer_owner(s, incoming) || !command_clock(s, current)) {
            s.mailbox.cancel();
            s.quarantined = s.reuse_barred = true;
            s.active = false;
            continue;
        }
        Command command{};
        if (!s.mailbox.consume(current, GetTickCount64(), command)) continue;
        Vec force = command.force;
        for (std::size_t i = 0; i < 3; ++i) force[i] += command.impulse[i] / command.epoch.seconds;
        alignas(16) const V4 f{force[0], force[1], force[2], 0}, t{command.torque[0], command.torque[1], command.torque[2], 0};
        const auto qualified = [&]() noexcept {
            Epoch epoch{};
            return GetTickCount64() < s.mailbox.deadline && command_clock(s, epoch) && epoch == current && producer_owner(s, incoming);
        };
        bool attempted_force{}, attempted_torque{}, ok{};
        if (qualified()) {
            attempted_force = true;
            if (vector(service.api.force, s.body, f.data()) && qualified()) {
                attempted_torque = true;
                ok = vector(service.api.torque, s.body, t.data()) && qualified();
            }
        }
        s.mailbox.finish(attempted_force, attempted_torque, ok);
        if (!ok) { s.quarantined = s.reuse_barred = true; s.active = false; }
    }
    ReleaseSRWLockExclusive(&service.lock);
}
// The original synchronizer runs first; a pending command for this wrapper is produced after it.
std::uintptr_t synchronize_hook(NativeHandle* incoming, std::uintptr_t wrapper) {
    const auto original = service.original.load(std::memory_order_acquire);
    const auto result = original(incoming, wrapper);
    LastError error;
    produce(incoming, wrapper);
    return result;
}
bool initialize() noexcept {
    if (service.hook_attempted) return service.hooked.load(std::memory_order_acquire);
    service.hook_attempted = true;
    if (!resolve(service.base, service.api)) return false;
    clock_world.store(service.api.world, std::memory_order_release);
    const auto init = hook_initialize();
    if (init != HookOk && init != HookAlreadyInitialized) return false;
    void* original{};
    auto* target = reinterpret_cast<void*>(service.base + r::synchronizer.rva);
    if (hook_prepare(target, reinterpret_cast<void*>(&synchronize_hook), &original) != HookOk || !original) return false;
    service.original.store(reinterpret_cast<Synchronize>(original), std::memory_order_release);
    {
        HookBatch batch;
        if (hook_enable(target) != HookOk || !start_no_bail(service.base)) return false;
    }
    // After the batch, the existing attached target answers without another transaction.
    if (hook_enable(target) != HookOk || !add_no_bail_step_listener(&physics_step)) return false;
    service.hooked.store(true, std::memory_order_release);
    return true;
}
// How long one client tick's readiness stands for the client thread and the motion callback.
constexpr std::uint64_t tick_age_ms = 250;
// In or joining a session: the collision copies are let go of for good (release_copies). Not ready otherwise (loading,
// another game state) leaves them: each is checked against its world before it is used.
bool in_a_session() noexcept {
    try { const auto mp = multiplayer::model(); return mp.active || mp.lobby_joining; } catch (...) { return true; }
}
bool eligible() noexcept {
    if (!service.eligible || GetCurrentThreadId() != service.thread || GetTickCount64() - service.tick_at >= tick_age_ms) return false;
    try { const auto mp = multiplayer::model(); return !mp.active && !mp.lobby_joining; } catch (...) { return false; }
}
Slot* lookup(std::uint64_t owner, const Handle& handle) noexcept {
    if (!owner || !handle.generation || handle.slot >= service.slots.size()) return nullptr;
    auto& s = service.slots[handle.slot];
    return s.attempted && s.owner == owner && s.handle == handle ? &s : nullptr;
}
bool fresh(const Slot& s) noexcept {
    Anchor a;
    return eligible() && capture(a) && s.anchor.same(a) && pool_current(s, s.active);
}
// The motion callback's admission of a body, with service.lock held (shared is enough). fresh()
// cannot run there: eligible() needs the client thread and reads the multiplayer model. So the
// callback relies on the last tick's readiness for tick_age_ms, and proves the body by its pool
// and its own native generation, read twice around the producer check.
bool callback_current(const Slot& s) noexcept {
    const auto now = GetTickCount64();
    if (!service.hooked.load(std::memory_order_acquire) || service.api.base != service.base ||
        !service.eligible || now < service.tick_at || now - service.tick_at >= tick_age_ms ||
        !s.active || s.retained || s.quarantined || !producer_owner(s, s.body)) return false;
    std::uintptr_t generations{}, again{}, state{};
    std::uint32_t generation{}, after{};
    const auto offset = std::uintptr_t{s.body.index} * sizeof(std::uint32_t);
    return peek(s.body.world + pb::store_offset, state) && state == s.anchor.state &&
        peek(s.body.world + r::world_body_generations, generations) && pointer(generations) &&
        peek(generations + offset, generation) && generation == s.body.generation &&
        producer_owner(s, s.body) &&
        peek(s.body.world + r::world_body_generations, again) && again == generations &&
        peek(generations + offset, after) && after == generation &&
        peek(s.body.world + pb::store_offset, state) && state == s.anchor.state;
}
// The native ring header, its bounds and its plane stride are body_contact_read's, which the
// contact measurement reads too; the service adds the user-address check its pointers get.
using Ring = body_contact_read::Ring;
bool ring(const Slot& s, std::uintptr_t offset, Ring& header, V4& value) noexcept {
    const auto read = [](std::uintptr_t at, auto& out) { return peek(at, out); };
    return body_contact_read::ring_value(read, s.anchor.state, offset, s.body.index, header, value) && pointer(header.values);
}
// Reads the body twice between two equal clock epochs and publishes nothing; sample()
// publishes latest and may attach a mailbox successor.
// qualify admits the body before the first read and after the last: fresh() on the client thread,
// callback_current() in the motion callback.
template<class Qualify> bool observe_checked(const Slot& s, Sample& out, Qualify qualify) noexcept {
    Epoch before{};
    before.world = service.world_generation;
    before.body = s.handle.generation;
    if (!qualify(s) || !clock(s.anchor, before)) return false;
    const std::array<std::uintptr_t, 4> offsets{r::position_ring, r::rotation_ring, r::velocity_ring, r::spin_ring};
    std::array<Ring, 4> headers{};
    std::array<V4, 4> values{};
    for (std::size_t i = 0; i < offsets.size(); ++i) if (!ring(s, offsets[i], headers[i], values[i])) return false;
    double norm{};
    for (float v : values[1]) norm += static_cast<double>(v) * v;
    if (norm < .9 || norm > 1.1) return false;
    for (std::size_t i = 2; i < 4; ++i) for (float v : values[i]) if (std::abs(v) > 100) return false;
    V4 com{}, local{}, ratio{};
    std::uintptr_t com_source{}, local_source{}, ratio_source{}, masses{};
    float inverse{};
    if (!array4(s.anchor.state, r::local_com, s.body.index, com, com_source) || com != V4{} ||
        !array4(s.anchor.state, r::local_rotation, s.body.index, local, local_source) || local != V4{1, 0, 0, 0} ||
        !array4(s.anchor.state, r::inertia_ratio_array, s.body.index, ratio, ratio_source) ||
        !peek(s.anchor.state + r::inverse_mass_array, masses) || !pointer(masses) ||
        !peek(masses + std::uintptr_t{s.body.index} * 4, inverse) || !std::isfinite(inverse) || inverse <= 0) return false;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            Ring again;
            V4 value{};
            if (!ring(s, offsets[i], again, value) || headers[i] != again || values[i] != value) return false;
        }
        V4 value{};
        std::uintptr_t source{};
        if (!array4(s.anchor.state, r::local_com, s.body.index, value, source) || source != com_source || value != com ||
            !array4(s.anchor.state, r::local_rotation, s.body.index, value, source) || source != local_source || value != local || !configured(s)) return false;
        std::uintptr_t inverse_source{};
        float inverse_again{};
        if (!array4(s.anchor.state, r::inertia_ratio_array, s.body.index, value, source) || source != ratio_source || value != ratio ||
            !peek(s.anchor.state + r::inverse_mass_array, inverse_source) || inverse_source != masses ||
            !peek(inverse_source + std::uintptr_t{s.body.index} * 4, inverse_again) || inverse_again != inverse) return false;
    }
    Epoch after{};
    after.world = service.world_generation;
    after.body = s.handle.generation;
    if (!qualify(s) || !clock(s.anchor, after) || after != before) return false;
    out = {};
    out.epoch = after;
    for (std::size_t i = 0; i < 3; ++i) { out.position[i] = values[0][i]; out.velocity[i] = values[2][i]; out.angular_velocity[i] = values[3][i]; }
    out.rotation = {values[1][1], values[1][2], values[1][3], values[1][0]};
    out.mass = 1.f / inverse;
    for (std::size_t i = 0; i < 3; ++i) out.inertia[i] = 1.f / (inverse * ratio[i]);
    return true;
}
bool observe(const Slot& s, Sample& out) noexcept { return observe_checked(s, out, fresh); }
bool sample(Slot& s, Sample& out) noexcept {
    if (!observe(s, out)) return false;
    s.latest = out;
    (void)s.mailbox.observe_successor(out);
    return true;
}
// The end of every creation, and all a re-activation writes after park(): place the configured
// keyframed body at its definition's pose, let its shapes collide by the definition's preset (the
// world alone, or what the camera treats as solid too), then make it dynamic and wake it, checking
// the whole pool around each step.
bool arm(Slot& s) noexcept {
    const auto& d = s.definition;
    alignas(16) const std::array<float, 8> pose{d.rotation[0], d.rotation[1], d.rotation[2], d.rotation[3], d.position[0], d.position[1], d.position[2], 1};
    if (!pool_current(s) || !pending_zero(s) || !vector(service.api.transform, s.body, pose.data()) || !pool_current(s)) return false;
    for (std::size_t i = 0; i < s.made; ++i)
        if (!collision_mask(s) || !mask(service.api.collides, s.shapes[i], collision_mask(s)) || !shape_current(s, i)) return false;
    // A later setter may have changed an earlier shape. Check them together before motion.
    if (!shapes_current(s, ShapeCheck::armed) || !set_int(service.api.motion, s.body, 3) || !pool_current(s, true) ||
        !touch(service.api.wake, s.body) || !pool_current(s, true)) return false;
    s.active = true;
    return true;
}
bool create_native(Slot& s) noexcept {
    if (!anchor_current(s.anchor) || !allocate(service.api, s.anchor.world, s.body)) return false;
    s.body_observed = true;
    s.allocation.body_confirmed = true;
    // Do not configure an unexpected allocation or infer that a zero handle is a body.
    // These are the defaults a freshly allocated native body has.
    V4 initial_ratio{}, initial_com{}, initial_local{};
    std::uintptr_t source{}, masses{};
    float inverse{};
    if (!body_current(s) || !array4(s.anchor.state, r::inertia_ratio_array, s.body.index, initial_ratio, source) || initial_ratio != V4{1, 1, 1, 0} ||
        !array4(s.anchor.state, r::local_com, s.body.index, initial_com, source) || initial_com != V4{} ||
        !array4(s.anchor.state, r::local_rotation, s.body.index, initial_local, source) || initial_local != V4{1, 0, 0, 0} ||
        !peek(s.anchor.state + r::inverse_mass_array, masses) || !pointer(masses) ||
        !peek(masses + std::uintptr_t{s.body.index} * 4, inverse) || inverse != 1 || !pending_zero(s) || !body_current(s)) return false;
    constexpr std::array<std::uintptr_t, 4> rings{r::position_ring, r::rotation_ring, r::velocity_ring, r::spin_ring};
    for (std::size_t i = 0; i < rings.size(); ++i) {
        Ring header;
        V4 value{};
        if (!ring(s, rings[i], header, value)) return false;
        if (i == 1) { double norm{}; for (float v : value) norm += static_cast<double>(v) * v; if (norm < .9 || norm > 1.1) return false; }
        if (i >= 2) for (float v : value) if (std::abs(v) > 100) return false;
    }
    alignas(16) const V4 zero{}, ratio{s.definition.mass / s.definition.inertia[0], s.definition.mass / s.definition.inertia[1], s.definition.mass / s.definition.inertia[2], 0};
    if (!body_current(s) || !set_int(service.api.motion, s.body, 2) || !body_current(s) ||
        !scalar(service.api.inverse_mass, s.body, 1.f / s.definition.mass) || !body_current(s) ||
        !vector(service.api.inertia, s.body, ratio.data()) || !body_current(s) || !configured(s) ||
        !touch(service.api.clear, s.body) || !body_current(s) || !vector(service.api.com, s.body, zero.data()) || !body_current(s)) return false;
    for (std::size_t i = 0; i < s.definition.count; ++i) {
        if (!body_current(s)) return false;
        ++s.allocation.shapes_attempted;
        if (!capsule(service.api, s, i)) return false;
        ++s.made;
        ++s.allocation.shapes_confirmed;
        for (std::size_t j = 0; j < i; ++j) if (s.shapes[i] == s.shapes[j]) return false;
        if (!shape_current(s, i, ShapeCheck::handle_only) || !clear_owner(service.api.owner, s.shapes[i]) ||
            !shape_current(s, i, ShapeCheck::handle_only) || !mask(service.api.categories, s.shapes[i], r::safe_categories) ||
            !shape_current(s, i, ShapeCheck::handle_only) || !mask(service.api.collides, s.shapes[i], 0) ||
            !shape_current(s, i, ShapeCheck::allow_zero)) return false;
    }
    return arm(s);
}
// Why one slot cannot be re-activated for this owner and definition in the world just captured,
// or none when it can. Only the caller's own slots are ever looked at, so a miss says nothing
// about another owner's bodies; a slot that is not one of the caller's parked bodies is none_parked.
ReuseMiss reuse_candidate(const Slot& s, std::uint64_t owner, const Definition& request, const Anchor& fresh) noexcept {
    if (!s.attempted || s.owner != owner || !s.retained || s.active) return ReuseMiss::none_parked;
    if (s.active_world != service.world_generation || (s.parked_world && s.parked_world != service.world_generation) ||
        s.anchor.world != fresh.world || s.anchor.state != fresh.state || s.anchor.context != fresh.context || s.body.world != fresh.world)
        return ReuseMiss::world_changed;
    if (s.quarantined || s.creation_failed || s.reuse_barred || s.parked_world != service.world_generation ||
        !s.allocation.body_confirmed || s.allocation.shapes_attempted != s.allocation.shapes_confirmed || s.made != s.definition.count)
        return ReuseMiss::quarantined;
    if (!same_shape(s.definition, request) || s.made != request.count) return ReuseMiss::definition_differs;
    return ReuseMiss::none;
}
// How far a slot got: the miss of the closest one is what the caller is told.
int reuse_rank(ReuseMiss miss) noexcept {
    switch (miss) {
    case ReuseMiss::world_changed: return 1;
    case ReuseMiss::quarantined: return 2;
    case ReuseMiss::definition_differs: return 3;
    case ReuseMiss::parked_body_changed: return 4;
    default: return 0;
    }
}
// Reads a parked candidate and writes nothing. s is a copy whose anchor is the fresh capture, so
// a failed check leaves no trace in the real slot. Each check is one a body that is still exactly
// as park() left it passes: allocated in its current generation, keyframed (a positive read of
// the dynamic word with the bit clear; a failed read proves nothing), configured as its definition
// says, with no pending force, velocity or spin, and every shape still this body's, unowned, in
// no category and colliding with nothing.
bool parked_witness(const Slot& s) noexcept {
    if (!body_current(s) || !s.made || s.made != s.definition.count) return false;
    const auto index = std::uintptr_t{s.body.index};
    const auto word = (index >> 5) * sizeof(std::uint32_t);
    const auto bit = 1U << (s.body.index & 31U);
    std::uintptr_t generations{}, dynamics{}, source{};
    std::uint32_t generation{}, dynamic_word{};
    if (!peek(s.anchor.world + r::world_body_generations, generations) || !pointer(generations) ||
        !peek(generations + index * sizeof(std::uint32_t), generation) || generation != s.body.generation ||
        !peek(s.anchor.state + r::dynamic_bits, dynamics) || !pointer(dynamics) || !peek(dynamics + word, dynamic_word) ||
        (dynamic_word & bit) || !configured(s) || !pending_zero(s)) return false;
    V4 com{}, local{};
    if (!array4(s.anchor.state, r::local_com, s.body.index, com, source) || com != V4{} ||
        !array4(s.anchor.state, r::local_rotation, s.body.index, local, source) || local != V4{1, 0, 0, 0}) return false;
    Ring header;
    V4 linear{}, angular{};
    // park()'s angular setter and its zero check compare XYZ; the fourth lane is not ours to judge.
    if (!ring(s, r::velocity_ring, header, linear) || linear != V4{} ||
        !ring(s, r::spin_ring, header, angular) || angular != V4{0, 0, 0, angular[3]}) return false;
    // The same reads as body_hit_identity::resolve, here for shapes this slot constructed.
    std::uintptr_t shape_bits{}, shape_generations{}, shape_bodies{}, owners{}, categories{}, with{};
    if (!peek(s.anchor.state + r::shape_allocated_bits, shape_bits) || !pointer(shape_bits) ||
        !peek(s.anchor.state + r::shape_generations, shape_generations) || !pointer(shape_generations) ||
        !peek(s.anchor.state + r::shape_body_indices, shape_bodies) || !pointer(shape_bodies) ||
        !peek(s.anchor.state + pb::body_owner_offset, owners) || !pointer(owners) ||
        !peek(s.anchor.state + r::shape_categories, categories) || !pointer(categories) ||
        !peek(s.anchor.state + r::shape_collides, with) || !pointer(with)) return false;
    for (std::size_t i = 0; i < s.made; ++i) {
        const auto& shape = s.shapes[i];
        const auto at = std::uintptr_t{shape.index};
        std::uint8_t bits{}, shape_generation{};
        std::uint32_t body{}, owner{}, category{}, collides{};
        if (shape.world != s.anchor.world || !valid_handle(service.api.shape_valid, shape) ||
            !peek(shape_bits + (at >> 3), bits) || !(bits & (1U << (shape.index & 7U))) ||
            !peek(shape_generations + at, shape_generation) || shape_generation != shape.generation ||
            !peek(shape_bodies + at * 4, body) || body != s.body.index ||
            !peek(owners + at * 4, owner) || owner != r::unassigned_shape_owner ||
            !peek(categories + at * 4, category) || category != r::safe_categories ||
            // Exactly zero: an active shape's preset mask means it was never parked or was set again.
            !peek(with + at * 4, collides) || collides != 0) return false;
    }
    return body_current(s);
}
// Re-activates a candidate whose witness held, under the service lock. The new identity comes
// before any write, so every old handle and epoch fails lookup() from here on. Then park() again,
// as a quiesce that changes nothing on a parked body, and arm(): mass, inertia, centre of mass,
// the shape owner and clear_body_aa0 are not called again.
bool reactivate(Slot& s, const Definition& request, const Anchor& fresh) noexcept {
    s.anchor = fresh;
    s.definition = request;
    s.handle = {++service.generation, s.handle.slot};
    s.latest = {};
    if (!park(s) || !arm(s)) return false;
    // park()'s cancel() failed the old mailbox, and a failed mailbox refuses every submit.
    s.mailbox = {};
    s.retained = s.quarantined = false;
    s.parked_world = s.parked_serial = 0;
    s.active_world = service.world_generation;
    return true;
}
} // namespace

// Collision copies (copy_collision): one keyframed body per copy, carrying new instances of the
// geometry of shapes the plugin's rays hit, made by the game's own shape copier. Their slots are
// the service's, under its lock, and like its bodies they are parked, never destroyed.
namespace cc = addr::collision_copy;
namespace bm = addr::body_motion;
using CopyCall = NativeHandle* (*)(NativeHandle*, std::uintptr_t, const NativeHandle*, const NativeHandle*);
// A copy on the body: the shape made, its source, the masks the copier gave it (its source's), and whether it is in use
// (not parked).
struct CopyShape {
    NativeHandle made{}, source{};
    std::uint32_t categories{}, collides{};
    bool live{};
};
struct CopySlot {
    std::uint64_t owner{};
    Handle handle{};
    // The world, its state and the game context the copies were made in.
    std::uintptr_t world{}, state{}, context{};
    NativeHandle body{};
    std::array<CopyShape, copy_shapes_per_body> shapes{};
    std::size_t made{};
    // released: parked, its body free to be taken again; guarded: guarded_bodies holds its body while active.
    bool attempted{}, active{}, released{}, guarded{};
    bool park_pending{}; // released when the world could not be read: parked by the next tick that reads it
};
static_assert(copy_capacity <= guarded_bodies::most, "every copy slot has a guarded_bodies slot");
// The local skater's own categories (park_editor.h's actor categories but a remote skater's and its proxy's): what a
// guarded copy collides with besides its masks.
constexpr std::uint32_t local_actor_categories = addr::park_editor::named_actor_categories &
    ~((1u << addr::remote_collision::category_remote_character_proxy) | (1u << addr::remote_collision::category_remote_skater));
static_assert(local_actor_categories == 0x9600000Cu);
std::array<CopySlot, copy_capacity> copies{};
std::uint64_t copy_generation{};
CopyCall copy_call{};
bool copy_api() noexcept {
    if (copy_call) return true;
    if (!service.base || service.api.base != service.base) return false;
    for (const auto* f : {&cc::copy_shape_in_place, &cc::copy_shape, &cc::shape_kind, &cc::shape_geometry, &cc::allocate_shape,
        &cc::free_list_pop, &bm::dynamic_test, &bm::keyframed_test}) if (!matches(service.base, *f)) return false;
    copy_call = reinterpret_cast<CopyCall>(service.base + cc::copy_shape_in_place.rva);
    return true;
}
// A world, state or context the copies were not made in has no copy body of theirs: forget them.
// The native body is not touched; a reused index is refused by its generation anyway.
void forget_copies(const Anchor& a) noexcept {
    for (std::size_t i = 0; i < copies.size(); ++i)
        if (auto& s = copies[i]; s.attempted && (s.world != a.world || s.state != a.state || s.context != a.context)) {
            guarded_bodies::clear(i);
            s = {};
        }
}
// The world's free non-fixed shapes, from its free list's two cursors. Each lap of a cursor
// covers capacity entries, at indices 0 to capacity - 1 under the mask.
bool free_shapes(std::uintptr_t world, std::uint32_t& free, std::uint32_t& capacity) noexcept {
    std::uint64_t cursors{};
    std::uint32_t mask{};
    if (!peek(world + cc::free_shape_cursors, cursors) || !peek(world + cc::free_shape_capacity, capacity) ||
        !peek(world + cc::free_shape_mask, mask)) return false;
    if (!capacity || mask >= (1U << 24) || (mask & (mask + 1)) || mask + 1 < capacity) return false;
    const auto bits = static_cast<unsigned>(std::popcount(mask));
    const auto written = static_cast<std::uint32_t>(cursors), read = static_cast<std::uint32_t>(cursors >> 32);
    const std::uint32_t laps = ((written >> bits) - (read >> bits)) & (0xffffffffU >> bits);
    const auto count = static_cast<std::int64_t>(laps) * capacity + static_cast<std::int64_t>(written & mask) - static_cast<std::int64_t>(read & mask);
    if (count < 0 || count > capacity) return false;
    free = static_cast<std::uint32_t>(count);
    return true;
}
template<class T> bool column(std::uintptr_t state, std::uintptr_t offset, std::uint32_t index, T& out) noexcept {
    std::uintptr_t array{};
    return peek(state + offset, array) && pointer(array) && peek(array + std::uintptr_t{index} * sizeof(T), out);
}
// 1 fixed, 2 keyframed, 3 dynamic, as the game's motion type getter decides; 0 when unread.
std::uint8_t motion_of(std::uintptr_t state, std::uint32_t body) noexcept {
    std::uintptr_t bits{};
    std::uint8_t byte{};
    const auto bit = static_cast<std::uint8_t>(1U << (body & 7U));
    if (!peek(state + r::dynamic_bits, bits) || !pointer(bits) || !peek(bits + (body >> 3), byte)) return 0;
    if (byte & bit) return 3;
    if (!peek(state + bm::keyframed_bits, bits) || !pointer(bits) || !peek(bits + (body >> 3), byte)) return 0;
    return (byte & bit) ? 2 : 1;
}
bool copy_native(CopyCall call, NativeHandle& out, std::uintptr_t world, const NativeHandle& body, const NativeHandle& source) noexcept {
    __try { return call(&out, world, &body, &source) == &out; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The copy body is still the one allocated, in the world just captured.
bool copy_body_current(const CopySlot& s, const Anchor& a) noexcept {
    return s.world == a.world && s.state == a.state && s.context == a.context && s.body.world == a.world &&
        anchor_current(a) && allocated(a.state, s.body.index) && valid_handle(service.api.body_valid, s.body);
}
// A shape of the copy body is still its own.
bool copy_shape_current(const CopySlot& s, const NativeHandle& shape) noexcept {
    std::uint32_t body{};
    return shape.world == s.world && valid_handle(service.api.shape_valid, shape) &&
        column(s.state, r::shape_body_indices, shape.index, body) && body == s.body.index;
}
// No category and nothing to collide with: no ray, query or body meets the copies any more.
// A guarded copy stays guarded until its shapes are parked, or its world is gone: never solid everywhere between.
void park_copy(CopySlot& s, const Anchor& a) noexcept {
    s.active = false;
    const auto unguard = [&] { s.guarded = false; guarded_bodies::clear(static_cast<std::size_t>(&s - copies.data())); };
    if (!copy_body_current(s, a)) {
        if (s.world != a.world || s.state != a.state || s.context != a.context) unguard();
        return;
    }
    // (Every shape, in use or not: one left half set up by a failed copy keeps its source's masks otherwise.)
    for (std::size_t i = 0; i < s.made; ++i) {
        auto& c = s.shapes[i];
        if (copy_shape_current(s, c.made)) (void)(mask(service.api.collides, c.made, 0) && mask(service.api.categories, c.made, 0));
        c.live = false;
    }
    s.park_pending = false;
    unguard();
}
// In or joining a session (in_a_session): every copy is released, as release_all leaves it. Its
// collision is this client's alone, which no one else in a session has, and copies are made and moved only while
// eligible: parked now where the world can still be read, else by the first eligible tick that reads it (or forgotten
// with its world). A guarded one too: a doorway whose copy is gone goes on with nothing behind it.
void release_copies() noexcept {
    // (Also each tick after, while one could not be parked: a session never has an eligible tick to park it.)
    if (std::none_of(copies.begin(), copies.end(), [](const CopySlot& s) { return s.attempted && (!s.released || s.park_pending); })) return;
    Anchor a;
    const bool current = service.eligible && capture(a);
    for (auto& s : copies) if (s.attempted && (!s.released || s.park_pending)) {
        if (current) park_copy(s, a);
        else s.park_pending = true;
        s.active = false;
        s.released = true;
    }
}
CopySlot* copy_lookup(std::uint64_t owner, const Handle& handle) noexcept {
    if (!owner || !handle.generation || handle.slot >= copies.size()) return nullptr;
    auto& s = copies[handle.slot];
    return s.attempted && s.owner == owner && s.handle == handle ? &s : nullptr;
}
void tick(std::uintptr_t base, std::uintptr_t client, bool ready) noexcept {
    LastError error;
    if (!service.thread) service.thread = GetCurrentThreadId();
    if (GetCurrentThreadId() != service.thread) return;
    bool prepare{};
    {
        Locked lock(service.lock);
        service.base = base;
        service.client = client;
        service.tick_at = GetTickCount64();
        service.eligible = ready;
        // Until a plugin asks for the producer there is no hook, no slot (create needs the hook)
        // and no request to keep current, so the tick reads nothing more, not even the
        // multiplayer state eligible() copies.
        if (!service.initialization_requested && !service.hooked.load(std::memory_order_acquire)) return;
        if (!eligible()) {
            service.initialization_requested = false;
            for (auto& s : service.slots) if (s.attempted && !s.retained) retire(s, false);
            if (in_a_session()) release_copies();
            service.world = service.state = service.context = 0;
            return;
        }
        prepare = service.initialization_requested && !service.hook_attempted;
        service.initialization_requested = false;
    }
    // Process-lifetime producer setup can suspend threads. It runs outside both
    // the plugin VM budget and this service lock, and never queues a definition
    // or allocates a plugin body. Only a later explicit create can do that.
    if (prepare) (void)initialize();
    Locked lock(service.lock);
    // Setup may be slow. Do not refresh tick_at to disguise stale readiness.
    if (!eligible()) {
        for (auto& s : service.slots) if (s.attempted && !s.retained) retire(s, false);
        if (in_a_session()) release_copies();
        service.world = service.state = service.context = 0;
        return;
    }
    if (!service.hooked.load(std::memory_order_acquire)) return;
    Anchor a;
    if (!capture(a)) { for (auto& s : service.slots) if (s.active) retire(s, false); return; }
    if (a.world != service.world || a.state != service.state || a.context != service.context) {
        for (auto& s : service.slots) if (s.attempted && !s.retained) retire(s, false);
        service.world = a.world;
        service.state = a.state;
        service.context = a.context;
        ++service.world_generation;
    }
    forget_copies(a);
    // (Releases that could not read the world then, finished now that it can.)
    for (auto& s : copies) if (s.attempted && s.park_pending) park_copy(s, a);
    for (auto& s : service.slots) if (s.attempted && !s.retained) {
        if (!s.anchor.same(a)) retire(s, false);
        else if (!s.active || s.quarantined) retire(s, fresh(s));
    }
}
std::string prepare() noexcept {
    LastError error;
    try {
        if (!eligible()) return "owned bodies require the current local client phase outside multiplayer";
        Locked lock(service.lock);
        // The lock may have waited. Do not enqueue setup using stale or foreign
        // client readiness, even though preparation retains no body request.
        if (!eligible()) return "owned bodies require the current local client phase outside multiplayer";
        if (!service.hooked.load(std::memory_order_acquire)) {
            if (service.hook_attempted) return "native body ABI or producer hook unavailable; another producer may own it";
            service.initialization_requested = true;
            return "native body producer setup pending; call prepare again explicitly";
        }
        Anchor anchor;
        Epoch epoch;
        if (!capture(anchor) || !clock(anchor, epoch)) return "waiting for a fresh qualified 60 Hz physics step";
        // Readiness is sampled only. In particular, do not reconcile worlds,
        // retire prior slots, retain a definition, reserve a slot or allocate.
        return {};
    } catch (...) { return "native body preparation failed closed"; }
}
std::string create(std::uint64_t owner, const Definition& definition, Handle& out) noexcept {
    CreateReport ignored;
    return create(owner, definition, out, false, ignored);
}
std::string create(std::uint64_t owner, const Definition& definition, Handle& out, bool reuse_own_parked, CreateReport& report) noexcept {
    LastError error;
    out = {};
    report = {};
    try {
        if (!owner || !valid(definition)) return "invalid body definition";
        if (!eligible()) return "owned bodies require the current local client phase outside multiplayer";
        Locked lock(service.lock);
        if (!service.hooked.load(std::memory_order_acquire)) {
            if (service.hook_attempted) return "native body ABI or producer hook unavailable; another producer may own it";
            // Preparation is generic and process-lifetime: no owner, definition,
            // position or allocation request survives this refused call.
            service.initialization_requested = true;
            // This and the capture or clock refusal below share one fixed code. Nothing is
            // reserved or allocated yet, so a plugin may wait and ask again, and it should
            // compare a code rather than a sentence whose wording can change.
            return "body_preallocation_unavailable";
        }
        Anchor anchor;
        Epoch epoch;
        if (!capture(anchor) || !clock(anchor, epoch)) return "body_preallocation_unavailable";
        if (anchor.world != service.world || anchor.state != service.state || anchor.context != service.context) {
            for (auto& s : service.slots) if (s.attempted && !s.retained) retire(s, false);
            service.world = anchor.world;
            service.state = anchor.state;
            service.context = anchor.context;
            ++service.world_generation;
        }
        for (const auto& prior : service.slots)
            if (prior.creation_failed && prior.anchor.world == anchor.world && prior.anchor.state == anchor.state && prior.anchor.context == anchor.context)
                return "a previous partial allocation in this world prohibits another native allocation";
        auto miss = ReuseMiss::none_parked;
        if (reuse_own_parked) {
            // The lowest of the caller's own parked bodies that qualifies and is proven unchanged.
            // One parked too recently is not passed over for a new allocation: the eight slots
            // are for the process, so the caller is asked to wait and nothing is reserved.
            bool pending{};
            for (auto& s : service.slots) {
                const auto why = reuse_candidate(s, owner, definition, anchor);
                if (why != ReuseMiss::none) {
                    if (reuse_rank(why) > reuse_rank(miss)) miss = why;
                    continue;
                }
                // Two native steps, so the keyframed park has been through a whole step before
                // its state is read.
                if (epoch.serial < s.parked_serial + 2) { pending = true; continue; }
                auto copy = s;
                copy.anchor = anchor;
                if (!parked_witness(copy)) {
                    s.reuse_barred = true;
                    miss = ReuseMiss::parked_body_changed;
                    continue;
                }
                if (!reactivate(s, definition, anchor)) {
                    // Native writes were made and did not all hold, which is the same evidence
                    // as a partial creation: keep the body, and allow no more allocation here.
                    retire(s, anchor_current(s.anchor));
                    s.quarantined = s.reuse_barred = s.creation_failed = true;
                    s.parked_world = s.parked_serial = 0;
                    return "body_reactivation_failed";
                }
                out = s.handle;
                report = {Origin::reused, ReuseMiss::none};
                return {};
            }
            if (pending) return "body_reuse_pending";
        }
        report = {Origin::allocated, reuse_own_parked ? miss : ReuseMiss::none};
        const auto at = std::find_if(service.slots.begin(), service.slots.end(), [](const Slot& s) { return !s.attempted; });
        if (at == service.slots.end()) return "the eight retained body slots are exhausted; native destruction is unproven";
        auto& s = *at;
        s.attempted = true;
        s.owner = owner;
        s.definition = definition;
        s.anchor = anchor;
        s.handle = {++service.generation, static_cast<std::uint32_t>(at - service.slots.begin())};
        if (!create_native(s)) {
            s.creation_failed = true;
            retire(s, anchor_current(s.anchor));
            return s.quarantined ? "partial native body creation retained in quarantine; allocation retry prohibited" :
                "partial native body creation retained and parked; allocation retry prohibited";
        }
        s.active_world = service.world_generation;
        out = s.handle;
        return {};
    } catch (...) { return "native body creation failed closed"; }
}
std::string read(std::uint64_t owner, const Handle& handle, Sample& out) noexcept {
    LastError error;
    out = {};
    try {
        if (!eligible()) return "body observation unavailable in this client phase";
        Locked lock(service.lock);
        auto* s = lookup(owner, handle);
        if (!s || !s->active || s->retained || s->quarantined) return "body owner or generation unavailable";
        if (!sample(*s, out)) return "body snapshot or native epoch changed; no sample published";
        return {};
    } catch (...) { return "native body observation failed closed"; }
}

body_query::Result probe_batch(std::uint64_t owner, const Handle& handle, const body_query::Request& request, unsigned allowance) noexcept {
    LastError error;
    body_query::Result failed;
    failed.count = request.count <= body_query::maximum_rays ? request.count : 0;
    unsigned performed{};
    bool ray_entered{};
    try {
        if (!body_query::valid(request, 1000)) { failed.failure = body_query::Failure::invalid; return failed; }
        if (!eligible()) { failed.failure = body_query::Failure::client_phase_unavailable; return failed; }
        Locked lock(service.lock);
        const auto* selected = lookup(owner, handle);
        const auto& canonical = request.observation;
        const auto& requested_epoch = canonical.epoch;
        if (!selected || !selected->active || selected->retained || selected->quarantined || !fresh(*selected) ||
            !body_query::same_sample(canonical, selected->latest) || requested_epoch.world != service.world_generation ||
            requested_epoch.body != selected->handle.generation) {
            failed.failure = body_query::Failure::observation_changed;
            return failed;
        }
        const auto& anchor = selected->anchor;
        const auto generation = service.world_generation;
        std::array<const Slot*, body_query::maximum_exclusions + 1> owners{};
        std::size_t excluded_count = 1;
        owners[0] = selected;
        for (std::size_t i = 0; i < request.exclusions; ++i) {
            const auto* other = lookup(owner, request.excluded[i]);
            if (!other || !other->active || other->retained || other->quarantined || !fresh(*other) ||
                !selected->anchor.same(other->anchor)) { failed.failure = body_query::Failure::observation_changed; return failed; }
            if (std::find(owners.begin(), owners.begin() + excluded_count, other) == owners.begin() + excluded_count)
                owners[excluded_count++] = other;
        }
        // The placement root resolver takes a packed entity key, not the raw
        // SkaterEntity pointer held by Anchor. Actor conversion and the root
        // descriptor's actor support are unqualified; never submit that pointer.
        if (request.exclude_local_actor) { failed.failure = body_query::Failure::local_actor_exclusion_unavailable; return failed; }
        const auto read_contact = [](std::uintptr_t at, auto& value) { return peek(at, value); };
        // Read-time categories, when asked for or needed by the named-actor-category
        // check, only while the pinned getter's bytes match this image.
        const bool categories_readable = (request.include_shape_categories || request.require_named_actor_categories_absent) &&
            body_shape_categories::layout_qualified(service.base, read_contact);
        // That check needs the filter the native ray will actually send to share no
        // bit with the named actor categories, and readable categories. Otherwise
        // nothing could vouch for a returned hit, so nothing is cast.
        const auto filter = editor::surface_query_filter(request.preset);
        if (request.require_named_actor_categories_absent &&
            (!filter || (*filter & addr::park_editor::named_actor_categories) || !categories_readable)) {
            failed.failure = body_query::Failure::named_actor_categories_unavailable;
            return failed;
        }
        for (const auto field : {anchor.state + r::shape_allocated_bits, anchor.state + r::shape_generations,
            anchor.state + r::shape_body_indices, anchor.world + r::world_body_generations}) {
            std::uintptr_t array{};
            if (!peek(field, array) || !pointer(array)) { failed.failure = body_query::Failure::body_exclusions_unavailable; return failed; }
        }
        body_hit_identity::Witnesses<body_query::maximum_rays> witnesses;
        std::array<body_contact_read::Motion, body_query::maximum_rays> motions{};
        std::size_t motion_count{};
        const auto world_current = [&] { return service.world_generation == generation && anchor_current(anchor); };
        const auto qualify = [&](const NativeHandle& shape, NativeHandle& body) {
            return body_hit_identity::resolve(anchor.world, anchor.state, shape, body,
                [](std::uintptr_t at, auto& value) { return peek(at, value); }, world_current,
                [&](const NativeHandle& value) { return valid_handle(service.api.shape_valid, value) && world_current(); },
                [&](std::uint32_t index) { return allocated(anchor.state, index); },
                [&](const NativeHandle& value) {
                    return value.world == anchor.world && world_current() && allocated(anchor.state, value.index) &&
                        valid_handle(service.api.body_valid, value) && allocated(anchor.state, value.index) && world_current();
                });
        };
        const auto motion_body_current = [&](const NativeHandle& body) {
            return world_current() && body.world == anchor.world && allocated(anchor.state, body.index) &&
                valid_handle(service.api.body_valid, body) && allocated(anchor.state, body.index) && world_current();
        };
        // Optional read-time categories. A getter byte mismatch leaves every value
        // absent and refuses the batch only for the named-actor-category check
        // above. Nothing here outlives this call.
        body_shape_categories::Sidecars<body_query::maximum_rays> categories;
        // Optional owner slots under the same rules, only when asked for. resolve()
        // already compared set_shape_owner's bytes, which reach state+1008 through
        // World+28 and index it by the shape's own index.
        body_shape_categories::Sidecars<body_query::maximum_rays> hit_owners{pb::body_owner_offset};
        // Around each category or owner read: the same World/state and SDK world generation,
        // the requested listener epoch and sample, and the original shape/body pair.
        const auto hit_current = [&](const NativeHandle& shape, const NativeHandle& body) {
            NativeHandle current;
            Epoch epoch{};
            if (!world_current() || !qualify(shape, current) || current != body || !clock(anchor, epoch)) return false;
            epoch.world = generation;
            epoch.body = selected->handle.generation;
            return epoch == requested_epoch && body_query::same_sample(canonical, selected->latest) && world_current();
        };
        std::size_t ordinal{};
        const auto fence = [&] {
            Anchor current;
            Epoch epoch{};
            if (!eligible() || service.world_generation != generation || !capture(current) || !anchor.same(current) ||
                !watched(anchor) || !watched(current) || !clock(current, epoch)) return false;
            epoch.world = generation;
            epoch.body = selected->handle.generation;
            if (epoch != requested_epoch || !body_query::same_sample(canonical, selected->latest)) return false;
            for (std::size_t i = 0; i < excluded_count; ++i)
                if (!owners[i]->active || owners[i]->retained || owners[i]->quarantined || !fresh(*owners[i])) return false;
            Sample measured;
            if (!observe(*selected, measured) || !body_query::same_sample(canonical, measured) ||
                !witnesses.current([&](const body_hit_identity::Witness& witness) {
                    NativeHandle body;
                    return qualify(witness.shape, body) && body == witness.body;
                })) return false;
            for (std::size_t i = 0; i < motion_count; ++i)
                if (!body_contact_read::motion_current(anchor.world, anchor.state, motions[i], read_contact, motion_body_current)) return false;
            // Identity drift seen while capturing or rechecking a category or owner
            // refuses the batch and stays refused; value-only drift drops just that value.
            if (!categories.current(read_contact, hit_current) || !hit_owners.current(read_contact, hit_current)) return false;
            Epoch after{};
            after.world = generation;
            after.body = selected->handle.generation;
            return world_current() && clock(anchor, after) && after == requested_epoch &&
                body_query::same_sample(canonical, selected->latest);
        };
        // execute allows each ray at least one cast, and the native query makes exactly one.
        const auto query = [&](const body_query::Ray& ray, unsigned) {
            body_query::Probe out;
            // execute calls this once per requested ray, in order, so the count is
            // that ray's ordinal. A category sidecar binds to it, never to a body.
            const auto index = ordinal++;
            // Native ignored IDs are owner indices. Query without either list or
            // the ECS owner resolver; classify only the actual nearest hit below.
            ray_entered = true;
            // The preset selects the native filter only. The nearest hit it returns
            // still passes the same owned-body, identity, contact and fence checks.
            const auto hit = probe_local_surface_counted(ray.from, ray.to, {true, request.require_contact, request.preset});
            performed += hit.native_casts;
            out.native_casts = hit.native_casts;
            if (!hit.available || hit.context != anchor.context || hit.world != anchor.world) return out;
            if (!hit.hit) { out.hit.status = body_query::Status::clear; return out; }
            NativeHandle shape, body;
            std::memcpy(&shape, hit.hit_shape.data(), sizeof(shape));
            // Each refusal of the actual hit names why, so a caller can tell an
            // owned-body hit from a hit whose identity could not be qualified.
            if (!qualify(shape, body)) { out.failure = body_query::Failure::hit_identity_unqualified; return out; }
            for (std::size_t i = 0; i < excluded_count; ++i)
                if (body.world == owners[i]->body.world && body.index == owners[i]->body.index) {
                    out.failure = body_query::Failure::owned_body_hit;
                    return out;
                }
            if (!witnesses.add({shape, body})) return out;
            // Only after qualification and the owned exclusion above, indexed by the
            // original shape. The values stay beside the batch; this probe never has them.
            // An identity loss here is sticky, so the fence execute runs next reports it
            // as an observation change rather than as this ray's reason.
            if ((categories_readable &&
                    !categories.capture(index, anchor.world, anchor.state, shape, body, read_contact, hit_current)) ||
                (request.include_hit_owner &&
                    !hit_owners.capture(index, anchor.world, anchor.state, shape, body, read_contact, hit_current))) return out;
            out.hit.status = body_query::Status::hit;
            out.hit.position = hit.position;
            out.hit.fraction = hit.fraction;
            out.hit.normal = hit.normal;
            out.hit.normal_available = hit.normal_available;
            body_contact_read::Motion motion;
            if (request.require_contact && hit.normal_available && body_contact_read::motion(anchor.world, anchor.state, body, hit.position, motion, read_contact, motion_body_current) &&
                motion_count < motions.size()) {
                motions[motion_count++] = motion;
                out.hit.surface_velocity = motion.velocity;
                out.hit.surface_velocity_available = true;
            }
            // No public native body identity is minted. Unknown details stay absent;
            // actor exclusions above remain unavailable until their own conversion is qualified.
            return out;
        };
        auto result = body_query::execute(request, allowance, 1000, query, fence);
        // The named-actor-category check judges only a result that passed execute's
        // closing fence, over the values that survived it, before anything is
        // published. Any failure refuses the whole batch. The fact is set only here;
        // local_actor_excluded is never set on this path.
        if (result.available && request.require_named_actor_categories_absent) {
            const auto failure = categories.require(result, *filter, addr::park_editor::named_actor_categories);
            if (failure != body_query::Failure::none) body_query::refuse(result, failure);
            else result.named_actor_categories_absent = true;
        }
        // Only a result that passed execute's closing fence receives categories or owner slots.
        categories.publish(request, result);
        hit_owners.publish(request, result);
        return result;
    } catch (...) {
        failed.native_casts = performed;
        failed.accounting_valid = !ray_entered;
        failed.failure = ray_entered ? body_query::Failure::query_backend_exception : body_query::Failure::query_preconditions_unavailable;
        return failed;
    }
}
std::string submit(std::uint64_t owner, const Handle& handle, const Command& command, std::uint64_t& sequence) noexcept {
    LastError error;
    sequence = 0;
    try {
        if (!eligible()) return "body commands require the current local client phase";
        Locked lock(service.lock);
        auto* s = lookup(owner, handle);
        if (!s || !s->active || s->retained || s->quarantined || !fresh(*s)) return "body owner or generation changed";
        Epoch current{};
        // Fixed codes, so a plugin can tell a clock it should wait for from an epoch it
        // should read again without matching sentences. An epoch older than the latest
        // sample (a later read or receipt published a newer one) would also fail the
        // mailbox check below; naming it here gives it the same code as any stale epoch.
        if (!command_clock(*s, current)) return "body_clock_unavailable";
        if (current != s->latest.epoch || command.epoch != current) return "body_epoch_expired";
        if (service.command_sequence == std::numeric_limits<std::uint64_t>::max() ||
            !s->mailbox.submit(command, current, GetTickCount64(), service.command_sequence + 1))
            return "body command invalid, repeated, stopped, pending or receipt ring full";
        sequence = ++service.command_sequence;
        return {};
    } catch (...) { return "native body command failed closed"; }
}
std::string receipt(std::uint64_t owner, const Handle& handle, std::uint64_t selected, Receipt& out) noexcept {
    LastError error;
    out = {};
    try {
        if (GetCurrentThreadId() != service.thread) return "body receipts are client phase only";
        Locked lock(service.lock);
        auto* s = lookup(owner, handle);
        if (!s) return "body owner or generation unavailable";
        s->mailbox.expire(GetTickCount64());
        if (s->active && !s->quarantined && s->mailbox.needs_successor()) { Sample observed; (void)sample(*s, observed); }
        if (!s->mailbox.find(selected, out)) return "body receipt sequence unavailable for this owner and generation";
        out.retained = s->retained;
        out.quarantined = s->quarantined;
        return {};
    } catch (...) { return "native body receipt failed closed"; }
}
std::string release(std::uint64_t owner, const Handle& handle) noexcept {
    LastError error;
    try {
        if (GetCurrentThreadId() != service.thread) return "body release is client phase only";
        Locked lock(service.lock);
        auto* s = lookup(owner, handle);
        if (!s) return "body owner or generation unavailable";
        if (!s->retained) retire(*s, eligible() && fresh(*s));
        return s->quarantined ? "body retained in quarantine; fresh owner unavailable, no native destruction attempted" : std::string{};
    } catch (...) { return "native body release failed closed"; }
}
std::string acknowledge(std::uint64_t owner, const Handle& handle, std::uint64_t sequence) noexcept {
    LastError error;
    if (GetCurrentThreadId() != service.thread) return "body acknowledgement is client phase only";
    Locked lock(service.lock);
    auto* s = lookup(owner, handle);
    if (!s || !s->mailbox.acknowledge(sequence)) return "receipt unavailable, already acknowledged or awaiting a measured successor";
    return {};
}
void release_all(std::uint64_t owner) noexcept {
    LastError error;
    if (GetCurrentThreadId() != service.thread) return;
    Locked lock(service.lock);
    for (auto& s : service.slots) if (s.attempted && s.owner == owner && !s.retained) retire(s, eligible() && fresh(s));
    for (auto& ended : follow_ended) if (ended.owner == owner) ended = {};
    Anchor anchor;
    const bool current = eligible() && capture(anchor);
    // (Not read now: the copies stay as they are, a guarded one still guarded, so still met nowhere, until the next tick
    // that reads the world parks them (park_pending: not taken again until then), or the world changes.)
    for (auto& s : copies) if (s.attempted && s.owner == owner && !s.released) {
        if (current) park_copy(s, anchor);
        else s.park_pending = true;
        s.active = false;
        s.released = true;
    }
}
std::string copy_collision(std::uint64_t owner, std::uintptr_t context, std::uintptr_t world,
    const std::array<std::uint64_t, 2>* sources, std::size_t count, const CopyPose& pose, const CopyMasks& masks, const CopyRules& rules,
    Handle& out, CopyReport& report) noexcept {
    LastError error;
    out = {};
    report = {};
    try {
        if (!owner || !sources || !count || count > maximum_copied_shapes || !valid(pose)) return "invalid collision copy";
        if (!eligible()) return "owned bodies require the current local client phase outside multiplayer";
        Locked lock(service.lock);
        if (!service.hooked.load(std::memory_order_acquire)) {
            if (service.hook_attempted) return "native body ABI or producer hook unavailable; another producer may own it";
            service.initialization_requested = true;
            return "body_preallocation_unavailable";
        }
        if (!copy_api()) return "the collision copier's bytes do not match this game";
        // No step clock: a copy is made once, here, and pushed by nothing afterwards, so it needs
        // no physics step of any length, only the client's own world and skater read now.
        Anchor anchor;
        if (!capture(anchor)) return "copy_waiting: the local skater and its physics could not be read";
        if (anchor.context != context || anchor.world != world) return "the rays were cast in another world";
        forget_copies(anchor);
        const auto world_current = [&] { return anchor_current(anchor); };
        const auto qualify = [&](const NativeHandle& shape, NativeHandle& body) {
            return body_hit_identity::resolve(anchor.world, anchor.state, shape, body,
                [](std::uintptr_t where, auto& value) { return peek(where, value); }, world_current,
                [&](const NativeHandle& value) { return valid_handle(service.api.shape_valid, value) && world_current(); },
                [&](std::uint32_t index) { return allocated(anchor.state, index); },
                [&](const NativeHandle& value) {
                    return value.world == anchor.world && world_current() && allocated(anchor.state, value.index) &&
                        valid_handle(service.api.body_valid, value) && allocated(anchor.state, value.index) && world_current();
                });
        };
        const auto own = [&](const NativeHandle& body) {
            for (const auto& s : service.slots) if (s.body_observed && s.body.world == body.world && s.body.index == body.index) return true;
            for (const auto& s : copies) if (s.attempted && s.body.world == body.world && s.body.index == body.index) return true;
            return false;
        };
        std::array<NativeHandle, maximum_copied_shapes> chosen{};
        std::array<std::size_t, maximum_copied_shapes> entries{};
        std::size_t picked{};
        for (std::size_t i = 0; i < count; ++i) {
            NativeHandle shape, body;
            std::memcpy(&shape, sources[i].data(), sizeof(shape));
            auto& entry = report.shapes[report.count++];
            if (!qualify(shape, body) || !column(anchor.state, cc::shape_kind_column, shape.index, entry.kind) ||
                !column(anchor.state, cc::shape_geometry_column, shape.index, entry.geometry)) { entry.skip = CopySkip::unqualified; continue; }
            entry.motion = motion_of(anchor.state, body.index);
            if (std::any_of(chosen.begin(), chosen.begin() + picked, [&](const NativeHandle& h) { return h == shape; })) entry.skip = CopySkip::duplicate;
            else if (own(body)) entry.skip = CopySkip::own_body;
            else if (!cc::copyable_kind(entry.kind)) entry.skip = CopySkip::kind;
            else if (rules.still_only && entry.motion != 1) entry.skip = CopySkip::moving;
            else { chosen[picked] = shape; entries[picked++] = i; }
        }
        std::uint32_t free{}, capacity{};
        if (!free_shapes(world, free, capacity)) return "the world's free shape count could not be read";
        report.free_before = free;
        report.capacity = capacity;
        if (!picked) return "nothing the rays hit can be copied";
        // The slot: a released one of this world whose body still holds copies of the most of these sources (only the
        // rest are copied), else one never used, else any released one with room on its body. Copies are never destroyed,
        // so a released body is the only way back to them.
        const auto on_body = [](const CopySlot& s, const NativeHandle& source) {
            for (std::size_t k = 0; k < s.made; ++k) if (s.shapes[k].source == source) return true;
            return false;
        };
        const auto reusable = [&](const CopySlot& s) {
            return s.attempted && s.released && !s.park_pending && copy_body_current(s, anchor) && motion_of(anchor.state, s.body.index) == 2;
        };
        CopySlot* at = nullptr;
        std::size_t best_have{}, best_new{};
        for (auto& s : copies) {
            if (!reusable(s)) continue;
            std::size_t have = 0;
            for (std::size_t k = 0; k < picked; ++k) have += on_body(s, chosen[k]) ? 1 : 0;
            if (have && s.made + (picked - have) <= s.shapes.size() && have > best_have) at = &s, best_have = have, best_new = picked - have;
        }
        if (!at) {
            const auto fresh_slot = std::find_if(copies.begin(), copies.end(), [](const CopySlot& s) { return !s.attempted; });
            if (fresh_slot != copies.end()) at = &*fresh_slot, best_new = picked;
        }
        if (!at)
            for (auto& s : copies)
                if (reusable(s) && s.made + picked <= s.shapes.size()) { at = &s, best_new = picked; break; }
        if (!at) {
            // (Held, or released with their bodies full: copies are never destroyed, only put back to use.)
            const bool any_released = std::any_of(copies.begin(), copies.end(), [&](const CopySlot& s) { return reusable(s); });
            return any_released ? "the released collision copies have no room left for these shapes; all come back when the world changes"
                                : std::format("the {} collision copies are in use (release one); they come back when the world changes", copy_capacity);
        }
        if (free < best_new + cc::free_shape_reserve) return "the world has too few free shapes for these copies";
        auto& s = *at;
        const auto slot = static_cast<std::size_t>(at - copies.data());
        // A body at the identity first, so each copy keeps its source's place in the world; the
        // pose then moves them all together.
        alignas(16) const std::array<float, 8> identity{0, 0, 0, 1, 0, 0, 0, 1};
        if (!s.attempted) {
            s = {};
            s.attempted = true;
            s.world = anchor.world;
            s.state = anchor.state;
            s.context = anchor.context;
            if (!allocate(service.api, world, s.body)) { s = {}; return "the copy body could not be allocated"; }
            if (!copy_body_current(s, anchor) || !set_int(service.api.motion, s.body, 2) || !copy_body_current(s, anchor) ||
                !touch(service.api.clear, s.body) || !vector(service.api.transform, s.body, identity.data()) || !copy_body_current(s, anchor) ||
                motion_of(anchor.state, s.body.index) != 2) {
                park_copy(s, anchor);
                s.released = true;
                return "the copy body could not be made keyframed";
            }
        } else {
            // (Taken again: every shape on it parked first, then the ones asked for put back.)
            park_copy(s, anchor);
            if (!vector(service.api.transform, s.body, identity.data()) || !copy_body_current(s, anchor)) {
                park_copy(s, anchor);
                return "the copy body could not be set back";
            }
        }
        s.owner = owner;
        s.released = false;
        s.handle = {++copy_generation, static_cast<std::uint32_t>(slot)};
        // (Guarded before any copy on it is given a mask: never solid everywhere, not for one physics step.)
        if (rules.guarded) s.guarded = true, guarded_bodies::set(slot, s.world, s.state, s.body.index);
        // What each copy is given: its own masks (its source's, as the copier gave them), the plugin's, or guarded.
        const auto live = [&](const CopyShape& c, std::uint32_t& categories, std::uint32_t& collides) {
            categories = masks.set ? masks.categories : c.categories;
            collides = masks.set ? masks.collides : c.collides;
            if (rules.guarded) categories = 0, collides |= local_actor_categories;
        };
        for (std::size_t k = 0; k < picked; ++k) {
            auto& entry = report.shapes[entries[k]];
            NativeHandle body;
            if (!qualify(chosen[k], body)) { entry.skip = CopySkip::unqualified; continue; }
            CopyShape* c = nullptr;
            for (std::size_t j = 0; j < s.made; ++j)
                if (s.shapes[j].source == chosen[k] && copy_shape_current(s, s.shapes[j].made)) { c = &s.shapes[j]; break; }
            if (c) ++report.reused;
            else {
                std::uint32_t left{}, room{};
                // Each new copy takes one free shape: check again before every one.
                if (s.made >= s.shapes.size() || !free_shapes(world, left, room) || left < 1 + cc::free_shape_reserve) { entry.skip = CopySkip::no_room; continue; }
                NativeHandle made;
                if (!copy_native(copy_call, made, world, s.body, chosen[k]) || !copy_shape_current(s, made) ||
                    std::any_of(s.shapes.begin(), s.shapes.begin() + s.made, [&](const CopyShape& h) { return h.made == made; })) {
                    entry.skip = CopySkip::failed;
                    park_copy(s, anchor);
                    s.released = true;
                    return "the game's copier did not make a shape on the copy body";
                }
                c = &s.shapes[s.made++];
                *c = {};
                c->made = made;
                c->source = chosen[k];
                if (!clear_owner(service.api.owner, c->made) || !column(anchor.state, r::shape_categories, made.index, c->categories) ||
                    !column(anchor.state, r::shape_collides, made.index, c->collides)) {
                    entry.skip = CopySkip::failed;
                    park_copy(s, anchor);
                    s.released = true;
                    return "a copied shape could not be set up";
                }
            }
            std::uint32_t categories{}, collides{};
            live(*c, categories, collides);
            if (!mask(service.api.categories, c->made, categories) || !mask(service.api.collides, c->made, collides) || !copy_shape_current(s, c->made)) {
                entry.skip = CopySkip::failed;
                park_copy(s, anchor);
                s.released = true;
                return "a copied shape could not be set up";
            }
            c->live = true;
            ++report.copied;
        }
        if (!report.copied) { park_copy(s, anchor); s.released = true; return "no copy was made"; }
        alignas(16) const std::array<float, 8> placed{pose.rotation[0], pose.rotation[1], pose.rotation[2], pose.rotation[3],
            pose.position[0], pose.position[1], pose.position[2], 1};
        if (!vector(service.api.transform, s.body, placed.data()) || !copy_body_current(s, anchor)) {
            park_copy(s, anchor);
            s.released = true;
            return "the copy body could not be placed";
        }
        s.active = true;
        if (free_shapes(world, free, capacity)) report.free_after = free;
        out = s.handle;
        return {};
    } catch (...) { return "collision copy failed closed"; }
}
GuardedCopy guarded_copy_body(std::uint64_t owner, const Handle& handle, std::uintptr_t& world, std::uint32_t& body) noexcept {
    // (Not eligible, every copy is released by the next tick (release_copies): none is offered until then.)
    if (!eligible()) return GuardedCopy::gone;
    Locked lock(service.lock);
    const auto* s = copy_lookup(owner, handle);
    if (!s || !s->active) return GuardedCopy::gone;
    if (!s->guarded) return GuardedCopy::not_guarded;
    world = s->world;
    body = s->body.index;
    return GuardedCopy::found;
}
std::string move_copy(std::uint64_t owner, const Handle& handle, const CopyPose& pose) noexcept {
    LastError error;
    try {
        if (!valid(pose)) return "invalid copy pose";
        if (!eligible()) return "owned bodies require the current local client phase outside multiplayer";
        Locked lock(service.lock);
        auto* s = copy_lookup(owner, handle);
        if (!s || !s->active) return "not an active collision copy of this plugin";
        Anchor anchor;
        if (!capture(anchor)) return "body_preallocation_unavailable";
        if (!copy_body_current(*s, anchor)) { s->active = false; return "the copy body is gone"; }
        alignas(16) const std::array<float, 8> placed{pose.rotation[0], pose.rotation[1], pose.rotation[2], pose.rotation[3],
            pose.position[0], pose.position[1], pose.position[2], 1};
        if (!vector(service.api.transform, s->body, placed.data()) || !copy_body_current(*s, anchor)) return "the copy body could not be placed";
        return {};
    } catch (...) { return "collision copy failed closed"; }
}
std::string release_copy(std::uint64_t owner, const Handle& handle) noexcept {
    LastError error;
    try {
        if (GetCurrentThreadId() != service.thread) return "client thread only";
        Locked lock(service.lock);
        auto* s = copy_lookup(owner, handle);
        if (!s) return "not a collision copy of this plugin";
        Anchor anchor;
        if (s->released) return {};
        // (Not read now: left as release_all leaves it.)
        if (eligible() && capture(anchor)) park_copy(*s, anchor);
        else s->park_pending = true;
        s->active = false;
        s->released = true;
        return {};
    } catch (...) { return "collision copy failed closed"; }
}

std::string follow(std::uint64_t owner, const Handle& handle, const body_follow::Attachment& attachment,
    const body_follow::Facts& facts) noexcept {
    using body_follow::Reason;
    LastError error;
    try {
        if (!service.thread || GetCurrentThreadId() != service.thread) return body_follow::name(Reason::not_ready);
        const auto why = eligible() ? body_follow::refusal(facts) : Reason::not_ready;
        if (why == Reason::none) {
            // A renewal of the follow already running changes only its deadline, which only this
            // thread writes, so the shared lock is enough and the motion callback is not held up.
            // A renewal is not a freshness check: the tick retires a body that went away, and the
            // callback proves the body on every step.
            SharedLock shared(service.lock, true);
            auto& f = follow_record;
            const auto now = GetTickCount64();
            auto deadline = f.deadline.load(std::memory_order_relaxed);
            if (followed_rig.load(std::memory_order_relaxed) && f.owner == owner && f.handle == handle && f.attachment == attachment &&
                f.slot < service.slots.size() && service.slots[f.slot].active && !service.slots[f.slot].quarantined &&
                now < deadline && body_follow::extend(deadline, now)) {
                f.deadline.store(deadline, std::memory_order_relaxed);
                return {};
            }
        }
        Locked lock(service.lock);
        auto& f = follow_record;
        const auto now = GetTickCount64();
        // A lease that ran out before follow_check saw it still ends as expired: a late call is
        // told so, never silently renewed past the gap.
        if (followed_rig.load(std::memory_order_relaxed) && now >= f.deadline.load(std::memory_order_relaxed)) end_follow(Reason::expired, true);
        if (handle.slot < follow_ended.size()) {
            auto& ended = follow_ended[handle.slot];
            if (ended.reason != Reason::none && ended.owner == owner && ended.handle == handle) {
                const auto reported = ended.reason;
                ended = {};
                return body_follow::name(reported);
            }
        }
        const bool active = followed_rig.load(std::memory_order_relaxed) != 0;
        const bool ours = active && f.owner == owner && f.handle == handle;
        if (active && !ours) return body_follow::name(Reason::busy);
        // The caller hears the reason now, so an end here leaves nothing to report later.
        if (why != Reason::none) {
            if (ours) end_follow(why, false);
            return body_follow::name(why);
        }
        const auto* s = lookup(owner, handle);
        if (!s || !s->active || s->retained || s->quarantined || !fresh(*s)) {
            if (ours) end_follow(Reason::body_unavailable, false);
            return body_follow::name(Reason::body_unavailable);
        }
        auto deadline = ours ? f.deadline.load(std::memory_order_relaxed) : std::uint64_t{};
        if (!body_follow::extend(deadline, now)) {
            if (ours) end_follow(Reason::not_ready, false);
            return body_follow::name(Reason::not_ready);
        }
        if (ours) {
            f.attachment = attachment;
            f.deadline.store(deadline, std::memory_order_relaxed);
            return {};
        }
        f.owner = owner;
        f.handle = handle;
        f.slot = handle.slot;
        f.attachment = attachment;
        f.deadline.store(deadline, std::memory_order_relaxed);
        follow_ended[handle.slot] = {};
        follow_steps.store(0, std::memory_order_relaxed);
        follow_skipped.store(0, std::memory_order_relaxed);
        follow_teleport_seen.store(false, std::memory_order_relaxed);
        // Last, so the motion callback never sees a rig without the record behind it.
        followed_rig.store(s->anchor.rig, std::memory_order_release);
        return {};
    } catch (...) { return body_follow::name(Reason::not_ready); }
}
void stop_follow(std::uint64_t owner, const Handle& handle) noexcept {
    LastError error;
    if (!service.thread || GetCurrentThreadId() != service.thread) return;
    Locked lock(service.lock);
    if (followed_rig.load(std::memory_order_relaxed) && follow_record.owner == owner && follow_record.handle == handle)
        end_follow(body_follow::Reason::none, false);
    if (handle.slot < follow_ended.size() && follow_ended[handle.slot].owner == owner && follow_ended[handle.slot].handle == handle)
        follow_ended[handle.slot] = {};
}
void follow_check(const body_follow::Facts& facts) noexcept {
    using body_follow::Reason;
    LastError error;
    if (!following() || !service.thread || GetCurrentThreadId() != service.thread) return;
    const auto refused = body_follow::refusal(facts);
    Locked lock(service.lock);
    if (!followed_rig.load(std::memory_order_relaxed)) return;
    if (GetTickCount64() >= follow_record.deadline.load(std::memory_order_relaxed)) end_follow(Reason::expired, true);
    else if (follow_teleport_seen.load(std::memory_order_relaxed)) end_follow(Reason::teleporting, true);
    else if (refused != Reason::none) end_follow(refused, true);
    else if (!eligible()) end_follow(Reason::not_ready, true);
}
// Runs inside the game's skater motion callback, only for the followed rig (the caller compares
// followed_rig first). It only reads: it never writes a slot, blocks, allocates or ends a follow.
// A step it cannot serve keeps the game's own target and is counted, and the client thread
// decides whether the follow goes on. A step past the deadline is not counted: that follow is over.
bool follow_target(std::uintptr_t rig, std::uintptr_t context, const std::array<float, 16>* supplied,
    std::array<float, 16>& target) noexcept {
    if (!rig || rig != followed_rig.load(std::memory_order_relaxed)) return false;
    LastError error;
    SharedLock shared(service.lock, false);
    if (!shared.held) { follow_skipped.fetch_add(1, std::memory_order_relaxed); return false; }
    const auto& f = follow_record;
    if (followed_rig.load(std::memory_order_relaxed) != rig) return false;
    if (f.slot >= service.slots.size()) { follow_skipped.fetch_add(1, std::memory_order_relaxed); return false; }
    const auto& s = service.slots[f.slot];
    if (s.anchor.rig != rig || s.anchor.skater_context != context) { follow_skipped.fetch_add(1, std::memory_order_relaxed); return false; }
    if (GetTickCount64() >= f.deadline.load(std::memory_order_relaxed)) return false;
    std::uint8_t teleport{};
    const bool seen = peek(s.anchor.entity + r::entity_teleport, teleport);
    if (!seen || teleport != 0) {
        if (seen) follow_teleport_seen.store(true, std::memory_order_relaxed);
        follow_skipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    Sample measured;
    if (!supplied || !peek(reinterpret_cast<std::uintptr_t>(supplied), target) ||
        body_follow::first_nonfinite_xyz(target) != body_follow::no_failed_lane ||
        !observe_checked(s, measured, callback_current) ||
        !body_follow::transform(measured, f.attachment.offset_from_com, f.attachment.root_in_body, target)) {
        follow_skipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    follow_steps.fetch_add(1, std::memory_order_relaxed);
    return true;
}
FollowStats follow_stats() noexcept {
    return {follow_ends.load(std::memory_order_relaxed), follow_ended_steps.load(std::memory_order_relaxed),
        follow_ended_skipped.load(std::memory_order_relaxed), follow_last_reason.load(std::memory_order_relaxed)};
}
} // namespace dingosdk::owned_bodies
