#include "Extension/World/texture_handle_limit.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>
using dingosdk::texture_handle_limit::LoadWatch;
using dingosdk::texture_handle_limit::MenuWait;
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
        using Wait = MenuWait::Step;
        constexpr auto settle = MenuWait::settle_ms, settle_max = MenuWait::settle_max_ms, menu_up_max = MenuWait::menu_up_max_ms;
        constexpr bool title = true, elsewhere = false, up = true, not_up = false;
        {
            MenuWait m;
            check(!m.holding(), "nothing held before a load is given up");
            check(m.step(0, 0, 0, 0, title, not_up) == Wait::wait, "nothing to do before leaving");
            m.leave(1000, 50, 100);
            check(m.holding(), "the title screen's timer is held from leaving");
            check(m.step(1500, 60, 140, 2, elsewhere, not_up) == Wait::wait, "the map still loads as the client leaves");
            check(m.step(1600, 60, 150, 1, title, not_up) == Wait::wait, "at the title screen, but the map is not quiet");
            check(m.step(1600 + settle - 1, 60, 150, 0, title, not_up) == Wait::wait, "no batch in flight, but not quiet for long enough");
            check(m.step(1600 + settle, 60, 150, 0, title, not_up) == Wait::menu, "quiet: the menu loads");
            check(!m.holding(), "the timer is let go once the menu is asked for");
            check(m.step(1700 + settle, 60, 150, 0, title, not_up) == Wait::wait, "asked for once");
            check(m.step(2000 + settle, 60, 150, 0, elsewhere, not_up) == Wait::wait, "the menu's level loads");
            check(m.step(4000 + settle, 60, 150, 0, elsewhere, up) == Wait::wait, "and is up");
            check(m.step(1600 + settle + 2 * menu_up_max, 60, 150, 0, elsewhere, not_up) == Wait::wait, "nothing more once it is up");
        }
        {
            MenuWait m;
            m.leave(0, 0, 0);
            check(m.step(500, 0, 0, 0, elsewhere, not_up) == Wait::wait, "quiet before the client is at the title screen");
            check(m.step(500 + settle, 0, 0, 0, elsewhere, not_up) == Wait::wait, "the menu is asked for only from the title screen");
            check(m.step(600 + settle, 0, 0, 0, title, not_up) == Wait::menu, "there: the menu loads");
        }
        {
            // The map's batches stay in flight: the menu never loads over them, not even when the
            // title screen's own wait (30 s) or the old cut-off (10 s) has gone by.
            MenuWait m;
            constexpr std::uint64_t there = 2000;
            m.leave(0, 10, 0);
            for (std::uint64_t t = 100; t < there + settle_max; t += 100)
                check(m.step(t, 10, 0, 3, t < there ? elsewhere : title, not_up) == Wait::wait, "textures still in flight: no menu");
            check(m.holding(), "the timer is still held");
            check(m.step(there + settle_max, 10, 0, 3, title, not_up) == Wait::stuck, "never quiet: the player is told to close the game");
            check(m.holding(), "the menu is never loaded over the map");
            check(m.step(there + settle_max + 100, 10, 0, 0, title, not_up) == Wait::wait, "said once");
            check(m.step(there + settle_max + 10 * settle, 10, 0, 0, title, not_up) == Wait::wait, "and the menu is not asked for later");
            check(m.holding(), "held for good");
        }
        {
            // A slow PC: the client is longer at unloading the map than the map is given to go quiet. That
            // time starts at the title screen, so the menu still comes.
            MenuWait m;
            m.leave(0, 10, 0);
            for (std::uint64_t t = 100; t < 3 * settle_max; t += 100)
                check(m.step(t, 10, 0, 3, elsewhere, not_up) == Wait::wait, "not at the title screen yet: nothing is given up");
            check(m.holding(), "the timer is held meanwhile");
            check(m.step(3 * settle_max, 12, 0, 1, title, not_up) == Wait::wait, "at the title screen, and the map still loads");
            check(m.step(3 * settle_max + settle, 12, 0, 0, title, not_up) == Wait::menu, "quiet: the menu loads");
        }
        {
            // No batch in flight, but textures go on losing and final answers go on coming.
            MenuWait m;
            m.leave(0, 0, 0);
            for (std::uint64_t t = 0; t < settle_max; t += 100)
                check(m.step(t, t / 100, 0, 0, title, not_up) == Wait::wait, "a texture lost each look: no menu");
            check(m.step(settle_max, settle_max / 100, 0, 0, title, not_up) == Wait::stuck, "never quiet");
        }
        {
            MenuWait m;
            m.leave(0, 0, 0);
            for (std::uint64_t t = 0; t < settle_max; t += 100)
                check(m.step(t, 0, static_cast<std::uint32_t>(t), 0, title, not_up) == Wait::wait, "answers given each look: no menu");
            check(m.step(settle_max, 0, static_cast<std::uint32_t>(settle_max), 0, title, not_up) == Wait::stuck, "never quiet");
        }
        {
            // The manager could not be read: not known to be quiet.
            MenuWait m;
            m.leave(0, 0, 0);
            check(m.step(5 * settle, 0, 0, ~0u, title, not_up) == Wait::wait, "batches unknown: no menu");
            check(m.step(5 * settle + settle_max, 0, 0, ~0u, title, not_up) == Wait::stuck, "never known to be quiet");
        }
        {
            // Quiet just before the cut-off.
            MenuWait m;
            m.leave(0, 0, 0);
            check(m.step(settle_max - settle - 1, 0, 0, 2, title, not_up) == Wait::wait, "the last batch");
            check(m.step(settle_max - settle, 0, 0, 0, title, not_up) == Wait::menu, "quiet in time: the menu loads");
            check(m.step(settle_max + 1, 0, 0, 0, elsewhere, not_up) == Wait::wait, "the cut-off is for asking, not for the menu's load");
        }
        {
            // The menu asked for but long not up.
            MenuWait m;
            m.leave(0, 0, 0);
            check(m.step(settle, 0, 0, 0, title, not_up) == Wait::menu, "the menu loads");
            check(m.step(settle + menu_up_max - 1, 0, 0, 0, elsewhere, not_up) == Wait::wait, "still loading");
            check(m.step(settle + menu_up_max, 0, 0, 0, elsewhere, not_up) == Wait::slow, "long after: the player is told");
            check(!m.holding(), "the menu was asked for: nothing held");
            check(m.step(settle + 2 * menu_up_max, 0, 0, 0, elsewhere, not_up) == Wait::wait, "said once");
            check(!m.over, "and not given up on");
            check(m.step(settle + 5 * menu_up_max, 0, 0, 0, elsewhere, up) == Wait::wait && m.over, "a slow PC gets there in the end");
        }
        {
            // A second give-up starts over.
            MenuWait m;
            m.leave(0, 0, 0);
            check(m.step(settle, 0, 0, 0, title, not_up) == Wait::menu, "the first return");
            check(m.step(settle + 100, 0, 0, 0, elsewhere, up) == Wait::wait, "back at the menu");
            m.leave(100000, 40, 300);
            check(m.holding(), "held again");
            check(m.step(100000 + settle, 41, 300, 1, title, not_up) == Wait::wait, "the new map still loads");
            check(m.step(100000 + 2 * settle - 1, 41, 300, 0, title, not_up) == Wait::wait, "quiet only from its last lost texture");
            check(m.step(100000 + 2 * settle, 41, 300, 0, title, not_up) == Wait::menu, "the second return");
        }
        {
            // SIMD priority merge matches stock scalar semantics (including NaN propagation,
            // unaligned slices, and both 4-layer fast path and general layer counts).
            const auto same_bits = [](float a, float b) {
                std::uint32_t ua{}, ub{};
                std::memcpy(&ua, &a, 4);
                std::memcpy(&ub, &b, 4);
                return ua == ub;
            };
            const float nan = std::numeric_limits<float>::quiet_NaN();
            constexpr std::size_t stride = 259;
            for (std::uint32_t layers : {0u, 1u, 2u, 3u, 4u, 5u}) {
                std::vector<float> dst_ref(stride, 100.0f);
                std::vector<float> src(stride * std::max(layers, 1u), 1e10f);
                for (std::size_t i = 0; i < stride; ++i) {
                    dst_ref[i] = static_cast<float>((i * 37) % 100) * 0.25f;
                    for (std::uint32_t l = 0; l < layers; ++l)
                        src[l * stride + i] = static_cast<float>(((i + l * 19) * 53) % 100) * 0.25f;
                }
                if (layers >= 2) {
                    dst_ref[3] = nan;
                    src[stride + 5] = nan;
                    dst_ref[17] = 5.0f;
                    src[17] = 5.0f;
                }
                std::vector<float> dst_simd = dst_ref;
                for (std::uint32_t start : {0u, 1u, 13u, 128u}) {
                    const std::uint32_t end = std::min<std::uint32_t>(start + 128u, static_cast<std::uint32_t>(stride));
                    for (std::uint32_t l = 0; l < layers; ++l)
                        for (std::uint32_t i = start; i < end; ++i) {
                            const float s = src[l * stride + i];
                            if (!(dst_ref[i] <= s)) dst_ref[i] = s;
                        }
                    dingosdk::texture_handle_limit::priority_merge_chunk(dst_simd.data(), src.data(), stride, layers, start, end);
                }
                for (std::size_t i = 0; i < stride; ++i) {
                    check(same_bits(dst_ref[i], dst_simd[i]) || (std::isnan(dst_ref[i]) && std::isnan(dst_simd[i])),
                        "SIMD priority merge must match scalar reference");
                }
            }
        }
        std::puts("texture load watch tests passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "texture load watch test failed: %s\n", e.what());
        return 1;
    }
}
