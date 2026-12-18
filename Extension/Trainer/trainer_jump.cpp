#include "trainer_jump.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/launches.h"
#include "Engine/Game/Build/20260929/no_bail.h"
#include "Engine/Game/Build/20260929/skater_state.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Skater/client_source_spawn.h"
#include "Extension/Skater/no_bail.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <intrin.h>

namespace dingosdk::trainer {
namespace {
// Game build 25414733. void set_trajectory(trajectory, parameters): the launch velocity is
// the vector at parameters + 0x80. Measured with a scripted controller:
//  - a no comply calls it from 0x482f646 on entering the pop (state 200) after a crouch
//    (state 103) of about 0.20 s; an ollie crouches for 0.08 s and launches elsewhere;
//  - a boneless calls it from 0x47691f8 while the foot is planted (state 602);
//  - a flat-ground ollie calls it from 0x4824f7f (Engine/Game/Build/20260929/launches.h).
// The no comply's call is launches.h's grind_pop_call, which pops out of grinds go through too.
namespace launches = addr::launches;
constexpr std::uintptr_t set_trajectory = launches::set_trajectory, no_comply_call = launches::grind_pop_call,
                         boneless_call = launches::boneless_call, ollie_call = launches::ollie_call;
// An ollie (riding or out of a manual) launches from 0x4824f7f (ollie_call) with the state 103 after 100.
constexpr std::uint32_t crouch_state = 103, pop_state = 200, plant_state = 602;
constexpr float no_comply_crouch = 0.12f; // seconds: between an ollie's crouch and a no comply's
constexpr std::size_t velocity_x = 0x80 / sizeof(float);
constexpr std::size_t velocity_y = 0x84 / sizeof(float);

using SetTrajectory = void (*)(std::uintptr_t, float *);
using FillTrajectory = void (*)(std::uintptr_t, float *);
using DefaultTrajectory = void (*)(float *);
struct Hooked {
    std::atomic<SetTrajectory> original{};
    std::uintptr_t base{};
    std::atomic<float> no_comply{1}, boneless{1}, manual{1};
    std::atomic<std::uint64_t> manual_until{}; // GetTickCount64: the skater was in a manual until about then
    std::atomic<std::int32_t> manual_intent{-1};
    bool ollie_known{};
    std::atomic<std::uint32_t> launch_trick{0xff}; // CurrentFlipTrick as the trainer read it last tick
    std::atomic<std::uintptr_t> trick_at{};        // where the game keeps that number (0: not known)
    std::atomic<TrajectoryModifier> modifier{};
    std::array<std::atomic<float>, 64> flip_launch{}; // least upward launch speed by trick, m/s; 0: the game's own
    // The last few launches, for the trainer's log line: written by the physics thread, read
    // by the client tick.
    std::array<std::atomic<std::uint64_t>, 8> seen{};
    std::atomic<std::uint32_t> written{}, read{};
    // The newest pop (ollie, manual, grind): its trajectory object, when, and the upward speed it left with.
    std::atomic<std::uintptr_t> flight_object{};
    std::atomic<std::uint64_t> flight_tick{};
    std::atomic<float> flight_up{};
    // What that pop was launched with (physics thread only), and a higher upward speed to launch it again with.
    std::array<float, 256> flight_parameters{};
    bool flight_kept{};
    std::atomic<float> raise_to{};
    // A warp's carry of the flight (carry_flight): done as it is asked, or at the end of the next physics step. The
    // game's own makers of a launch's parameters (0 when this build's are not the known ones), the skater's core, and
    // the parameters as they were before the warp wrote anything (physics thread only).
    FillTrajectory fill{};
    DefaultTrajectory defaults{};
    std::atomic<std::uintptr_t> carry_core{}; // (written by a warp in the motion call too, read after every skater's update)
    std::array<float, 256> carry_prefill{};
    bool carry_prefilled{};
    // (carry_prepare's, taken on by carry_flight: a warp refused after it leaves an earlier carry its own.)
    std::uintptr_t next_core{};
    std::array<float, 256> next_prefill{};
    bool next_prefilled{};
    std::uint32_t carry_tries{};
    bool carry_handed_off{}, carry_saw_pop{};
    std::array<float, 9> carry_turn{};
    std::array<float, 3> carry_was{}, carry_at{}, carry_velocity{};
    std::atomic<bool> carry_pending{};
    std::atomic<std::uint64_t> carry_until{}; // (a carry put off is dropped after this: the skater respawned, the level changed)
    bool attempted{}, ready{};
    // The pop out of a grind: the sideways multiplier, the travel on the grind, and the newest pop as the game made it.
    std::atomic<float> grind_side{1}, travel_x{}, travel_z{};
    std::atomic<float> pop_along{}, pop_side{}, pop_nudge{};
    std::atomic<float> grind_push{}, grind_nudge{};
    std::atomic<std::uint32_t> pop_serial{}, pop_taken{};
};
Hooked &hooked() {
    static auto *value = new Hooked;
    return *value;
}
// The trick the game has in mind right now (the trainer's own reading is a tick old: out of a manual or a grind the
// trick is often chosen in the tick of the pop).
std::uint32_t live_trick(std::uintptr_t at) noexcept {
    if (!at) return 0xff;
    __try {
        return *reinterpret_cast<const std::uint32_t *>(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xff;
    }
}
bool keep_floats(const float *from, float *to, std::size_t count) noexcept {
    __try {
        std::memcpy(to, from, count * sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_guarded(SetTrajectory function, std::uintptr_t trajectory, float *parameters) noexcept {
    __try {
        function(trajectory, parameters);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// A warp's carry (carry_flight; the header says why). The skater's flight, from its core: the state it is in, that
// state's rig and trajectory, and whether the game is busy with the trajectory.
struct FlightParts {
    std::uintptr_t rig{}, trajectory{};
    std::uint32_t state{};
    bool busy{};
};
bool flight_parts(std::uintptr_t core, FlightParts &out) noexcept {
    __try {
        const auto object = *reinterpret_cast<const std::uintptr_t *>(core + launches::core_state_now);
        if (!object) return false;
        const auto context = *reinterpret_cast<const std::uintptr_t *>(object + launches::state_context);
        const auto rig = *reinterpret_cast<const std::uintptr_t *>(object + launches::state_rig);
        const auto trajectory = *reinterpret_cast<const std::uintptr_t *>(object + launches::state_trajectory);
        if (!context || !rig || !trajectory || *reinterpret_cast<const std::uintptr_t *>(rig) != context) return false;
        out.rig = rig, out.trajectory = trajectory;
        out.state = *reinterpret_cast<const std::uint32_t *>(context + addr::skater_state::physics_state_offset);
        out.busy = *reinterpret_cast<const std::uint8_t *>(trajectory + launches::trajectory_busy) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool fill_guarded(DefaultTrajectory defaults, FillTrajectory fill, std::uintptr_t rig, float *parameters) noexcept {
    __try {
        defaults(parameters);
        fill(rig, parameters);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
constexpr std::uint32_t carry_tries_most = 6;
constexpr std::uint64_t carry_wait_ms = 500; // a carry put off for the skater's next update: dropped if none comes this soon
void carry_step(Hooked &h) noexcept {
    const auto original = h.original.load(std::memory_order_acquire);
    std::uint32_t moved = 0;
    bool again = false; // looked at again in the next steps (busy, or the hand-off still to come)
    FlightParts parts;
    const auto carry_core = h.carry_core.load(std::memory_order_relaxed);
    if (original && h.fill && h.defaults && carry_core && flight_parts(carry_core, parts)) {
        alignas(32) std::array<float, 256> p{};
        // Launched in the physics air state (200). Found in Known Air (201) after the warp handed the flight to 200, the
        // game's own flight from the warped skater has found its landing first, and is left as the game launched it (filled
        // from what the warp turned): every launch made here in Known Air (16 of 16 in testing) had the board
        // driven at 23 to 128 m/s three steps later, and none of 6 made in 200. Not handed over, Known Air still flies the
        // way in's path, and it is launched again as before.
        // (The hand-off seen: 200 at a look since the warp, or the state's pick reported taking it.)
        if (parts.state == pop_state || (h.carry_handed_off && no_bail_grace_report().air == 1)) h.carry_saw_pop = true;
        if (parts.state == launches::known_air_state && h.carry_handed_off && (h.carry_saw_pop || h.carry_tries < carry_tries_most)) {
            // (Handed off, Known Air is the game's own flight only once the hand-off was seen; before that it is the way
            // in's still, the pick to come: looked at again in the next steps, and launched as before at the last.)
            again = !h.carry_saw_pop;
        } else if (parts.state == addr::no_bail::ground_physics_state && h.carry_handed_off && !h.carry_saw_pop && h.carry_tries < carry_tries_most) {
            again = true; // (handed from the ground to 200, the pick to come)
        } else if (parts.state != pop_state && parts.state != launches::known_air_state) {
            // (Another state: not launched.)
        } else if (parts.busy) {
            again = true;
        } else if (fill_guarded(h.defaults, h.fill, parts.rig, p.data())) {
            // (The second frame, +0x40, read as the first's transpose (launches.h): kept so below when the first is turned.)
            bool transposed = true;
            for (std::size_t r = 0; r < 3; ++r)
                for (std::size_t c = 0; c < 3; ++c) transposed = transposed && std::abs(p[16 + r * 4 + c] - p[c * 4 + r]) < 0.01f;
            const auto &m = h.carry_turn;
            const auto turned = [&](float x, float y, float z) {
                return std::array<float, 3>{m[0] * x + m[1] * y + m[2] * z, m[3] * x + m[4] * y + m[5] * z, m[6] * x + m[7] * y + m[8] * z};
            };
            const auto apart2 = [](const float *a, const float *b) {
                return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
            };
            // The parameters' 3-vectors (launches.h; 16 bytes each). What the warp's writes had not reached when the
            // game filled them is carried here as the skater was: a place (the skater's at +0xc0 and +0xd0, a frame's
            // at +0x30 and +0x70 when it has one) still nearer where it was than where it now is, moved; a direction
            // (the frames' rows, and the world vector at +0x90) still nearer what it was before the warp than that turned,
            // turned. +0xa0 and +0xb0 are points in the frame of the rig's target (launches.h), not of the world: as they are.
            for (std::size_t k = 0; k < 14; ++k) {
                if (k == velocity_x / 4) continue;
                if (k == 10 || k == 11) continue;
                if (k == 7 && transposed) continue; // (the transpose's place: made from the first below, not a place of the world)
                const std::size_t at = k * 4;
                const bool place = k == 3 || k == 7 || k >= 12;
                if (place) {
                    if (p[at] == 0 && p[at + 1] == 0 && p[at + 2] == 0) continue; // (a frame with no place)
                    const auto there = turned(p[at] - h.carry_was[0], p[at + 1] - h.carry_was[1], p[at + 2] - h.carry_was[2]);
                    const float moved_to[3]{there[0] + h.carry_at[0], there[1] + h.carry_at[1], there[2] + h.carry_at[2]};
                    // (Where it was when the game last filled it, when that is known; else where the skater's root was.)
                    const float *old = h.carry_prefilled ? &h.carry_prefill[at] : h.carry_was.data();
                    const auto old_there = turned(old[0] - h.carry_was[0], old[1] - h.carry_was[1], old[2] - h.carry_was[2]);
                    const float now_at[3]{old_there[0] + h.carry_at[0], old_there[1] + h.carry_at[1], old_there[2] + h.carry_at[2]};
                    if (!(apart2(&p[at], old) < apart2(&p[at], now_at)) || !(apart2(&p[at], old) < 900.0f)) continue;
                    for (std::size_t a = 0; a < 3; ++a) p[at + a] = moved_to[a];
                    moved |= 1u << k;
                } else if (h.carry_prefilled) {
                    const float *old = &h.carry_prefill[at];
                    const auto old_turned = turned(old[0], old[1], old[2]);
                    if (!(apart2(&p[at], old) + 1e-4f < apart2(&p[at], old_turned.data()))) continue;
                    const auto v = turned(p[at], p[at + 1], p[at + 2]);
                    for (std::size_t a = 0; a < 3; ++a) p[at + a] = v[a];
                    moved |= 1u << k;
                }
            }
            // (A turn that is not its own transpose, a doorway's other than a half turn, turned the second frame's rows as rows:
            // it is the first's transpose again.)
            if (transposed && (moved & 7u)) {
                for (std::size_t r = 0; r < 3; ++r)
                    for (std::size_t c = 0; c < 3; ++c) p[16 + r * 4 + c] = p[c * 4 + r];
            }
            // (Its place, as 474A490 makes it: each of the first's rows against the first's place, negated.)
            if (transposed && (moved & 0x0fu))
                for (std::size_t j = 0; j < 3; ++j) p[28 + j] = -(p[j * 4] * p[12] + p[j * 4 + 1] * p[13] + p[j * 4 + 2] * p[14]);
            for (std::size_t a = 0; a < 3; ++a) p[velocity_x + a] = h.carry_velocity[a];
            reinterpret_cast<unsigned char *>(p.data())[launches::parameters_in_air] = 0;
            bool finite = true;
            for (std::size_t i = 0; i < 68; ++i) finite = finite && std::isfinite(p[i]);
            if (finite && call_guarded(original, parts.trajectory, p.data())) {
                // (The newest launch is this one: a pop raised after all is raised from here.)
                h.flight_object.store(parts.trajectory, std::memory_order_relaxed);
                h.flight_parameters = p;
                h.flight_kept = true;
                h.flight_up.store(p[velocity_y], std::memory_order_relaxed);
                h.flight_tick.store(GetTickCount64(), std::memory_order_relaxed);
            }
        }
    }
    // (Busy, the game walking that trajectory through the level; or the hand-off not seen yet: looked at again at the end
    // of the next steps, waiting meanwhile.)
    if (again && h.carry_tries < carry_tries_most) {
        ++h.carry_tries;
        h.carry_until.store(GetTickCount64() + carry_wait_ms, std::memory_order_relaxed);
        h.carry_pending.store(true, std::memory_order_release);
    }
}
// After a physics update: a pop that has to go higher after all is launched again, from where it started (it is a tick
// or two old), with the higher upward speed. Writing the trajectory object does nothing (measured): the setter has to run.
void raise_step(std::uintptr_t core) noexcept {
    auto &h = hooked();
    // (A carry put off runs after its own skater's next update, not another's: the hand-off to 200 is made at its pick.)
    if (core == h.carry_core.load(std::memory_order_relaxed) && h.carry_pending.exchange(false, std::memory_order_acq_rel) &&
        GetTickCount64() <= h.carry_until.load(std::memory_order_relaxed))
        carry_step(h);
    const float up = h.raise_to.exchange(0, std::memory_order_acq_rel);
    if (!(up > 0)) return;
    const auto original = h.original.load(std::memory_order_acquire);
    const auto object = h.flight_object.load(std::memory_order_relaxed);
    if (!original || !object || !h.flight_kept || GetTickCount64() - h.flight_tick.load(std::memory_order_relaxed) > 400) return;
    h.flight_parameters[velocity_y] = up;
    if (call_guarded(original, object, h.flight_parameters.data())) h.flight_up.store(up, std::memory_order_relaxed);
}
void set_trajectory_hook(std::uintptr_t trajectory, float *parameters) {
    auto &h = hooked();
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - h.base;
    if (const auto modifier = h.modifier.load(std::memory_order_acquire); modifier && parameters) {
        float velocity[3]{parameters[velocity_y - 1], parameters[velocity_y], parameters[velocity_y + 1]};
        modifier(caller - 5, trajectory, velocity);
        if (std::isfinite(velocity[0]) && std::isfinite(velocity[1]) && std::isfinite(velocity[2])) {
            parameters[velocity_y - 1] = velocity[0];
            parameters[velocity_y] = velocity[1];
            parameters[velocity_y + 1] = velocity[2];
        }
    }
    // A dedicated server's ollie lock (session_tools.h): the ollie launches with no upward speed,
    // so the skater stays on the ground.
    if (parameters && caller == ollie_call + 5 && !session_ollies_allowed() && parameters[velocity_y] > 0) parameters[velocity_y] = 0;
    const auto trick_then = h.launch_trick.load(std::memory_order_relaxed), trick_live = live_trick(h.trick_at.load(std::memory_order_relaxed));
    if (parameters && (caller == no_comply_call + 5 || caller == boneless_call + 5)) {
        const auto watch = watched_physics_state(); // the local skater's
        Trick trick{};
        if (caller == boneless_call + 5 && watch.valid && watch.state == plant_state) trick = Trick::boneless;
        else if (caller == no_comply_call + 5 && watch.valid && watch.state == pop_state && watch.previous == crouch_state &&
                 watch.previous_seconds >= no_comply_crouch)
            trick = Trick::no_comply;
        const float up = parameters[velocity_y];
        // Any launch that still goes up: riding downhill takes most of the upward speed away, and
        // those launches were being left alone.
        if (trick != Trick::none && std::isfinite(up) && up > 0.05f) {
            const float factor = (trick == Trick::boneless ? h.boneless : h.no_comply).load(std::memory_order_relaxed);
            if (factor != 1 && up * factor < 200.0f) parameters[velocity_y] = up * factor;
            std::uint32_t bits[2];
            std::memcpy(&bits[0], &up, 4);
            std::memcpy(&bits[1], &factor, 4);
            // 31 bits of each float (both positive) and the trick in the top bit.
            const auto packed = (std::uint64_t{bits[0]} << 32) | (std::uint64_t{bits[1]} << 1) | (trick == Trick::boneless ? 1u : 0u);
            h.seen[h.written.fetch_add(1, std::memory_order_relaxed) % h.seen.size()].store(packed, std::memory_order_release);
        }
    }
    const bool ollie = parameters && h.ollie_known && caller == ollie_call + 5;
    // The pop out of a grind or a slide comes through the no comply's call, with a 400s state before it (playtest of 2026-10-10).
    bool grind = false;
    if (parameters && caller == no_comply_call + 5) {
        const auto watch = watched_physics_state();
        grind = watch.valid && watch.state == pop_state && game::build::v20260929::launches::is_grind_state(watch.previous);
    }
    if (grind) {
        const float tx = h.travel_x.load(std::memory_order_relaxed), tz = h.travel_z.load(std::memory_order_relaxed);
        const float length = std::sqrt(tx * tx + tz * tz);
        float &vx = parameters[velocity_y - 1], &vz = parameters[velocity_y + 1];
        if (length > 0.3f && std::isfinite(vx) && std::isfinite(vz)) {
            const float nx = tx / length, nz = tz / length, along = vx * nx + vz * nz;
            const float sx = vx - along * nx, sz = vz - along * nz, side = std::sqrt(sx * sx + sz * sz);
            h.pop_along.store(along, std::memory_order_relaxed);
            h.pop_side.store(side, std::memory_order_relaxed);
            h.pop_serial.fetch_add(1, std::memory_order_release);
            const float factor = h.grind_side.load(std::memory_order_relaxed);
            if (factor != 1 && factor >= 0 && side * factor < 60.0f) {
                vx = along * nx + sx * factor;
                vz = along * nz + sz * factor;
            }
            // Skate 3's pop: the stick's sideways push times a speed, to the side the stick points.
            const float push = h.grind_push.load(std::memory_order_relaxed), nudge = std::clamp(h.grind_nudge.load(std::memory_order_relaxed), -1.0f, 1.0f);
            h.pop_nudge.store(nudge, std::memory_order_relaxed);
            if (push != 0 && std::abs(push) < 60.0f && std::abs(nudge) > 0.05f) {
                vx += -nz * nudge * push;
                vz += nx * nudge * push;
            }
        }
    }
    // The ollie's launch, out of a manual (the game pops lower from one; see set_manual_pop).
    if (ollie && GetTickCount64() < h.manual_until.load(std::memory_order_relaxed)) {
        const float up = parameters[velocity_y], factor = h.manual.load(std::memory_order_relaxed);
        if (factor != 1 && std::isfinite(up) && up > 0.05f && up * factor < 200.0f) parameters[velocity_y] = up * factor;
    }
    // A pop into a flip trick that is set to turn slowly: at least the air it needs (see set_flip_launch).
    bool floor = ollie || grind;
    if (floor) {
        const auto floor_of = [&](std::uint32_t trick) { return trick < h.flip_launch.size() ? h.flip_launch[trick].load(std::memory_order_relaxed) : 0.0f; };
        const float up = parameters[velocity_y], least = std::max(floor_of(trick_live), floor_of(trick_then));
        if (least > 0 && least <= 20.0f && std::isfinite(up) && up > 0.05f && up < least) parameters[velocity_y] = least;
    }
    if (ollie || grind) {
        h.flight_object.store(trajectory, std::memory_order_relaxed);
        h.flight_up.store(parameters[velocity_y], std::memory_order_relaxed);
        h.flight_tick.store(GetTickCount64(), std::memory_order_relaxed);
        h.raise_to.store(0, std::memory_order_relaxed);
        h.flight_kept = keep_floats(parameters, h.flight_parameters.data(), h.flight_parameters.size());
    }
    if (trajectory) note_flight_record(trajectory);
    if (const auto original = h.original.load(std::memory_order_acquire)) original(trajectory, parameters);
}
bool known_bytes(std::uintptr_t at, const unsigned char *bytes, std::size_t size) {
    __try {
        return std::memcmp(reinterpret_cast<const void *>(at), bytes, size) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool known_code(std::uintptr_t base) {
    __try {
        return std::memcmp(reinterpret_cast<const void *>(base + set_trajectory), launches::set_trajectory_prefix.data(), launches::set_trajectory_prefix.size()) == 0 &&
               std::memcmp(reinterpret_cast<const void *>(base + no_comply_call), launches::grind_pop_call_prefix.data(), launches::grind_pop_call_prefix.size()) == 0 &&
               std::memcmp(reinterpret_cast<const void *>(base + boneless_call), launches::boneless_call_prefix.data(), launches::boneless_call_prefix.size()) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
} // namespace

bool start_trick_heights(std::uintptr_t base) noexcept {
    auto &h = hooked();
    if (h.attempted || !base) return h.ready;
    h.attempted = true;
    try {
        if (!known_code(base)) {
            logging::write(logging::Level::warning, logging::Channel::skater,
                           "Trainer: this game build's trick code is not the known one; no comply and boneless heights are off.");
            return false;
        }
        h.base = base;
        h.ollie_known = known_bytes(base + ollie_call, launches::ollie_call_prefix.data(), launches::ollie_call_prefix.size());
        // (A warp's carry of a flight: without these two it is not made.)
        if (known_bytes(base + launches::default_trajectory, launches::default_trajectory_prefix.data(), launches::default_trajectory_prefix.size()) &&
            known_bytes(base + launches::fill_trajectory, launches::fill_trajectory_prefix.data(), launches::fill_trajectory_prefix.size())) {
            h.defaults = reinterpret_cast<DefaultTrajectory>(base + launches::default_trajectory);
            h.fill = reinterpret_cast<FillTrajectory>(base + launches::fill_trajectory);
        }
        auto *target = reinterpret_cast<void *>(base + set_trajectory);
        void *original{};
        if (hook_prepare(target, reinterpret_cast<void *>(&set_trajectory_hook), &original) != HookOk) return false;
        if (!original) {
            (void)hook_remove(target);
            return false;
        }
        h.original.store(reinterpret_cast<SetTrajectory>(original), std::memory_order_release);
        {
            // The trainer may first ask for this hook after gameplay has started.
            HookBatch batch;
            if (hook_enable(target) != HookOk) return false;
        }
        set_physics_step_callback(&raise_step);
        h.ready = true;
        logging::write(logging::Level::info, logging::Channel::skater, "Trainer: no comply and boneless heights ready.");
    } catch (...) {}
    return h.ready;
}
// Gravity on foot. A skater off the board falls under a gravity of its own, which the game writes from one instruction
// (mov dword ptr [rbx + 0x934], -9.8). Measured (2026-10-12): at -4.9 a drop on foot fell at 4.4 m/s2. The trainer changes
// that number, after checking the instruction is the known one, and puts it back at x 1.
namespace {
constexpr std::uintptr_t foot_gravity = addr::launches::foot_gravity; // the instruction's number; the instruction starts 6 bytes before
constexpr float foot_gravity_stock = -9.8f;
std::atomic<int> gravity_known{}; // 0 not looked, 1 the instruction is the known one, -1 it is not
std::atomic<float> gravity_now{1};
bool read_constant(std::uintptr_t at, float &value) noexcept {
    __try {
        value = *reinterpret_cast<const float *>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool write_constant(std::uintptr_t at, float value) noexcept {
    DWORD old{};
    if (!VirtualProtect(reinterpret_cast<void *>(at), sizeof(float), PAGE_EXECUTE_READWRITE, &old)) return false;
    bool done = false;
    __try {
        *reinterpret_cast<float *>(at) = value;
        done = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    DWORD again{};
    VirtualProtect(reinterpret_cast<void *>(at), sizeof(float), old, &again);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(at), sizeof(float));
    return done;
}
} // namespace
bool set_foot_gravity(float factor) noexcept {
    const auto base = hooked().base;
    if (!base) return false;
    if (!std::isfinite(factor) || factor < 0.02f || factor > 20.0f) factor = 1.0f;
    int known = gravity_known.load(std::memory_order_relaxed);
    if (known == 0) {
        float value{};
        known = known_bytes(base + foot_gravity - launches::foot_gravity_prefix.size(), launches::foot_gravity_prefix.data(),
                            launches::foot_gravity_prefix.size()) &&
                read_constant(base + foot_gravity, value) && value == foot_gravity_stock ? 1 : -1;
        gravity_known.store(known, std::memory_order_relaxed);
        if (known < 0)
            logging::write(logging::Level::warning, logging::Channel::skater, "Trainer: this game build's on-foot gravity is not where it is known to be; gravity acts on the board only.");
    }
    if (known < 0) return false;
    if (gravity_now.load(std::memory_order_relaxed) == factor) return true;
    if (!write_constant(base + foot_gravity, foot_gravity_stock * factor)) return false;
    gravity_now.store(factor, std::memory_order_relaxed);
    return true;
}
// The speed limit on foot. The game cuts a walking skater's speed along the ground to one number of its own (10 m/s),
// read by that code alone (FollowGround, 0x48318a0); the walkable slope angles 60, 55 and 75 follow it, which is how it
// is recognised. Measured (2026-10-13): sprint speed 13 ran at 10.0 m/s with the game's own limit.
namespace {
constexpr std::uintptr_t foot_speed_cap = addr::launches::foot_speed_cap;
constexpr float foot_speed_cap_stock = 10.0f;
std::atomic<int> cap_known{};
std::atomic<float> cap_now{foot_speed_cap_stock};
} // namespace
bool set_foot_speed_cap(float metres_per_second) noexcept {
    const auto base = hooked().base;
    if (!base) return false;
    if (!std::isfinite(metres_per_second) || metres_per_second < foot_speed_cap_stock) metres_per_second = foot_speed_cap_stock;
    metres_per_second = std::min(metres_per_second, 1000.0f);
    int known = cap_known.load(std::memory_order_relaxed);
    if (known == 0) {
        float value[4]{};
        known = read_constant(base + foot_speed_cap, value[0]) && read_constant(base + foot_speed_cap + 4, value[1]) && read_constant(base + foot_speed_cap + 8, value[2]) &&
                read_constant(base + foot_speed_cap + 12, value[3]) && value[0] == foot_speed_cap_stock && value[1] == 60.0f && value[2] == 55.0f && value[3] == 75.0f ? 1 : -1;
        cap_known.store(known, std::memory_order_relaxed);
    }
    if (known < 0) return false;
    if (cap_now.load(std::memory_order_relaxed) == metres_per_second) return true;
    DWORD old{};
    const auto at = base + foot_speed_cap;
    if (!VirtualProtect(reinterpret_cast<void *>(at), sizeof(float), PAGE_READWRITE, &old)) return false;
    bool done = false;
    __try {
        *reinterpret_cast<float *>(at) = metres_per_second;
        done = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    DWORD again{};
    VirtualProtect(reinterpret_cast<void *>(at), sizeof(float), old, &again);
    if (done) cap_now.store(metres_per_second, std::memory_order_relaxed);
    return done;
}
void set_trick_heights(float no_comply, float boneless) noexcept {
    const auto speed = [](float height) { return std::isfinite(height) && height > 0 ? std::sqrt(std::min(height, 1.0e6f)) : 1.0f; };
    hooked().no_comply.store(speed(no_comply), std::memory_order_relaxed);
    hooked().boneless.store(speed(boneless), std::memory_order_relaxed);
}
// The trajectory object, as floats (read after the setter, 2026-10-10): the start point at 44..46, the launch velocity
// at 48..50, gravity at 52..54 and the step at 57 (0..2 looks like where it will come down).
bool raise_flight(float up, float &was, float &time) noexcept {
    auto &h = hooked();
    was = h.flight_up.load(std::memory_order_relaxed);
    const auto age = GetTickCount64() - h.flight_tick.load(std::memory_order_relaxed);
    time = static_cast<float>(age) / 1000.0f;
    if (!h.flight_object.load(std::memory_order_relaxed) || age > 250 || !(was > 0.05f) || !(up > was + 0.05f) || up > 20.0f) return false;
    h.raise_to.store(up, std::memory_order_release);
    return true;
}
void set_flip_launch(std::uint32_t trick, float up) noexcept {
    auto &h = hooked();
    if (trick < h.flip_launch.size()) h.flip_launch[trick].store(std::isfinite(up) && up > 0 ? up : 0.0f, std::memory_order_relaxed);
}
void set_launch_trick(std::uint32_t trick, std::uintptr_t at) noexcept {
    hooked().launch_trick.store(trick, std::memory_order_relaxed);
    hooked().trick_at.store(at, std::memory_order_relaxed);
}
void set_grind_side(float side, float travel_x, float travel_z, bool grinding, float push, float nudge) noexcept {
    auto &h = hooked();
    h.grind_side.store(std::isfinite(side) ? side : 1.0f, std::memory_order_relaxed);
    h.grind_push.store(std::isfinite(push) ? push : 0.0f, std::memory_order_relaxed);
    if (grinding && std::isfinite(travel_x) && std::isfinite(travel_z)) {
        h.travel_x.store(travel_x, std::memory_order_relaxed);
        h.travel_z.store(travel_z, std::memory_order_relaxed);
        // The stick as it was on the grind: the game's scripts put the state back to nothing when the grind ends.
        h.grind_nudge.store(std::isfinite(nudge) ? nudge : 0.0f, std::memory_order_relaxed);
    }
}
bool take_grind_pop(float &along, float &side, float &nudge) noexcept {
    auto &h = hooked();
    const auto serial = h.pop_serial.load(std::memory_order_acquire);
    if (serial == h.pop_taken.exchange(serial, std::memory_order_relaxed)) return false;
    along = h.pop_along.load(std::memory_order_relaxed);
    side = h.pop_side.load(std::memory_order_relaxed);
    nudge = h.pop_nudge.load(std::memory_order_relaxed);
    return true;
}
void set_manual_pop(float height, std::int32_t intent) noexcept {
    auto &h = hooked();
    h.manual.store(std::isfinite(height) && height > 0 ? std::sqrt(std::min(height, 1.0e6f)) : 1.0f, std::memory_order_relaxed);
    h.manual_intent.store(intent, std::memory_order_relaxed);
    // The intent goes back to none as the stick is pulled for the pop: the launch comes within half a second.
    if (intent > 0) h.manual_until.store(GetTickCount64() + 600, std::memory_order_relaxed);
}
bool take_trick_launch(TrickLaunch &out) noexcept {
    auto &h = hooked();
    const auto written = h.written.load(std::memory_order_acquire);
    auto read = h.read.load(std::memory_order_relaxed);
    if (read == written) return false;
    if (written - read > h.seen.size()) read = written - static_cast<std::uint32_t>(h.seen.size());
    const auto packed = h.seen[read % h.seen.size()].load(std::memory_order_acquire);
    h.read.store(read + 1, std::memory_order_relaxed);
    const std::uint32_t bits[2]{static_cast<std::uint32_t>(packed >> 32), static_cast<std::uint32_t>(packed >> 1) & 0x7fffffffu};
    out.trick = packed & 1 ? Trick::boneless : Trick::no_comply;
    std::memcpy(&out.up_speed, &bits[0], 4);
    std::memcpy(&out.factor, &bits[1], 4);
    return true;
}
void carry_prepare(std::uintptr_t core) noexcept {
    auto &h = hooked();
    h.next_core = core;
    h.next_prefilled = false;
    FlightParts parts;
    // (In every state, the ground's too: a skater going into a wall's doorway on the ground and coming out in the air had
    // no parameters from before the warp to tell the frames' rows by, and its launch kept the way in's heading; the camera
    // and the skater turned back to it in the air, 2026-12-15. The state object keeps its rig and trajectory whatever
    // its kind, launches.h.)
    if (!h.fill || !h.defaults || !core || !flight_parts(core, parts)) return;
    h.next_prefilled = fill_guarded(h.defaults, h.fill, parts.rig, h.next_prefill.data());
}
void carry_flight(const std::array<float, 9> &turn, const std::array<float, 3> &was, const std::array<float, 3> &at,
                  const std::array<float, 3> &velocity, bool now, bool handed_off) noexcept {
    auto &h = hooked();
    h.carry_pending.store(false, std::memory_order_release); // (an earlier warp's carry is not run with this one's parameters)
    h.carry_core.store(h.next_core, std::memory_order_relaxed);
    h.carry_prefill = h.next_prefill;
    h.carry_prefilled = h.next_prefilled;
    h.next_prefilled = false;
    h.carry_turn = turn, h.carry_was = was, h.carry_at = at, h.carry_velocity = velocity;
    h.carry_tries = 0;
    h.carry_handed_off = handed_off;
    h.carry_saw_pop = false;
    // (The pop before the warp is the way in's: not raised again from there. Only a launch made here is kept to raise.)
    h.flight_kept = false;
    h.raise_to.store(0, std::memory_order_relaxed);
    h.flight_object.store(0, std::memory_order_relaxed);
    // (A carry of an earlier warp still waiting is this one's now.)
    h.carry_until.store(GetTickCount64() + carry_wait_ms, std::memory_order_relaxed);
    h.carry_pending.store(!now, std::memory_order_release);
    if (now) carry_step(h);
}
void set_trajectory_modifier(TrajectoryModifier modifier) noexcept {
    hooked().modifier.store(modifier, std::memory_order_release);
}
} // namespace dingosdk::trainer
