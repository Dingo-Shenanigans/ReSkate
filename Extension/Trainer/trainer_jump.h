#pragma once
// No comply and boneless heights. The game's trick scripts launch these two through its
// jump-trajectory setter with a fixed upward speed, and no tuning value is read for it:
// the trainer multiplies that speed as the trajectory is set.
#include <array>
#include <cstdint>

namespace dingosdk::trainer {
enum class Trick : std::uint8_t { none, no_comply, boneless };
struct TrickLaunch {
    Trick trick{};
    float up_speed{}, factor{1}; // the game's own upward speed, and what it was multiplied by
};
// Installs the hook once the game's code is recognised. Safe to call every tick.
bool start_trick_heights(std::uintptr_t base) noexcept;
// Height multipliers (1: the game's own height). The launch speed is scaled by their roots.
void set_trick_heights(float no_comply, float boneless) noexcept;
// The pop out of a manual: a height multiplier, and Enum.Intent.Manual as read this tick (above 0: in a manual).
void set_manual_pop(float height, std::int32_t intent) noexcept;
// Gravity on foot as a multiple of the game's own (1 puts the game's back). False: this build's code is not the known
// one, or it could not be written. (In the air on the board: set_air_gravity, client_source_spawn.h.)
bool set_foot_gravity(float factor) noexcept;
// The fastest the game lets a skater on foot move along the ground (10 m/s its own). False while this game build's
// number is not where it is known to be.
bool set_foot_speed_cap(float metres_per_second) noexcept;

// The pop out of a grind or slide: the part of its launch that goes sideways off the edge is multiplied by `side`
// (1: the game's own). `travel_x/z` is the skater's velocity along the ground this tick and `grinding` whether it is on
// a grind now: the last direction of travel on the grind is what "sideways" is measured against.
// `push`: Skate 3's rule on top, a sideways speed (m/s) at full stick, added to the right of the travel for a stick to
// the right (0: none); `nudge` is the stick's sideways push on the grind this tick (-1..1).
void set_grind_side(float side, float travel_x, float travel_z, bool grinding, float push = 0, float nudge = 0) noexcept;
// The newest grind pop not yet taken: the game's own speed along the grind and sideways off it (m/s), and the stick's
// push it was popped with.
bool take_grind_pop(float &along, float &side, float &nudge) noexcept;
// EnumGS.Anim.CurrentFlipTrick as read this tick (0xff: unknown), for launches that depend on the trick.
void set_launch_trick(std::uint32_t trick, std::uintptr_t at = 0) noexcept;
// The least upward speed (m/s) a pop into that trick launches with (0: the game's own), for flip tricks set to turn
// slowly: the ollie, the pop out of a manual and the pop out of a grind or slide.
void set_flip_launch(std::uint32_t trick, float up) noexcept;
// A trick chosen after the pop (the launch could not know it): the flight just begun is put on the arc of that upward
// launch speed, from where it is. False when there is no pop within the last 0.4 s, or it already has that much.
bool raise_flight(float up, float &was, float &time) noexcept;
// The scripted launches since the last call, oldest first; false when there are none.
bool take_trick_launch(TrickLaunch &out) noexcept;
// A warp of the local skater (Extension/Skater/client_noclip.cpp's plugin warp) while it is in the air on its board
// (states 200 and 201). The game flies it on the path it worked out at the launch, and Known Air puts it on that path's
// place every step: a skater warped elsewhere was dragged back toward the way in (2026-12-15). So the flight is launched
// again as the game launches one in the air (launches.h), the parameters filled from the skater as it now is, at
// `velocity`, in the physics air state (200), or in Known Air (201) when the warp did not hand it to 200 or the hand
// off was not seen in time. carry_prepare, before the warp writes anything and in any state,
// takes the parameters as they were. What the warp's writes did not reach of them (places, the frames' rows,
// directions) is carried by carry_flight as the skater was, from `was` to `at`, turned by `turn` (row-major), the
// second frame kept the first's transpose when it was. `now`: in this call (the physics step's own, after the game's
// update), else at the end of the next physics step. A trajectory the game is busy with is tried again for a few steps.
// `handed_off`: the warp handed Known Air to 200, so a flight found in Known Air after 200 was seen is the game's own
// from the warped skater, and is left; found in Known Air before 200 is seen, it is looked at again. A carry put off
// runs after its own skater's next update only, and one still waiting is dropped by the next carry_flight (a warp
// refused after its carry_prepare leaves it as it was). The pop kept from before the warp is no longer raised (raise_flight). Physics thread.
// Requires start_trick_heights.
void carry_prepare(std::uintptr_t core) noexcept;
void carry_flight(const std::array<float, 9> &turn, const std::array<float, 3> &was, const std::array<float, 3> &at,
                  const std::array<float, 3> &velocity, bool now, bool handed_off) noexcept;
// Plugins' launches (Extension/Skater/launches.h): may change the launch velocity
// (x, y, z at parameters + 0x80) of any call of the game's jump-trajectory setter before the game
// uses it, given the caller's address relative to the game image (the return address minus 5) and
// the trajectory object it fills. Runs before the trainer's own trick multipliers. Physics thread;
// nullptr for none. Requires start_trick_heights.
using TrajectoryModifier = void (*)(std::uintptr_t caller_rva, std::uintptr_t trajectory, float (&velocity)[3]) noexcept;
void set_trajectory_modifier(TrajectoryModifier modifier) noexcept;
} // namespace dingosdk::trainer
