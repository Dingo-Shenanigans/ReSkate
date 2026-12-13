// A body's collision preset over the actual Service, with body_reuse_source_fixture.inc's
// recording setters. The masks are written out as numbers here, not taken from the Build header,
// so a swapped or changed constant fails these cases: "world" is the 0x101 every owned body has
// had, "camera" the camera query filter 0x40080303.
constexpr std::uint32_t world_mask = 0x101, camera_mask = 0x40080303;
// The same calls with each arming write of the world mask replaced by another mask.
std::vector<std::string> armed_with(std::vector<std::string> calls, std::uint32_t mask) {
    for (auto& call : calls)
        if (call.starts_with("collides ") && call.ends_with(" 257")) call = call.substr(0, call.size() - 3) + std::to_string(mask);
    return calls;
}
std::uint32_t collides_of(const Fixture& f, std::uint32_t shape) { return load<std::uint32_t>(f.collisions + std::uintptr_t{shape} * 4); }
std::uint32_t category_of(const Fixture& f, std::uint32_t shape) { return load<std::uint32_t>(f.categories + std::uintptr_t{shape} * 4); }
void set_collides(Fixture& f, std::uint32_t shape, std::uint32_t mask) { put(f.collisions + std::uintptr_t{shape} * 4, mask); }
// Whether the service takes this active slot's shape as its own, as each of its checks asks.
bool accepted(const Slot& s) { return pool_current(s, true) && producer_owner(s, s.body) && shape_current(s, 0); }
bool refused(const Slot& s) { return !pool_current(s, true) && !producer_owner(s, s.body) && !shape_current(s, 0); }

// The Build header's presets are the masks the game was seen with, and camera is the park
// editor's camera query filter itself, so the two cannot drift apart.
void collision_preset_masks_are_the_build_headers() {
    check(r::safe_world_collisions == world_mask && r::camera_solid_collisions == camera_mask &&
        r::camera_solid_collisions == addr::park_editor::camera_query_filter, "a collision preset's mask is not the one found in the game");
    check(collision_mask(CollisionPreset::world) == world_mask && collision_mask(CollisionPreset::camera) == camera_mask,
        "a preset is not mapped to its own mask");
    check(collision_mask(static_cast<CollisionPreset>(2)) == 0, "an unnamed preset was given a mask");
}

// A definition that names no preset is created, checked and refused exactly as before.
void the_world_preset_writes_and_checks_todays_mask() {
    ReuseFixture f;
    check(f.definition.collision == CollisionPreset::world, "the fixture's definition names a preset");
    Handle out;
    check(create(owner, f.definition, out).empty() && out.slot == 1, "a world body was not created");
    check_calls(allocation_writes(0, 0), "a world body no longer writes today's creation");
    auto& s = service.slots[1];
    check(collides_of(f, 0) == world_mask && category_of(f, 0) == 0 && accepted(s), "a world body does not carry and keep 0x101");
    Sample sample;
    check(read(owner, out, sample).empty(), "a world body could not be read");
    set_collides(f, 0, 0);
    check(refused(s) && !read(owner, out, sample).empty(), "an active world body with a zero mask was taken as current");
    // The camera mask is not a world body's: refused as any wrong mask is.
    set_collides(f, 0, camera_mask);
    check(refused(s) && !read(owner, out, sample).empty(), "a world body with the camera mask was taken as current");
    set_collides(f, 0, camera_mask | world_mask);
    check(refused(s), "a world body with both masks was taken as current");
    set_collides(f, 0, world_mask);
    check(accepted(s) && read(owner, out, sample).empty(), "a world body with its own mask back was refused");
    // The seeded world body is refused under the camera mask too, by the producer's own check.
    set_collides(f, shape_index, camera_mask);
    check(refused(f.slot()), "the seeded world body with the camera mask was taken as current");
    set_collides(f, shape_index, world_mask);
    check(accepted(f.slot()), "the seeded world body was refused with its own mask");
}

