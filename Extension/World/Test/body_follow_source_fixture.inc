// A body carrying the local skater (reskate.world.physics.follow) over the actual Service:
// follow, stop_follow, follow_check and follow_target in owned_bodies.cpp run here over the
// constructed client, world, body and clock above, with the test clock standing in for wall time
// and the reuse fixture's recording setters for the native writes a release makes. Nothing of the
// follow itself is a stand-in. The game's skater motion callback that calls follow_target, the
// threads that run it, the client tick that calls follow_check, the facts the plugin layer reads
// and the native offsets are checked only in the game: here the callback is a plain call, on this
// thread or another one.
using body_follow::Reason;
constexpr body_follow::Facts follow_clear{true, true, true, true, true, true, true};
const body_follow::Attachment follow_seat{{0, .9f, 0}, {0, 0, 0, 1}};
const body_follow::Attachment follow_moved{{.1f, .5f, -.2f}, {0, 0, .6f, .8f}};

// The follow is process state that outlives a Fixture, so each case starts and ends without one.
void clear_follow_state() {
    followed_rig.store(0);
    follow_record.owner = 0;
    follow_record.handle = {};
    follow_record.slot = 0;
    follow_record.attachment = {};
    follow_record.deadline.store(0);
    follow_ended = {};
    follow_teleport_seen.store(false);
}
// The running follow's counts, read from the Service. follow_stats() gives those of the follow that
// ended last, for the log line.
struct Counts { std::uint64_t steps{}, skipped{}; };
Counts running_counts() { return {follow_steps.load(), follow_skipped.load()}; }
bool bit_equal(const std::array<float, 16>& a, const std::array<float, 16>& b) {
    return std::memcmp(a.data(), b.data(), sizeof(a)) == 0;
}

class FollowFixture : public ReuseFixture {
public:
    // What the game would hand the callback: finite XYZ lanes, and fourth words that must come
    // back bit for bit, a NaN payload and a negative zero among them.
    std::array<float, 16> given{};
    FollowFixture() {
        clear_follow_state();
        test_facts::forbidden_links = 0;
        // The body turned about Y (the ring holds W first), so the target's basis is not the identity.
        put(rotation + body_index * sizeof(V4), V4{.8f, 0, .6f, 0});
        for (std::size_t i = 0; i < given.size(); ++i) given[i] = static_cast<float>(i) * .25f - 1;
        given[3] = std::bit_cast<float>(0x7fc0beefU);
        given[7] = -0.f;
        given[11] = 2.5f;
        given[15] = 1;
    }
    ~FollowFixture() {
        clear_follow_state();
        test_facts::multiplayer_active = false;
    }
    std::string start(const body_follow::Attachment& seat = follow_seat, const body_follow::Facts& facts = follow_clear) {
        return follow(owner, handle, seat, facts);
    }
    // One motion callback step. The callback runs on a game thread whose LastError must survive it.
    bool serve(std::array<float, 16>& out, std::uintptr_t with_rig = 0, std::uintptr_t with_context = 0) {
        SetLastError(0x7777);
        const bool filled = follow_target(with_rig ? with_rig : rig, with_context ? with_context : skater_context, &given, out);
        check(GetLastError() == 0x7777, "follow_target changed LastError");
        return filled;
    }
    // The target the body's current sample gives through this attachment.
    std::array<float, 16> expected(const body_follow::Attachment& seat) {
        Sample measured;
        check(read(owner, handle, measured).empty(), "the follow fixture could not read its body");
        auto out = given;
        check(body_follow::transform(measured, seat.offset_from_com, seat.root_in_body, out), "the follow fixture's own transform failed");
        return out;
    }
    // Wall time moves on with a physics step and a client tick, as it does in the game.
    void advance(ULONGLONG ms) {
        test_clock::now += ms;
        step();
        tick(base, client, true);
    }
};

