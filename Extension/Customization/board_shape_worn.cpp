#include "board_shape_worn.h"
#include "Extension/Skater/skater_items.h"
#include "Extension/Multiplayer/Hud/game_ui_state.h"
#include "Extension/Multiplayer/Remote/native_pose_layout.h"
#include "Extension/Skater/no_bail.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Vfs/board_shape_names.h"
#include "Engine/Vfs/board_shapes.h"
#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

// The board's items are on a component of the same kind as the skater's, so what outfit_overlay.cpp does with a
// skater's recipe (capture, change, apply, hand back) works for a board's.
namespace dingosdk::board_shape_worn {
namespace {
using skater_items::SkaterItems;

struct State {
    std::string wanted, shown;                 // the item to wear, and the one we put on; empty: none
    std::uint32_t revision{};
    bool dirty{};
    std::uintptr_t board{}, component{};
    std::optional<skater_items::Feed> feed;    // how the game fed the board before a recipe of ours
    std::optional<skater_items::Feed> follows; // how the game feeds a board from the player's, kept when a board goes
    bool looked{};                             // whether this board came with a shape on has been looked at
    std::uint64_t given_back{}, menu_seen{}, checked{}, applied{};
    std::string logged;
};
State& state() {
    static auto* s = new State;
    return *s;
}

void say(State& s, const std::string& line) {
    if (line == s.logged) return;
    s.logged = line;
    logging::log(logging::Level::info, logging::Channel::skater, "Board shape: {}.", line);
}

void give_back(State& s, const SkaterItems& m, std::uint64_t now) {
    if (s.board && !s.shown.empty()) {
        const auto component = m.component(s.board);
        if (const auto fed = skater_items::feed(m, component); fed.follows_outfit() || s.feed) {
            skater_items::hand_back(m, component, fed.follows_outfit() ? fed : *s.feed);
            s.given_back = now;
        }
    }
    s.shown.clear();
    mods::board_wears(s.board, {});
}

// The game can make the board again from the recipe ours was in (a respawn in a multiplayer session, as with the skater's:
// outfit_overlay.cpp). It wears a shape then and follows nothing. Such a board is ours: it is taken over with how a board
// follows the player's, so that its shape can change, come off again and be out of the way of the game's menus.
void take_over(State& s, const SkaterItems& m) {
    if (!s.follows) return; // (no board has had a shape yet)
    const auto component = m.component(s.board);
    if (skater_items::feed(m, component).follows_outfit()) return;
    const auto recipe = m.capture(s.board);
    const auto item = std::ranges::find(recipe.items, mods::board_shape_slot, &multiplayer::CosmeticSlot::slot);
    if (item == recipe.items.end() || mods::board_shape_of_item(item->asset).empty()) return;
    s.feed = s.follows;
    s.component = component;
    s.shown = item->asset;
    mods::board_wears(s.board, s.shown);
    logging::log(logging::Level::info, logging::Channel::skater, "Board shape: the board was made again with {} on; taken over.", s.shown);
}

void wear(State& s, const SkaterItems& m, std::uint64_t now) {
    const auto component = m.component(s.board);
    auto recipe = m.capture(s.board);
    SkaterItems::check(recipe.key == multiplayer::board_recipe_key, "The board's recipe is not a board's.");
    const auto item = std::ranges::find(recipe.items, mods::board_shape_slot, &multiplayer::CosmeticSlot::slot);
    if (item == recipe.items.end()) {
        say(s, "this board has no place for one");
        return;
    }
    if (const auto fed = skater_items::feed(m, component); s.shown.empty() || fed.follows_outfit() || component != s.component) {
        // The board as the player put it together (a new one, or ours taken back by the game): how the game feeds it is
        // kept, to be written back when the board is given back.
        SkaterItems::check(now - s.given_back > 1000, "Waiting for the game to put the board back.");
        s.feed = fed;
        if (fed.follows_outfit()) s.follows = fed;
        s.shown.clear();
    } else if (item->asset != s.shown) {
        // The game built the board again from the player's: it is the game's again, and gets ours the next time.
        give_back(s, m, now);
        s.dirty = true;
        return;
    }
    s.component = component;
    if (item->asset != s.wanted) {
        item->asset = s.wanted;   // (the slot's own parameters stay: they are the right ones for it)
        skater_items::apply(m, component, recipe);
        s.applied = now;
        say(s, s.wanted + " is on the player's board");
    }
    s.shown = s.wanted;
    mods::board_wears(s.board, s.shown);
}
} // namespace

void tick() noexcept {
    auto& s = state();
    try {
        if (const auto revision = mods::board_shapes_revision(); revision != s.revision) {
            s.revision = revision;
            s.wanted = mods::board_shape_to_wear();
            s.dirty = true;
        }
        if (s.wanted.empty() && s.shown.empty() && !s.follows) return;
        NoBailSkater skater;
        std::uintptr_t board{};
        if (no_bail_skater(skater)) {
            try {
                board = multiplayer::read_native_board(skater_items::readable, skater.base, skater.entity).entity;
            } catch (const std::exception&) {
                board = 0;
            }
        }
        if (board != s.board) {
            // A respawn or a level change: the next board comes from the player's, or from the recipe ours was in (take_over).
            mods::board_wears(s.board, {}); // (Another board can be made in the same place.)
            s.board = board;
            s.looked = false;
            s.feed.reset();
            s.shown.clear();
            s.dirty = true;
        }
        if (!board) return;
        const auto now = GetTickCount64();
        const SkaterItems m{skater_items::readable, skater.base};
        if (!s.looked) {
            take_over(s, m); // (throws while the board cannot be read yet: tried again next tick)
            s.looked = true;
            if (!s.wanted.empty())
                logging::log(logging::Level::debug, logging::Channel::skater, "Board shape: a new board, {}.", s.shown.empty() ? "the player's own" : "with one on");
        }
        const bool menu = multiplayer::sample_game_ui_state(skater.base).in_menu;
        if (menu) s.menu_seen = now;
        if (s.wanted.empty() || menu) {
            if (!s.shown.empty()) {
                give_back(s, m, now);
                if (!menu) say(s, "the player's own board again");
            }
            s.dirty = true;
            return;
        }
        // Not before the game has had a second after a menu, nor more than once a second; while it is on, a look every
        // 3 s whether the game built the board again.
        if (now - s.given_back < 300 || now - s.menu_seen < 1000 || now - s.applied < 1000 ||
            !(s.dirty || (!s.shown.empty() && now - s.checked > 3000)))
            return;
        s.checked = now;
        s.dirty = false;
        wear(s, m, now);
    } catch (const std::exception& error) {
        s.dirty = true;
        try {
            say(s, std::string("waiting: ") + error.what());
        } catch (...) {}
    } catch (...) {
        s.dirty = true;
    }
}

} // namespace dingosdk::board_shape_worn
