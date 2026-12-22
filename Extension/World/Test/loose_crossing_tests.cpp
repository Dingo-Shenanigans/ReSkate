// A loose thing (the skater's board) through a pair of doorways, as doorways::step_loose sees it: the real code, with what
// it would ask of the game answered here. Timed by the real clock, every step taken at once: an end shut after something
// came out of it stays shut for all of a run.
#include "Extension/World/doorways.h"
#include "Extension/World/loose_rules.h"
#include "Extension/Multiplayer/Hud/native_party.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Skater/client_source_spawn.h"
#include "Extension/Skater/camera_carry.h"
#include "Extension/World/world_holes.h"
#include <Windows.h>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace dingosdk {
PluginWarpReport plugin_warp_report() noexcept { return {}; }
bool local_surface_ready() { return false; }
std::optional<std::array<float, 3>> local_surface_hit(const std::array<float, 3>&, const std::array<float, 3>&) { return std::nullopt; }
namespace world_holes {
bool available() noexcept { return true; }
std::string set_holes(std::string_view, std::span<const Hole>) { return {}; }
void end_holes(std::string_view) {}
}
namespace camera_carry {
std::string carry(std::uintptr_t, const std::array<float, 4>&, std::uint32_t, std::uint64_t) noexcept { return {}; }
}
namespace multiplayer {
bool party_spectating() noexcept { return false; }
}
}

