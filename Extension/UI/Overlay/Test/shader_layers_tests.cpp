#include "Extension/UI/Overlay/shader_layers.h"
#include "Extension/UI/Overlay/world_shader_play.h"

#include <cstdio>
#include <string>

// The plugins' shaders on at once (shader_layers.h): drawn lowest layer first, the one turned on first of the same layer,
// the player's order over the mods', the world shaders' data sharing the upload buffer's room (a refused one's given
// back), and the budget for all the layers' time together.
namespace {
using namespace dingosdk::screen_shader::detail;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
struct Layer {
    std::string owner;
    int layer{};
    unsigned arrival{};
    std::size_t data_most{65536};
};
std::string order(const std::vector<Layer>& layers) {
    std::string out;
    for (const auto& l : layers) out += l.owner;
    return out;
}
} // namespace

int main() {
    {
        // All in layer 0: in the order they were turned on.
        std::vector<Layer> layers{{"c", 0, 3}, {"a", 0, 1}, {"b", 0, 2}};
        order_layers(layers);
        expect(order(layers) == "abc", "the same layer: the one turned on first is drawn first");
    }
    {
        // A lower layer goes under, whenever it was turned on; a higher one over.
        std::vector<Layer> layers{{"snow", 0, 1}, {"fog", 0, 2}, {"sky", -5, 3}, {"text", 10, 4}};
        order_layers(layers);
        expect(order(layers) == "skysnowfogtext", "lower layers first, higher last, ties by arrival");
        // One that moves to another layer keeps its arrival among those there.
        layers[1].layer = 10; // snow, turned on before text
        order_layers(layers);
        expect(order(layers) == "skyfogsnowtext", "moved up, it is drawn before a later arrival in its new layer");
    }
    {
        // The data's room: whole steps of 256 bytes.
        expect(data_room(16) == 256 && data_room(256) == 256 && data_room(272) == 512 && data_room(65536) == 65536, "rooms are whole steps of 256 bytes");
    }
    {
        // 512 KB shared: two at 256 KB fill it; a third, even of 16 bytes, does not fit.
        constexpr std::size_t pool = 512 * 1024;
        std::vector<Layer> layers{{"a", 0, 1, 262144}, {"b", 0, 2, 262144}};
        expect(data_fits(layers, "a", 262144, pool).fits, "one already on keeps its own room");
        expect(!data_fits(layers, "c", 16, pool).fits && data_fits(layers, "c", 16, pool).left == 0, "a full pool takes no more");
        layers.pop_back();
        const auto fit = data_fits(layers, "c", 262144, pool);
        expect(fit.fits && fit.left == 262144, "half the pool left takes the most one may ask for");
        expect(!data_fits(layers, "c", 262144 + 16, pool).fits, "but not more");
        expect(data_fits(layers, "a", 262144 + 256, pool).fits, "one on may grow into what the others leave");
    }
    {
        // The player's order: the plugins named swap among the places they had; the rest stay put.
        std::vector<Layer> layers{{"sky", -5, 1}, {"snow", 0, 2}, {"fog", 0, 3}, {"text", 10, 4}};
        order_layers(layers);
        apply_player_order(layers, {"text", "snow"});
        expect(order(layers) == "skytextfogsnow", "the player's order takes the named ones' places; the others keep theirs");
        order_layers(layers);
        apply_player_order(layers, {});
        expect(order(layers) == "skysnowfogtext", "no order from the player: the mods' own");
        order_layers(layers);
        apply_player_order(layers, {"gone", "fog", "sky"});
        expect(order(layers) == "fogsnowskytext", "a plugin named that is not on is passed over");
        expect(listed({"a", "b"}, "b") && !listed({"a"}, "b"), "listed finds an owner");
    }
    {
        // A refused layer gives back its room: with it left out, what it held is free for another.
        constexpr std::size_t pool = 512 * 1024;
        std::vector<Layer> layers{{"a", 0, 1, 262144}, {"b", 0, 2, 262144}};
        expect(!data_fits(layers, "c", 65536, pool).fits, "a full pool takes no more");
        const auto fit = data_fits(layers, "c", 65536, pool, [](const Layer& l) { return l.owner == "b"; });
        expect(fit.fits && fit.left == 262144, "b refused: its room is free for c");
    }
    {
        // All the layers together: over the budget on average over the stretch, the one that took the most goes.
        Together together;
        std::optional<Together::Over> over;
        for (int frame = 0; frame < 4 && !over; ++frame) over = together.add({{1, 10.0}, {2, 4.0}, {3, 4.0}}, 4, 16.0);
        expect(over && over->layer == 1, "18 ms a frame together against 16: the 10 ms one is turned off");
        expect(over && over->average > 17.9 && over->average < 18.1 && over->share > 9.9 && over->share < 10.1, "the average and its share");
        // Under the budget, nothing goes; and each stretch starts again.
        over.reset();
        bool any = false;
        for (int frame = 0; frame < 8; ++frame) any = together.add({{2, 4.0}, {3, 4.0}}, 4, 16.0).has_value() || any;
        expect(!any, "8 ms together is within 16: none is turned off");
        // Only at the stretch's end: three heavy frames then a light one average under.
        for (int frame = 0; frame < 3; ++frame) any = together.add({{1, 20.0}}, 4, 16.0).has_value() || any;
        expect(!any, "nothing is decided before the stretch ends");
        expect(!together.add({{1, 1.0}}, 4, 16.0), "61 ms over 4 frames is 15.25 a frame: within 16");
    }
    {
        namespace world = dingosdk::world_shader::detail;
        world::PlayClock timer;
        const auto tick = [&](std::uint64_t now, bool skater, bool menu, bool loading = false, bool replay = false,
                              bool placing = false) {
            const auto camera = world::camera_tick(13, !loading, skater);
            expect(camera.ready == skater, "camera still needs its skater");
            const auto input = world::play_input(true, camera.world_playing, menu, replay, placing);
            return timer.update(now, input.playing, input.menu);
        };
        expect(!tick(0, true, false) && !tick(1999, true, false) && tick(2000, true, false), "initial warm-up");
        expect(tick(2100, false, false) && tick(5100, false, false), "marker reset keeps the level visible");
        expect(world::camera_tick(21, true, false).world_playing, "state 21 also survives a reset");
        expect(!world::camera_tick(2, true, true).world_playing, "front page is not a level");
        for (const auto state : {13u, 21u}) {
            world::PlayClock cold;
            const auto missing = world::camera_tick(state, false, true);
            expect(!missing.world_playing && !cold.update(0, missing.world_playing, false) &&
                   !cold.update(3000, missing.world_playing, false), "a native transition cannot warm up the shader");
        }
        expect(tick(5200, true, true) && tick(5449, true, true) && !tick(5450, true, true), "menu grace period");
        expect(tick(12500, true, false), "resume after a long menu");
        {
            const auto editor = world::play_input(true, false, true, true, false);
            expect(editor.playing && !editor.menu, "the replay editor is drawn, not a menu (world shaders and world views)");
            const auto pause = world::play_input(true, true, true, false, false);
            expect(pause.menu, "a game menu over the level still is one");
        }
        expect(tick(12600, true, true, false, true) && tick(13000, true, true, false, true), "replay draws over menu");
        expect(tick(13100, true, true) && !tick(13400, true, true) && !tick(14000, false, true, true),
               "loading during a menu cancels the long-menu shortcut");
        expect(!tick(21000, true, false) && !tick(22999, true, false) && tick(23000, true, false), "warm up again");
        expect(tick(23100, false, true, true, true) && tick(26100, false, true, true, true),
               "replay can draw even without a playable level");
        expect(tick(26200, false, false, true) && tick(28699, false, false, true) && !tick(28700, false, false, true),
               "brief interruptions outside menus get 2500 ms");
        expect(tick(28800, true, false), "a short teleport resumes without another warm-up");
        expect(tick(29000, true, false, true) && tick(29300, true, true) && tick(29549, true, true) && !tick(29550, true, true),
               "a menu opened as play returns gets its own 250 ms");
        expect(tick(36600, true, false), "resume at once even if the menu followed a short interruption");
        expect(tick(36700, true, true) && tick(36750, true, true, true) && tick(36800, true, true) && !tick(36950, true, true),
               "a load during menu grace neither restarts grace nor restores the shortcut");
        expect(!tick(44000, true, false) && tick(46000, true, false), "warm up after that load");
        expect(tick(46100, true, true) && tick(46150, true, true, true) && !tick(53000, true, false) && tick(55000, true, false),
               "a long load still needs warm-up when no tick observed the end of menu grace");
    }
    {
        // Quick Drop and Build Kit: the game counts them menus, over a world that stays the picture.
        namespace world = dingosdk::world_shader::detail;
        world::PlayClock timer;
        const auto tick = [&](std::uint64_t now, bool menu, bool placing, bool level = true) {
            const auto input = world::play_input(true, level, menu, false, placing);
            return timer.update(now, input.playing, input.menu);
        };
        expect(!tick(0, false, false) && tick(2000, false, false), "in play");
        expect(tick(2100, true, true) && tick(2500, true, true) && tick(60000, true, true), "the placement tool does not rest the shader");
        expect(tick(60100, true, false) && tick(60349, true, false) && !tick(60350, true, false), "a plain menu after it does");
        expect(tick(70000, true, true), "back to the tool: drawn at once");
        expect(tick(70100, false, false), "and out of it");
        expect(tick(70200, true, true, false) && !tick(72700, true, true, false), "a level that is gone rests it, tool or not");
    }
    {
        // Time from the last tick in play, with a load during or after the
        // menu's 250 ms grace period. A live menu alone has no time limit.
        using dingosdk::world_shader::detail::PlayClock;
        for (const unsigned load_at : {2150u, 2450u}) {
            for (const unsigned away : {4999u, 5000u}) {
                PlayClock timer;
                timer.update(0, true, false);
                expect(timer.update(2000, true, false), "playing before the menu");
                timer.update(2100, true, true);
                timer.update(load_at, false, true);
                timer.update(load_at + 50, true, true);
                expect(!timer.update(2550, true, true), "the shader rests once menu grace runs out");
                const auto back = 2000u + away;
                expect(timer.update(back, true, false) == (away < 5000), "a menu load keeps the teleport shortcut for less than five seconds");
                if (away == 5000)
                    expect(!timer.update(back + 1999, true, false) && timer.update(back + 2000, true, false),
                           "at five seconds the full warm-up applies");
            }
        }
    }
    {
        Budget budget;
        constexpr double expected[] = {14, 8, 6, 5, 4.4, 1};
        for (unsigned i = 0; i < 144; ++i) {
            const double sample = i < 24 ? 14 : i < 120 ? 2 : 1;
            const auto verdict = budget.add(sample, 120, 12.0, 100.0, 3, 24, 2);
            if ((i + 1) % 24 == 0)
                expect(verdict.average == expected[i / 24], "estimate averages the window so far and resets after 120");
        }
    }
    {
        Budget budget;
        for (int frame = 1; frame <= 120; ++frame) {
            const auto verdict = budget.add(22.63, 120, 12.0, 100.0, 3, 24);
            expect(verdict.average.has_value() == (frame % 24 == 0), "report GPU estimates every 24 samples");
            expect(verdict.over == (frame == 120), "the default one-window rule refuses at 120");
        }
    }
    {
        Budget budget;
        const auto window = [&](double ms) {
            for (int frame = 1; frame < 120; ++frame)
                expect(!budget.add(ms, 120, 12.0, 100.0, 3, 24, 2).over, "wait for a complete window");
            return budget.add(ms, 120, 12.0, 100.0, 3, 24, 2).over;
        };
        expect(!window(14.81), "a single slow world shader window leaves the layer on");
        expect(!window(7.86), "a healthy window resets the streak");
        expect(!window(12.78) && window(12.78), "sustained slow windows exceed the world shader budget");
        budget.restart();
        expect(!window(14.81), "restarting the budget forgets previous slow windows");
        expect(!budget.add(101, 120, 12.0, 100.0, 3, 24, 2).too_long, "one long frame is tolerated");
        expect(!budget.add(101, 120, 12.0, 100.0, 3, 24, 2).too_long, "two long frames are tolerated");
        expect(budget.add(101, 120, 12.0, 100.0, 3, 24, 2).too_long, "severe frame times still trip the safeguard immediately");
    }
    {
        // Two plugins shipping the same file (one program, 7) are two layers: each timed and turned off as its own. With a
        // third at 2.7 ms, 6.3 ms together is over the screen shaders' 6: only the third goes (the review, 2026-12-08).
        Budgets budgets;
        Budget& first = budgets.of("snow", 7);
        Budget& second = budgets.of("snow-copy", 7);
        Budget& third = budgets.of("tint", 9);
        expect(first.tag != second.tag, "the same file from two plugins: a layer, and a budget, each");
        expect(&budgets.of("snow", 7) == &first, "the same plugin and file again: its budget for the run (kept across a lapse)");
        expect(budgets.find(third.tag) == &third, "found by its tag");
        Together together, by_program;
        std::optional<Together::Over> over, over_by_program;
        bool any_own = false;
        for (int frame = 0; frame < 30; ++frame) {
            for (auto [budget, ms] : {std::pair{&first, 1.8}, std::pair{&second, 1.8}, std::pair{&third, 2.7}}) {
                const auto verdict = budget->add(ms, 30, 3.0, 50.0, 3);
                any_own = any_own || verdict.over || verdict.too_long;
            }
            over = together.add({{first.tag, 1.8}, {second.tag, 1.8}, {third.tag, 2.7}}, 30, 6.0);
            over_by_program = by_program.add({{7, 1.8}, {7, 1.8}, {9, 2.7}}, 30, 6.0);
        }
        expect(!any_own, "1.8, 1.8 and 2.7 ms are each within a screen shader's own 3 ms");
        expect(over && over->layer == third.tag, "6.3 ms together against 6: the 2.7 ms layer is turned off");
        expect(over && over->share > 2.69 && over->share < 2.71, "its share is its own 2.7 ms, not the copies' added up");
        expect(over_by_program && over_by_program->layer == 7, "(timed by program, the copies' 3.6 ms would have turned both off)");
        third.refused = true;
        expect(!first.refused && !second.refused && !budgets.of("snow-copy", 7).refused, "the copies go on");
    }
    {
        // A layer's own budget: the average at a stretch's end, long frames left out and counted.
        Budget budget;
        auto verdict = budget.add(2.0, 3, 3.0, 50.0, 3);
        expect(!verdict.average && !verdict.over, "nothing before the stretch ends");
        budget.add(4.0, 3, 3.0, 50.0, 3);
        verdict = budget.add(4.0, 3, 3.0, 50.0, 3);
        expect(verdict.average && *verdict.average > 3.32 && *verdict.average < 3.34 && verdict.over, "10 ms over 3 frames is over 3 a frame");
        expect(!budget.add(60.0, 3, 3.0, 50.0, 3).too_long && !budget.add(60.0, 3, 3.0, 50.0, 3).too_long, "two long frames: not yet");
        expect(budget.add(60.0, 3, 3.0, 50.0, 3).too_long, "the third long frame in a stretch: over");
    }
    {
        // The places: those drawn keep theirs, one turned back on (or let back) takes only what is left, and waits.
        struct One {
            std::string owner;
            bool live{true}, placed{true};
            std::size_t room{};
        };
        const auto live = [](const One& l) { return l.live; };
        const auto placed = [](const One& l) { return l.placed; };
        const auto room = [](const One& l) { return l.room; };
        const auto drawn = [&](const std::vector<One>& layers, std::size_t pool = 1000) {
            std::string out;
            const auto places = take_places(layers, 4, pool, live, placed, room);
            for (std::size_t i = 0; i < layers.size(); ++i)
                if (places[i]) out += layers[i].owner;
            return out;
        };
        // A turned back on while B, C, D and E hold all four places: it waits, though it is first in the order.
        expect(drawn({{"a", true, false}, {"b"}, {"c"}, {"d"}, {"e"}}) == "bcde", "four drawn: the one turned back on waits");
        // One turned off (or refused) takes no place: a fifth is drawn.
        expect(drawn({{"a", false, false}, {"b"}, {"c"}, {"d"}, {"e"}}) == "bcde", "one off: the other four are drawn");
        // A place freed (E gone): the waiting one takes it.
        expect(drawn({{"a", true, false}, {"b"}, {"c"}, {"d"}}) == "abcd", "a place freed: the one waiting is drawn");
        // A place, but not the room for its data.
        expect(drawn({{"a", true, false, 600}, {"b", true, true, 500}}) == "b", "its data does not fit in what the others leave: it waits");
        // Two waiting, one place: the first in the order takes it.
        expect(drawn({{"a"}, {"b"}, {"c"}, {"d", true, false}, {"e", true, false}}) == "abcd", "one place: the first waiting one takes it");
    }
    if (failures) std::printf("%d failed\n", failures);
    else std::printf("shader layers: all passed\n");
    return failures ? 1 : 0;
}