// (a) to (c), and (l) here and in every case through run(): a start publishes the anchored rig,
// installs nothing and writes nothing; the anchored rig and context get the body's pose with the
// game's fourth words kept; any other rig is left alone and not counted (another context on the
// followed rig is follow_counts_a_followed_rig_with_another_context_as_skipped).
void follow_starts_and_fills_the_target_for_the_anchored_rig_only() {
    FollowFixture f;
    const auto ends = follow_stats().ends;
    check(!following() && f.start().empty(), "a follow with every fact clear was refused");
    check(following() && followed_rig.load() == f.slot().anchor.rig && followed_rig.load() == f.rig,
        "a started follow did not publish the anchored skater's rig");
    const auto started = running_counts();
    check(follow_stats().ends == ends && started.steps == 0 && started.skipped == 0, "a start ended a follow or kept old counts");
    std::array<float, 16> out{};
    check(f.serve(out), "the anchored rig's step was not served");
    check(bit_equal(out, f.expected(follow_seat)), "the target is not the body's sample carried through the attachment");
    check(out[12] == 12.5f && out[13] == .9f && out[14] == 7 && std::abs(out[0] - .28f) < 1e-4f && std::abs(out[1]) < 1e-4f &&
        std::abs(out[2] + .96f) < 1e-4f, "the target does not sit at the body plus its offset, turned with the body");
    for (const auto lane : {std::size_t{3}, std::size_t{7}, std::size_t{11}, std::size_t{15}})
        check(std::bit_cast<std::uint32_t>(out[lane]) == std::bit_cast<std::uint32_t>(f.given[lane]), "a fourth word was not kept bit for bit");
    check(running_counts().steps == 1 && running_counts().skipped == 0, "a served step was not counted once");
    // The callback runs on the game's threads, not the client thread. Like the synchronizer's, such a
    // thread carries the game's context in its TLS, which the body's admission checks.
    std::array<float, 16> elsewhere{};
    bool served{};
    std::thread other([&] { install_tls(f.context); served = follow_target(f.rig, f.skater_context, &f.given, elsewhere); });
    other.join();
    check(served && bit_equal(elsewhere, out), "a step on another thread was not served the same target");
    const auto before = running_counts();
    std::array<float, 16> untouched{};
    check(!f.serve(untouched, f.rig + 0x10) && !follow_target(0, f.skater_context, &f.given, untouched), "a foreign rig was served");
    check(running_counts().steps == before.steps && running_counts().skipped == before.skipped, "a foreign rig was counted");
    // A non-finite XYZ lane from the game is skipped, never written over, and the follow goes on.
    f.given[5] = NAN;
    check(!f.serve(untouched) && running_counts().skipped == before.skipped + 1 && following(), "a non-finite supplied target was not skipped");
    f.given[5] = .25f;
    check(f.serve(out) && following(), "the step after a skipped one was not served");
    check(test_facts::forbidden_links == 0 && reuse_native.calls.empty(), "a follow installed a hook or wrote to the body");
    stop_follow(owner, f.handle);
}

// (d) While another thread holds the service lock, the callback skips at once and counts it; the
// follow stays.
void follow_skips_a_step_while_the_service_lock_is_held() {
    FollowFixture f;
    check(f.start().empty(), "the contended follow did not start");
    std::atomic<int> phase{0};
    std::thread holder([&] {
        AcquireSRWLockExclusive(&service.lock);
        phase = 1;
        while (phase.load() != 2) std::this_thread::yield();
        ReleaseSRWLockExclusive(&service.lock);
    });
    while (phase.load() != 1) std::this_thread::yield();
    // Nothing here may throw before the holder is let go.
    const auto before = running_counts();
    std::array<float, 16> out{};
    SetLastError(0x7777);
    const bool served = follow_target(f.rig, f.skater_context, &f.given, out);
    const auto error = GetLastError();
    const auto during = running_counts();
    const bool still = following();
    phase = 2;
    holder.join();
    check(!served && during.skipped == before.skipped + 1 && during.steps == before.steps && still,
        "a held service lock did not make the callback skip, or ended the follow");
    check(error == 0x7777, "a skipped step changed LastError");
    check(f.serve(out) && bit_equal(out, f.expected(follow_seat)), "the step after the lock came free was not served");
    stop_follow(owner, f.handle);
}

