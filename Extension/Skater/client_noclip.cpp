#include "kept_place.h"
#include "air_timing.h"
#include "flight_record.h"
#include "loose_board.h"
#include "plant_record.h"
#include "plant_search.h"
#include "warp_speed.h"
#include "client_source_spawn.h"
#include "skater_push.h"
#include "client_source_spawn_internal.h"
#include "no_bail.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "offboard_flight.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/launches.h"
#include "Engine/Game/Build/20260929/skater_proxy.h"
#include "Engine/Game/Build/20260929/skater_animation_root.h"
#include "Engine/Game/Build/20260929/no_bail.h"
#include "Engine/Game/Build/20260929/offboard_flight.h"
#include "Engine/Game/Build/20260929/skater_state.h"
#include "Engine/Game/Build/20260929/skater_warp_fields.h"
#include "Engine/Game/Build/20260929/rigid_bodies.h"
#include "Engine/Game/Build/20260929/remote_collision.h"
#include "Engine/Game/Build/supported_build.h"
#include "free_flight.h"
#include "Engine/Game/Multiplayer/session_competition.h"
#include "Extension/World/doorways.h"
#include "Extension/World/loose_rules.h"
#include "Extension/World/owned_bodies.h"
#include "Extension/Trainer/trainer_jump.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace dingosdk::client_source::detail {
namespace wf = addr::skater_warp_fields;
namespace {
// Physics bodies already verified writable (a VirtualQuery each), so the
// every-frame and every-simulation-step body reads below skip that system call.
// A body at a new address, and every body once a second, is checked again.
// Only touched with SourceState::busy held, which every caller holds.
struct WritableBodies {
    std::array<std::uintptr_t, 32> bodies{};
    ULONGLONG until{};
};
WritableBodies& writable_bodies() { static WritableBodies value; return value; }
bool body_writable(std::size_t index, std::uintptr_t body) {
    auto& cache = writable_bodies();
    const auto now = GetTickCount64();
    if (now >= cache.until) {
        cache.bodies = {};
        cache.until = now + 1000;
    }
    if (cache.bodies[index] == body) return true;
    if (!source_writable(body + wf::body_flags, 0x20)) return false;
    cache.bodies[index] = body;
    return true;
}
bool copy_to(std::uintptr_t address, const void* data, std::size_t size) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), data, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// A body of the physics world, as a handle (remote_collision.h), and the world's own setters for one: its transform
// ({quaternion x y z w, place x y z 1}), its velocity and its spin, for any motion type.
struct WorldBody {
    std::uintptr_t world{};
    std::uint32_t index = 0xffffffff, generation{};
};
static_assert(sizeof(WorldBody) == 16);
struct WorldSetters {
    using Set = void (*)(WorldBody*, const float*);
    using Valid = bool (*)(const WorldBody*);
    Set transform{}, velocity{}, spin{};
    Valid valid{};
};
// The setters, when the game's code at each is as it was read (checked once per game; asked only under the warp's lock).
const WorldSetters* world_setters(std::uintptr_t base) noexcept {
    namespace rc = addr::remote_collision;
    static WorldSetters setters;
    static std::uintptr_t checked{};
    static bool held{};
    if (checked != base) {
        checked = base;
        held = true;
        for (const auto* contract : {&rc::set_transform, &rc::set_linear_velocity, &rc::set_angular_velocity, &rc::body_valid}) {
            std::array<unsigned char, 32> actual{};
            if (!memory::peek(base + contract->rva, actual) || actual != contract->bytes) held = false;
        }
        setters.transform = reinterpret_cast<WorldSetters::Set>(base + rc::set_transform.rva);
        setters.velocity = reinterpret_cast<WorldSetters::Set>(base + rc::set_linear_velocity.rva);
        setters.spin = reinterpret_cast<WorldSetters::Set>(base + rc::set_angular_velocity.rva);
        setters.valid = reinterpret_cast<WorldSetters::Valid>(base + rc::body_valid.rva);
    }
    return held ? &setters : nullptr;
}
// One body set in the physics world through its handle (at `handle_at`): its transform, velocity and, when given, spin.
bool set_in_world(const WorldSetters& setters, std::uintptr_t handle_at, const float* transform, const float* velocity,
                  const float* spin) noexcept {
    __try {
        WorldBody body = *reinterpret_cast<const WorldBody*>(handle_at);
        if (!body.world || !setters.valid(&body)) return false;
        setters.transform(&body, transform);
        setters.velocity(&body, velocity);
        if (spin) setters.spin(&body, spin);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// debug_write for a physics body field inside the region debug_noclip_bodies
// verified writable: a guarded copy and read-back instead of VirtualQuery,
// WriteProcessMemory and a ReadProcessMemory on every simulation step.
template<class T> void body_write(std::uintptr_t address, const T& value) {
    source_require(source_range(address, sizeof(T)) && copy_to(address, &value, sizeof(T)), "Debug setting write failed.");
    T written{};
    source_require(memory::peek(address, written) && written == value, "Debug setting write could not be verified.");
}
// The skater's physics step length (s), 30 Hz or 60 Hz as the game is set; 0 when it cannot be read.
float physics_step_length(std::uintptr_t context) noexcept {
    float seconds{};
    if (!context || !memory::peek(context + addr::rigid_bodies::context_seconds, seconds) || !(seconds > 0.0f && seconds <= 0.1f)) return 0.0f;
    return seconds;
}
// (Where a limit needs a length all the same: the longer of the game's two, so it is loose rather than too tight.)
float physics_step_length_or_longest(std::uintptr_t context) noexcept {
    const float seconds = physics_step_length(context);
    return seconds > 0.0f ? seconds : 1.0f / 30.0f;
}
}
std::atomic<bool>& noclip_hold_flag() { static std::atomic<bool> value{}; return value; }
bool noclip_held() noexcept { return noclip_hold_flag().load(std::memory_order_acquire); }
void debug_stop_noclip(InteractiveDebug& debug) noexcept {
    debug.noclip = false;
    debug.noclip_entity = 0;
    debug.noclip_velocity.valid = false;
    clear_no_bail_flight();
}
NoclipBodies debug_noclip_bodies(std::uintptr_t base, std::uintptr_t client, std::uintptr_t entity) {
    overlay::DebugModel skater;
    (void)debug_skater(base, client, skater);
    source_require(skater.skater_identity == entity, "Skater changed; flight stopped.");
    SourceReader reader;
    const auto collection = reader.pointer(entity, 0x70);
    const auto component = reader.pointer(entity, 0x628);
    source_require(reader.pointer(component) == base + addr::engine::skater_component_vtable && reader.pointer(component, 0x18) == collection,
        "Skater physics ownership changed.");
    NoclipBodies result;
    result.root = skater.skater_position;
    result.core = reader.pointer(component, 0x70);
    source_require(reader.pointer(result.core) == base + addr::no_bail::bail_core_vtable, "Skater physics is unavailable.");
    const auto board = reader.pointer(reader.pointer(result.core, 0x430), 0x18);
    result.rig_wrapper = reader.pointer(result.core, 0x438);
    const auto rig = reader.pointer(result.rig_wrapper, addr::skater_state::rig_physics_offset);
    result.context = reader.pointer(result.core, 0x3c0);
    source_require(reader.pointer(result.rig_wrapper) == result.context && reader.pointer(result.rig_wrapper, 0x4630) == result.core,
        "Skater motion ownership changed.");
    result.seconds = reader.value<float>(result.context, addr::rigid_bodies::context_seconds);
    source_require(std::isfinite(result.seconds) && result.seconds >= 0 && result.seconds <= .1f, "Invalid physics timestep.");
    result.offboard = reader.pointer(reader.pointer(result.core, wf::core_state_now)) == base + addr::offboard_flight::offboard_flight_vtable;
    // Read the committed native state, not the selector's proposed next state
    // (which is remapped by its caller and may be stale between selections).
    const auto physics = reader.value<std::uint32_t>(result.context, addr::skater_state::physics_state_offset);
    result.wipeout = physics == addr::no_bail::wipeout_physics_state ||
        physics == addr::no_bail::offboard_physics_state;
    source_require(reader.pointer(board) == base + spawn::board_physics_vtable && reader.pointer(rig) == base + spawn::rig_physics_vtable,
        "Unsupported board or skeleton physics.");
    const auto board_parts = reader.pointer(board, 0x20), rig_parts = reader.pointer(rig, 0x20);
    source_require(reader.value<std::uint32_t>(board_parts, 0) == 9 && reader.value<std::uint32_t>(rig_parts, 0) == 26,
        "Unsupported physics body layout.");
    for (std::size_t i = 0; i < result.parts.size(); ++i) {
        const auto body = i < 9 ? board_parts + i * 0x130 : rig_parts + (i - 8) * 0x130;
        source_require(reader.pointer(body, 0x10) == (i < 9 ? board : rig) && body_writable(i, body),
            "Physics body ownership changed.");
        const auto velocity = reader.value<std::array<float, 3>>(body, 0x70);
        for (const auto v : velocity) source_require(std::isfinite(v) && std::abs(v) <= 100000,
            "Invalid physics velocity.");
        result.parts[i] = body;
    }
    result.board_height = reader.value<float>(board_parts, 0x54);
    source_require(std::isfinite(result.board_height) && std::abs(result.board_height) <= 1000000, "Invalid board altitude.");
    reader.verify();
    return result;
}
namespace {
std::array<float, 3> flown_velocity(const std::array<float, 3>& keys) noexcept;
void noclip_apply_velocity(std::uintptr_t core) noexcept {
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || !state.velocity_guard_active.load(std::memory_order_acquire) ||
        state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    auto& debug = state.trial.debug;
    const auto apply_boost = [&](InteractiveDebug::VelocityRequest& boost, std::uint64_t& updates, bool up, bool offboard = false) {
        if (!boost.valid || boost.core != core) return;
        try {
            source_require(session_boosts_allowed(), "Boosts are disabled while competition physics are on.");
            if (offboard && boost.applied && GetTickCount64() >= boost.expires) {
                boost.valid = false;
                state.offboard_boost_core.store(0, std::memory_order_release);
                return;
            }
            source_require(GetTickCount64() < boost.expires, "Velocity boost timed out.");
            const auto bodies = debug_noclip_bodies(state.trial.base, boost.client, boost.entity);
            source_require(bodies.core == core, "Skater physics was replaced before the velocity boost could apply.");
            source_require(offboard ? (boost.applied || bodies.offboard || bodies.wipeout) : !bodies.offboard,
                offboard ? "Off-board Up Boost requires walking, falling or gliding." :
                "Velocity boosts require the skater to be on the board.");
            source_require(!debug.noclip && !debug.park_editor, "Velocity boost cancelled while editing or flying.");
            SourceReader reader;
            source_require(reader.value<std::uint8_t>(boost.entity, 0x7e0) == 0,
                "Wait for the current teleport before using velocity boosts.");
            std::array<std::array<float, 3>, 32> velocities{};
            std::array<std::uint32_t, 32> flags{};
            const std::size_t first = offboard ? 9 : 0; // Leave the carried/detached board alone.
            if (offboard && !boost.applied) {
                const auto current_up = reader.value<float>(bodies.parts[9], 0x74);
                boost.velocity[1] = std::max(boost.velocity[1], current_up + boost.velocity[1]);
            }
            for (std::size_t i = first; i < bodies.parts.size(); ++i) {
                velocities[i] = reader.value<std::array<float, 3>>(bodies.parts[i], 0x70);
                flags[i] = reader.value<std::uint32_t>(bodies.parts[i], 0x60);
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    if (offboard && axis == 1) velocities[i][axis] = std::max(velocities[i][axis], boost.velocity[1]);
                    else velocities[i][axis] += boost.velocity[axis];
                    source_require(std::isfinite(velocities[i][axis]) && std::abs(velocities[i][axis]) <= 100000,
                        "Velocity boost produced an invalid physics velocity.");
                }
            }
            reader.verify();
            if (offboard && bodies.offboard)
                source_require(ensure_offboard_up_velocity(state.trial.base, core, bodies.context,
                    bodies.rig_wrapper, boost.velocity[1]), "Off-board boost motion ownership changed.");
            for (std::size_t i = first; i < bodies.parts.size(); ++i) {
                body_write(bodies.parts[i] + wf::body_velocity, velocities[i]);
                body_write(bodies.parts[i] + wf::body_flags, flags[i] | wf::body_flag_velocity);
            }
            if (offboard) {
                if (!boost.applied) {
                    ++updates;
                    boost.applied = true;
                    boost.expires = GetTickCount64() + 180;
                    debug.status = "Off-board up velocity added.";
                }
            } else {
                boost.valid = false;
                ++updates;
                debug.status = up ? "Up velocity added." : "Forward velocity added.";
            }
        } catch (const SourceGuard& issue) {
            boost.valid = false;
            if (offboard) state.offboard_boost_core.store(0, std::memory_order_release);
            debug.status = issue.message;
            if (offboard) logging::write(logging::Level::warning, logging::Channel::skater, issue.message);
        } catch (...) {
            boost.valid = false;
            if (offboard) state.offboard_boost_core.store(0, std::memory_order_release);
            debug.status = "Velocity boost failed during the physics update.";
            if (offboard) logging::write(logging::Level::warning, logging::Channel::skater, debug.status);
        }
    };
    apply_boost(debug.forward_velocity, debug.forward_velocity_updates, false);
    apply_boost(debug.up_velocity, debug.up_velocity_updates, true);
    apply_boost(debug.offboard_up_velocity, debug.offboard_up_velocity_updates, true, true);
    const auto& request = debug.noclip_velocity;
    if (!debug.noclip || !request.valid || request.core != core) return;
    try {
        source_require(session_noclip_allowed(), "Noclip is disabled while competition physics are on.");
        if (GetTickCount64() >= request.expires) { debug_stop_noclip(debug); debug.status = "Flight input timed out."; return; }
        const auto bodies = debug_noclip_bodies(state.trial.base, request.client, request.entity);
        source_require(bodies.core == core, "Skater physics was replaced; flight stopped.");
        SourceReader reader;
        source_require(reader.value<std::uint8_t>(request.entity, 0x7e0) == 0,
            "A teleport started; flight stopped.");
        for (float v : request.velocity) source_require(std::isfinite(v) && std::abs(v) <= 6000, "Invalid flight input.");
        reader.verify();
        if (bodies.seconds == 0) { debug.noclip_altitude_valid = false; return; }
        // Off-board the native drive only chases the motion target through a
        // spring, at a capped walking speed while grounded. Give the skeleton
        // bodies the flight velocity directly so the root (and the camera) keeps
        // up at any speed and stops dead on release. The carried/detached board
        // is left alone; its bodies only receive velocity while riding.
        const float height = bodies.offboard ? bodies.root[1] : bodies.board_height;
        source_require(std::isfinite(height) && std::abs(height) <= 1000000, "Invalid flight altitude.");
        if (!debug.noclip_altitude_valid || debug.noclip_altitude_offboard != bodies.offboard) {
            debug.noclip_altitude = height;
            debug.noclip_altitude_offboard = bodies.offboard;
        }
        debug.noclip_altitude_valid = true;
        debug.noclip_altitude = std::clamp(debug.noclip_altitude, height - 3.0f, height + 3.0f);
        // (A plugin flying the skater it holds, reskate.skater.fly: its velocity, read each step, so
        // the skater moves as the plugin says between the ticks the flight keys are read on.)
        const auto wanted = flown_velocity(request.velocity);
        for (float v : wanted) source_require(std::isfinite(v) && std::abs(v) <= 6000, "Invalid flight input.");
        auto velocity = wanted;
        // Correct gravity drift without changing world gravity or teleporting.
        velocity[1] += std::clamp((debug.noclip_altitude - height) * 12.0f, -8.0f, 8.0f);
        debug.noclip_altitude += wanted[1] * bodies.seconds;
        // Match native velocity writers: XYZ at +70 and dirty bit 8 at +60.
        // Preserve W, angular velocity, transforms, contacts and other flags.
        // Runs after the simulation's movement-state update.
        for (std::size_t i = bodies.offboard ? 9 : 0; i < bodies.parts.size(); ++i) {
            const auto body = bodies.parts[i];
            const auto flags = reader.value<std::uint32_t>(body, 0x60);
            body_write(body + wf::body_velocity, velocity);
            body_write(body + wf::body_flags, flags | wf::body_flag_velocity);
        }
        ++debug.noclip_velocity_updates;
    } catch (const SourceGuard& issue) { debug_stop_noclip(debug); debug.status = issue.message; }
      catch (...) { debug_stop_noclip(debug); debug.status = "Flight stopped after a physics error."; }
}
// Trainer: called after each physics update (see set_physics_step_callback).
std::atomic<void (*)(std::uintptr_t) noexcept> physics_step_callback{};
struct JumpScale {
    std::atomic<bool> pending{};
    std::uintptr_t client{}, entity{}, core{};
    ULONGLONG expires{};
    float factor{1};
    std::atomic<int> outcome{};
    std::atomic<float> up_speed{};
};
JumpScale& jump_scale() { static auto* value = new JumpScale; return *value; }
// The trainer's hippy jump height: scale the upward velocity the game gave the off-board skater.
void trainer_apply_jump_scale(std::uintptr_t core) noexcept {
    auto& j = jump_scale();
    if (!j.pending.load(std::memory_order_acquire) || j.core != core) return;
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    j.pending.store(false, std::memory_order_release);
    try {
        if (GetTickCount64() >= j.expires) { j.outcome.store(-3); return; }
        const auto bodies = debug_noclip_bodies(state.trial.base, j.client, j.entity);
        source_require(bodies.core == core, "Skater physics was replaced.");
        // On the board the game drives a jump along its own path and undoes a velocity change.
        if (!bodies.offboard) { j.outcome.store(-2); return; }
        float before{};
        const bool scaled = scale_offboard_up_velocity(state.trial.base, core, bodies.context, bodies.rig_wrapper, j.factor, &before);
        j.up_speed.store(before);
        j.outcome.store(scaled ? 2 : before < 0.5f ? -1 : -2);
    } catch (...) { j.outcome.store(-3); }
}
// The trainer's push speed. On the board the game steers the skater to the speed its trick
// scripts ask for (context +0x17f4) and never runs its own code for the push tuning values.
// Measured: a tapped push asks for the skater's own speed kept between 4 and about 9.5 m/s, a
// held one walks up 4.95, 6.98, 8.5 and 9.1 m/s, and the game holds that speed for about six
// seconds after the last push before the skater coasts. A multiplier on that target would
// feed back (the target follows the speed: x2 ran away to 17 m/s), so after each physics step
// of a riding skater:
//  - `factor` over 1: once the game has the skater at its tap speed it is carried on to
//    4 m/s x factor; a held push that has reached the game's last step is carried on to that
//    step x factor, and stays there while the game holds its own;
//  - `factor` under 1: the skater is held down to the game's target x factor (it then never
//    reaches the speed the next step would need, so nothing feeds back).
// Auto push: the game hands its flag to the animation and nothing comes of it (measured: the
// same coast-down with it on). With `cruise` set, a rolling skater that is not braking gains
// speed up to it.
constexpr float push_gain = 0.2f;    // m/s the game's own push gains each physics step (0 to 4 m/s in 19 steps)
constexpr float tap_speed = 4.0f;    // m/s the game's tapped push settles at
constexpr float last_step = 0.95f;   // of the stock top pushing speed: the game's last step is 9.1 of 9.25 m/s
constexpr float cruise_gain = 0.15f; // m/s each physics step: the game steers the speed back toward its own, so less does nothing
constexpr int held_steps = 36;       // a push flagged this long is held (a tap lasts 19 steps)
constexpr int hold_steps = 360;      // how long after a push the game holds its speed
struct PushSpeed {
    std::atomic<float> factor{1}, stock{9.25f}, cruise{};
    std::uintptr_t client{}, entity{};
    std::atomic<ULONGLONG> expires{};
    // A plugin's cruise control (set_plugin_cruise): the speed to ride at (0 none), whether it may
    // ease the skater off, and until when it holds.
    std::atomic<float> plugin{};
    std::atomic<bool> plugin_slow{};
    std::atomic<ULONGLONG> plugin_expires{};
    // Physics thread only.
    int pushing{}, since_push{hold_steps};
    bool carried{}; // a held push is being carried past the game's last step
    float reached{}; // the speed pushing has been carried to past the game's own ceiling (0: none)
};
PushSpeed& push_speed() { static auto* value = new PushSpeed; return *value; }
void trainer_push_speed(std::uintptr_t core) noexcept {
    auto& p = push_speed();
    const float factor = p.factor.load(std::memory_order_relaxed), cruise = p.cruise.load(std::memory_order_relaxed);
    const ULONGLONG ticks = GetTickCount64();
    const float plugin = ticks < p.plugin_expires.load(std::memory_order_acquire) ? p.plugin.load(std::memory_order_relaxed) : 0.0f;
    const bool plugin_slow = plugin > 0 && p.plugin_slow.load(std::memory_order_relaxed);
    if ((factor == 1 && cruise <= 0 && plugin <= 0) || ticks >= p.expires.load(std::memory_order_acquire)) return;
    const auto watch = watched_physics_state();
    if (!watch.valid || watch.state != 100) return; // riding the ground
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, p.client, p.entity);
        if (bodies.core != core || bodies.offboard || bodies.parts.empty()) return;
        SourceReader reader;
        const float target = reader.value<float>(bodies.context, 0x17f4);
        // What the game's brake code tests: a brake held (bit 2) or one squeezed by some amount (bit 1, +0x1880).
        const auto requests = reader.value<std::uint32_t>(bodies.context, 0x13c4);
        const bool braking = (requests & 4u) != 0 || ((requests & 2u) != 0 && std::abs(reader.value<float>(bodies.context, 0x1880)) > 0.05f);
        std::array<std::array<float, 3>, 32> velocities{};
        std::array<std::uint32_t, 32> flags{};
        const auto count = std::min<std::size_t>(bodies.parts.size(), velocities.size());
        for (std::size_t i = 0; i < count; ++i) {
            velocities[i] = reader.value<std::array<float, 3>>(bodies.parts[i], 0x70);
            flags[i] = reader.value<std::uint32_t>(bodies.parts[i], 0x60);
        }
        reader.verify();
        if (requests & 0x40u) { // the push request the game's own push code tests
            ++p.pushing;
            p.since_push = 0;
        } else {
            p.pushing = 0;
            if (p.since_push < hold_steps) ++p.since_push;
        }
        const float speed = std::sqrt(velocities[0][0] * velocities[0][0] + velocities[0][2] * velocities[0][2]);
        if (!(speed >= 0.5f) || !(speed < 1000.0f)) return;
        const float stock = p.stock.load(std::memory_order_relaxed);
        const bool pushed = target > 0.5f && target < 100.0f && p.since_push < hold_steps; // the game is holding a push speed
        const bool at_last_step = pushed && target >= stock * last_step && speed >= target * 0.9f;
        if (braking || !at_last_step) p.carried = false;
        else if (p.pushing >= held_steps) p.carried = true;
        float change = 0;
        // The push class's speeds (the trainer raises those) are what a push aims for, but the
        // game's speed model settles near 10 to 11 m/s however high they are (measured with them at
        // 360 to 860 m/s: its own target stayed at 9.6 to 10 m/s). Past the stock ceiling a push is
        // carried on here, at the game's own gain, to the stock ceiling x factor, and that speed
        // is kept for as long as the game keeps a pushed speed.
        const float ceiling = stock * factor;
        if (braking || factor <= 1 || p.since_push >= hold_steps || speed < stock * 0.85f) p.reached = 0;
        if (braking) {
        } else if (factor > 1 && p.pushing > 0 && speed >= stock * 0.85f && speed < ceiling) {
            change = std::min(push_gain, ceiling - speed);
            p.reached = std::max(p.reached, speed + change);
        } else if (factor > 1 && p.reached > speed && p.since_push < hold_steps) {
            change = std::min(push_gain, p.reached - speed);
        } else if (pushed && factor < 1 && speed > target * factor && speed <= target * 1.1f) {
            change = -std::min(push_gain, speed - target * factor); // pushed speed only: a hill's is faster than the target
        } else if (plugin_slow && !pushed && speed > plugin + 0.3f) {
            change = -std::min(0.1f, speed - plugin); // riding up on what it keeps pace with: ease off (never while pushing)
        } else if (plugin > 0 && speed >= 1.0f && speed < plugin) {
            change = std::min(cruise_gain, plugin - speed); // a plugin's cruise control, before auto push
        } else if (cruise > 0 && speed >= 1.0f && speed < cruise) {
            change = std::min(cruise_gain, cruise - speed);
        }
        if (std::abs(change) < 0.005f) return;
        const float scale = (speed + change) / speed;
        // Like the native velocity writers: XYZ at +70 and the dirty bit 8 at +60.
        for (std::size_t i = 0; i < count; ++i) {
            velocities[i][0] *= scale;
            velocities[i][2] *= scale;
            body_write(bodies.parts[i] + wf::body_velocity, velocities[i]);
            body_write(bodies.parts[i] + wf::body_flags, flags[i] | wf::body_flag_velocity);
        }
    } catch (...) {}
}
// A plugin's push (skater_push.h), written by the next on-board physics step.
struct PushVelocity {
    std::atomic<bool> pending{};
    std::uintptr_t client{},entity{},core{};
    std::array<float,3> velocity{};
    std::uint64_t expires{};
};
PushVelocity& push_velocity(){static PushVelocity r;return r;}
void apply_push_velocity(std::uintptr_t core) noexcept {
    auto& request=push_velocity();auto& state=source_state();
    if(!request.pending.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire))return;
    SourceBusyScope scope{state.busy};
    try {
        const auto wanted=skater_push::peek();
        // Held with no push: the board stays still; a push is written once it is asked for.
        const bool hold=skater_push::holding() && request.velocity==std::array<float,3>{};
        if(!competition_stock_physics() || GetTickCount64()>=request.expires || !wanted || *wanted!=request.velocity) {
            request.pending.store(false,std::memory_order_release);return;
        }
        if(request.core!=core)return;
        const auto bodies=debug_noclip_bodies(state.trial.base,request.client,request.entity);
        if(bodies.core!=core || bodies.offboard)return;
        SourceReader reader;if(reader.value<std::uint8_t>(request.entity,0x7e0)!=0)return;
        std::array<std::array<float,3>,32> velocities{};std::array<std::uint32_t,32> flags{};
        for(std::size_t i=0;i<bodies.parts.size();++i) {
            velocities[i]=reader.value<std::array<float,3>>(bodies.parts[i],0x70);
            flags[i]=reader.value<std::uint32_t>(bodies.parts[i],0x60);
            // A push must discard fall energy as well as set absolute horizontal speed.
            velocities[i]=request.velocity;
        }
        reader.verify();
        for(std::size_t i=0;i<bodies.parts.size();++i) {
            body_write(bodies.parts[i]+0x70,velocities[i]);
            if(hold)body_write(bodies.parts[i]+0x90,std::array<float,3>{});
            body_write(bodies.parts[i]+0x60,flags[i]|(hold?0x28u:8u));
        }
        // Hold the validated local board still while the plugin holds it (a
        // countdown, a pending return). Native teleport must not carry old fall
        // velocity away from its destination before the pushed speed is applied.
        if(hold)return;
        // A queued request is not delivery: bail/teleport physics may still be
        // busy or have replaced the body. Acknowledge only the actual write.
        skater_push::accepted(request.velocity);
        request.pending.store(false,std::memory_order_release);
    }catch(...){}
}
// A plugin's velocity (set_plugin_velocity): written, or added, by the next physics step that has the
// local skater on its board, on the ground or in the air, within 500 ms. It rides on the trainer's
// skater (set_push_speed), as cruise control does.
constexpr float plugin_velocity_most = 200.0f; // m/s, each way: more is not a velocity
constexpr float plugin_spin_most = 60.0f;      // rad/s, each way
// (The game's own gravity, game_gravity below; a trainer's air gravity is not taken into account: the hold is for a
// few steps off the board, where it does not apply.)
constexpr float plugin_hold_gravity = 9.8f;
struct PluginVelocity {
    std::mutex mutex;
    std::array<float, 3> velocity{};
    bool add{};
    std::uint32_t hold{}; // (off the board) steps it is set again after the first
    bool hold_level{};    // (with hold) set again as given, no gravity taken off
    std::array<float, 3> spin{}; // (with spin_set) the spin given with it, the first step only
    bool spin_set{};
    bool with_warp{}; // asked while a warp waited (or one asked after it): the warp's, given after it and dropped if it is refused
    std::uint64_t sequence{}; // (counts the velocities asked: cancel_plugin_velocity lets go of its own alone)
    ULONGLONG expires{};
    std::atomic<bool> pending{};
};
PluginVelocity& plugin_velocity() { static auto* value = new PluginVelocity; return *value; }
// A plugin flying the held skater (set_plugin_flight): read by the physics thread each step.
struct PluginFlight {
    std::atomic<float> x{}, y{}, z{};
    std::atomic<ULONGLONG> expires{};
};
PluginFlight& plugin_flight() { static auto* value = new PluginFlight; return *value; }
// The velocity a plugin flies the held skater at, while it is asking; else the flight keys' own.
std::array<float, 3> flown_velocity(const std::array<float, 3>& keys) noexcept {
    auto& f = plugin_flight();
    if (GetTickCount64() >= f.expires.load(std::memory_order_acquire)) return keys;
    return {f.x.load(std::memory_order_relaxed), f.y.load(std::memory_order_relaxed), f.z.load(std::memory_order_relaxed)};
}
void level_velocity_set(std::uintptr_t core, const std::uintptr_t* bodies, std::size_t count, bool spin_set) noexcept; // (below)
void apply_plugin_velocity(std::uintptr_t core) noexcept {
    auto& v = plugin_velocity();
    if (!v.pending.load(std::memory_order_acquire)) return;
    std::unique_lock lock(v.mutex, std::try_to_lock);
    if (!lock) return;
    const ULONGLONG ticks = GetTickCount64();
    if (ticks >= v.expires) {
        v.pending.store(false, std::memory_order_release);
        return;
    }
    auto& p = push_speed();
    if (ticks >= p.expires.load(std::memory_order_acquire)) return;
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, p.client, p.entity);
        // Off the board (on foot, falling, through a bail) it is the skeleton's bodies that carry the
        // skater, from the tenth on, as the flight keys' own velocity is given them; the board,
        // carried or left behind, is not thrown with it. (It was refused off the board, with ok said.)
        const std::size_t first = bodies.offboard ? 9 : 0;
        if (bodies.core != core || bodies.parts.size() <= first) return;
        SourceReader reader;
        if (reader.value<std::uint8_t>(p.entity, 0x7e0) != 0) return; // teleporting
        std::array<std::array<float, 3>, 32> velocities{};
        std::array<std::uint32_t, 32> flags{};
        const auto count = std::min<std::size_t>(bodies.parts.size(), velocities.size());
        for (std::size_t i = first; i < count; ++i) {
            velocities[i] = reader.value<std::array<float, 3>>(bodies.parts[i], 0x70);
            flags[i] = reader.value<std::uint32_t>(bodies.parts[i], 0x60);
        }
        reader.verify();
        // A spin given with it: the skater turned as one piece about its middle (each body's own spin, and its velocity
        // the turning's at its place), the first step only.
        // (Added with an added velocity: each body's own spin, a board's flip, goes on under it.)
        // (A body whose place is not a number is turned with the middle's velocity alone: it is not in the middle.)
        std::array<std::array<float, 3>, 32> places{}, spins{};
        std::array<bool, 32> placed{};
        std::array<float, 3> middle{};
        const bool spin = v.spin_set && count > first;
        if (spin) {
            std::size_t n = 0;
            for (std::size_t i = first; i < count; ++i) {
                places[i] = reader.value<std::array<float, 3>>(bodies.parts[i], wf::body_place);
                if (v.add) spins[i] = reader.value<std::array<float, 3>>(bodies.parts[i], wf::body_spin);
                placed[i] = std::isfinite(places[i][0]) && std::isfinite(places[i][1]) && std::isfinite(places[i][2]);
                if (!placed[i]) continue;
                for (std::size_t a = 0; a < 3; ++a) middle[a] += places[i][a];
                ++n;
            }
            reader.verify();
            if (n)
                for (auto& m : middle) m /= static_cast<float>(n);
        }
        for (std::size_t i = first; i < count; ++i) {
            for (std::size_t a = 0; a < 3; ++a) velocities[i][a] = v.add ? velocities[i][a] + v.velocity[a] : v.velocity[a];
            std::uint32_t written = wf::body_flag_velocity;
            if (spin) {
                const auto& w = v.spin;
                const std::array<float, 3> r = placed[i] ? std::array<float, 3>{places[i][0] - middle[0], places[i][1] - middle[1], places[i][2] - middle[2]}
                                                         : std::array<float, 3>{};
                velocities[i][0] += w[1] * r[2] - w[2] * r[1], velocities[i][1] += w[2] * r[0] - w[0] * r[2], velocities[i][2] += w[0] * r[1] - w[1] * r[0];
                std::array<float, 3> own = spins[i];
                for (std::size_t a = 0; a < 3; ++a) own[a] = std::isfinite(own[a]) ? std::clamp(own[a] + w[a], -plugin_spin_most, plugin_spin_most) : w[a];
                body_write(bodies.parts[i] + wf::body_spin, own);
                written |= wf::body_flag_spin;
            }
            body_write(bodies.parts[i] + wf::body_velocity, velocities[i]);
            body_write(bodies.parts[i] + wf::body_flags, flags[i] | written);
        }
        v.spin_set = false;
        // (Off the board the game's own fall, dive or glide carries on from a velocity it keeps of
        // its own: that one too, or the bodies are pulled back to it the next step. An added one is added
        // to it: a body lifted a little each step in a dive, the game's air tricks on foot, fell as fast as ever.)
        if (bodies.offboard && bodies.context && bodies.rig_wrapper) {
            if (v.add) (void)add_offboard_velocity(state.trial.base, core, bodies.context, bodies.rig_wrapper, v.velocity);
            else (void)set_offboard_velocity(state.trial.base, core, bodies.context, bodies.rig_wrapper, v.velocity);
        }
        // (A footplant or a boneless too flies the skater by a velocity of its own: it was at the old one again the next step.)
        if (const auto plant = plant_record::of(core, bodies.context); plant.block) {
            const auto at = plant.block + wf::plant_velocity;
            std::array<float, 3> own{};
            if (memory::peek(at, own) && std::isfinite(own[0]) && std::isfinite(own[1]) && std::isfinite(own[2]) && source_writable(at, sizeof(own))) {
                for (std::size_t a = 0; a < 3; ++a) own[a] = v.add ? own[a] + v.velocity[a] : v.velocity[a];
                (void)copy_to(at, own.data(), sizeof(own));
            }
        }
        if (!v.add) level_velocity_set(core, bodies.parts.data() + first, count - first, spin);
        // (Held: set again next step, as it would be by then under gravity alone.)
        if (bodies.offboard && !v.add && v.hold > 0) {
            --v.hold;
            if (!v.hold_level) v.velocity[1] -= plugin_hold_gravity * bodies.seconds;
            v.expires = ticks + 500;
            return;
        }
        v.hold = 0;
        v.pending.store(false, std::memory_order_release);
    } catch (...) {}
}
// ---- warp ----------------------------------------------------------------------------------------
// A plugin's warp (set_plugin_warp): the local skater and its board moved as one rigid piece by the
// next physics step, within 250 ms. Every physics body's pose p goes to R(p - from) + to and its
// velocity and spin are turned by R, through the bodies' own pending-write words (the game's body
// synchronizer, rigid_bodies.h, takes a pose at +20..+5c under bit 1 of +60 as it takes a velocity
// at +70 under bit 8 and a spin at +90 under bit 0x20). The skater keeps its state, its speed and its
// trick, which the game's own teleport does not (what is reset, the rig's seed and the board's contacts, is reset as
// the game resets it: reset_as_the_game_does). Off the board the motion
// target is turned with it until the game's own target has followed.
constexpr float left_behind_most = 1.2f; // (off the board) a place of the skater's farther from its body than this is put with it
using Vec = std::array<float, 3>;
struct PluginWarp {
    std::mutex mutex;
    std::array<float, 9> turn{1, 0, 0, 0, 1, 0, 0, 0, 1}; // R, row-major
    std::uint32_t grace_ms{};     // (set_plugin_warp's)
    float level_half_life{};      // (set_plugin_warp's)
    bool airborne{};              // (set_plugin_warp's)
    bool clear{};                 // (set_plugin_warp's) clear_of given
    WarpClear clear_of{};
    std::array<float, 3> from{}, to{};
    ULONGLONG expires{};
    std::atomic<ULONGLONG> waits_until{}; // `expires`, for a velocity asked without the lock: a warp past it waits for nothing
    std::atomic<bool> pending{};
    // Set by the step that warped, on the board or off it: the rig whose motion target is turned, until when,
    // and the root before and after, by which a target is told as the game's old or new one.
    std::atomic<std::uintptr_t> motion_rig{};
    std::atomic<ULONGLONG> motion_until{};
    std::array<float, 9> motion_turn{};
    std::array<float, 3> motion_from{}, motion_to{}, old_root{}, new_root{};
    std::array<float, 3> old_body{}; // (off the board) the body's place at the warp, as the warp's own carried() takes it
    // On the board some states call the motion call too (a quickdrop's): after a warp there its target
    // came several metres from the skater, and the rider's bodies were driven to it at hundreds of m/s.
    // Until the game's own comes back to the skater, its place is put where the target was before the
    // warp, moved with the board: the kept target's offset from the board's first body (or the root's,
    // when none was kept near it), and its rows as the kept target's turned (motion_rows_ok).
    bool motion_board{}, motion_rows_ok{};
    std::array<float, 3> motion_offset{};
    std::array<float, 9> motion_rows{};
    // What happened, for the client thread to say.
    std::atomic<std::uint32_t> done{}, refused{}, reason{};
    std::atomic<std::uint32_t> board_taken{}; // (the warps done, in full or in part, that took the board along)
    std::atomic<std::uint32_t> refusal{}; // the last refusal's reason alone (reason is the last warp's, done or not)
    std::uint64_t sequence{}; // (counts the warps asked, under the mutex: cancel_plugin_warp lets go of its own alone)
    // The steps after a warp: each body is looked at again, and one found back where it was (its
    // pose write not taken, or undone) is moved again. Written by the physics thread under mutex.
    std::atomic<std::uintptr_t> settle_core{}; // (read before the lock: other skaters' steps pass by without it)
    std::atomic<std::uint32_t> settle_left{};
    std::atomic<ULONGLONG> settle_until{}; // no settle after this, whatever is left
    std::atomic<ULONGLONG> flight_watch_until{}; // (on the board) the flight record watched until this (watch_flight)
    std::size_t settle_count{};
    std::array<std::uintptr_t, 43> settle_at{};
    std::array<std::array<float, 3>, 43> settle_old{}, settle_new{};
    std::size_t settle_board{};          // (off the board) the board's bodies carried, settle_at's first, lifted by settle_lift
    std::array<float, 3> settle_lift{};
    std::array<std::uintptr_t, 43> settle_owner{};      // each body's +10 at the warp (checked each step)
    std::array<std::array<float, 3>, 43> settle_speed{}; // each body's velocity just after the warp
    bool settle_offboard{};
    std::uintptr_t settle_rig{}, settle_entity{};
    // The skeleton's anchors (the bodies of the object at rig wrapper +2f18, its array at +240: the
    // skeleton is driven to them): the first anchors_most of them, where they start in settle_at, and how many.
    static constexpr std::size_t anchors_most = 8;
    std::size_t anchor_first{}, anchor_count{};
    // Off the board a warp is carried out in the game's own motion call (so what that call poses is
    // posed at the new place in the same step); a physics step that finds one waiting leaves it for
    // that call, three times at most.
    std::uint32_t deferred{};
    std::uintptr_t settle_context{};
    // (Off the board.) A ragdoll's state at the warp, or asked for or taken up in the first 6 steps after it (a bail or a
    // dive begun on the way out): its target's sources still at the way in are moved once, when it is first seen.
    bool ragdoll_seen{};
    // What the settle did after this warp: bodies put back out, speeds given back, riders slowed to the board, ragdoll
    // targets moved. Said when it ends, when any was done: whether each still comes into play since the skeleton's bodies
    // are put at the way out in the physics world too.
    std::array<std::uint32_t, 4> settle_did{};
    std::atomic<std::uint32_t> refused_body{}, refused_check{}; // the last refusal for a body: which, and its check (warp_read)
    // (On the board.) What the skater's own objects keep of where it is (skater_warp_fields' kept, find_kept), moved with
    // it. (`object` a wf::Held.)
    struct Cached {
        std::uintptr_t at{};
        std::uint32_t object{}, offset{};
        bool rows{};
        std::array<Vec, 3> old_rows{};
        Vec old_place{};
    };
    std::array<Cached, 1024> cached{};
    std::size_t cached_count{};
    // The turns its objects keep as quaternions (x, y, z, w; skater_warp_fields' kept), turned with it: where, and as
    // which (1 as the rows give it, 2 its conjugate).
    struct Facing {
        std::uintptr_t at{};
        std::uint32_t as{};
        std::array<float, 4> old_turn{};
    };
    std::array<Facing, 48> facings{};
    std::size_t facing_count{};
    ULONGLONG warped_at{};                  // when the last warp was carried out (GetTickCount64)
    // (On the board.) The speeds the skater's objects keep (skater_warp_fields' kept) that are the board's own before the
    // warp (as long within a fifth, pointing within about 11 degrees): turned with the warp, as a place is moved (a
    // velocity goes through the warp's turn with the place). Those the fields of skater_warp_fields turn are left to them.
    std::array<std::uintptr_t, 96> kept_speeds{};
    std::size_t kept_speed_count{};
    // (On the board, the first steps after a warp.) The board's velocity and height as the last step left them: what it goes
    // at as the next begins is held to them (warp_speed.h). Physics thread, under the lock.
    std::uint32_t speed_warp{};
    unsigned speed_steps{};
    std::array<float, 3> speed_was{};
    float speed_height{};
    float settle_given{}; // (the speed of a plugin's velocity waiting at the warp: given in the step after, not a runaway)
    // (On the board.) Leveling out after the warp (level_half_life), the skater's up brought back to the world's: every
    // physics step the skater is turned toward upright by what is left of its lean times (1 - 2^(-dt / half life)), at
    // least 10 degrees a second, as a spin about the level axis added to every body's own (each body's velocity the
    // turning's at its place about their middle); the spin given changes as the lean does. It ends upright (within a
    // degree), landed or bailed (out of the air states, 200 to 299, and of the footplant or boneless it was warped in
    // while its foot is off the ground), or after 1.5 s; the spin it added is then taken off. The skater's up: the direction in
    // the pelvis's frame that was the world's up before the warp.
    std::atomic<std::uintptr_t> level_core{}; // (read before the lock is taken)
    std::uintptr_t level_body{}, level_owner{};
    std::uint64_t level_until{};
    float level_half{}, level_checked{}; // (level_checked: the lean at the last check that it shrinks, every 6 steps)
    Vec level_local{};
    std::array<Vec, 43> level_applied{}; // the spin added to each body so far (one with a write waiting is skipped a step)
    std::size_t level_steps{};
    std::uint32_t level_off_steps{}; // (ended: steps spent taking the spin off bodies that had a write waiting)
    // The block (plant_record.h) of the footplant or boneless the skater was warped in, 0 once that is over: one begun since
    // has its up and normal from the ground there, and they are left alone. And the last step's turn: about what, by how much
    // (0: none), and the lean before it.
    std::uintptr_t level_plant{};
    Vec level_axis{};
    float level_turn{}, level_lean{};
};
PluginWarp& plugin_warp() { static auto* value = new PluginWarp; return *value; }
// The rigs whose motion call ran lately, and when (any thread: the physics jobs call it). On the board the game calls it
// only in some states (a quickdrop's), and then it poses the skeleton's anchors from its target as on foot: a warp then
// waits for the call as it does on foot (apply_plugin_warp). Seen 2026-12-14: every board warp that flung the skater was
// made in the physics step while the motion call was running (physics state 504 on the board), none of the others.
struct MotionSeen {
    std::array<std::atomic<std::uintptr_t>, 4> rig{};
    std::array<std::atomic<ULONGLONG>, 4> at{};
};
MotionSeen& motion_seen() { static auto* value = new MotionSeen; return *value; }
void note_motion_call(std::uintptr_t rig) noexcept {
    auto& m = motion_seen();
    const ULONGLONG now = GetTickCount64();
    std::size_t oldest = 0;
    for (std::size_t i = 0; i < m.rig.size(); ++i) {
        if (m.rig[i].load(std::memory_order_relaxed) == rig) { m.at[i].store(now, std::memory_order_relaxed); return; }
        if (m.at[i].load(std::memory_order_relaxed) < m.at[oldest].load(std::memory_order_relaxed)) oldest = i;
    }
    m.rig[oldest].store(rig, std::memory_order_relaxed);
    m.at[oldest].store(now, std::memory_order_relaxed);
}
bool motion_call_lately(std::uintptr_t rig, ULONGLONG within_ms) noexcept {
    auto& m = motion_seen();
    const ULONGLONG now = GetTickCount64();
    for (std::size_t i = 0; i < m.rig.size(); ++i)
        if (m.rig[i].load(std::memory_order_relaxed) == rig) return now - m.at[i].load(std::memory_order_relaxed) <= within_ms;
    return false;
}
// Physics steps a warp is followed for: the first 6 looked at and mended (bodies back at the old place moved
// again), all of them watched for a rider's body sent off far faster than the board.
constexpr std::uint32_t settle_steps = 30;
// A body's old and new places at least this far apart (and as far again as it goes in the steps since) to tell by its
// place whether the game put it back.
constexpr float settle_apart = 0.5f;
constexpr ULONGLONG settle_most_ms = 2000;
float air_pull() noexcept; // (gravity, below)
namespace {
Vec turned(const std::array<float, 9>& r, const Vec& v) noexcept {
    return {r[0] * v[0] + r[1] * v[1] + r[2] * v[2], r[3] * v[0] + r[4] * v[1] + r[5] * v[2], r[6] * v[0] + r[7] * v[1] + r[8] * v[2]};
}
Vec warped(const std::array<float, 9>& r, const Vec& from, const Vec& to, const Vec& p) noexcept {
    const auto v = turned(r, {p[0] - from[0], p[1] - from[1], p[2] - from[2]});
    return {v[0] + to[0], v[1] + to[1], v[2] + to[2]};
}
bool unit_row(const Vec& v) noexcept {
    const float n = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    return std::isfinite(n) && n > 0.8f && n < 1.25f;
}
// Three rows of a turn: unit long and square to each other.
bool turn_rows(const std::array<Vec, 3>& m) noexcept {
    const auto dot = [](const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    return unit_row(m[0]) && unit_row(m[1]) && unit_row(m[2]) && std::abs(dot(m[0], m[1])) < 0.05f && std::abs(dot(m[0], m[2])) < 0.05f &&
           std::abs(dot(m[1], m[2])) < 0.05f;
}
float apart(const Vec& a, const Vec& b) noexcept {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
// A rotation's quaternion (x, y, z, w) from its rows.
std::array<float, 4> quat_of(const std::array<Vec, 3>& m) noexcept {
    const float tr = m[0][0] + m[1][1] + m[2][2];
    if (tr > 0) { const float s = std::sqrt(tr + 1) * 2; return {(m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4}; }
    if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        const float s = std::sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2;
        return {s / 4, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s};
    }
    if (m[1][1] > m[2][2]) {
        const float s = std::sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2;
        return {(m[0][1] + m[1][0]) / s, s / 4, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s};
    }
    const float s = std::sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2;
    return {(m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, s / 4, (m[1][0] - m[0][1]) / s};
}
struct WarpBody {
    std::uintptr_t at{};
    std::array<Vec, 3> rows{};
    Vec position{}, velocity{}, spin{};
    std::uint32_t flags{};
    bool spin_valid{};
};
// A body's pose, velocity and spin as its wrapper holds them: 0, or which check it failed (1 its rotation, 2 its place or
// velocity not finite or past belief, 3 more than 60 m from the skater).
int warp_read(SourceReader& reader, std::uintptr_t body, const Vec& root, WarpBody& out) {
    out.at = body;
    for (std::size_t r = 0; r < 3; ++r) out.rows[r] = reader.value<Vec>(body, wf::body_rows + r * 0x10);
    out.position = reader.value<Vec>(body, wf::body_place);
    out.velocity = reader.value<Vec>(body, wf::body_velocity);
    out.spin = reader.value<Vec>(body, wf::body_spin);
    out.flags = reader.value<std::uint32_t>(body, wf::body_flags);
    for (const auto& row : out.rows) if (!unit_row(row)) return 1;
    for (std::size_t a = 0; a < 3; ++a)
        if (!std::isfinite(out.position[a]) || !std::isfinite(out.velocity[a]) || std::abs(out.velocity[a]) > 100000) return 2;
    if (!(apart(out.position, root) < 60.0f)) return 3;
    out.spin_valid = std::isfinite(out.spin[0]) && std::isfinite(out.spin[1]) && std::isfinite(out.spin[2]) &&
        std::abs(out.spin[0]) < 10000 && std::abs(out.spin[1]) < 10000 && std::abs(out.spin[2]) < 10000;
    return 0;
}
float length(const Vec& v) noexcept { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
// The board's flight record as it is now (skater_warp_fields: trajectory_*), from one of the two air states on the board:
// what another state keeps at +0x30 may be no trajectory. `t` is where Known Air is along it (its count times the
// record's step; the start in the physics air state).
struct Flight {
    bool ok{};
    bool known{}; // in Known Air, whose count `t` is from: 0 at the start of a record too
    std::uintptr_t trajectory{};
    Vec start{}, velocity{}, gravity{};
    float t{};
    Vec speed_now() const noexcept { return {velocity[0] + gravity[0] * t, velocity[1] + gravity[1] * t, velocity[2] + gravity[2] * t}; }
};
Flight read_flight(std::uintptr_t core) noexcept {
    Flight f{};
    std::uintptr_t state{}, known{}, air{};
    if (!memory::peek(core + wf::core_state_now, state) || !state || (state & 7)) return f;
    if (!memory::peek(core + wf::core_known_air, known) || !memory::peek(core + wf::core_air, air) || (state != known && state != air)) return f;
    if (!memory::peek(state + wf::state_trajectory, f.trajectory) || !f.trajectory || (f.trajectory & 7)) return f;
    float step{};
    if (!memory::peek(f.trajectory + wf::trajectory_start, f.start) || !memory::peek(f.trajectory + wf::trajectory_velocity, f.velocity) ||
        !memory::peek(f.trajectory + wf::trajectory_gravity, f.gravity) || !memory::peek(f.trajectory + wf::trajectory_step, step))
        return f;
    for (std::size_t a = 0; a < 3; ++a)
        if (!std::isfinite(f.start[a]) || !std::isfinite(f.velocity[a]) || !std::isfinite(f.gravity[a]) || std::abs(f.gravity[a]) > 1000.0f) return f;
    std::int32_t count = 0;
    if (known == state && (!memory::peek(known + wf::known_air_count, count) || count < 0 || count > 100000)) count = 0;
    f.t = std::isfinite(step) && step > 0 && step < 1 ? static_cast<float>(count) * step : 0.0f;
    f.known = known == state;
    f.ok = true;
    return f;
}
// A warp sets the velocity (the new one, made from the old turned through the warp): a flight record whose speed where Known Air is runs away from the speed the warp kept (twice it
// and 15 m/s more, a fall's gain allowed) is made the board's again: from where the board is, at the speed it keeps (its
// own while that has not run away too, else the warp's turned one with the fall since), the start and the speed put back
// along the record's own gravity so that Known Air's count lands on them. The launch's speed too, which the game's walks
// start from. A record the game made at the way in with a speed found across the gap drove the board back to it at 93 to
// 107 m/s (2026-12-16). True when written.
bool reanchor_flight(PluginWarp& w, std::uintptr_t core) noexcept {
    if (!w.settle_count) return false;
    const auto f = read_flight(core);
    if (!f.ok) return false;
    const float elapsed = static_cast<float>(GetTickCount64() - w.warped_at) / 1000.0f;
    const float own = length(w.settle_speed[0]) + w.settle_given + warp_speed::fall_most(elapsed, air_pull());
    const auto runaway = [&](float speed) { return warp_speed::runaway(speed, own); };
    if (!runaway(length(f.speed_now()))) return false;
    Vec place{}, speed{};
    if (!memory::peek(w.settle_at[0] + wf::body_place, place) || !memory::peek(w.settle_at[0] + wf::body_velocity, speed)) return false;
    for (std::size_t a = 0; a < 3; ++a) if (!std::isfinite(place[a]) || !std::isfinite(speed[a])) return false;
    if (runaway(length(speed)))
        for (std::size_t a = 0; a < 3; ++a) speed[a] = w.settle_speed[0][a] + f.gravity[a] * std::clamp(elapsed, 0.0f, 3.0f);
    Vec velocity{}, start{};
    for (std::size_t a = 0; a < 3; ++a) {
        velocity[a] = speed[a] - f.gravity[a] * f.t;
        start[a] = place[a] - velocity[a] * f.t - f.gravity[a] * f.t * f.t * 0.5f;
    }
    if (!source_writable(f.trajectory + wf::trajectory_start, 0x20) || !copy_to(f.trajectory + wf::trajectory_start, start.data(), sizeof(start)) ||
        !copy_to(f.trajectory + wf::trajectory_velocity, velocity.data(), sizeof(velocity)))
        return false;
    Vec launch{};
    const auto launch_speed = f.trajectory + wf::trajectory_launch + wf::launch_directions[0];
    if (memory::peek(launch_speed, launch) && std::isfinite(launch[0]) && runaway(length(launch))) (void)copy_to(launch_speed, speed.data(), sizeof(speed));
    return true;
}
// Known Air's match of the skater to its flight (skater_warp_fields: known_air_*), made again by the game's own rule when
// its offset spans more than `match_gap_most`: whatever was worked out from where the skater was is carried through
// the warp with it. The game matches the skater to a new record once; a match it made to the
// way in's record (before the record was carried at the end of the step) kept the gap across the warp as its offset,
// and the rig was put that far past the skater and slid back as the offset faded: the skater's root ran 6 m from the
// board in a fifth of a second, and the camera followed it (2026-12-16, warps of 170 m). The fade is not touched. True
// when made again.
constexpr float match_gap_most = 3.0f;
bool rematch_known_air(std::uintptr_t core) noexcept {
    std::uintptr_t known{}, state{}, context{};
    if (!memory::peek(core + wf::core_known_air, known) || !memory::peek(core + wf::core_state_now, state) || !known || state != known) return false;
    std::uint8_t matched{};
    Vec offset{};
    if (!memory::peek(known + wf::known_air_matched, matched) || !matched || !memory::peek(known + wf::known_air_offset, offset) ||
        !std::isfinite(offset[0]) || !std::isfinite(offset[1]) || !std::isfinite(offset[2]))
        return false;
    const float gap = length(offset);
    if (!(gap > match_gap_most)) return false;
    const auto f = read_flight(core);
    Vec place{};
    float step{};
    if (!f.ok || !memory::peek(known + wf::known_air_context, context) || !context || (context & 7) ||
        !memory::peek(context + wf::context_match_place, place) || !std::isfinite(place[0]) || !std::isfinite(place[1]) || !std::isfinite(place[2]) ||
        !memory::peek(f.trajectory + wf::trajectory_step, step) || !(step > 0 && step < 1))
        return false;
    // (The game's walk: on while each step is nearer than the one before.)
    float nearest = std::numeric_limits<float>::max();
    int count = 0;
    Vec found{};
    for (int i = 0; i < wf::known_air_match_most; ++i) {
        const float t = static_cast<float>(i) * step;
        const Vec at{f.start[0] + f.velocity[0] * t + f.gravity[0] * t * t * 0.5f, f.start[1] + f.velocity[1] * t + f.gravity[1] * t * t * 0.5f,
                     f.start[2] + f.velocity[2] * t + f.gravity[2] * t * t * 0.5f};
        const Vec d{place[0] - at[0], place[1] - at[1], place[2] - at[2]};
        const float n = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        if (n > nearest) break;
        nearest = n, found = d, count = i;
    }
    // (Still across the gap: the record is not this skater's yet; left for the carry or the game.)
    if (!(length(found) < gap) || !(length(found) < match_gap_most * 4)) return false;
    const std::array<float, 4> written{found[0], found[1], found[2], 0.0f};
    const std::int32_t index = count;
    if (!source_writable(known + wf::known_air_offset, sizeof(written)) || !copy_to(known + wf::known_air_offset, written.data(), sizeof(written)) ||
        !copy_to(known + wf::known_air_count, &index, sizeof(index)))
        return false;
    return true;
}
// Whether the warp's own places (find_kept) took and moved this one.
bool moved_with_places(const PluginWarp& w, std::uintptr_t at) noexcept {
    for (std::size_t i = 0; i < w.cached_count; ++i)
        if (w.cached[i].at == at) return true;
    return false;
}
// The board's flight record (skater_warp_fields: trajectory_*), carried through the warp when it is still the way in's:
// where it puts the board now is nearer the board once carried than as it is, by more than a metre. A record the game
// made from the carried skater is near the board as it is, and is left alone. True when it was carried.
// At the warp itself (`scanned`: the warp, its places already moved by find_kept), a record or launch whose
// places those moved has only its directions left to turn: the record's speed, the launch's two directions and
// Known Air's offset from its record (a velocity goes through the warp's turn with the place; the start moved and the speed not, Known Air flew the skeleton on the old heading from the new start, the game read the
// rider as off the board and the trick ended in a bail the moment it came out, 2026-12-16).
bool carry_flight_record(std::uintptr_t core, const Vec& board, const std::array<float, 9>& turn, const Vec& from, const Vec& to,
                         const PluginWarp* scanned = nullptr) noexcept {
    std::uintptr_t state{}, trajectory{}, known{}, air{};
    if (!memory::peek(core + wf::core_state_now, state) || !state || (state & 7)) return false;
    // (Only from the two air states on the board, Known Air's and the physics air state's: what another state keeps at
    // +0x30 may be no trajectory. Theirs is the one trajectory the board has: the same pointer. At the warp, from another
    // state, Known Air's: the one find_kept read.)
    if (!memory::peek(core + wf::core_known_air, known) || !memory::peek(core + wf::core_air, air)) return false;
    const bool flying = state == known || state == air;
    if (!flying && !scanned) return false;
    const std::uintptr_t through = flying ? state : known;
    if (!through || (through & 7) || !memory::peek(through + wf::state_trajectory, trajectory) || !trajectory || (trajectory & 7)) return false;
    Vec start{}, velocity{}, gravity{};
    float step{};
    if (!memory::peek(trajectory + wf::trajectory_start, start) || !memory::peek(trajectory + wf::trajectory_velocity, velocity) ||
        !memory::peek(trajectory + wf::trajectory_gravity, gravity) || !memory::peek(trajectory + wf::trajectory_step, step))
        return false;
    for (std::size_t a = 0; a < 3; ++a)
        if (!std::isfinite(start[a]) || !std::isfinite(velocity[a]) || !std::isfinite(gravity[a])) return false;
    // (The count Known Air is at, when it is Known Air's: else the start.)
    std::int32_t count = 0;
    if (known == state && (!memory::peek(known + wf::known_air_count, count) || count < 0 || count > 100000)) count = 0;
    const float t = std::isfinite(step) && step > 0 && step < 1 ? static_cast<float>(count) * step : 0.0f;
    const Vec at{start[0] + velocity[0] * t + gravity[0] * t * t * 0.5f, start[1] + velocity[1] * t + gravity[1] * t * t * 0.5f,
                 start[2] + velocity[2] * t + gravity[2] * t * t * 0.5f};
    const Vec at_carried = warped(turn, from, to, at);
    bool carried = false;
    if (scanned && moved_with_places(*scanned, trajectory + wf::trajectory_start) && source_writable(trajectory + wf::trajectory_velocity, 0x10)) {
        const Vec new_velocity = turned(turn, velocity);
        carried = copy_to(trajectory + wf::trajectory_velocity, new_velocity.data(), sizeof(new_velocity));
        // (Known Air's offset from the record, which it fades out along the walk: a direction in the world too.)
        Vec offset{};
        if (known == state && memory::peek(known + wf::known_air_offset, offset) && std::isfinite(offset[0]) && std::isfinite(offset[1]) &&
            std::isfinite(offset[2]) && source_writable(known + wf::known_air_offset, sizeof(offset))) {
            const Vec new_offset = turned(turn, offset);
            (void)copy_to(known + wf::known_air_offset, new_offset.data(), sizeof(new_offset));
        }
    } else if (apart(at, board) > 1.0f && apart(at_carried, board) + 1.0f < apart(at, board) && source_writable(trajectory + wf::trajectory_start, 0x20)) {
        const Vec new_start = warped(turn, from, to, start);
        const Vec new_velocity = turned(turn, velocity);
        carried = copy_to(trajectory + wf::trajectory_start, new_start.data(), sizeof(new_start)) &&
                  copy_to(trajectory + wf::trajectory_velocity, new_velocity.data(), sizeof(new_velocity));
    }
    // The flights the record is made again from (skater_warp_fields: flight_tries, flight_chosen): at the warp, each whose
    // start the warp's places moved has its velocity turned too; after it, one still the way in's (by the record's rule)
    // is carried whole.
    for (std::size_t i = 0; i <= wf::flight_try_count; ++i) {
        const auto flight = trajectory + (i < wf::flight_try_count ? wf::flight_tries + i * wf::flight_size : wf::flight_chosen);
        Vec flight_from{}, flight_velocity{};
        if (!memory::peek(flight + wf::flight_start, flight_from) || !memory::peek(flight + wf::flight_velocity, flight_velocity)) continue;
        bool finite = true;
        for (std::size_t a = 0; a < 3; ++a) finite = finite && std::isfinite(flight_from[a]) && std::isfinite(flight_velocity[a]);
        // (A try never filled: no place, left as it is.)
        if (!finite || (flight_from[0] == 0 && flight_from[1] == 0 && flight_from[2] == 0) || !(length(flight_velocity) < wf::direction_most) ||
            !source_writable(flight + wf::flight_start, 0x20))
            continue;
        const Vec new_velocity = turned(turn, flight_velocity);
        if (scanned) {
            if (moved_with_places(*scanned, flight + wf::flight_start)) (void)copy_to(flight + wf::flight_velocity, new_velocity.data(), sizeof(new_velocity));
        } else if (apart(flight_from, board) > 1.0f && apart(warped(turn, from, to, flight_from), board) + 1.0f < apart(flight_from, board)) {
            const Vec new_from = warped(turn, from, to, flight_from);
            carried = (copy_to(flight + wf::flight_start, new_from.data(), sizeof(new_from)) &&
                       copy_to(flight + wf::flight_velocity, new_velocity.data(), sizeof(new_velocity))) ||
                      carried;
        }
    }
    // The launch the walks start from: carried as a whole when its skater's place is (the same rule).
    Vec place{};
    const auto launch = trajectory + wf::trajectory_launch;
    if (scanned && moved_with_places(*scanned, launch + wf::launch_places[2])) {
        for (const auto offset : wf::launch_directions) {
            Vec d{};
            if (!memory::peek(launch + offset, d) || !std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2])) continue;
            const auto moved = turned(turn, d);
            (void)copy_to(launch + offset, moved.data(), sizeof(moved));
        }
    } else if (memory::peek(launch + wf::launch_places[2], place) && std::isfinite(place[0]) && std::isfinite(place[1]) && std::isfinite(place[2]) &&
        apart(place, board) > 1.0f && apart(warped(turn, from, to, place), board) + 1.0f < apart(place, board) && source_writable(launch, 0xe0)) {
        for (const auto offset : wf::launch_places) {
            Vec p{};
            if (!memory::peek(launch + offset, p) || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
            if (p[0] == 0 && p[1] == 0 && p[2] == 0) continue; // (a frame with no place)
            const auto moved = warped(turn, from, to, p);
            carried = copy_to(launch + offset, moved.data(), sizeof(moved)) || carried;
        }
        for (const auto offset : wf::launch_directions) {
            Vec d{};
            if (!memory::peek(launch + offset, d) || !std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2])) continue;
            const auto moved = turned(turn, d);
            (void)copy_to(launch + offset, moved.data(), sizeof(moved));
        }
    }
    return carried;
}
// As the game's own skater reset does (skater_warp_fields: rig_reseed, board_contacts): the rig asked to take its kept
// frames from where it is now, and (on the board) what the board touched dropped. Bits: 1 the rig asked; 2 the board's
// contact records cleared; 4 its other records cleared.
// The game's clear of the board's contact records, guarded: /EHsc does not catch an access violation, so a fault in it
// is false here rather than the game's end.
static bool clear_guarded(void (*clear)(void*), std::uintptr_t at) noexcept {
    __try {
        clear(reinterpret_cast<void*>(at));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
std::uint32_t reset_as_the_game_does(std::uintptr_t core, std::uintptr_t rig_wrapper, bool board) noexcept {
    std::uint32_t done = 0;
    const std::uint8_t one = 1;
    if (rig_wrapper && !(rig_wrapper & 7) && source_writable(rig_wrapper + wf::rig_reseed, 1) && copy_to(rig_wrapper + wf::rig_reseed, &one, 1)) done |= 1;
    if (!board) return done;
    std::uintptr_t contact{}, object{};
    if (!memory::peek(core + wf::core_contact, contact) || !contact || (contact & 7) || !memory::peek(contact + wf::contact_board, object) || !object ||
        (object & 7))
        return done;
    using Clear = void (*)(void*);
    static const auto clear = []() -> Clear {
        const auto at = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) + wf::clear_board_contacts_rva;
        std::array<std::uint8_t, 16> bytes{};
        return memory::peek(at, bytes) && bytes == wf::clear_board_contacts_bytes ? reinterpret_cast<Clear>(at) : nullptr;
    }();
    if (clear && source_writable(object + wf::board_contacts, wf::board_contacts_size) && clear_guarded(clear, object + wf::board_contacts)) done |= 2;
    bool records = source_writable(object + wf::board_contact_link, 8);
    for (const auto& r : wf::board_records) records = records && source_writable(object + r.at, r.size);
    if (records) {
        static constexpr std::array<std::uint8_t, 0x40> zeros{};
        for (const auto& r : wf::board_records) (void)copy_to(object + r.at, zeros.data(), r.size);
        (void)copy_to(object + wf::board_contact_link, zeros.data(), 8);
        done |= 4;
    }
    return done;
}
// The skater's smoothed place (skater_warp_fields.h, core_smoother) goes with the warp: its place moved as the skater's
// places are (`place_to`), its velocity and error turned. Farther than smoother_most from the skater, or not all
// written, it is started again instead (the game's own way after its resets: at its target, the hub's place, which the
// warp has moved). 1 moved, 2 started again, 0 not looked at (or not started: it starts at the skater by itself).
template <class PlaceTo>
std::uint32_t carry_smoother(std::uintptr_t core, const std::array<float, 9>& turn, const Vec& root, const Vec& body, PlaceTo place_to) noexcept {
    const auto at = core + wf::core_smoother;
    std::array<float, 12> s{}; // place, velocity, error: 16 bytes each
    std::uint8_t started{};
    if (!memory::peek(at, s) || !memory::peek(at + wf::smoother_started, started) || !started || !source_writable(at, wf::smoother_started + 1)) return 0;
    bool finite = true;
    for (const float v : s) finite = finite && std::isfinite(v);
    const Vec place{s[0], s[1], s[2]};
    if (finite && (kept_place::near_to(place, root, wf::smoother_most) || kept_place::near_to(place, body, wf::smoother_most))) {
        const Vec p = place_to(place);
        const Vec v = turned(turn, {s[4], s[5], s[6]});
        const Vec e = turned(turn, {s[8], s[9], s[10]});
        if (copy_to(at, p.data(), sizeof(p)) && copy_to(at + wf::smoother_velocity, v.data(), sizeof(v)) &&
            copy_to(at + wf::smoother_error, e.data(), sizeof(e)))
            return 1;
    }
    const std::uint8_t zero = 0;
    return copy_to(at + wf::smoother_started, &zero, 1) ? 2 : 0;
}
// The animation's root and its two paths (skater_animation_root.h). The game's code, called under a structured handler:
// what the root store finds for the key (its slot's component), the layout of a component, where the root's place is
// kept, a path, and the yaw of a rotation. Each false when the call faulted.
namespace animation_calls {
bool find(std::uintptr_t function, std::uintptr_t roots, std::uintptr_t key, std::uintptr_t& slot) noexcept {
    __try { slot = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t)>(function)(roots, key); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool layout(std::uintptr_t function, std::uintptr_t owner, void* scratch, std::uintptr_t& out) noexcept {
    __try { out = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t, void*)>(function)(owner, scratch); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool places(std::uintptr_t function, std::uintptr_t* out, std::uintptr_t component) noexcept {
    __try { reinterpret_cast<void*(__fastcall*)(std::uintptr_t*, std::uintptr_t)>(function)(out, component); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool path(std::uintptr_t function, std::uintptr_t key, std::uintptr_t& out) noexcept {
    __try { out = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t)>(function)(key); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool yaw(std::uintptr_t function, const float* rotation, float& out) noexcept {
    __try { out = reinterpret_cast<float(__fastcall*)(const float*)>(function)(rotation); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace animation_calls
using Quat = std::array<float, 4>; // x, y, z, w
Quat quat_times(const Quat& a, const Quat& b) noexcept {
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}
Vec quat_turned(const Quat& q, const Vec& v) noexcept {
    const Vec u{q[0], q[1], q[2]};
    const Vec c{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
    const Vec cc{u[1] * c[2] - u[2] * c[1], u[2] * c[0] - u[0] * c[2], u[0] * c[1] - u[1] * c[0]};
    return {v[0] + 2 * (q[3] * c[0] + cc[0]), v[1] + 2 * (q[3] * c[1] + cc[1]), v[2] + 2 * (q[3] * c[2] + cc[2])};
}
// The warp's turn as the animation should take it: the turn, then the least turn that brings the world's up back where
// the turn took it. The animation's root stands up; a doorway in a wall to one in a floor turns its heading only (as the
// skater is levelled out of it).
Quat levelled_turn(const std::array<float, 9>& turn) noexcept {
    const Quat t = quat_of({Vec{turn[0], turn[1], turn[2]}, Vec{turn[3], turn[4], turn[5]}, Vec{turn[6], turn[7], turn[8]}});
    const Vec up{0, 1, 0};
    const Vec a = turned(turn, up);
    const float d = a[0] * up[0] + a[1] * up[1] + a[2] * up[2];
    Quat s{};
    if (d < -0.9999f) s = {1, 0, 0, 0}; // upside down: half a turn about a level axis
    else {
        const Vec c{a[1] * up[2] - a[2] * up[1], a[2] * up[0] - a[0] * up[2], a[0] * up[1] - a[1] * up[0]};
        s = {c[0], c[1], c[2], 1 + d};
        const float n = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2] + s[3] * s[3]);
        for (auto& v : s) v /= n;
    }
    auto r = quat_times(s, t);
    const float n = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
    for (auto& v : r) v /= n;
    return r;
}
// The animation's root and the paths of where it has been go with the warp, as the game's own teleport puts them at the
// new place (skater_animation_root.h): the root's place moved as the skater's places are (`place_to`) and its rotation
// turned by the levelled turn; each path's points moved as the root's place is, their yaws and its speed turned by the
// levelled turn. A path whose last point is farther than 30 m from `root` is not the skater's here: left.
// Bits: 1 the root's place moved, 2 its rotation turned, 4 the first path carried, 8 the second; 0x10 the game's
// functions are not the known ones; 0x20 the root not found; 0x40 its place found nearer the way out already (left).
// `whole_at`: the record the root's whole metres are in, 0 when its place is kept whole or not found.
template <class PlaceTo>
std::uint32_t carry_animation_root(std::uintptr_t base, std::uintptr_t core, const std::array<float, 9>& turn, const Vec& root,
                                   PlaceTo place_to, std::uintptr_t& whole_at) noexcept {
    namespace ar = addr::skater_animation_root;
    float yaw = std::numeric_limits<float>::quiet_NaN(); // the turn about the up given to the yaws
    const auto known = [&](const auto& f) {
        std::array<unsigned char, 32> bytes{};
        return memory::peek(base + f.rva, bytes) && bytes == f.bytes;
    };
    if (!known(ar::root_places) || !known(ar::first_path) || !known(ar::second_path) || !known(ar::yaw_of)) return 0x10;
    const auto in_image = [&](std::uintptr_t a) { return a > base && a - base < supported_build::game_image_size; };
    std::uintptr_t instance{};
    if (!memory::peek(core + ar::core_animation, instance) || !instance || (instance & 7)) return 0x20;
    const std::uintptr_t key = instance + ar::animation_key;
    const std::uintptr_t roots = base + ar::roots_rva;
    std::uintptr_t table{}, find{}, slot{}, held{}, component{};
    if (!memory::peek(roots, table) || !in_image(table) || !memory::peek(table + ar::roots_find, find) || !in_image(find) ||
        !animation_calls::find(find, roots, key, slot) || !slot || (slot & 7) || !memory::peek(slot, held) || !held || (held & 7) ||
        !memory::peek(held + ar::slot_component, component) || !component || (component & 7))
        return 0x20;
    std::uint32_t done = 0;
    const Quat r = levelled_turn(turn);
    // The root's place.
    std::uintptr_t at[2]{};
    if (animation_calls::places(base + ar::root_places.rva, at, component) && at[0] && !(at[0] & 7) && !(at[1] & 7)) {
        whole_at = at[1];
        std::array<float, 4> lo{}, hi{};
        if (memory::peek(at[0] + ar::record_place, lo) && (!at[1] || memory::peek(at[1] + ar::record_place, hi))) {
            const std::array<float, 4> was{lo[0] + hi[0], lo[1] + hi[1], lo[2] + hi[2], lo[3] + hi[3]};
            const Vec place{was[0], was[1], was[2]};
            // (Left where it is nearer the way out than the way in: something before this has moved it already.)
            const bool there = std::isfinite(was[0]) && std::isfinite(was[1]) && std::isfinite(was[2]) && std::isfinite(was[3]);
            if (there && apart(place, place_to(root)) < apart(place, root) && apart(place, place_to(root)) < 30.0f) done |= 0x40;
            else if (there && kept_place::near_to(place, root, 30.0f)) {
                const Vec moved = place_to(place);
                const std::array<float, 4> now{moved[0], moved[1], moved[2], was[3]};
                if (at[1]) {
                    // (Split as the game splits it: an axis past place_split_above keeps its whole metres apart.)
                    for (std::size_t a = 0; a < 4; ++a) {
                        const bool split = std::abs(now[a]) > ar::place_split_above;
                        hi[a] = split ? std::floor(now[a]) : 0.0f;
                        lo[a] = split ? now[a] - hi[a] : now[a];
                    }
                } else lo = now;
                if (source_writable(at[0] + ar::record_place, sizeof(lo)) && (!at[1] || source_writable(at[1] + ar::record_place, sizeof(hi))) &&
                    copy_to(at[0] + ar::record_place, lo.data(), sizeof(lo)) && (!at[1] || copy_to(at[1] + ar::record_place, hi.data(), sizeof(hi))))
                    done |= 1;
            }
        }
    }
    // Its rotation (the game keeps the root's turn from its own frame to the world's: the levelled turn times it), and
    // the turn about the up that gives its yaw.
    std::uintptr_t owner{}, owner_table{}, get{}, layout{};
    std::uint16_t data{};
    alignas(16) std::array<std::uint8_t, 64> scratch{};
    if (memory::peek(component + ar::component_layout, owner) && owner && !(owner & 7) && memory::peek(owner, owner_table) && in_image(owner_table) &&
        memory::peek(owner_table + ar::layout_get, get) && in_image(get) && memory::peek(component + ar::component_data, data) && data &&
        animation_calls::layout(get, owner, scratch.data(), layout) && layout && !(layout & 3)) {
        std::uint32_t record{};
        alignas(16) Quat q{};
        const bool laid = memory::peek(layout + ar::layout_record, record);
        const std::uintptr_t rotation_at = component + data + record + ar::record_rotation;
        // (Where the place was read from, when it is kept whole, is the same record's: a check that this is the root.)
        if (laid && (at[1] || !at[0] || at[0] == component + data + record) && memory::peek(rotation_at, q)) {
            const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
            if (std::isfinite(n) && n > 0.9f && n < 1.1f) {
                alignas(16) Quat now = quat_times(r, q);
                const float m = std::sqrt(now[0] * now[0] + now[1] * now[1] + now[2] * now[2] + now[3] * now[3]);
                for (auto& v : now) v /= m;
                float before{}, after{};
                if (animation_calls::yaw(base + ar::yaw_of.rva, q.data(), before) && animation_calls::yaw(base + ar::yaw_of.rva, now.data(), after) &&
                    std::isfinite(before) && std::isfinite(after)) {
                    constexpr float pi = std::numbers::pi_v<float>;
                    yaw = std::remainder(after - before, 2 * pi);
                }
                if (source_writable(rotation_at, sizeof(now)) && copy_to(rotation_at, now.data(), sizeof(now))) done |= 2;
            }
        }
    }
    // The paths.
    const std::uintptr_t getters[2]{base + ar::first_path.rva, base + ar::second_path.rva};
    for (std::size_t p = 0; p < 2; ++p) {
        std::uintptr_t path{}, begin{}, end{};
        if (!animation_calls::path(getters[p], key, path) || !path || (path & 7) || !memory::peek(path + ar::path_begin, begin) ||
            !memory::peek(path + ar::path_end, end) || !begin || (begin & 15) || end < begin + 16 || ((end - begin) & 15) ||
            (end - begin) / 16 > ar::path_points_most || !source_writable(begin, end - begin))
            continue;
        std::array<float, 4> last{};
        if (!memory::peek(end - 16, last)) continue;
        const Vec last_place{last[0], last[1], last[2]};
        if (!kept_place::near_to(last_place, root, 30.0f) || apart(last_place, place_to(root)) < apart(last_place, root)) continue;
        bool all = true;
        for (std::uintptr_t point = begin; point < end; point += 16) {
            std::array<float, 4> v{};
            if (!memory::peek(point, v) || !std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]) || !std::isfinite(v[3])) { all = false; continue; }
            // (Moved as the root's place is, by the whole turn: the path's last point and the root kept together. Only
            // the yaws and the speed are the levelled turn's.)
            const Vec moved = place_to(Vec{v[0], v[1], v[2]});
            constexpr float pi = std::numbers::pi_v<float>;
            const float turned_yaw = std::isfinite(yaw) ? std::remainder(v[3] + yaw, 2 * pi) : v[3];
            const std::array<float, 4> out{moved[0], moved[1], moved[2], turned_yaw};
            all = copy_to(point, out.data(), sizeof(out)) && all;
        }
        std::array<float, 4> speed{};
        if (memory::peek(path + ar::path_speed, speed) && std::isfinite(speed[0]) && std::isfinite(speed[1]) && std::isfinite(speed[2]) &&
            source_writable(path + ar::path_speed, sizeof(speed))) {
            const Vec s = quat_turned(r, Vec{speed[0], speed[1], speed[2]});
            const std::array<float, 4> out{s[0], s[1], s[2], speed[3]};
            all = copy_to(path + ar::path_speed, out.data(), sizeof(out)) && all;
        }
        if (all) done |= p ? 8u : 4u;
    }
    return done;
}
// The skater's pose goes with the warp too (skater_animation_root.h, core_pose): its two world transforms' rows turned by
// the levelled turn and their places moved as the skater's are (`place_to`), and its whole metres as a place, each only
// where it reads as within 30 m of the skater before the warp (`root`) and nearer it than the way out. Everything that
// draws the skater is carried through the warp's turn with it, so nothing is seen or followed at the way in after it. Bits: 1 the world transform carried, 2 the one
// before, 4 the whole metres; 0x10 the game's code not the known one; 0x20 no pose. `root_whole`: the record of the
// animation root's whole metres (carry_animation_root, before this).
template <class PlaceTo>
std::uint32_t carry_pose(std::uintptr_t base, std::uintptr_t core, const std::array<float, 9>& turn, const Vec& root, PlaceTo place_to,
                         std::uintptr_t root_whole) noexcept {
    namespace ar = addr::skater_animation_root;
    std::array<unsigned char, 32> bytes{};
    if (!memory::peek(base + ar::bone_world.rva, bytes) || bytes != ar::bone_world.bytes) return 0x10;
    std::uintptr_t pose{}, table{}, owner{}, instance{};
    if (!memory::peek(core + ar::core_pose, pose) || !pose || (pose & 7) || !memory::peek(pose, table) || table != base + ar::pose_vtable ||
        !memory::peek(pose + ar::pose_animation, owner) || !memory::peek(core + ar::core_animation, instance) || !owner || owner != instance)
        return 0x20;
    const Quat r = levelled_turn(turn);
    const Vec out_root = place_to(root);
    const auto ours = [&](const Vec& p) {
        return kept_place::near_to(p, root, 30.0f) && apart(p, root) <= apart(p, out_root);
    };
    std::uint32_t done = 0;
    const std::uintptr_t transforms[2]{pose + ar::pose_world, pose + ar::pose_world_before};
    for (std::size_t t = 0; t < 2; ++t) {
        std::array<float, 16> m{};
        if (!memory::peek(transforms[t], m)) continue;
        const Vec place{m[12], m[13], m[14]};
        bool rows_ok = true;
        for (std::size_t row = 0; row < 3; ++row)
            for (std::size_t a = 0; a < 4; ++a) rows_ok = rows_ok && std::isfinite(m[row * 4 + a]) && std::abs(m[row * 4 + a]) < 4.0f;
        if (!rows_ok || !ours(place) || !source_writable(transforms[t], sizeof(m))) continue;
        for (std::size_t row = 0; row < 3; ++row) {
            const Vec v = quat_turned(r, Vec{m[row * 4], m[row * 4 + 1], m[row * 4 + 2]});
            for (std::size_t a = 0; a < 3; ++a) m[row * 4 + a] = v[a];
        }
        const Vec moved = place_to(place);
        for (std::size_t a = 0; a < 3; ++a) m[12 + a] = moved[a];
        if (copy_to(transforms[t], m.data(), sizeof(m))) done |= 1u << t;
    }
    // (The whole metres: an axis near the world's middle keeps none, so they go by what the skater does, not as a place. With
    // none kept at all they are left: the animation's root, carried before this, then holds the whole place itself, and the
    // bones hang from it. Moved too, the skater was drawn, and followed by the camera, a whole trip past the way out. The same
    // where they are the root's own record, already at the way out: they read as either end's when the trip is along an axis
    // that keeps none.)
    std::uintptr_t buffer{};
    std::array<float, 4> whole{};
    if (memory::peek(pose + ar::pose_buffer, buffer) && buffer && !(buffer & 15) && buffer != root_whole && memory::peek(buffer + ar::pose_buffer_offset, whole)) {
        const Vec place{whole[0], whole[1], whole[2]};
        const float here = kept_place::whole_off(place, root, ar::place_split_above), there = kept_place::whole_off(place, out_root, ar::place_split_above);
        if (here >= 0.0f && (there < 0.0f || here <= there) && source_writable(buffer + ar::pose_buffer_offset, sizeof(whole))) {
            const Vec moved = kept_place::whole_moved(place, root, out_root);
            const std::array<float, 4> now{moved[0], moved[1], moved[2], whole[3]};
            if (copy_to(buffer + ar::pose_buffer_offset, now.data(), sizeof(now))) done |= 4;
        }
    }
    return done;
}
// The forces the game has queued on the board's bodies for the engine (skater_warp_fields.h, body_point_forces), and the
// ones its contact object worked out this step: each in the world's frame turned with the warp, a point in the world's
// frame moved as the skater's places are (`place_to`; one farther than 10 m from the skater is left). `bodies` are the
// board's, at the warp's offsets (the body's own +0 is their +0x10). How many vectors were written.
template <class PlaceTo>
std::uint32_t turn_board_forces(std::uintptr_t core, const std::uintptr_t* bodies, std::size_t body_count, const std::array<float, 9>& turn,
                                const Vec& root, PlaceTo place_to) noexcept {
    std::uint32_t done = 0;
    const auto sound = [](const Vec& v) {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && v[0] * v[0] + v[1] * v[1] + v[2] * v[2] < 1.0e14f;
    };
    const auto turn_at = [&](std::uintptr_t at) {
        Vec v{};
        if (!memory::peek(at, v) || !sound(v) || !source_writable(at, sizeof(v))) return;
        const Vec out = turned(turn, v);
        if (copy_to(at, out.data(), sizeof(out))) ++done;
    };
    for (std::size_t b = 0; b < body_count; ++b) {
        if (!bodies[b] || (bodies[b] & 7)) continue;
        const auto head = bodies[b] + wf::body_owner + wf::body_point_forces;
        std::uintptr_t node{};
        if (!memory::peek(head, node)) continue;
        for (std::size_t n = 0; node != head && n < wf::force_nodes_most; ++n) {
            if (!node || (node & 7)) break;
            std::int32_t frame{};
            if (memory::peek(node + wf::force_frame, frame) && frame != 1) turn_at(node + wf::force_vector);
            Vec point{};
            if (memory::peek(node + wf::force_point_frame, frame) && frame != 1 && memory::peek(node + wf::force_point, point) && sound(point) &&
                apart(point, root) < 10.0f && source_writable(node + wf::force_point, sizeof(point))) {
                const Vec moved = place_to(point);
                if (copy_to(node + wf::force_point, moved.data(), sizeof(moved))) ++done;
            }
            if (!memory::peek(node, node)) break;
        }
    }
    std::uintptr_t contact{}, begin{}, end{};
    if (memory::peek(core + wf::core_contact, contact) && contact && !(contact & 7) && memory::peek(contact + wf::contact_forces_begin, begin) &&
        memory::peek(contact + wf::contact_forces_end, end) && begin && !(begin & 7) && end >= begin && (end - begin) % wf::contact_force_size == 0 &&
        (end - begin) / wf::contact_force_size <= wf::force_nodes_most)
        for (auto at = begin; at < end; at += wf::contact_force_size) turn_at(at + wf::contact_force_vector);
    return done;
}
// A kept speed (PluginWarp::kept_speeds): the board's own before the warp.
bool speed_like(const Vec& v, const Vec& board) noexcept {
    const float a = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), b = std::sqrt(board[0] * board[0] + board[1] * board[1] + board[2] * board[2]);
    if (!std::isfinite(a) || !(b > 1.5f) || std::abs(a - b) > 0.2f * b) return false;
    return (v[0] * board[0] + v[1] * board[1] + v[2] * board[2]) / (a * b) > 0.98f;
}
void keep_speed(PluginWarp& w, std::uintptr_t at) noexcept {
    for (std::size_t i = 0; i < w.kept_speed_count; ++i)
        if (w.kept_speeds[i] == at) return;
    if (w.kept_speed_count < w.kept_speeds.size()) w.kept_speeds[w.kept_speed_count++] = at;
}
// (On the board; off it, the board object's alone while the board goes along.) What the skater's objects keep of where it is
// and how it moves (skater_warp_fields' kept), as it is
// before anything is written: each place within near_reach of the skater (flight_reach for one of its flight's, and
// then not near the world's middle), with its rows when the three 0x30 before it are a rotation's; each speed that is the
// board's own now (speed_like: in another state the same field holds another); each turn that is a unit quaternion. A
// field kept in two objects at once (the trajectory through either air state) is taken once. Nothing is written here.
// (No places where the skater is so near the world's middle that an offset and a place are not told apart: kept_place.h.)
void find_kept(PluginWarp& w, const std::array<std::uintptr_t, static_cast<std::size_t>(wf::Held::count)>& objects, const Vec& root,
               const Vec& velocity, const std::array<std::pair<std::uintptr_t, std::uintptr_t>, 3>& skip) noexcept {
    w.cached_count = 0;
    w.facing_count = 0;
    w.kept_speed_count = 0;
    const bool places = kept_place::length(root) > 2 * wf::near_reach;
    const auto taken = [&](std::uintptr_t at) {
        for (std::size_t i = 0; i < w.cached_count; ++i) if (w.cached[i].at == at) return true;
        return false;
    };
    for (const auto& k : wf::kept) {
        const std::uintptr_t object = objects[static_cast<std::size_t>(k.object)];
        if (!object || (object & 7)) continue;
        for (std::size_t i = 0; i < k.count; ++i) {
            const std::uint32_t offset = k.offset + static_cast<std::uint32_t>(i) * k.stride;
            const std::uintptr_t at = object + offset;
            bool skipped = false;
            for (const auto& [from, to] : skip) skipped = skipped || (from && at + 16 > from && at < to);
            std::array<float, 4> v{};
            if (skipped || !memory::peek(at, v)) continue;
            const Vec p{v[0], v[1], v[2]};
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
            if (k.kind == wf::Hold::speed) {
                if (speed_like(p, velocity)) keep_speed(w, at);
                continue;
            }
            if (k.kind == wf::Hold::turn) {
                const float n = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3];
                if (std::abs(n - 1.0f) < 0.002f && w.facing_count < w.facings.size()) w.facings[w.facing_count++] = {at, 2, v};
                continue;
            }
            if (!places || !kept_place::near_to(p, root, k.flight ? wf::flight_reach : wf::near_reach) || w.cached_count >= w.cached.size() || taken(at)) continue;
            if (k.flight && !(std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) > 20.0f)) continue;
            auto& c = w.cached[w.cached_count++];
            c = {};
            c.at = at;
            c.object = static_cast<std::uint32_t>(k.object);
            c.offset = offset;
            c.old_place = p;
            std::array<Vec, 3> rows{};
            if (offset >= 0x30 && memory::peek(at - 0x30, rows[0]) && memory::peek(at - 0x20, rows[1]) && memory::peek(at - 0x10, rows[2]) &&
                turn_rows(rows))
                c.rows = true, c.old_rows = rows;
        }
    }
}
// Each place found moved as the skater is (and its rows turned).
void move_cached_places(PluginWarp& w, std::uintptr_t state_object, const Vec& lift = {}) noexcept {
    for (std::size_t i = 0; i < w.cached_count; ++i) {
        const auto& c = w.cached[i];
        const Vec warped_place = warped(w.turn, w.from, w.to, c.old_place);
        const Vec new_place{warped_place[0] + lift[0], warped_place[1] + lift[1], warped_place[2] + lift[2]};
        bool ok = source_writable(c.rows ? c.at - 0x30 : c.at, c.rows ? 0x3c : 12);
        if (ok && c.rows)
            for (std::size_t r = 0; r < 3; ++r) {
                const auto row = turned(w.turn, c.old_rows[r]);
                ok = ok && copy_to(c.at - 0x30 + r * 0x10, row.data(), sizeof(row));
            }
        ok = ok && copy_to(c.at, new_place.data(), sizeof(new_place));
        // (A place of the context copied each step from the core's state object: its source moved too, when it holds
        // the same place, so the next step's copy is the moved one.)
        if (!ok || c.rows || c.object != static_cast<std::uint32_t>(wf::Held::context) || !state_object || (state_object & 7)) continue;
        for (const auto& [source, copy] : wf::state_copies) {
            if (copy != c.offset) continue;
            Vec was{};
            if (memory::peek(state_object + source, was) && std::isfinite(was[0]) && std::isfinite(was[1]) && std::isfinite(was[2]) &&
                apart(was, c.old_place) < 0.001f && source_writable(state_object + source, sizeof(was)))
                (void)copy_to(state_object + source, new_place.data(), sizeof(new_place));
            break;
        }
    }
    // The facings: as the rows are turned (each row R times it), one kept as the rows give it is q times the turn's
    // conjugate, and one kept as their conjugate is the turn times q.
    const auto t = quat_of({Vec{w.turn[0], w.turn[1], w.turn[2]}, Vec{w.turn[3], w.turn[4], w.turn[5]}, Vec{w.turn[6], w.turn[7], w.turn[8]}});
    const auto times = [](const std::array<float, 4>& a, const std::array<float, 4>& b) {
        return std::array<float, 4>{a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    };
    for (std::size_t i = 0; i < w.facing_count; ++i) {
        const auto& f = w.facings[i];
        const auto q = f.as == 1 ? times(f.old_turn, std::array<float, 4>{-t[0], -t[1], -t[2], t[3]}) : times(t, f.old_turn);
        if (source_writable(f.at, sizeof(q))) (void)copy_to(f.at, q.data(), sizeof(q));
    }
}
// (On the board.) The board's two frames its flight is filled from (launches.h), as they were before the warp wrote
// anything. Left as they were, the launch filled after the warp (trainer::carry_flight) had the way in's heading, and in
// the air the skater and the camera turned back to it (2026-12-15).
struct KeptFrames {
    std::uintptr_t object{};
    std::array<Vec, 3> first{}, second{}, previous{};
    Vec place{}, previous_place{};
    // What the first frame is built from again in every step (launches.h): the heading and the up; and what the up is
    // steered by, turned with them when each reads as it should: the up's two copies, its target and the filter's value
    // (unit), and the filter's input before and its three rates (finite).
    Vec heading{}, up{};
    std::array<Vec, 8> also{};
    std::uint32_t also_kept{}; // (bits, as frames_also_at)
    bool place_kept{}, transposed{}, previous_kept{}, previous_place_kept{}, source_kept{};
    std::uint32_t state{}; // 0 not found, 1 read, 2 not a rotation, 3 not writable, 6 not readable
};
constexpr std::array<std::uintptr_t, 8> frames_also_at{addr::launches::frames_up_copy, addr::launches::frames_up_before, addr::launches::frames_up_target,
    addr::launches::frames_up_filter, addr::launches::frames_up_filter + 0x10, addr::launches::frames_up_filter + 0x20, addr::launches::frames_up_filter + 0x30,
    addr::launches::frames_up_filter + 0x40};
constexpr std::uint32_t frames_also_units = 0x0fu; // (the first four are directions; the rest plain vectors)
bool rotation_rows(const std::array<Vec, 3>& m) noexcept {
    const auto dot = [](const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    if (!unit_row(m[0]) || !unit_row(m[1]) || !unit_row(m[2]) || std::abs(dot(m[0], m[1])) > 0.05f || std::abs(dot(m[0], m[2])) > 0.05f ||
        std::abs(dot(m[1], m[2])) > 0.05f)
        return false;
    const Vec c{m[0][1] * m[1][2] - m[0][2] * m[1][1], m[0][2] * m[1][0] - m[0][0] * m[1][2], m[0][0] * m[1][1] - m[0][1] * m[1][0]};
    return dot(c, m[2]) > 0.9f; // (not a reflection)
}
KeptFrames read_kept_frames(std::uintptr_t core, std::uintptr_t context, const Vec& root) noexcept {
    namespace launch = addr::launches;
    KeptFrames k{};
    std::uintptr_t state_object{}, rig{}, first{};
    if (!memory::peek(core + launch::core_state_now, state_object) || !state_object || !memory::peek(state_object + launch::state_rig, rig) || !rig ||
        !memory::peek(rig, first) || first != context || !memory::peek(rig + launch::rig_frames_object, k.object) || !k.object || (k.object & 7)) {
        k.object = 0;
        return k;
    }
    k.state = 6;
    std::array<float, 16> a{}, b{};
    if (!memory::peek(k.object + launch::frames_first, a) || !memory::peek(k.object + launch::frames_second, b)) return k;
    k.state = 2;
    for (std::size_t r = 0; r < 3; ++r) k.first[r] = {a[r * 4], a[r * 4 + 1], a[r * 4 + 2]}, k.second[r] = {b[r * 4], b[r * 4 + 1], b[r * 4 + 2]};
    if (!rotation_rows(k.first)) return k;
    float off = 0;
    for (std::size_t r = 0; r < 3; ++r)
        for (std::size_t c = 0; c < 3; ++c) off = std::max(off, std::abs(k.second[r][c] - k.first[c][r]));
    k.transposed = off < 0.01f;
    if (!k.transposed && !rotation_rows(k.second)) return k;
    k.place = {a[12], a[13], a[14]};
    const auto near_root = [&](const Vec& v) { return kept_place::near_to(v, root, 60.0f); };
    k.place_kept = near_root(k.place);
    // The heading and the up the frame is built from, taken only as the build knows them: unit, square to each other,
    // and the parent frame plain (no turn, no place), so that they are the world's directions the frame is.
    std::array<float, 16> parent{}, previous{};
    k.source_kept = memory::peek(k.object + launch::frames_parent, parent) && memory::peek(k.object + launch::frames_heading, k.heading) &&
                    memory::peek(k.object + launch::frames_up, k.up) && unit_row(k.heading) && unit_row(k.up) &&
                    source_writable(k.object + launch::frames_up, 0x10) && source_writable(k.object + launch::frames_heading, 0x0c);
    for (std::size_t r = 0; r < 4 && k.source_kept; ++r)
        for (std::size_t c = 0; c < 3; ++c) k.source_kept = k.source_kept && std::abs(parent[r * 4 + c] - (r == c ? 1.0f : 0.0f)) < 1e-3f;
    k.source_kept = k.source_kept && std::abs(k.heading[0] * k.up[0] + k.heading[1] * k.up[1] + k.heading[2] * k.up[2]) < 0.05f;
    for (std::size_t i = 0; i < k.also.size() && k.source_kept; ++i) {
        Vec v{};
        const bool unit = (frames_also_units >> i) & 1u;
        if (!memory::peek(k.object + frames_also_at[i], v) || !std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]) || (unit && !unit_row(v)) ||
            !source_writable(k.object + frames_also_at[i], 0x0c))
            continue;
        k.also[i] = v;
        k.also_kept |= 1u << i;
    }
    // The frame kept from the step before, the spin made so far measured from it: turned with the heading, or the next
    // step counted the warp's turn as a spin of the trick's.
    if (k.source_kept && memory::peek(k.object + launch::frames_previous, previous) && source_writable(k.object + launch::frames_previous, 0x3c)) {
        for (std::size_t r = 0; r < 3; ++r) k.previous[r] = {previous[r * 4], previous[r * 4 + 1], previous[r * 4 + 2]};
        k.previous_kept = rotation_rows(k.previous);
        k.previous_place = {previous[12], previous[13], previous[14]};
        k.previous_place_kept = k.previous_kept && near_root(k.previous_place);
    }
    k.state = source_writable(k.object + launch::frames_first, 0x3c) && source_writable(k.object + launch::frames_second, 0x3c) ? 1 : 3;
    return k;
}
// Turned as the skater is (its place, kept near the skater, moved), the second kept the first's transpose (with its
// place, the first's turned back) when it was; when the heading and the up it is built from again are as known, they,
// what steers the up, and the frame kept from the step before are turned too. 4 turned (what it is built from left: not
// as known), 5 turned with what it is built from.
std::uint32_t turn_kept_frames(const PluginWarp& w, const KeptFrames& k) noexcept {
    namespace launch = addr::launches;
    if (k.state != 1) return k.state;
    std::array<Vec, 3> first{}, second{};
    for (std::size_t r = 0; r < 3; ++r) first[r] = turned(w.turn, k.first[r]);
    for (std::size_t r = 0; r < 3; ++r) second[r] = k.transposed ? Vec{first[0][r], first[1][r], first[2][r]} : turned(w.turn, k.second[r]);
    bool ok = true;
    for (std::size_t r = 0; r < 3; ++r) ok = ok && copy_to(k.object + launch::frames_first + r * 0x10, first[r].data(), sizeof(Vec));
    const auto place = k.place_kept ? warped(w.turn, w.from, w.to, k.place) : k.place;
    if (k.place_kept) ok = ok && copy_to(k.object + launch::frames_first + 0x30, place.data(), sizeof(place));
    if (k.transposed && std::isfinite(place[0]) && std::isfinite(place[1]) && std::isfinite(place[2])) {
        // (The transpose's place, as 474A490 makes it: each of the first's rows against the first's place, negated.)
        const Vec back{-(first[0][0] * place[0] + first[0][1] * place[1] + first[0][2] * place[2]),
                       -(first[1][0] * place[0] + first[1][1] * place[1] + first[1][2] * place[2]),
                       -(first[2][0] * place[0] + first[2][1] * place[1] + first[2][2] * place[2])};
        ok = ok && copy_to(k.object + launch::frames_second + 0x30, back.data(), sizeof(back));
    }
    for (std::size_t r = 0; r < 3; ++r) ok = ok && copy_to(k.object + launch::frames_second + r * 0x10, second[r].data(), sizeof(Vec));
    if (!ok) return 3;
    if (!k.source_kept) return 4;
    bool all = true;
    for (const auto& [at, v] : {std::pair{launch::frames_heading, k.heading}, std::pair{launch::frames_up, k.up}}) {
        const auto t = turned(w.turn, v);
        all = copy_to(k.object + at, t.data(), sizeof(t)) && all; // (each one's fourth float left)
    }
    for (std::size_t i = 0; i < k.also.size(); ++i)
        if ((k.also_kept >> i) & 1u) {
            const auto t = turned(w.turn, k.also[i]);
            all = copy_to(k.object + frames_also_at[i], t.data(), sizeof(t)) && all;
        }
    if (k.previous_kept) {
        for (std::size_t r = 0; r < 3; ++r) {
            const auto row = turned(w.turn, k.previous[r]);
            all = copy_to(k.object + launch::frames_previous + r * 0x10, row.data(), sizeof(row)) && all;
        }
        if (k.previous_place_kept) {
            const auto moved = warped(w.turn, w.from, w.to, k.previous_place);
            all = copy_to(k.object + launch::frames_previous + 0x30, moved.data(), sizeof(moved)) && all;
        }
    }
    return all ? 5 : 4;
}
}
// The capsule's two functions (skater_proxy.h), called under a structured handler: a place read (snap false) or a snap.
bool capsule_call(std::uintptr_t function, std::uintptr_t proxy, float* place, std::uint8_t hard, bool snap) noexcept {
    __try {
        if (snap) reinterpret_cast<void(__fastcall*)(std::uintptr_t, const float*, std::uint8_t)>(function)(proxy, place, hard);
        else reinterpret_cast<void(__fastcall*)(std::uintptr_t, float*)>(function)(proxy, place);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool level_add_spin(PluginWarp& w, const Vec& spin_now); // (below; a failed write throws)
void say_settle(PluginWarp& w) noexcept;                  // (below)
void apply_plugin_warp(std::uintptr_t core, bool in_motion = false) noexcept {
    auto& w = plugin_warp();
    if (!w.pending.load(std::memory_order_acquire)) return;
    std::unique_lock lock(w.mutex, std::try_to_lock);
    if (!lock) return;
    const ULONGLONG ticks = GetTickCount64();
    const auto refuse = [&](std::uint32_t why) {
        w.reason.store(why, std::memory_order_relaxed);
        w.refusal.store(why, std::memory_order_relaxed);
        w.refused.fetch_add(1, std::memory_order_relaxed);
        w.pending.store(false, std::memory_order_release);
        // (A velocity asked with it was waiting for it, and is the way out's: not given to a skater still at the way in.
        // One asked on its own, with no warp waiting, is left to be given.)
        if (auto& v = plugin_velocity(); v.pending.load(std::memory_order_acquire)) {
            std::lock_guard velocity_lock(v.mutex);
            if (!v.with_warp) return;
            v.spin_set = false;
            v.hold = 0;
            v.pending.store(false, std::memory_order_release);
        }
    };
    if (ticks >= w.expires) return refuse(warp_late); // no physics step of the local skater took it in time
    auto& p = push_speed();
    if (ticks >= p.expires.load(std::memory_order_acquire)) return;
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    bool writing = false, board_taken = false;
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, p.client, p.entity);
        if (bodies.core != core) return;
        // Off the board the game's motion call poses the skeleton's anchors from its target each step
        // (Skate.exe 0x47758a0: two bodies of the object at rig+2f18 set whole, and the skeleton is
        // driven to them), so a warp carried out after that call was undone in the same step. It
        // waits for the call.
        // (On the board too while the game's motion call runs there, as in a quickdrop.)
        if (!in_motion && w.deferred < 3 && (bodies.offboard || motion_call_lately(bodies.rig_wrapper, 100))) { ++w.deferred; return; }
        // (A leveling of the last warp's still on: its spin taken off first, so the bodies' speeds turned are their own.)
        if (w.level_core.load(std::memory_order_relaxed) == core) {
            try {
                (void)level_add_spin(w, {});
            } catch (...) {}
        }
        SourceReader reader;
        if (reader.value<std::uint8_t>(p.entity, addr::rigid_bodies::entity_teleport) != 0) return; // teleporting
        std::array<WarpBody, 43> list{};
        std::size_t count = 0;
        // Off the board, the board goes with the skater only while in their hands: lifted off the ground near them. One
        // left lying, or flung away, is no part of them and stays where it is. (Moved with them, a board lying by the way
        // in came out as far behind the way out, inside what stood behind it, and fell out of the world; 2026-12-15.)
        // Or while it goes along with them: within 1.5 m of the pelvis and moving with it (both faster than 2 m/s, apart by
        // less than a quarter of the pelvis's speed or 2 m/s), as in a coffin, the skater lying on it (a ragdoll's state off
        // the board). Left at the way in, the game drew the skater back to it and the warp's take-back put them out again,
        // three times, flung. Or while it rolls on under them, as through a hippy jump (the game takes the
        // skater off the board for it): within 1.5 m of the pelvis along the ground and up to 3.5 m below it, both going
        // faster than 2 m/s along the ground and apart there by less than a quarter of the pelvis's speed or 2 m/s. (Up and
        // down they part: the skater rises and falls over a board that rolls on level. Left at the way in, the skater came
        // out with no board to land on.)
        bool board_with = true;
        if (bodies.offboard) {
            WarpBody first{};
            const Vec& r = bodies.root;
            const bool board_read = warp_read(reader, bodies.parts[0], r, first) == 0;
            board_with = board_read && apart(first.position, r) < 1.5f && first.position[1] - r[1] > 0.3f;
            WarpBody hips{};
            if (!board_with && board_read && warp_read(reader, bodies.parts[31], r, hips) == 0) {
                const float hips_speed = std::sqrt(hips.velocity[0] * hips.velocity[0] + hips.velocity[1] * hips.velocity[1] + hips.velocity[2] * hips.velocity[2]);
                const float board_speed = std::sqrt(first.velocity[0] * first.velocity[0] + first.velocity[1] * first.velocity[1] + first.velocity[2] * first.velocity[2]);
                board_with = apart(first.position, hips.position) < 1.5f && hips_speed > 2.0f && board_speed > 2.0f &&
                             apart(first.velocity, hips.velocity) < std::max(2.0f, 0.25f * hips_speed);
                if (!board_with) {
                    const auto along_ground = [](const Vec& v) { return Vec{v[0], 0.0f, v[2]}; };
                    const float hips_level = std::hypot(hips.velocity[0], hips.velocity[2]);
                    const float board_level = std::hypot(first.velocity[0], first.velocity[2]);
                    const float below = hips.position[1] - first.position[1];
                    board_with = apart(along_ground(first.position), along_ground(hips.position)) < 1.5f && below > 0.0f && below < 3.5f && hips_level > 2.0f &&
                                 board_level > 2.0f && apart(along_ground(first.velocity), along_ground(hips.velocity)) < std::max(2.0f, 0.25f * hips_level);
                }
            }
        }
        // Off the board, where the body is: 0.9 m below the skeleton's pelvis (body 23 of it, 31 here). In a bail the
        // game's own places (its root, the capsule, the motion target) stay behind while the body falls on. Moved as
        // rigidly as the body, one left above a floor's opening came out as far behind the way out (2.4 m behind a
        // ceiling, inside the level), the body was pulled back to it and fell out of the world. A place of the
        // skater's that far from the body is put with the body at the way out.
        Vec body_place = bodies.root;
        if (bodies.offboard) {
            const auto hips = reader.value<Vec>(bodies.parts[31], wf::body_place);
            if (std::isfinite(hips[0]) && std::isfinite(hips[1]) && std::isfinite(hips[2]) && apart(hips, bodies.root) < 30.0f)
                body_place = {hips[0], hips[1] - 0.9f, hips[2]};
        }
        const auto carried = [&](const Vec& place) {
            return bodies.offboard && apart(place, body_place) > left_behind_most ? warped(w.turn, w.from, w.to, body_place) : warped(w.turn, w.from, w.to, place);
        };
        std::size_t board_count = 0; // (the board's bodies taken: list's first)
        for (std::size_t index = 0; index < bodies.parts.size(); ++index) {
            if (index < 9 && !board_with) continue;
            const int check = warp_read(reader, bodies.parts[index], bodies.root, list[count]);
            // (Off the board, a board's body far from the skater: the board is no part of it now, and is left where it is,
            // all of it, so the bodies taken stay the board's 9 first or none of them. Else the warp waits for a sounder
            // step.)
            if (check == 3 && index < 9 && bodies.offboard) {
                board_with = false;
                count = board_count = 0; // (only the board's bodies were taken before it)
                continue;
            }
            if (check) {
                w.refused_body = static_cast<std::uint32_t>(index), w.refused_check = static_cast<std::uint32_t>(check);
                return refuse(warp_body_unlike);
            }
            ++count;
            if (index < 9) board_count = count;
        }
        // The skeleton's bodies the velocity writers leave out (0, 24 and 25): moved too when they
        // read as bodies of this skeleton near the skater, so nothing is left behind to pull at it.
        const auto rig = reader.pointer(bodies.rig_wrapper, addr::skater_state::rig_physics_offset);
        const auto rig_parts = reader.pointer(rig, addr::skater_state::physics_bodies_offset);
        for (const std::size_t index : {std::size_t{0}, std::size_t{24}, std::size_t{25}}) {
            const auto body = rig_parts + index * wf::body_size;
            std::uintptr_t owner{};
            if (!memory::peek(body + wf::body_owner, owner) || owner != rig) continue;
            if (!source_writable(body + wf::body_rows, 0x80)) continue;
            WarpBody extra;
            try { if (warp_read(reader, body, bodies.root, extra) == 0) list[count++] = extra; } catch (...) {}
        }
        // The skeleton's anchors: off the board the game's motion call sets two of them whole from its target
        // each step (Skate.exe 0x144775B8D: [rig wrapper+2f18], its body array at +240, bodies 2 and 3); on
        // the board and in the air nothing moved them with a warp, and the skeleton was pulled back to them
        // across the gap. Every body of that array that reads as one near the skater, with the anchors' owner,
        // goes with it.
        const std::size_t anchor_first = count;
        std::uintptr_t anchor_parts{};
        {
            std::uintptr_t anchors{}, owner{};
            if (memory::peek(bodies.rig_wrapper + wf::rig_anchors, anchors) && anchors && memory::peek(anchors + wf::anchors_bodies, anchor_parts) && anchor_parts &&
                memory::peek(anchor_parts + 2 * wf::body_size + wf::body_owner, owner) && owner) {
                for (std::size_t index = 0; index < PluginWarp::anchors_most && count < list.size(); ++index) {
                    const auto body = anchor_parts + index * wf::body_size;
                    std::uintptr_t its_owner{};
                    if (!memory::peek(body + wf::body_owner, its_owner) || its_owner != owner) continue;
                    bool already = false;
                    for (std::size_t i = 0; i < count; ++i) if (list[i].at == body) already = true;
                    if (already) continue;
                    if (!source_writable(body + wf::body_rows, 0x80)) continue;
                    WarpBody anchor;
                    try { if (warp_read(reader, body, bodies.root, anchor) == 0) list[count++] = anchor; } catch (...) {}
                }
            }
        }
        const std::size_t anchor_count = count - anchor_first;
        // The motion target the game kept from its last step (off the board the next one starts from it).
        std::array<float, 16> previous{};
        const bool previous_valid = reader.raw(bodies.rig_wrapper + wf::rig_previous, previous.data(), sizeof(previous)) &&
            valid_flight_transform(previous) && apart({previous[12], previous[13], previous[14]}, bodies.root) < 10.0f &&
            source_writable(bodies.rig_wrapper + wf::rig_previous, sizeof(previous));
        // What else the game keeps of where the skater is. In the context: the root the on-foot states
        // start each step from (+8e0), two places they may take instead (+7c0, +830, chosen by the
        // flags at +9c0) and the two directions the target's rotation is built from (+7b0, +7e0); read
        // in Skate.exe 0x48318a0. In the rig: the place and rotation of the last target (+5870,
        // +5890), from which the motion call works out the root's velocity and spin (0x476a610).
        bool root_moved = false; // (the context's root at +8e0, by the near places below)
        std::array<Vec, 3> near_places{};
        std::array<bool, 3> near_read{}, near_ok{};
        std::array<Vec, 2> facings{};
        std::array<bool, 2> facing_ok{};
        const auto& place_at = wf::context_places;
        const auto& facing_at = wf::context_facings;
        for (std::size_t i = 0; i < 3; ++i) {
            Vec v{};
            if (!memory::peek(bodies.context + place_at[i], v) || !std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
            near_read[i] = true;
            near_places[i] = v;
            near_ok[i] = kept_place::near_to(v, bodies.root, 3.0f) && source_writable(bodies.context + place_at[i], sizeof(v));
        }
        for (std::size_t i = 0; i < 2; ++i) {
            Vec v{};
            facing_ok[i] = memory::peek(bodies.context + facing_at[i], v) && unit_row(v) && source_writable(bodies.context + facing_at[i], sizeof(v));
            facings[i] = v;
        }
        // The pose input ([core+3c8]) the game copies the context's +7a0..+8df from every step (47D7AC0: +1e0 to +7a0,
        // +1f0 to +7b0, +200 to +7c0, +280..+2bf to +7d0..+80f, +220 to +810, +230 to +820, +250 to +830, +2c0..+2ff to
        // +840..+87f, +260 to +880, +270 to +890, +320..+35f to +8a0..+8df). On the board its places are moved with the
        // skater as the context's are (find_kept, below) and the two directions the context's at +7b0 and +7e0
        // come from (+1f0, +290) are turned: left, the next step copied the old ones back, and a skater that came off its
        // board after a warp stood back at the way in, in the wall beside it (2026-12-15).
        std::uintptr_t pose_input{};
        if (!memory::peek(core + wf::core_state, pose_input) || (pose_input & 0xf)) pose_input = 0;
        const auto& pose_facing_at = wf::state_facings;
        std::array<Vec, 2> pose_facings{};
        std::array<bool, 2> pose_facing_ok{};
        for (std::size_t i = 0; i < 2 && pose_input && !bodies.offboard; ++i)
            pose_facing_ok[i] = memory::peek(pose_input + pose_facing_at[i], pose_facings[i]) && unit_row(pose_facings[i]) &&
                                source_writable(pose_input + pose_facing_at[i], sizeof(Vec));
        std::uint32_t on_foot_state = 0xffff;
        if (bodies.offboard) {
            std::uintptr_t parent{}, active{}, table{};
            if (memory::peek(core + addr::offboard_flight::core_offboard_offset, parent) && parent && memory::peek(parent, table) &&
                table == state.trial.base + addr::offboard_flight::offboard_flight_vtable &&
                memory::peek(parent + addr::offboard_flight::state_now_offset, active) && active > parent && active - parent < 0x10000)
                on_foot_state = static_cast<std::uint32_t>(active - parent);
        }
        Vec kept_place{};
        std::array<float, 4> kept_turn{};
        const bool kept_place_ok = previous_valid && memory::peek(bodies.rig_wrapper + wf::rig_target_place, kept_place) &&
            apart(kept_place, {previous[12], previous[13], previous[14]}) < 3.0f &&
            source_writable(bodies.rig_wrapper + wf::rig_target_place, sizeof(kept_place));
        int kept_turn_as = 0; // 1: as the rows give it, 2: its conjugate
        if (previous_valid && memory::peek(bodies.rig_wrapper + wf::rig_target_turn, kept_turn) &&
            source_writable(bodies.rig_wrapper + wf::rig_target_turn, sizeof(kept_turn))) {
            const auto q = quat_of({Vec{previous[0], previous[1], previous[2]}, Vec{previous[4], previous[5], previous[6]}, Vec{previous[8], previous[9], previous[10]}});
            const float w_part = q[3] * kept_turn[3];
            const float same = q[0] * kept_turn[0] + q[1] * kept_turn[1] + q[2] * kept_turn[2];
            if (std::abs(same + w_part) > 0.999f) kept_turn_as = 1;
            else if (std::abs(w_part - same) > 0.999f) kept_turn_as = 2;
        }
        // On the board nothing poses the skeleton from a motion target (the game's motion call is the on-foot
        // states' own): what pulls it back to where it was after a warp is whatever else is kept of that
        // place. Everything that reads as one of the skater's places in its objects is found here, before
        // anything is written, and moved with it below.
        KeptFrames frames{};
        // (On the board.) The world vector a launch is filled from (launches.h: the context's +540) and the core's one it is
        // copied from every step, as they are before anything is written. Left, the game's own launch from the way out
        // (made in Physics Air after a warp in the air) was filled with the way in's (2026-12-15).
        std::array<Vec, 2> fill_directions{};
        const std::array<std::uintptr_t, 2> fill_at{bodies.context + addr::launches::context_fill_direction, core + addr::launches::core_fill_direction};
        std::uint32_t fill_ok = 0;
        if (!bodies.offboard) {
            for (std::size_t i = 0; i < fill_at.size(); ++i) {
                auto& v = fill_directions[i];
                if (memory::peek(fill_at[i], v) && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
                    v[0] * v[0] + v[1] * v[1] + v[2] * v[2] < 1.0e6f && source_writable(fill_at[i], sizeof(Vec)))
                    fill_ok |= 1u << i;
            }
        }
        if (!bodies.offboard) {
            // (The flight's parameters as they are before anything is written: see carry_flight below. And the board's
            // frames they are filled from, turned below.)
            trainer::carry_prepare(core);
            frames = read_kept_frames(core, bodies.context, bodies.root);
            const auto board_object = reader.pointer(reader.pointer(core, wf::core_contact), wf::contact_board);
            const auto board_parts = reader.pointer(board_object, addr::skater_state::physics_bodies_offset);
            // The objects skater_warp_fields' kept names (as wf::Held numbers them).
            std::array<std::uintptr_t, static_cast<std::size_t>(wf::Held::count)> objects{};
            const auto object = [&](wf::Held h) -> std::uintptr_t& { return objects[static_cast<std::size_t>(h)]; };
            object(wf::Held::core) = core;
            object(wf::Held::context) = bodies.context;
            object(wf::Held::rig) = bodies.rig_wrapper;
            object(wf::Held::board) = board_object;
            object(wf::Held::entity) = p.entity;
            if (!memory::peek(core + wf::core_state, object(wf::Held::pose_input))) object(wf::Held::pose_input) = 0;
            {
                // (The trajectory only through one of the two air states: what another state keeps at +0x30 may be none.)
                std::uintptr_t state_now{}, known{}, air{};
                if (memory::peek(core + wf::core_state_now, state_now) && memory::peek(core + wf::core_known_air, known) &&
                    memory::peek(core + wf::core_air, air)) {
                    object(wf::Held::known_air) = known;
                    object(wf::Held::air) = air;
                    const std::uintptr_t through = state_now == known || state_now == air ? state_now : known;
                    if (!through || (through & 7) || !memory::peek(through + wf::state_trajectory, object(wf::Held::trajectory))) object(wf::Held::trajectory) = 0;
                }
                std::array<std::uintptr_t, wf::hub_sizes.size()> hub{};
                std::uintptr_t hub_at{};
                if (memory::peek(core + wf::core_hub, hub_at) && hub_at && !(hub_at & 7) && memory::peek(hub_at, hub))
                    for (std::size_t i = 0; i < hub.size(); ++i) objects[static_cast<std::size_t>(wf::Held::hub0) + i] = hub[i];
                for (std::size_t i = 0; i < wf::core_objects.size(); ++i)
                    if (!memory::peek(core + wf::core_objects[i].at, objects[static_cast<std::size_t>(wf::Held::object0) + i]))
                        objects[static_cast<std::size_t>(wf::Held::object0) + i] = 0;
            }
            find_kept(w, objects, bodies.root, list[0].velocity, {{{board_parts, board_parts + 9 * wf::body_size}, {rig_parts, rig_parts + 26 * wf::body_size},
                {anchor_parts, anchor_parts ? anchor_parts + PluginWarp::anchors_most * wf::body_size : 0}}});
        } else {
            w.cached_count = 0;
            w.facing_count = 0;
            w.kept_speed_count = 0;
            // Off the board with the board taken along (as when lying on it): the board object's own kept places and speeds
            // go with it as they do on the board. (The others are the board-riding states' and are left.)
            std::uintptr_t contact{}, board_object{}, board_parts{};
            if (board_with && memory::peek(core + wf::core_contact, contact) && contact && !(contact & 7) &&
                memory::peek(contact + wf::contact_board, board_object) && board_object && !(board_object & 7) &&
                memory::peek(board_object + addr::skater_state::physics_bodies_offset, board_parts)) {
                std::array<std::uintptr_t, static_cast<std::size_t>(wf::Held::count)> objects{};
                objects[static_cast<std::size_t>(wf::Held::board)] = board_object;
                find_kept(w, objects, bodies.root, list[0].velocity, {{{board_parts, board_parts + 9 * wf::body_size}, {rig_parts, rig_parts + 26 * wf::body_size},
                    {anchor_parts, anchor_parts ? anchor_parts + PluginWarp::anchors_most * wf::body_size : 0}}});
            }
        }
        // The fields the game keeps between steps (skater_warp_fields.h), as they are before anything is written (the place
        // scan above may hold some of them as well: it writes the same values).
        struct Named {
            std::uintptr_t at{};
            wf::Kind kind{};
            std::array<float, 4> value{};
        };
        std::array<Named, 128> named{};
        std::size_t named_count = 0;
        const auto plant = plant_record::of(core, bodies.context);
        {
            std::uintptr_t contact{}, air{}, known_air{}, frames_object{}, hub{}, hub2{};
            if (!memory::peek(core + wf::core_contact, contact)) contact = 0;
            std::array<std::uintptr_t, 3> hub_first{}; // (the hub's first state objects: hub2 is the third)
            if (memory::peek(core + wf::core_hub, hub) && hub && !(hub & 7) && memory::peek(hub, hub_first)) hub2 = hub_first[2];
            if (!memory::peek(core + wf::core_air, air)) air = 0;
            if (!memory::peek(core + wf::core_known_air, known_air)) known_air = 0;
            if (!memory::peek(bodies.rig_wrapper + wf::rig_frames, frames_object)) frames_object = 0;
            for (const auto& f : wf::fields) {
                if (f.board && bodies.offboard) continue;
                std::uintptr_t object = 0;
                switch (f.object) {
                case wf::Object::core: object = core; break;
                case wf::Object::rig: object = bodies.rig_wrapper; break;
                case wf::Object::contact: object = contact; break;
                case wf::Object::air: object = air; break;
                case wf::Object::known_air: object = known_air; break;
                case wf::Object::frames: object = frames_object; break;
                case wf::Object::context: object = bodies.context; break;
                case wf::Object::hub2: object = hub2; break;
                case wf::Object::plant: object = plant.block; break;
                case wf::Object::plant_up: object = plant.up; break;
                }
                if (object & 7) object = 0;
                for (std::size_t i = 0; i < f.count; ++i) {
                    Named n{object + f.offset + i * f.stride, f.kind, {}};
                    bool ok = object && named_count < named.size() && memory::peek(n.at, n.value) && source_writable(n.at, sizeof(Vec));
                    const Vec read{n.value[0], n.value[1], n.value[2]};
                    ok = ok && std::isfinite(read[0]) && std::isfinite(read[1]) && std::isfinite(read[2]);
                    if (ok && f.kind == wf::Kind::place) ok = kept_place::near_to(read, bodies.root, wf::place_most) || kept_place::near_to(read, body_place, wf::place_most);
                    if (ok && f.kind == wf::Kind::direction) ok = read[0] * read[0] + read[1] * read[1] + read[2] * read[2] < wf::direction_most * wf::direction_most;
                    if (ok && f.kind == wf::Kind::turn_step) {
                        const float length = read[0] * read[0] + read[1] * read[1] + read[2] * read[2] + n.value[3] * n.value[3];
                        ok = std::isfinite(length) && length > 0.8f && length < 1.25f;
                    }
                    if (ok) named[named_count++] = n;
                }
            }
        }
        // Off the board, the board carried with the skater kept out of the way out's surface and above the ground in front of
        // it (set_plugin_warp's clear), whole: 6 cm clear of each, by at most 1.5 m. Worked out before anything is written:
        // the board object's kept places and its forces' points are lifted with its bodies.
        Vec board_lift{0.0f, 0.0f, 0.0f};
        if (bodies.offboard && board_count && w.clear) {
            const auto& c = w.clear_of;
            float out = 0.0f, up = 0.0f;
            for (std::size_t i = 0; i < board_count; ++i) {
                const auto q = warped(w.turn, w.from, w.to, list[i].position);
                out = std::max(out, 0.06f - ((q[0] - c.point[0]) * c.normal[0] + (q[1] - c.point[1]) * c.normal[1] + (q[2] - c.point[2]) * c.normal[2]));
                if (c.ground) up = std::max(up, c.ground_y + 0.06f - q[1]);
            }
            out = std::min(out, 1.5f), up = std::min(up, 1.5f);
            if (std::isfinite(out) && std::isfinite(up))
                board_lift = {c.normal[0] * out, c.normal[1] * out + up, c.normal[2] * out};
        }
        // (Off the board, a place of the board's goes where its bodies go: warped, then lifted. Not drawn to the skater's
        // body, as `carried` draws a place left behind: the board may be well below the hips in a hippy jump.)
        const auto board_carried = [&](const Vec& place) {
            const auto q = warped(w.turn, w.from, w.to, place);
            return Vec{q[0] + board_lift[0], q[1] + board_lift[1], q[2] + board_lift[2]};
        };
        reader.verify();
        writing = true; // (from here the skater is being moved: a failure is a warp made in part, not one refused)
        board_taken = board_with;
        if (!bodies.offboard) {
            std::uintptr_t state_object{};
            if (!memory::peek(core + wf::core_state, state_object)) state_object = 0;
            move_cached_places(w, state_object);
            (void)carry_flight_record(core, warped(w.turn, w.from, w.to, bodies.root), w.turn, w.from, w.to, &w);
        } else if (board_with) {
            move_cached_places(w, 0, board_lift); // (the board object's: none of them a copy of the pose input's)
        }
        // Written: a place moved and turned with the skater; a direction turned; a turn over one step turned as R q R^-1,
        // which turns its vector part as a direction and keeps its w.
        for (std::size_t i = 0; i < named_count; ++i) {
            const auto& n = named[i];
            const Vec v{n.value[0], n.value[1], n.value[2]};
            const Vec out = n.kind == wf::Kind::place ? warped(w.turn, w.from, w.to, v) : turned(w.turn, v);
            (void)copy_to(n.at, out.data(), sizeof(out));
        }
        // The ground a footplant was going for stays behind. Its foot not down yet, it pushes off along that ground's normal at
        // the end all the same, and turned with the skater that is back into the surface it came out of: upward instead. Not
        // begun yet, it does not begin on that ground.
        if (const auto at = plant.block + wf::plant_normal; plant.up && plant.falls() && source_writable(at, sizeof(Vec))) {
            const Vec upward{0, 1, 0};
            (void)copy_to(at, upward.data(), sizeof(upward));
        }
        if (!bodies.offboard && !plant.block) plant_search::forget(core);
        // The kept speeds turned (those of the fields above left to them).
        if (!bodies.offboard || board_with)
            for (std::size_t i = 0; i < w.kept_speed_count; ++i) {
                const auto at = w.kept_speeds[i];
                bool named_here = false;
                for (std::size_t k = 0; k < named_count && !named_here; ++k) named_here = named[k].at == at;
                Vec v{};
                if (named_here || !memory::peek(at, v) || !speed_like(v, list[0].velocity) || !source_writable(at, sizeof(v))) continue;
                const Vec out = turned(w.turn, v);
                (void)copy_to(at, out.data(), sizeof(out));
            }
        (void)reset_as_the_game_does(core, bodies.rig_wrapper, !bodies.offboard);
        (void)carry_smoother(core, w.turn, bodies.root, body_place, carried);
        if (board_with && bodies.offboard) (void)turn_board_forces(core, bodies.parts.data(), 9, w.turn, bodies.root, board_carried);
        else if (board_with) (void)turn_board_forces(core, bodies.parts.data(), 9, w.turn, bodies.root, carried);
        std::uintptr_t root_whole{};
        (void)carry_animation_root(state.trial.base, core, w.turn, bodies.root, carried, root_whole);
        (void)carry_pose(state.trial.base, core, w.turn, bodies.root, carried, root_whole);
        if (!bodies.offboard) (void)turn_kept_frames(w, frames);
        for (std::size_t i = 0; i < fill_directions.size(); ++i)
            if ((fill_ok >> i) & 1u) {
                const auto v = turned(w.turn, fill_directions[i]);
                (void)copy_to(fill_at[i], v.data(), sizeof(v));
            }
        for (std::size_t i = 0; i < 3; ++i)
            if (near_ok[i] && bodies.offboard) {
                const auto moved = carried(near_places[i]);
                if (copy_to(bodies.context + place_at[i], moved.data(), sizeof(moved)) && i == 0) root_moved = true;
            }
        // Off the board, the pose input the context's places at +7c0 and +830 are copied from every step ([core+3c8] +200
        // and +250; 47D7AC0). In a ragdoll's state (a bail, a dive) those places are where the game's target comes from,
        // and left where they were the skater was pulled back to the way in a step later (49 m, again and
        // again): moved with it there. On its feet they are left alone: moved in every
        // off-board state, a walk or a jump through was thrown 120 to 630 m, most likely the game taking
        // that place's jump for a speed.
        if (bodies.offboard) {
            bool ragdoll = false;
            for (const auto& kin : addr::offboard_flight::offboard_ragdoll_states) ragdoll = ragdoll || on_foot_state == kin[0];
            std::uintptr_t pose{};
            if (memory::peek(core + addr::offboard_flight::core_pose_input_offset, pose) && pose) {
                for (std::size_t i = 0; i < 2; ++i) {
                    const auto at = pose + addr::offboard_flight::pose_input_places[i];
                    Vec v{};
                    if (!memory::peek(at, v) || !std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
                    if (!ragdoll || !(kept_place::near_to(v, bodies.root, 3.0f) || kept_place::near_to(v, body_place, 3.0f)) || !source_writable(at, sizeof(v))) continue;
                    const auto moved = carried(v);
                    (void)copy_to(at, moved.data(), sizeof(moved));
                }
            }
            // The ragdoll's state itself (offboard_flight.h): the target it kept from the step before (in the two that keep
            // one; left there, the next step took the warp itself for a velocity, or pulled the skater back), moved as its
            // sources are; and its velocity, turned as every body's.
            std::uintptr_t parent{};
            if (ragdoll && memory::peek(core + addr::offboard_flight::core_offboard_offset, parent) && parent) {
                const auto ragdoll_state = parent + on_foot_state;
                bool keeps = false;
                for (std::size_t r = 0; r < addr::offboard_flight::offboard_ragdoll_states.size(); ++r)
                    keeps = keeps || (on_foot_state == addr::offboard_flight::offboard_ragdoll_states[r][0] && addr::offboard_flight::ragdoll_keeps_target[r]);
                const auto kept_at = ragdoll_state + addr::offboard_flight::ragdoll_target_before_offset;
                Vec before{};
                if (keeps && memory::peek(kept_at, before) && std::isfinite(before[0]) && std::isfinite(before[1]) && std::isfinite(before[2]) &&
                    (kept_place::near_to(before, bodies.root, 3.0f) || kept_place::near_to(before, body_place, 3.0f)) && source_writable(kept_at, sizeof(before))) {
                    const auto moved = carried(before);
                    (void)copy_to(kept_at, moved.data(), sizeof(moved));
                }
                const auto at = ragdoll_state + addr::offboard_flight::ragdoll_velocity_offset;
                Vec v{};
                if (memory::peek(at, v) && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && source_writable(at, sizeof(v))) {
                    const auto turned_v = turned(w.turn, v);
                    (void)copy_to(at, turned_v.data(), sizeof(turned_v));
                }
            }
            // On its feet (FollowGround, FollowGroundSlide, Falling: offboard_flight.h), the state keeps the skater's world
            // velocity at +10 too: turned as every body's. Left as it was, the skater walked back the way it went in, into
            // the wall it came out of where the doorways turn it round.
            std::uintptr_t feet_parent{};
            if (!ragdoll && memory::peek(core + addr::offboard_flight::core_offboard_offset, feet_parent) && feet_parent)
                for (const auto& kin : addr::offboard_flight::offboard_flight_states) {
                    if (on_foot_state != kin.offset) continue;
                    const auto at = feet_parent + kin.offset + addr::offboard_flight::state_velocity_offset;
                    Vec v{};
                    if (memory::peek(at, v) && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && source_writable(at, sizeof(v))) {
                        const auto turned_v = turned(w.turn, v);
                        (void)copy_to(at, turned_v.data(), sizeof(turned_v));
                    }
                }
            w.ragdoll_seen = ragdoll;
        }
        for (std::size_t i = 0; i < 2; ++i)
            if (facing_ok[i]) {
                const auto moved = turned(w.turn, facings[i]);
                (void)copy_to(bodies.context + facing_at[i], moved.data(), sizeof(moved));
            }
        // (As they were before anything was written: +290 is a row of a transform the place scan may have turned already.)
        for (std::size_t i = 0; i < 2; ++i)
            if (pose_facing_ok[i]) {
                const auto moved = turned(w.turn, pose_facings[i]);
                (void)copy_to(pose_input + pose_facing_at[i], moved.data(), sizeof(moved));
            }
        if (kept_place_ok && bodies.offboard) {
            const auto moved = carried(kept_place);
            (void)copy_to(bodies.rig_wrapper + wf::rig_target_place, moved.data(), sizeof(moved));
        }
        if (kept_turn_as) {
            auto q = quat_of({turned(w.turn, {previous[0], previous[1], previous[2]}), turned(w.turn, {previous[4], previous[5], previous[6]}),
                turned(w.turn, {previous[8], previous[9], previous[10]})});
            if (kept_turn_as == 2) { q[0] = -q[0]; q[1] = -q[1]; q[2] = -q[2]; }
            (void)copy_to(bodies.rig_wrapper + wf::rig_target_turn, q.data(), sizeof(q));
        }
        w.settle_left.store(0, std::memory_order_release); // (no settle of an earlier warp over this one being written)
        w.settle_context = bodies.context;
        w.settle_offboard = bodies.offboard;
        w.settle_rig = bodies.rig_wrapper;
        w.settle_entity = p.entity;
        w.anchor_first = anchor_first;
        w.anchor_count = anchor_count;
        w.deferred = 0;
        const auto placed = [&](std::size_t i) {
            auto q = warped(w.turn, w.from, w.to, list[i].position);
            if (i < board_count) q = {q[0] + board_lift[0], q[1] + board_lift[1], q[2] + board_lift[2]};
            return q;
        };
        w.settle_board = bodies.offboard ? board_count : 0;
        w.settle_lift = board_lift;
        // (A body whose write fails is passed over and the rest go on: everything else of the skater is already where it goes,
        // and the settle below moves a body still at its old place again. Given up there, the skater was left half moved.)
        for (std::size_t i = 0; i < count; ++i) {
            auto& b = list[i];
            // The spin, turned too when there is one (a flip's: 19 rad/s about the board's length was seen mid-heelflip;
            // left as it was, the turned board spun the wrong way and threw the rider). Under its own bit, 0x20.
            const float spin = std::sqrt(b.spin[0] * b.spin[0] + b.spin[1] * b.spin[1] + b.spin[2] * b.spin[2]);
            const bool spin_turned = b.spin_valid && spin > 0.5f && spin < 60.0f;
            try {
                for (std::size_t r = 0; r < 3; ++r) body_write(b.at + wf::body_rows + r * 0x10, turned(w.turn, b.rows[r]));
                body_write(b.at + wf::body_place, placed(i));
                body_write(b.at + wf::body_velocity, turned(w.turn, b.velocity));
                if (spin_turned) body_write(b.at + wf::body_spin, turned(w.turn, b.spin));
                body_write(b.at + wf::body_flags, b.flags | wf::body_flag_pose | wf::body_flag_velocity | (spin_turned ? wf::body_flag_spin : 0u));
            } catch (...) {}
            w.settle_at[i] = b.at;
            std::uintptr_t owner{};
            (void)memory::peek(b.at + wf::body_owner, owner);
            w.settle_owner[i] = owner;
            w.settle_speed[i] = turned(w.turn, b.velocity);
            w.settle_old[i] = b.position;
            w.settle_new[i] = placed(i);
        }
        // The skeleton's bodies with a handle, put where they were written in the physics world itself, as the game's own
        // reset does with the board's: on the board a place written to their records was not taken, and
        // physics drew each from the way in to the way out at up to about 1000 m/s, which bent the rider through a trick
        // and, over a long or turned gap, knocked them off the board and threw them. (Off the board too: the same values.)
        std::size_t rig_listed = 0, rig_in_world = 0;
        const char* rig_not_in_world = "a handle refused";
        {
            std::uintptr_t table{};
            std::uint8_t made{};
            const auto* setters = world_setters(state.trial.base);
            if (!setters) rig_not_in_world = "the world's setters were not as read";
            else if (!memory::peek(core + wf::core_animation, table) || table != state.trial.base + wf::animation_table)
                rig_not_in_world = "the core's animation part was not as read";
            else if (!memory::peek(core + wf::core_rig_handles_made, made) || !made) rig_not_in_world = "the handles were not made yet";
            const bool handles = setters && table == state.trial.base + wf::animation_table && made;
            if (rig_parts) {
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& b = list[i];
                    if (b.at < rig_parts || (b.at - rig_parts) % wf::body_size) continue;
                    const std::size_t index = (b.at - rig_parts) / wf::body_size;
                    if (index >= wf::rig_handles) continue;
                    ++rig_listed;
                    if (!handles) continue;
                    const std::array<Vec, 3> rows{turned(w.turn, b.rows[0]), turned(w.turn, b.rows[1]), turned(w.turn, b.rows[2])};
                    const auto q = quat_of(rows); // (the physics world's quaternion is this one's conjugate)
                    if (!std::isfinite(q[0]) || !std::isfinite(q[1]) || !std::isfinite(q[2]) || !std::isfinite(q[3])) continue;
                    const auto place = warped(w.turn, w.from, w.to, b.position);
                    const auto velocity = turned(w.turn, b.velocity);
                    const auto spin = turned(w.turn, b.spin);
                    const float spin_size = std::sqrt(b.spin[0] * b.spin[0] + b.spin[1] * b.spin[1] + b.spin[2] * b.spin[2]);
                    alignas(16) const float transform[8]{-q[0], -q[1], -q[2], q[3], place[0], place[1], place[2], 1.0f};
                    alignas(16) const float speed[4]{velocity[0], velocity[1], velocity[2], 0.0f};
                    alignas(16) const float turning[4]{spin[0], spin[1], spin[2], 0.0f};
                    const bool spin_turned = b.spin_valid && spin_size > 0.5f && spin_size < 60.0f;
                    if (set_in_world(*setters, core + wf::core_rig_handles + index * wf::rig_handle_size, transform, speed,
                                     spin_turned ? turning : nullptr))
                        ++rig_in_world;
                }
            }
        }
        w.settle_count = count;
        w.settle_core.store(core, std::memory_order_release);
        w.settle_given = 0;
        w.warped_at = GetTickCount64();
        if (auto& v = plugin_velocity(); v.pending.load(std::memory_order_acquire)) {
            std::lock_guard velocity_lock(v.mutex);
            w.settle_given = std::sqrt(v.velocity[0] * v.velocity[0] + v.velocity[1] * v.velocity[1] + v.velocity[2] * v.velocity[2]);
        }
        // The on-foot capsule (skater_proxy.h): the place the game takes the skater to be at from one step to the
        // next. Left behind, it pulled the skater back across the gap over the next steps (2026-12-15: 4.9 m, the
        // skeleton yanked at 39 m/s, through walls). Snapped to its new place as the game's own teleport does.
        {
            namespace px = addr::skater_proxy;
            const auto base = state.trial.base;
            std::array<unsigned char, 32> snap_bytes{}, place_bytes{};
            if (memory::peek(base + px::snap_capsule.rva, snap_bytes) && snap_bytes == px::snap_capsule.bytes &&
                memory::peek(base + px::capsule_place.rva, place_bytes) && place_bytes == px::capsule_place.bytes) {
                const std::uintptr_t proxy = core + px::core_proxy;
                alignas(16) float at[4]{};
                const bool read = capsule_call(base + px::capsule_place.rva, proxy, at, 0, false);
                const Vec was{at[0], at[1], at[2]};
                if (read && std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2])) {
                    // (Off the board it goes with the skater wherever it was: in a bail it trails the body, 4 to 10 m behind
                    // at 20 m/s, and left above a floor's way in it fell through the opening there, and the game took the
                    // skater back to it under the level, 2026-12-15. Farther than 1.2 m from the body it is put with the body,
                    // as the skater's other places are.)
                    if (bodies.offboard || apart(was, bodies.root) < 3.0f || apart(was, body_place) < 3.0f) {
                        const auto moved = carried(was);
                        alignas(16) float to[4]{moved[0], moved[1], moved[2], 1.0f};
                        const bool snapped = capsule_call(base + px::snap_capsule.rva, proxy, to, 1, true);
                        // (What the game works the capsule's velocity out from next step: its place before.)
                        Vec before{}, speed{};
                        if (memory::peek(core + px::core_place_before, before) && apart(before, was) < 3.0f)
                            (void)copy_to(core + px::core_place_before, moved.data(), sizeof(moved));
                        if (memory::peek(core + px::core_velocity, speed) && std::isfinite(speed[0]) && std::abs(speed[0]) + std::abs(speed[1]) + std::abs(speed[2]) < 200.0f) {
                            const auto turned_speed = turned(w.turn, speed);
                            (void)copy_to(core + px::core_velocity, turned_speed.data(), sizeof(turned_speed));
                        }
                        // (The context's root, the capsule's place copied each step, goes with it when it was too far
                        // from the skater to be moved above.)
                        if (bodies.offboard && snapped && !root_moved && near_read[0] && apart(near_places[0], was) < 0.75f &&
                            source_writable(bodies.context + place_at[0], sizeof(Vec))) {
                            const auto root_to = carried(near_places[0]);
                            (void)copy_to(bodies.context + place_at[0], root_to.data(), sizeof(root_to));
                        }
                    }
                }
            }
        }
        // (On the board.) Where the game's target belongs after the warp, against the board's first body
        // (read before `previous` is turned below, which is done off the board only).
        w.motion_board = !bodies.offboard;
        w.motion_rows_ok = false;
        // (The kept target's rows turned: on the board, and off it for a warp in place that only turns the skater, where
        // its place cannot tell whether the game has followed.)
        const Vec kept{previous[12], previous[13], previous[14]};
        if (previous_valid && apart(kept, bodies.root) < 2.0f) {
            for (std::size_t r = 0; r < 3; ++r) {
                const auto row = turned(w.turn, {previous[r * 4], previous[r * 4 + 1], previous[r * 4 + 2]});
                for (std::size_t a = 0; a < 3; ++a) w.motion_rows[r * 3 + a] = row[a];
            }
            w.motion_rows_ok = true;
        }
        if (w.motion_board) {
            Vec place = warped(w.turn, w.from, w.to, bodies.root);
            if (w.motion_rows_ok) place = warped(w.turn, w.from, w.to, kept);
            for (std::size_t a = 0; a < 3; ++a) w.motion_offset[a] = place[a] - w.settle_new[0][a];
        }
        w.settle_until.store(ticks + settle_most_ms, std::memory_order_relaxed);
        w.flight_watch_until.store(bodies.offboard ? 0 : GetTickCount64() + wf::flight_watch_ms, std::memory_order_relaxed);
        say_settle(w); // (what the last warp's settle did, cut short by this one)
        w.settle_left.store(settle_steps, std::memory_order_release);
        if (previous_valid && bodies.offboard) {
            for (std::size_t r = 0; r < 3; ++r) {
                const auto row = turned(w.turn, {previous[r * 4], previous[r * 4 + 1], previous[r * 4 + 2]});
                for (std::size_t a = 0; a < 3; ++a) previous[r * 4 + a] = row[a];
            }
            const auto at = carried({previous[12], previous[13], previous[14]});
            for (std::size_t a = 0; a < 3; ++a) previous[12 + a] = at[a];
            (void)copy_to(bodies.rig_wrapper + wf::rig_previous, previous.data(), sizeof(previous));
        }
        w.motion_turn = w.turn;
        w.motion_from = w.from;
        w.motion_to = w.to;
        w.old_root = bodies.root;
        w.old_body = body_place;
        w.new_root = carried(bodies.root);
        // (On the board, a flight is launched again from here, at the velocity a plugin set with the warp or else the
        // board's turned: in the air the game flies the skater on the path it worked out at the launch, and dragged it
        // back toward that path.)
        if (!bodies.offboard && count > 0) {
            Vec velocity = w.settle_speed[0];
            if (auto& v = plugin_velocity(); v.pending.load(std::memory_order_acquire)) {
                std::lock_guard velocity_lock(v.mutex);
                for (std::size_t a = 0; a < 3; ++a) velocity[a] = v.add ? velocity[a] + v.velocity[a] : v.velocity[a];
            }
            // In Known Air (201) the game puts the skater on the path it worked out to its landing, a landing the warp left
            // behind, and launched again from here it flew a path of its own toward it: the board at 85, 208 and 601 m/s in
            // the step after, the skater thrown under the level (2026-12-15; none of the warps in the physics air
            // state, 200, did). So the flight is handed to 200 at the next pick of the state, going on from the bodies'
            // turned speeds, and launched again from there at the end of the next step. A warp that leaves the skater in
            // the air (airborne) hands the ground state (100) to 200 too: it held the board to the ground it was on.
            std::uint32_t physics{};
            const bool read_state = bodies.context && memory::peek(bodies.context + addr::skater_state::physics_state_offset, physics);
            const bool known_air = read_state && physics == addr::launches::known_air_state;
            const bool from_ground = read_state && w.airborne && physics == addr::no_bail::ground_physics_state;
            const bool leaves = (known_air || from_ground) && no_bail_warp_air(core, from_ground);
            if (!leaves) (void)no_bail_warp_air(0);
            // (At once in the physics step's own call; from the motion call, or leaving Known Air, at the end of the next step.)
            trainer::carry_flight(w.turn, bodies.root, w.new_root, velocity, !in_motion && !leaves, leaves);
        } else {
            (void)no_bail_warp_air(0);
        }
        // (On the board too: there the game's target stayed at the old place for two steps as well,
        // and what follows it was pulled back across the gap. On the board for longer: a quickdrop's
        // target stayed away from the skater for six calls and more. In a ragdoll's state for a second and a half: its
        // target was found 6 m back at the way in for six calls and more, and once let go after 400 ms the bodies were
        // pulled back there, the capsule left at the way out.)
        const bool ragdoll_now = bodies.offboard && w.ragdoll_seen;
        // (On the board three seconds: after a warp of 670 m with a trick the game's own target ran away from the board,
        // 237 m and then 160 m more each call, and let go after a second the skater was flung off the map; 2026-12-16.)
        w.motion_until.store(ticks + (ragdoll_now ? 1500 : bodies.offboard ? 400 : 3000), std::memory_order_relaxed);
        w.motion_rig.store(bodies.rig_wrapper, std::memory_order_release);
        // (Last: everything is where it goes.) The game's own "teleported" mark (core+0x170 bit 4, which its respawn
        // and board change raise) is not raised: it is a reset, not a jump. For three steps the animation is given no
        // speed, the camera's heading is put back to its default and the board's velocity was read 0 after it
        // (2026-12-15): walking stopped, tricks broke off and the skater came out facing the wrong way.
        // Leveling out (level_half_life, on the board; see PluginWarp): the skater's up is the direction in the pelvis's frame
        // that was the world's before the warp; it starts when the warp tilted that more than 10 degrees.
        w.level_core = 0;
        w.level_steps = 0;
        w.level_off_steps = 0;
        w.level_applied = {};
        w.level_plant = plant.block;
        w.level_turn = 0;
        if (!bodies.offboard && w.level_half_life > 0 && turned(w.turn, Vec{0, 1, 0})[1] < 0.985f)
            for (std::size_t i = 0; i < count; ++i)
                if (list[i].at == bodies.parts[31]) {
                    const auto& rows = list[i].rows;
                    w.level_local = {rows[0][1], rows[1][1], rows[2][1]};
                    w.level_body = list[i].at;
                    w.level_owner = w.settle_owner[i];
                    w.level_half = w.level_half_life;
                    w.level_until = ticks + 1500;
                    w.level_core = core;
                    break;
                }
        if (!no_bail_warp_grace(core, w.grace_ms)) {
            static std::atomic<unsigned> said{};
            if (said.fetch_add(1, std::memory_order_relaxed) < 3)
                logging::log(logging::Level::info, logging::Channel::skater, "Skater: a warp's bail grace was not given: No Bail does not follow this skater yet.");
        }
        if (rig_listed != rig_in_world) {
            static std::atomic<unsigned> said{};
            if (said.fetch_add(1, std::memory_order_relaxed) < 6)
                logging::log(logging::Level::info, logging::Channel::skater,
                             "Skater: a warp put {} of the skeleton's {} bodies in the physics world itself; the rest only in their records ({}).",
                             rig_in_world, rig_listed, rig_not_in_world);
        } else if (rig_in_world) {
            static std::atomic<unsigned> said{};
            if (said.fetch_add(1, std::memory_order_relaxed) < 3)
                logging::log(logging::Level::info, logging::Channel::skater, "Skater: a warp put the skeleton's {} bodies in the physics world itself.",
                             rig_in_world);
        }
        w.reason.store(0, std::memory_order_relaxed);
        if (board_taken) w.board_taken.fetch_add(1, std::memory_order_relaxed);
        w.done.fetch_add(1, std::memory_order_relaxed);
        w.pending.store(false, std::memory_order_release);
    } catch (...) {
        if (!writing) return refuse(warp_read_failed); // a read failed: nothing was moved
        // (A write failed part of the way: the skater was moved, in part. Done, warp_in_part, so a camera carried with it
        // turns.)
        w.reason.store(warp_in_part, std::memory_order_relaxed);
        if (board_taken) w.board_taken.fetch_add(1, std::memory_order_relaxed);
        w.done.fetch_add(1, std::memory_order_relaxed);
        w.pending.store(false, std::memory_order_release);
    }
}
// (On the board, for flight_watch_ms after a warp, each physics step.) The flight record and launch, found the way in's
// again (a walk the game began before the warp, or one begun since from a launch it kept), carried.
void watch_flight(PluginWarp& w, std::uintptr_t core) noexcept {
    Vec board{};
    if (w.settle_count && memory::peek(w.settle_at[0] + wf::body_place, board) && std::isfinite(board[0]) && std::isfinite(board[1]) && std::isfinite(board[2]))
        (void)carry_flight_record(core, board, w.motion_turn, w.motion_from, w.motion_to); // (the warp carried out, not one waiting)
    (void)reanchor_flight(w, core);
    (void)rematch_known_air(core);
}
// What the settle did after a warp (PluginWarp::settle_did), said once as it ends where it did anything (the warp's lock
// held).
void say_settle(PluginWarp& w) noexcept {
    const auto& d = w.settle_did;
    if (!(d[0] | d[1] | d[2] | d[3])) return;
    static std::atomic<unsigned> said{};
    if (said.fetch_add(1, std::memory_order_relaxed) < 20)
        logging::log(logging::Level::info, logging::Channel::skater,
                     "Skater: after a warp {} bodies were put back out, {} speeds given back, {} riders slowed to the board, {} ragdoll targets moved.",
                     d[0], d[1], d[2], d[3]);
    w.settle_did = {};
}
// The physics steps after a warp, for the skater it moved: every body looked at again. One back near
// its old place whose pose write is no longer waiting is moved again; one nearer its old place than its
// new one but farther from it (the game's target left at the old place for a call, 306 m away: the bodies
// were found between the two, then at 200 to 720 m/s, and the skater fell out of the level) is
// put back at its new place, gone on with the root. Either is given the speed of a body still at the new
// place (else its own after the warp): the speed it was dragged back at is not its own.
void settle_plugin_warp(std::uintptr_t core) noexcept {
    auto& w = plugin_warp();
    if (!w.settle_left.load(std::memory_order_acquire)) {
        // (The settle done: the flight still watched while its time lasts.)
        if (GetTickCount64() >= w.flight_watch_until.load(std::memory_order_relaxed) || core != w.settle_core.load(std::memory_order_acquire)) return;
        std::unique_lock lock(w.mutex, std::try_to_lock);
        if (!lock || w.settle_offboard) return;
        try {
            std::uintptr_t rig{}, owner{};
            if (!memory::peek(core + wf::core_rig, rig) || rig != w.settle_rig || !w.settle_count || !memory::peek(w.settle_at[0] + wf::body_owner, owner) ||
                owner != w.settle_owner[0])
                return w.flight_watch_until.store(0, std::memory_order_relaxed);
            watch_flight(w, core);
        } catch (...) {}
        return;
    }
    // (Its skater gone, made anew under another core: no step of it comes to count the settle down.)
    if (GetTickCount64() > w.settle_until.load(std::memory_order_relaxed)) {
        std::unique_lock lock(w.mutex, std::try_to_lock);
        if (lock && GetTickCount64() > w.settle_until.load(std::memory_order_relaxed)) {
            say_settle(w);
            w.settle_left.store(0, std::memory_order_release);
        }
        return;
    }
    if (core != w.settle_core.load(std::memory_order_acquire)) return;
    std::unique_lock lock(w.mutex, std::try_to_lock);
    if (!lock) return;
    const auto left = w.settle_left.load(std::memory_order_relaxed);
    if (!left) return; // (stopped since it was looked at, unlocked)
    const std::size_t step = settle_steps - left;
    const float step_length = physics_step_length_or_longest(w.settle_context);
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    const auto stop = [&] {
        say_settle(w);
        w.settle_left.store(0, std::memory_order_release);
    };
    try {
        // Still the skater the warp moved, its bodies where they were (the game may make them anew): else no more.
        std::uintptr_t rig{};
        std::uint8_t teleporting{};
        if (!memory::peek(core + wf::core_rig, rig) || rig != w.settle_rig || !memory::peek(w.settle_entity + addr::rigid_bodies::entity_teleport, teleporting) || teleporting) return stop();
        for (std::size_t i = 0; i < w.settle_count; ++i) {
            std::uintptr_t owner{};
            if (!memory::peek(w.settle_at[i] + wf::body_owner, owner) || owner != w.settle_owner[i]) return stop();
        }
        // (Where the root has gone on to since the warp, and the speed of a body still at its new place, for those put back.)
        Vec root_now{}, gone_on{}, kept_speed{};
        if (memory::peek(w.settle_context + wf::context_root, root_now) && std::isfinite(root_now[0]) && std::isfinite(root_now[1]) && std::isfinite(root_now[2]) &&
            apart(root_now, w.new_root) < 3.0f)
            gone_on = {root_now[0] - w.new_root[0], root_now[1] - w.new_root[1], root_now[2] - w.new_root[2]};
        bool kept_speed_ok = false;
        for (std::size_t i = 0; i < w.settle_count && !kept_speed_ok; ++i) {
            Vec position{}, v{};
            if (!memory::peek(w.settle_at[i] + wf::body_place, position) || !memory::peek(w.settle_at[i] + wf::body_velocity, v) ||
                !(apart(position, w.settle_new[i]) <= apart(position, w.settle_old[i])) || !std::isfinite(v[0]) || !std::isfinite(v[1]) ||
                !std::isfinite(v[2]) || !(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] < 2500.0f))
                continue;
            kept_speed = v, kept_speed_ok = true;
        }
        for (std::size_t i = 0; i < w.settle_count; ++i) {
            const auto at = w.settle_at[i];
            Vec position{};
            std::uint32_t flags{};
            if (!memory::peek(at + wf::body_place, position) || !memory::peek(at + wf::body_flags, flags)) continue;
            // (Back where it was: only told so where its old and new places are well apart. A body near the pivot of a
            // warp that turns more than it moves read as back half the time, and was turned and moved twice.)
            const auto& sv = w.settle_speed[i];
            const float gone = std::sqrt(sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2]) * static_cast<float>(step + 1) * step_length;
            if (!(apart(w.settle_new[i], w.settle_old[i]) > settle_apart + gone) || apart(position, w.settle_new[i]) <= apart(position, w.settle_old[i])) continue;
            if (step >= 6) continue; // (moved again in the first 6 steps only; after that only the speeds are watched)
            if (flags & wf::body_flag_pose) continue;
            std::array<Vec, 3> rows{};
            bool ok = true;
            for (std::size_t r = 0; r < 3; ++r) ok = ok && memory::peek(at + wf::body_rows + r * 0x10, rows[r]) && unit_row(rows[r]);
            if (!ok) continue;
            for (std::size_t r = 0; r < 3; ++r) body_write(at + wf::body_rows + r * 0x10, turned(w.motion_turn, rows[r]));
            const Vec put_back{w.settle_new[i][0] + gone_on[0], w.settle_new[i][1] + gone_on[1], w.settle_new[i][2] + gone_on[2]};
            // (put_back holds the board's lift already: settle_new.)
            Vec again = put_back;
            if (apart(position, w.settle_old[i]) < 30.0f) {
                again = warped(w.motion_turn, w.motion_from, w.motion_to, position);
                if (i < w.settle_board) again = {again[0] + w.settle_lift[0], again[1] + w.settle_lift[1], again[2] + w.settle_lift[2]};
            }
            body_write(at + wf::body_place, again);
            std::uint32_t written = flags | wf::body_flag_pose;
            if (!(flags & wf::body_flag_velocity)) { // (a velocity write already waiting is left)
                body_write(at + wf::body_velocity, kept_speed_ok ? kept_speed : w.settle_speed[i]);
                written |= wf::body_flag_velocity;
            }
            body_write(at + wf::body_flags, written);
            ++w.settle_did[0];
        }
        // On the board, while still riding: the rider's bodies, not the board's (the first 9). One the game sends off
        // much faster (12 m/s more) than both the board and its own speed after the warp (it was driven toward something
        // left at the old place; 24 to 28 m/s against the board's 8 to 12 were seen through tricks) is given the board's speed, under bit 8 as every velocity write (the game takes +70 only so). One
        // with a write still waiting (a plugin's, this step) is left alone; off the board nothing here.
        // Off the board, a ragdoll's state asked for or taken up in the first steps after the warp (on foot at the warp,
        // its target's sources were left alone then: walks were thrown with them moved): those of the sources still
        // at the way in, and away from where the skater now is, are moved, before its first step pulls the skater back
        // there (the take-backs 0.2 s after a walk through, 2026-12-15). Asked for (Offboard's +0x50), it is taken up at the
        // next update, which copies the context's place into its kept target: moved before that. Seen only once taken up, its
        // own kept target is moved too.
        if (w.settle_offboard && !w.ragdoll_seen && step < 6) {
            namespace off = addr::offboard_flight;
            std::uintptr_t parent{}, table{}, active{}, asked{};
            Vec skater_at{};
            if (memory::peek(core + off::core_offboard_offset, parent) && parent && memory::peek(parent, table) &&
                table == state.trial.base + off::offboard_flight_vtable && memory::peek(parent + off::state_now_offset, active) &&
                memory::peek(parent + off::state_asked_offset, asked) && memory::peek(w.settle_context + wf::context_root, skater_at) && std::isfinite(skater_at[0]) &&
                std::isfinite(skater_at[1]) && std::isfinite(skater_at[2])) {
                const auto ragdoll_at = [&](std::uintptr_t s) -> std::ptrdiff_t {
                    if (s <= parent || s - parent >= 0x10000) return -1;
                    for (std::size_t r = 0; r < off::offboard_ragdoll_states.size(); ++r)
                        if (s - parent == off::offboard_ragdoll_states[r][0]) return static_cast<std::ptrdiff_t>(r);
                    return -1;
                };
                const auto now_kind = ragdoll_at(active), asked_kind = ragdoll_at(asked);
                const auto kind = now_kind >= 0 ? now_kind : asked_kind;
                if (kind >= 0) {
                    // (Taken and moved as the warp's own carried() does: near the root or the body, and one left behind the
                    // body put with it.)
                    const auto stale = [&](std::uintptr_t at) {
                        Vec v{};
                        if (!memory::peek(at, v) || !std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]) ||
                            !(kept_place::near_to(v, w.old_root, 3.0f) || kept_place::near_to(v, w.old_body, 3.0f)) ||
                            !(std::min(apart(v, w.old_root), apart(v, w.old_body)) < apart(v, w.new_root)) ||
                            !(apart(v, skater_at) > 1.5f) || !source_writable(at, sizeof(v)))
                            return;
                        const auto to = warped(w.motion_turn, w.motion_from, w.motion_to, apart(v, w.old_body) > left_behind_most ? w.old_body : v);
                        if (!(apart(to, skater_at) < apart(v, skater_at))) return;
                        if (copy_to(at, to.data(), sizeof(to))) ++w.settle_did[3];
                    };
                    std::uintptr_t pose{};
                    if (memory::peek(core + off::core_pose_input_offset, pose) && pose)
                        for (const auto at : off::pose_input_places) stale(pose + at);
                    for (const auto at : off::context_target_places) stale(w.settle_context + at);
                    if (now_kind >= 0 && off::ragdoll_keeps_target[static_cast<std::size_t>(now_kind)]) stale(active + off::ragdoll_target_before_offset);
                    w.ragdoll_seen = true;
                }
            }
        }
        std::uint32_t physics_state{0xffffffffu};
        const bool physics_read = memory::peek(w.settle_context + addr::skater_state::physics_state_offset, physics_state);
        // (Warped on the board: the rider's bodies are watched in a quickdrop's on-foot state too, where the flings were
        // seen; not in a bail.)
        const bool may_slow = !w.settle_offboard && physics_read && physics_state != addr::no_bail::wipeout_physics_state;
        // (The first 6 steps.) A body more than twice as fast as it left the warp, and 15 m/s more (with what a plugin gave
        // it with the warp), is given the speed it left with: the warp keeps every body's speed, turned, and nothing the
        // skater does in a tenth of a second adds that. On the board the board's own (the first 9; the rider's are slowed
        // to the board's speed below): the board was seen at 85 to 601 m/s in the step after a warp in Known Air, and given
        // the rider's too, 37 to 56 speeds were given back after warps that went well. Off it every body: a walk through
        // to a doorway across the map was seen at 200 to 720 m/s (2026-12-15).
        Vec board_kept{};
        bool board_ran = false;
        // On the board the board's own are watched the whole settle, a fall's gain allowed (warp_speed::fall_most): the game
        // set the board's speed itself at 107 m/s in the third step after a warp of 170 m in the air, a write of its own
        // waiting that this passed over, and the board was driven back across the gap (2026-12-16). A write waiting is
        // looked at after the warp's own step (the warp's are taken in it).
        const float fall_allowed = warp_speed::fall_most(static_cast<float>(step) * step_length, air_pull());
        if (step < 6 || (!w.settle_offboard && may_slow)) {
            for (std::size_t i = 0; i < (w.settle_offboard ? w.settle_count : std::min<std::size_t>(w.settle_count, 9)); ++i) {
                if (i >= w.anchor_first && i < w.anchor_first + w.anchor_count) continue;
                Vec v{};
                std::uint32_t flags{};
                if (!memory::peek(w.settle_at[i] + wf::body_velocity, v) || !memory::peek(w.settle_at[i] + wf::body_flags, flags) || (step == 0 && (flags & wf::body_flag_velocity))) continue;
                const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (!std::isfinite(speed)) return stop(); // (not a body as it was: nothing more written)
                const auto& after = w.settle_speed[i];
                // (Off the board a plugin's velocity given with the warp replaces the body's, so the larger of the two is its
                // own, not both added.)
                const float kept = std::sqrt(after[0] * after[0] + after[1] * after[1] + after[2] * after[2]);
                const float own = (w.settle_offboard ? std::max(kept, w.settle_given) : kept + w.settle_given) + fall_allowed;
                if (!warp_speed::runaway(speed, own)) continue;
                body_write(w.settle_at[i] + wf::body_velocity, after);
                body_write(w.settle_at[i] + wf::body_flags, flags | wf::body_flag_velocity);
                ++w.settle_did[1];
                if (i == 0 && !w.settle_offboard) board_kept = after, board_ran = true;
            }
        }
        if (may_slow && w.settle_count > 9) {
            Vec board{};
            // (The board itself given back its speed above: the riders are measured against that one.)
            if (board_ran) board = board_kept;
            if ((board_ran || memory::peek(w.settle_at[0] + wf::body_velocity, board)) && std::isfinite(board[0]) && std::isfinite(board[1]) && std::isfinite(board[2])) {
                const float board_speed = std::sqrt(board[0] * board[0] + board[1] * board[1] + board[2] * board[2]);
                for (std::size_t i = 9; i < w.settle_count; ++i) {
                    if (i >= w.anchor_first && i < w.anchor_first + w.anchor_count) continue;
                    Vec v{};
                    std::uint32_t flags{};
                    if (!memory::peek(w.settle_at[i] + wf::body_velocity, v) || !memory::peek(w.settle_at[i] + wf::body_flags, flags)) continue;
                    if (flags & wf::body_flag_velocity) continue;
                    const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    if (!std::isfinite(speed)) return stop(); // (not a body as it was: nothing more written)
                    const auto& after = w.settle_speed[i];
                    const float own = std::sqrt(after[0] * after[0] + after[1] * after[1] + after[2] * after[2]);
                    if (speed <= std::max(board_speed, own) + 12.0f) continue;
                    body_write(w.settle_at[i] + wf::body_velocity, board);
                    body_write(w.settle_at[i] + wf::body_flags, flags | wf::body_flag_velocity);
                    ++w.settle_did[2];
                }
            }
        }
        // (On the board.) Its flight record made again by the game from the way in's (a walk through the world begun
        // before the warp): carried again.
        if (!w.settle_offboard) watch_flight(w, core);
        if (left == 1) say_settle(w);
        w.settle_left.store(left - 1, std::memory_order_release);
    } catch (...) { stop(); }
}
// Leveling out after a warp, one physics step (see PluginWarp: what is left of the lean times 1 - 2^(-dt / half life)
// each step, at least 10 degrees a second). Physics thread.
constexpr float level_min_rate = 0.17453292f; // 10 degrees a second
constexpr float level_spin_most = 12.0f;      // rad/s
// The leveling spin added made `spin_now` on every body (each body's velocity the turning's at its place about their
// middle). A body with a pose waiting is left a step; a velocity or spin still waiting (its own write, or one added to
// it) is changed as it waits. True when no body has any of it left (the warp's lock held).
bool level_add_spin(PluginWarp& w, const Vec& spin_now) {
    const auto skipped = [&](std::size_t i) { return i >= w.anchor_first && i < w.anchor_first + w.anchor_count; };
    // (Still the bodies the warp moved, every one: else nothing is written, the game may have made them anew, and none of
    // the spin is left on them to take off.)
    std::uintptr_t owner{};
    bool same = memory::peek(w.level_body + wf::body_owner, owner) && owner == w.level_owner;
    for (std::size_t i = 0; same && i < w.settle_count; ++i) same = memory::peek(w.settle_at[i] + wf::body_owner, owner) && owner == w.settle_owner[i];
    if (!same) {
        w.level_applied = {};
        return true;
    }
    {
        Vec middle{};
        std::size_t n = 0;
        std::array<Vec, 43> places{};
        std::array<bool, 43> placed{};
        for (std::size_t i = 0; i < w.settle_count; ++i) {
            if (skipped(i) || !memory::peek(w.settle_at[i] + wf::body_place, places[i]) || !std::isfinite(places[i][0]) || !std::isfinite(places[i][1]) ||
                !std::isfinite(places[i][2]))
                continue;
            placed[i] = true;
            for (std::size_t a = 0; a < 3; ++a) middle[a] += places[i][a];
            ++n;
        }
        if (!n) return false;
        for (auto& m : middle) m /= static_cast<float>(n);
        for (std::size_t i = 0; i < w.settle_count; ++i) {
            if (skipped(i) || !placed[i]) continue; // (its place unread: its turning's velocity unknown, and it is not in the middle)
            Vec v{}, spin{};
            std::uint32_t flags{};
            if (!memory::peek(w.settle_at[i] + wf::body_velocity, v) || !memory::peek(w.settle_at[i] + wf::body_spin, spin) || !memory::peek(w.settle_at[i] + wf::body_flags, flags)) continue;
            // (A pose still waiting is left to be taken first.)
            if ((flags & wf::body_flag_pose) || !(std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && std::isfinite(spin[0]) &&
                                                  std::isfinite(spin[1]) && std::isfinite(spin[2])))
                continue;
            const Vec delta{spin_now[0] - w.level_applied[i][0], spin_now[1] - w.level_applied[i][1], spin_now[2] - w.level_applied[i][2]};
            if (!(std::abs(delta[0]) + std::abs(delta[1]) + std::abs(delta[2]) > 1e-5f)) continue;
            const Vec r{places[i][0] - middle[0], places[i][1] - middle[1], places[i][2] - middle[2]};
            v[0] += delta[1] * r[2] - delta[2] * r[1], v[1] += delta[2] * r[0] - delta[0] * r[2], v[2] += delta[0] * r[1] - delta[1] * r[0];
            for (std::size_t a = 0; a < 3; ++a) spin[a] += delta[a];
            body_write(w.settle_at[i] + wf::body_velocity, v);
            body_write(w.settle_at[i] + wf::body_spin, spin);
            body_write(w.settle_at[i] + wf::body_flags, flags | wf::body_flag_velocity | wf::body_flag_spin);
            w.level_applied[i] = spin_now;
        }
    }
    for (std::size_t i = 0; i < w.settle_count; ++i)
        if (!skipped(i) && (w.level_applied[i][0] != 0 || w.level_applied[i][1] != 0 || w.level_applied[i][2] != 0)) return false;
    return true;
}
// A plugin's velocity set whole (not added) on bodies of the skater being leveled: the leveling's share of their
// velocity went with it, and of their spin too when one was set with it; what is left of it (their spin) is taken
// off, so the leveling's next step gives them the whole of its spin again. (Physics thread, the step's own.)
void level_velocity_set(std::uintptr_t core, const std::uintptr_t* bodies, std::size_t count, bool spin_set) noexcept {
    auto& w = plugin_warp();
    if (!core || w.level_core.load(std::memory_order_relaxed) != core) return;
    std::unique_lock lock(w.mutex, std::try_to_lock);
    if (!lock || core != w.level_core) return;
    for (std::size_t i = 0; i < w.settle_count; ++i) {
        if (i >= w.anchor_first && i < w.anchor_first + w.anchor_count) continue;
        if (std::find(bodies, bodies + count, w.settle_at[i]) == bodies + count) continue;
        if (!spin_set) {
            Vec spin{};
            std::uint32_t flags{};
            if (memory::peek(w.settle_at[i] + wf::body_spin, spin) && memory::peek(w.settle_at[i] + wf::body_flags, flags) && std::isfinite(spin[0]) &&
                std::isfinite(spin[1]) && std::isfinite(spin[2])) {
                for (std::size_t a = 0; a < 3; ++a) spin[a] -= w.level_applied[i][a];
                try {
                    body_write(w.settle_at[i] + wf::body_spin, spin);
                    body_write(w.settle_at[i] + wf::body_flags, flags | wf::body_flag_spin);
                } catch (...) {
                    continue; // (left as it was: still ours, taken off with the rest)
                }
            }
        }
        w.level_applied[i] = {};
    }
}
void level_plugin_warp(std::uintptr_t core) noexcept {
    auto& w = plugin_warp();
    if (!w.level_core || core != w.level_core) return;
    std::unique_lock lock(w.mutex, std::try_to_lock);
    if (!lock || core != w.level_core) return;
    const auto add_spin = [&](const Vec& spin_now) { (void)level_add_spin(w, spin_now); };
    // Ended: the spin added taken off, over the next steps for a body that had a write waiting (10 at most).
    const auto finish = [&](bool take_off) {
        if (take_off && !level_add_spin(w, {}) && ++w.level_off_steps < 10) {
            w.level_until = 0; // (taking it off from now on)
            return;
        }
        w.level_core = 0;
    };
    try {
        // Still the skater's bodies as they were at the warp: else nothing more is written.
        std::uintptr_t owner{};
        if (!memory::peek(w.level_body + wf::body_owner, owner) || owner != w.level_owner) return finish(false);
        for (std::size_t i = 0; i < w.settle_count; ++i)
            if (!memory::peek(w.settle_at[i] + wf::body_owner, owner) || owner != w.settle_owner[i]) return finish(false);
        if (GetTickCount64() >= w.level_until) return finish(true);
        std::uint32_t physics{};
        if (!memory::peek(w.settle_context + addr::skater_state::physics_state_offset, physics)) return finish(false);
        std::array<Vec, 3> rows{};
        std::uint32_t flags{};
        const bool posed = memory::peek(w.level_body + wf::body_flags, flags) && !(flags & wf::body_flag_pose); // (else the warp's own is not taken yet)
        bool upright_known = posed;
        for (std::size_t r = 0; r < 3 && upright_known; ++r) upright_known = memory::peek(w.level_body + wf::body_rows + r * 0x10, rows[r]) && unit_row(rows[r]);
        Vec up{};
        for (std::size_t r = 0; r < 3; ++r)
            for (std::size_t a = 0; a < 3; ++a) up[a] += w.level_local[r] * rows[r][a];
        const float up_length = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
        upright_known = upright_known && up_length > 0.5f;
        if (upright_known) for (auto& u : up) u /= up_length;
        const float angle = upright_known ? std::acos(std::clamp(up[1], -1.0f, 1.0f)) : 0.0f;
        const auto plant = plant_record::of(core, w.settle_context);
        if (plant.block != w.level_plant) w.level_plant = 0;
        // What the footplant or boneless warped with the skater turns its board to, the one's up or the other's normal, is
        // turned as far as the skater was since the last step: the board stays as it is to them. (The normal not with the foot
        // down: it is the ground's there.)
        if (w.level_plant && upright_known) {
            const float by = std::clamp(w.level_lean - angle, 0.0f, std::exchange(w.level_turn, 0.0f));
            const auto at = plant.up ? plant.up : plant.planted ? 0 : plant.block + wf::plant_normal;
            Vec kept{};
            if (by > 0 && at && memory::peek(at, kept) && std::isfinite(kept[0]) && std::isfinite(kept[1]) && std::isfinite(kept[2]) &&
                source_writable(at, sizeof(kept))) {
                kept = plant_record::turned_about(kept, w.level_axis, by);
                (void)copy_to(at, kept.data(), sizeof(kept));
            }
        }
        // In the air (the 2xx states, or the plant warped with the skater while its foot is off the ground) only. Not yet in
        // it (a skater come out of a floor's opening may still be on the ground a step or two), it waits; landed after it, or
        // bailed, it ends.
        if ((physics < 200 || physics >= 300) && !(w.level_plant && plant.falls())) {
            if ((physics >= 300 && !w.level_plant) || w.level_steps > 0) return finish(true);
            return;
        }
        if (!posed) return;
        if (!upright_known || angle < 0.0174533f) return finish(true);
        // (Every 6 steps the lean has to have shrunk by a tenth at least, the leveling's own rate taking off 40 percent and more:
        // a skater whose up does not follow the spin is not spun on.)
        if (w.level_steps == 0) w.level_checked = angle;
        else if (w.level_steps % 6 == 0) {
            if (angle > 0.9f * w.level_checked) return finish(true);
            w.level_checked = angle;
        }
        // (The step's own length: steps run back to back to catch up are each a whole step.)
        const float dt = physics_step_length(w.settle_context);
        if (!(dt > 0.0f)) return; // (its length not read: this step is not turned)
        float turn_by = angle * (1.0f - std::exp2(-dt / w.level_half));
        turn_by = std::min(std::max(turn_by, level_min_rate * dt), angle);
        // The level axis it leans across (up x world up turns up toward the world's); straight upside down, the pelvis's
        // first row laid level.
        Vec axis{-up[2], 0.0f, up[0]};
        float across = std::sqrt(axis[0] * axis[0] + axis[2] * axis[2]);
        if (!(across > 1e-4f)) axis = {rows[0][0], 0.0f, rows[0][2]}, across = std::sqrt(axis[0] * axis[0] + axis[2] * axis[2]);
        if (!(across > 1e-4f)) axis = {1.0f, 0.0f, 0.0f}, across = 1.0f;
        const float rate = std::min(turn_by / dt, level_spin_most);
        const Vec spin{axis[0] / across * rate, 0.0f, axis[2] / across * rate};
        add_spin(spin);
        w.level_axis = {axis[0] / across, 0.0f, axis[2] / across};
        w.level_turn = rate * dt;
        w.level_lean = angle;
        ++w.level_steps;
    } catch (...) { finish(false); }
}
// For the rig a warp just moved: the game's motion target turned as the bodies were,
// for as long as it still reads as the one from before the warp, and for 400 ms at most off the board (on it three
// seconds; in a ragdoll's state a second and a half).
bool warp_motion_target(std::uintptr_t rig, const std::array<float, 16>* supplied, std::array<float, 16>& target) noexcept {
    auto& w = plugin_warp();
    if (rig != w.motion_rig.load(std::memory_order_acquire)) return false;
    if (GetTickCount64() >= w.motion_until.load(std::memory_order_relaxed)) { w.motion_rig.store(0, std::memory_order_release); return false; }
    std::unique_lock lock(w.mutex, std::try_to_lock);
    if (!lock) return false;
    if (!supplied || !memory::peek(reinterpret_cast<std::uintptr_t>(supplied), target) || !valid_flight_transform(target)) return false;
    const Vec at{target[12], target[13], target[14]};
    if (w.motion_board) {
        // On the board: the target belongs where it was before the warp, carried along by the board. The
        // game's own is taken once it is within a metre of that and its rows are the turned ones; until
        // then its place is replaced, and its rows are turned while that brings them nearer the kept target's.
        Vec board{};
        if (w.settle_count == 0 || !memory::peek(w.settle_at[0] + wf::body_place, board) || !std::isfinite(board[0]) || !std::isfinite(board[1]) ||
            !std::isfinite(board[2]) || !(apart(board, w.settle_new[0]) < 60.0f)) { w.motion_rig.store(0, std::memory_order_release); return false; }
        const Vec anchor{board[0] + w.motion_offset[0], board[1] + w.motion_offset[1], board[2] + w.motion_offset[2]};
        // (Its rows: still the ones from before the warp while turning them brings them nearer the kept target's by
        // more than a little. A skater lying on its board came out of a doorway that turns it still facing the way it
        // went in, its target's place the game's own from the first call and its rows never turned; 2026-12-15.)
        bool rows_behind = false;
        std::array<Vec, 3> rows{};
        if (w.motion_rows_ok) {
            float as_is = 0, as_turned = 0;
            for (std::size_t r = 0; r < 3; ++r) {
                const Vec row{target[r * 4], target[r * 4 + 1], target[r * 4 + 2]};
                rows[r] = turned(w.motion_turn, row);
                for (std::size_t a = 0; a < 3; ++a) {
                    as_is += row[a] * w.motion_rows[r * 3 + a];
                    as_turned += rows[r][a] * w.motion_rows[r * 3 + a];
                }
            }
            rows_behind = as_turned > as_is + 0.3f;
        }
        const bool place_behind = apart(at, anchor) > 1.0f;
        if (!place_behind && !rows_behind) { w.motion_rig.store(0, std::memory_order_release); return false; } // the game has followed
        if (rows_behind)
            for (std::size_t r = 0; r < 3; ++r)
                for (std::size_t a = 0; a < 3; ++a) target[r * 4 + a] = rows[r][a];
        if (place_behind)
            for (std::size_t a = 0; a < 3; ++a) target[12 + a] = anchor[a];
        return valid_flight_transform(target);
    }
    // The game has followed once both its target's place and its rows have: its place by where it is, where the warp moved
    // the skater far enough to tell by that; its rows by whether turning them brings them nearer the kept target's turned
    // (where those were kept). Each still behind is put right alone: a place followed with its rows not (or the other way)
    // had both taken as followed, or both carried again.
    const bool place_behind = apart(w.new_root, w.old_root) > settle_apart && apart(at, w.new_root) > apart(at, w.old_root);
    bool rows_behind = false;
    if (w.motion_rows_ok) {
        float as_is = 0, as_turned = 0;
        for (std::size_t r = 0; r < 3; ++r) {
            const Vec row{target[r * 4], target[r * 4 + 1], target[r * 4 + 2]};
            const auto row_turned = turned(w.motion_turn, row);
            for (std::size_t a = 0; a < 3; ++a) as_is += row[a] * w.motion_rows[r * 3 + a], as_turned += row_turned[a] * w.motion_rows[r * 3 + a];
        }
        rows_behind = as_turned > as_is + 0.3f;
    }
    if (!place_behind && !rows_behind) { w.motion_rig.store(0, std::memory_order_release); return false; }
    if (rows_behind)
        for (std::size_t r = 0; r < 3; ++r) {
            const auto row = turned(w.motion_turn, {target[r * 4], target[r * 4 + 1], target[r * 4 + 2]});
            for (std::size_t a = 0; a < 3; ++a) target[r * 4 + a] = row[a];
        }
    if (place_behind) {
        const auto moved = warped(w.motion_turn, w.motion_from, w.motion_to, at);
        for (std::size_t a = 0; a < 3; ++a) target[12 + a] = moved[a];
    }
    return valid_flight_transform(target);
}
// ---- pump power --------------------------------------------------------------------------------
// What a pump gains, times a factor. The game's trick scripts decide when the skater is pumping
// (Bool.Intent.Pumping, read by the trainer) and the game's physics then speeds the skater up;
// which numbers size that has not been found. Measured on a 12 m ramp (the skater's energy, speed
// and height, after each physics step against the step before): a pump of the game's own gains
// about 0.3 to 1 m/s over at most 28 steps, and the game gives less the faster the skater already
// is, so a share of the game's gain fades to nothing at speed (x 100 felt like x 1). The trainer's
// share is therefore its own: for every physics step of a pump it adds pump_rate x (factor - 1)
// along the direction of travel, and under 1 takes that much away. The game takes about half of
// an addition back while the pump lasts (measured at x 10 and x 100; PumpMaxDeceleration is not
// what does it), so the rate is twice what one more of the game's pumps would need at x 2.
// Owner, 2026-10-07: x 100 is strong on a small quarter and on a 12 m half pipe.
constexpr float pump_gravity = 9.81f; // m/s2, as flights measure it
constexpr float pump_rate = 0.03f;    // m/s each physics step
constexpr float pump_step = 3.0f;     // m/s the trainer may add or take in one physics step
struct PumpPower {
    std::atomic<float> factor{1};
    std::atomic<bool> pumping{};
    std::uintptr_t client{}, entity{};
    std::atomic<ULONGLONG> expires{};
    // Physics thread only.
    bool primed{};
    float energy{};
};
PumpPower& pump_power() { static auto* value = new PumpPower; return *value; }
void trainer_pump_power(std::uintptr_t core) noexcept {
    auto& p = pump_power();
    const float factor = p.factor.load(std::memory_order_relaxed);
    const auto stop = [&] { p.primed = false; };
    if (factor == 1 || GetTickCount64() >= p.expires.load(std::memory_order_acquire)) return stop();
    const auto watch = watched_physics_state();
    if (!watch.valid || (watch.state != 100 && watch.state != 103)) return stop(); // riding, standing or crouched
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, p.client, p.entity);
        if (bodies.core != core || bodies.offboard || bodies.parts.empty()) return stop();
        SourceReader reader;
        std::array<std::array<float, 3>, 32> velocities{};
        std::array<std::uint32_t, 32> flags{};
        const auto count = std::min<std::size_t>(bodies.parts.size(), velocities.size());
        for (std::size_t i = 0; i < count; ++i) {
            velocities[i] = reader.value<std::array<float, 3>>(bodies.parts[i], 0x70);
            flags[i] = reader.value<std::uint32_t>(bodies.parts[i], 0x60);
        }
        reader.verify();
        const auto& v = velocities[0];
        const float squared = v[0] * v[0] + v[1] * v[1] + v[2] * v[2], speed = std::sqrt(squared);
        const float height = bodies.root[1];
        if (!(speed >= 1.0f) || !(speed < 1000.0f) || !std::isfinite(height)) return stop();
        const float energy = 0.5f * squared + pump_gravity * height;
        if (!p.primed || !p.pumping.load(std::memory_order_relaxed)) { // coasting: only keep up
            p.primed = true;
            p.energy = energy;
            return;
        }
        const float step = energy - p.energy;
        p.energy = energy;
        if (std::abs(step) > speed * 2.0f + 2.0f) return; // a teleport or a hit, not a pump
        float change = std::clamp((factor - 1) * pump_rate, -pump_step, pump_step);
        if (speed + change < 1.0f || speed + change > 300.0f) change = 0;
        if (std::abs(change) >= 0.002f) {
            const float scale = (speed + change) / speed;
            // Like the native velocity writers: XYZ at +70 and the dirty bit 8 at +60.
            for (std::size_t i = 0; i < count; ++i) {
                for (auto& axis : velocities[i]) axis *= scale;
                body_write(bodies.parts[i] + wf::body_velocity, velocities[i]);
                body_write(bodies.parts[i] + wf::body_flags, flags[i] | wf::body_flag_velocity);
            }
            p.energy += 0.5f * ((speed + change) * (speed + change) - squared); // the trainer's own share is not the game's gain
        }
    } catch (...) {}
}
// ---- gravity -----------------------------------------------------------------------------------
// In the air on the board the skater follows a record the game keeps in its trajectory object: a start point, a launch
// velocity, gravity (0, -9.8, 0) and a step, read as start + velocity t + gravity t^2 / 2 at every physics step. Measured
// with a scripted ollie (2026-10-12): the game's tuning, the gravity its jump planner reads and the bodies' own speeds
// all leave the fall at 9.8 m/s2; that record's gravity held at -4.9 gives a fall of 5.5 m/s2, an ollie of 0.70 m and
// 1.05 s (the game's: 0.36 m, 0.58 s), at -19.6 a fall of 20.4 m/s2. The game writes the record again at every launch,
// so the trainer writes its gravity after each physics step. Letting go, it writes the game's for let_go_steps
// more, because a landing search already under way ends by writing the gravity it began with to the record. Which record
// is the skater's: flight_record.h.
using flight_record::game_gravity, flight_record::plausible_gravity;
static_assert(plausible_gravity(game_gravity * air_gravity_least) && plausible_gravity(game_gravity * air_gravity_most)); // read back as what they are
constexpr unsigned let_go_steps = 30; // (the game begins a landing search every 7)
struct AirGravity {
    std::atomic<float> factor{1};
    std::atomic<std::uint64_t> expires{};
    std::atomic<std::uintptr_t> client{}, entity{};
    std::uintptr_t held{};     // physics thread: the record whose gravity is the trainer's now
    std::uintptr_t searches{}; // physics thread: the landing searches' gravity (below) the trainer wrote, 0 when stock
    unsigned let_go{};         // physics thread: the skater's steps the game's own gravity is still written for
    std::atomic<float> flight{}; // the gravity (down) the flight in the air falls with, as last seen to; 0: none
    // The landing searches' gravity (0: factor), and how far the air animations keep the game's timing (0 .. 1).
    std::atomic<float> landing{}, timing{};
    // The rate that does it now, and what it was worked out from (physics thread).
    std::atomic<float> animation_rate{1};
    air_timing::Plan plan;
    loose_board::Fall board;  // physics thread: the skater's board, off it
    std::uintptr_t planned{}; // the skater (core) the two are of
};
AirGravity& air_gravity() {
    static auto* value = new AirGravity;
    return *value;
}
// How many times the game's gravity a fall may be under now, at least 1: what the limits on a fall's speed allow for.
float air_pull() noexcept { return std::max(1.0f, air_gravity().factor.load(std::memory_order_relaxed)); }
// The landing searches. Where a flight lands, and when, the game finds by walking trajectories through the world
// (reckoning__set_launch 0x4752aa0 every 7 steps in the air, the grind searches 0x47fb08f, 0x4803148); the gravity of each
// walk is copied from the trajectory query manager (the object at rva 0x7785da8, +0x30, (0, -9.8, 0)) into the query
// (0x4787820, +0xd0). The air state then follows the record it chose and lands at its step, and the animation counts
// down to it (TimeToLand). 0.8.1 set only that countdown again, for flat ground; on a real jump the record the skater
// followed was still planned at 9.8, so the landing stayed late (a player at x1.25, 2026-10-21). So the manager's gravity
// is the trainer's while it holds one, and goes back to the game's when it lets go: every search then plans with it.
// The manager and the instruction that shows it is this build's: launches.h.
constexpr std::uintptr_t query_manager_gravity = 0x30;
void air_gravity_searches(AirGravity& g, std::uintptr_t base, float wanted) {
    static const bool known = std::memcmp(reinterpret_cast<const void*>(base + addr::launches::query_manager_load),
                                          addr::launches::query_manager_load_prefix.data(),
                                          addr::launches::query_manager_load_prefix.size()) == 0;
    if (!known) return;
    SourceReader reader;
    const auto manager = reader.pointer(base + addr::launches::query_manager);
    reader.verify();
    if (!manager) return;
    const auto now = reader.value<std::array<float, 3>>(manager, query_manager_gravity);
    reader.verify();
    if (now[0] != 0 || now[2] != 0 || !plausible_gravity(now[1])) return;
    if (now[1] != wanted) body_write(manager + query_manager_gravity + 4, wanted);
    g.searches = wanted == game_gravity ? 0 : manager;
}
// Air animations at the game's timing. The game fits a trick into the flight by the time to land (the animation's
// countdown, [[core+0x3b8]+0x10]+0xd8): the clips' time is warped toward it, but the catch at most to its own speed
// (animation-timelines.md, the type-3 windows: up to 1.5, then up to 1.0). A flight shorter than the game's gravity
// would make it (x1.31 on flat ground: a quarter shorter) so lands with the catch still playing: the stutter players
// see. With "timing" at 1 the skater's clips run faster by the time this flight would take at 9.8 over the time it
// takes, so the game sees the flight it planned for and its animations come out as they would at x1; between 0 and 1
// part of the way. The countdown is planned with the landing gravity, the flight falls with the trainer's.
constexpr std::uintptr_t core_animation_offset = 0x3b8, animation_output_offset = 0x10, output_landing_countdown = 0xd8;
void air_gravity_animation(AirGravity& g, std::uintptr_t core, float seconds, float factor, float landing, float timing) {
    SourceReader reader;
    const auto animation = reader.pointer(core, core_animation_offset);
    reader.verify();
    const auto output = animation ? reader.pointer(animation, animation_output_offset) : 0;
    reader.verify();
    float countdown = output ? reader.value<float>(output, output_landing_countdown) : -1.0f;
    if (!std::isfinite(countdown) || countdown > 10.0f) countdown = -1.0f;
    // (In Known Air alone is a landing planned; at the start of a record of it too, which the game makes anew every few steps.)
    const auto flight = read_flight(core);
    air_timing::step(g.plan, seconds, flight.known ? countdown : -1.0f, flight.speed_now()[1], factor, landing);
    // (Paused: what still moves then is not this skater in the air.)
    g.animation_rate.store(seconds > 0 ? 1.0f + (g.plan.rate - 1.0f) * timing : 1.0f, std::memory_order_relaxed);
}
// Another gravity for the skater's record. In Known Air, which reads the skater's place off it, the flight goes on from
// where it is, as fast (flight_record::carry).
void air_gravity_write(std::uintptr_t core, const flight_record::Record& record, float wanted) {
    const auto flight = read_flight(core);
    if (flight.ok && flight.trajectory == record.trajectory && flight.t > 0) {
        float start = flight.start[1], speed = flight.velocity[1];
        flight_record::carry(start, speed, record.gravity, wanted, flight.t);
        body_write(record.trajectory + wf::trajectory_start + 4, start);
        body_write(record.trajectory + wf::trajectory_velocity + 4, speed);
    }
    body_write(record.trajectory + wf::trajectory_gravity + 4, wanted);
}
// The skater's board on its own, dropped or flung (loose_board.h): what the engine's gravity gave it too much or too little in
// this step is given back.
void loose_board_gravity(AirGravity& g, const NoclipBodies& bodies, float factor) {
    if (factor == 1 || (!bodies.offboard && !bodies.wipeout)) {
        g.board = {};
        return;
    }
    if (!(bodies.seconds > 0)) { // (paused)
        --g.board.missed;
        return;
    }
    SourceReader reader;
    std::array<Vec, 9> speeds{};
    std::array<float, 9> inverse_masses{};
    std::array<std::uint32_t, 9> flags{};
    for (std::size_t i = 0; i < speeds.size(); ++i) {
        speeds[i] = reader.value<Vec>(bodies.parts[i], wf::body_velocity);
        inverse_masses[i] = reader.value<float>(bodies.parts[i], wf::body_inverse_mass);
        flags[i] = reader.value<std::uint32_t>(bodies.parts[i], wf::body_flags);
    }
    reader.verify();
    --g.board.missed;
    const float added = loose_board::gravity(g.board, loose_board::middle(speeds, inverse_masses), bodies.seconds, factor);
    if (added == 0) return;
    for (std::size_t i = 0; i < speeds.size(); ++i) {
        speeds[i][1] += added;
        body_write(bodies.parts[i] + wf::body_velocity, speeds[i]);
        body_write(bodies.parts[i] + wf::body_flags, flags[i] | wf::body_flag_velocity);
    }
}
// Whether this physics step is the local skater's: other skaters' may run at the same time.
bool local_core(const AirGravity& g, std::uintptr_t core) noexcept {
    std::uintptr_t component{}, own{};
    const auto entity = g.entity.load(std::memory_order_relaxed);
    return entity && memory::peek(entity + addr::rigid_bodies::entity_component, component) && component &&
           memory::peek(component + addr::rigid_bodies::component_core, own) && own == core;
}
void trainer_air_gravity(std::uintptr_t core) noexcept {
    auto& g = air_gravity();
    if (!local_core(g, core)) return;
    float factor = g.factor.load(std::memory_order_relaxed);
    float landing = g.landing.load(std::memory_order_relaxed);
    const float timing = g.timing.load(std::memory_order_relaxed);
    if (GetTickCount64() >= g.expires.load(std::memory_order_acquire)) factor = 1, landing = 1;
    if (!(landing > 0)) landing = factor;
    const bool holding = factor != 1 || landing != 1 || g.held || g.searches;
    if (g.planned != core) g.plan = {}, g.board = {}, g.flight.store(0.0f, std::memory_order_relaxed), g.planned = core;
    ++g.board.missed; // (until loose_board_gravity has looked at this step)
    const auto game_timing = [&] {
        g.plan = {};
        g.animation_rate.store(1.0f, std::memory_order_relaxed);
    };
    if (!holding && !g.let_go) {
        g.board = {};
        g.flight.store(0.0f, std::memory_order_relaxed);
        return game_timing();
    }
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, g.client.load(std::memory_order_relaxed), g.entity.load(std::memory_order_relaxed));
        if (bodies.core != core || !bodies.context) return;
        if (holding) g.let_go = let_go_steps;
        else if (bodies.seconds > 0) --g.let_go; // (no step while the game is paused)
        if (const auto record = flight_record::of(core, bodies.context); record.trajectory) {
            const float wanted = game_gravity * factor;
            if (record.gravity != wanted) air_gravity_write(core, record, wanted);
            g.flight.store(wanted, std::memory_order_relaxed);
            g.held = factor == 1 ? 0 : record.trajectory;
            if (factor != 1 && timing > 0) air_gravity_animation(g, core, bodies.seconds, factor, landing, timing);
            else game_timing();
        } else {
            g.held = 0;
            g.flight.store(0.0f, std::memory_order_relaxed);
            // (None launched yet: the first launch is a plan made with this gravity.)
            g.plan.factor = factor;
            g.plan.rate = 1;
            g.animation_rate.store(1.0f, std::memory_order_relaxed);
        }
        // The searches plan with the landing gravity while one is set, in the air or not (a search starts at the launch).
        if (landing != 1 || g.searches) air_gravity_searches(g, state.trial.base, game_gravity * landing);
        loose_board_gravity(g, bodies, factor);
    } catch (...) {}
}
// ---- revert boost ------------------------------------------------------------------------------
// When the game auto reverts a landing the board is still well out of line with the body and the
// game swings it round. Earlier builds of the game gained speed there; this gives it back: a
// forward speed along the direction of travel on the step of that landing. The measuring, the
// thresholds and the size of the boost are AutoRevertBoost's (Sivaes, jaq and OVM,
// github.com/Sivaes/AutoRevertBoost, GPL-3.0), taken from their play logs: clean and short 180s
// land with the board 1-3 degrees off the body, auto reverts 71-130 degrees off.
// The thresholds and sizes are RevertTuning's (client_source_spawn.h), the player's to change.
// A second rule, off as shipped (min_slip 90): board and body together out of line with the
// direction of travel, which the game then swings round. 0.4.1 had it on at 12 degrees and it paid
// ordinary short or crooked 180s, flip trick 180s among them, whose landing the game merely
// straightens (AutoRevertBoost's authors, with 60 Hz logs: those land 0 to 3 degrees off the body,
// real auto reverts 70 to 82, board bends 85 to 90). A player may still turn it on; a landing that
// counts by it alone never gets more than an auto revert does.
constexpr ULONGLONG revert_max_age_ms = 400;
// How much, at strength 1, from how far the board turned relative to the body over the flight:
// a board bend (up to 140 degrees) gives +2 m/s at 40 degrees rising to +2.6 at 140; an auto
// revert (past 140) a flat +1.5 m/s, less than any bend.
float revert_boost_amount(const RevertTuning &t, float board_rotation) {
    if (board_rotation > 140.0f) return t.auto_boost;
    return t.bend_boost + (t.full_boost - t.bend_boost) * std::clamp((board_rotation - 40.0f) / 320.0f, 0.0f, 1.0f);
}
struct RevertBoost {
    std::atomic<float> strength{}; // 0: off
    std::uintptr_t client{}, entity{};
    std::atomic<ULONGLONG> expires{};
    SRWLOCK report_lock = SRWLOCK_INIT; // the report and the tuning
    RevertBoostReport report;
    RevertTuning tuning;
    // Physics thread only.
    bool primed{};          // the landing count has been read once since the boost was switched on
    std::uint64_t seen{};   // the last landing handled
    ULONGLONG cooldown_until{};
};
RevertBoost& revert_boost() { static auto* value = new RevertBoost; return *value; }
void trainer_revert_boost(std::uintptr_t core) noexcept {
    auto& r = revert_boost();
    const float strength = r.strength.load(std::memory_order_relaxed);
    const auto now = GetTickCount64();
    if (!(strength > 0) || now >= r.expires.load(std::memory_order_acquire)) {
        r.primed = false; // nothing is read while it is off
        return;
    }
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, r.client, r.entity);
        if (bodies.core != core || bodies.parts.empty()) return;
        SourceReader reader;
        const auto selector = reader.pointer(bodies.core, 0x440);
        source_require(reader.pointer(selector, 8) == bodies.context, "Skater physics selector changed.");
        // The skater's world matrix, where debug_skater reads it.
        const auto collection = reader.pointer(r.entity, 0x70);
        source_require(reader.pointer(collection) == r.entity, "Skater transform owner changed.");
        const auto first = reader.value<std::uint8_t>(collection, 9), extra = reader.value<std::uint8_t>(collection, 10);
        source_require(reader.value<std::uint8_t>(collection, 8) <= 128 && first <= 128 && extra <= 32, "Skater transform layout changed.");
        std::array<std::array<float, 3>, 32> velocities{};
        std::array<std::uint32_t, 32> flags{};
        const auto count = std::min<std::size_t>(bodies.parts.size(), velocities.size());
        for (std::size_t i = 0; i < count; ++i) {
            velocities[i] = reader.value<std::array<float, 3>>(bodies.parts[i], 0x70);
            flags[i] = reader.value<std::uint32_t>(bodies.parts[i], 0x60);
        }
        reader.verify();
        watch_revert_spin(selector, collection + std::uintptr_t{0x10} + (std::uintptr_t{first} + 2 * std::uintptr_t{extra}) * 0x20, bodies.parts[0]);
        const auto landing = last_revert_landing();
        AcquireSRWLockShared(&r.report_lock);
        const auto t = r.tuning;
        ReleaseSRWLockShared(&r.report_lock);
        if (!r.primed) { // landings from before it was switched on are not ours
            r.primed = true;
            r.seen = landing.sequence;
            return;
        }
        if (landing.sequence == r.seen) return;
        r.seen = landing.sequence;
        float board_offset = std::fmod(std::abs(landing.board_offset_degrees), 180.0f);
        board_offset = std::min(board_offset, 180.0f - board_offset); // 0: lined up, forward or fakie
        const float spin = std::abs(landing.spin_degrees);
        const float board_rotation = landing.board_valid ? std::abs(landing.board_spin_degrees - landing.spin_degrees) : 0.0f;
        const float speed = std::hypot(velocities[0][0], velocities[0][2]);
        // Out of line with the travel, forward or fakie: 0 = lined up, 90 = sideways.
        float slip = 0.0f;
        if (std::isfinite(speed) && speed >= 1.0f) {
            slip = std::fmod(std::abs(landing.heading_degrees - std::atan2(velocities[0][0], velocities[0][2]) * (180.0f / std::numbers::pi_v<float>)), 180.0f);
            slip = std::min(slip, 180.0f - slip);
        }
        const bool twisted = landing.board_valid && board_offset >= t.min_twist;
        const bool slipped = t.min_slip < 90.0f && slip >= t.min_slip;
        float amount = revert_boost_amount(t, board_rotation);
        if (!twisted) amount = std::min(amount, t.auto_boost);
        const float added = std::isfinite(speed) ? std::min(amount * strength, t.max_speed - speed) : 0.0f;
        const char *outcome = spin < t.min_spin ? "no boost: not enough spin"
            : !twisted && !slipped ? "no boost: the board landed in line with the body (a clean landing)"
            : landing.to < 100 || landing.to >= 200 || bodies.offboard ? "no boost: not riding"
            : now < landing.landed_at || now - landing.landed_at > revert_max_age_ms ? "no boost: seen too late"
            : static_cast<float>(landing.air_ms) < t.min_air * 1000.0f ? "no boost: too short a flight"
            : now < r.cooldown_until ? "no boost: too soon after the last"
            : !std::isfinite(speed) || speed < 1.0f || !(added > 0.005f) ? "no boost: standing still or already at the speed limit"
            : "boost";
        const bool fire = std::string_view(outcome) == "boost";
        AcquireSRWLockExclusive(&r.report_lock);
        r.report = {r.report.sequence + 1, spin, board_offset, board_rotation, slip, speed, fire ? added : 0.0f, static_cast<std::uint32_t>(landing.air_ms),
                    landing.to, landing.board_valid, outcome};
        ReleaseSRWLockExclusive(&r.report_lock);
        if (!fire) return;
        const float scale = (speed + added) / speed;
        // Like the native velocity writers: XYZ at +70 and the dirty bit 8 at +60.
        for (std::size_t i = 0; i < count; ++i) {
            velocities[i][0] *= scale;
            velocities[i][2] *= scale;
            body_write(bodies.parts[i] + wf::body_velocity, velocities[i]);
            body_write(bodies.parts[i] + wf::body_flags, flags[i] | wf::body_flag_velocity);
        }
        r.cooldown_until = now + static_cast<ULONGLONG>(std::clamp(t.cooldown, 0.0f, 60.0f) * 1000.0f);
    } catch (...) {}
}
// ---- transition assist -------------------------------------------------------------------------
// Coming off a coping grind, a stall or a handplant back into the ramp. The trainer's client tick says when the
// skater is on a coping (a grind that began on steep ground), which way the coping runs and which side the ramp is on;
// the rest happens here, on the physics steps after the grind ends:
// - carry: the speed the skater had along the coping is put back for a third of a second, and the speed across it
//   (into the ramp) is capped, so the skater rolls off at about the angle they came in at. Skate 3 never turned the
//   velocity at the end of a grind: it nudged the board sideways up to 1 m/s and left the rest alone.
// - unstick: Skate 3's hang-up rule. Slower than 1.1 m/s for more than ten steps after leaving the coping (or after
//   landing a flight off a transition) is a hang-up: the skater is pushed into the ramp and down until moving again.
// - plant: when a handplant ends, the skater leaves the lip at least 0.9 m/s into the ramp and without the downward
//   speed the plant left them with (Skate 3: 0.9 m/s outward, a ballistic arc from above the lip).
// Everything here is a first build on behaviour not yet measured in this game (2026-10-11): the report is how each
// is checked in play.
constexpr std::uint32_t transition_carry_steps = 20, transition_watch_steps = 90, transition_plant_steps = 12;
constexpr float transition_hang_speed = 1.1f; // m/s, Skate 3's
constexpr std::uint32_t transition_hang_steps = 10;
constexpr float transition_kick = 0.12f, transition_kick_down = 0.10f; // m/s a step at strength 1
constexpr float transition_plant_out = 0.9f; // m/s into the ramp, Skate 3's
struct TransitionRun {
    std::atomic<ULONGLONG> expires{};
    std::uintptr_t client{}, entity{};
    SRWLOCK lock = SRWLOCK_INIT;
    TransitionAssist assist;   // under lock
    TransitionReport report;   // under lock
    // Physics thread only.
    int phase{}; // 0 idle, 1 on a coping, 2 just left one, 3 handplanting, 4 just left a handplant, 5 in a flight off a transition, 6 just landed one
    std::uint32_t steps{}, slow{};
    std::array<float, 2> edge{}, ramp{};
    float along{}, top{}, low{};
    TransitionReport now;
};
TransitionRun& transition_run() { static auto* value = new TransitionRun; return *value; }
void trainer_transition(std::uintptr_t core) noexcept {
    auto& r = transition_run();
    if (GetTickCount64() >= r.expires.load(std::memory_order_acquire)) {
        r.phase = 0;
        return;
    }
    AcquireSRWLockShared(&r.lock);
    const auto a = r.assist;
    ReleaseSRWLockShared(&r.lock);
    const bool acting = a.carry > 0 || a.unstick > 0 || a.plant > 0;
    if (!acting && !a.measure) {
        r.phase = 0;
        return;
    }
    const auto watch = watched_physics_state();
    if (!watch.valid) return;
    const std::uint32_t state = watch.state;
    const bool grinding = (state >= 400 && state < 500) || state == 603; // grinds and slides; the lip trick
    const bool planting = state == 600;
    const bool flying = state >= 200 && state < 300;
    const bool gone = state == 300 || (state >= 500 && state < 600); // a wipeout, or off the board
    if (r.phase == 0 && !(a.coping && grinding) && !planting && !(a.transition && flying)) return;
    SourceLastError error;
    auto& source = source_state();
    if (!source.initialized.load(std::memory_order_acquire) || source.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{source.busy};
    try {
        const auto bodies = debug_noclip_bodies(source.trial.base, r.client, r.entity);
        if (bodies.core != core || bodies.parts.empty()) return;
        SourceReader reader;
        std::array<std::array<float, 3>, 32> velocities{};
        std::array<std::uint32_t, 32> flags{};
        const auto count = std::min<std::size_t>(bodies.parts.size(), velocities.size());
        for (std::size_t i = 0; i < count; ++i) {
            velocities[i] = reader.value<std::array<float, 3>>(bodies.parts[i], 0x70);
            flags[i] = reader.value<std::uint32_t>(bodies.parts[i], 0x60);
        }
        reader.verify();
        const auto v = velocities[0]; // as the game left it this step
        const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!std::isfinite(speed) || speed > 300.0f) return;
        const auto add = [&](float x, float y, float z) {
            // Like the native velocity writers: XYZ at +70 and the dirty bit 8 at +60.
            for (std::size_t i = 0; i < count; ++i) {
                velocities[i][0] += x;
                velocities[i][1] += y;
                velocities[i][2] += z;
                body_write(bodies.parts[i] + wf::body_velocity, velocities[i]);
                body_write(bodies.parts[i] + wf::body_flags, flags[i] | wf::body_flag_velocity);
            }
        };
        const auto publish = [&] {
            AcquireSRWLockExclusive(&r.lock);
            const auto sequence = r.report.sequence + 1;
            r.report = r.now;
            r.report.sequence = sequence;
            ReleaseSRWLockExclusive(&r.lock);
        };
        const float height = bodies.root[1];
        // A hang-up: slower than Skate 3's limit for longer than its ten frames. `x`, `z`: the way to push.
        const auto hang = [&](float x, float z) {
            if (speed < transition_hang_speed) {
                ++r.slow;
                ++r.now.hung;
            } else {
                r.slow = 0;
            }
            if (!(a.unstick > 0) || r.slow <= transition_hang_steps) return;
            add(x * transition_kick * a.unstick, -transition_kick_down * a.unstick, z * transition_kick * a.unstick);
            ++r.now.kicked;
        };
        if (a.coping && grinding && r.phase != 2) {
            // On the coping: remember how the skater is moving along and across it. Nothing is written.
            if (r.phase != 1) r.now = {};
            r.phase = 1;
            r.edge = a.edge;
            r.ramp = a.ramp;
            r.along = v[0] * r.edge[0] + v[2] * r.edge[1];
            r.now.kind = 1;
            r.now.from = state;
            r.now.in_along = r.along;
            r.now.in_across = v[0] * r.ramp[0] + v[2] * r.ramp[1];
            r.now.in_down = -v[1];
            r.top = height;
            return;
        }
        if (r.phase == 1) {
            // The grind ended. A pop is the player's own way off; a bail or a step off ends it too.
            r.now.to = state;
            if (state == 200 || gone || planting) {
                r.phase = 0;
                return;
            }
            r.phase = 2;
            r.steps = r.slow = 0;
        }
        if (r.phase == 2) {
            if (gone || state == 200 || planting || (grinding && r.steps > 2)) { // popped, bailed, or locked on again
                r.now.to_last = state;
                publish();
                r.phase = 0;
                return;
            }
            ++r.steps;
            const float along = v[0] * r.edge[0] + v[2] * r.edge[1], across = v[0] * r.ramp[0] + v[2] * r.ramp[1];
            if (a.carry > 0 && r.steps <= transition_carry_steps && std::abs(r.along) > 0.5f) {
                const float wanted = r.along * std::min(a.carry, 1.0f);
                float change_along = 0, change_across = 0;
                if (along * wanted < 0 || std::abs(along) < std::abs(wanted)) change_along = wanted - along;
                if (a.drop_speed > 0 && across > a.drop_speed) change_across = a.drop_speed - across;
                if (std::abs(change_along) > 0.01f || std::abs(change_across) > 0.01f) {
                    add(r.edge[0] * change_along + r.ramp[0] * change_across, 0.0f, r.edge[1] * change_along + r.ramp[1] * change_across);
                    ++r.now.carried;
                }
            }
            hang(r.ramp[0], r.ramp[1]);
            if (r.steps == transition_carry_steps) {
                r.now.out_along = velocities[0][0] * r.edge[0] + velocities[0][2] * r.edge[1];
                r.now.out_across = velocities[0][0] * r.ramp[0] + velocities[0][2] * r.ramp[1];
                r.now.out_down = -velocities[0][1];
                r.now.game_along = along;
                r.now.game_across = across;
                r.now.drop = r.top - height;
            }
            if (r.steps >= transition_watch_steps) {
                r.now.to_last = state;
                r.now.fall = r.top - height;
                publish();
                r.phase = 0;
            }
            return;
        }
        if (planting && r.phase != 4) {
            // On a handplant: how far the plant itself carries the skater down before it lets go.
            if (r.phase != 3) {
                r.now = {};
                r.now.kind = 2;
                r.now.from = state;
                r.ramp = a.ramp;
                r.edge = a.edge;
                r.top = height;
            }
            r.phase = 3;
            r.top = std::max(r.top, height);
            r.low = height;
            return;
        }
        if (r.phase == 3) {
            r.now.to = state;
            r.now.drop = r.top - r.low; // lost inside the plant
            r.now.in_across = v[0] * r.ramp[0] + v[2] * r.ramp[1];
            r.now.in_along = v[0] * r.edge[0] + v[2] * r.edge[1];
            r.now.in_down = -v[1];
            if (gone) {
                publish();
                r.phase = 0;
                return;
            }
            r.phase = 4;
            r.steps = r.slow = 0;
        }
        if (r.phase == 4) {
            if (gone || planting) {
                r.now.to_last = state;
                publish();
                r.phase = 0;
                return;
            }
            ++r.steps;
            const float across = v[0] * r.ramp[0] + v[2] * r.ramp[1];
            if (a.plant > 0 && r.steps <= transition_plant_steps) {
                const float blend = std::min(a.plant, 1.0f);
                const float change_across = across < transition_plant_out ? (transition_plant_out - across) * blend : 0.0f;
                const float change_up = r.steps == 1 && v[1] < 0 ? -v[1] * blend : 0.0f; // the fall starts from rest, as off the top of an arc
                if (std::abs(change_across) > 0.01f || change_up > 0.01f) {
                    add(r.ramp[0] * change_across, change_up, r.ramp[1] * change_across);
                    ++r.now.carried;
                }
            }
            hang(r.ramp[0], r.ramp[1]);
            if (r.steps == transition_plant_steps) {
                r.now.out_across = velocities[0][0] * r.ramp[0] + velocities[0][2] * r.ramp[1];
                r.now.out_along = velocities[0][0] * r.edge[0] + velocities[0][2] * r.edge[1];
                r.now.out_down = -velocities[0][1];
                r.now.game_across = across;
            }
            if (r.steps >= transition_watch_steps) {
                r.now.to_last = state;
                r.now.fall = r.top - height; // below the plant's highest point a second and a half later
                publish();
                r.phase = 0;
            }
            return;
        }
        if (flying && a.transition && r.phase != 6) {
            // A flight off a transition: which way it goes over the ground, for a hang-up where it comes down.
            if (r.phase != 5) {
                r.now = {};
                r.now.kind = 3;
                r.now.from = state;
            }
            r.phase = 5;
            const float over = std::hypot(v[0], v[2]);
            if (over > 0.3f) r.ramp = {v[0] / over, v[2] / over};
            r.now.in_along = over;
            r.now.in_down = -v[1];
            return;
        }
        if (r.phase == 5) {
            r.now.to = state;
            if (gone || planting || flying) {
                r.phase = 0;
                return;
            }
            r.phase = 6;
            r.steps = r.slow = 0;
        }
        if (r.phase == 6) {
            if (gone || flying || planting) {
                r.now.to_last = state;
                if (r.now.hung) publish();
                r.phase = 0;
                return;
            }
            ++r.steps;
            // Riding away is not a hang-up however slow (the top of a kick turn): only a skater held on an edge or in
            // one of the game's in-between states counts here.
            if (state >= 100 && state < 200) r.slow = 0;
            else hang(r.ramp[0], r.ramp[1]);
            if (r.steps >= transition_watch_steps / 2) {
                r.now.to_last = state;
                if (r.now.hung) publish(); // only a landing that hung is worth a line
                r.phase = 0;
            }
            return;
        }
        r.phase = 0;
    } catch (...) {}
}
// Linked doorways (Extension/World/doorways.h): each physics step of the local skater, whether it went through one, and
// then the warp that carries it out of the other, carried out by apply_plugin_warp in this step (or the motion call's).
// The skater's board on its own through the doorways (doorways::step_loose): off the board, dropped, rolling or falling
// loose. Its nine bodies moved and turned as a warp moves the skater's, whole, put out in front of the way out's surface by
// 5 cm and above the ground found in front of it, their velocities given what the crossing adds; the board object's own
// kept places and speeds and the forces queued on its bodies go with them, as they do with a board carried off the board
// by the skater's warp. For 150 ms after, a body the game put back (one that jumped toward where it went in:
// doorways::loose::put_back) is put out again, and while none is the board is looked at for crossings as ever. Near the
// skater (doorways::loose::by_skater: under them on the board, in their hands, or by them where they lie) it is measured but
// not taken through: the skater's own warp may take it along. Gone in over an opening then, it goes through once it is
// away from them, unless their warp took it (doorways::Loose::by_skater and moved; a board carried with the skater is not
// moved twice). Near an end it is looked at every step, on the board too. `step_number`: the skater's physics steps so
// far (doorways::Loose).
constexpr ULONGLONG loose_settle_ms = 150;
void loose_board_step(std::uintptr_t core, std::uint64_t step_number) noexcept {
    static struct {
        std::uintptr_t core{};
        ULONGLONG at_ms{}, until{};
        std::array<std::uintptr_t, 9> at{};
        std::array<Vec, 9> was{}, now{}, speed{}, last{}; // (last: each body where it was when last dealt with)
        std::array<std::uint64_t, 9> last_step{};          // (the step `last` was taken at)
        std::array<float, 9> turn{};
        Vec from{}, to{}, lift{};
    } settle;
    static ULONGLONG look_after{}; // (on the board at the last look: not looked at again before this)
    static auto* kept = new PluginWarp; // (the board object's kept places and speeds: this thread's alone)
    static std::uint32_t warps_seen{};
    static bool warped_since{}; // (a warp of the skater's that took the board along, since the board was last measured)
    if (const auto warps = plugin_warp().board_taken.load(std::memory_order_acquire); warps != warps_seen) warps_seen = warps, warped_since = true;
    const auto now_ms = GetTickCount64();
    if (now_ms < look_after && !settle.until && !doorways::wanted()) return;
    auto& p = push_speed();
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
    SourceBusyScope scope{state.busy};
    try {
        const auto bodies = debug_noclip_bodies(state.trial.base, p.client, p.entity);
        const bool on_board = bodies.core == core && !bodies.offboard;
        if (bodies.core != core || on_board) {
            settle.until = 0;
            look_after = now_ms + 100;
            // (On the board near an end: measured all the same, so it is known where it was when the skater leaves it.)
            if (!on_board || !doorways::wanted()) return;
        }
        SourceReader reader;
        if (reader.value<std::uint8_t>(p.entity, addr::rigid_bodies::entity_teleport) != 0) return;
        if (settle.until && now_ms >= settle.until) settle.until = 0;
        if (settle.until && settle.core == core) {
            // (A body that jumped toward where it went in since it was last dealt with, doorways::loose::put_back; one with
            // a pose write still waiting, or its rows not read, is left for the next look, from where it was before, so it
            // still counts as having jumped then: taken as dealt with, it was left at the way in. Moved again from where
            // it is now, turned again, its speed given back unless a velocity write is waiting. Its speed: as given, and
            // what gravity may have added since.)
            const float elapsed = static_cast<float>(now_ms - settle.at_ms) / 1000.0f;
            const float step_length = physics_step_length_or_longest(bodies.context);
            bool put = false;
            for (std::size_t i = 0; i < 9; ++i) {
                if (settle.at[i] != bodies.parts[i]) { settle.until = 0; return; }
                const auto at = reader.value<Vec>(bodies.parts[i], wf::body_place);
                if (!kept_place::finite(at)) continue;
                const auto& sv = settle.speed[i];
                const float speed = std::sqrt(sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2]) + 9.81f * air_pull() * elapsed;
                const auto taken = settle.last_step[i];
                const auto steps = step_number > taken && taken ? std::min<std::uint64_t>(step_number - taken, 30) : 1;
                if (!doorways::loose::put_back(settle.last[i], at, settle.was[i], settle.now[i], speed, step_length * static_cast<float>(steps))) {
                    settle.last[i] = at, settle.last_step[i] = step_number;
                    continue;
                }
                const auto flags = reader.value<std::uint32_t>(bodies.parts[i], wf::body_flags);
                if (flags & wf::body_flag_pose) continue;
                std::array<Vec, 3> rows{};
                bool ok = true;
                for (std::size_t r = 0; r < 3; ++r) ok = ok && memory::peek(bodies.parts[i] + wf::body_rows + r * 0x10, rows[r]) && unit_row(rows[r]);
                if (!ok) continue;
                for (std::size_t r = 0; r < 3; ++r) body_write(bodies.parts[i] + wf::body_rows + r * 0x10, turned(settle.turn, rows[r]));
                Vec again = settle.now[i];
                if (apart(at, settle.was[i]) < 30.0f) {
                    const auto q = warped(settle.turn, settle.from, settle.to, at);
                    again = {q[0] + settle.lift[0], q[1] + settle.lift[1], q[2] + settle.lift[2]};
                }
                body_write(bodies.parts[i] + wf::body_place, again);
                std::uint32_t written = flags | wf::body_flag_pose;
                if (!(flags & wf::body_flag_velocity)) {
                    body_write(bodies.parts[i] + wf::body_velocity, settle.speed[i]);
                    written |= wf::body_flag_velocity;
                }
                body_write(bodies.parts[i] + wf::body_flags, written);
                settle.last[i] = again, settle.last_step[i] = step_number, put = true;
            }
            // (Nothing put back: looked at for crossings as ever. Not looked at then, a board back at the way in within
            // the 150 ms went through it unseen.)
            if (put) return;
        }
        std::array<WarpBody, 9> list{};
        const auto first = reader.value<Vec>(bodies.parts[0], wf::body_place);
        Vec centre{}, velocity{};
        for (std::size_t i = 0; i < 9; ++i) {
            if (warp_read(reader, bodies.parts[i], first, list[i])) return;
            for (std::size_t a = 0; a < 3; ++a) centre[a] += list[i].position[a] / 9.0f, velocity[a] += list[i].velocity[a] / 9.0f;
        }
        const auto hips = reader.value<Vec>(bodies.parts[31], wf::body_place);
        reader.verify();
        if (!on_board && !kept_place::finite(hips)) return;
        const bool by_skater = on_board || doorways::loose::by_skater(centre, hips);
        doorways::LooseCrossing c;
        if (!doorways::step_loose(doorways::Loose{centre, velocity, physics_step_length(bodies.context), step_number, std::exchange(warped_since, false), by_skater}, c))
            return;
        // The board object's kept places and speeds, read before anything is written (find_kept, off the board as with a
        // board carried along: the board object's alone).
        kept->turn = c.turn, kept->from = c.from, kept->to = c.to;
        kept->cached_count = kept->facing_count = kept->kept_speed_count = 0;
        std::uintptr_t contact{}, board_object{}, board_parts{};
        if (memory::peek(core + wf::core_contact, contact) && contact && !(contact & 7) && memory::peek(contact + wf::contact_board, board_object) &&
            board_object && !(board_object & 7) && memory::peek(board_object + addr::skater_state::physics_bodies_offset, board_parts)) {
            std::array<std::uintptr_t, static_cast<std::size_t>(wf::Held::count)> objects{};
            objects[static_cast<std::size_t>(wf::Held::board)] = board_object;
            find_kept(*kept, objects, centre, list[0].velocity, {{{board_parts, board_parts + 9 * wf::body_size}, {}, {}}});
        }
        // Out in front of the way out's surface by 5 cm, and above the ground in front of a wall's way out by as much,
        // whole: by at most 1.5 m each.
        float out = 0.0f, up = 0.0f;
        for (const auto& b : list) {
            const auto q = warped(c.turn, c.from, c.to, b.position);
            out = std::max(out, 0.05f - ((q[0] - c.out_point[0]) * c.out_normal[0] + (q[1] - c.out_point[1]) * c.out_normal[1] + (q[2] - c.out_point[2]) * c.out_normal[2]));
            if (c.ground) up = std::max(up, c.ground_y + 0.05f - q[1]);
        }
        out = std::isfinite(out) ? std::min(out, 1.5f) : 0.0f;
        up = std::isfinite(up) ? std::min(up, 1.5f) : 0.0f;
        const Vec lift{c.out_normal[0] * out, c.out_normal[1] * out + up, c.out_normal[2] * out};
        const auto placed = [&](const Vec& place) {
            const auto q = warped(c.turn, c.from, c.to, place);
            return Vec{q[0] + lift[0], q[1] + lift[1], q[2] + lift[2]};
        };
        doorways::loose_placed(placed(centre));
        settle.core = core, settle.at_ms = now_ms, settle.until = now_ms + loose_settle_ms;
        settle.turn = c.turn, settle.from = c.from, settle.to = c.to, settle.lift = lift;
        for (std::size_t i = 0; i < 9; ++i) {
            const auto& b = list[i];
            const auto q = placed(b.position);
            const auto v = turned(c.turn, b.velocity);
            const float spin = std::sqrt(b.spin[0] * b.spin[0] + b.spin[1] * b.spin[1] + b.spin[2] * b.spin[2]);
            const bool spin_turned = b.spin_valid && spin > 0.5f && spin < 60.0f;
            try {
                for (std::size_t r = 0; r < 3; ++r) body_write(b.at + wf::body_rows + r * 0x10, turned(c.turn, b.rows[r]));
                body_write(b.at + wf::body_place, q);
                body_write(b.at + wf::body_velocity, Vec{v[0] + c.added[0], v[1] + c.added[1], v[2] + c.added[2]});
                if (spin_turned) body_write(b.at + wf::body_spin, turned(c.turn, b.spin));
                body_write(b.at + wf::body_flags, b.flags | wf::body_flag_pose | wf::body_flag_velocity | (spin_turned ? wf::body_flag_spin : 0u));
            } catch (...) {}
            settle.at[i] = b.at, settle.was[i] = b.position, settle.now[i] = settle.last[i] = q, settle.last_step[i] = step_number;
            settle.speed[i] = {v[0] + c.added[0], v[1] + c.added[1], v[2] + c.added[2]};
        }
        move_cached_places(*kept, 0, lift);
        for (std::size_t i = 0; i < kept->kept_speed_count; ++i) {
            const auto at = kept->kept_speeds[i];
            Vec v{};
            if (!memory::peek(at, v) || !speed_like(v, list[0].velocity) || !source_writable(at, sizeof(v))) continue;
            const Vec turned_v = turned(c.turn, v);
            const Vec out_v{turned_v[0] + c.added[0], turned_v[1] + c.added[1], turned_v[2] + c.added[2]};
            (void)copy_to(at, out_v.data(), sizeof(out_v));
        }
        (void)turn_board_forces(core, bodies.parts.data(), 9, c.turn, centre, placed);
    } catch (...) {
    }
}
// The local skater's core as the trainer's skater gives it now (0, not read): for a core learned before a map load or a
// respawn, which no longer steps.
std::uintptr_t local_skater_core() noexcept {
    auto& p = push_speed();
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return 0;
    SourceBusyScope scope{state.busy};
    try {
        return debug_noclip_bodies(state.trial.base, p.client, p.entity).core;
    } catch (...) {
        return 0;
    }
}
void doorway_step(std::uintptr_t core) noexcept {
    auto& p = push_speed();
    if (GetTickCount64() >= p.expires.load(std::memory_order_acquire)) return;
    auto& w = plugin_warp();
    // (The local skater's core, once its bodies were read here: from then on the bookkeeping below is that skater's
    // alone, never touched by another skater's physics step running at the same time. Until the first, every core's
    // step does it: none is known yet.)
    static std::atomic<std::uintptr_t> local_core{};
    const auto known_core = local_core.load(std::memory_order_acquire);
    // The crossing's own warp refused since the last step: the skater is still where it went in, so the doorways may
    // take it through again. (Only its own: one warp waits at a time, so a refusal while it waits is its; a warp carried
    // out since is done with. Another plugin's refused warp is none of the doorways'.)
    // (Atomics: until the local core is known, the steps of every skater's core, which may run at the same time, come
    // here.)
    static std::atomic<std::uint32_t> refusals_seen{w.refused.load(std::memory_order_relaxed)};
    static std::atomic<bool> own_waiting{false};
    static std::atomic<std::uint32_t> own_done{0};
    // The local skater's physics steps, every one, looked at or not (doorways::Skater::step_number).
    static std::atomic<std::uint64_t> steps{0};
    // (Another core: its bodies are read below, and if it is the local skater's now, it is known from then on.)
    if (!known_core || known_core == core) {
        steps.fetch_add(1, std::memory_order_relaxed);
        if (own_waiting.load(std::memory_order_relaxed) && w.done.load(std::memory_order_acquire) != own_done.load(std::memory_order_relaxed))
            own_waiting.store(false, std::memory_order_relaxed);
        if (const auto refusals = w.refused.load(std::memory_order_acquire); refusals != refusals_seen.exchange(refusals, std::memory_order_relaxed)) {
            if (own_waiting.exchange(false, std::memory_order_relaxed)) doorways::refused("the warp was refused");
        }
    }
    if (w.pending.load(std::memory_order_acquire)) return;
    // (Nor in the first steps after a warp, while the game may still move the bodies back and forth: no speed is
    // measured across the move, and nothing goes through again on such a jump.)
    if (w.settle_left.load(std::memory_order_acquire) > settle_steps - 6) return;
    // (A core learned before is no one's now, after a map load or a respawn: looked for again from any skater's step, at
    // most once a second, so the loose board below is looked at before the skater comes near an end.)
    static std::atomic<ULONGLONG> core_checked{0};
    if (known_core && known_core != core) {
        const auto now = GetTickCount64();
        auto checked = core_checked.load(std::memory_order_relaxed);
        if (now - checked >= 1000 && core_checked.compare_exchange_strong(checked, now, std::memory_order_relaxed))
            if (const auto local = local_skater_core(); local && local != known_core) local_core.store(local, std::memory_order_release);
    }
    // (The skater's board, off it and away from them, goes through on its own: looked at whether the skater is near an end
    // or not. Only the local skater's, once known.)
    if (known_core == core) loose_board_step(core, steps.load(std::memory_order_relaxed));
    // (Far from both ends lately: nothing of the skater is read until it could be near one.)
    if (!doorways::wanted()) return;
    doorways::Skater skater;
    std::array<float, 3>& root = skater.root;
    // Its bodies' velocities, every step looked at (the doorways take their mean for the skater's speed).
    std::array<std::array<float, 3>, 32> velocities{};
    std::size_t velocity_count = 0;
    // Where the skater's bodies are, so the way out puts all of it out (off the board, the skeleton's alone: a board
    // lying by is left behind, and one held is at the hands).
    std::array<std::array<float, 3>, 32> places{};
    std::size_t place_count = 0;
    {
        SourceLastError error;
        auto& state = source_state();
        if (!state.initialized.load(std::memory_order_acquire) || state.busy.test_and_set(std::memory_order_acquire)) return;
        SourceBusyScope scope{state.busy};
        try {
            const auto bodies = debug_noclip_bodies(state.trial.base, p.client, p.entity);
            if (std::uintptr_t query{}; bodies.rig_wrapper && memory::peek(bodies.rig_wrapper + addr::offboard_flight::rig_ray_query, query))
                skater.ray_query = query;
            if (bodies.core != core) return;
            if (known_core != core) local_core.store(core, std::memory_order_release);
            SourceReader reader;
            if (reader.value<std::uint8_t>(p.entity, addr::rigid_bodies::entity_teleport) != 0) return; // (the game's own teleport under way)
            root = bodies.root, skater.on_board = !bodies.offboard;
            skater.step_seconds = physics_step_length(bodies.context);
            skater.step_number = steps.load(std::memory_order_relaxed);
            // On the ground, and off the board a ragdoll: on the board by the physics state (its air states), off it by
            // the offboard state's flags (skater_physics' read_offboard). Not known: in the air, not a ragdoll.
            {
                namespace st = addr::skater_state;
                std::uint32_t physics_state{};
                std::uintptr_t trick_state{}, offboard{};
                std::uint8_t ragdoll{}, in_the_air{1};
                const bool state_known = memory::peek(bodies.context + st::physics_state_offset, physics_state);
                if (!bodies.offboard) {
                    // (A footplant or a boneless falls while its foot is off the ground.)
                    const auto plant = plant_record::of(core, bodies.context);
                    skater.grounded = plant.block ? plant.planted
                                                  : state_known && std::find(st::board_air_states.begin(), st::board_air_states.end(), physics_state) == st::board_air_states.end();
                    // (What its flight falls with, which may be the trainer's: in Known Air, and in the physics air state
                    // through a trick. Else not known: the world's.)
                    std::uintptr_t flying{}, air{};
                    std::uint8_t flies{};
                    float down{};
                    if (const auto flight = read_flight(core); flight.known) down = known_air_gravity(flight.gravity[1]);
                    else if (memory::peek(core + wf::core_state_now, flying) && memory::peek(core + wf::core_air, air) && air && flying == air &&
                             memory::peek(air + wf::air_flies, flies) && flies && !memory::peek(air + wf::air_gravity + 4, down)) down = 0;
                    if (plausible_gravity(down)) skater.gravity = -down;
                } else if (memory::peek(core + st::trick_state_offset, trick_state) && memory::peek(trick_state + st::offboard_state_offset, offboard) &&
                           memory::peek(offboard + st::ragdoll_offset, ragdoll) && memory::peek(offboard + st::in_the_air_offset, in_the_air)) {
                    skater.ragdoll = ragdoll != 0;
                    skater.grounded = in_the_air == 0 && ragdoll == 0;
                }
            }
            const auto finite = [](const std::array<float, 3>& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); };
            // The point that goes through, on the board and off it: the skeleton's pelvis (skater_body.h's hips: body 23 of
            // the skeleton, 31 here), the body's centre. In a bail or a fall the game leaves its own place behind while the
            // body falls (a bail fell through a floor's opening and out of the world, and no crossing was seen), and on the
            // board a skater diving or flipped is not over its root.
            {
                const auto hips = reader.value<std::array<float, 3>>(bodies.parts[31], wf::body_place);
                skater.centre = hips;
                skater.centre_known = finite(hips) && apart(hips, bodies.root) < 30.0f;
            }
            const auto centre = skater.centre_known ? skater.centre : std::array<float, 3>{root[0], root[1] + 0.9f, root[2]};
            // (Places read only while an opening is near: the step takes no bodies otherwise.)
            const bool wanted = doorways::bodies_wanted(centre);
            for (std::size_t i = bodies.offboard ? 9 : 0; i < bodies.parts.size(); ++i) {
                if (const auto v = reader.value<std::array<float, 3>>(bodies.parts[i], wf::body_velocity); finite(v) && velocity_count < velocities.size())
                    velocities[velocity_count++] = v;
                if (!wanted) continue;
                const auto at = reader.value<std::array<float, 3>>(bodies.parts[i], wf::body_place);
                if (!finite(at) || !(apart(at, centre) < 4.0f)) continue;
                if (place_count < places.size()) places[place_count++] = at;
            }
            // Off the board, the way it faces along the ground: square to the line from its right thigh to its left
            // (skater_body.h's right_upleg and left_upleg: 30 and 26 here), as carry.cpp's body_facing. (On the board, or in
            // a ragdoll, the skater is turned whole and its facing is not asked.)
            if (wanted && bodies.offboard) {
                const auto left = reader.value<std::array<float, 3>>(bodies.parts[26], wf::body_place), right = reader.value<std::array<float, 3>>(bodies.parts[30], wf::body_place);
                if (finite(left) && finite(right)) skater.facing = {-(left[2] - right[2]), 0.0f, left[0] - right[0]};
            }
        } catch (...) {
            return;
        }
    }
    doorways::Crossing crossing;
    skater.bodies = std::span<const std::array<float, 3>>(places.data(), place_count);
    skater.velocities = std::span<const std::array<float, 3>>(velocities.data(), velocity_count);
    if (!doorways::step(skater, crossing)) return;
    // (Read before the warp is asked: one carried out before the line after it is still told from this count.)
    const auto done_before = w.done.load(std::memory_order_acquire);
    WarpClear clear{crossing.clear_point, crossing.clear_normal, crossing.clear_ground, crossing.clear_ground_y};
    if (const char* why = dingosdk::set_plugin_warp(crossing.turn, crossing.from, crossing.to, crossing.bail_grace_ms, crossing.level_half_life,
                                                    crossing.airborne, nullptr, crossing.clear ? &clear : nullptr)) {
        doorways::refused(why);
        return;
    }
    own_done.store(done_before, std::memory_order_relaxed);
    own_waiting.store(true, std::memory_order_relaxed);
    // (Held on foot for the first steps after the warp, while the game may move the skeleton back and forth: its on-foot
    // state took the jump for a speed, up to 180 m/s, and the skater bailed. An exact crossing's on the board or in a
    // ragdoll is added to each body's own, turned with it, and not held.)
    if (crossing.set_velocity)
        dingosdk::set_plugin_velocity(crossing.velocity, crossing.add_velocity, crossing.add_velocity ? 0 : 6, nullptr, crossing.hold_level);
}
// The board's nine bodies' mean velocity and its height, for hold_warp_speed. False when not those the warp moved.
bool board_motion(const PluginWarp& w, Vec& velocity, float& height) noexcept {
    velocity = {};
    for (std::size_t i = 0; i < 9; ++i) {
        std::uintptr_t owner{};
        Vec v{};
        if (!memory::peek(w.settle_at[i] + wf::body_owner, owner) || owner != w.settle_owner[i] || !memory::peek(w.settle_at[i] + wf::body_velocity, v) ||
            !kept_place::finite(v))
            return false;
        for (std::size_t a = 0; a < 3; ++a) velocity[a] += v[a] / 9.0f;
    }
    Vec at{};
    if (!memory::peek(w.settle_at[0] + wf::body_place, at) || !kept_place::finite(at)) return false;
    height = at[1];
    return true;
}
// (On the board, riding or in the air, the first 15 steps after a warp, a quarter of a second.) What the game made of the board's speed since
// the last step ended, held to what it can have gained (warp_speed.h): looked at as a step begins (`begins`), before the
// game reads it, and kept as it ends, so that a speed given by ReSkate or a plugin in the step is not held.
void hold_warp_speed(std::uintptr_t core, bool begins) noexcept {
    auto& w = plugin_warp();
    if (core != w.settle_core.load(std::memory_order_acquire)) return;
    std::unique_lock lock(w.mutex, std::try_to_lock);
    if (!lock || w.settle_offboard || w.settle_count < 9) return;
    const auto done = w.done.load(std::memory_order_relaxed);
    if (begins ? done != w.speed_warp || !w.speed_steps : false) return;
    if (!begins) {
        if (done != w.speed_warp) w.speed_warp = done, w.speed_steps = 15;
        else if (!w.speed_steps || !--w.speed_steps) return;
    }
    Vec velocity{};
    float height{};
    if (!board_motion(w, velocity, height)) { w.speed_steps = 0; return; }
    if (!begins) { w.speed_was = velocity, w.speed_height = height; return; }
    std::uint32_t physics{};
    if (!memory::peek(w.settle_context + addr::skater_state::physics_state_offset, physics) || physics < 100 || physics >= 300) return;
    const float by = warp_speed::held(w.speed_was, velocity, w.speed_height - height);
    if (!(by < 1.0f)) return;
    try {
        for (std::size_t i = 0; i < 9; ++i) {
            Vec v{};
            std::uint32_t flags{};
            if (!memory::peek(w.settle_at[i] + wf::body_velocity, v) || !memory::peek(w.settle_at[i] + wf::body_flags, flags)) continue;
            v[0] += velocity[0] * (by - 1.0f), v[2] += velocity[2] * (by - 1.0f); // (of them all alike: its spin is left)
            body_write(w.settle_at[i] + wf::body_velocity, v);
            body_write(w.settle_at[i] + wf::body_flags, flags | wf::body_flag_velocity);
        }
        static std::atomic<unsigned> said{};
        if (said.fetch_add(1, std::memory_order_relaxed) < 12)
            logging::log(logging::Level::info, logging::Channel::skater, "Skater: after a warp the board went from {:.1f} to {:.1f} m/s in a step: held to {:.1f}.",
                         kept_place::length(w.speed_was), std::hypot(velocity[0], velocity[2]), std::hypot(velocity[0], velocity[2]) * by);
    } catch (...) {}
}
void noclip_physics_update(std::uintptr_t core) {
    const auto original = source_state().velocity_update_original.load(std::memory_order_acquire);
    hold_warp_speed(core, true);
    if (original) original(core);
    noclip_apply_velocity(core);
    trainer_apply_jump_scale(core);
    if (const auto callback = physics_step_callback.load(std::memory_order_acquire)) callback(core);
    trainer_push_speed(core);
    apply_push_velocity(core);
    // (A velocity asked with a warp waits for it: given first, at the old place, the warp would turn it a second time.)
    if (!client_source::detail::plugin_warp().pending.load(std::memory_order_acquire)) apply_plugin_velocity(core);
    settle_plugin_warp(core);
    level_plugin_warp(core);
    if (doorways::active()) doorway_step(core);
    apply_plugin_warp(core);
    trainer_pump_power(core);
    trainer_air_gravity(core);
    trainer_revert_boost(core);
    trainer_transition(core);
    hold_warp_speed(core, false);
}
bool noclip_motion_target(std::uintptr_t rig, std::uintptr_t context,
    const std::array<float,16>* supplied, std::array<float,16>& target) noexcept {
    if(competition_stock_physics())return false;
    SourceLastError error;
    auto& state = source_state();
    if (!state.initialized.load(std::memory_order_acquire) || !state.velocity_guard_active.load(std::memory_order_acquire) ||
        state.busy.test_and_set(std::memory_order_acquire)) return false;
    SourceBusyScope scope{state.busy};
    auto& debug = state.trial.debug;
    auto& boost = debug.offboard_up_velocity;
    if (!debug.noclip && boost.valid && boost.applied) {
        try {
            SourceReader reader;
            if (reader.pointer(boost.core, 0x438) != rig || reader.pointer(boost.core, 0x3c0) != context)
                return false;
            if (GetTickCount64() >= boost.expires) return false;
            const auto bodies = debug_noclip_bodies(state.trial.base, boost.client, boost.entity);
            source_require(bodies.core == boost.core && bodies.rig_wrapper == rig && bodies.context == context,
                "Off-board boost skater changed.");
            source_require(!debug.park_editor && reader.value<std::uint8_t>(boost.entity, 0x7e0) == 0,
                "Off-board boost interrupted by editing or teleporting.");
            source_require(reader.raw(reinterpret_cast<std::uintptr_t>(supplied), target.data(), sizeof(target)) &&
                valid_flight_transform(target), "Invalid off-board motion target.");
            // Native off-board movement drives the skeleton toward this target.
            // Body velocity alone is undone by that drive on the same step.
            // Lead only Y for the launch; keep native X/Z, rotation and collision flags.
            target[13] = std::max(target[13], bodies.root[1] + boost.velocity[1] * bodies.seconds);
            source_require(valid_flight_transform(target), "Off-board boost target is out of bounds.");
            reader.verify();
            if (bodies.offboard)
                source_require(ensure_offboard_up_velocity(state.trial.base, bodies.core, context, rig, boost.velocity[1]),
                    "Off-board boost motion ownership changed.");
            return bodies.seconds > 0;
        } catch (const SourceGuard& issue) { debug.status = issue.message; }
          catch (...) { debug.status = "Off-board boost motion failed."; }
        boost.valid = false;
        state.offboard_boost_core.store(0, std::memory_order_release);
        return false;
    }
    const auto& request = debug.noclip_velocity;
    if (!debug.noclip || !request.valid) return false;
    try {
        SourceReader reader;
        // Foreign native calls forward without altering the local flight session.
        if (reader.pointer(request.core, 0x438) != rig || reader.pointer(request.core, 0x3c0) != context) return false;
        if (GetTickCount64() >= request.expires) { debug_stop_noclip(debug); debug.status = "Flight input timed out."; return false; }
        const auto bodies = debug_noclip_bodies(state.trial.base, request.client, request.entity);
        source_require(bodies.core == request.core && bodies.rig_wrapper == rig && bodies.context == context,
            "Skater motion changed; flight stopped.");
        if (!bodies.offboard || bodies.seconds == 0) return false;
        source_require(reader.value<std::uint8_t>(request.entity, 0x7e0) == 0, "A teleport started; flight stopped.");
        std::array<float,16> previous{};
        source_require(reader.raw(reinterpret_cast<std::uintptr_t>(supplied), target.data(), sizeof(target)) &&
            reader.raw(rig + 0x4720, previous.data(), sizeof(previous)) &&
            valid_flight_transform(target) && valid_flight_transform(previous), "Invalid skater motion target.");
        // The new build moved the simulation counter to +180. +170 now holds
        // state flags and can stay constant, suppressing every subsequent move.
        (void)reader.value<std::uint32_t>(request.core, 0x180);
        // Lead the skater's current root by one step instead of integrating the
        // previous target. The native drive is a spring toward this target: a
        // free-running target stretched it without bound at high speed (the
        // skater outran the camera) and the ragdoll snapped back on release.
        // Anchoring to the root bounds the stretch to one step and leaves no
        // stored energy when the input stops.
        const auto wanted = flown_velocity(request.velocity);
        for (std::size_t i = 0; i < 3; ++i) {
            source_require(std::isfinite(wanted[i]) && std::abs(wanted[i]) <= 6000, "Invalid flight input.");
            source_require(std::isfinite(bodies.root[i]) && std::abs(bodies.root[i]) <= 1000000, "Invalid skater root position.");
            target[12+i] = bodies.root[i] + wanted[i] * bodies.seconds;
        }
        source_require(valid_flight_transform(target), "Flight motion target is out of bounds.");
        reader.verify();
        source_require(set_offboard_velocity(state.trial.base, bodies.core, context, rig, wanted),
            "Off-board flight velocity ownership changed; flight stopped.");
        ++debug.noclip_motion_updates;
        return true;
    } catch (const SourceGuard& issue) { debug_stop_noclip(debug); debug.status = issue.message; }
      catch (...) { debug_stop_noclip(debug); debug.status = "Flight stopped after a motion error."; }
    return false;
}
void noclip_skater_motion(std::uintptr_t rig, std::uintptr_t context,
    const std::array<float,16>* supplied, std::uint8_t flags) {
    const auto original = source_state().motion_original.load(std::memory_order_acquire);
    alignas(16) std::array<float,16> target{};
    // ReSkate's own flight and boost choose first; a plugin's follow fills the target only when they
    // do not, and costs every other rig a few relaxed atomics (note_motion_call, the warp waiting).
    const std::array<float,16>* motion = supplied;
    note_motion_call(rig);
    // (A plugin's warp waiting is carried out here, before the target is passed on: see apply_plugin_warp.)
    if (plugin_warp().pending.load(std::memory_order_relaxed)) {
        std::uintptr_t core{};
        if (memory::peek(rig + addr::rigid_bodies::rig_core, core) && core) apply_plugin_warp(core, true);
    }
    if (noclip_motion_target(rig, context, supplied, target)) motion = &target;
    else if (rig == plugin_warp().motion_rig.load(std::memory_order_relaxed) && warp_motion_target(rig, supplied, target)) motion = &target;
    else if (rig == owned_bodies::followed_rig.load(std::memory_order_relaxed) &&
        owned_bodies::follow_target(rig, context, supplied, target)) motion = &target;
    if (original) original(rig, context, motion, flags);
    if (source_state().offboard_boost_core.load(std::memory_order_acquire)) {
        std::uintptr_t core{};
        if (memory::peek(rig + addr::rigid_bodies::rig_core, core) &&
            core == source_state().offboard_boost_core.load(std::memory_order_acquire))
            noclip_apply_velocity(core);
    }
}
}
}