namespace {
using namespace dingosdk::doorways;
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
constexpr float dt = 1.0f / 60.0f;

float length(const Vec& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

// A board: its centre and velocity, moved a step at a time under gravity (`step_length` a step: the game's 60 Hz or 30 Hz
// setting), and carried as the caller of step_loose carries it (every point to + turn * (p - from), the velocity turned and
// `added` given, put out in front of the way out by 5 cm, and where it was put said: loose_placed). After each crossing the
// caller's settle looks at it for 150 ms and puts it out again where loose::put_back says the game put it back: the game
// here never does, so each it says is one too many (`pulled`).
struct Board {
    Vec centre{}, velocity{};
    std::uint64_t step{1};
    bool by_skater{}, moved{};
    int crossings{}, pulled{};
    int settle_left{};
    Vec before{}, after{}, seen{};
    LooseCrossing last{};
    float step_length = dt;
    bool step_once(bool gravity = true) {
        if (gravity) velocity[1] -= 9.81f * step_length;
        for (int k = 0; k < 3; ++k) centre[k] += velocity[k] * step_length;
        if (settle_left > 0) {
            --settle_left;
            if (loose::put_back(seen, centre, before, after, length(velocity) + 9.81f * 0.15f, step_length)) ++pulled;
            seen = centre;
        }
        LooseCrossing c;
        const bool through = step_loose(Loose{centre, velocity, step_length, ++step, moved, by_skater}, c);
        moved = false;
        if (!through) return false;
        Vec p{}, v{};
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) {
                p[r] += c.turn[r * 3 + k] * (centre[k] - c.from[k]);
                v[r] += c.turn[r * 3 + k] * velocity[k];
            }
        before = centre;
        for (int k = 0; k < 3; ++k) centre[k] = c.to[k] + p[k], velocity[k] = v[k] + c.added[k];
        float in_front = 0;
        for (int k = 0; k < 3; ++k) in_front += (centre[k] - c.out_point[k]) * c.out_normal[k];
        if (in_front < 0.05f)
            for (int k = 0; k < 3; ++k) centre[k] += c.out_normal[k] * (0.05f - in_front);
        loose_placed(centre);
        after = seen = centre;
        settle_left = static_cast<int>(std::ceil(0.15f / step_length));
        last = c;
        ++crossings;
        return true;
    }
};
float in_front_of(const End& e, const Vec& p) { return (p[0] - e.point[0]) * e.normal[0] + (p[1] - e.point[1]) * e.normal[1] + (p[2] - e.point[2]) * e.normal[2]; }

// A floor's opening and, 5 m over it, a ceiling's: what falls into the floor's comes out of the ceiling's, falling on.
const End floor_end{{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, 1.0f, 1.0f};
const End ceiling_end{{0, 5, 0}, {0, -1, 0}, {1, 0, 0}, 1.0f, 1.0f};
// Two walls' openings far apart, facing the same way.
const End wall_a{{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1.0f, 1.0f};
const End wall_b{{40, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1.0f, 1.0f};

void hold(const End& a, const End& b, std::uint32_t reenter_ms) {
    Options o;
    o.reenter_ms = reenter_ms;
    o.room_check = false;
    const auto why = set("test", a, b, o);
    check(why.empty(), "the pair is held: " + why);
}

// Round and round between a floor's opening and a ceiling's over it, the way in left open: only the way out is shut. (Both
// shut, it fell through the floor's while that was, and was lost below it.)
void a_board_goes_round_between_close_openings() {
    for (const std::uint32_t reenter : {150u, 600u, 5000u}) {
        hold(floor_end, ceiling_end, reenter);
        Board b{{0.2f, 2.0f, 0.1f}, {}};
        for (int i = 0; i < 600 && b.crossings < 6; ++i) {
            (void)b.step_once();
            check(b.centre[1] > -1.6f, "fallen through the floor's opening after " + std::to_string(b.crossings) + " crossings, reenter_ms " + std::to_string(reenter));
        }
        check(b.crossings >= 6, "round six times with reenter_ms " + std::to_string(reenter));
        end("test");
    }
}
// Come out of the ceiling's, then back up into it while it is shut: through once it is open again, not left above it.
void back_into_the_way_out_it_came_out_of() {
    hold(floor_end, ceiling_end, 150);
    Board b{{0.2f, 1.0f, 0.1f}, {0, -6, 0}};
    for (int i = 0; i < 30 && !b.crossings; ++i) (void)b.step_once(false);
    check(b.crossings == 1 && b.centre[1] < 5.0f, "through the floor's, out of the ceiling's");
    for (int i = 0; i < 3; ++i) (void)b.step_once(false);
    b.velocity = {0, 4, 0}; // (thrown back up)
    for (int i = 0; i < 30 && in_front_of(ceiling_end, b.centre) > -0.2f; ++i) check(!b.step_once(false), "not through the way out while it is shut");
    check(in_front_of(ceiling_end, b.centre) <= -0.2f && in_front_of(ceiling_end, b.centre) > -1.5f, "back in the ceiling's, behind its surface");
    b.velocity = {};
    Sleep(200);
    hold(floor_end, ceiling_end, 150);
    check(b.step_once(false) && b.crossings == 2, "through it once it is open again");
    end("test");
}
// By the skater (lying at the opening, say): it goes in, but is not taken through until it is away from them.
void by_the_skater_it_waits() {
    hold(wall_a, wall_b, 150);
    Board b{{0.2f, 1.0f, 1.0f}, {0, 0, -3}};
    b.by_skater = true;
    for (int i = 0; i < 30; ++i) check(!b.step_once(false), "not through by the skater");
    check(in_front_of(wall_a, b.centre) < 0 && in_front_of(wall_a, b.centre) > -1.5f, "behind the wall's surface, over its opening");
    b.by_skater = false;
    b.velocity = {};
    check(b.step_once(false), "through once away from the skater");
    check(std::abs(b.centre[0] - 40.0f) < 1.0f && in_front_of(wall_b, b.centre) >= 0.05f - 1e-4f, "out of the other, in front of it");
    end("test");
}
// By the skater, then taken along by the skater's own warp: not taken through again.
void taken_along_by_the_skater() {
    hold(wall_a, wall_b, 150);
    Board b{{0.2f, 1.0f, 1.0f}, {0, 0, -3}};
    b.by_skater = true;
    for (int i = 0; i < 30; ++i) (void)b.step_once(false);
    b.moved = true; // (the skater's warp moved it; where it is now stays as it was for this test)
    b.by_skater = false;
    b.velocity = {};
    check(!b.step_once(false) && !b.step_once(false), "a board the skater's warp took along is not taken through again");
    end("test");
}
// By the skater, in and back out in front: nothing to take through.
void in_and_out_by_the_skater() {
    hold(wall_a, wall_b, 150);
    Board b{{0.2f, 1.0f, 0.5f}, {0, 0, -3}};
    b.by_skater = true;
    for (int i = 0; i < 20; ++i) (void)b.step_once(false);
    b.velocity = {0, 0, 3};
    for (int i = 0; i < 25; ++i) (void)b.step_once(false);
    check(in_front_of(wall_a, b.centre) > 0, "back in front");
    b.by_skater = false;
    b.velocity = {0, 0, -0.5f};
    for (int i = 0; i < 3; ++i) check(!b.step_once(false), "nothing taken through for what went back out");
    end("test");
}
// Away from the skater, as ever: through as it passes the surface over the opening.
void away_from_the_skater_as_ever() {
    hold(wall_a, wall_b, 150);
    Board b{{0.2f, 1.0f, 1.0f}, {0, 0, -3}};
    bool through = false;
    for (int i = 0; i < 30 && !through; ++i) through = b.step_once(false);
    check(through && b.centre[0] > 39.0f, "through the wall's opening");
    end("test");
}
// Falling round between a floor's opening and a ceiling's over it for 10 s, faster every pass, at either of the game's step
// rates: never taken for put back by the settle, never deeper behind either surface than the level is opened. (At 30 Hz,
// not measured from where it came out, it crossed the 3 m between them in two steps unseen and was lost.)
void a_board_falls_round_for_ten_seconds() {
    for (const float rate : {60.0f, 30.0f})
    for (const float gap : {3.0f, 5.0f}) {
        const End floor{{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, 1.0f, 1.0f};
        const End ceiling{{0, gap, 0}, {0, -1, 0}, {1, 0, 0}, 1.0f, 1.0f};
        hold(floor, ceiling, 150);
        Board b{{0.2f, gap * 0.5f, 0.1f}, {}};
        b.step_length = 1.0f / rate;
        const auto at = " with the openings " + std::to_string(gap) + " m apart at " + std::to_string(static_cast<int>(rate)) + " Hz";
        for (int i = 0; i < static_cast<int>(10.0f * rate); ++i) {
            (void)b.step_once();
            check(b.centre[1] > -1.5f && b.centre[1] < gap + 1.5f, "lost after " + std::to_string(b.crossings) + " crossings" + at);
        }
        check(b.crossings >= 10, "round and round" + at);
        check(b.pulled == 0, std::to_string(b.pulled) + " times taken for put back" + at);
        end("test");
    }
}
// Two walls' openings facing each other 2 m apart, a board rolling round between them for 3 s, at either step rate.
void a_board_rolls_round_between_close_walls() {
    const End near_wall{{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1.0f, 1.0f};
    const End far_wall{{0, 1, 2}, {0, 0, -1}, {1, 0, 0}, 1.0f, 1.0f};
    for (const float rate : {60.0f, 30.0f})
    for (const float speed : {6.0f, 8.0f, 11.0f}) {
        hold(near_wall, far_wall, 150);
        Board b{{0.2f, 1.0f, 1.0f}, {0, 0, -speed}};
        b.step_length = 1.0f / rate;
        const auto at = " at " + std::to_string(speed) + " m/s, " + std::to_string(static_cast<int>(rate)) + " Hz";
        for (int i = 0; i < static_cast<int>(3.0f * rate); ++i) {
            (void)b.step_once(false);
            check(b.centre[2] > -1.5f && b.centre[2] < 3.5f, "lost after " + std::to_string(b.crossings) + " crossings" + at);
        }
        check(b.crossings >= static_cast<int>(speed), "round and round" + at);
        check(b.pulled == 0, std::to_string(b.pulled) + " times taken for put back" + at);
        end("test");
    }
}
// What the game does do: a body put back where it went in the step after it came out is put out again; one moving on, or
// one flying back round toward the way in, is not.
void a_body_the_game_put_back() {
    const loose::Point before{0.0f, 1.0f, -0.05f}, after{40.0f, 1.0f, 0.05f};
    check(loose::put_back(after, {0.0f, 1.0f, -0.1f}, before, after, 3.0f, dt), "back at the way in: put out again");
    check(!loose::put_back(after, {40.0f, 1.0f, 0.1f}, before, after, 3.0f, dt), "moving on: left");
    check(!loose::put_back({20.5f, 1.0f, 0.05f}, {20.0f, 1.0f, 0.05f}, before, after, 30.0f, dt), "fast, nearer its old place: left");
    check(!loose::put_back(after, {39.9f, 1.0f, 0.05f}, {39.8f, 1.0f, 0.05f}, after, 3.0f, dt), "old and new places too close to tell");
}
// A slow board rolling into a wall's opening on the ground by a skater lying in front of it, with no ground behind the
// surface (the level opened there): it waits by them, falls, and goes through once clear of them, out of the other at
// the opening, not below it.
void a_slow_board_by_a_lying_skater() {
    const End door{{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1.0f, 1.0f}; // (its lower edge on the ground, y 0)
    const End other{{40, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1.0f, 1.0f};
    for (const float hips_out : {0.3f, 0.6f})
        for (const float speed : {1.0f, 2.0f}) {
            hold(door, other, 150);
            const loose::Point hips{0.2f, 0.3f, hips_out};
            Board b{{0.2f, 0.05f, hips_out}, {0, 0, -speed}};
            const auto at = " (hips " + std::to_string(hips_out) + " m out, " + std::to_string(speed) + " m/s)";
            bool waited = false;
            for (int i = 0; i < 180 && !b.crossings; ++i) {
                b.by_skater = loose::by_skater(b.centre, hips);
                waited = waited || (b.by_skater && in_front_of(door, b.centre) < 0);
                (void)b.step_once(in_front_of(door, b.centre) < 0);
            }
            check(waited, "gone in by the skater" + at);
            check(b.crossings == 1, "through once clear of them" + at);
            check(b.centre[0] > 39.0f && b.centre[1] >= 0.05f && b.centre[1] <= 2.0f, "out of the other at the opening" + at);
            end("test");
        }
}
}

int main() {
    try {
        a_board_goes_round_between_close_openings();
        back_into_the_way_out_it_came_out_of();
        by_the_skater_it_waits();
        taken_along_by_the_skater();
        in_and_out_by_the_skater();
        away_from_the_skater_as_ever();
        a_board_falls_round_for_ten_seconds();
        a_board_rolls_round_between_close_walls();
        a_body_the_game_put_back();
        a_slow_board_by_a_lying_skater();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << "loose crossing tests passed\n";
    return 0;
}
