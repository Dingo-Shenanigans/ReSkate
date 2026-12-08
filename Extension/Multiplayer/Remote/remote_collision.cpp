#include "remote_collision.h"
#include "Extension/AnimationStudio/anim_core.h"
#include "Extension/Multiplayer/Session/peer_slots.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/no_bail.h"
#include "Engine/Game/Build/20260929/remote_collision.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <set>

namespace dingosdk::multiplayer {
namespace {
using namespace addr::remote_collision;
constexpr std::uintptr_t highest = memory::highest_user_address;
// For the status line, read from the console thread.
std::atomic<int> availability{-1};
std::atomic<bool> local_on{};
std::atomic<unsigned> solid_players{}, capsule_slots{};
// A body or shape of the physics world.
struct Handle {
    std::uintptr_t world{};
    std::uint32_t index = 0xffffffff, generation{};
};
static_assert(sizeof(Handle) == 16);
using WorldOf = std::uintptr_t (*)(std::uintptr_t context);
using AllocateBody = Handle *(*)(std::uintptr_t world, Handle *out);
using SetInt = void (*)(Handle *, int);
using SetFloat = void (*)(Handle *, float);
using Touch = void (*)(Handle *);
using CreateCapsule = Handle *(*)(std::uintptr_t world, Handle *out, const Handle *body, const float *a,
                                  const float *b, float radius);
using SetMask = void (*)(Handle *, const std::uint32_t *);
using SetOwner = void (*)(Handle *, const Handle *);
using SetVector = void (*)(Handle *, const float *);
using Valid = bool (*)(const Handle *);
struct Natives {
    WorldOf world{};
    AllocateBody allocate{};
    SetInt motion{};
    SetFloat body_980{};
    Touch body_aa0{}, wake{};
    CreateCapsule capsule{};
    SetMask categories{}, collides_with{};
    SetOwner owner{};
    SetVector center_of_mass{}, transform{}, linear_velocity{}, angular_velocity{};
    Valid body_valid{}, shape_valid{};
    std::uintptr_t base{};
    int state = -1; // -1 unchecked, 0 unavailable, 1 ready
};
Natives &natives() { static Natives value; return value; }
bool resolve(std::uintptr_t base) noexcept {
    auto &n = natives();
    if (n.state >= 0) return n.state == 1 && n.base == base;
    const std::array contracts{&physics_world, &allocate_body, &set_motion_type, &set_body_980, &clear_body_aa0,
                               &create_capsule, &set_categories, &set_collides_with, &set_shape_owner,
                               &set_center_of_mass, &set_transform, &set_linear_velocity, &set_angular_velocity,
                               &wake_body, &body_valid, &shape_valid};
    n.state = 1;
    for (const auto *contract : contracts) {
        std::array<unsigned char, 32> actual{};
        if (!memory::peek(base + contract->rva, actual) || actual != contract->bytes) n.state = 0;
    }
    availability.store(n.state);
    if (!n.state) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
                     "Player collision is unavailable: this game build's physics code is not the known one.");
        return false;
    }
    const auto at = [&](const game::build::Fingerprint &f) { return base + f.rva; };
    n.base = base;
    n.world = reinterpret_cast<WorldOf>(at(physics_world));
    n.allocate = reinterpret_cast<AllocateBody>(at(allocate_body));
    n.motion = reinterpret_cast<SetInt>(at(set_motion_type));
    n.body_980 = reinterpret_cast<SetFloat>(at(set_body_980));
    n.body_aa0 = reinterpret_cast<Touch>(at(clear_body_aa0));
    n.wake = reinterpret_cast<Touch>(at(wake_body));
    n.capsule = reinterpret_cast<CreateCapsule>(at(create_capsule));
    n.categories = reinterpret_cast<SetMask>(at(set_categories));
    n.collides_with = reinterpret_cast<SetMask>(at(set_collides_with));
    n.owner = reinterpret_cast<SetOwner>(at(set_shape_owner));
    n.center_of_mass = reinterpret_cast<SetVector>(at(set_center_of_mass));
    n.transform = reinterpret_cast<SetVector>(at(set_transform));
    n.linear_velocity = reinterpret_cast<SetVector>(at(set_linear_velocity));
    n.angular_velocity = reinterpret_cast<SetVector>(at(set_angular_velocity));
    n.body_valid = reinterpret_cast<Valid>(at(body_valid));
    n.shape_valid = reinterpret_cast<Valid>(at(shape_valid));
    return true;
}