// "camera" writes 0x40080303 where "world" writes 0x101, and every later check wants it.
void the_camera_preset_writes_and_checks_its_own_mask() {
    ReuseFixture f;
    auto d = f.definition;
    d.collision = CollisionPreset::camera;
    Handle out;
    check(create(owner, d, out).empty() && out.slot == 1, "a camera body was not created");
    check_calls(armed_with(allocation_writes(0, 0), camera_mask), "a camera body did not arm with the camera mask alone");
    auto& s = service.slots[1];
    check(s.definition.collision == CollisionPreset::camera, "the slot lost its preset");
    check(collides_of(f, 0) == camera_mask && category_of(f, 0) == 0 && accepted(s), "a camera body does not carry and keep its mask");
    Sample sample;
    check(read(owner, out, sample).empty(), "a camera body could not be read");
    // Its commands are produced: the producer's check wants the camera mask on this body.
    Command command;
    command.epoch = sample.epoch;
    command.force = {0, 10, 0};
    std::uint64_t sequence{};
    check(submit(owner, out, command, sequence).empty() && sequence, "a camera body's command was refused");
    f.step();
    reuse_native.calls.clear();
    NativeHandle incoming = s.body;
    produce(&incoming, s.anchor.wrappers[0]);
    check_calls({"force 0", "torque 0"}, "a camera body's command was not produced");
    check(s.active && !s.quarantined, "producing a camera body's command quarantined it");
    set_collides(f, 0, 0);
    check(refused(s) && !read(owner, out, sample).empty(), "an active camera body with a zero mask was taken as current");
    for (const auto wrong : {world_mask, camera_mask | 4U, camera_mask & ~1U, 0xFFFFFFFFU}) {
        set_collides(f, 0, wrong);
        check(refused(s), "a camera body with another mask was taken as current");
    }
    set_collides(f, 0, camera_mask);
    check(accepted(s), "a camera body with its own mask back was refused");
}

// A setter can return normally but leave the shape parked or armed with the wrong preset.
void an_arming_write_that_did_not_hold_is_refused() {
    const std::pair<CollisionPreset, std::uint32_t> arming[] = {
        {CollisionPreset::world, camera_mask}, {CollisionPreset::camera, world_mask},
        {CollisionPreset::world, 0}, {CollisionPreset::camera, 0}};
    for (const auto& c : arming) {
        ReuseFixture f;
        auto d = f.definition;
        d.collision = c.first;
        const auto armed = "collides 0 " + std::to_string(collision_mask(c.first));
        const auto left = c.second;
        reuse_native.after = [&f, armed, left](const std::string& call) { if (call == armed) set_collides(f, 0, left); };
        Handle out{9, 9};
        check(create(owner, d, out).starts_with("partial native body creation") && out == Handle{},
            "an arming write that left a zero or incorrect collision mask was accepted");
        reuse_native.after = {};
        for (const auto& call : reuse_native.calls)
            check(call != "motion 0 3" && call != "wake 0", "a new body was made dynamic with the wrong mask");
        const auto& s = service.slots[1];
        check(s.creation_failed && !s.active && s.retained, "a failed arming write left an active body");
    }
}

// A parked shape already has a zero mask. A setter that silently leaves it there must
// fail re-activation before the body moves, without falling back to a new allocation.
void reuse_refuses_an_arming_write_that_left_zero() {
    for (const auto preset : {CollisionPreset::world, CollisionPreset::camera}) {
        ReuseFixture f;
        f.park_slot();
        auto d = f.definition;
        d.collision = preset;
        const auto armed = "collides " + std::to_string(shape_index) + " " + std::to_string(collision_mask(preset));
        reuse_native.after = [&f, armed](const std::string& call) { if (call == armed) set_collides(f, shape_index, 0); };
        Handle out{9, 9};
        CreateReport report;
        check(create(owner, d, out, true, report) == "body_reactivation_failed" && out == Handle{},
            "a parked body came back with a zero collision mask");
        reuse_native.after = {};
        for (const auto& call : reuse_native.calls)
            check(call != "motion 3 3" && call != "wake 3", "a reused body was made dynamic with a zero mask");
        const auto& s = f.slot();
        check(s.creation_failed && !s.active && s.retained && s.quarantined && s.reuse_barred && no_slot_beyond(1),
            "a failed arming write on reuse escaped quarantine or allocated another body");
    }
}

// A later write can undo a mask that already passed its own readback.
void arming_rechecks_every_shape_through_wake() {
    struct Loss { const char* after; std::uint32_t shape; const char* forbidden; };
    const Loss losses[] = {{"collides 1 257", 0, "motion 0 3"}, {"motion 0 3", 1, "wake 0"}, {"wake 0", 1, nullptr}};
    for (const auto& loss : losses) {
        ReuseFixture f;
        auto d = f.definition;
        d.count = 2;
        d.capsules[1] = d.capsules[0];
        bool changed{};
        reuse_native.after = [&](const std::string& call) {
            if (call == loss.after) {
                set_collides(f, loss.shape, 0);
                changed = true;
            }
        };
        Handle out{9, 9};
        check_case(create(owner, d, out).starts_with("partial native body creation") && changed && out == Handle{},
            loss.after, "a shape lost its mask during arming without failing creation");
        reuse_native.after = {};
        if (loss.forbidden) for (const auto& call : reuse_native.calls)
            check_case(call != loss.forbidden, loss.after, "arming continued after a shape lost its mask");
    }
}

