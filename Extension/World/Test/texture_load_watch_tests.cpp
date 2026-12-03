#include "Extension/World/texture_handle_limit.h"
#include <cstdio>
#include <stdexcept>
using dingosdk::texture_handle_limit::LoadWatch;
using Step = LoadWatch::Step;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
namespace {
constexpr unsigned menu = LoadWatch::active, starting_server = 5, starting_load = 8, waiting_for_link = 10, lost_connection = 2,
                   startup = 4, static_bundles = 0;
constexpr auto stuck = LoadWatch::stuck_ms;
}
int main() {
    try {
        {
            LoadWatch w;
            check(w.step(0, menu, 0) == Step::nothing, "nothing at the menu");
            check(w.step(10, starting_load, 0) == Step::nothing, "a load begins");
            check(w.step(10 + 10 * stuck, starting_load, 0) == Step::nothing, "a slow load that loses no texture is left alone");
            const auto at = 20 + 10 * stuck;
            check(w.step(at, waiting_for_link, 300) == Step::give_up, "the first texture lost: given up at once");
            check(w.lost(300) == 300, "what this load lost");
            check(w.step(at + 10, waiting_for_link, 310) == Step::nothing, "once for the load");
            check(w.step(at + 20, lost_connection, 310) == Step::nothing, "it leaves");
            check(w.lost(310) == 0, "nothing counted outside a load");
            check(w.step(at + 30, startup, 310) == Step::nothing, "starts again");
            check(w.step(at + 40, starting_server, 310) == Step::nothing, "the menu's level loads again");
            check(w.step(at + 50, menu, 310) == Step::nothing, "and is up");
            check(w.step(at + 2 * stuck, menu, 310) == Step::nothing, "never stuck");
            check(w.step(at + 3 * stuck, starting_server, 310) == Step::nothing, "the next load");
            check(w.step(at + 3 * stuck + 10, starting_load, 320) == Step::give_up, "loses one of its own: given up again");
        }
        {
            LoadWatch w;
            check(w.step(0, menu, 3) == Step::nothing, "textures lost before the load");
            check(w.step(100, starting_load, 3) == Step::nothing, "what went before the load is not this load's");
            check(w.lost(3) == 0, "nothing lost by this load");
            check(w.step(200, starting_load, 4) == Step::give_up, "one of its own");
        }
        {
            LoadWatch w;
            check(w.step(0, starting_load, 0) == Step::nothing, "the first load, at boot");
            check(w.step(500, starting_load, 975) == Step::give_up, "975 go without a slot");
            check(w.step(500 + stuck - 1, starting_load, 975) == Step::nothing, "no level up yet, but not for long enough");
            check(w.step(500 + stuck, starting_load, 975) == Step::stuck, "no level up long after: it cannot leave");
            check(w.step(500 + 2 * stuck, starting_load, 975) == Step::nothing, "said once");
        }
        {
            LoadWatch w;
            check(w.step(0, waiting_for_link, 0) == Step::nothing, "a load");
            check(w.step(10, waiting_for_link, 5) == Step::give_up, "given up");
            check(w.step(20, lost_connection, 5) == Step::nothing, "it leaves");
            check(w.step(10 + stuck, lost_connection, 5) == Step::stuck, "but never gets anywhere");
        }
        {
            LoadWatch w;
            check(w.step(0, waiting_for_link, 0) == Step::nothing, "a load");
            check(w.step(10, waiting_for_link, 7) == Step::give_up, "given up");
            check(w.step(20, lost_connection, 7) == Step::nothing, "it leaves");
            check(w.step(30, startup, 7) == Step::nothing, "back at the title screen");
            check(w.step(30 + 5 * stuck, startup, 7) == Step::nothing, "the title screen is the menu: never stuck there");
        }
        {
            LoadWatch w;
            check(w.step(0, waiting_for_link, 0) == Step::nothing, "a load");
            check(w.step(10, waiting_for_link, 9) == Step::give_up, "given up");
            check(w.step(20, lost_connection, 9) == Step::nothing, "it leaves");
            check(w.step(30, startup, 9) == Step::nothing, "the title screen");
            check(w.step(40, starting_server, 9) == Step::nothing, "the menu's level loads again");
            check(w.step(50, starting_server, 12) == Step::give_up, "and loses textures of its own");
            check(w.lost(12) == 3, "only its own");
            check(w.step(60, starting_load, 12) == Step::nothing, "it goes on");
            check(w.step(50 + stuck - 1, menu, 12) == Step::nothing, "and comes up in time");
            check(w.step(50 + 2 * stuck, menu, 12) == Step::nothing, "never stuck once it is up");
        }
        {
            LoadWatch w;
            check(w.step(0, waiting_for_link, 0) == Step::nothing, "a load");
            check(w.step(10, waiting_for_link, 9) == Step::give_up, "given up");
            check(w.step(30, startup, 9) == Step::nothing, "the title screen");
            check(w.step(40, starting_server, 9) == Step::nothing, "the menu's level loads again");
            check(w.step(50, starting_server, 12) == Step::give_up, "and loses textures of its own");
            check(w.step(50 + stuck, starting_load, 12) == Step::stuck, "the menu never comes up: the player is told");
        }
        {
            LoadWatch w;
            check(w.step(0, static_bundles, 0) == Step::nothing, "the game's first bundles");
            check(w.step(10, static_bundles, 40) == Step::nothing, "not a level load: nothing to give up");
            check(w.step(20, starting_server, 40) == Step::nothing, "a load after them starts from what they lost");
        }
        std::puts("texture load watch tests passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "texture load watch test failed: %s\n", e.what());
        return 1;
    }
}
