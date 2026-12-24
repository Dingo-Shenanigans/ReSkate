#pragma once
#include "Engine/Game/UI/game_view.h"
#include <cstdint>
#include <array>
#include <optional>
#include <string>
#include "Extension/UI/Overlay/overlay.h"

namespace dingosdk {
// Binds the native camera functions the debug controls use. Installs no hooks.
void initialize_client_source_spawn(std::uintptr_t base);
// Installs the exact camera-reset handler guard; forwarding is unchanged until a Noclip request is queued.
bool start_client_noclip_velocity(std::uintptr_t base) noexcept;
// A plugin's push (skater_push.h): one horizontal velocity at the next on-board physics step,
// in competition physics only. Uses the verified local physics owner and never enables trainer
// boosts.
bool queue_skater_push_velocity(std::uintptr_t client,std::uintptr_t entity,const std::array<float,3>& velocity) noexcept;
// Trainer: at the local skater's next physics update, multiply its upward velocity by
// `factor` if it is off the board and rising (a hippy jump that has just started). One request
// at a time; it expires after 150 ms.
bool queue_jump_scale(std::uintptr_t client, std::uintptr_t entity, float factor) noexcept;
// What the last request did: 0 pending or none, 2 scaled, -1 the skater was not rising yet,
// -2 nothing to scale (on the board, or a state that keeps no velocity), -3 it failed.
struct JumpScaleResult {
    int outcome{};
    float up_speed{}; // before scaling
};
JumpScaleResult take_jump_scale_result() noexcept;
// Trainer: a function to run on the physics thread after each skater's physics update, given that skater's core
// (nullptr: none).
void set_physics_step_callback(void (*callback)(std::uintptr_t core) noexcept) noexcept;
// Trainer: the local skater's push speed as a multiple of the game's own (1 leaves the skater
// alone); `stock` is the game's top pushing speed in m/s. `cruise` above 0 is auto push: a
// rolling skater that is not braking gains speed up to it (m/s). Publish every client tick: it
// expires after 500 ms.
void set_push_speed(std::uintptr_t client, std::uintptr_t entity, float factor, float stock, float cruise) noexcept;
// A plugin's cruise control (reskate.skater.cruise): a rolling skater that is not braking is carried
// up to `speed` (m/s; 0 off, at most 30), and with `may_slow` eased down to it when not pushing. Rides
// on the trainer's skater and expiry (set_push_speed); it expires after 300 ms, so set it every tick.
void set_plugin_cruise(float speed, bool may_slow) noexcept;
// A plugin's velocity (reskate.skater.set_velocity): the board's bodies set to `velocity` (or it added
// to theirs) by the next physics step with the local skater on its board, on the ground or in the air,
// within 500 ms; dropped after. A new one replaces one still waiting (two added, `add`, add up). Off the board the
// velocity the game's own state keeps (a fall's, a dive's) is set or added to as well. With `hold_off_board` (a set one, not
// added): off the board it is set again for that many physics steps after the first, gravity taken off it
// each step, so the game's own on-foot and ragdoll states, which work their velocity out from how far the
// skater moved, take it up rather than what a warp's jump made of it; with `hold_level`, set again as given, no gravity
// taken off (one coming out onto the ground). With `spin` (world axis times rad/s), the first
// step turns the skater as one piece about its middle at that rate as well. One asked while a warp waits, or still
// waiting when one is asked, is that warp's: given after it, and dropped if the warp is refused.
// Returns the velocity's number (for cancel_plugin_velocity), 0 when it is not one.
std::uint64_t set_plugin_velocity(const std::array<float, 3>& velocity, bool add, std::uint32_t hold_off_board = 0,
                                  const std::array<float, 3>* spin = nullptr, bool hold_level = false) noexcept;
// A plugin's warp (reskate.skater.warp): the local skater and its board moved as one rigid
// piece by the next physics step, within 250 ms: a point p of them goes to turn * (p - from) + to, and
// their velocities and spins are turned with them. turn is a proper rotation, row-major. Empty when it
// waits for that step; else why not (one is still waiting, or turn, from or to is not as said). The skater's state, speed
// and trick are kept. On its board in Known Air (201) the skater is handed to the physics air state (200) at the warp
// (no_bail_warp_air): Known Air goes on to the landing it worked out before.
// grace_ms: after the warp, what the move makes of the skater's contacts and pose is not a bail this long (no_bail_warp_grace;
// none where the session's host has No Bail off).
// level_half_life (seconds, 0 to 1; 0 none): on its board, a skater the turn leaves leaning more than 10 degrees is brought
// upright, its up brought back to the world's: every physics step by what is left of the lean
// times (1 - 2^(-dt / half life)), at least 10 degrees a second, as a spin added to every body's own; until upright, landed
// or bailed, or 1.5 s on, when the spin added is taken off again.
// airborne: the warp leaves the skater in the air (out of a floor or a ceiling, or a wall's above the ground): on its
// board in the game's ground state (100), it is handed to the physics air state at the next pick too, as the game hands a
// skater that leaves the ground; the ground state holds the board to the ground it was on.
// clear: off the board, what a board carried with the skater (one in their hands, or going along under or with them) is
// kept out of where it comes out: the surface of the way out (a point on it and its normal), and the ground in front of a
// wall's way out (its height), when there is one. The skater's own place is the caller's; the board is carried by the
// skater's turn, which on foot is about the upright alone, and out of a floor's way out a board rolling under the
// skater came out under the floor. A board with a body behind either is lifted out of it, whole, by at most 1.5 m.
struct WarpClear {
    std::array<float, 3> point{}, normal{};
    bool ground{};
    float ground_y{};
};
const char* set_plugin_warp(const std::array<float, 9>& turn, const std::array<float, 3>& from, const std::array<float, 3>& to,
                            std::uint32_t grace_ms = 0, float level_half_life = 0.0f, bool airborne = false,
                            std::uint64_t* sequence = nullptr, const WarpClear* clear = nullptr) noexcept;
// The warp numbered `sequence` (set_plugin_warp's), or the velocity (and its hold), let go of if it is still the one
// waiting: for a plugin unloaded meanwhile; another asked since is left. A warp let go of counts as refused, reason
// warp_cancelled (and its velocity is not given).
inline constexpr std::uint32_t warp_cancelled = 5;
// The other reasons (PluginWarpReport): refused when no physics step took it in time, a body was not as expected, or a
// read failed; done, but a write failed part of the way.
inline constexpr std::uint32_t warp_late = 1, warp_body_unlike = 2, warp_read_failed = 3, warp_in_part = 4;
void cancel_plugin_warp(std::uint64_t sequence) noexcept;
void cancel_plugin_velocity(std::uint64_t sequence) noexcept;
// What the warps did, for the client thread to say: counts for the process, and the last one's facts.
// reason (the last warp's, done or refused): 0 none, 1 no physics step took it in time, 2 a body was not as expected, 3 a
// read failed, 5 let go of (warp_cancelled; refused); 4 a write failed part of the way (done: the skater was moved, in
// part). refusal: the last refused one's reason alone, kept when a warp is done after it.
struct PluginWarpReport {
    std::uint32_t done{}, refused{}, reason{}, refusal{};
    // The last refusal for a body (reason 2): its index among the skater's bodies, and the check it failed (1 its
    // rotation, 2 its place or velocity not finite or past belief, 3 too far from the skater).
    std::uint32_t refused_body{}, refused_check{};
    bool pending{};
};
PluginWarpReport plugin_warp_report() noexcept;
// A plugin flying the skater it holds (reskate.skater.fly): while noclip is on, each physics step gives
// the skater this velocity (m/s, in the world) in place of the flight keys', for the next 300 ms, so
// it is set every tick. `on` false lets go of it at once (the skater hovers, as held).
void set_plugin_flight(const std::array<float, 3>& velocity, bool on) noexcept;
// Noclip as a plugin's hold of the skater (reskate.skater.freeze), while `held`: it needs no camera
// of its own (nothing flies it by the view), so it starts and goes on beside the free camera a
// plugin's own view is, and neither ends the other. Seen in the game's log on 2026-11-16: with a
// plugin's view up, every hold was refused ("Noclip needs the normal player camera"), taking the
// view ended a hold already on, and starting a hold gave the view back; a plugin doing both each
// tick had them switching each other off.
void set_noclip_hold(bool held) noexcept;
// Noclip is on now (read without the lock: for asking again, not for deciding anything exact).
bool noclip_active() noexcept;
// The skater motion hook is installed and enabled (a plugin's body follow needs it).
bool client_motion_hook_active() noexcept;
// Client thread: no jump scale and no plugin velocity waits for a physics step. Never blocks.
bool client_motion_writers_idle() noexcept;
// Client thread: noclip and the park editor are off and no off-board boost holds the skater.
bool client_debug_motion_clear() noexcept;
// Trainer: gravity in the air on the board, and of the board on its own (dropped, or flung in a bail), as a multiple of the
// game's own (1 leaves both alone). Publish every client tick: it expires after 500 ms.
// landing: the gravity the game plans landings with, as a multiple of its own (0: the same as factor). timing: 0 the game's
// own animation timing in the air, 1 the timing the flight would have at the game's gravity (air_animation_rate is the
// rate that gives it, 1 on the ground).
// Outside air_gravity_least to air_gravity_most, factor counts as 1 and landing as 0.
inline constexpr float air_gravity_least = 0.02f, air_gravity_most = 20.0f;
void set_air_gravity(std::uintptr_t client, std::uintptr_t entity, float factor, float landing = 0, float timing = 0) noexcept;
// Physics thread. The gravity (down) the local skater's flight in Known Air falls with, `written` the one in its record: what
// the trainer last wrote there while it sees to the flights, for the game may have made the record anew in this step with
// another (its own, the landing's or the one before).
float known_air_gravity(float written) noexcept;
float air_animation_rate() noexcept;
// The trainer's pump power: speed added for as long as the skater pumps a transition, sized so
// that `factor` 2 is about one more of the game's own pumps (1 leaves the game alone, under 1
// takes speed away). `pumping` is the game's own word on whether the skater is pumping this tick.
// Publish every client tick: it expires after 500 ms.
void set_pump_power(std::uintptr_t client, std::uintptr_t entity, float factor, bool pumping) noexcept;
// The trainer's revert boost: speed given back on a landing the game auto reverts (client_noclip.cpp).
// `strength` multiplies the boost (1: about +1.5 to +2.6 m/s a landing), 0 switches it off. Call
// every tick: it lapses half a second after the last call.
// What counts as a revert and what it is worth. The defaults are AutoRevertBoost's, plus the
// landing out of line with the travel (see client_noclip.cpp).
struct RevertTuning {
    float min_spin{90.0f};   // degrees the skater must have turned in the air
    float min_slip{90.0f};   // 90: off. Below it: degrees the board lands out of line with the direction of travel also count, or
    float min_twist{40.0f};  // degrees the board must land out of line with the body (a board bend)
    float bend_boost{2.0f};  // m/s for a landing whose board turned 40 degrees past the body, rising to
    float full_boost{4.0f};  // m/s at 360 degrees
    float auto_boost{1.5f};  // m/s once the board turned more than 140 degrees past the body (an auto revert)
    float max_speed{40.0f};  // m/s: nothing is added above this
    float cooldown{0.5f};    // seconds between boosts
    float min_air{0.25f};    // seconds a flight must last
    bool operator==(const RevertTuning &) const = default;
};
void set_revert_boost(std::uintptr_t client, std::uintptr_t entity, float strength, const RevertTuning &tuning = {}) noexcept;
// The last landing the revert boost judged, for the trainer's log: what it measured and what it did.
struct RevertBoostReport {
    std::uint64_t sequence{}; // one more per landing judged; 0: none yet
    float spin{}, board_offset{}, board_rotation{}; // degrees
    float slip{};                                   // degrees the board landed out of line with the direction of travel
    float speed{}, added{};                         // m/s
    std::uint32_t air_ms{}, landed_state{};
    bool board_read{};
    const char *outcome = ""; // "boost", or why not
};
RevertBoostReport revert_boost_report() noexcept;
// The trainer's help back into a ramp off a coping grind, a stall or a handplant (client_noclip.cpp). Publish every
// client tick: it expires after 500 ms. `edge` and `ramp` are level unit vectors (x, z): along the coping, and from
// the coping into the ramp.
struct TransitionAssist {
    float carry{};      // 0..1: how much of the speed along the coping is put back when a coping grind ends without a pop (0: off)
    float drop_speed{}; // m/s: the most speed across the coping, into the ramp, while it is put back (0: no limit)
    float unstick{};    // strength of the push out of a hang-up (0: off)
    float plant{};      // 0..1: a handplant's exit speed moved toward Skate 3's (0: off)
    bool coping{};      // the skater is on a coping grind or stall
    bool transition{};  // the skater rode steep ground in the last seconds
    bool measure{};     // report even with everything off
    std::array<float, 2> edge{}, ramp{};
};
void set_transition_assist(std::uintptr_t client, std::uintptr_t entity, const TransitionAssist &assist) noexcept;
// The last coping grind left without a pop (kind 1), handplant (2) or hung landing off a transition (3), for the
// trainer's log. Speeds in m/s: `in_*` on the last step on the coping, `game_*` what the game made of it a third of a
// second later, `out_*` what the skater had then (the same unless the trainer changed it).
struct TransitionReport {
    std::uint64_t sequence{}; // one more per report; 0: none yet
    int kind{};
    std::uint32_t from{}, to{}, to_last{}; // physics states: on the coping, the first after it, and when the watch ended
    float in_along{}, in_across{}, in_down{};
    float game_along{}, game_across{};
    float out_along{}, out_across{}, out_down{};
    float drop{}, fall{};      // metres lost by then; for a handplant: inside the plant, and a second and a half after it
    std::uint32_t hung{};      // physics steps spent slower than 1.1 m/s in the second and a half after
    std::uint32_t carried{}, kicked{}; // steps on which the trainer changed the velocity
};
TransitionReport transition_report() noexcept;
// Engine-thread-only interactive controls. Presentation callbacks only queue requests.
overlay::DebugModel on_client_debug_tick(std::uintptr_t base, std::uintptr_t client,
    bool can_control, bool camera_phase_observed, const overlay::DebugRequest* request = nullptr,
    const overlay::FlightInput* flight_input = nullptr);
bool restore_client_debug(std::uintptr_t base, std::uintptr_t client, bool camera_phase_observed);
bool client_free_camera_active() noexcept;
// The last verified mode-1 local view, or zero when native placement handed it
// back. Unlike the input-capture lease above, this proves actual selection.
std::uintptr_t client_free_camera_view() noexcept;
// Native camera lease for the party's Spectate action. Null restores only the
// camera acquired by this function; it never changes another debug camera. A positive
// `fov` is applied to the spectate camera while it is held; its own comes back after.
bool update_party_camera(std::uintptr_t base, std::uintptr_t client, bool ready, bool phase,
    const std::array<float, 16>* transform, std::string& detail, float fov = 0) noexcept;
// The local skater's animation component (what the pose hooks are called with), or 0. Client thread.
std::uintptr_t local_skater_component(std::uintptr_t base, std::uintptr_t client) noexcept;
bool read_local_camera_transform(std::uintptr_t base, std::uintptr_t client, std::array<float, 16>& transform) noexcept;
// Publishes the drawn view and returns the original camera for Spectate. Client thread.
std::optional<GameView> publish_local_camera_view(std::uintptr_t base, std::uintptr_t client) noexcept;
}
