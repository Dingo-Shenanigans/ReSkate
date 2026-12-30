#include "Extension/World/load_wait_policy.h"
#include "Extension/World/load_wait_screen.h"
#include <cmath>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <vector>
using namespace dingosdk::load_wait_limit;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

// A game of the tests' own under ScreenWatch, with an update every 125 ms: its waits, map and ground are set by hand.
struct Game {
    static constexpr std::uint64_t frame = 125; // ms
    static constexpr std::size_t move = 0, picture = 1; // the holders
    struct Line {
        std::size_t stage;
        float seconds;
        Fallback why;
        bool timed_out;
    };
    std::uint64_t clock{1000};
    ScreenWaits screen{.sections = high};
    Destination destination;
    Providers parts;
    float models{0.5f}, pictures{0.5f}, cover{};
    bool ground{};
    int looked{};
    std::function<void()> meanwhile; // once, between looking at the waits and claiming a marker's spot
    std::vector<Line> lines;
    ScreenWatch watch;

    void begin(std::size_t holder, float limit = 60.0f) {
        screen.waits[holder] = {.address = ++made, .quality = high, .limit = limit};
    }
    void end(std::size_t holder) { screen.waits[holder] = {}; }
    std::uint32_t asks(std::size_t holder) const { return screen.waits[holder].quality; }
    // The game's own update ends a wait that asks for nothing, then ReSkate's runs.
    void run(float seconds) {
        for (auto left = static_cast<std::uint64_t>(seconds * 1000.0f); left; left -= frame) {
            clock += frame;
            for (auto& wait : screen.waits) wait.over = wait.over || (wait.address && wait.quality == none);
            watch.update(*this);
        }
    }

    std::uint64_t latest_request() const { return destination.latest(); }
    ScreenWaits observe() const { return screen; }
    std::uint64_t tick() const { return clock; }
    std::optional<Destination::Point> claim(std::uint32_t begun, std::uint64_t request, std::uint64_t now) {
        if (meanwhile) std::exchange(meanwhile, nullptr)();
        return destination.take(begun, request, now);
    }
    bool release(const ScreenWaits&, std::uint32_t waits) {
        for (std::size_t i = 0; i < screen.waits.size(); ++i)
            if (waits & (1u << i)) screen.waits[i].quality = none;
        return true;
    }
    float meshes_in() const { return models; }
    float textures_in() const { return pictures; }
    Providers providers() const { return parts; }
    bool ground_at(const Destination::Point&) { ++looked; return ground; }
    void show(bool, float seconds, float, std::uint64_t) { cover = seconds; }
    void progress(const Trip&, const ScreenWaits&, float, Fallback, float, float) {}
    void ended(std::size_t stage, float seconds, Fallback why, bool timed_out) { lines.push_back({stage, seconds, why, timed_out}); }

private:
    std::uintptr_t made{};
};