namespace dingosdk {
using namespace client_source::detail;

bool queue_skater_push_velocity(std::uintptr_t client,std::uintptr_t entity,const std::array<float,3>& velocity) noexcept {
    try {
        auto& state=source_state();auto& request=push_velocity();
        if(!competition_stock_physics() || !start_client_noclip_velocity(state.trial.base) ||
            !skater_push::valid(velocity))return false;
        if(state.busy.test_and_set(std::memory_order_acquire))return false;
        SourceBusyScope scope{state.busy};
        if(request.pending.load(std::memory_order_acquire)) {
            if(skater_push::holding() && velocity==std::array<float,3>{} &&
               request.velocity==velocity && request.client==client && request.entity==entity) {
                request.expires=GetTickCount64()+500;return true;
            }
            if(GetTickCount64()<request.expires)return false;
            request.pending.store(false,std::memory_order_release);
        }
        const auto bodies=debug_noclip_bodies(state.trial.base,client,entity);if(bodies.offboard)return false;
        request.client=client;request.entity=entity;request.core=bodies.core;request.velocity=velocity;request.expires=GetTickCount64()+500;
        request.pending.store(true,std::memory_order_release);return true;
    }catch(...){return false;}
}
void set_physics_step_callback(void (*callback)(std::uintptr_t) noexcept) noexcept { physics_step_callback.store(callback, std::memory_order_release); }
bool queue_jump_scale(std::uintptr_t client, std::uintptr_t entity, float factor) noexcept {
    SourceLastError error;
    try {
        auto& state = source_state();
        auto& j = jump_scale();
        // A follow sets the skater's motion each step, so a jump scale would fight it.
        if (!state.initialized.load(std::memory_order_acquire) || !state.velocity_guard_active.load(std::memory_order_acquire) ||
            !std::isfinite(factor) || factor <= 0 || factor > 20 || j.pending.load(std::memory_order_acquire) ||
            owned_bodies::following()) return false;
        const auto bodies = debug_noclip_bodies(state.trial.base, client, entity);
        j.client = client;
        j.entity = entity;
        j.core = bodies.core;
        j.factor = factor;
        j.expires = GetTickCount64() + 150;
        j.outcome.store(0);
        j.pending.store(true, std::memory_order_release);
        return true;
    } catch (...) { return false; }
}
std::uint64_t set_plugin_velocity(const std::array<float, 3>& velocity, bool add, std::uint32_t hold_off_board, const std::array<float, 3>* spin,
                                  bool hold_level) noexcept {
    using namespace client_source::detail;
    // (Not a velocity, not a spin: nothing is asked. Written, it would be refused by every step until it ran out.)
    for (std::size_t a = 0; a < 3; ++a)
        if (!(std::abs(velocity[a]) <= plugin_velocity_most) || (spin && !(std::abs((*spin)[a]) <= plugin_spin_most))) return 0;
    auto& v = plugin_velocity();
    std::lock_guard lock(v.mutex);
    // (Two added before one physics step add up: the second used to replace the first, unsaid. A spin waiting with the
    // first stays.)
    const bool adds_up = add && v.add && v.pending.load(std::memory_order_acquire) && GetTickCount64() < v.expires;
    if (adds_up) for (std::size_t a = 0; a < 3; ++a) v.velocity[a] = std::clamp(v.velocity[a] + velocity[a], -plugin_velocity_most, plugin_velocity_most);
    else v.velocity = velocity;
    if (spin) v.spin = *spin, v.spin_set = true;
    else if (!adds_up) v.spin_set = false;
    v.add = add;
    v.hold = add ? 0 : std::min<std::uint32_t>(hold_off_board, 30);
    v.hold_level = hold_level;
    // (A warp past its time, no physics step having taken it, waits for nothing: the velocity is not its.)
    const auto& warp = plugin_warp();
    const bool warp_waits = warp.pending.load(std::memory_order_acquire) && GetTickCount64() < warp.waits_until.load(std::memory_order_relaxed);
    v.with_warp = warp_waits || (adds_up && v.with_warp);
    v.expires = GetTickCount64() + 500;
    v.pending.store(true, std::memory_order_release);
    return ++v.sequence;
}
void cancel_plugin_warp(std::uint64_t sequence) noexcept {
    using namespace client_source::detail;
    auto& w = plugin_warp();
    std::lock_guard lock(w.mutex);
    if (!sequence || w.sequence != sequence || !w.pending.load(std::memory_order_acquire)) return;
    // (As a refusal: what waits on it, a camera's carry and the doorways, lets go of it, and a velocity asked with it
    // is not given at the way in.)
    w.reason.store(warp_cancelled, std::memory_order_relaxed);
    w.refusal.store(warp_cancelled, std::memory_order_relaxed);
    w.refused.fetch_add(1, std::memory_order_relaxed);
    w.pending.store(false, std::memory_order_release);
    auto& v = plugin_velocity();
    std::lock_guard velocity_lock(v.mutex);
    if (v.with_warp) {
        v.spin_set = false;
        v.hold = 0;
        v.pending.store(false, std::memory_order_release);
    }
}
void cancel_plugin_velocity(std::uint64_t sequence) noexcept {
    using namespace client_source::detail;
    auto& v = plugin_velocity();
    std::lock_guard lock(v.mutex);
    if (!sequence || v.sequence != sequence) return;
    v.hold = 0;
    v.spin_set = false;
    v.pending.store(false, std::memory_order_release);
}
const char* set_plugin_warp(const std::array<float, 9>& turn, const std::array<float, 3>& from, const std::array<float, 3>& to,
                            std::uint32_t grace_ms, float level_half_life, bool airborne, std::uint64_t* sequence,
                            const WarpClear* clear) noexcept {
    // A proper rotation: rows of length one, at right angles, right-handed (no mirror).
    const auto row = [&](std::size_t r) { return std::array<float, 3>{turn[r * 3], turn[r * 3 + 1], turn[r * 3 + 2]}; };
    const auto dot3 = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const auto x = row(0), y = row(1), z = row(2);
    const std::array<float, 3> xy{x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    if (!(std::abs(dot3(x, x) - 1) < 1e-3f && std::abs(dot3(y, y) - 1) < 1e-3f && std::abs(dot3(z, z) - 1) < 1e-3f &&
          std::abs(dot3(x, y)) < 1e-3f && std::abs(dot3(y, z)) < 1e-3f && std::abs(dot3(x, z)) < 1e-3f && dot3(xy, z) > 0.999f))
        return "a warp's turn is not a rotation";
    for (std::size_t a = 0; a < 3; ++a)
        if (!(std::abs(from[a]) <= 1e5f) || !(std::abs(to[a]) <= 1e5f)) return "a warp's from or to is not a place in the world";
    auto& w = client_source::detail::plugin_warp();
    std::lock_guard lock(w.mutex);
    if (w.pending.load(std::memory_order_acquire)) {
        if (GetTickCount64() < w.expires) return "a warp is still waiting"; // one at a time
        // (One past its time that no physics step took, the physics stopped meanwhile: refused as apply_plugin_warp
        // refuses it, a velocity waiting for it with it, before this one takes its place.)
        w.reason.store(warp_late, std::memory_order_relaxed);
        w.refusal.store(warp_late, std::memory_order_relaxed);
        w.refused.fetch_add(1, std::memory_order_relaxed);
        w.pending.store(false, std::memory_order_release);
        auto& waiting = client_source::detail::plugin_velocity();
        std::lock_guard waiting_lock(waiting.mutex);
        if (waiting.pending.load(std::memory_order_acquire) && waiting.with_warp) {
            waiting.spin_set = false;
            waiting.hold = 0;
            waiting.pending.store(false, std::memory_order_release);
        }
    }
    w.turn = turn;
    w.from = from;
    w.to = to;
    w.grace_ms = std::min<std::uint32_t>(grace_ms, 1000);
    w.level_half_life = std::isfinite(level_half_life) ? std::clamp(level_half_life, 0.0f, 1.0f) : 0.0f;
    w.airborne = airborne;
    // (A clear with a normal of length one and finite places only; else none.)
    w.clear = false;
    if (clear) {
        const auto& n = clear->normal;
        const float l = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
        bool finite = std::abs(l - 1.0f) < 1e-2f && std::isfinite(clear->ground_y);
        for (std::size_t a = 0; a < 3; ++a) finite = finite && std::abs(clear->point[a]) <= 1e5f;
        if (finite) w.clear = true, w.clear_of = *clear;
    }
    w.expires = GetTickCount64() + 250;
    w.waits_until.store(w.expires, std::memory_order_relaxed);
    w.deferred = 0;
    w.pending.store(true, std::memory_order_release);
    if (sequence) *sequence = ++w.sequence;
    else ++w.sequence;
    // (A velocity asked just before it, in the same tick, waits for it as one asked after it does.)
    auto& v = client_source::detail::plugin_velocity();
    std::lock_guard velocity_lock(v.mutex);
    if (v.pending.load(std::memory_order_acquire)) v.with_warp = true;
    return nullptr;
}
PluginWarpReport plugin_warp_report() noexcept {
    auto& w = client_source::detail::plugin_warp();
    PluginWarpReport r;
    r.done = w.done.load(std::memory_order_relaxed);
    r.refused = w.refused.load(std::memory_order_relaxed);
    r.reason = w.reason.load(std::memory_order_relaxed);
    r.refusal = w.refusal.load(std::memory_order_relaxed);
    r.refused_body = w.refused_body.load(std::memory_order_relaxed);
    r.refused_check = w.refused_check.load(std::memory_order_relaxed);
    r.pending = w.pending.load(std::memory_order_acquire);
    return r;
}
void set_plugin_flight(const std::array<float, 3>& velocity, bool on) noexcept {
    auto& f = client_source::detail::plugin_flight();
    f.x.store(velocity[0], std::memory_order_relaxed);
    f.y.store(velocity[1], std::memory_order_relaxed);
    f.z.store(velocity[2], std::memory_order_relaxed);
    f.expires.store(on ? GetTickCount64() + 300 : 0, std::memory_order_release);
}
void set_noclip_hold(bool held) noexcept { client_source::detail::noclip_hold_flag().store(held, std::memory_order_release); }
bool noclip_active() noexcept { return client_source::detail::source_state().trial.debug.noclip; }
bool client_motion_hook_active() noexcept {
    return client_source::detail::source_state().velocity_guard_active.load(std::memory_order_acquire);
}
bool client_motion_writers_idle() noexcept {
    if (client_source::detail::jump_scale().pending.load(std::memory_order_acquire)) return false;
    auto& v = client_source::detail::plugin_velocity();
    if (!v.pending.load(std::memory_order_acquire)) return true;
    // Never wait for the physics step that holds it: busy now is not idle.
    std::unique_lock lock(v.mutex, std::try_to_lock);
    if (!lock) return false;
    // One past its expiry is dropped by the next step without being written.
    return !v.pending.load(std::memory_order_acquire) || GetTickCount64() >= v.expires;
}
bool client_debug_motion_clear() noexcept {
    const auto& state = client_source::detail::source_state();
    const auto& debug = state.trial.debug;
    return !debug.noclip && !debug.park_editor && state.offboard_boost_core.load(std::memory_order_acquire) == 0;
}
void set_plugin_cruise(float speed, bool may_slow) noexcept {
    auto& p = push_speed();
    p.plugin.store(speed > 0 && speed <= 30 ? speed : 0.0f, std::memory_order_relaxed);
    p.plugin_slow.store(may_slow, std::memory_order_relaxed);
    p.plugin_expires.store(speed > 0 ? GetTickCount64() + 300 : 0, std::memory_order_release);
}
void set_push_speed(std::uintptr_t client, std::uintptr_t entity, float factor, float stock, float cruise) noexcept {
    auto& p = push_speed();
    p.client = client;
    p.entity = entity;
    p.cruise.store(cruise > 0 && cruise < 100 ? cruise : 0.0f, std::memory_order_relaxed);
    p.stock.store(stock > 1 && stock < 100 ? stock : 9.25f, std::memory_order_relaxed);
    p.factor.store(factor > 0.02f && factor <= 1.0e6f ? factor : 1.0f, std::memory_order_relaxed);
    p.expires.store(GetTickCount64() + 500, std::memory_order_release);
}
// (trainer_air_gravity, later in the step, writes it to a record made anew.)
float known_air_gravity(float written) noexcept {
    const auto& g = air_gravity();
    if (GetTickCount64() >= g.expires.load(std::memory_order_acquire)) return written;
    const float seen_to = g.flight.load(std::memory_order_relaxed);
    return seen_to < 0 ? seen_to : written;
}
void set_air_gravity(std::uintptr_t client, std::uintptr_t entity, float factor, float landing, float timing) noexcept {
    auto& g = air_gravity();
    g.landing.store(std::isfinite(landing) && landing >= air_gravity_least && landing <= air_gravity_most ? landing : 0.0f, std::memory_order_relaxed);
    g.timing.store(std::isfinite(timing) ? std::clamp(timing, 0.0f, 1.0f) : 0.0f, std::memory_order_relaxed);
    g.client.store(client, std::memory_order_relaxed);
    // (The skater gone, or another: no step of the old one's puts its rate or flight back.)
    if (g.entity.exchange(entity, std::memory_order_relaxed) != entity) {
        g.animation_rate.store(1.0f, std::memory_order_relaxed);
        g.flight.store(0.0f, std::memory_order_relaxed);
    }
    g.factor.store(std::isfinite(factor) && factor >= air_gravity_least && factor <= air_gravity_most ? factor : 1.0f, std::memory_order_relaxed);
    g.expires.store(GetTickCount64() + 500, std::memory_order_release);
}
float air_animation_rate() noexcept {
    auto& g = air_gravity();
    if (!(g.timing.load(std::memory_order_relaxed) > 0) || GetTickCount64() >= g.expires.load(std::memory_order_acquire)) return 1.0f;
    return g.animation_rate.load(std::memory_order_relaxed);
}
void set_pump_power(std::uintptr_t client, std::uintptr_t entity, float factor, bool pumping) noexcept {
    auto& p = pump_power();
    p.client = client;
    p.entity = entity;
    p.factor.store(factor >= 0 && factor <= 1.0e6f ? factor : 1.0f, std::memory_order_relaxed);
    p.pumping.store(pumping, std::memory_order_relaxed);
    p.expires.store(GetTickCount64() + 500, std::memory_order_release);
}
void set_revert_boost(std::uintptr_t client, std::uintptr_t entity, float strength, const RevertTuning &tuning) noexcept {
    auto& r = revert_boost();
    AcquireSRWLockExclusive(&r.report_lock);
    r.tuning = tuning;
    ReleaseSRWLockExclusive(&r.report_lock);
    r.client = client;
    r.entity = entity;
    r.strength.store(std::isfinite(strength) && strength > 0 ? std::min(strength, 1000.0f) : 0.0f, std::memory_order_relaxed);
    r.expires.store(GetTickCount64() + 500, std::memory_order_release);
}
void set_transition_assist(std::uintptr_t client, std::uintptr_t entity, const TransitionAssist &assist) noexcept {
    auto& r = transition_run();
    r.client = client;
    r.entity = entity;
    AcquireSRWLockExclusive(&r.lock);
    r.assist = assist;
    ReleaseSRWLockExclusive(&r.lock);
    r.expires.store(GetTickCount64() + 500, std::memory_order_release);
}
TransitionReport transition_report() noexcept {
    auto& r = transition_run();
    AcquireSRWLockShared(&r.lock);
    const auto report = r.report;
    ReleaseSRWLockShared(&r.lock);
    return report;
}
RevertBoostReport revert_boost_report() noexcept {
    auto& r = revert_boost();
    AcquireSRWLockShared(&r.report_lock);
    const auto report = r.report;
    ReleaseSRWLockShared(&r.report_lock);
    return report;
}
JumpScaleResult take_jump_scale_result() noexcept {
    auto& j = jump_scale();
    if (j.pending.load(std::memory_order_acquire)) return {};
    return {j.outcome.exchange(0), j.up_speed.load()};
}

bool start_client_noclip_velocity(std::uintptr_t base) noexcept {
    SourceLastError error;
    try {
        auto& state = source_state();
        std::lock_guard lock(state.initialization_mutex);
        if (!state.initialized.load() || state.trial.base != base) return false;
        if (state.velocity_guard_attempted) return state.velocity_guard_active.load();
        state.velocity_guard_attempted = true;
        SourceReader reader;
        std::array<unsigned char, 32> bytes{};
        if (!reader.raw(base + spawn::physics_update, bytes.data(), bytes.size()) || bytes != spawn::physics_update_prefix ||
            reader.pointer(base + addr::no_bail::bail_core_vtable, 0x58) != base + spawn::physics_update ||
            !reader.raw(base + spawn::skater_motion, bytes.data(), bytes.size()) || bytes != spawn::skater_motion_prefix ||
            !offboard_flight_compatible(base)) return false;
        reader.verify();
        auto* target = reinterpret_cast<void*>(base + spawn::physics_update);
        auto* motion_target = reinterpret_cast<void*>(base + spawn::skater_motion);
        void* original{};
        if (hook_prepare(target, reinterpret_cast<void*>(&noclip_physics_update), &original) != HookOk) return false;
        if (!original) { (void)hook_remove(target); return false; }
        state.velocity_update_original.store(reinterpret_cast<SourcePhysicsUpdate>(original), std::memory_order_release);
        original = nullptr;
        if (hook_prepare(motion_target, reinterpret_cast<void*>(&noclip_skater_motion), &original) != HookOk) {
            (void)hook_remove(target); state.velocity_update_original.store(nullptr); return false;
        }
        if (!original) {
            (void)hook_remove(motion_target); (void)hook_remove(target);
            state.velocity_update_original.store(nullptr); return false;
        }
        state.motion_original.store(reinterpret_cast<SourceSkaterMotion>(original), std::memory_order_release);
        // Keep trampolines on uncertain enable results; handlers still forward.
        if (hook_enable(target) != HookOk || hook_enable(motion_target) != HookOk) return false;
        state.velocity_guard_active.store(true, std::memory_order_release);
        return true;
    } catch (...) { return false; }
}
}
