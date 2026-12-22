#include "Extension/World/load_wait_policy.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>
using namespace dingosdk::load_wait_limit;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        for (const bool only_textures : {false, true}) {
            check(quality_taken(high, 0.0f, false, only_textures, false) == high, "a wait begins with what it asks for");
            check(quality_taken(high, 9.9f, false, only_textures, false) == high, "and keeps it until low is enough");
            check(quality_taken(high, 10.0f, false, only_textures, false) == low, "then low will do");
            check(quality_taken(2, 10.0f, false, only_textures, false) == low, "for medium too");
            check(quality_taken(low, 10.0f, false, only_textures, false) == low, "low stays low");
            check(quality_taken(none, 10.0f, false, only_textures, false) == none, "a wait is never asked for more than it asked");
            check(quality_taken(high, 3.0f, true, only_textures, false) == none, "a wait ends at once when loading stands still");
            check(quality_taken(none, 3.0f, true, only_textures, false) == none, "one that asked for nothing too");
        }
        check(quality_taken(high, 19.9f, false, true, false) == low, "still low just before the second limit");
        check(quality_taken(high, 20.0f, false, true, false) == none, "then textures are not waited for");
        check(quality_taken(high, 20.0f, true, true, false) == none, "standing still or not");
        check(quality_taken(low, 60.0f, false, false, false) == low, "with the ground or meshes missing it goes on for low");
        check(quality_taken(high, 4.9f, false, false, true) == high, "ground at the spot is not enough at once");
        check(quality_taken(high, 5.0f, false, false, true) == none, "after 5 s it is, with a section missing or not");
        check(quality_taken(low, 5.0f, false, false, true) == none, "for a wait that asks for low too");
        check(quality_taken(low, 29.0f, false, false, false) == low, "with no ground there it goes on for low");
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
            Destination going;
            check(!going.step(true, false, 1000), "a wait nobody said the spot of");
            going.say(spot, 1000);
            check(!going.step(false, true, 1016), "nothing waits yet");
            check(going.step(true, false, 1032) == spot, "the wait that follows is for the spot");
            check(going.step(true, false, 60000) == spot, "for as long as it lasts");
            check(going.step(false, false, 60016) == spot, "and until the second wait of the same teleport");
            check(!going.step(false, true, 62100), "then it is over");
            check(!going.step(true, false, 62200), "and the next wait is another's");
            going.say(spot, 70000);
            check(!going.step(true, false, 72001), "a teleport that never came says nothing of a later wait");
            going.say(spot, 80000);
            going.say(other, 80010);
            check(going.step(true, false, 80020) == other, "the last one said counts");
            going.say(spot, 81000);
            check(going.step(true, false, 81010) == spot, "one said during a wait too");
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
        std::puts("load wait tests passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
