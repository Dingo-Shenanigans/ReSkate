#pragma once
#include <cstdint>

namespace dingosdk::game::build::v20260929::plant_search {
// How the game finds the ground for a footplant (read 2026-12-23, static analysis of the supported Skate.exe, and the fields
// watched while one was done). While the trick is held in the air, the air states (200 and 201) hand the footplant's object
// (skater_warp_fields.h: footplant_object of the core's core_footplant) to 0x144804750 every step, which calls
//   void look(object, landing)
// for the ground ahead of the foot. It takes the answer to what it asked for a step before, a sweep along the foot's path
// done between the steps, as the contact (with no answer in, it casts one ray for this step alone, offboard_flight.h's
// skater_ray), looks for an edge within 2 m of it that the foot meets no later (a step's leeway), and asks for the next
// sweep. A contact no more than a step ahead raises plant_begins, and the footplant's state (601) is the next one picked.
// With no contact the trick goes on in the air; in the physics air state (200) the search itself ends with it, until Known
// Air (201) has a landing. A step in the air without a look clears answer_in (0x1447fb0c0). The answer lies at the object's start;
// asked for, it reads a time of -1, the one for nothing met.
// (The function is no_bail.h's board_placement_update_contract, 0x47fac60: Dark Pop's hold has its hook on it.)
inline constexpr std::uintptr_t answer_place = 0x0, answer_normal = 0x20; // float4 each, in the world
inline constexpr std::uintptr_t answer_time = 0x30;                       // float, s until the foot is there; under 0: nothing met
inline constexpr std::uintptr_t answer_in = 0x100;                        // u8: the sweep asked for is done
inline constexpr std::uintptr_t contact_place = 0x130, contact_normal = 0x160; // float4 each, as taken from the answer
inline constexpr std::uintptr_t contact_known = 0x295;                    // u8: there is a contact ahead
inline constexpr std::uintptr_t plant_begins = 0x296;                     // u8: and it is no more than a step ahead
inline constexpr std::uintptr_t object_rig = 0x1c8;                       // the skater's rig wrapper
inline constexpr float nothing_met = -1.0f;
}
