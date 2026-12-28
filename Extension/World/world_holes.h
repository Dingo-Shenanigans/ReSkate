#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace dingosdk::world_holes {
// (Used by doorways.h.) Holes in the level's own collision: a region of space, an oval
// prism through a surface, inside which the level's still collision is not solid. Every contact the
// game's physics finds between a moving body and a still piece of the world whose point lies inside one of the holes
// (moving: a skater's, a board, anything dynamic, or against a fixed piece a keyframed body such as the skater's capsule
// on foot; still: a fixed or keyframed piece, not an actor's unless the hole asks: `objects`)
// is switched off before it is solved (Engine/Game/Build/20260929/contact_batches.h); the rest of
// that piece stays as solid as it was. In a wall's hole, so is every contact of a body whose own centre
// is in the hole, wherever its point is, but for those that face up or down. Rays and other queries still meet the surface across the
// hole: only bodies go through it, but for the rays a hole may ask to open too (`rays`): a
// skater's own, with which the game finds the ground under one off its board. Held for 300 ms a
// call, so every tick, as openings are.
//
// A hole: `point` on the surface, `normal` out of it, `right` along it (made square to the normal);
// up is normal x right. A contact is inside when its point, from `point`, is within the oval of
// half sizes `half_width` along right and `half_height` along up (with `box`, the rectangle of those
// half sizes), and no more than `front` in front of the surface or `back` behind it. With `facing` over
// 0, only a contact whose normal is that near the hole's normal (|cos| at least `facing`) is switched
// off: a hole in a wall reaching down past the floor in front of it leaves the floor's contacts be.
struct Hole {
    std::array<float, 3> point{}, normal{}, right{};
    float half_width{}, half_height{};
    float front{0.25f}, back{1.5f};
    float facing{0.0f};
    bool box{false};
    // With `facing`: behind the surface every contact inside is switched off whatever its normal (nothing behind an
    // opening is in the way of what goes through it), the facing test only in front of it.
    bool facing_in_front_only{false};
    // With `near_radius` over 0: only the contacts of a moving body whose centre is within that of `around` (one who goes
    // through, and what they hold); every other body meets the surface as ever, so nothing left lying by an opening
    // falls into it (0 to 10 m).
    std::array<float, 3> around{};
    float near_radius{0.0f};
    // A skater's own rays go through the hole too (offboard_flight.h's skater_ray). The game stands a skater off its
    // board on what one ray straight down meets, not on its contacts, so over a hole in a floor it stood on the floor
    // that is not there. With this such a ray meets nothing where it comes onto a surface inside the hole that faces as
    // the hole does (`facing`, in front of the surface and behind), and the skater falls in as anything else does. (With
    // `near_radius`, only rays that start that near `around`.) Nothing beyond the hole is looked for: what goes in is
    // the asker's to take out of it.
    bool rays{false};
    // (With `rays`) Only the rays of the skater whose rig's query object this is (offboard_flight.h's rig_ray_query):
    // another skater near the hole is not let through it. 0: any skater's.
    std::uintptr_t ray_query{};
    // (With `facing`) The ground behind the surface below the opening stays solid: a contact behind it whose normal is
    // upright (within 45 degrees, up or down: its sign is by which body is first) and whose point is lower than the hole's lowest edge and 5 cm more is kept, as the floor of
    // what is beyond a wall's opening at the ground goes on under it. A wheel rolling into such an opening keeps the
    // ground under it instead of dropping into the gap behind the wall's face.
    bool keep_floor{false};
    // (With keep_floor) The ground found in front of the surface, when it was (world y): an opening set on the ground
    // reaches a little below it, and the ground behind its face was let go of there, a few cm too high to be kept. Behind
    // the surface an upright contact lower than 10 cm over it is kept too, while that ground is no more than 40 cm above
    // the hole's lowest edge.
    bool floor_known{false};
    float floor_y{};
    // A keep region instead of a hole, for a guarded body (guarded_bodies.h: a guarded collision copy of owned_bodies),
    // `keep_world`'s body `keep_body`. Contacts of moving bodies with a guarded body are switched off everywhere but inside
    // a keep region held for it, and only for the moving bodies near `around` (`near_radius`). A keep region is the
    // prism a hole is: `front` may be under 0 (to -1 m) so that only contacts behind the surface are kept, and its half
    // sizes and `back` reach farther (to 8 m). facing, rays and keep_floor do not apply to it, and holes do not apply to a
    // guarded body. This is the world beyond a doorway: a copy of what is in front of the way out, put behind the
    // way in, met only by what is in the opening.
    std::uintptr_t keep_world{};
    std::uint32_t keep_body{};
    // Objects placed in the level are opened by the hole too: what the game counts as an actor's still shapes (an object
    // the park editor placed, a plugin's own entities), which are otherwise left solid in it.
    bool objects{false};
};
// At most this many holes and keep regions together in one call; each call holds them this long (ms).
inline constexpr std::size_t most = 8;
inline constexpr std::uint64_t hold_ms = 300;
// The sizes set_holes takes (m): a hole's half sizes, how far it reaches in front and behind; a keep region's half
// sizes and back, and the least its front may be (behind the surface).
inline constexpr float hole_half_most = 5.1f, hole_front_most = 2.0f, hole_back_most = 4.0f;
inline constexpr float keep_half_most = 8.0f, keep_front_least = -1.0f, keep_back_most = 8.0f;
// "" when held; else why not (the game's contact pass is not the one known, another plugin's hold). One to eight,
// holes and keep regions together.
std::string set_holes(std::string_view owner, std::span<const Hole> holes);
void end_holes(std::string_view owner);
// Client thread: the game's contact pass looked at from now on (as the first hole does), so guarded bodies are switched off
// in it. False when it is not the one known or could not be hooked.
bool watch();
// Whether this game build's contact pass is the one known (checked once).
bool available() noexcept;
} // namespace dingosdk::world_holes
