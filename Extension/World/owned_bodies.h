#pragma once
#include "Engine/Game/World/body_follow.h"
#include "Engine/Game/World/body_query.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <string>

// Native rigid bodies a plugin VM instance owns (reskate.world.physics), and bounded ray
// batches beside one of them. Each body is a set of capsules in the local client's physics
// world, driven only by measured force, torque and impulse commands produced on the game's
// own body synchronizer. owner is the plugin VM instance, never a plugin name. A released body
// is parked, never destroyed; only the VM instance that owns it can re-activate it, in the same
// world generation and with the same capsules, mass and inertia (create with reuse_own_parked).
// An active body may also carry the local skater while its VM keeps asking (follow), and every
// retirement of that body ends it.
namespace dingosdk::owned_bodies {
// Client thread only. Tick grants no plugin ownership and never creates bodies;
// a previously requested producer setup may install generic hooks.
void tick(std::uintptr_t base, std::uintptr_t client, bool ready) noexcept;
// Explicit process-lifetime producer preparation, never body creation. Cold
// calls queue only deferred setup and refuse; a later explicit call can report
// a freshly captured local client/clock. No owner, definition or slot is kept.
std::string prepare() noexcept;
// Cold create requests only process-lifetime producer setup on a later eligible
// tick and refuses before allocation. No definition/body request is queued;
// callers must make a separate explicit create after readiness is available.
std::string create(std::uint64_t owner, const owned_body::Definition&, owned_body::Handle&) noexcept;
// reuse_own_parked first looks among this owner's own parked bodies for one that may come back,
// proves it unchanged without writing, and re-activates it under a new handle; otherwise it
// allocates as above. "body_reuse_pending" refuses with nothing reserved or written while such a
// body has been parked for fewer than two native steps. "body_reactivation_failed" means native
// writes were made and failed: the body is quarantined and this world allows no more allocation.
// report says which happened; it means nothing when create refuses.
std::string create(std::uint64_t owner, const owned_body::Definition&, owned_body::Handle&, bool reuse_own_parked,
    owned_body::CreateReport& report) noexcept;
std::string read(std::uint64_t owner, const owned_body::Handle&, owned_body::Sample&) noexcept;
body_query::Result probe_batch(std::uint64_t owner, const owned_body::Handle&, const body_query::Request&, unsigned allowance) noexcept;
// One command for the body's latest measured epoch. While that command is still pending, the
// command for exactly the next step is queued behind it (owned_body::pending_capacity) and a
// third is refused. Each is produced only in the step after its own epoch and has its own
// receipt, deadline and outcome.
std::string submit(std::uint64_t owner, const owned_body::Handle&, const owned_body::Command&, std::uint64_t& sequence) noexcept;
std::string receipt(std::uint64_t owner, const owned_body::Handle&, std::uint64_t sequence, owned_body::Receipt&) noexcept;
std::string acknowledge(std::uint64_t owner, const owned_body::Handle&, std::uint64_t sequence) noexcept;
std::string release(std::uint64_t owner, const owned_body::Handle&) noexcept;
// Parks this owner's bodies and its collision copies.
void release_all(std::uint64_t owner) noexcept;

// Client thread, under the same readiness as create. sources are the shapes rays just hit in
// world (16-byte native handles, as a hit returns them, read in this same call); each is checked
// again here. One keyframed body gets a copy of each distinct copyable source, at the source's
// place, and is then set to pose, which moves every copy with it. Shapes of the SDK's own bodies
// are never copied. Nothing is made unless the world keeps collision_copy's reserve of free
// shapes after all of them. The report is filled whenever a source was looked at.
std::string copy_collision(std::uint64_t owner, std::uintptr_t context, std::uintptr_t world,
    const std::array<std::uint64_t, 2>* sources, std::size_t count, const owned_body::CopyPose& pose,
    const owned_body::CopyMasks& masks, const owned_body::CopyRules& rules, owned_body::Handle& out, owned_body::CopyReport& report) noexcept;
// The world and body index of an active guarded copy of owner's (for a keep region): found; gone (released, gone
// with its world, or the client not eligible: copies are released when a session is joined); or not_guarded (active,
// but made without `guarded`).
enum class GuardedCopy { found, gone, not_guarded };
GuardedCopy guarded_copy_body(std::uint64_t owner, const owned_body::Handle&, std::uintptr_t& world, std::uint32_t& body) noexcept;
// Moves a copy body (and every copy on it) to pose.
std::string move_copy(std::uint64_t owner, const owned_body::Handle&, const owned_body::CopyPose& pose) noexcept;
// Parks a copy body: its copies collide with nothing and sit in no category. Its slot and body are taken again by a
// later copy (of any plugin), or come back when the world changes.
std::string release_copy(std::uint64_t owner, const owned_body::Handle&) noexcept;

// Non-zero only while a body carries the local skater: that skater's rig. The motion callback's
// one relaxed load, so every other rig, and every idle player, pays nothing more.
inline std::atomic<std::uintptr_t> followed_rig{};
inline bool following() noexcept { return followed_rig.load(std::memory_order_relaxed) != 0; }
// Client thread. "" when the local skater follows this body until lease_ms after this call;
// otherwise one body_follow::Reason name. A follow ended by anything but stop_follow reports
// its reason once, to the owner's next call for that body.
std::string follow(std::uint64_t owner, const owned_body::Handle&, const body_follow::Attachment&,
    const body_follow::Facts&) noexcept;
// Client thread. Ends this owner's follow of this body, if any; the body stays as it is.
void stop_follow(std::uint64_t owner, const owned_body::Handle&) noexcept;
// Client thread, once a tick while following(): ends a follow whose lease ran out or whose facts
// no longer hold.
void follow_check(const body_follow::Facts&) noexcept;
// Any thread, from the game's skater motion callback. True when target was filled for this rig's
// step. Never blocks, never ends a follow: a step it cannot serve is skipped.
bool follow_target(std::uintptr_t rig, std::uintptr_t context, const std::array<float, 16>* supplied,
    std::array<float, 16>& target) noexcept;
// steps and skipped are the counts of the follow that ended last, copied when it ended, so a
// follow started since cannot change them; ends counts ended follows for the process, and
// last_reason is the reason of the last end (none for stop_follow).
struct FollowStats { std::uint64_t ends{}, steps{}, skipped{}; body_follow::Reason last_reason{}; };
FollowStats follow_stats() noexcept;
} // namespace dingosdk::owned_bodies
