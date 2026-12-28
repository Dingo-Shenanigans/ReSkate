#include "doorways.h"
#include "world_holes.h"
#include "posted.h"
#include "Engine/Core/Log/logging.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Multiplayer/Hud/native_party.h"
#include "Extension/Skater/camera_carry.h"
#include "Extension/Skater/client_source_spawn.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <numbers>
#include <optional>

namespace dingosdk::doorways {
namespace {
// A pair is held this long a call, as the level's holes in its openings are (each tick).
constexpr std::uint64_t hold_ms = world_holes::hold_ms;
constexpr float half_most = 5.0f; // an end's half sizes are at most this, m
// The skater measured as the game measures it on foot: its capsule (Engine/Game/Build/20260929/skater_proxy.h) 1.8 m
// tall and 0.5 m round, its centre half its height up from its feet. ReSkate's root is the skater's feet.
constexpr float middle_up = 0.9f;   // the centre above the root
constexpr float hull_half = 0.5f;   // its half width
constexpr float hull_height = 1.8f;
// The least the centre is put out in front of a wall it comes out of: the capsule's half width and a little, as a wall
// it comes out overlapping pushes it.
constexpr float body_half = 0.56f;
constexpr float body_clear = 0.05f; // how far every body of the skater comes out in front of a way out, at least
constexpr std::uint64_t armed_ms = 400; // the centre in front of an end's opening this lately: found behind it, it went through
constexpr std::uint64_t told_ms = 1000; // (carry off) after a crossing told, its end opened as deep as its hole this long
constexpr float unseen_most = 1.5f;   // (so found) no farther behind the surface than this, m: the level is opened that deep
constexpr float opening_more = 0.25f; // the centre goes through this far past the opening's rectangle too, m
// A loose thing gone in over an opening while it could not go through falls behind the surface (the level is open there,
// under it too): carried later from at most this far below the opening, lifted back onto it, m.
constexpr float sunk_most = 1.5f;
constexpr float hole_more = 0.1f;     // the level is opened this far past the opening's rectangle, m
constexpr float hole_front = 0.3f;    // and this far in front of its surface, m
// (behind) What is kept of the world beyond a doorway reaches this far past the opening on every side, and this far more
// than the larger half size deep behind this end's surface, m.
constexpr float environment_radius = 1.9f;
// (behind) And it starts this far behind this end's surface: only contacts at least 2 mm behind it are kept, so the
// other end's own wall, put level with this one's, is never met.
constexpr float behind_start = 0.002f;
// What the openings ask of world_holes stays inside what it takes: an opening's hole, a keep region round it, and both
// as deep as they go.
static_assert(half_most + hole_more <= world_holes::hole_half_most && hole_front <= world_holes::hole_front_most &&
              unseen_most <= world_holes::hole_back_most, "an opening's hole is one world_holes takes");
static_assert(half_most + environment_radius <= world_holes::keep_half_most && half_most + environment_radius <= world_holes::keep_back_most &&
              -behind_start >= world_holes::keep_front_least, "a keep region behind an opening is one world_holes takes");
constexpr std::uint64_t warp_known_ms = 300;  // a crossing's warp neither under way nor done this long after: not carried out
constexpr std::uint64_t given_up_ms = 1000; // an end whose crossing was given up stays shut this long
constexpr std::uint64_t last_ms = 250; // a step this long after the last is not measured from it
constexpr float moved_most = 6.0f;    // farther than this in one step, m: the game moved the skater itself
// Safety, not feel: no speed out is more than this, and a measured speed over the other is not one (the game moved the
// skater itself, or ran two steps at once).
constexpr float safety_most = 60.0f;
constexpr float measured_most = 80.0f;
constexpr float bodies_reach = 4.0f; // a skater within this of an opening may go through it in a step or two, m
constexpr float hole_lead = 0.25f;    // an end is opened this long before the skater's centre gets to it at its speed, s
constexpr float hole_least = 3.0f;    // and at least this far in front of it, m
// An opening's and a linked world's contacts are those of bodies within this of the skater's middle (as last measured,
// a tick or so ago): at least near_least, and near_lead s of its speed more, at most near_most (m).
constexpr float near_least = 2.5f, near_lead = 0.1f, near_most = 10.0f;
// An end placed again within this of where it was, facing within 30 degrees of the same way, has moved on (m, cos).
constexpr float moved_on_most = 0.5f, turned_on_cos = 0.866f;
// The room in front of each end is measured this often, and this soon after an end moved on (ms).
constexpr std::uint64_t measure_every_ms = 500, measure_moved_ms = 100;
// An end is opened behind its surface for this long after the skater was last seen in front of it coming to its opening.
constexpr std::uint64_t came_in_ms = 1000;
constexpr std::uint64_t skip_most_ms = 100; // a skater far from both ends is not looked at for up to this long
constexpr float gravity = 9.81f;      // the world's, m/s^2 down (Skater::gravity where the skater's is another)
constexpr float side_out = 0.5f;      // (unstick) what is round a way out is measured this far in front of it, m
constexpr float side_more = 1.5f;     // and this far past its rectangle's larger half size, m
constexpr float body_round = 0.1f;    // (unstick, exit_centring) a body's own half size, m
// Safety: a skater the game took back to where it went in (see taken_back) is put out in front of that end, found
// behind it this soon after going through, no deeper than this, and no more often than this for one crossing; both ends
// are shut that long after.
constexpr std::uint64_t back_ms = 1500;
constexpr float back_deep = 15.0f;
constexpr std::uint32_t back_most = 3;

float dot(const Vec& a, const Vec& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec add(const Vec& a, const Vec& b) noexcept { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec sub(const Vec& a, const Vec& b) noexcept { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec mul(const Vec& a, float s) noexcept { return {a[0] * s, a[1] * s, a[2] * s}; }
Vec cross(const Vec& a, const Vec& b) noexcept { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
float length(const Vec& a) noexcept { return std::sqrt(dot(a, a)); }

// An end made square: its normal and right of length one, up = normal x right.
struct Square {
    Vec point{}, normal{}, right{}, up{};
    float half_width{}, half_height{};
    std::uintptr_t behind_world{};
    std::uint32_t behind_body{};
    // How far its opening reaches up and down from its middle in the world (its right need not be level).
    float vertical_half() const noexcept { return std::abs(up[1]) * half_height + std::abs(right[1]) * half_width; }
};
bool square(const End& e, Square& out) noexcept {
    const float nl = length(e.normal);
    if (!(nl > 0.5f && nl < 1.5f)) return false;
    out.normal = mul(e.normal, 1 / nl);
    Vec r = sub(e.right, mul(out.normal, dot(e.right, out.normal)));
    const float rl = length(r);
    if (!(rl > 0.1f)) return false;
    out.right = mul(r, 1 / rl);
    out.up = cross(out.normal, out.right);
    out.point = e.point;
    out.half_width = e.half_width, out.half_height = e.half_height;
    out.behind_world = e.behind_world, out.behind_body = e.behind_body;
    return true;
}
// A direction from a to b: right goes to the other's left, up to up, into a to out of b.
Vec carried(const Square& a, const Square& b, const Vec& v) noexcept {
    return add(add(mul(b.right, -dot(a.right, v)), mul(b.up, dot(a.up, v))), mul(b.normal, -dot(a.normal, v)));
}
// The same as a matrix, row-major: m * v = carried(a, b, v).
std::array<float, 9> carried_matrix(const Square& a, const Square& b) noexcept {
    std::array<float, 9> m{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            m[row * 3 + col] = -b.right[row] * a.right[col] + b.up[row] * a.up[col] - b.normal[row] * a.normal[col];
    return m;
}
Vec turned_by(const std::array<float, 9>& m, const Vec& v) noexcept {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}
std::array<float, 9> yaw_matrix(float yaw) noexcept {
    // A turn about the upright by yaw, in the heading's sense (a heading is atan2(x, z)).
    const float c = std::cos(yaw), s = std::sin(yaw);
    return {c, 0, s, 0, 1, 0, -s, 0, c};
}
float heading_of(const Vec& v) noexcept { return std::atan2(v[0], v[2]); }
std::array<float, 4> quaternion_of(const std::array<float, 9>& m) noexcept {
    const float tr = m[0] + m[4] + m[8];
    if (tr > 0) {
        const float s = std::sqrt(tr + 1) * 2;
        return {(m[7] - m[5]) / s, (m[2] - m[6]) / s, (m[3] - m[1]) / s, s / 4};
    }
    if (m[0] > m[4] && m[0] > m[8]) {
        const float s = std::sqrt(1 + m[0] - m[4] - m[8]) * 2;
        return {s / 4, (m[1] + m[3]) / s, (m[2] + m[6]) / s, (m[7] - m[5]) / s};
    }
    if (m[4] > m[8]) {
        const float s = std::sqrt(1 + m[4] - m[0] - m[8]) * 2;
        return {(m[1] + m[3]) / s, s / 4, (m[5] + m[7]) / s, (m[2] - m[6]) / s};
    }
    const float s = std::sqrt(1 + m[8] - m[0] - m[4]) * 2;
    return {(m[2] + m[6]) / s, (m[5] + m[7]) / s, s / 4, (m[3] - m[1]) / s};
}
// Row-major: a turn by `angle` about the unit `axis`, and a then b (a * b).
std::array<float, 9> turn_about(const Vec& axis, float angle) noexcept {
    const float c = std::cos(angle), s = std::sin(angle), k = 1 - c;
    const float x = axis[0], y = axis[1], z = axis[2];
    return {c + k * x * x, k * x * y - s * z, k * x * z + s * y, k * y * x + s * z, c + k * y * y, k * y * z - s * x,
            k * z * x - s * y, k * z * y + s * x, c + k * z * z};
}
std::array<float, 9> times(const std::array<float, 9>& a, const std::array<float, 9>& b) noexcept {
    std::array<float, 9> m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    return m;
}
// Where a turn ends once levelled out (the skater's up brought back to the world's): what it turns the upright to
// turned back to the upright by the shortest way (about the level axis across the two; straight upside down, about the
// turned right), as a turn about the upright alone.
std::array<float, 9> levelled(const std::array<float, 9>& m) noexcept {
    const Vec up{m[1], m[4], m[7]}, forward{m[2], m[5], m[8]};
    Vec axis = cross(up, {0, 1, 0});
    float across = length(axis);
    if (!(across > 1e-4f)) {
        if (up[1] > 0) return yaw_matrix(heading_of(forward));
        axis = {m[0], 0, m[6]}, across = length(axis);
        if (!(across > 1e-4f)) axis = {1, 0, 0}, across = 1;
    }
    const Vec f = turned_by(turn_about(mul(axis, 1 / across), std::acos(std::clamp(up[1], -1.0f, 1.0f))), forward);
    return yaw_matrix(heading_of(f));
}
// How far about the upright a turn takes something upright that faces `facing` (level, of length one): the way it faces
// through the turn, laid along the ground, against the way it faced. Where that comes out straight up or down, the way
// across it (`facing` a quarter turn about the upright) is taken instead: it stays level through any turn of an upright
// thing whose facing goes upright.
float upright_turn(const std::array<float, 9>& m, const Vec& facing) noexcept {
    const auto level = [](const Vec& v) { return Vec{v[0], 0.0f, v[2]}; };
    if (const Vec f = level(turned_by(m, facing)); length(f) > 1e-3f) return heading_of(f) - heading_of(facing);
    const Vec across = turned_by(yaw_matrix(std::numbers::pi_v<float> / 2), facing);
    if (const Vec f = level(turned_by(m, across)); length(f) > 1e-3f) return heading_of(f) - heading_of(across);
    return 0.0f;
}

// What is in front of an end, by rays (the client thread, every half second, with room_check or unstick): the world in front of
// the other end is what the skater meets going through this one. An end whose way out has no room for the skater stays
// solid, and the ground in front of a wall's end is where the skater comes out standing.
struct Room {
    bool known{};
    float clear{9.0f};      // free along the normal, the least of the rays (m)
    bool ground{};          // (a wall's) the ground found in front of it
    float ground_y{};       // its height (world y)
    // (unstick) Free along the surface from side_out in front of its middle, by rays every 45 degrees from its right
    // (toward its up), m: what a body coming out meets beside the way out.
    bool side_known{};
    std::array<float, 8> side{};
};
// (What one thread leaves for another is Posted, posted.h.)
// What the physics thread reads: the two ends, until when they hold, and how (posted by the client thread).
struct Table {
    Square ends[2];
    float least_out[2]{}, most_out[2]{};
    Room room[2];
    Options options;
    float floor_cos{0.8660254f}; // (of options.floor_angle)
    bool holes_on{};
    std::uint64_t placed{};      // counted up when an end is put somewhere else
    std::uint64_t until{};
};
Posted<Table> tables;
bool newest_table(Table& out) noexcept { return tables.read(out); }
void publish(const Table& t) noexcept { tables.post(t); }
std::atomic<std::uint64_t> placed_now{0}; // the newest table's `placed`

// The last crossing, as the physics thread leaves it for the client thread to say (posted before `crossings` is counted
// up).
struct Said {
    int from{};
    int rule{};                  // 0 the centre crossed, 2 came up to a surface not opened
    bool upright{};              // on its feet, turned about the upright; else turned whole, as the doorways turn
    bool airborne{};
    bool exact{};                // came out exactly where it was carried (Options::exact)
    bool carried{true};          // moved through (Options::carry); else only told
    std::uint32_t number{};      // the crossings count it makes (one physics thread posts and counts)
    std::uint32_t joined{};      // crossings carried before it that the client thread had not said: their turns in `turn`
    std::uint32_t warps_done{}, warps_refused{}; // (carried) the warps' counts before its own was asked for
    float speed{}, turned{}, out{}, out_speed{}, cross_x{}, cross_y{}, centred{}, unstuck{}, fallen{};
    Vec to{};
    std::array<float, 9> turn{};
    std::uint64_t at{};
    // The skater's speed each tenth of a second after the crossing before this one, while it was looked at (0: not
    // measured then), for the log: what the game made of the speed it came out with.
    std::array<float, 10> lap{};
};
Posted<Said> said;
std::atomic<std::uint32_t> said_taken{0}; // the number of the last crossing the client thread took to say
// The nearest the skater's middle came to each end's surface lately while in front of its opening, and where in it.
struct Near {
    std::array<float, 2> nearest{9, 9}, x{}, y{}, speed{};
};
Posted<Near> near_said;

// The physics thread's own.
struct Physics {
    Vec last{};                  // the skater's middle at the last step
    std::uint64_t last_at{};
    bool last_on_board{}, last_centre_known{};
    std::uint64_t placed{};      // the table's `placed` it knows
    Vec velocity_in{};           // the velocity the last crossing went in with (given back when its warp is refused)
    std::array<float, 10> lap{}; // (Said::lap) of the last crossing
    Vec speed_out{};             // and the one it came out with, and its turn (a skater taken back is carried again)
    std::array<float, 9> turn_out{1, 0, 0, 0, 1, 0, 0, 0, 1};
    LARGE_INTEGER last_count{};  // (the clock of the last step, for the speed)
    std::uint64_t last_step{};   // (the game's count of the last step looked at: Skater::step_number)
    Vec velocity{};              // the skater's: its bodies' mean, or its middle's smoothed over a few steps
    std::array<std::uint64_t, 2> shut_until{}, armed_until{};
    // (Gone back in over an end's opening while it was shut: through it as it opens again, if still behind it then.)
    std::array<bool, 2> back_in{};
    // The last crossing: the end gone into, when, the centre's way in and way out.
    int from{};
    std::uint64_t at{};
    Vec to{}, warp_from{};
    Near nearby{};               // (posted as near_said when it changes)
    bool nearby_changed{};
    // Far from both ends: not looked at until then, while the ends are still the `skip_placed` ones (wanted, which every
    // skater's physics step asks, at the same time as the local one's writes them).
    std::atomic<std::uint64_t> skip_until{}, skip_placed{};
    std::uint32_t retries{};     // crossings made again after a refused warp, since the last one of its own
    bool retrying{};             // the next crossing is one made again (refused() armed its end), if before retry_until
    std::uint64_t retry_until{};
    std::uint32_t refused_number{}; // the last crossing whose warp was refused: its turn is never carried on in the next
    // Taken back (see taken_back): looked for until then; whether the skater was seen nearer the way out than the way
    // in since the crossing; how often it was put back out; and, once it was, found behind again needs no more proof.
    std::uint64_t back_until{};
    bool arrived{}, back_again{};
    std::uint32_t backs{};
};
Physics physics;
std::atomic<std::uint32_t> crossings{0}, refusals{0};
std::atomic<const char*> refusal_why{nullptr};
std::atomic<int> given_up{-1}; // the end a crossing into was given up on (its warp refused every time), or -1
std::atomic<int> put_back{-1}; // the end the skater was put back out in front of (taken back by the game), or -1
std::atomic<int> carried_again{-1}; // the end a skater taken back was carried through again, or -1
std::atomic<bool> nearest_said{false}; // the client thread has said the nearest: measured anew (Near)
std::atomic<bool> holes_failed{false}; // the level could not be opened when asked: the ends are gone through as not opened
// The skater's middle and velocity as the physics thread measures them, and when (posted whole, once a step it is looked
// at, as the step leaves them: never one step's place with another's speed). `moving_now` is the physics thread's own
// copy.
struct Moving {
    Vec middle{}, speed{};
    std::uint64_t at{};
};
Posted<Moving> moving;
Moving moving_now;
// (step_loose) The loose thing as the physics thread last measured it (posted for the holes round it), and its own last
// place, the end it came out of shut after it, and the ends it went into while it could not go through (back_in).
Posted<Moving> loose_moving;
struct LoosePhysics {
    Vec last{};
    std::uint64_t last_at{}, placed{}, last_step{};
    std::array<std::uint64_t, 2> shut_until{};
    std::array<bool, 2> back_in{};
};
LoosePhysics loose_physics;
std::atomic<std::uint32_t> loose_crossings{0}; // (said by the client thread)
std::atomic<std::uintptr_t> skater_rays{0}; // the skater's ray query object, as the last step was given it
std::atomic<std::uint64_t> active_until{0};
std::array<std::atomic<std::uint64_t>, 2> solid_until{}; // Owner's closed_until, for the other threads

struct Owner {
    std::mutex mutex;
    std::string owner, why;
    std::uint64_t until{};
    Table table{};
    bool holes{};
    std::uint32_t crossings_said{}, refusals_said{};
    std::uint64_t near_said_at{};
    std::array<std::uint64_t, 2> closed_until{}; // an end stays solid until then (exit_solid_ms, given_up_ms, back_ms)
    // carry off: an end gone into is opened as deep as its hole goes until then, not only 0.8 m behind its surface, while
    // the owner moves the skater its own way (told_ms).
    std::array<std::uint64_t, 2> told_until{};
    std::array<std::uint64_t, 2> in_front_at{}; // when the skater was last seen in front of each end, coming to its opening
    std::array<std::uint64_t, 2> loose_front_at{}; // and the loose thing (step_loose)
    std::uint32_t loose_said{};
    std::array<Room, 2> room{};
    std::uint64_t measured_at{};
    std::array<int, 2> blocked_said{-1, -1};
    std::uint64_t placed{};
};
Owner& owner_state() { static auto* value = new Owner; return *value; }
}


std::string set(std::string_view owner, const End& a, const End& b, const Options& options) {
    Table t{};
    for (const auto* e : {&a, &b})
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(e->point[i]) || !std::isfinite(e->normal[i]) || !std::isfinite(e->right[i])) return "a doorway's point, normal and right are finite";
    for (const auto* e : {&a, &b})
        if (!(e->half_width >= 0.2f && e->half_width <= half_most && e->half_height >= 0.2f && e->half_height <= half_most)) return std::format("a doorway's half sizes are 0.2 to {} m", half_most);
    if (!square(a, t.ends[0]) || !square(b, t.ends[1])) return "a doorway's normal is a direction and its right lies along its surface";
    if (length(sub(a.point, b.point)) < 0.5f) return "the two doorways are in one place";
    // (What goes through one comes out up to a few metres from the other: a warp's place is at most 1e5 m out.)
    for (const auto* e : {&a, &b})
        for (int i = 0; i < 3; ++i)
            if (!(std::abs(e->point[i]) <= 1e5f - 10.0f)) return "a doorway is at most 99990 m out from the world's middle";
    for (const auto* e : {&a, &b})
        if (!(e->least_out >= 0 && e->least_out <= 40 && e->most_out >= 0 && e->most_out <= safety_most)) return "a doorway's least_out is 0 to 40 m/s and its most_out 0 to 60";
    if (!(options.floor_angle >= 0 && options.floor_angle <= 60)) return "floor_angle is 0 to 60 degrees";
    if (options.reenter_ms > 5000 || options.camera_hold_ms > 5000 || options.exit_solid_ms > 5000)
        return "reenter_ms, exit_solid_ms and camera_hold_ms are at most 5000";
    if (options.bail_grace_ms > 1000) return "bail_grace_ms is at most 1000";
    if (!(options.level_out >= 0 && options.level_out <= 1)) return "level_out is 0 to 1 second";
    if (!(options.loop_gain >= 0.9f && options.loop_gain <= 1.1f)) return "loop_gain is 0.9 to 1.1";
    if (!(options.exit_centring >= 0 && options.exit_centring <= 40)) return "exit_centring is 0 to 40 m/s";
    if (!(options.exit_margin >= 0 && options.exit_margin <= 1)) return "exit_margin is 0 to 1 m";
    t.options = options;
    t.floor_cos = std::cos(options.floor_angle * (std::numbers::pi_v<float> / 180.0f));
    t.least_out[0] = a.least_out, t.least_out[1] = b.least_out;
    t.most_out[0] = a.most_out, t.most_out[1] = b.most_out;
    auto& o = owner_state();
    std::lock_guard lock(o.mutex);
    const std::uint64_t now = GetTickCount64();
    if (!o.owner.empty() && o.owner != owner && now <= o.until) return "another plugin's doorways hold";
    if (now > o.until) {
        // (Held anew: what went through the last pair, or was refused, since it was last said is not this one's to say.)
        o.crossings_said = crossings.load(std::memory_order_acquire);
        o.refusals_said = refusals.load(std::memory_order_acquire);
        o.closed_until = {};
        for (auto& s : solid_until) s.store(0, std::memory_order_relaxed);
        o.told_until = {}, o.in_front_at = {}, o.blocked_said = {-1, -1}, o.near_said_at = 0;
        o.loose_front_at = {}, o.loose_said = loose_crossings.load(std::memory_order_relaxed);
        o.why.clear();
        holes_failed.store(false, std::memory_order_relaxed);
    }
    t.holes_on = options.holes && world_holes::available() && !holes_failed.load(std::memory_order_relaxed);
    t.until = now + hold_ms;
    // (What was measured of the same ends. An end that moves on a little from tick to tick (on something that moves) is the
    // same end: its room measured again soon, the skater's steps going on. One placed elsewhere is measured again first,
    // and the skater's steps start anew.)
    for (std::size_t i = 0; i < 2; ++i) {
        const float moved = length(sub(o.table.ends[i].point, t.ends[i].point)), facing = dot(o.table.ends[i].normal, t.ends[i].normal);
        if (moved < 0.01f && facing > 0.999f) {
            t.room[i] = o.room[i];
        } else if (moved < moved_on_most && facing > turned_on_cos) {
            t.room[i] = o.room[i];
            o.measured_at = std::min(o.measured_at, now - measure_every_ms + measure_moved_ms);
        } else {
            o.room[i] = Room{}, o.measured_at = 0, ++o.placed;
        }
    }
    t.placed = o.placed;
    publish(t);
    placed_now.store(t.placed, std::memory_order_relaxed);
    active_until.store(t.until, std::memory_order_relaxed);
    o.owner = std::string(owner);
    o.until = t.until;
    o.table = t;
    return {};
}
void end(std::string_view owner) {
    auto& o = owner_state();
    std::lock_guard lock(o.mutex);
    if (o.owner != owner) return;
    publish(Table{});
    active_until.store(0, std::memory_order_relaxed);
    o.until = 0;
    if (o.holes) world_holes::end_holes("doorways");
    o.holes = false;
}
State state(std::string_view owner) {
    auto& o = owner_state();
    std::lock_guard lock(o.mutex);
    State s;
    const auto now = GetTickCount64();
    s.held = o.owner == owner && now <= o.until;
    s.holes = s.held && o.holes;
    // (Crossings and why are the holder's own: another plugin is told only that it holds none.)
    if (o.owner != owner) return s;
    s.crossings = crossings.load(std::memory_order_acquire);
    if (Said last; s.crossings && said.read(last)) {
        s.last_from = last.from + 1;
        // (Its time is the physics thread's clock read, which may be a little after this one's.)
        s.last_ago_ms = now > last.at ? static_cast<double>(now - last.at) : 0.0;
    }
    s.why = o.why;
    s.carry = !s.held || o.table.options.carry;
    return s;
}

namespace {
std::atomic<std::uint32_t> crossings_seen{0}, refusals_seen{0}; // as tick last saw them
std::atomic<bool> said_waiting{false};                          // a crossing whose warp is not known yet
}
bool unsaid() noexcept {
    return said_waiting.load(std::memory_order_relaxed) || crossings.load(std::memory_order_relaxed) != crossings_seen.load(std::memory_order_relaxed) ||
           refusals.load(std::memory_order_relaxed) != refusals_seen.load(std::memory_order_relaxed);
}
bool active() noexcept {
    return tables.newest.load(std::memory_order_relaxed) && GetTickCount64() < active_until.load(std::memory_order_relaxed);
}
bool wanted() noexcept {
    const auto& p = physics;
    const auto until = p.skip_until.load(std::memory_order_relaxed);
    return !(until && GetTickCount64() < until && p.skip_placed.load(std::memory_order_relaxed) == placed_now.load(std::memory_order_relaxed));
}
bool bodies_wanted(const Vec& middle) noexcept {
    Table t;
    if (!newest_table(t)) return false;
    for (const auto& e : t.ends) {
        const Vec rel = sub(middle, e.point);
        const float reach = std::max(e.half_width, e.half_height) + bodies_reach;
        if (dot(rel, rel) < reach * reach) return true;
    }
    return false;
}
void refused(const char* why) noexcept {
    // (The skater is still where it went in: the end it went into is armed again, so the next step takes it through,
    // at the speed it went in with. Not a crossing's warp, when none was made lately: nothing to say.)
    auto& p = physics;
    const auto now = GetTickCount64();
    if (!p.at || now - p.at >= 1000) return;
    p.refused_number = crossings.load(std::memory_order_relaxed);
    if (p.retries < 5) {
        ++p.retries;
        p.retrying = true;
        p.retry_until = now + armed_ms;
        p.armed_until[static_cast<std::size_t>(p.from)] = now + armed_ms;
        p.shut_until = {}, p.back_in = {};
        p.last_at = 0;
        p.velocity = p.velocity_in;
        p.back_until = 0; // (still where it went in because it was never moved: not taken back)
    } else {
        given_up.store(p.from, std::memory_order_relaxed);
    }
    refusal_why.store(why, std::memory_order_relaxed);
    refusals.fetch_add(1, std::memory_order_release);
}

// The contacts a hole in an end switches off in front of it: those facing as a floor's does, or, a wall's, its face and
// the edge where it meets the ground.
float hole_facing(const Square& e, float floor_cos) noexcept { return e.normal[1] > floor_cos ? 0.7f : 0.35f; }
// The room the skater needs in front of an end to come out of it: from a wall, its capsule whole (put out body_half,
// 0.5 m round); from a floor or a ceiling, its height. Less, and the game pushes the capsule out of what it overlaps,
// back into the wall it came out of.
float room_needed(const Square& e, float floor_cos) noexcept { return std::abs(e.normal[1]) > floor_cos ? hull_height + 0.05f : body_half + 0.45f; }
bool way_out_blocked(const Table& t, int out) noexcept {
    const auto& r = t.room[static_cast<std::size_t>(out)];
    return t.options.room_check && r.known && r.clear < room_needed(t.ends[out], t.floor_cos);
}
// A place for the skater's centre in front of an end whose surface is solid, from one anywhere near it: out in front
// by the body's half (by its feet's height from a floor, its head's from a ceiling), and inside the opening far enough
// for the body. Says how far out it was put.
float put_in_front(const Square& b, float floor_cos, Vec& target) noexcept {
    const Vec rel = sub(target, b.point);
    const bool floor = b.normal[1] > floor_cos, ceiling = b.normal[1] < -floor_cos;
    float xb = dot(rel, b.right), yb = dot(rel, b.up);
    const float room_x = std::max(0.0f, b.half_width - hull_half);
    xb = std::clamp(xb, -room_x, room_x);
    if (floor || ceiling) {
        const float room_y = std::max(0.0f, b.half_height - hull_half);
        yb = std::clamp(yb, -room_y, room_y);
    } else if (std::abs(b.up[1]) > 0.7f) {
        // (A wall's: the feet no lower than the opening's bottom, the head no higher than its top. Its up may point
        // down: the plugin's choice of right.)
        const float low = std::min(0.0f, -b.half_height + middle_up), high = std::max(0.0f, b.half_height - (hull_height - middle_up));
        yb = b.up[1] > 0 ? std::clamp(yb, low, high) : std::clamp(yb, -high, -low);
    }
    const float wanted = floor ? middle_up + 0.08f : ceiling ? hull_height - middle_up + 0.08f : body_half;
    const float pushed = std::max(0.0f, wanted - dot(rel, b.normal));
    target = add(add(add(b.point, mul(b.right, xb)), mul(b.up, yb)), mul(b.normal, dot(rel, b.normal) + pushed));
    return pushed;
}
// Taken back. The game moved a skater that had gone through an end back to where it went in, behind that end's surface
// and inside the level (seen 2026-12-15 with a ragdoll that dived through a floor's opening just after a slam: the game
// held it to a place of its own 30 m away, and it fell out of the world under the way in; 2026-12-16, a ragdoll's bodies
// all back at the way in 0.2 s after going through, its capsule still at the way out). The first time, it is carried
// through again as it went, with the speed it came out with: it went through, and the game's own place for it is at the
// way out. Taken back again, it is put out in front of the end it went into, standing still, and both ends are shut for
// a while: it does not fall out of the level. Taken so only on proof: behind that end and no farther from its opening
// than it is deep, nearer where it went in than where it came out, and either never seen nearer the way out since, or
// moved there in a jump (`jumped`).
bool taken_back(const Table& t, Physics& p, const Vec& middle, bool jumped, std::uint64_t now, Crossing& out) noexcept {
    if (now >= p.back_until) return false;
    const bool nearer_in = length(sub(middle, p.warp_from)) < length(sub(middle, p.to));
    if (!nearer_in) {
        if (!jumped) p.arrived = true;
        return false;
    }
    if (p.backs >= back_most || !(jumped || !p.arrived || p.back_again)) return false;
    const auto& a = t.ends[p.from];
    const Vec rel = sub(middle, a.point);
    const float deep = -dot(rel, a.normal);
    if (deep < 0.1f || deep > back_deep) return false;
    if (std::abs(dot(rel, a.right)) > a.half_width + 1.0f + deep || std::abs(dot(rel, a.up)) > a.half_height + 1.0f + deep) return false;
    if (p.backs == 0) {
        const auto& b = t.ends[1 - p.from];
        Vec target = add(b.point, carried(a, b, rel));
        (void)put_in_front(b, t.floor_cos, target);
        out = {};
        out.turn = p.turn_out;
        out.from = middle;
        out.to = target;
        out.velocity = p.speed_out;
        out.set_velocity = true;
        out.bail_grace_ms = t.options.bail_grace_ms;
        ++p.backs;
        p.back_until = now + back_ms;
        p.arrived = false;
        p.to = target, p.warp_from = middle;
        p.shut_until[static_cast<std::size_t>(1 - p.from)] = now + t.options.reenter_ms;
        p.armed_until = {};
        p.last_at = 0;
        p.velocity = p.speed_out;
        carried_again.store(p.from, std::memory_order_release);
        return true;
    }
    Vec target = middle;
    put_in_front(a, t.floor_cos, target);
    const auto& room = t.room[static_cast<std::size_t>(p.from)];
    if (t.options.room_check && std::abs(a.normal[1]) <= t.floor_cos && room.ground && room.ground_y < a.point[1] + a.vertical_half())
        target[1] = std::max(target[1], room.ground_y + middle_up + 0.03f);
    out = {};
    out.from = middle;
    out.to = target;
    out.set_velocity = true; // (still)
    ++p.backs;
    p.back_again = true;
    p.back_until = now + back_ms;
    p.shut_until = {now + back_ms, now + back_ms};
    p.armed_until = {};
    p.last_at = 0;
    p.velocity = {};
    put_back.store(p.from, std::memory_order_release);
    return true;
}
bool step_loose(const Loose& thing, LooseCrossing& out) noexcept {
    if (!tables.newest.load(std::memory_order_relaxed)) return false;
    Table t;
    const auto now = GetTickCount64();
    auto& q = loose_physics;
    if (!newest_table(t) || now >= t.until || !t.options.carry) {
        q.last_at = 0;
        return false;
    }
    if (t.placed != q.placed) q.placed = t.placed, q.shut_until = {}, q.back_in = {}, q.last_at = 0;
    const auto finite = [](const Vec& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); };
    if (!finite(thing.centre) || !finite(thing.velocity) || length(thing.velocity) > measured_most) {
        q.last_at = 0;
        return false;
    }
    // (Moved by something else since the last step, or not looked at lately: not measured from there. The time since: the
    // game's steps since the last look, those not looked at too, or failing that the clock's.)
    const bool had_last = !thing.moved && q.last_at && now - q.last_at < last_ms && length(sub(thing.centre, q.last)) < moved_most;
    if (thing.moved) q.back_in = {};
    const Vec last = had_last ? q.last : thing.centre;
    const std::uint64_t steps = thing.step_number > q.last_step && q.last_step ? std::min<std::uint64_t>(thing.step_number - q.last_step, 30) : 1;
    const float since = had_last ? (thing.step_seconds > 0 ? thing.step_seconds * static_cast<float>(steps) : static_cast<float>(now - q.last_at) / 1000.0f) : 0.0f;
    q.last = thing.centre, q.last_at = now, q.last_step = thing.step_number;
    loose_moving.post(Moving{thing.centre, thing.velocity, now});
    for (int i = 0; i < 2; ++i) {
        const auto si = static_cast<std::size_t>(i);
        const auto& a = t.ends[si];
        const auto& b = t.ends[1 - si];
        const float d0 = dot(sub(last, a.point), a.normal), d1 = dot(sub(thing.centre, a.point), a.normal);
        const float approach = -dot(thing.velocity, a.normal);
        const Vec rel_now = sub(thing.centre, a.point);
        const float x_now = dot(rel_now, a.right), y_now = dot(rel_now, a.up);
        const auto over_opening = [&](const Vec& p) {
            const Vec rel = sub(p, a.point);
            return std::abs(dot(rel, a.right)) <= a.half_width + opening_more && std::abs(dot(rel, a.up)) <= a.half_height + opening_more;
        };
        // (Its centre passed the surface over the opening: there is no other way it got behind it.)
        const bool swept = had_last && d0 > 0 && d1 < 0 && over_opening(add(last, mul(sub(thing.centre, last), d0 / (d0 - d1))));
        // Shut, just come out of it, or by the skater: gone in now is not gone through yet, but not lost either. Left behind
        // the surface in its opened level, it fell out of the world (a board by a skater lying at an opening, or one going
        // round between two openings close together).
        if (now < q.shut_until[si] || thing.by_skater) {
            if (swept) q.back_in[si] = true;
            if (d1 > 0) q.back_in[si] = false;
            continue;
        }
        // (Gone in while it could not go through, and behind it still: through now, whichever way it moves. Sunk below the
        // opening meanwhile, a board waiting by a skater at a wall's, it is lifted straight up onto it, by the least that
        // puts it 0.1 m inside, at most sunk_most, and carried as from there: asked to be level with the opening still, a
        // slow one by a skater lying at an opening on the ground fell out of it and was lost.)
        const auto lift_onto = [&](const Vec& p) -> std::optional<float> {
            if (over_opening(p)) return 0.0f;
            const Vec rel = sub(p, a.point);
            float lo = 0.0f, hi = sunk_most;
            const auto keep = [&](float at, float rise, float half) {
                if (std::abs(rise) < 1e-4f) {
                    if (!(std::abs(at) <= half + opening_more)) lo = 1.0f, hi = 0.0f;
                    return;
                }
                const float s0 = (-(half - 0.1f) - at) / rise, s1 = (half - 0.1f - at) / rise;
                lo = std::max(lo, std::min(s0, s1)), hi = std::min(hi, std::max(s0, s1));
            };
            keep(dot(rel, a.right), a.right[1], a.half_width);
            keep(dot(rel, a.up), a.up[1], a.half_height);
            // (Still behind the surface once lifted: a slope's comes up toward its front.)
            if (a.normal[1] > 1e-4f) hi = std::min(hi, -dot(rel, a.normal) / a.normal[1] - 0.01f);
            if (!(lo <= hi)) return std::nullopt;
            return lo;
        };
        bool through = swept;
        float lifted = 0.0f;
        if (!through && q.back_in[si] && d1 < 0 && d1 > -unseen_most)
            if (const auto s = lift_onto(thing.centre)) through = true, lifted = *s;
        q.back_in[si] = false;
        // (Not opened: against the surface over the opening and going into it.)
        if (!through && !t.holes_on && d1 > -0.2f && std::abs(x_now) <= a.half_width && std::abs(y_now) <= a.half_height)
            through = d1 < 0.25f + std::max(0.0f, approach) * 0.05f && approach > 0.3f;
        if (!through || way_out_blocked(t, 1 - i)) continue;
        out.turn = carried_matrix(a, b);
        out.from = sub(a.point, Vec{0.0f, lifted, 0.0f}), out.to = b.point;
        out.out_point = b.point, out.out_normal = b.normal;
        // Its speed as the skater's (step): what gravity gave it after its centre passed a floor's surface, falling into
        // it, taken out before the turn and given back after times loop_gain, then the way out's least and most and the
        // safety limit. Turned whole, a board falling between two floors' openings came out faster every pass. (The world's
        // gravity, also under the trainer's: what the engine's gave it too much in this step is still on it, loose_board.h.)
        float after = 0.0f;
        if (had_last && d0 > 0 && d1 < 0 && a.normal[1] > t.floor_cos) after = since * (-d1 / (d0 - d1));
        const Vec fallen{0.0f, -gravity * std::clamp(after, 0.0f, 0.1f), 0.0f};
        const Vec turned_speed = carried(a, b, thing.velocity);
        Vec speed = add(carried(a, b, sub(thing.velocity, fallen)), mul(fallen, t.options.loop_gain));
        const float least = t.least_out[1 - si], most = t.most_out[1 - si];
        const float out_speed = dot(speed, b.normal);
        if (least > 0 && out_speed < least) speed = add(speed, mul(b.normal, least - out_speed));
        else if (const float l = length(speed); most > 0 && l > most) speed = mul(speed, most / l);
        if (const float l = length(speed); l > safety_most) speed = mul(speed, safety_most / l);
        out.added = finite(speed) ? sub(speed, turned_speed) : Vec{};
        // (The ground found in front of a wall's way out, as for the skater.)
        const bool floor_exit = b.normal[1] > t.floor_cos, ceiling_exit = b.normal[1] < -t.floor_cos;
        const auto& room = t.room[1 - si];
        out.ground = t.options.room_check && !floor_exit && !ceiling_exit && room.ground && room.ground_y > b.point[1] - b.vertical_half() - 0.6f &&
                     room.ground_y < b.point[1] + b.vertical_half();
        out.ground_y = room.ground_y;
        // (Only the way out shut, as for the skater: the way in shut too, a board going round between a floor's opening and
        // a ceiling's fell through the floor's while it was.)
        q.shut_until[1 - si] = now + std::max<std::uint64_t>(t.options.reenter_ms, 150);
        q.back_in = {};
        // (The next step is measured from where it comes out, as carried, or as the caller put it (loose_placed). Not
        // measured then, a board that crossed the gap between two openings in two steps went on unseen: at the game's
        // 30 Hz setting, openings 3 m apart lost it from about 45 m/s.)
        q.last = add(out.to, turned_by(out.turn, sub(thing.centre, out.from)));
        loose_crossings.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}
void loose_placed(const Vec& centre) noexcept {
    if (std::isfinite(centre[0]) && std::isfinite(centre[1]) && std::isfinite(centre[2])) loose_physics.last = centre;
}
bool in_opening(std::uintptr_t ray_query, const Vec& place, const Vec& normal) noexcept {
    if (!ray_query || ray_query != skater_rays.load(std::memory_order_relaxed)) return false;
    const float nl = length(normal);
    if (!std::isfinite(nl) || nl <= 0.0f) return false;
    Table t;
    const auto now = GetTickCount64();
    if (!newest_table(t) || now >= t.until || !t.holes_on) return false;
    for (std::size_t i = 0; i < 2; ++i) {
        if (now < solid_until[i].load(std::memory_order_relaxed) || way_out_blocked(t, static_cast<int>(1 - i))) continue;
        // (As far as the level is opened there, tick, and facing the way the end does: the top of a deck with an end under it
        // faces the other way, and the ground by a wall's across it.)
        const auto& e = t.ends[i];
        const Vec rel = sub(place, e.point);
        const float d = dot(rel, e.normal);
        if (d <= hole_front && d >= -unseen_most && std::abs(dot(rel, e.right)) < e.half_width + hole_more &&
            std::abs(dot(rel, e.up)) < e.half_height + hole_more && dot(normal, e.normal) >= hole_facing(e, t.floor_cos) * nl)
            return true;
    }
    return false;
}
bool step(const Skater& skater, Crossing& out) noexcept {
    skater_rays.store(skater.ray_query, std::memory_order_relaxed);
    if (!tables.newest.load(std::memory_order_relaxed)) return false;
    Table t;
    const auto now = GetTickCount64();
    auto& p = physics;
    if (!newest_table(t) || now >= t.until) {
        p.last_at = 0;
        return false;
    }
    // (An end put somewhere else: what was known of the skater and the old one is not of the new.)
    if (t.placed != p.placed) {
        p.placed = t.placed;
        p.armed_until = {}, p.shut_until = {}, p.back_in = {};
        p.last_at = 0;
        p.back_until = 0;
        p.skip_until.store(0, std::memory_order_relaxed);
    }
    const bool on_board = skater.on_board;
    const auto finite = [](const Vec& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); };
    // The point that goes through: the body's centre (its pelvis), else the middle of an upright skater over its root.
    const bool centre_known = skater.centre_known && finite(skater.centre);
    const Vec middle = centre_known ? skater.centre : Vec{skater.root[0], skater.root[1] + middle_up, skater.root[2]};
    if (!finite(middle)) return false;
    if (nearest_said.load(std::memory_order_relaxed) && nearest_said.exchange(false, std::memory_order_relaxed)) p.nearby.nearest = {9, 9}, p.nearby_changed = true;
    // The step's length by the clock (this is not called on every physics step the game makes: its own length is not
    // the time since the last call).
    static const float count_seconds = [] {
        LARGE_INTEGER rate{};
        QueryPerformanceFrequency(&rate);
        return rate.QuadPart > 0 ? 1.0f / static_cast<float>(rate.QuadPart) : 0.0f;
    }();
    LARGE_INTEGER count{};
    QueryPerformanceCounter(&count);
    // (The pelvis is the same point on the board and off it. Without it, getting on or off the board changes which point
    // of the skater the root is: not a move, and the speed is kept.)
    const bool lately = p.last_at && now - p.last_at < last_ms;
    const bool same_point = centre_known ? p.last_centre_known : !p.last_centre_known && p.last_on_board == on_board;
    const bool had_last = lately && same_point;
    const Vec last = had_last ? p.last : middle;
    const float elapsed = had_last ? static_cast<float>(count.QuadPart - p.last_count.QuadPart) * count_seconds : 0.0f;
    // The game's own time between the two looks: its step's length, times the steps since the last look (those not looked
    // at count too). Not known, the clock's.
    const std::uint64_t steps = had_last && skater.step_number > p.last_step ? skater.step_number - p.last_step : 0;
    const float step_elapsed = skater.step_seconds > 0 && steps > 0 && steps <= 30 ? skater.step_seconds * static_cast<float>(steps) : elapsed;
    p.last = middle, p.last_at = now, p.last_count = count, p.last_on_board = on_board, p.last_centre_known = centre_known;
    p.last_step = skater.step_number;
    const Vec moved = sub(middle, last);
    // (Moved by something else: a respawn, a teleport. Steps not looked at, far from the ends, may lie between the two.)
    const bool jumped = length(moved) > std::max(moved_most, measured_most * elapsed);
    if (jumped) p.velocity = {};
    // The skater's velocity: the mean of its bodies' own, the game's. Read in the
    // same step, it does not lag; the speed told from how the centre moves is the stand-in where they are not given.
    Vec bodies_velocity{};
    int moving_bodies = 0;
    for (const auto& v : skater.velocities)
        if (finite(v) && length(v) <= measured_most) bodies_velocity = add(bodies_velocity, v), ++moving_bodies;
    if (moving_bodies) p.velocity = mul(bodies_velocity, 1.0f / static_cast<float>(moving_bodies));
    if (moving_bodies && p.at && now >= p.at)
        if (const auto tenth = (now - p.at) / 100; tenth < p.lap.size() && p.lap[tenth] == 0.0f) p.lap[tenth] = std::max(length(p.velocity), 0.01f);
    // (Where it is carried to, at the speed it is given, as after a crossing: see below.)
    if (taken_back(t, p, middle, jumped, now, out)) {
        moving_now = {out.to, p.velocity, now};
        moving.post(moving_now);
        return true;
    }
    if (jumped) {
        moving_now = {middle, p.velocity, now};
        moving.post(moving_now);
        return false;
    }
    if (!moving_bodies && had_last && elapsed > 1e-3f) {
        const Vec v = mul(moved, 1 / elapsed);
        // (Faster than anything goes: two of the game's steps run one right after the other, or the game moved the skater
        // itself. Not taken for a speed, and the speed kept; the crossing is still looked for, by where the skater is.)
        if (length(v) <= measured_most) {
            const float k = std::clamp(elapsed / 0.05f, 0.25f, 1.0f); // (about 50 ms of smoothing)
            p.velocity = add(mul(p.velocity, 1 - k), mul(v, k));
        }
    } else if (!moving_bodies && !lately && now - p.at > 500) {
        p.velocity = {}; // (not just after a crossing: its speed out is kept, the first steps after it not measured)
    }
    const Vec velocity = p.velocity;
    moving_now = {middle, velocity, now};
    for (int i = 0; i < 2; ++i) {
        const auto& a = t.ends[i];
        const auto& b = t.ends[1 - i];
        const auto si = static_cast<std::size_t>(i);
        const float d0 = dot(sub(last, a.point), a.normal), d1 = dot(sub(middle, a.point), a.normal);
        const float approach = -dot(velocity, a.normal);
        const Vec rel_now = sub(middle, a.point);
        const float x_now = dot(rel_now, a.right), y_now = dot(rel_now, a.up);
        // Armed while the centre is in front of the opening, near it: found behind the surface soon after, still moving
        // into it, it went through, even when the step it did so in was not seen.
        if (d1 > 0 && d1 < 2.0f && std::abs(x_now) < a.half_width + 1.0f && std::abs(y_now) < a.half_height + 1.0f) p.armed_until[si] = now + armed_ms;
        // (For the log: how near it came, while in front of the opening.)
        if (d1 > -0.5f && d1 < p.nearby.nearest[si] && std::abs(x_now) < a.half_width * 1.5f && std::abs(y_now) < a.half_height * 1.5f) {
            p.nearby.nearest[si] = d1;
            p.nearby.x[si] = x_now / a.half_width, p.nearby.y[si] = y_now / a.half_height;
            p.nearby.speed[si] = approach;
            p.nearby_changed = true;
        }
        const bool swept = had_last && d0 > 0 && d1 < 0;
        const auto over_opening = [&](const Vec& q) {
            const Vec rel = sub(q, a.point);
            return std::abs(dot(rel, a.right)) <= a.half_width + opening_more && std::abs(dot(rel, a.up)) <= a.half_height + opening_more;
        };
        if (now < p.shut_until[si]) {
            // Just come out of it and straight back in over its opening: not gone through while it is shut, but not lost
            // either. Left behind the surface in its opened level, a skater on foot fell through the world.
            if (swept && over_opening(add(last, mul(moved, d0 / (d0 - d1))))) p.back_in[si] = true;
            if (d1 > 0) p.back_in[si] = false;
            continue;
        }
        int rule = -1;
        Vec at = middle; // the centre where it went through
        // Through, whatever way the surface faces (one rule for walls, floors and ceilings): the centre
        // was in front of the surface a step ago and is behind it now, and where it passed the surface is over the
        // opening. However far behind: a fast skater is a long way through in one step.
        // (Over the opening's rectangle and a little more, by what the level is opened past it and half a board's width:
        // what came behind the surface there came through the opening, and left there it would be inside the level.)
        if (swept || (d1 < 0 && d1 > -unseen_most && now < p.armed_until[si] && approach > 0)) {
            if (swept) at = add(last, mul(moved, d0 / (d0 - d1)));
            if (over_opening(at)) rule = 0;
        }
        // (Gone back in while it was shut, and behind it still: through now, whichever way it moves.)
        if (rule < 0 && p.back_in[si] && d1 < 0 && d1 > -unseen_most && over_opening(middle)) rule = 0;
        p.back_in[si] = false;
        // Where the level cannot be opened, the surface stops the skater short of it: through once its body all but
        // touches it, moving into it.
        if (rule < 0 && !t.holes_on && d1 > -0.3f && d1 < body_half + 0.1f + std::max(0.0f, approach) * 0.05f && approach > 0.3f &&
            std::abs(x_now) <= a.half_width && std::abs(y_now) <= a.half_height) rule = 2;
        if (rule < 0) continue;
        // The other's way out has no room (room_check): what is there stops the skater.
        if (way_out_blocked(t, 1 - i)) continue;
        // carry off: told, not moved. Its ends shut for reenter_ms so it is told once, and nothing to take back.
        if (!t.options.carry) {
            Said s;
            s.from = i;
            s.rule = rule;
            s.carried = false;
            s.speed = length(velocity);
            s.cross_x = dot(sub(at, a.point), a.right) / a.half_width, s.cross_y = dot(sub(at, a.point), a.up) / a.half_height;
            s.to = middle;
            s.at = now;
            s.number = crossings.load(std::memory_order_relaxed) + 1;
            said.post(s);
            p.from = i;
            p.at = now;
            p.shut_until = {now + t.options.reenter_ms, now + t.options.reenter_ms};
            p.armed_until = {};
            p.back_until = 0, p.arrived = true, p.back_again = false, p.backs = 0;
            p.nearby.nearest = {9, 9};
            near_said.post(p.nearby);
            p.nearby_changed = false;
            moving.post(moving_now);
            crossings.fetch_add(1, std::memory_order_release);
            return false;
        }

        const auto m = carried_matrix(a, b);
        const Vec cross_rel = sub(at, a.point);
        const bool floor_exit = b.normal[1] > t.floor_cos, ceiling_exit = b.normal[1] < -t.floor_cos;
        const auto& room = t.room[static_cast<std::size_t>(1 - i)];
        // (The ground found in front of a wall's way out, when it is no lower than a step below the opening.)
        const bool ground = t.options.room_check && !floor_exit && !ceiling_exit && room.ground && room.ground_y > b.point[1] - b.vertical_half() - 0.6f &&
                            room.ground_y < b.point[1] + b.vertical_half();
        // Where it comes out. exact (the level opened at both ends): where going through carries its centre, as far in
        // front of the way out as it went behind the way in. Else the other
        // surface is solid there: out in front of it by the body's half (by its feet's height from a floor, its head's
        // from a ceiling), and inside its opening far enough for the body.
        const bool exact = t.options.exact && t.holes_on && rule == 0;
        Vec target = add(b.point, carried(a, b, rule == 2 ? cross_rel : sub(middle, a.point)));
        float pushed = 0.0f;
        if (!exact) pushed = put_in_front(b, t.floor_cos, target);
        // (The way out solid) Out of a wall: standing on the ground found in front of it, never in it; a little above it
        // is left to fall. Come out exactly, the centre is where going through carries it.
        if (ground && !exact) target[1] = std::max(target[1], room.ground_y + middle_up + 0.03f);
        // The speed: turned whole, then the plugin's least out along the other's normal, else its most in all, and the
        // safety limit always. What gravity gave it in the part of the step after its centre passed the surface (in the
        // air: the swept test's share of the game's step; found behind it, the time since at its speed into it) is taken
        // out before it is turned and given back after, times loop_gain. Turned with the rest, a fall between two floors'
        // openings came out of the lower faster every pass. On the ground the ground held it up: nothing to take out.
        float after = 0.0f;
        if (rule == 0 && !skater.grounded) after = swept ? step_elapsed * (1.0f - d0 / (d0 - d1)) : -d1 / std::max(approach, 0.5f);
        const Vec fallen{0.0f, -(skater.gravity > 0 ? skater.gravity : gravity) * std::clamp(after, 0.0f, 0.1f), 0.0f};
        Vec speed = add(carried(a, b, sub(velocity, fallen)), mul(fallen, t.options.loop_gain));
        const float least = t.least_out[1 - i], most = t.most_out[1 - i];
        const float out_speed = dot(speed, b.normal);
        if (least > 0 && out_speed < least) speed = add(speed, mul(b.normal, least - out_speed));
        else if (const float l = length(speed); most > 0 && l > most) speed = mul(speed, most / l);
        if (const float l = length(speed); l > safety_most) speed = mul(speed, safety_most / l);
        // The skater's turn, one for all of it. On its board or in a ragdoll: the doorways' own, whole, so every body is
        // as it was about the others and goes on turning as it did (a flip, a spin, a tumble), however the ends face. On
        // its feet the game keeps it upright: turned about the upright by as much as the doorways turn the way it faces,
        // that way carried through and laid along the ground (where it comes out straight up or down, the way across it
        // instead). Its speed is turned whole either way, above.
        const float in_speed = length(velocity);
        std::array<float, 9> turn = m;
        bool upright = false;
        if (!on_board && !skater.ragdoll) {
            Vec facing{skater.facing[0], 0.0f, skater.facing[2]};
            if (!(finite(facing) && length(facing) > 0.1f)) facing = {velocity[0], 0.0f, velocity[2]};
            if (!(length(facing) > 0.1f)) facing = {-a.normal[0], 0.0f, -a.normal[2]};
            if (!(length(facing) > 0.1f)) facing = {a.up[0], 0.0f, a.up[2]};
            turn = yaw_matrix(length(facing) > 0.1f ? upright_turn(m, mul(facing, 1 / length(facing))) : 0.0f);
            upright = true;
        }
        // Where the bodies come out, about the centre, along the way out's right and up (from its middle).
        const auto spread = [&](float& x_low, float& x_high, float& y_low, float& y_high) {
            const Vec rel_c = sub(target, b.point);
            const float xc = dot(rel_c, b.right), yc = dot(rel_c, b.up);
            x_low = xc - hull_half, x_high = xc + hull_half, y_low = yc - hull_half, y_high = yc + hull_half;
            if (skater.bodies.empty()) return;
            x_low = y_low = 1e9f, x_high = y_high = -1e9f;
            for (const auto& body : skater.bodies) {
                const Vec rel_q = sub(add(target, turned_by(turn, sub(body, middle))), b.point);
                if (!finite(rel_q)) continue;
                const float x = dot(rel_q, b.right), y = dot(rel_q, b.up);
                x_low = std::min(x_low, x - body_round), x_high = std::max(x_high, x + body_round);
                y_low = std::min(y_low, y - body_round), y_high = std::max(y_high, y + body_round);
            }
            if (!(x_low <= x_high)) x_low = xc - hull_half, x_high = xc + hull_half, y_low = yc - hull_half, y_high = yc + hull_half;
        };
        // exit_centring: out fast along the normal (or out of a slope's), every body exit_margin inside the way out's
        // rectangle, a flung skater nudged toward the way out's middle: only as far as that takes, and
        // to the middle where the skater is wider than the room.
        float centred = 0.0f;
        const bool slope_exit = !floor_exit && !ceiling_exit && std::abs(b.normal[1]) > 0.1736f;
        if (t.options.exit_centring > 0 && (dot(speed, b.normal) > t.options.exit_centring || slope_exit)) {
            float x_low{}, x_high{}, y_low{}, y_high{};
            spread(x_low, x_high, y_low, y_high);
            const auto nudge = [](float low, float high, float room) {
                if (room <= 0) return -(low + high) / 2;
                if (high > room && low < -room) return -(low + high) / 2;
                return high > room ? room - high : low < -room ? -room - low : 0.0f;
            };
            const float dx = nudge(x_low, x_high, b.half_width - t.options.exit_margin), dy = nudge(y_low, y_high, b.half_height - t.options.exit_margin);
            target = add(target, add(mul(b.right, dx), mul(b.up, dy)));
            centred = std::sqrt(dx * dx + dy * dy);
        }
        // unstick: a body that would come out inside what is beside the way out (measured from its middle, side_out in
        // front of it, every 45 degrees round) moves the skater away from that first, along the surface, its centre as
        // far in front as it was: the skater freed toward the nearest room, the centre in front. Only
        // then is what is still behind the surface pushed out along the normal (below).
        float unstuck = 0.0f;
        if (t.options.unstick && room.side_known) {
            const Vec rel_c = sub(target, b.point);
            const float xc = dot(rel_c, b.right), yc = dot(rel_c, b.up);
            float push_low[2]{0, 0}, push_high[2]{0, 0}; // (along right, along up: the most it must go each way)
            const auto meet = [&](float x, float y, float size) {
                const float reach = std::sqrt(x * x + y * y) + size;
                if (reach < 1e-3f) return;
                const int k = static_cast<int>(std::lround(std::atan2(y, x) / (std::numbers::pi_v<float> / 4))) & 7;
                const float short_by = reach - room.side[static_cast<std::size_t>(k)];
                if (short_by <= 0) return;
                const float angle = static_cast<float>(k) * (std::numbers::pi_v<float> / 4);
                const float px = -std::cos(angle) * short_by, py = -std::sin(angle) * short_by;
                push_low[0] = std::min(push_low[0], px), push_high[0] = std::max(push_high[0], px);
                push_low[1] = std::min(push_low[1], py), push_high[1] = std::max(push_high[1], py);
            };
            if (skater.bodies.empty()) meet(xc, yc, hull_half);
            for (const auto& body : skater.bodies) {
                const Vec rel_q = sub(add(target, turned_by(turn, sub(body, middle))), b.point);
                if (finite(rel_q)) meet(dot(rel_q, b.right), dot(rel_q, b.up), body_round);
            }
            // (Caught on both sides of an axis: between the two.)
            float dx = push_low[0] + push_high[0], dy = push_low[1] + push_high[1];
            if (const float l = std::sqrt(dx * dx + dy * dy); l > 1.0f) dx /= l, dy /= l;
            target = add(target, add(mul(b.right, dx), mul(b.up, dy)));
            unstuck = std::sqrt(dx * dx + dy * dy);
        }
        // Every body of the skater above the ground found in front of a wall's way out, and, the way out solid, out in
        // front of it: the place above is for an upright skater, and one diving through a floor's opening came out of a
        // wall head first, its head in the ground, and fell out of the world (2026-12-15). Come out exactly, a body
        // behind the way out's surface is in its opening (opened, see tick) or round it, inside what the doorway is on:
        // that one is put out in front too (a skater going in high, its head above the opening, came out with its head
        // in the wall over the other and was thrown out of it).
        float out_more = 0.0f, up_more = 0.0f;
        for (const auto& body : skater.bodies) {
            const Vec q = add(target, turned_by(turn, sub(body, middle)));
            if (!std::isfinite(q[0]) || !std::isfinite(q[1]) || !std::isfinite(q[2])) continue;
            const Vec rel_q = sub(q, b.point);
            const bool round = std::abs(dot(rel_q, b.right)) > b.half_width + hole_more || std::abs(dot(rel_q, b.up)) > b.half_height + hole_more;
            if (!exact || round) out_more = std::max(out_more, body_clear - dot(rel_q, b.normal));
            if (ground) up_more = std::max(up_more, room.ground_y + body_clear - q[1]);
        }
        out_more = std::min(out_more, 1.5f), up_more = std::min(up_more, 1.5f);
        target = add(target, mul(b.normal, out_more));
        target[1] += up_more;
        out.turn = turn;
        // (On the board) out in the air: out of a floor's or a ceiling's, or a wall's with no ground found in front of it or
        // above that ground. The game's ground state lets it go (set_plugin_warp).
        const bool lands = !(floor_exit || ceiling_exit ||
                             (t.options.room_check && room.known && !(ground && target[1] <= room.ground_y + middle_up + 0.3f)));
        out.airborne = on_board && !lands;
        // (On its feet, set whole and held a few steps) held as given where it comes out onto the ground: held with
        // gravity taken off, one walking out of a wall's way out was pushed down into the floor. Only where the ground was
        // found in front of it (room_check): with nothing looked for there, one held level out in the air hung in it for
        // those steps. (Not a ragdoll: it falls.)
        out.hold_level = lands && t.options.room_check && room.known && !on_board && !skater.ragdoll;
        out.from = middle;
        out.to = target;
        out.clear = true, out.clear_point = b.point, out.clear_normal = b.normal;
        out.clear_ground = ground, out.clear_ground_y = room.ground_y;
        out.bail_grace_ms = t.options.bail_grace_ms;
        out.velocity = speed;
        out.set_velocity = true;
        out.add_velocity = false;
        if (exact && (on_board || skater.ragdoll)) {
            // (Turned whole, each body keeps its own velocity, turned by the warp: a board flipping or spinning, or a body
            // tumbling, goes on doing so. What the least and most out change of the turned measured velocity is added to
            // every body alike. On its feet the game's own states carry the skater: they are given the speed whole.)
            out.velocity = sub(speed, turned_by(turn, velocity));
            out.add_velocity = true;
            out.set_velocity = length(out.velocity) > 0.05f;
        }
        // level_out: the warp brings a skater it leaves leaning upright again, step by step (set_plugin_warp).
        out.level_half_life = on_board ? t.options.level_out : 0.0f;
        Said s;
        s.from = i;
        s.rule = rule;
        s.upright = upright;
        s.airborne = out.airborne;
        s.exact = exact;
        s.speed = in_speed;
        s.out_speed = length(speed);
        s.turned = heading_of(turned_by(levelled(turn), {0, 0, 1}));
        s.out = pushed + out_more + up_more;
        s.centred = centred, s.unstuck = unstuck, s.fallen = -fallen[1];
        s.cross_x = dot(cross_rel, a.right) / a.half_width, s.cross_y = dot(cross_rel, a.up) / a.half_height;
        s.to = target;
        s.turn = turn;
        // (The one before not taken by the client thread yet, two crossings between its looks: its turn is carried on in
        // this one's, so the camera is turned by both. Not one whose warp was refused: the skater was never turned by it.)
        if (Said before; said.read(before) && before.carried && before.number && before.number != said_taken.load(std::memory_order_acquire) &&
                         before.number != p.refused_number) {
            s.turn = times(turn, before.turn);
            s.joined = before.joined + 1;
        }
        const auto warps = plugin_warp_report();
        s.warps_done = warps.done, s.warps_refused = warps.refused;
        s.at = now;
        s.lap = p.lap;
        p.lap = {};
        s.number = crossings.load(std::memory_order_relaxed) + 1;
        said.post(s);
        p.from = i;
        p.to = target;
        p.warp_from = middle;
        // (Not gone back in while its end was armed again: this crossing is another, not the refused one made again.)
        if (!(p.retrying && now < p.retry_until)) p.retries = 0;
        p.retrying = false;
        p.at = now;
        p.shut_until[static_cast<std::size_t>(1 - i)] = now + t.options.reenter_ms;
        p.armed_until = {};
        p.last_at = 0;
        p.back_until = now + back_ms, p.arrived = false, p.back_again = false, p.backs = 0;
        p.velocity_in = velocity;
        p.velocity = speed;
        p.speed_out = speed, p.turn_out = turn;
        p.nearby.nearest = {9, 9};
        near_said.post(p.nearby);
        p.nearby_changed = false;
        p.skip_until.store(0, std::memory_order_relaxed);
        // (The level is opened round where the skater now is: the client thread's next look sees it at the way out, going
        // out of it. Not measured again for the first steps after the warp, the skater was taken for still at the way in
        // with its old speed, and the way out was left whole round the bodies still behind its surface.)
        moving_now = {target, speed, now};
        moving.post(moving_now);
        crossings.fetch_add(1, std::memory_order_release);
        return true;
    }
    moving.post(moving_now);
    if (p.nearby_changed) near_said.post(p.nearby), p.nearby_changed = false;
    // Far from both ends (as far as it can go before an end's level is opened and its bodies are wanted, and more): the
    // next steps need not look at the skater, for as long as it cannot come near one even 30 m/s faster. Not while it
    // may still be taken back after a crossing.
    if (now >= p.back_until) {
        const float speed = length(velocity);
        float gap = 1e9f;
        for (const auto& e : t.ends)
            gap = std::min(gap, length(sub(middle, e.point)) - std::max(e.half_width, e.half_height) - bodies_reach - std::max(hole_least, speed * hole_lead));
        // (Bounded as a float before it is a whole number: ends a long way off, or a speed not a number, are none.)
        if (const float ms = gap / (speed + 30.0f) * 1000.0f; gap > 0 && ms > 0) {
            p.skip_placed.store(t.placed, std::memory_order_relaxed);
            p.skip_until.store(now + (ms < static_cast<float>(skip_most_ms) ? static_cast<std::uint64_t>(ms) : skip_most_ms), std::memory_order_relaxed);
        }
    }
    return false;
}

void tick(std::uintptr_t base) noexcept {
    try {
        auto& o = owner_state();
        std::lock_guard lock(o.mutex);
        const auto now = GetTickCount64();
        const bool held = !o.owner.empty() && now <= o.until;
        // A crossing: the camera turned with it (at its first update after the skater's warp), and a line in the log. (By
        // the number the crossing itself carries, read once: never one crossing twice, nor one taken for another. The count
        // first: each crossing is posted before it is counted, so what is read is never older than what is marked seen; and
        // none is marked seen by a tick that could not read it.)
        const auto counted = crossings.load(std::memory_order_acquire);
        Said said_now;
        const bool said_read = said.read(said_now);
        const bool fresh = said_read && said_now.number != o.crossings_said;
        // (A carried one is said once its warp is under way or carried out, or known not to be: the camera is turned only
        // for a skater that was moved. Its warp is asked for just after it is posted, in the same physics step.)
        bool warp_refused = false, warp_unknown = false;
        if (fresh && said_now.carried) {
            const auto r = plugin_warp_report();
            if (r.done == said_now.warps_done && !r.pending) {
                if (r.refused != said_now.warps_refused || now > said_now.at + warp_known_ms) warp_refused = true;
                else warp_unknown = true;
            }
        }
        const bool new_said = fresh && !warp_unknown;
        said_waiting.store(warp_unknown, std::memory_order_relaxed);
        if (said_read || !counted) crossings_seen.store(counted, std::memory_order_relaxed);
        if (new_said) {
            o.crossings_said = said_now.number;
            said_taken.store(said_now.number, std::memory_order_release);
            if (said_now.joined)
                logging::log(logging::Level::info, logging::Channel::plugins,
                             "Doorways: {} crossing(s) before the next came between two looks: their turns are carried in it.", said_now.joined);
        }
        if (const auto& told = said_now; new_said && !told.carried) {
            if (told.from == 0 || told.from == 1) o.told_until[static_cast<std::size_t>(told.from)] = now + told_ms;
            logging::log(logging::Level::info, logging::Channel::plugins,
                         "Doorways: through doorway {} at {:.1f} m/s ({}, at {:.2f}, {:.2f} of the opening): not carried (carry off), left to its owner.",
                         told.from + 1, told.speed, told.rule == 2 ? "it came up to the surface (not opened)" : "its centre crossed the surface", told.cross_x,
                         told.cross_y);
        } else if (new_said && warp_refused) {
            logging::log(logging::Level::info, logging::Channel::plugins, "Doorways: through doorway {}, but its warp was not carried out: the camera is not turned.",
                         said_now.from + 1);
        } else if (const auto& p = said_now; new_said) {
            // (The camera turns about the upright alone, by what the skater's turn ends at levelled out.)
            // (Not while Spectate drives the game's camera, following another player: the crossing is said, the camera left.)
            const auto why = multiplayer::party_spectating()
                                 ? std::string("Spectate has the camera")
                                 : camera_carry::carry(base, quaternion_of(levelled(p.turn)), o.table.options.camera_hold_ms, camera_carry::owner_of(o.owner));
            // (Put out in front of the way out, that surface is solid a while (exit_solid_ms): it stops a pull back into
            // it. Come out exactly, part of the skater is still in it: it stays open.)
            if (!p.exact) o.closed_until[static_cast<std::size_t>(1 - p.from)] = now + o.table.options.exit_solid_ms;
            const char* turned = p.upright ? "on its feet, turned about the upright" : "turned whole, as the doorways turn";
            // (Its speed each tenth of a second after the crossing before: what the game made of the speed it came out with.)
            std::string lap;
            for (std::size_t i = 0; i < p.lap.size(); ++i)
                if (p.lap[i] > 0) lap += std::format("{}{:.1f}@{}", lap.empty() ? "; its speed after the last crossing, m/s at tenths of a second: " : " ", p.lap[i], i);
            logging::log(logging::Level::info, logging::Channel::plugins,
                         "Doorways: through doorway {} at {:.1f} m/s ({}, at {:.2f}, {:.2f} of the opening): out of doorway {} at {:.2f}, {:.2f}, {:.2f} "
                         "({}, {:.2f} m put out more, {:.2f} m centred, {:.2f} m moved clear beside it) at {:.1f} m/s ({:.2f} m/s of fall after the "
                         "crossing given back){}, {} (levelled out, by {:.2f}){}{}{}.", p.from + 1,
                         p.speed, p.rule == 2 ? "it came up to the surface (not opened)" : "its centre crossed the surface", p.cross_x, p.cross_y, 2 - p.from,
                         p.to[0], p.to[1], p.to[2], p.exact ? "where it was carried" : "in front of the surface", p.out, p.centred, p.unstuck, p.out_speed,
                         p.fallen, p.airborne ? " into the air" : "", turned, p.turned, why.empty() ? "" : "; the camera was not carried: ", why, lap);
        }
        const auto refused_now = refusals.load(std::memory_order_acquire);
        refusals_seen.store(refused_now, std::memory_order_relaxed);
        if (refused_now != o.refusals_said) {
            o.refusals_said = refused_now;
            const char* why = refusal_why.load(std::memory_order_relaxed);
            o.why = why ? why : "";
            logging::log(logging::Level::info, logging::Channel::plugins, "Doorways: a crossing was not made: {}.", o.why);
            // Given up on: its end shut for a second, so its surface is solid again and pushes back out whoever is
            // partway into it, rather than leaving them inside it or falling through it.
            const int shut = given_up.exchange(-1, std::memory_order_relaxed);
            if (shut == 0 || shut == 1) {
                o.closed_until[static_cast<std::size_t>(shut)] = now + given_up_ms;
                logging::log(logging::Level::info, logging::Channel::plugins, "Doorways: doorway {} shut for a second: the crossing into it was given up.", shut + 1);
            }
        }
        if (const int again = carried_again.exchange(-1, std::memory_order_acquire); again == 0 || again == 1)
            logging::log(logging::Level::info, logging::Channel::plugins,
                         "Doorways: the skater was found back behind doorway {} after going through it (the game took it back): carried through it "
                         "again.", again + 1);
        // Taken back by the game and put out in front of the end it went into (taken_back): both ends solid for a while.
        if (const int back = put_back.exchange(-1, std::memory_order_acquire); back == 0 || back == 1) {
            o.closed_until = {now + back_ms, now + back_ms};
            logging::log(logging::Level::info, logging::Channel::plugins,
                         "Doorways: the skater was found back behind doorway {} after going through it (the game took it back): put out in front of it, "
                         "standing still, and both doorways shut for {:.1f} s.", back + 1, back_ms / 1000.0);
        }
        // What is in front of each end (every half second while held, with room_check or unstick): see Room.
        // (Not while the rays cannot be cast: every one would read as clear room.)
        if (held && (o.table.options.room_check || o.table.options.unstick) && now - o.measured_at > measure_every_ms && local_surface_ready()) {
            o.measured_at = now;
            for (std::size_t i = 0; i < 2; ++i) {
                const auto& e = o.table.ends[i];
                Room r;
                r.known = true;
                const auto ray = [&](const Vec& from, const Vec& to) -> float {
                    const auto hit = local_surface_hit(from, to);
                    return hit ? length(sub(*hit, from)) : length(sub(to, from)) + 1.0f;
                };
                if (std::abs(e.normal[1]) > o.table.floor_cos) {
                    // (A floor's or a ceiling's: the height over it, at its middle and toward its ends.)
                    for (const float k : {0.0f, 0.5f, -0.5f}) {
                        const Vec from = add(add(e.point, mul(e.normal, 0.05f)), mul(e.up, k * e.half_height));
                        r.clear = std::min(r.clear, ray(from, add(from, mul(e.normal, hull_height + 0.5f))) + 0.05f);
                    }
                } else {
                    // (A wall's: out along its normal at three heights along it, and down to the ground a capsule out.)
                    const Vec world_up{0, 1, 0};
                    for (const float k : {-0.3f, 0.0f, 0.5f}) {
                        const Vec from = add(add(e.point, mul(e.normal, 0.05f)), mul(e.up, k * e.half_height));
                        r.clear = std::min(r.clear, ray(from, add(from, mul(e.normal, 1.5f))) + 0.05f);
                    }
                    const Vec over = add(add(e.point, mul(e.normal, body_half + 0.1f)), mul(world_up, e.vertical_half()));
                    const Vec under = sub(over, mul(world_up, e.vertical_half() * 2 + 1.5f));
                    if (const auto hit = local_surface_hit(over, under)) r.ground = true, r.ground_y = (*hit)[1];
                }
                // (unstick: along the surface, side_out in front of its middle, every 45 degrees round.)
                if (o.table.options.unstick) {
                    const Vec from = add(e.point, mul(e.normal, side_out));
                    const float reach = std::max(e.half_width, e.half_height) + side_more;
                    for (std::size_t k = 0; k < r.side.size(); ++k) {
                        const float angle = static_cast<float>(k) * (std::numbers::pi_v<float> / 4);
                        const Vec way = add(mul(e.right, std::cos(angle)), mul(e.up, std::sin(angle)));
                        const auto hit = local_surface_hit(from, add(from, mul(way, reach)));
                        r.side[k] = hit ? length(sub(*hit, from)) : reach;
                    }
                    r.side_known = true;
                }
                o.room[i] = r;
                o.table.room[i] = r;
                const int blocked = r.clear < room_needed(e, o.table.floor_cos) ? 1 : 0;
                if (o.table.options.room_check && o.blocked_said[i] != blocked) {
                    o.blocked_said[i] = blocked;
                    if (blocked)
                        logging::log(logging::Level::info, logging::Channel::plugins,
                                     "Doorways: doorway {}'s way out has {:.2f} m of room in front of it (the skater needs {:.2f}): nothing goes into doorway {} until it has.",
                                     i + 1, r.clear, room_needed(e, o.table.floor_cos), 2 - i);
                    else
                        logging::log(logging::Level::info, logging::Channel::plugins, "Doorways: doorway {} has {:.2f} m of room in front of it{}.", i + 1, r.clear,
                                     r.ground ? std::format(", the ground {:.2f} m below its middle", e.point[1] - r.ground_y) : std::string{});
                }
            }
        }
        // Now and then while held: how near the skater came to each surface (the way to tell why it did not go through).
        if (held && now - o.near_said_at > 1500) {
            o.near_said_at = now;
            Near p;
            const bool known = near_said.read(p);
            for (std::size_t i = 0; known && i < 2; ++i) {
                if (p.nearest[i] > 1.5f) continue;
                logging::log(logging::Level::info, logging::Channel::plugins,
                             "Doorways: the skater's centre came within {:.2f} m of doorway {}'s surface, at {:.2f}, {:.2f} of its opening, moving {:.1f} m/s into it{}.",
                             p.nearest[i], i + 1, p.x[i], p.y[i], p.speed[i], o.holes ? " (opened)" : "");
            }
            nearest_said.store(true, std::memory_order_relaxed);
        }
        // The level opened where the skater may go through: in the opening's rectangle and 0.1 m more, from 0.3 m in front
        // of the surface to 1.5 m behind it, while the skater is near it, for the bodies near the skater's centre as last measured (within 2.5 m,
        // more the faster it goes, up to 10 m: theirs and what they hold; a body farther from it, a board left lying well
        // away, meets the surface as ever).
        // The contacts of those bodies with the level there are switched off (world_holes): those whose normal is near
        // the surface's (its face, and the edge where a wall meets the ground), not the ground in front of a wall. With
        // floor_fall the skater's own rays go through there too; with keep_floor, the ground behind a wall's below its
        // opening stays, and the ground found in front of it going on behind its face. An end is opened while the
        // skater's centre is in front of it within 3 m (or within what it goes
        // in a quarter of a second, when that is farther: at 60 m/s, 3 m was 3 ticks), or a little behind it (going
        // through), and where it meets the surface going as it goes (straight in front of it, when it is not going in) is
        // where step takes it through: the opening and
        // opening_more. Elsewhere the surface is whole, as a wall is round its doorway: a skater whose
        // centre passes beside or under the opening is stopped by it, not let into the level with only part of it in the
        // opening (opened 1.5 m round the opening before; 2026-12-15, fast skaters went into what a doorway was on
        // without going through). Not one shut (closed_until).
        // (Two ends, each its hole and keep region and, exact, the way out's: eight, world_holes' most.)
        static_assert(world_holes::most >= 2 * 4, "room for both ends' holes and keep regions, and their ways out's");
        std::array<world_holes::Hole, world_holes::most> holes{};
        std::size_t hole_count = 0;
        // (keep_floor) The ground found in front of an end (Room), for its hole.
        const auto floor_of = [&](world_holes::Hole& h, std::size_t end) {
            const auto& r = o.table.room[end];
            h.floor_known = h.keep_floor && r.known && r.ground && std::isfinite(r.ground_y);
            h.floor_y = h.floor_known ? r.ground_y : 0.0f;
        };
        // (behind) The linked world behind an end opened for the skater, for the same bodies.
        const auto keep_behind = [&](const Square& e, const Vec& around, float near_radius) {
            if (!e.behind_world || hole_count >= holes.size()) return;
            world_holes::Hole k;
            k.point = e.point, k.normal = e.normal, k.right = e.right;
            k.half_width = e.half_width + environment_radius, k.half_height = e.half_height + environment_radius;
            k.box = true;
            k.front = -behind_start, k.back = std::max(e.half_width, e.half_height) + environment_radius;
            k.around = around, k.near_radius = near_radius;
            k.keep_world = e.behind_world, k.keep_body = e.behind_body;
            holes[hole_count++] = k;
        };
        // (The skater as last measured, half a second at most before. Its time is the physics thread's clock read, which
        // may be a little after this one's. A read the physics thread kept posting over is no skater gone: the holes held
        // stay, as world_holes holds them, until the next tick reads one.)
        Moving m{};
        const bool measured = moving.read(m);
        const bool unread = !measured && moving.newest.load(std::memory_order_relaxed) != 0;
        for (std::size_t i = 0; i < 2; ++i) solid_until[i].store(o.closed_until[i], std::memory_order_relaxed);
        if (held && o.table.holes_on && measured && m.at + 500 > now) {
            const Vec middle = m.middle;
            const Vec speed = m.speed;
            const float reach = std::max(hole_least, length(speed) * hole_lead);
            // (Round where the skater was last measured, a tick or so ago: wider the faster it goes, so its leading bodies
            // are still in it.)
            const float near_radius = std::min(near_most, near_least + length(speed) * near_lead);
            for (std::size_t i = 0; i < 2; ++i) {
                const auto& e = o.table.ends[i];
                if (now < o.closed_until[i]) continue;
                // (Nothing goes in where the way out has no room: the surface stays solid.)
                if (way_out_blocked(o.table, static_cast<int>(1 - i))) continue;
                const float d = dot(sub(middle, e.point), e.normal);
                // (Behind it, opened only for a skater that came in through its opening from the front: one riding along
                // the back of a thin wall's doorway is no reason to open the ground under it.)
                const bool came_in = now < o.told_until[i] || now - o.in_front_at[i] < came_in_ms;
                if (d > reach || d < (now < o.told_until[i] ? -unseen_most : -0.8f) || (d <= 0 && !came_in)) continue;
                const float approach = -dot(speed, e.normal);
                const Vec meets = sub(d > 0 && approach > 0.5f ? add(middle, mul(speed, d / approach)) : sub(middle, mul(e.normal, d)), e.point);
                if (std::abs(dot(meets, e.right)) > e.half_width + opening_more || std::abs(dot(meets, e.up)) > e.half_height + opening_more) continue;
                if (d > 0) o.in_front_at[i] = now;
                world_holes::Hole h;
                h.point = e.point, h.normal = e.normal, h.right = e.right;
                h.half_width = e.half_width + hole_more, h.half_height = e.half_height + hole_more;
                h.box = true;
                h.front = hole_front, h.back = unseen_most;
                h.facing = hole_facing(e, o.table.floor_cos);
                h.facing_in_front_only = true;
                h.around = middle, h.near_radius = near_radius;
                // (The skater's own rays only, and none while its rig's query is not known.)
                h.ray_query = skater_rays.load(std::memory_order_relaxed);
                h.rays = o.table.options.floor_fall && h.ray_query;
                h.keep_floor = o.table.options.keep_floor && std::abs(e.normal[1]) <= o.table.floor_cos && !e.behind_world;
                floor_of(h, i);
                h.objects = o.table.options.objects;
                if (hole_count >= holes.size()) break;
                holes[hole_count++] = h;
                keep_behind(e, middle, near_radius);
                // exact: the way out opened too, round where the skater will come out of it, before it goes through (what is
                // still partly behind the way out's surface meets nothing there).
                if (o.table.options.exact && now >= o.closed_until[1 - i] && d > -0.3f) {
                    const auto& f = o.table.ends[1 - i];
                    world_holes::Hole g = h;
                    g.point = f.point, g.normal = f.normal, g.right = f.right;
                    g.half_width = f.half_width + hole_more, g.half_height = f.half_height + hole_more;
                    g.facing = hole_facing(f, o.table.floor_cos);
                    g.around = add(f.point, carried(e, f, sub(middle, e.point)));
                    g.keep_floor = o.table.options.keep_floor && std::abs(f.normal[1]) <= o.table.floor_cos && !f.behind_world;
                    floor_of(g, 1 - i);
                    if (hole_count >= holes.size()) break;
                    holes[hole_count++] = g;
                    keep_behind(f, g.around, near_radius);
                }
            }
        }
        // The loose thing (step_loose) as last measured: the level opened round it too where it comes to an end's opening,
        // the same as for the skater, while there is room for it among the holes (the skater's go first).
        Moving lm{};
        if (held && o.table.holes_on && loose_moving.read(lm) && lm.at + 500 > now) {
            const float reach = std::max(1.5f, length(lm.speed) * hole_lead);
            const float near_radius = std::min(near_most, 1.5f + length(lm.speed) * near_lead);
            for (std::size_t i = 0; i < 2 && hole_count < holes.size(); ++i) {
                const auto& e = o.table.ends[i];
                if (now < o.closed_until[i] || way_out_blocked(o.table, static_cast<int>(1 - i))) continue;
                const float d = dot(sub(lm.middle, e.point), e.normal);
                if (d > reach || d < -unseen_most || (d <= 0 && now - o.loose_front_at[i] >= came_in_ms)) continue;
                const float approach = -dot(lm.speed, e.normal);
                const Vec meets = sub(d > 0 && approach > 0.5f ? add(lm.middle, mul(lm.speed, d / approach)) : sub(lm.middle, mul(e.normal, d)), e.point);
                if (std::abs(dot(meets, e.right)) > e.half_width + opening_more || std::abs(dot(meets, e.up)) > e.half_height + opening_more) continue;
                if (d > 0) o.loose_front_at[i] = now;
                world_holes::Hole h;
                h.point = e.point, h.normal = e.normal, h.right = e.right;
                h.half_width = e.half_width + hole_more, h.half_height = e.half_height + hole_more;
                h.box = true;
                h.front = hole_front, h.back = unseen_most;
                h.facing = hole_facing(e, o.table.floor_cos);
                h.facing_in_front_only = true;
                h.around = lm.middle, h.near_radius = near_radius;
                h.keep_floor = o.table.options.keep_floor && std::abs(e.normal[1]) <= o.table.floor_cos && !e.behind_world;
                floor_of(h, i);
                h.objects = o.table.options.objects;
                holes[hole_count++] = h;
            }
        }
        // (The first 10, then every 50th.)
        if (const auto n = loose_crossings.load(std::memory_order_relaxed); n != o.loose_said) {
            o.loose_said = n;
            if (n <= 10 || n % 50 == 0)
                logging::log(logging::Level::info, logging::Channel::plugins, "Doorways: the skater's board went through on its own ({} so far).", n);
        }
        if (hole_count) {
            const auto why = world_holes::set_holes("doorways", std::span<const world_holes::Hole>(holes.data(), hole_count));
            o.holes = why.empty();
            if (!why.empty() && o.why != why) {
                o.why = why;
                // (Gone through as not opened from the plugin's next call on: see set.)
                holes_failed.store(true, std::memory_order_relaxed);
                logging::log(logging::Level::info, logging::Channel::plugins, "Doorways: the level was not opened in the doorways: {}.", why);
            }
        } else if (o.holes && !(held && unread)) {
            world_holes::end_holes("doorways");
            o.holes = false;
        }
    } catch (...) {}
}
}