// (e) The lease runs out 500 ms after the last call. The callback stops serving but never ends the
// follow; follow_check ends it, the owner's next call is told once, and the call after starts again.
void follow_lease_runs_out_and_is_reported_once() {
    FollowFixture f;
    std::array<float, 16> out{};
    check(f.start().empty(), "the leased follow did not start");
    f.advance(body_follow::lease_ms - 1);
    check(f.serve(out), "a step inside the lease was not served");
    f.advance(1);
    const auto before = follow_stats();
    check(!f.serve(out) && following(), "a step past the lease was served, or the callback ended the follow");
    follow_check(follow_clear);
    const auto ended = follow_stats();
    check(!following() && ended.ends == before.ends + 1 && ended.last_reason == Reason::expired, "follow_check did not end an expired lease");
    check(f.start() == "expired", "the expiry was not reported to the owner's next call");
    check(f.start().empty() && following() && f.serve(out), "the call after the report did not start a follow again");
    // A late call with no follow_check in between is told too, never renewed over the gap.
    f.advance(body_follow::lease_ms + 100);
    check(f.start() == "expired" && !following(), "a call after the lease ran out renewed it");
    check(f.start().empty(), "the call after a late expiry did not start again");
    stop_follow(owner, f.handle);
}

// (f) A renewal at +400 ms keeps the follow past the first 500 ms and leaves the published rig and
// the counts alone; a new attachment shows in the next target; only a new start resets the counts.
void follow_renewal_extends_the_lease_and_takes_a_new_attachment() {
    FollowFixture f;
    std::array<float, 16> out{};
    check(f.start().empty() && f.serve(out), "the renewed follow did not start");
    const auto rig_before = followed_rig.load();
    f.advance(400);
    check(f.start().empty() && followed_rig.load() == rig_before, "a renewal was refused or republished the rig");
    check(follow_record.deadline.load() == test_clock::now.load() + body_follow::lease_ms, "a renewal did not move the lease to 500 ms after it");
    f.advance(200);
    check(f.serve(out) && bit_equal(out, f.expected(follow_seat)), "a renewed follow was not served past its first lease");
    follow_check(follow_clear);
    check(following(), "a renewed follow ended at its first lease");
    const auto counted = running_counts();
    check(counted.steps == 2 && counted.skipped == 0, "a renewal reset or lost the step counts");
    check(f.start(follow_moved).empty() && followed_rig.load() == rig_before, "a new attachment was refused or republished the rig");
    check(f.serve(out) && bit_equal(out, f.expected(follow_moved)) && !bit_equal(out, f.expected(follow_seat)),
        "the next target did not use the new attachment");
    f.given[0] = NAN;
    check(!f.serve(out), "a non-finite supplied target was served");
    f.given[0] = -1;
    check(running_counts().steps == 3 && running_counts().skipped == 1, "the follow's steps and skips were not counted");
    stop_follow(owner, f.handle);
    check(follow_stats().steps == 3 && follow_stats().skipped == 1, "a stop lost the last follow's counts");
    check(f.start().empty(), "a stopped follow could not start again");
    const auto restarted = running_counts();
    check(restarted.steps == 0 && restarted.skipped == 0, "a new start kept the last follow's counts");
    stop_follow(owner, f.handle);
}

// (g) Releasing the body ends the follow through retire(), reported once; release_all, the VM
// closing, leaves no reason waiting for a VM that is gone; a body quarantined without retire()
// ends the follow at its owner's next call.
void follow_ends_when_its_body_is_released() {
    {
        FollowFixture f;
        check(f.start().empty(), "the released follow did not start");
        const auto before = follow_stats();
        check(release(owner, f.handle).empty() && !following() && followed_rig.load() == 0, "release did not end the follow");
        const auto after = follow_stats();
        check(after.ends == before.ends + 1 && after.last_reason == Reason::body_unavailable, "release did not end the follow as body_unavailable");
        // The next call would answer body_unavailable for a released body anyway, so the report
        // itself is what shows the end was kept for the owner.
        const auto& reported = follow_ended[f.handle.slot];
        check(reported.owner == owner && reported.handle == f.handle && reported.reason == Reason::body_unavailable,
            "the release left no report for the owner's next call");
        std::array<float, 16> out{};
        check(!f.serve(out), "a released body still carried the skater");
        check(f.start() == "body_unavailable" && follow_ended[f.handle.slot].reason == Reason::none, "the release was not reported once");
        check(f.start() == "body_unavailable" && !following(), "a released body could be followed again");
    }
    {
        // produce() quarantines a slot whose native setter failed without retire(), so the follow is
        // still published until the client thread sees it; the next call, a renewal by its own words,
        // ends it.
        FollowFixture f;
        check(f.start().empty(), "the follow for the quarantined body did not start");
        const auto before = follow_stats();
        f.slot().quarantined = f.slot().reuse_barred = true;
        f.slot().active = false;
        check(following(), "quarantining the slot ended the follow by itself");
        check(f.start() == "body_unavailable" && !following() && follow_stats().ends == before.ends + 1 &&
            follow_stats().last_reason == Reason::body_unavailable, "a renewal for a quarantined body did not end the follow");
        check(follow_ended[f.handle.slot].reason == Reason::none, "an end told at once was left to report");
    }
    {
        FollowFixture f;
        check(f.start().empty(), "the follow for release_all did not start");
        release_all(owner);
        check(!following() && follow_stats().last_reason == Reason::body_unavailable, "release_all did not end the follow");
        check(follow_ended[0].reason == Reason::none, "release_all left a reason waiting for its closed VM");
        check(f.start() == "body_unavailable", "a body release_all retired could be followed");
    }
}