// The order of an update, with the waits of two teleports or of a teleport and a map at once.
void screen_tests() {
    const Destination::Point spot{1.0f, 2.0f, 3.0f};
    {
        Game game;
        game.parts.only_streaming = true; // half the models: enough for the 30 s of a spot that is not known
        game.begin(Game::picture);
        game.run(0.125f);
        game.destination.say(spot, game.clock);
        game.begin(Game::move);
        game.run(0.125f);
        game.end(Game::picture);
        game.run(6.875f);
        check(game.looked > 0 && game.asks(Game::move) == high, "a marker return with no ground at its spot waits on");
        game.end(Game::move);
        game.begin(Game::picture);
        game.looked = 0;
        game.run(0.125f);
        check(game.looked == 1 && wants_cover(game.cover) && game.cover == 7.0f,
              "its picture keeps the spot, the time and the loading screen, though another picture was up as it began");
        game.run(30.0f);
        check(game.looked > 100 && game.asks(Game::picture) == high, "and is not let go by the 30 s for an unknown spot");
    }
    {
        Game game;
        game.screen.sections = none;
        game.begin(Game::picture, 180.0f);
        game.run(0.125f);
        game.destination.say(spot, game.clock);
        game.begin(Game::move);
        game.ground = true;
        game.run(5.0f);
        check(game.asks(Game::move) == high, "a teleport with ground waits five seconds of its own");
        game.run(0.125f);
        check(game.asks(Game::move) == none && game.asks(Game::picture) == high,
              "ground at its spot says nothing of a map's picture that was up before");
        game.end(Game::move);
        game.run(20.0f);
        check(game.asks(Game::picture) == high && game.cover > 25.0f, "which keeps its wait and its time");
        game.begin(Game::picture);
        game.run(3.125f);
        check(game.asks(Game::picture) == none, "the teleport's own picture shares its five seconds and its ground");
    }
    {
        Game game;
        game.parts = {true, true};
        game.begin(Game::picture, 180.0f);
        game.run(0.125f);
        game.begin(Game::move);
        game.run(3.125f);
        check(game.asks(Game::move) == none && game.asks(Game::picture) == high,
              "a map there at low ends the short wait, and not the long one beside it");
    }
    for (const std::uint64_t later : {0u, 16u}) {
        Game game;
        game.parts.only_streaming = true;
        game.begin(Game::picture);
        game.meanwhile = [&] { game.destination.say(spot, game.clock + later); };
        game.run(0.125f);
        game.end(Game::picture);
        game.begin(Game::move);
        game.run(32.0f);
        check(game.looked > 100 && game.asks(Game::move) == high,
              "a marker said after the waits were looked at is left for the move that follows, in the same tick too");
    }
    {
        Game game;
        game.begin(Game::move);
        game.run(1.0f);
        game.destination.say(spot, game.clock);
        game.end(Game::move);
        game.begin(Game::picture);
        game.run(0.125f);
        check(game.cover == 1.0f, "a picture that follows its move goes on with it");
        game.begin(Game::move);
        game.run(5.125f);
        check(game.looked == 1, "and leaves the marker said just before it to that one's own move");
    }
    {
        Game game;
        game.screen.sections = none;
        game.parts = {true, true};
        game.models = 1.0f;
        game.begin(Game::move);
        game.run(4.0f);
        game.screen.sections = high;
        game.run(3.0f);
        check(game.asks(Game::move) == high, "loading that stands still before the last section is in does not count");
        game.run(0.125f);
        check(game.asks(Game::move) == none, "three seconds with all of them in do");
    }
    {
        Game game;
        game.screen.sections = none;
        game.parts = {true, true};
        game.models = 1.0f;
        game.begin(Game::move);
        game.run(4.0f);
        game.screen.sections = high;
        game.run(0.125f);
        game.models = 0.25f;
        game.run(3.0f);
        check(game.asks(Game::move) == high, "a new section that asks for more models begins the three seconds again");
        game.parts.at_low = false;
        game.run(0.125f);
        game.parts.at_low = true;
        game.run(3.0f);
        check(game.asks(Game::move) == high, "and so does a part that falls behind");
        game.run(0.125f);
        check(game.asks(Game::move) == none, "then the map is taken as it is");
    }
    {
        Game game;
        game.screen.sections = none;
        game.ground = true;
        game.destination.say(spot, game.clock);
        game.begin(Game::move);
        game.run(5.125f);
        game.run(0.125f);
        check(game.lines.size() == 1 && game.lines[0].stage == Game::move && game.lines[0].why == Fallback::grounded_teleport,
              "the log names the stage that ended, and why it did");
        game.end(Game::move);
        game.run(0.125f);
        game.begin(Game::picture);
        game.run(1.0f);
        game.screen.waits[Game::picture].over = game.screen.waits[Game::picture].timed_out = true;
        game.run(0.125f);
        check(game.lines.size() == 2 && game.lines[1].stage == Game::picture && game.lines[1].timed_out &&
              game.lines[1].why == Fallback::none_needed && game.lines[1].seconds > game.lines[0].seconds,
              "each stage once, with a reason of its own and the time since the teleport");
        game.end(Game::picture);
        game.run(5.0f);
        check(game.lines.size() == 2, "and nothing more once it is over");
    }
}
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
                check(fallback(3.f, ground, false, false, true) == Fallback::loaded_at_low, "a map that has stood still at low ends the wait");
                check(fallback(4.f, ground, true, false, false) == Fallback::none_needed, "one that has not yet keeps its time");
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
            constexpr auto move = WaitClock::move, picture = WaitClock::picture;
            const Destination::Point spot{1.0f, 2.0f, 3.0f};
            WaitClock clock;
            clock.step(picture, picture, 1000);
            clock.step(move | picture, move, 1125, spot);
            clock.step(move, 0, 1250);
            clock.step(move, 0, 8000);
            check(!clock.step(picture, picture, 8125) && clock.elapsed(8125) == 7.0f && clock.spot() == spot,
                  "the old picture cannot take the new move's second stage");
            clock = {};
            clock.step(move | picture, move | picture, 1000, spot);
            check(clock.step(picture, picture, 2000) && !clock.spot(), "a move and a picture that begin together are both stages");
        }
        {
            const Destination::Point spot{1.0f, 2.0f, 3.0f}, other{4.0f, 5.0f, 6.0f};
            Destination going;
            const auto before = going.latest();
            going.say(spot, 1000);
            check(!going.take(WaitClock::move, before, 1000) && going.take(WaitClock::move, going.latest(), 1032) == spot,
                  "a marker request that comes after the look at the waits is kept");
            check(!going.take(WaitClock::move, going.latest(), 1033), "a destination belongs to just one wait");
            going.say(spot, 70000);
            check(!going.take(WaitClock::move, going.latest(), 72001), "a teleport that never came says nothing of a later wait");
            going.say(spot, 80000);
            const auto first = going.latest();
            going.say(other, 80000);
            check(!going.take(WaitClock::move, first, 80000) && going.take(WaitClock::move, going.latest(), 80020) == other,
                  "the latest destination counts, two in one clock tick too");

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
            check(!clock.step(WaitClock::picture, 0, 61016, going.take(0, going.latest(), 61016)) && !clock.spot(),
                  "the old picture cannot consume a new marker request");
            check(clock.step(WaitClock::move, WaitClock::move, 61032, going.take(WaitClock::move, going.latest(), 61032)) &&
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
        screen_tests();
        std::puts("load wait tests passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
