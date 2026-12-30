#include "Extension/World/load_wait_policy.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>
using namespace dingosdk::load_wait_limit;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        for (const bool only_textures : {false, true}) {
            check(quality_taken(high, 0.0f, false, only_textures, false, false) == high, "a wait begins with what it asks for");
            check(quality_taken(high, 9.9f, false, only_textures, false, false) == high, "and keeps it until low is enough");
            check(quality_taken(high, 10.0f, false, only_textures, false, false) == low, "then low will do");
            check(quality_taken(2, 10.0f, false, only_textures, false, false) == low, "for medium too");
            check(quality_taken(low, 10.0f, false, only_textures, false, false) == low, "low stays low");
            check(quality_taken(none, 10.0f, false, only_textures, false, false) == none, "a wait is never asked for more than it asked");
            check(quality_taken(high, 3.0f, true, only_textures, false, false) == none, "a wait ends at once when loading stands still");
            check(quality_taken(none, 3.0f, true, only_textures, false, false) == none, "one that asked for nothing too");
        }
        check(quality_taken(high, 19.9f, false, true, false, false) == low, "still low just before the second limit");
        check(quality_taken(high, 20.0f, false, true, false, false) == none, "then textures are not waited for");
        check(quality_taken(high, 20.0f, true, true, false, false) == none, "standing still or not");
        check(quality_taken(low, 60.0f, false, false, false, false) == low, "with the ground or meshes missing it goes on for low");
        check(long_quality_taken(high, 29.9f, true) == high, "a longer wait keeps textures too at first");
        check(long_quality_taken(high, 30.0f, true) == none, "then they do not hold it");
        check(long_quality_taken(high, 170.0f, false) == high, "the map or its meshes hold it to the end");
        check(quality_taken(high, 4.9f, false, false, true, true) == high, "ground at the spot is not enough at once");
        check(quality_taken(high, 5.0f, false, false, true, true) == none, "after 5 s it is, with loading at a stand still");
        check(quality_taken(low, 5.0f, false, false, true, true) == none, "for a wait that asks for low too");
        check(quality_taken(high, 9.9f, false, false, true, false) == high, "ground, but loading still moving: the wait goes on");
        check(quality_taken(low, 9.9f, false, false, true, false) == low, "for low too");
        check(quality_taken(high, 10.0f, false, false, true, false) == none, "for 10 s at most");
        check(quality_taken(low, 59.0f, false, false, false, true) == low, "a stand still without ground is not enough");
        check(quality_taken(low, 29.0f, false, false, false, false) == low, "with no ground there it goes on for low");
        check(meshes_there(low, 0.2f) && meshes_there(high, 1.0f), "meshes at low or better are there");
        check(meshes_there(none, 1.0f) && meshes_there(none, 0.996f), "and so are all of them loaded, called none or not");
        check(!meshes_there(none, 0.99f) && !meshes_there(none, 0.0f), "but not with some still to come");
        check(!meshes_there(none, std::nanf("")), "nor when the share is no number");
        check(textures_there(low, 0.2f) && textures_there(none, 0.9f), "textures at low, or most of them loaded, are there");
        check(!textures_there(none, 0.75f) && !textures_there(none, std::nanf("")), "but not with a quarter to come, or no number");
        check(shortened(60.0f) && shortened(0.0f), "a marker's wait is shortened, and one with no limit");
        check(!shortened(180.0f) && !shortened(std::nanf("")), "a map's long one is not");
        {
            constexpr std::uint32_t below_zero = 0u - 19u;
            const auto near_to = [](float value, float wanted) { return std::abs(value - wanted) < 0.01f; };
            check(near_to(texture_share(1, 7, 17), 0.29f), "7 loaded, 17 waiting");
            check(texture_share(1, 0, 17) == 0.0f && texture_share(1, 5, 0) == 1.0f, "none of them, all of them");
            check(texture_share(0, 0, 17) == 1.0f && texture_share(1, 0, 0) == 1.0f, "nothing to load is all of it");
            check(near_to(texture_share(1, below_zero, 17), 1.0f), "a count below zero does not wrap the sum");
        }
        constexpr float frame = 0.125f;
        {
            WaitClock clock;
            check(!wants_cover(clock.step(false, frame)), "no loading screen while nothing holds the picture");
            float total{};
            for (int i = 0; i < 15; ++i) total = clock.step(true, frame);
            check(!wants_cover(total), "nor over a teleport that is done in a moment");
            check(wants_cover(clock.step(true, frame)), "a black screen of 2 s gets one");
        }
        {
            WaitClock clock;
            check(clock.step(false, frame) == 0.0f, "nothing waits");
            float total{};
            for (int i = 0; i < 64; ++i) total = clock.step(true, frame);
            check(total == 8.0f, "a wait of 8 s");
            check(clock.step(false, frame) == 8.0f, "the skater is moved");
            for (int i = 0; i < 16; ++i) total = clock.step(true, frame);
            check(total == 10.0f, "the second wait of a teleport goes on from the first");
            for (int i = 0; i < 15; ++i) total = clock.step(false, frame);
            check(total == 10.0f, "kept for a moment");
            check(clock.step(false, frame) == 0.0f, "then forgotten");
            check(clock.step(true, frame) == frame, "the next black screen begins at nothing");
        }
        {
            WaitClock clock;
            check(clock.step(true, 30.0f) == longest_frame, "a stall counts as one long frame");
            check(clock.step(true, -1.0f) == longest_frame, "time never goes back");
            check(clock.step(false, 30.0f) == longest_frame, "nor does a stall part two waits");
            check(clock.step(false, 30.0f) == 0.0f, "a longer pause does");
        }
        {
            const Destination::Point spot{1.0f, 2.0f, 3.0f}, other{4.0f, 5.0f, 6.0f};
            constexpr std::uint32_t moves = 1, shows = 2; // the wait before the skater is moved, and before the picture
            Destination going;
            check(!going.step(moves, true, false, 1000), "a wait nobody said the spot of");
            going.say(spot, 1000);
            check(!going.step(0, false, true, 1016), "nothing waits yet");
            check(going.step(moves, true, false, 1032) == spot, "the wait that follows is for the spot");
            check(going.step(0, true, false, 60000) == spot, "for as long as it lasts");
            check(going.step(0, false, false, 60016) == spot, "and until the second wait of the same teleport");
            check(going.step(shows, true, false, 60032) == spot, "which is for it too");
            check(!going.step(0, false, true, 62100), "then it is over");
            check(!going.step(moves, true, false, 62200), "and the next wait is another's");
            going.say(spot, 70000);
            check(!going.step(moves, true, false, 72001), "a teleport that never came says nothing of a later wait");
            going.say(spot, 80000);
            going.say(other, 80010);
            check(going.step(moves, true, false, 80020) == other, "the last one said counts");
            going.say(spot, 81000);
            check(going.step(0, true, false, 81010) == spot, "one said during a wait too");
        }
        {
            const Destination::Point spot{1.0f, 2.0f, 3.0f};
            constexpr std::uint32_t moves = 1, shows = 2;
            Destination going;
            going.say(spot, 1000);
            check(going.step(moves, true, false, 1010) == spot && going.step(shows, true, false, 6000) == spot, "a whole teleport");
            check(going.step(0, false, false, 6100) == spot, "its count is kept for a moment");
            check(!going.step(moves, true, false, 6200), "another that begins in it does not take the spot over");
            check(!going.step(shows, true, false, 6300), "nor does its second wait");
            going.say(spot, 6400);
            check(going.step(0, true, false, 6410) == spot, "until a spot is said again");
        }
        {
            const Destination::Point spot{1.0f, 2.0f, 3.0f}, other{4.0f, 5.0f, 6.0f};
            GroundWatch watch;
            check(!watch.due(std::nullopt, 10000) && watch.ground() == Ground::unknown, "no spot, nothing to look for");
            check(watch.due(spot, 10010) && watch.ground() == Ground::unknown, "a spot is looked at at once");
            watch.found(false);
            check(!watch.due(spot, 10259) && watch.ground() == Ground::missing, "then not for a quarter of a second");
            check(watch.due(spot, 10260), "and again");
            watch.found(true);
            check(!watch.due(spot, 10300) && watch.ground() == Ground::there, "ground came in");
            check(watch.due(other, 10310) && watch.ground() == Ground::unknown, "another spot begins anew");
            watch.found(true);
            check(!watch.due(std::nullopt, 10320) && watch.ground() == Ground::unknown, "and no spot is not known");
        }
        {
            StallClock clock;
            const auto hold = [&](float meshes, float textures, int frames) {
                bool still{};
                for (int i = 0; i < frames; ++i) still = clock.step(meshes, textures, frame);
                return still;
            };
            check(!hold(1.0f, 0.4f, 24), "not quite 3 s after the first look");
            check(hold(1.0f, 0.4f, 1), "still for 3 s");
            check(hold(1.0f, 0.41f, 1), "a flicker is not a move");
            check(!hold(1.0f, 0.45f, 24), "textures come in: the count begins again");
            check(!hold(0.9f, 0.45f, 24), "more meshes are asked for: again");
            check(hold(0.9f, 0.45f, 1), "and still again");
            clock.reset();
            check(!hold(0.9f, 0.45f, 24), "a reset begins again");
            clock.reset();
            float textures = 0.3f;
            bool still{};
            for (int i = 0; i < 80; ++i) still = still || clock.step(1.0f, textures += 0.00125f, frame);
            check(!still, "slow loading, one part in a hundred a second, is not still");
            clock.reset();
            check(!hold(std::nanf(""), 0.4f, 80), "a share that is no number is never still");
            clock.reset();
            check(!clock.step(1.0f, 0.4f, 60.0f) && !clock.step(1.0f, 0.4f, 60.0f), "a stall of the game is not one of the loading");
        }
        {
            // A join whose meshes stop halfway, with everything but them and the textures there (a player's log, 2026-12-29).
            StallClock clock;
            float black{};
            const auto wait = [&](float meshes, float seconds) {
                for (float gone = 0.0f; gone < seconds; gone += frame) {
                    clock.step(meshes, 1.0f, frame);
                    black += frame;
                    if (stuck(clock.still(), stuck_for, meshes, true, Ground::unknown)) return true;
                }
                return false;
            };
            check(!wait(0.1f, 2.0f) && !wait(0.3f, 2.0f), "while the meshes come in the wait goes on");
            check(!wait(0.5f, 9.0f), "a pause is not the end of the loading");
            check(wait(0.5f, 60.0f) && black < 15.0f, "meshes that stay at half do not hold the screen for the game's whole minute");
            check(!stuck(clock.still(), long_stuck_for, 0.5f, true, Ground::unknown), "a map with a longer limit is given longer");
            check(!stuck(60.0f, stuck_for, 0.5f, false, Ground::unknown), "without the map's sections, or with another part behind, the wait goes on");
            check(!stuck(60.0f, stuck_for, 0.5f, true, Ground::missing) && stuck(60.0f, stuck_for, 0.5f, true, Ground::there),
                  "so it does for a spot with no ground yet");
            clock.reset();
            check(!wait(0.0f, 60.0f), "a disk that has not come to the first of the meshes: nothing to see yet, the wait goes on");
            check(!stuck(60.0f, stuck_for, 0.09f, true, Ground::there) && !stuck(60.0f, long_stuck_for, 0.09f, true, Ground::unknown),
                  "nor with hardly any of them in");
            check(stuck(60.0f, stuck_for, 0.1f, true, Ground::unknown) && !stuck(60.0f, stuck_for, std::nanf(""), true, Ground::unknown),
                  "a tenth of them is enough, a share that is no number is not");
            clock.reset();
            float meshes{};
            bool ended{};
            for (int i = 0; i < 1600; ++i) {
                clock.step(meshes += 0.0005f, 1.0f, frame);
                ended = ended || stuck(clock.still(), stuck_for, meshes, true, Ground::unknown);
            }
            check(!ended, "a slow PC that needs minutes for the meshes keeps its time");
            clock.reset();
            clock.step(0.1f, 1.0f, frame);
            for (int i = 1; i <= 10; ++i) clock.step(0.1f + 0.0019f * static_cast<float>(i), 1.0f, 1.0f);
            check(stuck(clock.still(), stuck_for, 0.119f, true, Ground::unknown), "less than two percentage points can count as a stall");
            clock.step(0.121f, 1.0f, frame);
            check(clock.still() == 0.0f, "more than two percentage points starts the clock again");
        }
        {
            SkaterHold hold;
            const auto run = [&](float seconds, bool held, bool menu) {
                bool wait{};
                for (float at = 0.0f; at < seconds; at += frame) wait = hold.step(true, held, menu, frame);
                return wait;
            };
            check(hold.step(false, false, false, frame), "with no map in, nobody's skater is made");
            check(run(0.5f, false, false) && run(3.5f, false, true), "nor before the game's wait for the picture has begun");
            check(run(60.0f, true, true), "nor while it holds the picture");
            check(run(0.25f, false, true) && run(10.0f, true, true), "the next wait of one black screen goes on from it");
            check(!run(1.0f, false, false), "they are once the picture is back");
            check(!run(300.0f, false, true), "and a menu opened later holds nobody");
            check(hold.step(true, true, false, frame) && !run(1.0f, false, false), "a teleport's black screen does, while it lasts");
            hold.step(false, false, false, frame);
            check(run(3.0f, false, true) && !run(0.25f, false, false), "a loading screen that goes without a wait is the end of it");
            hold.step(false, false, false, frame);
            check(run(5.5f, false, true) && !run(1.0f, false, true), "and so are 6 s with a menu up and no wait");
            hold.step(false, false, false, frame);
            check(run(5.5f, false, false) && !run(1.0f, false, false), "or with nothing up at all");
            hold.step(false, false, false, frame);
            check(hold.step(true, false, true, 30.0f) && hold.step(true, true, true, frame), "one long frame of a slow load does not end it");
            check(hold.step(true, true, true, -1.0f) && hold.step(true, false, true, std::nanf("")), "nor does a time that is none");
        }
        std::puts("load wait tests passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
