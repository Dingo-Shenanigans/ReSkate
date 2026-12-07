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
        expect(over && over->program == 1, "18 ms a frame together against 16: the 10 ms one is turned off");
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
    if (failures) std::printf("%d failed\n", failures);
    else std::printf("shader layers: all passed\n");
    return failures ? 1 : 0;
}