// (h) A world change ends the follow on the next tick. The teleport byte makes the callback skip
// at once; a tick that sees it retires the body, and a teleport over before any tick sees it is
// still caught by the callback's latch, which follow_check ends as teleporting, reported once. A
// call that is not a plain renewal, made before any tick, finds the body not fresh and ends it.
void follow_ends_on_a_world_change_or_a_teleport() {
    {
        FollowFixture f;
        check(f.start().empty(), "the follow for the world change did not start");
        const auto other_world = f.arena.take(0x1000);
        put(other_world + pb::store_offset, f.state);
        put(f.context + test_world_field, other_world);
        const auto before = follow_stats();
        f.advance(16);
        check(!following() && follow_stats().ends == before.ends + 1 && follow_stats().last_reason == Reason::body_unavailable,
            "a world change and a tick did not end the follow");
        const auto& reported = follow_ended[f.handle.slot];
        check(reported.owner == owner && reported.handle == f.handle && reported.reason == Reason::body_unavailable,
            "a world change left no report for the owner's next call");
        check(f.start() == "body_unavailable" && follow_ended[f.handle.slot].reason == Reason::none,
            "a follow ended by a world change was not reported once");
    }
    {
        FollowFixture f;
        std::array<float, 16> out{};
        check(f.start().empty(), "the follow for the teleport did not start");
        put(f.entity + r::entity_teleport, std::uint8_t{1});
        const auto before = running_counts();
        check(!f.serve(out) && following() && running_counts().skipped == before.skipped + 1,
            "a step during a teleport was served, or the callback ended the follow");
        f.advance(16);
        check(!following() && follow_stats().last_reason == Reason::body_unavailable, "the tick during a teleport did not end the follow");
        const auto& reported = follow_ended[f.handle.slot];
        check(reported.owner == owner && reported.handle == f.handle && reported.reason == Reason::body_unavailable,
            "a teleport's tick left no report for the owner's next call");
        check(f.start() == "body_unavailable" && follow_ended[f.handle.slot].reason == Reason::none,
            "a follow ended by a teleport was not reported once");
    }
    {
        // Before any tick sees the teleport, a call with a new attachment (so not the renewal's fast
        // path) finds its own follow's body no longer fresh and ends it, told at once.
        FollowFixture f;
        check(f.start().empty(), "the follow for the call during a teleport did not start");
        put(f.entity + r::entity_teleport, std::uint8_t{1});
        const auto before = follow_stats();
        check(f.start(follow_moved) == "body_unavailable" && !following() && follow_stats().ends == before.ends + 1 &&
            follow_stats().last_reason == Reason::body_unavailable, "a call during a teleport did not end the follow");
        check(follow_ended[f.handle.slot].reason == Reason::none, "an end told at once was left to report");
    }
    {
        FollowFixture f;
        std::array<float, 16> out{};
        check(f.start().empty(), "the follow for the short teleport did not start");
        put(f.entity + r::entity_teleport, std::uint8_t{1});
        check(!f.serve(out) && following(), "a step during a teleport was served, or the callback ended the follow");
        put(f.entity + r::entity_teleport, std::uint8_t{0});
        const auto before = follow_stats();
        follow_check(follow_clear);
        check(!following() && follow_stats().ends == before.ends + 1 && follow_stats().last_reason == Reason::teleporting,
            "a teleport the callback saw did not end the follow at the next check");
        check(f.start() == "teleporting", "the teleport was not reported to the owner's next call");
        check(f.start().empty() && f.serve(out), "the call after the teleport's report did not start again");
        follow_check(follow_clear);
        check(following(), "a new follow inherited the last one's teleport");
        stop_follow(owner, f.handle);
    }
}

