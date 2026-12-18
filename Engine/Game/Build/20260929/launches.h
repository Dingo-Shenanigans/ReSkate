#pragma once
#include "offboard_flight.h"
#include <array>
#include <cstdint>

namespace dingosdk::game::build::v20260929::launches {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// The local skater's launches into the air (Extension/Skater/launches.h), as measured with a
// logging-only recorder of physics steps, pad and launch calls on 2026-10-11: 48 pops out of
// grinds, rails and a ledge, a goofy skater riding normal; and the trainer's jump measurements
// (Extension/Trainer/trainer_jump.cpp).
//
// The physics states of a grind are the 400s: 401 the grind itself (all but a few steps of every
// grind), 403 at a rail's end and between grinds, 402 and 404 briefly. A pop out of a grind goes
// from 401 straight to 200, the same pop state an ollie enters from its crouch (103).
inline constexpr std::uint32_t grind_states_first = 400, grind_states_end = 500;
// 701 is a grind as well, one the 48 never reached (2026-10-21, grinds in a park): the selector
// pops out of it to 200 through the same call, and the game's own checks take "previous state 400
// or state 701" together in about a dozen places.
inline constexpr std::uint32_t other_grind_state = 701;
inline constexpr bool is_grind_state(std::uint32_t state) noexcept {
    return (state >= grind_states_first && state < grind_states_end) || state == other_grind_state;
}
inline constexpr std::uint32_t pop_state = 200;
//
// Every launch calls the jump-trajectory setter (Extension/Trainer/trainer_jump.cpp,
// set_trajectory 0x4752aa0), from a call site of its kind. Every one of the 48 pops out of a grind
// called it from grind_pop_call, about 1 ms before the selector left 401. It is the call no
// complies launch through as well (from the crouch, 103); flat-ground ollies (riding or out of a
// manual) launch from ollie_call, a boneless from boneless_call while the foot is planted (602).
// The trainer verifies their bytes before it hooks anything.
inline constexpr std::uintptr_t grind_pop_call = 0x482f646, ollie_call = 0x4824f7f, boneless_call = 0x47691f8;
inline constexpr std::array<unsigned char, 5> grind_pop_call_prefix{0xe8, 0x55, 0x34, 0xf2, 0xff};
inline constexpr std::array<unsigned char, 5> ollie_call_prefix{0xe8, 0x1c, 0xdb, 0xf2, 0xff};
inline constexpr std::array<unsigned char, 5> boneless_call_prefix{0xe8, 0xa3, 0x98, 0xfe, 0xff};
// How the game makes a launch's parameters (read 2026-12-15, static analysis; every launch does this, and the states
// in the air do it again as they fly: 0x482f380 from the Physics Air state's step, 0x4825b74 from Known Air's):
//   void default_trajectory(parameters)        the two frames the identity, the rest 0
//   void fill_trajectory(rig, parameters)      from the skater as it is now: its place (+0xc0, the context's +0x70)
//                                              and a second a metre above (+0xd0, the context's +0x4e0), its
//                                              velocity (+0x80, the context's +0x3d0), the board's two frames
//                                              (+0 and +0x40, [rig+0x59b0] +0x5b0 and +0x630; in a pop's their rows
//                                              only, no place), a world vector (+0x90 the context's +0x540, copied
//                                              every step from the core's +0xe0, 47D9FBE: the velocity, or one carried
//                                              on from step to step), two points in the frame of the rig's target at
//                                              +0x4720 (+0xa0 and +0xb0 the rig's +0x57e0 and +0x5800, made from the
//                                              world point at +0x57a0 through its inverse at +0x4760), the step's length
//                                              (+0x108)
// then the velocity it wants at +0x80, the byte at +0x10c (1 for a launch off the ground, 0 for one made in the air),
// and set_trajectory. A state object (the skater's core, +0x3b0, is the one it is in) keeps the context at +8, the rig
// at +0x18 (whose first pointer is the context) and the trajectory at +0x30, whatever its kind. The setter does nothing
// while the trajectory's byte at +0xbb88 is set.
// Known Air (201, what a pop's flight becomes once the game has found its landing) does not move the skater by its
// bodies' speed: each step it puts the rig at place + velocity t + gravity t t / 2 of the trajectory's record (the
// pointer at trajectory +0x1100: +0x30 t, +0xb0, +0xc0, +0xd0), which only the setter makes anew (0x482264b).
inline constexpr std::uintptr_t default_trajectory = 0x4764f00, fill_trajectory = 0x476ae60;
inline constexpr std::array<unsigned char, 32> default_trajectory_prefix{0xc5, 0xfc, 0x10, 0x05, 0xc8, 0xe7, 0xc6, 0x01, 0xc5, 0xfc, 0x11,
                                                                         0x01, 0xc5, 0xfc, 0x10, 0x0d, 0xdc, 0xe7, 0xc6, 0x01, 0x33, 0xc0,
                                                                         0xc5, 0xfc, 0x11, 0x49, 0x20, 0xc5, 0xfc, 0x10, 0x05, 0xad};
inline constexpr std::array<unsigned char, 32> fill_trajectory_prefix{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x4c, 0x8b, 0x09, 0x48, 0x8b,
                                                                      0xda, 0x41, 0xf7, 0x81, 0xc4, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                      0x01, 0x74, 0x1c, 0x49, 0x8b, 0x81, 0xa0, 0x14, 0x00, 0x00};
inline constexpr std::uintptr_t core_state_now = offboard_flight::core_offboard_offset, state_context = 8, state_rig = 0x18, state_trajectory = 0x30;
// The object fill_trajectory takes the board's two frames from (the rig's +0x59b0): the first at +0x5b0 (rows at +0x5b0,
// +0x5c0 and +0x5d0, a place at +0x5e0), the second at +0x630 (rows). In every launch the warp carried in the 2026-12-15
// logs the second was the first's transpose. A warp that left them as they were had the next launch filled with the way
// in's heading.
inline constexpr std::uintptr_t rig_frames_object = 0x59b0, frames_first = 0x5b0, frames_second = 0x630;
// What that object builds the first frame from (474A490, at the end of the air step 4756360 that Known Air and Physics
// Air both run, and of the step on the ground): the board's heading at +0x730 and its up at +0x700 (the first row their
// cross product, the second the up, the third the heading made square to the up and kept at +0x730 again), then a parent
// frame at +0x670 (rows +0x670 to +0x690, a place at +0x6a0) applied. The air step keeps the up it began with at +0x6f0,
// steers the up toward a target at +0x740 (made each step by a filter at +0x780, 4757820 and 4754F50: four numbers copied
// from +0xa70, its value at +0x790, its input before at +0x7a0, and three rates at +0x7b0, +0x7c0 and +0x7d0), writes it
// to +0x700 and +0x710 and the change to +0x720, and turns the heading it
// had by the spin rate (+0x8a4) about the up. Before the rebuild, unless the context's +0x13d8 bit 0x8000 or +0x13c8 bit
// 0x2000 is set, it adds to +0x560 the angle between the frame kept at +0x520 (rows and a place, as the first's) and the
// first frame, and keeps the first there (47559C0): the spin made so far. A warp that turned only the first frame had it
// built again from the way in's heading a step later (every launch carried, in testing).
inline constexpr std::uintptr_t frames_previous = 0x520, frames_parent = 0x670, frames_up_before = 0x6f0, frames_up = 0x700,
                                frames_up_copy = 0x710, frames_heading = 0x730, frames_up_target = 0x740, frames_up_filter = 0x790;
// fill_trajectory's world vector (above): the context's +0x540, and the core's +0xe0 it is copied from.
inline constexpr std::uintptr_t context_fill_direction = 0x540, core_fill_direction = 0xe0;
// The rig (the core's +0x438) is 0x5ac0 bytes (made at 47BEAF3).
inline constexpr std::size_t rig_size = 0x5ac0;
inline constexpr std::uintptr_t trajectory_busy = 0xbb88, parameters_in_air = 0x10c;
inline constexpr std::uint32_t known_air_state = 201;
//
// The setter itself, void set_trajectory(trajectory, parameters), which the trainer hooks.
inline constexpr std::uintptr_t set_trajectory = 0x4752aa0;
inline constexpr std::array<unsigned char, 32> set_trajectory_prefix{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x80, 0xb9, 0x88, 0xbb, 0x00,
                                                                     0x00, 0x00, 0x48, 0x8b, 0xd9, 0x0f, 0x85, 0xf6, 0x00, 0x00, 0x00,
                                                                     0xc5, 0xfc, 0x28, 0x05, 0x62, 0x7d, 0xe8, 0x01, 0xc5, 0xfc};
//
// Where a flight lands, and when, the game finds by walking trajectories through the world
// (set_trajectory every 7 steps in the air, the grind searches 0x47fb08f, 0x4803148); the gravity
// of each walk is copied from the trajectory query manager (a pointer at query_manager; the
// object's +0x30, (0, -9.8, 0)) into the query (0x4787820, +0xd0). query_manager_load is the
// mov rcx, [rip + query_manager] in the reckoning's query launch (0x473e280): this build's manager.
// The trainer's air gravity (Extension/Skater/client_noclip.cpp) writes that gravity.
inline constexpr std::uintptr_t query_manager = 0x7785da8;
inline constexpr std::uintptr_t query_manager_load = 0x473e312;
inline constexpr std::array<unsigned char, 7> query_manager_load_prefix{0x48, 0x8b, 0x0d, 0x8f, 0x7a, 0x04, 0x03};
//
// On foot (Extension/Trainer/trainer_jump.cpp). A skater off the board falls under a gravity of
// its own, which the game writes from one instruction (mov dword ptr [rbx + 0x934], -9.8):
// foot_gravity is the instruction's number, and foot_gravity_prefix the instruction's first six
// bytes, just before it. The walking speed limit (10 m/s) is the float at foot_speed_cap, read by
// FollowGround (0x48318a0) alone; the walkable slope angles 60, 55 and 75 follow it.
inline constexpr std::uintptr_t foot_gravity = 0x4834a95;
inline constexpr std::array<unsigned char, 6> foot_gravity_prefix{0xc7, 0x83, 0x34, 0x09, 0x00, 0x00};
inline constexpr std::uintptr_t foot_speed_cap = 0x65e8238;
//
// The launch velocity it passes (parameters + 0x80): out of a grind, along the rail about 0.93 x
// the grind speed; up a fixed 2.03; across the rail one of three values the game chose before the
// call: about +1.8 (toward the skater root's right axis), about -1.5 (the other way), or about 0
// (no lean). The side follows the left stick's x held up to the pop (let go 0.05 s or more before
// the pop: straight); a lean takes about 0.2 s to count in full.
//
// Measured 2026-10-11 (Stage 1): the lean exit starts in the grind's last steps, before the pop:
// the left stick's x held as little as 0.05 s before the pop already slides the board off the
// rail toward it, and the launch then carries about 1.4 m/s that way. Pushed only at the pop (or
// after), the stick still turns the body (FS/BS 180s of 130-155 degrees) without any lean exit.
//
// Which foot leads: context + 0x13c4, bit 5 (mask 0x20). A goofy skater: 0 riding normal or
// fakie, 1 riding switch; it changed exactly at each change of stance in a scan of the skater's
// state memory, never in a grind, a pop or a 180 (which lands fakie), and +0x13cf bit 2 and
// +0x1807 bit 7 follow it. Whether it means "switch" or "left foot leads" is the same thing for a
// goofy skater; a regular skater's scan would tell them apart. Plugins get it as "switch".
inline constexpr std::uintptr_t stance_flags_offset = 0x13c4; // context
inline constexpr std::uint8_t stance_switch_mask = 0x20;
}
