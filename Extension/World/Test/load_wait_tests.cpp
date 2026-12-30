#include "Extension/World/load_wait_policy.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>
using namespace dingosdk::load_wait_limit;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        {
            check(fallback(4.999f, Ground::there, true, false) == Fallback::none_needed, "a grounded teleport waits five seconds");
            check(fallback(5.0f, Ground::there, true, false) == Fallback::grounded_teleport, "grounded stalled teleport");
            check(fallback(29.999f, Ground::there, false, false) == Fallback::none_needed, "a moving load keeps its time");
            for (const bool still : {false, true}) {
                check(fallback(30.f, Ground::there, still, false) == Fallback::screen_limit, "a teleport with ground at 30 s");
                check(fallback(30.f, Ground::unknown, still, true) == Fallback::screen_limit, "a map ready apart from streaming");
                check(fallback(51.f, Ground::missing, still, true) == Fallback::none_needed, "missing ground overrides map status");
                check(fallback(51.f, Ground::unknown, still, false) == Fallback::none_needed, "an incomplete map stays covered");
            }
            check(!map_loaded(none, 1.f) && !map_loaded(low, 1.f), "the map needs all its sections");
            check(!map_loaded(high, 0.099f) && map_loaded(high, 0.1f), "at least a tenth of the models");
            check(!map_loaded(high, std::nanf("")) && !map_loaded(high, 1.1f), "invalid model progress cannot release a map");
        }
        {
            for (const auto ground : {Ground::unknown, Ground::missing, Ground::there}) {
                check(fallback(3.f, ground, true, false, true) == Fallback::loaded_at_low, "a map at low that stands still ends the wait");
                check(fallback(29.f, ground, false, false, true) == Fallback::none_needed, "one that is still loading keeps its time");
            }
            check(fallback(29.f, Ground::unknown, true, false, false) == Fallback::none_needed, "standing still short of low is not enough");
            check(fallback(51.f, Ground::missing, true, true, false) == Fallback::none_needed, "nor is it with no ground");
            check(meshes_there(low, 0.2f) && meshes_there(high, 1.0f), "meshes at low or better are there");
            check(meshes_there(none, 1.0f) && meshes_there(none, 0.996f), "and so are all of them loaded, called none or not");
            check(!meshes_there(none, 0.99f) && !meshes_there(none, std::nanf("")), "but not with some to come, or no number");
            check(textures_there(low, 0.2f) && textures_there(none, 0.9f), "textures at low, or most of them loaded, are there");
            check(!textures_there(none, 0.75f) && !textures_there(none, std::nanf("")), "but not with a quarter to come, or no number");
            check(shortened(60.0f) && shortened(0.0f), "a marker's wait may end at low, and one with no limit");
            check(!shortened(180.0f) && !shortened(std::nanf("")), "a map's long one may not");
        }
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
            constexpr std::uint32_t move = 1, picture = 2;
            check(!clock.step(0, 0, 500) && !clock.tracking(), "menus without a wait have no timer");
            check(clock.step(move, move, 1000), "the teleport starts the timer");
            check(clock.since_sample(1250) == 0.25f, "the streaming clock also advances during a paused simulation");
            clock.step(move, 0, 2999);
            check(!wants_cover(clock.elapsed(2999)), "a quick teleport needs no cover");
            clock.step(move, 0, 3000);
            check(wants_cover(clock.elapsed(3000)), "a wait of two seconds shows the loading screen");
            clock.step(move, 0, 5999);
            check(!clock.report_due(), "no progress log before five seconds");
            clock.step(move, 0, 6000);
            check(clock.report_due() && !clock.report_due(), "one progress line at five seconds");
            clock.step(move, 0, 11000);
            check(clock.report_due(), "the ten second report");
            clock.step(move, 0, 21000);
            check(clock.report_due(), "the twenty second report");
            clock.step(0, 0, 21100);
            check(!clock.step(picture, picture, 21400), "one deadline covers the two stages");
            clock.step(picture, 0, 30999);
            check(fallback(clock.elapsed(30999), Ground::unknown, false, true) == Fallback::none_needed, "just before the deadline");
            clock.step(picture, 0, 31000);
            check(clock.report_due() && fallback(clock.elapsed(31000), Ground::unknown, false, true) == Fallback::screen_limit,
                  "the picture inherits the teleport deadline");
            clock.step(0, 0, 31100);
            check(clock.step(move, move, 31300) && clock.elapsed(31300) == 0.0f && !clock.report_due(),
                  "a second teleport shortly after the first gets its own time");
            clock.step(0, 0, 32300);
            check(clock.tracking(), "it is kept for a moment");
            clock.step(0, 0, 33300);
            check(!clock.tracking(), "the wait is forgotten after two seconds away");
            check(clock.step(picture, picture, 60000), "a later picture starts at zero");
            check(!clock.step(picture, 0, 111000) && clock.elapsed(111000) == 51.0f,
                  "a large jump in wall time still counts for the deadline");
            check(clock.report_due() && !clock.report_due(), "a long frame cannot produce a flood of reports");
        }
        {
            WaitClock clock;
            clock.step(1, 1, 1000);
            check(!clock.step(3, 2, 6000) && !clock.step(2, 0, 7000), "overlapping waits share the same timer");
            check(clock.elapsed(7000) == 6.0f, "overlapping waits count only once");
            check(clock.step(2, 2, 7100) && clock.elapsed(7100) == 0.0f, "a replacement wait gets its own deadline");
        }
        {
            const Destination::Point spot{1.0f, 2.0f, 3.0f};
            WaitClock clock;
            clock.step(1, 1, 1000, spot);
            check(!clock.step(2, 2, 4500) && clock.spot() == spot && clock.elapsed(4500) == 3.5f,
                  "a frame of 3.5 s as the skater is moved does not part the two waits");
            clock = {};
            clock.step(1, 1, 1000, spot);
            clock.step(0, 0, 4500);
            check(clock.tracking() && !clock.step(2, 2, 4516) && clock.spot() == spot, "nor one before the second begins");
            clock = {};
            clock.step(1, 1, 1000, spot);
            check(clock.step(2, 2, 11000) && !clock.spot() && clock.elapsed(11000) == 0.0f, "ten seconds with no update do");
            clock = {};
            clock.step(1, 1, 1000, spot);
            clock.step(0, 0, 11000);
            check(!clock.tracking(), "with nothing waiting too");
        }
        {
            const Destination::Point spot{1.0f, 2.0f, 3.0f}, other{4.0f, 5.0f, 6.0f};
            Destination going;
            going.say(spot, 1000);
            check(!going.take(WaitClock::move, 999) && going.take(WaitClock::move, 1032) == spot,
                  "a concurrent marker request survives an older clock reading");
            check(!going.take(WaitClock::move, 1033), "a destination belongs to just one wait");
            going.say(spot, 70000);
            check(!going.take(WaitClock::move, 72001), "a teleport that never came says nothing of a later wait");
            going.say(spot, 80000);
            going.say(other, 80010);
            check(going.take(WaitClock::move, 80020) == other, "the latest destination counts");

            WaitClock clock;
            check(clock.step(1, 1, 1000, spot) && clock.spot() == spot, "start a marker return");
            clock.step(1, 0, 25000);
            clock.step(0, 0, 25001);
            check(!clock.step(2, 2, 25100) && clock.spot() == spot, "a second stage keeps the destination");
            check(clock.step(3, 1, 25200) && !clock.spot() && clock.elapsed(25200) == 0.f,
                  "a new teleport overlapping an old picture cannot inherit ground or time");
            clock.step(3, 0, 55000);
            clock.step(0, 0, 55001);
            check(clock.step(1, 1, 55100) && !clock.spot(), "a second trip has no stale destination");
            clock.step(0, 0, 56100);
            clock.step(0, 0, 57100);
            check(!clock.spot() && !clock.tracking(), "idle resets the trip");

            clock.step(WaitClock::picture, WaitClock::picture, 60000);
            going.say(other, 61000);
            check(!clock.step(WaitClock::picture, 0, 61016, going.take(0, 61016)) && !clock.spot(),
                  "the old picture cannot consume a new marker request");
            check(clock.step(WaitClock::move, WaitClock::move, 61032, going.take(WaitClock::move, 61032)) &&
                  clock.spot() == other && clock.elapsed(61032) == 0.f, "the new move keeps its own ground check");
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
            StallClock clock;
            for (int i = 0; i < 41; ++i) clock.step(0.49f, 0.21f, frame);
            check(fallback(5.f, Ground::there, clock.still() >= StallClock::still_for, false) == Fallback::grounded_teleport,
                  "a teleport with ground and stalled streaming can continue");
            check(fallback(5.f, Ground::unknown, clock.still() >= StallClock::still_for, false) == Fallback::none_needed,
                  "a map at the same percentages does not skip loading");
            check(fallback(6.f, Ground::there, clock.step(0.52f, 0.21f, frame), false) == Fallback::none_needed,
                  "fresh streaming progress prevents the teleport fallback");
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