// (i) One follow per process: another owner's body and a second body of the same owner are busy,
// and busy leaves nothing behind. Each slot keeps its own ended reason, so one owner's end never
// overwrites another's before it is read. The extra slots share the seeded native body, a fixture
// shortcut: each slot's handle and owner are its own.
void one_follow_per_process_and_one_reason_per_slot() {
    FollowFixture f;
    constexpr std::uint64_t other = owner + 1;
    auto& theirs = service.slots[1];
    theirs = f.slot();
    theirs.owner = other;
    theirs.handle = {50, 1};
    auto& second = service.slots[2];
    second = f.slot();
    second.handle = {51, 2};
    const Handle their_handle = theirs.handle, second_handle = second.handle;
    std::array<float, 16> out{};
    check(f.start().empty(), "the first follow did not start");
    check(follow(other, their_handle, follow_seat, follow_clear) == "busy" && follow(owner, second_handle, follow_seat, follow_clear) == "busy",
        "a second follow was let in beside the first");
    check(following() && follow_record.handle == f.handle && f.serve(out), "a busy refusal touched the running follow");
    stop_follow(other, f.handle);
    check(following(), "another owner stopped this owner's follow");
    stop_follow(owner, f.handle);
    check(follow(other, their_handle, follow_seat, follow_clear).empty(), "busy was left to report after the follow it named ended");
    check(f.start() == "busy", "the first owner was not busy behind the second");
    auto focus = follow_clear;
    focus.focused = false;
    auto menu = follow_clear;
    menu.menu_closed = false;
    follow_check(menu);
    check(!following() && follow_ended[1].reason == Reason::menu_open, "the other owner's follow did not end as menu_open");
    check(f.start().empty(), "the first owner could not follow after the other's ended");
    follow_check(focus);
    check(!following() && follow_ended[0].reason == Reason::focus_lost && follow_ended[1].reason == Reason::menu_open,
        "a later end overwrote another slot's reason");
    check(follow(other, their_handle, follow_seat, follow_clear) == "menu_open" && f.start() == "focus_lost",
        "an owner was not told its own ended reason");
    check(f.start().empty(), "the first owner could not start after its report");
    follow_check(focus);
    // Closing the other owner's VM clears only that owner's reasons.
    release_all(other);
    check(follow_ended[0].reason == Reason::focus_lost && f.start() == "focus_lost", "release_all cleared another owner's reason");
}

