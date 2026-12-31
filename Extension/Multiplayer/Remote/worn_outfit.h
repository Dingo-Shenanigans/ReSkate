#pragma once
#include "cosmetics.h"
#include <cstdint>
#include <optional>

// What another player's skater and skateboard were dressed in, and so what has to be put on them.
// Putting a recipe on is a heavy native pass whatever the reason for it, so whoever asks says whether
// this player may have one now (session.cpp gives out one a frame).
namespace dingosdk::multiplayer {
// What came of asking for an outfit.
struct Dressing {
    bool waits{};    // something has to be put on, when it is their turn; nothing was done
    bool tried{};    // a recipe was put on, or rejected: a heavy native pass either way
    bool put_on{};   // one went on, whatever became of the other
    bool rejected{}; // something the game rejected, now or before, is still missing
};
// What plugins change about every outfit: a recipe put on under others is put on again.
struct OutfitRules {
    std::uint64_t hidden{};    // plugin_feed::hidden_items_revision()
    std::uint64_t stand_ins{}; // stand_ins::generation()
    bool operator==(const OutfitRules &) const = default;
};
class WornOutfit {
public:
    // The game's object went: the next one wears nothing yet, and nothing was rejected on it.
    void forget_skater() noexcept { skater_ = {}; }
    void forget_board() noexcept { board_ = {}; }
    // Puts on what is missing of `wanted` with put_on(recipe, board), which says whether the game took
    // it. The skater and the skateboard do not wait for each other. `has_board`: there is a skateboard
    // that can be dressed now. What it has on stays on while it cannot: forget_board says when it is gone.
    // `next_restyle` is shared by all players. Times are milliseconds.
    template <class PutOn>
    Dressing dress(const Appearance &wanted, const OutfitRules &rules, bool has_board, std::uint64_t now, bool their_turn,
                   std::uint64_t &next_restyle, PutOn &&put_on) {
        const bool skater = skater_.due(wanted.skater, rules, now), board = has_board && board_.due(wanted.board, rules, now);
        Dressing out;
        if (skater || board) {
            // Only a plugin changed something, which is the whole server at once: one player every 100 ms.
            const bool restyle = (!skater || skater_.same(wanted.skater)) && (!board || board_.same(wanted.board));
            if (!their_turn || (restyle && now < next_restyle)) {
                out.waits = true;
                return out;
            }
            if (restyle) next_restyle = now + 100;
            out.tried = true;
            const auto attempt = [&](Part &part, const CosmeticRecipe &recipe, bool of_board) {
                const bool taken = put_on(recipe, of_board);
                part.tried(recipe, rules, now, taken);
                if (taken) out.put_on = true;
            };
            if (skater) attempt(skater_, wanted.skater, false);
            if (board) attempt(board_, wanted.board, true);
        }
        out.rejected = !skater_.worn(wanted.skater, rules) || (has_board && !board_.worn(wanted.board, rules));
        return out;
    }

private:
    struct Part {
        std::optional<CosmeticRecipe> recipe; // what it has on, and what it was put on under
        OutfitRules under;
        // Each try checks the whole recipe against the catalog. One that was rejected is tried again
        // when next asked for (a fresh actor may still be settling), then every 5 s until the peer
        // sends another.
        std::optional<CosmeticRecipe> rejected;
        std::uint64_t next_try{};

        bool same(const CosmeticRecipe &wanted) const { return recipe && *recipe == wanted; }
        bool worn(const CosmeticRecipe &wanted, const OutfitRules &rules) const { return same(wanted) && under == rules; }
        bool due(const CosmeticRecipe &wanted, const OutfitRules &rules, std::uint64_t now) {
            if (rejected && *rejected != wanted) rejected.reset();
            return !worn(wanted, rules) && (!rejected || now >= next_try);
        }
        void tried(const CosmeticRecipe &wanted, const OutfitRules &rules, std::uint64_t now, bool taken) {
            if (taken) {
                recipe = wanted;
                under = rules;
                rejected.reset();
                return;
            }
            next_try = now + (rejected ? 5000 : 0);
            rejected = wanted;
        }
    };
    Part skater_, board_;
};
} // namespace dingosdk::multiplayer