// Articulated keyframed capsules: torso, head, legs, and skateboard.
struct Part {
    Handle body, shape;
    std::array<float, 3> last{};
    std::uint64_t last_at{};
    bool created{}, solid{};
};
struct Slot {
    std::uintptr_t world{}, context{};
    Part torso, head, legs, board;
    std::uint64_t updated_at{}, retry_at{};
};
PeerStorage<Slot> &slots() { static auto *value = new PeerStorage<Slot>; return *value; }
std::atomic<bool> enabled{true};
std::uint64_t failures{};

struct LeaseBook {
    std::mutex mutex;
    std::set<std::string, std::less<>> plugins;
    std::atomic<bool> active{false};
    std::uintptr_t saved_core{0};
    std::uint8_t saved_byte{0};
    bool has_saved{false};
};
LeaseBook &lease_book() {
    static auto *value = new LeaseBook;
    return *value;
}

std::array<float, 4> quat_from_two_vectors(const std::array<float, 3> &from_in, const std::array<float, 3> &to_in) noexcept {
    const auto norm = [](const std::array<float, 3> &v, const std::array<float, 3> &fb) -> std::array<float, 3> {
        const float l2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        if (!(l2 > 1e-10f) || !std::isfinite(l2)) return fb;
        const float inv = 1.0f / std::sqrt(l2);
        return {v[0] * inv, v[1] * inv, v[2] * inv};
    };
    const auto a = norm(from_in, {0, 1, 0});
    const auto b = norm(to_in, {0, 1, 0});
    const float d = std::clamp(a[0] * b[0] + a[1] * b[1] + a[2] * b[2], -1.0f, 1.0f);
    if (d < -0.9995f) {
        std::array<float, 3> ortho{b[2], 0.0f, -b[0]};
        if (ortho[0] * ortho[0] + ortho[2] * ortho[2] < 1e-6f) ortho = {1.0f, 0.0f, 0.0f};
        ortho = norm(ortho, {1, 0, 0});
        return {ortho[0], ortho[1], ortho[2], 0.0f};
    }
    const std::array<float, 3> c{
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    };
    const float w = 1.0f + d;
    const float n = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2] + w * w);
    if (!(n > 1e-8f) || !std::isfinite(n)) return {0, 0, 0, 1};
    return {c[0] / n, c[1] / n, c[2] / n, w / n};
}

