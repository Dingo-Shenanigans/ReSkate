#pragma once
#include "launches.h"
#include "offboard_flight.h"
#include "rigid_bodies.h"
#include <array>
#include <cstdint>

namespace dingosdk::game::build::v20260929::skater_warp_fields {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// What the local skater's physics keeps from one step to the next about where it is and how it moves, for a warp (a
// rigid move and turn of the skater; Extension/Skater/client_noclip.cpp). Read in the game's code on 2026-12-16.
//
// The game works speeds out from places it kept the step before: (place now - place before) / step. A place moved with
// the warp and its "before" left behind reads as a speed of the whole jump; a speed or direction moved but not turned
// still points the way the skater was going at the way in. Each field below is the source the game keeps between
// steps (its copies in the physics context are rebuilt from these each step by the post-step, 0x47d7ac0).
enum class Kind : std::uint8_t {
    place,     // a world point: moved and turned with the skater
    direction, // a world vector (a velocity, a heading): turned
    turn_step, // a rotation over one step as a quaternion (x, y, z, w): turned as R q R^-1
};
enum class Object : std::uint8_t {
    core,    // the skater's physics core
    rig,     // the rig wrapper, [core + 0x438]
    contact, // the contact object, [core + 0x430]
    air,     // the physics air state's object (200), [core + 0x2f8]
    known_air, // Known Air's object (201), [core + 0x308]
    frames,  // the board's frames, [rig + 0x59b0] (launches.h)
    context, // the physics context, [core + 0x3c0]
    hub2,    // the third of the core's hub of state objects, [[core + 0x3b8] + 0x10] (core_hub)
    plant,   // the block a footplant or a boneless flies the skater by, while the skater is in one (plant_place on)
    plant_up, // the up a footplant turns its board to (footplant_up), while the skater is in one
};
struct Field {
    Object object;
    std::uint32_t offset;
    std::uint8_t count;   // entries
    std::uint16_t stride; // bytes between entries
    Kind kind;
    bool board; // the board's: written on the board only (off it the board may lie where it was left)
};
// The core keeps one object per physics state and switches between them (0x1447d3fa0: 200 at +0x2f8, 201 at +0x308; the
// one in use at +0x3b0).
inline constexpr std::uintptr_t core_rig = rigid_bodies::core_rig, core_contact = 0x430, core_air = 0x2f8, core_known_air = 0x308, rig_frames = 0x59b0;
// The sizes the core makes those two state objects with (0x1447be5d0: 0x990 for the air state, 0x4e0 for Known Air).
inline constexpr std::size_t air_size = 0x990, known_air_size = 0x4e0;
// The physics air state's own flight through a trick (below, its place and velocity): a byte, 1 while it flies, and its gravity.
// The number is the one the trainer writes for on foot (launches.h: foot_gravity) when the trick starts in the state, the
// game's own when the state was entered flying (0x14482be90).
inline constexpr std::uintptr_t air_flies = 0x96d, air_gravity = 0x930;
// The footplant (601, table 0x1465dadb0) and the boneless (602, 0x1465dac80), read 2026-12-23. Both step the skater with
// 0x14481f630 from a block of their own: a place, the offset from it to the context's place, a velocity, the ground's normal
// and a byte for the foot on the ground. Foot up, the next place is the centre of mass now moved on by that velocity and
// gravity; foot down, the place of the step before counts too. The foot is looked for at every step with a ray along the
// skater's own up. Left at the way in, a skater that went down through one floor's opening and came up out of another's went
// on down, back into the opening and out of the world. The boneless keeps the block in its state object, the footplant in an
// object of its own (the core's +0x3f8 too) with the up its board's frames are turned to, taken from the landing it went for
// (0x1447fc910; zero once it is over, 0x1447fbeb0). A state makes its block anew when it starts.
inline constexpr std::uintptr_t core_footplant = 0x378, core_boneless = 0x380;
inline constexpr std::uintptr_t footplant_object = 0x48, footplant_block = 0x240, footplant_up = 0x150, boneless_block = 0x50;
inline constexpr std::uint32_t plant_place = 0x0, plant_offset = 0x10, plant_velocity = 0x20, plant_normal = 0x30, plant_planted = 0x40;
inline constexpr std::array<Field, 34> fields{{
    // The rig's record of its bodies (constructed in 0x4764d20 at rig + 0x2f20; filled from the bodies by 0x4776bb0 at the
    // start of each physics step): each body's place the step before, its velocity worked out from it, and the change in
    // that velocity. 0x47695e0 reads the velocities of the hips, the spine and the feet.
    {Object::rig, 0x3c40, 26, 0x10, Kind::place, false},
    {Object::rig, 0x3de0, 26, 0x10, Kind::direction, false},
    {Object::rig, 0x3f80, 26, 0x10, Kind::direction, false},
    // The centre of mass (0x4777b60) and its velocity. The next state's mover reads the centre before it is worked out
    // again (0x4770870 sets two frames from it).
    {Object::rig, 0x57a0, 1, 0x10, Kind::place, false},
    {Object::rig, 0x57c0, 1, 0x10, Kind::direction, false},
    // The pelvis's anchor, from which the on-foot movers build the root (0x4773e40, 0x4774f50, 0x477a810).
    {Object::rig, 0x5780, 1, 0x10, Kind::place, false},
    // The motion target's velocity (0x476a610: its place now less +0x5870, over the step) and its turn over the step
    // (its rotation times the conjugate of +0x5890). The core reads both (0xff1e00, 0x102cbe0).
    {Object::rig, 0x5860, 1, 0x10, Kind::direction, false},
    {Object::rig, 0x5880, 1, 0x10, Kind::turn_step, false},
    // A direction the pose update works out each step from the board's first frame (0x476f370), against which it
    // measures the skater's turn over the step.
    {Object::rig, 0x4170, 1, 0x10, Kind::direction, false},
    // The support place the step before (the post-step: core + 0x110 = the place now less this one), that difference,
    // and the velocity smoothed from it (+0x120: 0.95 of the last plus 0.05 of the difference over the step; copied to
    // the context's +0x450, +0x470). On the board the place is the board's; off it (the post-step's state 500) it is the
    // skater's own, the context's +0x7a0, and it is kept on while the skater is on the ground: written off the board too
    // (left at the way in, the first step on the ground after a warp reads the whole jump as the difference).
    {Object::core, 0xf0, 1, 0x10, Kind::place, false},
    {Object::core, 0x110, 1, 0x10, Kind::direction, false},
    {Object::core, 0x120, 1, 0x10, Kind::direction, false},
    // The board's heading the step before, from which its turn rate (core + 0x160) is worked out.
    {Object::core, 0x150, 1, 0x10, Kind::direction, true},
    // A direction the contact object smooths over the steps.
    {Object::contact, 0xe0, 1, 0x10, Kind::direction, true},
    // The physics air state (its step, 0x1448347b0): through a trick it flies the skater itself, a place (+0x910) and a
    // velocity (+0x920) taken from the context's +0x4e0 when the trick starts, moved on each step by its gravity (+0x930,
    // the world's down: left as it is), and the on-foot mover is given that place, from which the motion target the
    // rider is driven to is built. Left at the way in, the rider was pulled back across the gap for a step (2026-12-16:
    // 160 to 517 m/s in the step after every warp that tilted the skater).
    {Object::air, 0x910, 1, 0x10, Kind::place, true},
    {Object::air, 0x920, 1, 0x10, Kind::direction, true},
    // And its other two kept vectors (read 2026-12-16): a velocity taken from the context's +0x480 when it starts
    // (0x14482be90) with gravity added to it each step, and the board's direction it measures the skater's lean against
    // (+0x950, written each step from the last).
    {Object::air, 0x950, 1, 0x10, Kind::direction, true},
    {Object::air, 0x980, 1, 0x10, Kind::direction, true},
    // Known Air (its step, 0x144822230): the ups its board's frames are turned toward (+0x2f0, built again each step from
    // +0x2e0 and +0x300, the ups it took off and lands with), and the place the rider is put along its path (+0x3a0) with
    // the offset added to that path (+0x390). A turn about the upright leaves an up as it is; a tilt did not.
    {Object::known_air, 0x2e0, 1, 0x10, Kind::direction, true},
    {Object::known_air, 0x2f0, 1, 0x10, Kind::direction, true},
    {Object::known_air, 0x300, 1, 0x10, Kind::direction, true},
    {Object::known_air, 0x390, 1, 0x10, Kind::direction, true},
    {Object::known_air, 0x3a0, 1, 0x10, Kind::place, true},
    // Its frame from the take-off (0x144817f30: three rows at +0x350, built from the context's +0x4b0 and +0x3a0, its
    // place left zero) and the context's +0x4b0 as it was then (+0x3d0).
    {Object::known_air, 0x350, 3, 0x10, Kind::direction, true},
    {Object::known_air, 0x3d0, 1, 0x10, Kind::direction, true},
    // The direction the skater was going the step before (0x140ff1e00: the animation is given the turn from it to the
    // direction now, over the step, as the skater's turn rate, and then it is overwritten). Left, a warp that turned the
    // skater read as a turn of the whole angle in one step.
    {Object::core, 0x5d0, 1, 0x10, Kind::direction, false},
    // The velocity at the last take-off (0x1447dda10, before each step: when the hub's third object flags a take-off,
    // +0x1fa, the core's +0x130 is set from its +0x90; the count of steps since, +0x17c, starts again; the context's +0x5f0
    // is set from the core's every step). For the first twelve steps of the air state (0x1448347b0) the board's velocity
    // is set to it plus gravity over the steps since (0x14482aac0; the way the board goes kept where it differs by 3 m/s
    // or more across, its speed then no more than that one's). Left, a warp in those steps that turned the way up or the
    // way across set the board going the way in's again.
    {Object::core, 0x130, 1, 0x10, Kind::direction, false},
    {Object::context, 0x5f0, 1, 0x10, Kind::direction, false},
    {Object::hub2, 0x90, 1, 0x10, Kind::direction, false},
    // The board's frames: the two up filters fed from its up each step (0x144752bc0; the one at +0x780 is turned with the
    // frames, launches.h), their last input, filtered error, output change and input change. Left, the first step after a
    // tilt read the whole tilt as the input's jump.
    {Object::frames, 0x800, 4, 0x10, Kind::direction, true},
    {Object::frames, 0x860, 4, 0x10, Kind::direction, true},
    // The plant's block: its place, then its offset, its velocity and the normal; and the footplant's up.
    {Object::plant, plant_place, 1, 0x10, Kind::place, true},
    {Object::plant, plant_offset, 3, 0x10, Kind::direction, true},
    {Object::plant_up, 0x0, 1, 0x10, Kind::direction, true},
}};
// The skater's smoothed place (read 2026-12-16): a spring the animation side moves each step toward the place the hub
// keeps (0x140ff6780 calls 0x141005030 on core + 0x4090), its place at +0, its velocity at +0x10 and an error it filters
// at +0x20 (world vectors), started by the byte at +0x30 (zero: the next step puts it at its target at once, velocity and
// error back to their defaults; the game clears it on its own resets). It is sent on each step with its velocity
// (0x14102cbe0 copies +0x4090..+0x40af out, beside the camera's own work). Left at the way in, it came on behind the
// skater from there.
inline constexpr std::uintptr_t core_smoother = 0x4090, smoother_velocity = 0x10, smoother_error = 0x20, smoother_started = 0x30;
// Farther than this from the skater the smoothed place is not moved with it but started again where the skater is.
inline constexpr float smoother_most = 30.0f;
// The forces the game has queued on the board's bodies for the engine (read 2026-12-16, the game's body synchronizer at
// 0x140fc06b0, which applies them at the bodies' next sync with the engine and empties the lists). A body (its owner at
// +0, which here is the warp's +0x10 on) keeps three lists, each a ring whose head is in the body: forces (+0xe8),
// forces at a point (+0x100) and torques (+0x118). A node: its next at +0, a vector at +0x20 with its frame at +0x30
// (1: the body's own, else the world's), and in the second list a point at +0x40 with its frame at +0x50. The board's
// contact object ([core + 0x430]) keeps the forces it worked out this step at +0x190 (begin) and +0x198 (end), 0x30
// each, the force at +0x10, and copies them to its first body's second list (0x1447ded40). One in the world's frame
// still points the way it did at the way in: turned. (Only the second list is known to hold forces, named
// "SkateboardForce-..." by the game; the other two are left as they are.)
inline constexpr std::uintptr_t body_point_forces = 0x100;
inline constexpr std::uintptr_t force_vector = 0x20, force_frame = 0x30, force_point = 0x40, force_point_frame = 0x50;
inline constexpr std::uintptr_t contact_forces_begin = 0x190, contact_forces_end = 0x198, contact_force_size = 0x30, contact_force_vector = 0x10;
inline constexpr std::size_t force_nodes_most = 64;
// The core's state object ([core + 0x3c8]): the post-step (0x1447d7ac0) copies it into the physics context each step,
// sixteen bytes at a time; these are those copies, (its offset, the context's). A place of the context the warp moved
// whose source here it left at the way in was made again at the way in by the next step (seen 2026-12-16: context+0x9a0
// back where the skater went in after most warps on the board; in a hallway between two walls' doorways the way in is
// ahead, and the skater gained speed every pass).
inline constexpr std::uintptr_t core_state = offboard_flight::core_pose_input_offset; // (the same object)
inline constexpr std::array<std::array<std::uint16_t, 2>, 26> state_copies{{
    {0x40, 0x1000}, {0x130, 0x1010}, {0x60, 0x1060}, {0x1a0, 0x510}, {0x1b0, 0x520}, {0x1c0, 0x610}, {0x1d0, 0x620},
    {0x1e0, 0x7a0}, {0x1f0, 0x7b0}, {0x200, 0x7c0}, {0x280, 0x7d0}, {0x220, 0x810}, {0x230, 0x820}, {0x250, 0x830},
    {0x2c0, 0x840}, {0x260, 0x880}, {0x270, 0x890}, {0x320, 0x8a0}, {0x330, 0x8b0}, {0x340, 0x8c0}, {0x350, 0x8d0},
    {0x370, 0x980}, {0x380, 0x990}, {0x390, 0x9a0}, {0x3a0, 0x9b0}, {0x3c0, 0xaa0},
}};
// The flight the board follows in the air (read 2026-12-16, 0x14474ea20 and Known Air's step 0x1448256b0): the
// trajectory ([[core + 0x3b0] + 0x30], whatever state the core is in) keeps a record, start + velocity t + gravity t t / 2
// with t its step's length times a count, and Known Air puts the rig there each step (its count at [core + 0x308] +
// 0x4dc). The record is the game's alone to make (at a launch, and again from a walk through the world every few steps
// in the air); a warp in the air left it at the way in, and the board was driven at it, at 100 m/s and more after a warp
// of 165 m (seen in testing).
// The core's hub of small state objects ([core + 0x3b8], 0x88 bytes, made by 0x1447bd7c0 with the core: read
// 2026-12-16): the first seven pointers and the sizes they are allocated with. The second feeds the context each step
// with the board's frames and speeds (+0x50, +0x60 at the context's +0x550, +0x3d0: the speed a launch is filled from,
// 0x14476ae60); the seventh keeps 24 contact records. None of them was looked in by a warp.
inline constexpr std::uintptr_t core_hub = 0x3b8;
inline constexpr std::array<std::uint16_t, 7> hub_sizes{0x1e0, 0x180, 0x210, 0x30, 0x1b0, 0x2c0, 0xfc0};
// The core's own objects that the game's skater reset (0x1447d7080: it puts the skater anywhere without a trace of the old
// place) makes anew from the new place, and their sizes as the core makes them (0x1447be5d0, read 2026-12-16). The first
// keeps the skater's place four times over and its speed (0x144753e00, 0x1447578c0 set them from the reset's place and
// speed). The trajectory (+0x3e8) is 0xbba0 long; the bail causes (+0x428) and the selector (+0x440) keep no place.
struct CoreObject { std::uint16_t at, size; };
inline constexpr std::array<CoreObject, 7> core_objects{{{0x3d8, 0xf20}, {0x3e0, 0x60}, {0x3f0, 0x1080}, {0x3f8, 0x2a0},
                                                         {0x400, 0x150}, {0x410, 0x6f0}, {0x420, 0x4a0}}};
inline constexpr std::uint16_t trajectory_size = 0xbba0;
// What the game's skater reset does besides moving things, read 2026-12-16. (1) The rig wrapper's +0x59a5: set by the
// rig's own teleports (0x144771280, 0x14477a810), and when set the rig's next updates (0x1447784b0, 0x144779330) take
// their kept frames and turns from where the rig is now and clear it. (2) The board's contact records: the board's
// reset (0x1447d7850 on [core + 0x430]) clears the records under its board object ([+0x18]) with 0x1447d2aa0 (a leaf:
// no calls, writes only) on the object's +0x50 (nine records of a ground normal, (0, 1, 0), and what touched it, and
// four of an edge, their index -1), and zeroes three more (+0x27c0, +0x2800 and +0xa90, each ending in its flag) and
// +0x26b0. Nothing is moved: what the board touched is dropped, and found again from where it is.
inline constexpr std::uintptr_t rig_reseed = 0x59a5;
inline constexpr std::uintptr_t contact_board = 0x18, board_contacts = 0x50, board_contact_link = 0x26b0;
inline constexpr std::uintptr_t clear_board_contacts_rva = 0x47d2aa0;
inline constexpr std::array<std::uint8_t, 16> clear_board_contacts_bytes{0xc5, 0xf8, 0x10, 0x05, 0x68, 0x0f, 0xc0, 0x01,
                                                                        0xc5, 0xf8, 0x11, 0x01, 0xc5, 0xf8, 0x10, 0x0d};
inline constexpr std::array<CoreObject, 3> board_records{{{0x27c0, 0x35}, {0x2800, 0x35}, {0xa90, 0x25}}};
// Known Air's match of the skater to its flight (0x1448256b0, read 2026-12-16): once a new record is made (its
// trajectory's +0xbb89) and the match not yet taken (+0x438 zero), 0x14474e8c0 walks the record step by step from its
// start, while each step is nearer the context's place (+0x4e0, Known Air's +0x8 the context) than the one before, at
// most 100: the count (+0x4dc) is the last nearer one and the offset (+0x390) the place less the record there. The rig is
// put at the record there plus the offset times a fade (1 at the match, its time +0x408 set to zero, down to 0).
inline constexpr std::uintptr_t known_air_context = 0x8, known_air_offset = 0x390, known_air_matched = 0x438, context_match_place = 0x4e0;
inline constexpr int known_air_match_most = 100;
inline constexpr std::uintptr_t core_state_now = launches::core_state_now, state_trajectory = launches::state_trajectory, trajectory_start = 0x1880, trajectory_velocity = 0x1890,
                                trajectory_gravity = 0x18a0, trajectory_step = 0x18b4, known_air_count = 0x4dc;
// In a trajectory: the pointer to the context of the skater it belongs to.
inline constexpr std::uintptr_t trajectory_context = 0xb808;
// And the launch's parameters the trajectory keeps (0x144753b40 copies them to +0x1210, the parameters' +0 on; launches.h
// has their layout), which its walks through the world start from again every few steps in the air: their places
// (the first frame's +0x30, the second's +0x70, the skater's +0xc0 and the one above it +0xd0) and their two world
// directions (the velocity +0x80, the vector +0x90). Left at the way in, the next walk made the record there again,
// and for that step the board was driven back across the gap (101 m/s, seen with the record carried).
inline constexpr std::uintptr_t trajectory_launch = 0x1210;
// The flights the record's maker tried (above: sixteen of 0x110 bytes from the trajectory's +0, and the chosen one's copy
// at +0x1110), their starts among the places kept below and their velocities beside them. 0x144747b20 makes the record
// again from the chosen one (the pointer at +0x1100: its start +0xb0, velocity +0xc0, gravity +0xd0, copied to +0x1880),
// moving the start to the skater and the velocity only a capped amount toward it: a flight whose start a warp moved and
// whose velocity it left drove the board the way it went in, faster each step.
inline constexpr std::uintptr_t flight_tries = 0x0, flight_chosen = 0x1110, flight_start = 0xb0, flight_velocity = 0xc0;
inline constexpr std::size_t flight_try_count = 16, flight_size = 0x110;
inline constexpr std::array<std::uint16_t, 4> launch_places{0x30, 0x70, 0xc0, 0xd0};
inline constexpr std::array<std::uint16_t, 2> launch_directions{0x80, 0x90};
// How long after a warp on the board the record and the launch are looked at (each physics step).
inline constexpr unsigned flight_watch_ms = 3000;
// A place farther than this from the skater before the warp is not one of its own now (a value left over from another
// state): left alone. A direction longer than this is no speed of a skater: left alone.
inline constexpr float place_most = 3.0f, direction_most = 200.0f;

// The rest the warp reads and writes of the skater, read in the game's code 2026-12-15 and 16:
// - A body in the board's and the rig's arrays: 0x130 bytes, its owner at +0x10.
// - The skeleton's anchors ([rig wrapper + 0x2f18], their body array at +0x240): off the board the motion call
//   (0x144775b8d) sets bodies 2 and 3 of them whole from its target each step.
// - The rig wrapper's last target, its place (+0x5870) and rotation (+0x5890), from which the motion call works out the
//   root's velocity and spin (0x14476a610), and the transform it kept the step before (+0x4720).
// - In the physics context: the root the on-foot states start each step from (+0x8e0), two places they may take instead
//   (+0x7c0, +0x830, chosen by the flags at +0x9c0) and the two directions the target's rotation is built from (+0x7b0,
//   +0x7e0) (0x1448318a0). The pose input's (core_state) two the post-step copies to those: +0x1f0 and +0x290. The pose
//   input is 0x440 bytes long.
// - The board object's contact records cleared by clear_board_contacts: 0xa20 bytes from board_contacts.
inline constexpr std::size_t body_size = 0x130;
inline constexpr std::uintptr_t body_owner = 0x10;
// A rigid body's own fields: its rotation's three rows (0x10 apart), its place, its flags (bit 0 a new pose to take, bit 3
// a new velocity, bit 5 a new spin), its velocity, its spin, and one over its mass (so read, 2026-12-23: of the board's nine,
// 0 to 5 have 10000, 6 and 7 0.36 and 8 0.167, and weighted so the board's speed gains just gravity's as it falls turning).
inline constexpr std::uintptr_t body_rows = 0x20, body_place = 0x50, body_flags = 0x60, body_velocity = 0x70, body_spin = 0x90, body_inverse_mass = 0xb0;
inline constexpr std::uint32_t body_flag_pose = 1u, body_flag_velocity = 8u, body_flag_spin = 0x20u;
inline constexpr std::uintptr_t rig_anchors = 0x2f18, anchors_bodies = 0x240;
// The skeleton's bodies in the physics world. The core's animation part (core + 0x4a0, its table 0x146176e90 as the
// core's constructor 0x140fd8f90 sets it, with its post-physics step 0x140ff6460 at +0x20) keeps a handle (16 bytes: the
// world, then the body's index and generation) for each of the skeleton's first 24 bodies from core + 0x6e8, in the order
// of the skeleton's body array; 0x140fef770 makes them and sets the byte at core + 0x6e4, and the post-physics step reads
// each body back from its handle while that byte is set. On the board those bodies follow the animation: a place written
// to their records was not taken, and physics drew each body from the way in to its target at the way out at up to about
// 1000 m/s.
inline constexpr std::uintptr_t core_animation = 0x4a0, animation_table = 0x6176e90;
inline constexpr std::uintptr_t core_rig_handles_made = 0x6e4, core_rig_handles = 0x6e8, rig_handle_size = 0x10;
inline constexpr std::size_t rig_handles = 24;
inline constexpr std::uintptr_t rig_target_place = 0x5870, rig_target_turn = 0x5890, rig_previous = 0x4720;
inline constexpr std::uintptr_t context_root = 0x8e0;
inline constexpr std::array<std::uintptr_t, 3> context_places{context_root, 0x7c0, 0x830};
inline constexpr std::array<std::uintptr_t, 2> context_facings{0x7b0, 0x7e0}, state_facings{0x1f0, 0x290};
inline constexpr std::size_t state_size = 0x440, board_contacts_size = 0xa20;
// What else the skater's objects keep of where it is and how it moves, beside the fields above (read 2026-12-17). Each is
// a float4 the game keeps: found by logging, over eight warps on the board at 5 to 14 m/s, every place and speed of the
// skater's an earlier search of these objects took, and kept only where one was 16-byte aligned and there in three warps
// or more (the trajectory's in two: its arrays are filled only in the air). What a search took at any other place was
// the game's own pointers and counters, read as floats: one written over as a speed was a pointer the game freed, and
// it crashed. The trajectory's first two arrays as its record's maker reads them (0x144755c70): sixteen flights tried,
// 0x110 bytes each (a place at +0, the flight's start at +0xb0, its velocity +0xc0 and gravity +0xd0, its time +0x30),
// the one chosen copied to +0x1110; and sixteen of what each met, 0x50 apart from +0x1330 (places at +0x30 and +0x40),
// the chosen one's copied to +0x1830.
enum class Held : std::uint8_t {
    core,
    context,    // the physics context, [core + 0x3c0]
    rig,        // the rig wrapper
    board,      // the board object, [[core + 0x430] + 0x18]
    entity,     // the skater's entity
    pose_input, // the core's state object (core_state)
    trajectory, // [the state in use's + 0x30], through the air state or Known Air
    known_air,
    air,
    hub0, hub1, hub2, hub3, hub4, hub5, hub6, // the core's hub (core_hub, hub_sizes)
    object0, object1, object2, object3, object4, object5, object6, // the core's own objects (core_objects)
    count
};
enum class Hold : std::uint8_t {
    place, // moved and turned with the skater (with the three rows 0x30 before it, when they are a rotation's)
    speed, // turned, when it is the board's own speed then
    turn,  // a rotation as a quaternion (x, y, z, w), the world's from the skater's: turned as R q
};
struct Kept {
    Held object;
    std::uint16_t offset;
    std::uint8_t count;
    std::uint16_t stride;
    Hold kind;
    bool flight; // a place kept of the skater's flight, within flight_reach of it (the others within near_reach)
};
inline constexpr float near_reach = 4.0f, flight_reach = 40.0f;
inline constexpr std::array<Kept, 113> kept{{
    // The core.
    {Held::core, 0xf0, 1, 0x10, Hold::place, false}, {Held::core, 0x100, 1, 0x10, Hold::place, false},
    {Held::core, 0x1d0, 1, 0x10, Hold::place, false}, {Held::core, 0x210, 1, 0x10, Hold::place, false},
    {Held::core, 0x250, 1, 0x10, Hold::place, false}, {Held::core, 0x290, 3, 0x10, Hold::place, false},
    {Held::core, 0x4b0, 1, 0x10, Hold::place, false}, {Held::core, 0x8f0, 1, 0x10, Hold::place, false},
    {Held::core, 0xaf0, 1, 0x10, Hold::place, false}, {Held::core, 0xbc0, 1, 0x10, Hold::place, false},
    {Held::core, 0x4c0, 2, 0x10, Hold::speed, false}, {Held::core, 0x910, 1, 0x10, Hold::speed, false},
    // The physics context.
    {Held::context, 0x30, 4, 0x40, Hold::place, false}, {Held::context, 0x170, 3, 0x40, Hold::place, false},
    {Held::context, 0x2f0, 1, 0x10, Hold::place, false}, {Held::context, 0x450, 2, 0x10, Hold::place, false},
    {Held::context, 0x4e0, 1, 0x10, Hold::place, false}, {Held::context, 0x7a0, 1, 0x10, Hold::place, false},
    {Held::context, 0x7c0, 1, 0x10, Hold::place, false}, {Held::context, 0x800, 1, 0x10, Hold::place, false},
    {Held::context, 0x830, 1, 0x10, Hold::place, false}, {Held::context, 0x870, 1, 0x10, Hold::place, false},
    {Held::context, 0x8a0, 2, 0x10, Hold::place, false}, {Held::context, 0x8e0, 1, 0x10, Hold::place, false},
    {Held::context, 0x9a0, 2, 0x10, Hold::place, false}, {Held::context, 0xb10, 1, 0x10, Hold::place, false},
    {Held::context, 0xb50, 1, 0x10, Hold::place, false}, {Held::context, 0xb90, 1, 0x10, Hold::place, false},
    {Held::context, 0x11c0, 1, 0x10, Hold::place, false}, {Held::context, 0x1270, 2, 0x40, Hold::place, false},
    {Held::context, 0x12f0, 2, 0x10, Hold::place, false}, {Held::context, 0x1340, 2, 0x40, Hold::place, false},
    {Held::context, 0x1b80, 2, 0x10, Hold::place, false}, {Held::context, 0x1bb0, 2, 0x10, Hold::place, false},
    {Held::context, 0x1cb0, 1, 0x10, Hold::place, false}, {Held::context, 0x1f80, 1, 0x10, Hold::place, false},
    {Held::context, 0x1fa0, 1, 0x10, Hold::place, false}, {Held::context, 0x1fd0, 3, 0x10, Hold::place, false},
    {Held::context, 0x3d0, 5, 0x10, Hold::speed, false}, {Held::context, 0x470, 1, 0x10, Hold::speed, false},
    {Held::context, 0x5b0, 2, 0x10, Hold::speed, false}, {Held::context, 0x8f0, 2, 0x10, Hold::speed, false},
    // The rig wrapper: its bones' transforms and places, and its last target (rig_target_place, rig_target_turn).
    {Held::rig, 0x35f0, 24, 0x40, Hold::place, false}, {Held::rig, 0x3c40, 24, 0x10, Hold::place, false},
    {Held::rig, 0x4120, 1, 0x10, Hold::place, false}, {Held::rig, 0x45f0, 3, 0x10, Hold::place, false},
    {Held::rig, 0x4750, 1, 0x10, Hold::place, false}, {Held::rig, 0x48d0, 1, 0x10, Hold::place, false},
    {Held::rig, 0x4990, 1, 0x10, Hold::place, false}, {Held::rig, 0x5650, 4, 0x40, Hold::place, false},
    {Held::rig, 0x5780, 1, 0x10, Hold::place, false}, {Held::rig, 0x57a0, 2, 0x10, Hold::place, false},
    {Held::rig, 0x57d0, 1, 0x10, Hold::place, false}, {Held::rig, 0x5870, 1, 0x10, Hold::place, false},
    {Held::rig, 0x5790, 1, 0x10, Hold::speed, false}, {Held::rig, 0x5860, 1, 0x10, Hold::speed, false},
    {Held::rig, 0x5890, 1, 0x10, Hold::turn, false},
    // The board object: two places, and a speed in each of its nine bodies' records.
    {Held::board, 0x720, 1, 0x10, Hold::place, false}, {Held::board, 0x780, 1, 0x10, Hold::place, false},
    {Held::board, 0x670, 9, 0x60, Hold::speed, false},
    {Held::entity, 0xf90, 1, 0x10, Hold::place, false},
    // The pose input (what the post-step copies to the context, state_copies, and three more).
    {Held::pose_input, 0x1e0, 1, 0x10, Hold::place, false}, {Held::pose_input, 0x200, 1, 0x10, Hold::place, false},
    {Held::pose_input, 0x250, 1, 0x10, Hold::place, false}, {Held::pose_input, 0x2b0, 1, 0x10, Hold::place, false},
    {Held::pose_input, 0x2f0, 5, 0x10, Hold::place, false}, {Held::pose_input, 0x360, 1, 0x10, Hold::place, true},
    {Held::pose_input, 0x390, 2, 0x10, Hold::place, true},
    // The trajectory: the flights tried and the one chosen, what each met and the one chosen's, and three arrays more
    // like them further on.
    {Held::trajectory, 0x0, 16, 0x110, Hold::place, true}, {Held::trajectory, 0xb0, 16, 0x110, Hold::place, true},
    {Held::trajectory, 0x1110, 1, 0x10, Hold::place, true}, {Held::trajectory, 0x11c0, 1, 0x10, Hold::place, true},
    {Held::trajectory, 0x12d0, 4, 0x10, Hold::place, true}, {Held::trajectory, 0x1360, 16, 0x50, Hold::place, true},
    {Held::trajectory, 0x1370, 16, 0x50, Hold::place, true}, {Held::trajectory, 0x1860, 3, 0x10, Hold::place, true},
    {Held::trajectory, 0x1910, 2, 0x10, Hold::place, true}, {Held::trajectory, 0x19b0, 2, 0x10, Hold::place, true},
    {Held::trajectory, 0x1a70, 3, 0x10, Hold::place, true}, {Held::trajectory, 0x1b00, 3, 0x10, Hold::place, true},
    {Held::trajectory, 0x1b90, 3, 0x10, Hold::place, true}, {Held::trajectory, 0x1c40, 1, 0x10, Hold::place, true},
    {Held::trajectory, 0x3710, 16, 0x110, Hold::place, true}, {Held::trajectory, 0x3770, 15, 0x110, Hold::place, true},
    {Held::trajectory, 0x4770, 1, 0x10, Hold::place, true}, {Held::trajectory, 0x4820, 1, 0x10, Hold::place, true},
    {Held::trajectory, 0x4930, 4, 0x10, Hold::place, true}, {Held::trajectory, 0x49c0, 17, 0x50, Hold::place, true},
    {Held::trajectory, 0x49d0, 17, 0x50, Hold::place, true}, {Held::trajectory, 0x4ee0, 1, 0x10, Hold::place, true},
    {Held::trajectory, 0x4f70, 2, 0x10, Hold::place, true}, {Held::trajectory, 0x50f0, 1, 0x10, Hold::place, true},
    {Held::trajectory, 0x5370, 4, 0x90, Hold::place, true}, {Held::trajectory, 0x5380, 4, 0x90, Hold::place, true},
    {Held::trajectory, 0x5390, 4, 0x90, Hold::place, true}, {Held::trajectory, 0x89f0, 1, 0x10, Hold::place, true},
    {Held::trajectory, 0x8c40, 33, 0x70, Hold::place, true}, {Held::trajectory, 0x8c50, 33, 0x70, Hold::place, true},
    // Known Air's and the air state's.
    {Held::known_air, 0x320, 3, 0x10, Hold::place, true}, {Held::known_air, 0x3a0, 1, 0x10, Hold::place, true},
    {Held::known_air, 0x480, 1, 0x10, Hold::place, true}, {Held::air, 0x910, 1, 0x10, Hold::place, true},
    // The hub's: the first's places, the second's speeds (the board's, which it feeds the context), the sixth's places,
    // and the seventh's 24 contact records.
    {Held::hub0, 0x30, 5, 0x40, Hold::place, true}, {Held::hub0, 0x150, 1, 0x10, Hold::place, true},
    {Held::hub0, 0x190, 4, 0x10, Hold::place, true}, {Held::hub1, 0x60, 6, 0x10, Hold::speed, true},
    {Held::hub1, 0x130, 4, 0x10, Hold::speed, true}, {Held::hub5, 0xa0, 1, 0x10, Hold::place, true},
    {Held::hub5, 0x1c0, 2, 0x40, Hold::place, true}, {Held::hub5, 0x210, 4, 0x10, Hold::place, true},
    {Held::hub6, 0x2d0, 24, 0x80, Hold::place, true}, {Held::hub6, 0xf10, 2, 0x10, Hold::place, true},
    {Held::object1, 0x10, 1, 0x10, Hold::place, true},
}};
// Each a float4 at a 16-byte boundary, inside its object where the size the game makes it with is known.
constexpr std::size_t kept_size(Held h) {
    const auto i = static_cast<std::size_t>(h);
    if (h == Held::trajectory) return trajectory_size;
    if (h == Held::known_air) return known_air_size;
    if (h == Held::air) return air_size;
    if (h == Held::pose_input) return state_size;
    if (i >= static_cast<std::size_t>(Held::hub0) && i <= static_cast<std::size_t>(Held::hub6)) return hub_sizes[i - static_cast<std::size_t>(Held::hub0)];
    if (i >= static_cast<std::size_t>(Held::object0) && i <= static_cast<std::size_t>(Held::object6)) return core_objects[i - static_cast<std::size_t>(Held::object0)].size;
    return 0;
}
constexpr bool kept_sound() {
    for (const auto& k : kept) {
        if (!k.count || k.offset % 16 || k.stride % 16 || k.object >= Held::count) return false;
        const std::size_t size = kept_size(k.object), end = k.offset + std::size_t{k.count - 1u} * k.stride + 16;
        if (size && end > size) return false;
    }
    return true;
}
static_assert(kept_sound(), "a kept field is a float4 at a 16-byte boundary inside its object");
} // namespace dingosdk::game::build::v20260929::skater_warp_fields