// (j) Each fact, false alone, refuses a start with its reason and leaves nothing to report; ends a
// running follow through follow_check, reported once; and on a renewal ends it and is told at once.
// The Service's own readiness (here a multiplayer session) ends it as not_ready.
void each_fact_refuses_a_start_and_ends_a_follow_with_its_reason() {
    struct Case { bool body_follow::Facts::* fact; Reason reason; };
    const Case variants[] = {
        {&body_follow::Facts::ready, Reason::not_ready}, {&body_follow::Facts::menu_known, Reason::not_ready},
        {&body_follow::Facts::focused, Reason::focus_lost}, {&body_follow::Facts::menu_closed, Reason::menu_open},
        {&body_follow::Facts::debug_clear, Reason::debug_control}, {&body_follow::Facts::no_teleport, Reason::teleporting},
        {&body_follow::Facts::on_foot, Reason::not_on_foot}};
    FollowFixture f;
    for (const auto& c : variants) {
        auto refused = follow_clear;
        refused.*c.fact = false;
        const std::string reason_name = body_follow::name(c.reason);
        const auto why = reason_name.c_str();
        check_case(f.start(follow_seat, refused) == reason_name && !following(), why, "a false fact let a follow start");
        check_case(f.start().empty(), why, "a refused start left a reason to report");
        auto before = follow_stats();
        follow_check(refused);
        check_case(!following() && follow_stats().ends == before.ends + 1 && follow_stats().last_reason == c.reason, why,
            "follow_check did not end the follow with the fact's reason");
        check_case(f.start() == reason_name, why, "an end through follow_check was not reported");
        check_case(f.start().empty() && following(), why, "the call after the report did not start again");
        before = follow_stats();
        check_case(f.start(follow_seat, refused) == reason_name && !following() && follow_stats().ends == before.ends + 1 &&
            follow_stats().last_reason == c.reason, why, "a false fact on a renewal did not end the follow at once");
        check_case(f.start().empty(), why, "a reason told at once was reported again");
        stop_follow(owner, f.handle);
    }
    check(f.start().empty(), "the follow for the multiplayer case did not start");
    test_facts::multiplayer_active = true;
    follow_check(follow_clear);
    check(!following() && follow_stats().last_reason == Reason::not_ready, "an ineligible client did not end the follow");
    // Eligible again before the calls, so the first not_ready can only be the report.
    test_facts::multiplayer_active = false;
    check(f.start() == "not_ready" && !following(), "the end of an ineligible client was not reported");
    check(f.start().empty() && following(), "the follow did not start again when the client was eligible");
    stop_follow(owner, f.handle);
    test_facts::multiplayer_active = true;
    check(f.start() == "not_ready" && !following(), "an ineligible client could follow");
    test_facts::multiplayer_active = false;
    check(f.start().empty(), "a refused start while ineligible left a reason to report");
    stop_follow(owner, f.handle);
}

// (k) stop_follow ends the follow with nothing to report and leaves the body as it was: active,
// readable, not parked. Only its owner's stop for its handle counts, and a stop also drops an end
// still waiting to be reported.
void stop_follow_ends_quietly_and_leaves_the_body_active() {
    FollowFixture f;
    std::array<float, 16> out{};
    check(f.start().empty() && f.serve(out), "the stopped follow did not start");
    stop_follow(owner + 1, f.handle);
    stop_follow(owner, Handle{f.handle.generation + 1, f.handle.slot});
    check(following(), "a stop for another owner or handle ended the follow");
    const auto before = follow_stats();
    stop_follow(owner, f.handle);
    const auto after = follow_stats();
    check(!following() && after.ends == before.ends + 1 && after.last_reason == Reason::none && follow_ended[0].reason == Reason::none,
        "stop_follow did not end the follow quietly");
    Sample measured;
    check(read(owner, f.handle, measured).empty() && f.slot().active && !f.slot().retained && reuse_native.calls.empty(),
        "stop_follow parked, released or wrote to the body");
    check(!f.serve(out), "a stopped follow still carried the skater");
    stop_follow(owner, f.handle);
    check(follow_stats().ends == after.ends, "a second stop ended something");
    check(f.start().empty(), "a stopped follow could not start again");
    f.advance(body_follow::lease_ms);
    follow_check(follow_clear);
    check(!following() && follow_ended[0].reason == Reason::expired, "the lease did not end the follow");
    stop_follow(owner, f.handle);
    check(follow_ended[0].reason == Reason::none && f.start().empty(), "a stop left the expiry to be reported");
    stop_follow(owner, f.handle);
}

// Only the client thread starts, stops or checks a follow.
void follow_is_refused_off_the_client_thread() {
    FollowFixture f;
    std::string elsewhere;
    std::thread first([&] { elsewhere = follow(owner, f.handle, follow_seat, follow_clear); });
    first.join();
    check(elsewhere == "not_ready" && !following(), "a follow started off the client thread");
    check(f.start().empty(), "the client thread's follow did not start");
    // A call off the client thread while a follow runs is refused by the thread check first thing,
    // before eligible() or any body check, so this thread needs no game context in its TLS.
    std::string during;
    std::thread renewal([&] { during = follow(owner, f.handle, follow_seat, follow_clear); });
    renewal.join();
    check(during == "not_ready" && following() && follow_record.handle == f.handle,
        "a call off the client thread was not refused, or touched the running follow");
    auto refused = follow_clear;
    refused.focused = false;
    std::thread second([&] {
        stop_follow(owner, f.handle);
        follow_check(refused);
    });
    second.join();
    check(following(), "stop_follow or follow_check acted off the client thread");
    stop_follow(owner, f.handle);
}

