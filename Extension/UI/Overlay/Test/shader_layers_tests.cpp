#include "Extension/UI/Overlay/shader_layers.h"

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
        // Heavy layers let back: those on keep their places and room, a stopped one comes back only into what is left.
        struct One {
            std::string owner;
            bool gone{}, stopped{};
            std::size_t room{};
        };
        const auto gone = [](const One& l) { return l.gone; };
        const auto stopped = [](const One& l) { return l.stopped; };
        const auto room = [](const One& l) { return l.room; };
        // A stopped while B, C, D and E took all four places: A stays off; F, refused for good (not stopped), is left alone.
        const std::vector<One> full{{"a", true, true, 0}, {"b"}, {"c"}, {"d"}, {"e"}, {"f", true, false, 0}};
        const auto off = no_place_to_come_back(full, 4, 1000, gone, stopped, room);
        expect(off.size() == 1 && off[0] == 0, "four on: the stopped one has no place to come back to");
        // A place is left, but not the room for its data.
        const std::vector<One> roomy{{"a", true, true, 600}, {"b", false, false, 500}};
        expect(no_place_to_come_back(roomy, 4, 1000, gone, stopped, room).size() == 1, "its data does not fit in what the others leave");
        // Two stopped, one place left: the first in the order comes back, the second does not.
        const std::vector<One> one_left{{"a"}, {"b"}, {"c"}, {"d", true, true, 0}, {"e", true, true, 0}};
        const auto left = no_place_to_come_back(one_left, 4, 1000, gone, stopped, room);
        expect(left.size() == 1 && left[0] == 4, "one place left: the first stopped one takes it");
        expect(no_place_to_come_back(std::vector<One>{{"a", true, true, 100}, {"b"}}, 4, 1000, gone, stopped, room).empty(), "room and a place: it comes back");
    }
    if (failures) std::printf("%d failed\n", failures);
    else std::printf("shader layers: all passed\n");
    return failures ? 1 : 0;
}
