#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// Two doorways linked to each other (reskate.world.doorways): what goes into one comes out of the other, as it was, its
// speed and the way it faces turned as the doorways turn, the camera turned with it. ReSkate does the crossing itself, in
// the game's physics step of the local skater, so nothing waits for a plugin's tick; the plugin says where the two ends
// are (every tick: held for 300 ms a call).
//
// An end: `point` its middle, on the surface; `normal` out of the surface; `right` along it (made square to the normal);
// up is normal x right; a rectangle of half sizes `half_width` along right and `half_height` along up (a plugin may draw
// any shape inside it).
//
// Going through, whatever way an end faces: the skater's centre (its pelvis, on the board and off it; where that cannot
// be read, 0.9 m above its root, the middle of the game's on-foot capsule) moves from in front of the end's surface to
// behind it, where it passes the surface over the rectangle, between two physics steps. The level is opened in the
// rectangle while the skater is near (world_holes), so the skater reaches the surface and its centre passes it:
// rolled or walked into a wall's, fallen or stood into a floor's. Where the opening cannot be made, the skater goes
// through as its body comes within a hand's breadth of the surface instead. What comes out: the centre carried to the
// other end as a point on one doorway is to the same on the other (right to left: the far side is seen from the front);
// its speed (the mean of its bodies' velocities) turned whole, then held to the other end's least_out and most_out.
// One turn carries everything: a point on one end goes to the same point of the other, a direction is turned with it.
// On its board or in a ragdoll the skater is turned whole, every body as it was about the others, so a flip, a spin or a
// fall goes on as it went in. On its feet it stays upright: it is turned about the upright by as much as the doorways
// turn the way it faces (where that comes out straight up or down, the way across it). The gravity of the part of the
// step after the centre passed the surface (the game's step length, while in the air) is taken out of the speed before
// it is turned and given back after: what fell after going through falls on as it comes out, and a fall between two
// floors' openings does not gain speed every pass.
namespace dingosdk::doorways {
using Vec = std::array<float, 3>;
struct End {
    Vec point{}, normal{}, right{};
    float half_width{}, half_height{};
    // What comes out of this end: at least this fast along its normal (m/s; 0, none: the speed it went in with, turned),
    // and at most this fast in all (0, no limit but the safety one) when it was not raised to the least.
    float least_out{0.0f}, most_out{0.0f};
    // (with holes; behind_world 0: none) The world beyond the other end: a guarded body (guarded_bodies.h; a guarded
    // collision copy of what is in front of the other end, put behind this one) solid while this end is opened for the
    // skater, to the skater's bodies, behind this end's surface in a box round the opening:
    // the opening and environment_radius more on every side, as deep as its larger half size and that
    // radius. Elsewhere and otherwise nothing meets it.
    std::uintptr_t behind_world{};
    std::uint32_t behind_body{};
};
// What the plugin chooses. The defaults make a doorway that works as one (the level opened in it, the skater carried
// through, kept from going back in at once); every other change to the game's own physics is off unless chosen.
struct Options {
    // Open the level's collision in the openings near the skater, so it reaches the surface; and no footplant comes down on
    // one, nor on an object left solid in it (plant_search.h).
    bool holes{true};
    // (with holes) The ground under a skater off its board is open in the openings too: on foot the game stands a skater
    // on what a ray straight down meets, which is the floor across the opening otherwise, and it stood on a floor's
    // opening without going through it.
    bool floor_fall{false};
    // (with holes) Objects placed in the level are opened in the openings too (world_holes.h's Hole::objects): an
    // object the park editor placed, a plugin's own entities. Off: the level's own collision alone.
    bool objects{false};
    float floor_angle{30.0f};      // an end within this of facing up is a floor's (of facing down, a ceiling's), degrees 0 to 60
    // An end is not gone into again this soon after something came out of it.
    std::uint32_t reenter_ms{150};
    // Put out in front of the way out (not exact): its surface solid this long, 0 to 5000, unless gone into again, so
    // nothing is pulled back into it.
    std::uint32_t exit_solid_ms{600};
    bool room_check{true};         // an end whose way out has no room for the skater is not gone into (it stays solid)
    // A skater on its board come out turned whole and leaning (its upright more than 10 degrees from the world's) is brought
    // upright, its up brought back to the world's: every physics step by what is left of the lean
    // times (1 - 2^(-dt / level_out)), at least 10 degrees a second, until upright, landed or 1.5 s on (set_plugin_warp).
    // The half-life in seconds, 0 to 1 (0.125 is quick); 0, none: it stays as it came out, to the game's own air control.
    float level_out{0.0f};
    // (with holes) The skater comes out exactly where going through carries it: its
    // centre as far in front of the way out as it went behind the way in, and the level opened at the way out before it
    // gets there, so what is still partly behind that surface meets nothing. On its board or in a ragdoll every body
    // keeps its own velocity, turned (the least and most out added to it, not put in its place). Off: it is put out in
    // front of the way out, clear of its surface, at one speed.
    bool exact{false};
    std::uint32_t camera_hold_ms{0}; // after a crossing, the camera kept from swinging back to its old heading this long
    // After a crossing, what the move itself makes of the skater's contacts and pose is not a bail for this long, as No Bail
    // keeps it (no_bail_warp_grace): 0 to 1000 ms. 0, the game decides as it does.
    std::uint32_t bail_grace_ms{0};
    // The share of the step's gravity after the crossing given back after the speed is turned, times this (0.9 to 1.1;
    // 1, as it was). Over 1, a loop between two floors' openings loses a little speed every pass (1.008 keeps
    // a fall's loop from running away); under 1, it gains.
    float loop_gain{1.0f};
    // Coming out faster than this along the way out's normal (m/s, 0 to 40; 0, never), or out of a slope's (neither a
    // wall's nor a floor's or a ceiling's) at any speed, the skater's centre is moved toward the middle of the way out
    // until every body of it is exit_margin inside its rectangle, so a fast skater does not catch an edge going
    // out.
    float exit_centring{0.0f};
    float exit_margin{0.1f}; // m, 0 to 1
    // Before a body coming out inside what is round the way out is pushed out along its normal, the skater is moved
    // sideways away from what it meets (measured from the middle in front of the way out, see Room), its centre kept in
    // front: toward the nearest room, the centre in front of the way out.
    bool unstick{false};
    // (with holes) For a wall's opening: the ground behind the surface below the opening stays solid (world_holes'
    // keep_floor), so wheels rolling into an opening at the ground keep their support until the skater goes through. Not
    // for an end with a `behind`: what is behind it is its own.
    bool keep_floor{false};
    // Off: a crossing is told (State's crossings and last_from, and the log) but the skater is not moved: nothing is turned,
    // pushed, taken back or carried with the camera, for the owner to move it its own way (with the game's own teleport,
    // say). The openings and their holes stay as ever, so the skater goes into the surface as through any doorway.
    bool carry{true};
};
// Client thread. Empty when held; else why not.
std::string set(std::string_view owner, const End& a, const End& b, const Options& options);
void end(std::string_view owner);
struct State {
    bool held{}, holes{};
    std::uint32_t crossings{};   // since ReSkate started
    int last_from{};             // 1 or 2: the end the last crossing went into (0 none)
    double last_ago_ms{-1};
    std::string why;             // why the last one was not made, or why there are no holes
    bool carry{true};            // the held pair's Options::carry (true when none is held)
};
State state(std::string_view owner);

// Any thread: whether `place`, met on a surface facing `normal` by what a skater's rig casts (`ray_query`:
// offboard_flight.h's rig_ray_query), is on the face of an end the local skater can go in by, over its opening: nothing is
// there for it to come down on. From near or far, and whether or not its centre is to pass there too. False for another
// skater's, for the far side of what the end is on, and where the end is solid (holes off, shut, no room at the way out).
bool in_opening(std::uintptr_t ray_query, const Vec& place, const Vec& normal) noexcept;

// Physics thread, each step of the local skater, before a waiting warp is carried out. True with the warp to ask for (a
// point p of the skater to turn * (p - from) + to; turn row-major) and the velocity to give it after when it went
// through an end.
struct Crossing {
    std::array<float, 9> turn{1, 0, 0, 0, 1, 0, 0, 0, 1};
    Vec from{}, to{}, velocity{};
    bool set_velocity{};
    bool add_velocity{}; // the velocity is to be added to each body's own, as the warp turned it (exact, turned whole)
    std::uint32_t bail_grace_ms{}; // (Options::bail_grace_ms)
    float level_half_life{};       // (Options::level_out, on the board)
    bool airborne{};               // (on the board) it comes out in the air, not onto the ground: see set_plugin_warp
    bool hold_level{};             // on its feet, it comes out onto ground found there (room_check): a velocity held after is held level (set_plugin_velocity)
    // What a board carried with it off the board is kept out of (set_plugin_warp's WarpClear): the way out's surface, and
    // the ground found in front of a wall's way out. (Not for a crossing made again or a skater put back: clear false.)
    bool clear{};
    Vec clear_point{}, clear_normal{};
    bool clear_ground{};
    float clear_ground_y{};
};
struct Skater {
    Vec root{};
    bool on_board{};
    // Its body's centre, the point that goes through (the pelvis): given every step, on the board and off it, so the
    // point measured is always the same one. Not given: 0.9 m above the root.
    Vec centre{};
    bool centre_known{};
    // Where its bodies are (none: an upright skater about its centre is assumed), and their velocities, whose mean is the
    // skater's speed (none: measured from how its centre moves, which lags it by a few steps).
    std::span<const Vec> bodies{}, velocities{};
    // The way its body faces, along the ground (0: not known; off the board). A skater on its feet is turned about the
    // upright by as much as the doorways turn this (not known: the way it goes, else the way into the end).
    Vec facing{};
    // Its rig's ray query object (offboard_flight.h's rig_ray_query; 0: not known): an opening lets only its rays through.
    std::uintptr_t ray_query{};
    // Off its board, its body a ragdoll (turned whole, as on the board).
    bool ragdoll{};
    // On the ground in this step (on the board not in an air state, nor in a footplant or a boneless with its foot up; off it,
    // not in the air): no gravity is taken out.
    bool grounded{};
    // The gravity it falls with, m/s^2 down (0, not known: the world's).
    float gravity{};
    // The game's physics step: its length (s; 0, not known: the time between looks is taken) and a count of the
    // skater's steps (+1 every step, looked at or not), by which steps not looked at between two looks are told.
    float step_seconds{};
    std::uint64_t step_number{};
};
bool step(const Skater& skater, Crossing& out) noexcept;
// Something of the skater's that goes through on its own: its board, dropped, rolling or falling loose (looked at under
// the skater too, `by_skater` then). Its centre and its bodies' mean velocity this step.
struct Loose {
    Vec centre{}, velocity{};
    float step_seconds{};       // the game's physics step (0, not known: the time between looks is taken)
    std::uint64_t step_number{}; // the game's count of the skater's physics steps (0, not counted: one step since the last look)
    bool moved{};               // moved by something else since the last look (the skater's warp took it along): not measured from there
    bool by_skater{};           // by the skater (in their hands, under them, or by them where they lie): see step_loose
};
// Where it went through: a point `p` of it goes to to + turn * (p - from), every direction is turned by turn (row-major,
// as Crossing's); and the way out's surface (a point on it and its normal), which none of it is to be left behind.
// `added`: to be added to every body's own velocity, turned, so it comes out as the skater does (the way out's least_out
// and most_out, the safety limit, and the fall after a floor's surface given back after the turn). `ground`: the ground
// found in front of a wall's way out, which none of it is to be left below.
struct LooseCrossing {
    std::array<float, 9> turn{};
    Vec from{}, to{}, out_point{}, out_normal{}, added{};
    bool ground{};
    float ground_y{};
};
// Physics thread: whether `thing` went through this step, as the skater's centre does (passing a surface over its
// opening, the level opened there round it too; where it is not opened, coming up against it). Not into one whose way out
// has no room. Not by the end it came out of, for reenter_ms, nor while it is `by_skater`, whose own crossing may
// take it along: gone in over the opening then, it goes through once neither holds, if it is still behind the surface
// over the opening (as the skater who goes back into the way out it came out of; sunk below the opening meanwhile, by at
// most 1.5 m, it is carried as from the opening, lifted straight up onto it); a warp of the skater's that took it along
// (`moved`) forgets that. Carried exactly: what is turned and moved is the caller's.
bool step_loose(const Loose& thing, LooseCrossing& out) noexcept;
// Physics thread, just after step_loose found a crossing: where the caller put the thing's centre (carried, then moved
// out in front of the way out or up onto the ground there), which its next step is measured from.
void loose_placed(const Vec& centre) noexcept;
// Any thread: whether a pair is held now (two relaxed loads and a clock read).
bool active() noexcept;
// Physics thread: whether this step of the skater is worth looking at. False while the last step found it too far from
// both ends to reach one before then at its speed (then the step reads nothing of the skater).
bool wanted() noexcept;
// Physics thread: whether a skater whose centre is there is near enough to an end to go through it in a step or two, so
// that step is worth giving its bodies' places (it takes none otherwise).
bool bodies_wanted(const Vec& centre) noexcept;
// Physics thread: the warp asked for after a crossing could not be asked for (one was waiting), or was refused; the end
// gone into is armed again, so the next step takes the skater through.
void refused(const char* why) noexcept;
// Client thread, every tick while active() or unsaid(): the log, the camera after a crossing, the holes kept near the skater.
void tick(std::uintptr_t image_base) noexcept;
// Whether a crossing or a refusal has come since tick last saw them (a pair ended in the tick it went through still has
// its camera turned and its line said).
bool unsaid() noexcept;
}
