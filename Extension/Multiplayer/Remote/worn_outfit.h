#pragma once
#include "cosmetics.h"
#include <cstdint>
#include <optional>

// What another player's skater and skateboard were dressed in, and so what has to be put on them.
// Putting a recipe on is a heavy native pass whatever the reason for it, so whoever asks says whether
// this player may have one now (session.cpp gives out one a frame).
namespace dingosdk::multiplayer {
enum class Dressing : std::uint8_t {
    worn,     // everything is on already
    rejected, // the game rejected it, and it is not tried again yet
    waits,    // something has to be put on, when it is their turn
    tried,    // a recipe was put on, or tried: a heavy native pass either way
};
// What plugins change about every outfit: a recipe put on under others is put on again.
struct OutfitRules {
    std::uint64_t hidden{};    // plugin_feed::hidden_items_revision()
    std::uint64_t stand_ins{}; // stand_ins::generation()
    bool operator==(const OutfitRules &) const = default;
};
class WornOutfit {
public:
    // The game's objects went: the next ones wear nothing yet.
    void forget_skater() noexcept {
        skater_.reset();
        rejected_.reset();
    }
    void forget_board() noexcept { board_.reset(); }
    // Puts on what is missing of `wanted` with put_on(recipe, board), which throws when the game rejects
    // it; that comes out of here too. `has_board`: there is a skateboard to dress. `next_restyle` is
    // shared by all players. Times are milliseconds.
    template <class PutOn>
    Dressing dress(const Appearance &wanted, const OutfitRules &rules, bool has_board, std::uint64_t now, bool their_turn,
                   std::uint64_t &next_restyle, PutOn &&put_on) {
        // Each try checks the whole outfit against the catalog. One that was rejected is tried again
        // when next asked for (a fresh actor may still be settling), then every 5 s until the peer
        // sends another.
        if (rejected_ && *rejected_ == wanted && now < next_try_) return Dressing::rejected;
        if (!has_board) board_.reset();
        const bool skater = !worn(skater_, wanted.skater, rules), board = has_board && !worn(board_, wanted.board, rules);
        if (!skater && !board) {
            rejected_.reset();
            return Dressing::worn;
        }
        if (!their_turn) return Dressing::waits;
        // Only a plugin changed something, which is the whole server at once: one player every 100 ms.
        if ((!skater || same(skater_, wanted.skater)) && (!board || same(board_, wanted.board))) {
            if (now < next_restyle) return Dressing::waits;
            next_restyle = now + 100;
        }
        try {
            if (skater) {
                put_on(wanted.skater, false);
                skater_ = Part{wanted.skater, rules};
                rejected_.reset(); // (What the board does from here on is its own.)
            }
            if (board) {
                put_on(wanted.board, true);
                board_ = Part{wanted.board, rules};
            }
        } catch (...) {
            const bool again = rejected_ && *rejected_ == wanted;
            rejected_ = wanted;
            next_try_ = now + (again ? 5000 : 0);
            throw;
        }
        rejected_.reset();
        return Dressing::tried;
    }

private:
    struct Part {
        CosmeticRecipe recipe;
        OutfitRules rules;
    };
    static bool same(const std::optional<Part> &part, const CosmeticRecipe &recipe) { return part && part->recipe == recipe; }
    static bool worn(const std::optional<Part> &part, const CosmeticRecipe &recipe, const OutfitRules &rules) {
        return same(part, recipe) && part->rules == rules;
    }
    std::optional<Part> skater_, board_;
    std::optional<Appearance> rejected_;
    std::uint64_t next_try_{};
};
} // namespace dingosdk::multiplayer