// callback_current, the callback's only proof that the body is current: a client tick older than
// tick_age_ms, or a native generation that is not the body's, skips the step and counts it, and the
// follow goes on. A step with no supplied target is skipped the same way.
void follow_skips_a_step_it_cannot_prove_current() {
    {
        FollowFixture f;
        std::array<float, 16> out{};
        check(f.start().empty(), "the follow for the stale tick did not start");
        // Inside the lease and after a physics step of its own, but with no client tick for 250 ms: the
        // callback trusts the last tick's readiness for no longer than that.
        test_clock::now += 250;
        f.step();
        const auto before = running_counts();
        check(!f.serve(out) && running_counts().skipped == before.skipped + 1 && running_counts().steps == before.steps && following(),
            "a step after a stale client tick was served, not counted, or ended the follow");
        f.advance(1);
        check(f.serve(out) && running_counts().steps == before.steps + 1, "the step after the next client tick was not served");
        stop_follow(owner, f.handle);
    }
    {
        FollowFixture f;
        std::array<float, 16> out{};
        check(f.start().empty(), "the follow for the foreign generation did not start");
        const auto generation_at = f.body_generations + body_index * sizeof(std::uint32_t);
        put(generation_at, std::uint32_t{body_generation + 1});
        const auto before = running_counts();
        check(!f.serve(out) && running_counts().skipped == before.skipped + 1 && running_counts().steps == before.steps && following(),
            "a step with another native generation was served, not counted, or ended the follow");
        put(generation_at, body_generation);
        check(f.serve(out) && bit_equal(out, f.expected(follow_seat)) && running_counts().steps == before.steps + 1,
            "the step after the generation came back was not served");
        stop_follow(owner, f.handle);
    }
    {
        FollowFixture f;
        std::array<float, 16> out{};
        check(f.start().empty(), "the follow for the missing target did not start");
        const auto before = running_counts();
        check(!follow_target(f.rig, f.skater_context, nullptr, out) && running_counts().skipped == before.skipped + 1 &&
            running_counts().steps == before.steps && following(), "a step with no supplied target was served, not counted, or ended the follow");
        stop_follow(owner, f.handle);
    }
}

// The end-of-follow log line's counts are the ended follow's: a stop after served and skipped steps,
// then a new start and a served step in the same tick, leave follow_stats() with the stopped
// follow's counts, one more end and no reason.
void follow_stats_keep_the_counts_of_the_follow_that_ended_last() {
    FollowFixture f;
    std::array<float, 16> out{};
    check(f.start().empty() && f.serve(out) && f.serve(out), "the first follow did not start or serve");
    f.given[0] = NAN;
    check(!f.serve(out), "a non-finite supplied target was served");
    f.given[0] = -1;
    const auto before = follow_stats();
    stop_follow(owner, f.handle);
    check(f.start().empty() && running_counts().steps == 0 && running_counts().skipped == 0, "the next follow did not start with its own counts");
    check(f.serve(out) && running_counts().steps == 1, "the next follow's step was not served");
    const auto stats = follow_stats();
    check(stats.ends == before.ends + 1 && stats.steps == 2 && stats.skipped == 1 && stats.last_reason == Reason::none,
        "follow_stats() did not keep the counts of the follow that ended last");
    stop_follow(owner, f.handle);
}

// The followed rig's step under another skater context is a step of this follow the callback cannot
// serve: left alone, counted as skipped, and the follow goes on. A rig that is not followed is not
// this follow's step and stays uncounted.
void follow_counts_a_followed_rig_with_another_context_as_skipped() {
    FollowFixture f;
    std::array<float, 16> out{};
    check(f.start().empty(), "the follow for another context did not start");
    const auto before = running_counts();
    check(!f.serve(out, f.rig + 0x10) && running_counts().skipped == before.skipped && running_counts().steps == before.steps,
        "a rig that is not followed was served or counted");
    check(!f.serve(out, 0, f.skater_context + 0x10) && running_counts().skipped == before.skipped + 1 &&
        running_counts().steps == before.steps && following(), "the followed rig under another context was served, not counted, or ended the follow");
    check(f.serve(out) && bit_equal(out, f.expected(follow_seat)), "the step after another context was not served");
    stop_follow(owner, f.handle);
}