std::uintptr_t current_world(const Natives &n) noexcept {
    __try {
        std::uintptr_t context{};
        if (!memory::peek(n.base + game_context_global, context) || !context) return 0;
        return n.world(context);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
// Guards a handle from before the world at this address was replaced: the shape must still
// have no owner and no categories but ours, and both handles their current generation.
bool still_ours(const Natives &n, const Part &p) noexcept {
    std::uintptr_t state{}, owners{}, categories{};
    std::uint32_t owner{}, category{};
    if (!memory::peek(p.shape.world + 0x28, state) || !memory::peek(state + 0x1008, owners) ||
        !memory::peek(state + 0xfe8, categories) || !memory::peek(owners + std::uintptr_t{p.shape.index} * 4, owner) ||
        !memory::peek(categories + std::uintptr_t{p.shape.index} * 4, category) || owner != 0xffffffff ||
        (category && category != remote_proxy_categories))
        return false;
    __try {
        return n.body_valid(&p.body) && n.shape_valid(&p.shape);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// What the retail skater proxy (0x1043390) does for a remote skater's capsule, without the
// joint that drives it there: a keyframed body with no owner, inert until switched on.
bool create_part(const Natives &n, std::uintptr_t world, Part &part, const float *a, const float *b,
                 float radius) noexcept {
    __try {
        Handle body{}, shape{};
        n.allocate(world, &body);
        n.motion(&body, 2);
        n.body_980(&body, 0.01f);
        n.body_aa0(&body);
        alignas(16) const float origin[4]{};
        n.center_of_mass(&body, origin);
        n.capsule(world, &shape, &body, a, b, radius);
        const Handle none{world, 0xffffffff, 0};
        n.owner(&shape, &none);
        const std::uint32_t off = 0;
        n.categories(&shape, &off);
        n.collides_with(&shape, &off);
        if (!n.body_valid(&body) || !n.shape_valid(&shape)) return false;
        part.body = body;
        part.shape = shape;
        part.created = true;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool place_part(const Natives &n, Part &p, const float *transform, const float *velocity, bool solid) noexcept {
    __try {
        const std::uint32_t in = solid ? remote_proxy_categories : 0, with = solid ? remote_proxy_collides_with : 0;
        alignas(16) const float zero[4]{};
        n.categories(&p.shape, &in);
        n.collides_with(&p.shape, &with);
        if (solid) {
            n.transform(&p.body, transform);
            n.linear_velocity(&p.body, velocity);
            n.angular_velocity(&p.body, zero);
            n.wake(&p.body);
        } else {
            n.linear_velocity(&p.body, zero);
        }
        p.solid = solid;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void switch_off(const Natives &n, Part &p) noexcept {
    if (!p.created || !p.solid) return;
    if (!still_ours(n, p) || !place_part(n, p, nullptr, nullptr, false)) p = {};
}
// Places a part at `position` / `rotation` (x y z w), moving at the speed it moved since the
// last frame (so a push has the player's speed behind it; a jump is a teleport, not a hit).
void move_part(const Natives &n, Part &p, const std::array<float, 3> &position, const std::array<float, 4> &rotation,
               std::uint64_t now) noexcept {
    alignas(16) float velocity[4]{};
    if (p.last_at && now > p.last_at && now - p.last_at < 250000) {
        const float dt = static_cast<float>(now - p.last_at) * 1e-6f;
        float speed2{};
        for (int i = 0; i < 3; ++i) {
            velocity[i] = (position[i] - p.last[i]) / dt;
            speed2 += velocity[i] * velocity[i];
        }
        if (!std::isfinite(speed2) || speed2 > 30.f * 30.f) std::fill(std::begin(velocity), std::end(velocity), 0.f);
    }
    p.last = position;
    p.last_at = now;
    alignas(16) const float transform[8]{rotation[0], rotation[1], rotation[2], rotation[3],
                                         position[0], position[1], position[2], 1.f};
    if (!still_ours(n, p) || !place_part(n, p, transform, velocity, true)) p = {};
}
std::uintptr_t pointer(std::uintptr_t object, std::uintptr_t offset = 0) noexcept {
    std::uintptr_t value{};
    if (object < 0x10000 || object > highest - offset || !memory::peek(object + offset, value) ||
        value < 0x10000 || value > highest - 0x10000) return 0;
    return value;
}
} // namespace

bool poke_byte(std::uintptr_t address, std::uint8_t value) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void *>(address), &value, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool local_allows_player_collision(std::uintptr_t base, std::uintptr_t entity) noexcept {
    if (!entity || pointer(entity) != base + addr::engine::skater_entity_vtable) return false;
    const auto component = pointer(entity, 0x628); // the skater component (entity init 0x53fe80)
    const auto core = pointer(component, 0x70);
    std::uint8_t on{};
    const bool valid_core = component && pointer(component) == base + addr::engine::skater_component_vtable && core &&
                            pointer(core) == base + addr::no_bail::bail_core_vtable &&
                            memory::peek(core + core_party_collision, on);
    if (!valid_core) {
        local_on.store(false, std::memory_order_relaxed);
        return false;
    }

    auto &lb = lease_book();
    const bool leased = lb.active.load(std::memory_order_acquire);
    if (leased) {
        std::lock_guard lock(lb.mutex);
        if (lb.active.load(std::memory_order_relaxed)) {
            if (!lb.has_saved || lb.saved_core != core) {
                lb.saved_core = core;
                lb.saved_byte = on;
                lb.has_saved = true;
            }
            if (!on && poke_byte(core + core_party_collision, 1)) on = 1;
        }
    } else if (lb.has_saved) {
        std::lock_guard lock(lb.mutex);
        if (lb.has_saved && !lb.active.load(std::memory_order_relaxed) && lb.saved_core == core) {
            const std::uint8_t restore = lb.saved_byte;
            lb.has_saved = false;
            lb.saved_core = 0;
            if (poke_byte(core + core_party_collision, restore)) on = restore;
        }
    }

    const bool allows = on != 0;
    local_on.store(allows, std::memory_order_relaxed);
    return allows;
}

void set_remote_collision_lease(std::string_view plugin_id, bool active) {
    if (plugin_id.empty()) return;
    auto &lb = lease_book();
    std::lock_guard lock(lb.mutex);
    if (active) lb.plugins.emplace(plugin_id);
    else lb.plugins.erase(std::string(plugin_id));
    lb.active.store(!lb.plugins.empty(), std::memory_order_release);
}

bool remote_collision_lease_active() noexcept {
    return lease_book().active.load(std::memory_order_acquire);
}

void release_remote_collision_leases() {
    auto &lb = lease_book();
    std::lock_guard lock(lb.mutex);
    lb.plugins.clear();
    lb.active.store(false, std::memory_order_release);
}

void update_remote_collision(std::uintptr_t base, std::uintptr_t context, const Pose &pose, bool solid,
                             std::uint64_t now) noexcept {
    try {
        auto &s = slots().current();
        solid = solid && enabled.load(std::memory_order_relaxed);
        const bool any_solid = s.torso.solid || s.head.solid || s.legs.solid || s.board.solid;
        if (!solid && !any_solid) return; // nothing to do for players out of reach
        if (!resolve(base)) return;
        const auto &n = natives();
        const auto world = current_world(n);
        if (!world) return; // kept as they are until the physics is back or replaced
        if (s.world != world || s.context != context) {
            if (s.world == world) {
                switch_off(n, s.torso);
                switch_off(n, s.head);
                switch_off(n, s.legs);
                switch_off(n, s.board);
            }
            s = {};
            s.world = world;
            s.context = context;
        }
        s.updated_at = now;
        if (!solid) {
            switch_off(n, s.torso);
            switch_off(n, s.head);
            switch_off(n, s.legs);
            switch_off(n, s.board);
            return;
        }
        if ((!s.torso.created || !s.head.created || !s.legs.created || !s.board.created) && now >= s.retry_at) {
            alignas(16) const float torso_a[4]{0, -0.25f, 0, 0}, torso_b[4]{0, 0.30f, 0, 0};
            alignas(16) const float head_a[4]{0, -0.05f, 0, 0}, head_b[4]{0, 0.10f, 0, 0};
            alignas(16) const float legs_a[4]{0, 0.10f, 0, 0}, legs_b[4]{0, 0.78f, 0, 0};
            alignas(16) const float back[4]{0, 0.06f, -0.38f, 0}, front[4]{0, 0.06f, 0.38f, 0};
            if ((!s.torso.created && !create_part(n, world, s.torso, torso_a, torso_b, 0.24f)) ||
                (!s.head.created && !create_part(n, world, s.head, head_a, head_b, 0.15f)) ||
                (!s.legs.created && !create_part(n, world, s.legs, legs_a, legs_b, 0.22f)) ||
                (!s.board.created && !create_part(n, world, s.board, back, front, 0.11f))) {
                s.retry_at = now + 5000000;
                if (failures++ < 5)
                    logging::log(logging::Level::warning, logging::Channel::runtime,
                                 "Player collision: a collision capsule could not be created; trying again in 5 s.");
            }
        }

        // Compute articulated torso, head, and legs world transforms from live Pose::skater when available.
        std::array<float, 3> torso_pos{pose.root.position[0], pose.root.position[1] + 1.10f, pose.root.position[2]};
        std::array<float, 4> torso_rot{0, 0, 0, 1};
        std::array<float, 3> head_pos{pose.root.position[0], pose.root.position[1] + 1.62f, pose.root.position[2]};
        std::array<float, 4> head_rot{0, 0, 0, 1};
        std::array<float, 3> legs_pos = pose.root.position;
        std::array<float, 4> legs_rot{0, 0, 0, 1};

        if (pose.skater.size() > 103) {
            thread_local std::vector<anim_studio::Joint> sk;
            sk.clear();
            sk.reserve(pose.skater.size());
            for (const auto &t : pose.skater) sk.push_back({t.scale, t.rotation, t.position});
            const auto hips = anim_studio::world(sk, 7);
            const auto chest = anim_studio::world(sk, 44);
            const auto head = anim_studio::world(sk, 103);
            if (anim_studio::finite(hips) && anim_studio::finite(chest)) {
                torso_pos = {
                    0.5f * (hips.position[0] + chest.position[0]),
                    0.5f * (hips.position[1] + chest.position[1]),
                    0.5f * (hips.position[2] + chest.position[2]),
                };
                torso_rot = quat_from_two_vectors({0, 1, 0}, {
                    chest.position[0] - hips.position[0],
                    chest.position[1] - hips.position[1],
                    chest.position[2] - hips.position[2],
                });
                if (pose.skater.size() > 343) {
                    const auto rfoot = anim_studio::world(sk, 10);
                    const auto lfoot = anim_studio::world(sk, 343);
                    if (anim_studio::finite(rfoot) && anim_studio::finite(lfoot)) {
                        legs_pos = {
                            0.5f * (rfoot.position[0] + lfoot.position[0]),
                            0.5f * (rfoot.position[1] + lfoot.position[1]),
                            0.5f * (rfoot.position[2] + lfoot.position[2]),
                        };
                        legs_rot = quat_from_two_vectors({0, 1, 0}, {
                            hips.position[0] - legs_pos[0],
                            hips.position[1] - legs_pos[1],
                            hips.position[2] - legs_pos[2],
                        });
                    }
                }
            }
            if (anim_studio::finite(head)) {
                head_pos = head.position;
                head_rot = head.rotation;
            }
        }

        if (s.torso.created) move_part(n, s.torso, torso_pos, torso_rot, now);
        if (s.head.created) move_part(n, s.head, head_pos, head_rot, now);
        if (s.legs.created) move_part(n, s.legs, legs_pos, legs_rot, now);
        if (s.board.created) {
            // Solid while near its skater (within 12 m covers riding, carrying, swings, and bails).
            float apart{};
            if (!pose.board.empty())
                for (unsigned i = 0; i < 3; ++i) {
                    const float d = pose.board.front().position[i] - pose.root.position[i];
                    apart += d * d;
                }
            if (pose.board.empty() || !(apart <= 12.0f * 12.0f)) switch_off(n, s.board);
            else move_part(n, s.board, pose.board.front().position, pose.board.front().rotation, now);
        }
    } catch (...) {}
}

void clear_remote_collision(std::uintptr_t base) noexcept {
    auto &s = slots().current();
    if ((!s.torso.solid && !s.head.solid && !s.legs.solid && !s.board.solid) || !resolve(base)) return;
    const auto &n = natives();
    if (const auto world = current_world(n); !world) return;
    else if (world != s.world) {
        s = {};
        return;
    }
    switch_off(n, s.torso);
    switch_off(n, s.head);
    switch_off(n, s.legs);
    switch_off(n, s.board);
}

void expire_remote_collision(std::uintptr_t base, std::uint64_t now) noexcept {
    auto &n = natives();
    if (n.state != 1 || n.base != base) return;
    std::uintptr_t world = 0;
    bool looked = false;
    unsigned solid{}, allocated{};
    for (auto &s : slots().slots) {
        allocated += s.torso.created || s.head.created || s.legs.created || s.board.created;
        if (!s.torso.solid && !s.head.solid && !s.legs.solid && !s.board.solid) continue;
        ++solid;
        if (now - s.updated_at < 250000) continue;
        if (!looked) { world = current_world(n); looked = true; }
        if (!world) continue;
        if (world != s.world) {
            s = {};
            continue;
        }
        switch_off(n, s.torso);
        switch_off(n, s.head);
        switch_off(n, s.legs);
        switch_off(n, s.board);
    }
    solid_players.store(solid, std::memory_order_relaxed);
    capsule_slots.store(allocated, std::memory_order_relaxed);
}

void set_remote_collision_enabled(bool on) noexcept { enabled.store(on, std::memory_order_relaxed); }
bool remote_collision_enabled() noexcept { return enabled.load(std::memory_order_relaxed); }

std::string remote_collision_status() {
    const auto state = availability.load();
    return std::format("Player collision: {}, {}; your party collision is {} (the game's Enable Party Collision "
                       "setting, shown while the playercollision feature is on); {} solid player(s), {} slot(s) "
                       "with capsules.",
                       state < 0 ? "not used yet" : state ? "available" : "unavailable for this game build",
                       remote_collision_enabled() ? "on" : "off (mp collision on)",
                       local_on.load() ? "on" : "off", solid_players.load(), capsule_slots.load());
}
} // namespace dingosdk::multiplayer