// Cleanup is the same for either preset: categories and mask go to 0. A mask that is neither 0
// nor the slot's own preset's is not cleaned up as if it were the body's.
void release_parks_a_camera_body_to_zero_masks() {
    {
        ReuseFixture f;
        auto d = f.definition;
        d.collision = CollisionPreset::camera;
        Handle out;
        check(create(owner, d, out).empty(), "a camera body was not created");
        reuse_native.calls.clear();
        check(release(owner, out).empty(), "a camera body was not released");
        check_calls({"categories 0 0", "collides 0 0", "clear_force 0", "clear_torque 0", "linear 0", "angular 0", "motion 0 2"},
            "a camera body did not park in park()'s order");
        const auto& s = service.slots[1];
        check(collides_of(f, 0) == 0 && category_of(f, 0) == 0 && s.retained && !s.quarantined &&
            s.parked_world == service.world_generation, "a camera body did not park cleanly to zero masks");
    }
    {
        ReuseFixture f;
        auto d = f.definition;
        d.collision = CollisionPreset::camera;
        Handle out;
        check(create(owner, d, out).empty(), "a camera body was not created");
        set_collides(f, 0, world_mask);
        reuse_native.calls.clear();
        check(!release(owner, out).empty(), "a camera body with the world mask was released as clean");
        const auto& s = service.slots[1];
        check(reuse_native.calls.empty() && s.quarantined && s.parked_world == 0 && collides_of(f, 0) == world_mask,
            "a camera body with the world mask was parked as if it were its own");
    }
}

// A parked body keeps its shape, not its preset. park() leaves its mask 0 and the witness wants 0,
// so re-activation arms it with the preset asked for now, either way.
void reuse_arms_the_preset_asked_for_now() {
    {
        // A world body parked, brought back as a camera body.
        ReuseFixture f;
        f.park_slot();
        auto d = f.definition;
        d.collision = CollisionPreset::camera;
        Handle out;
        CreateReport report;
        check(create(owner, d, out, true, report).empty() && report.origin == Origin::reused && out.slot == 0,
            "a parked world body did not come back as a camera body");
        check_calls(armed_with(reactivation_writes, camera_mask), "a world body brought back as camera did not arm with the camera mask");
        const auto& s = f.slot();
        check(s.definition.collision == CollisionPreset::camera && collides_of(f, shape_index) == camera_mask && accepted(s),
            "a world body brought back as camera does not keep the camera mask");
        Sample sample;
        check(read(owner, out, sample).empty(), "a world body brought back as camera could not be read");
    }
    {
        // A camera body parked, brought back as a world body, then as a camera body again.
        ReuseFixture f;
        auto camera = f.definition;
        camera.collision = CollisionPreset::camera;
        Handle first, second, third;
        check(create(owner, camera, first).empty() && first.slot == 1, "a camera body was not created");
        check(release(owner, first).empty(), "a camera body was not released");
        f.step();
        f.step();
        reuse_native.calls.clear();
        CreateReport report;
        check(create(owner, f.definition, second, true, report).empty() && report.origin == Origin::reused && second.slot == 1,
            "a parked camera body did not come back as a world body");
        check_calls(reactivation_writes_of(0, 0), "a camera body brought back as world did not arm with 0x101");
        const auto& s = service.slots[1];
        check(s.definition.collision == CollisionPreset::world && collides_of(f, 0) == world_mask && accepted(s),
            "a camera body brought back as world does not keep 0x101");
        check(release(owner, second).empty(), "the world body was not released");
        f.step();
        f.step();
        reuse_native.calls.clear();
        check(create(owner, camera, third, true, report).empty() && report.origin == Origin::reused && third.slot == 1,
            "a parked body did not come back as a camera body again");
        check_calls(armed_with(reactivation_writes_of(0, 0), camera_mask), "the second re-activation did not arm with the camera mask");
        check(s.definition.collision == CollisionPreset::camera && collides_of(f, 0) == camera_mask && accepted(s),
            "a body brought back as camera again does not keep the camera mask");
    }
    {
        // A parked shape that carries the camera mask was not left by park(): changed, never reused.
        ReuseFixture f;
        f.park_slot();
        set_collides(f, shape_index, camera_mask);
        auto d = f.definition;
        d.collision = CollisionPreset::camera;
        Handle out;
        CreateReport report;
        (void)create(owner, d, out, true, report);
        check(report.origin == Origin::allocated && report.miss == ReuseMiss::parked_body_changed && !reuse_touched_seeded() &&
            f.slot().reuse_barred, "a parked shape with the camera mask was re-activated");
    }
}

// Any other value is no definition: refused before a slot or a native call.
void an_unnamed_preset_is_refused_before_anything() {
    ReuseFixture f;
    for (const auto raw : {2, 0xff}) {
        auto d = f.definition;
        d.collision = static_cast<CollisionPreset>(raw);
        Handle out{3, 3};
        CreateReport report;
        check(create(owner, d, out) == "invalid body definition" && out == Handle{}, "an unnamed preset was created");
        check(create(owner, d, out, true, report) == "invalid body definition" && out == Handle{}, "an unnamed preset was reused");
    }
    check(reuse_native.calls.empty() && no_slot_beyond(1), "an unnamed preset reached a native call or a slot");
}
