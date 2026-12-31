#pragma once
#include <cstdint>
#include <string>

// Whether another player's skater has anything to draw. Poses land on a skater whose models are
// still loading, or never load, just the same: their name moves about with nobody under it.
namespace dingosdk::multiplayer {
// The parts the game keeps for a skater's slots, and how many hold a loaded item. A slot with
// nothing in it counts as not loaded too, so an ordinary skater never has them all.
struct SkaterModels {
    std::uint32_t parts{}, loaded{};
    bool dressing{};   // the game has not taken up the outfit put on last
    std::string names; // the loaded parts, when asked for
};
// What to say of one player's skater, from looks at its models. Times are microseconds.
class ModelWatch {
public:
    enum class Says : std::uint8_t {
        nothing,
        waiting, // nothing to draw, or an outfit not taken up, for waiting_after
        loaded,  // the models came after that was said
        settled, // the loaded parts have stayed the same for settled_after
    };
    static constexpr std::uint64_t look_every = 500'000, waiting_after = 5'000'000, settled_after = 2'000'000;
    // The skater was just made.
    void start(std::uint64_t now) noexcept {
        *this = {};
        made_ = now;
    }
    // Out of range, or hidden by a match: what is missing is waited for anew once they are back.
    void away() noexcept {
        since_ = 0;
        read();
    }
    bool due(std::uint64_t now) noexcept {
        if (now < next_) return false;
        next_ = now + look_every;
        return true;
    }
    // A look that could not read them, so whether there is anything to draw is not known. True when
    // that has gone on for waiting_after: once, until they are read or the skater goes.
    bool unread(std::uint64_t now) noexcept {
        // (Time in which nobody looked is not counted here either.)
        if (now - unread_last_ > 4 * look_every) unread_since_ = 0;
        unread_last_ = now;
        if (!unread_since_) unread_since_ = now;
        if (unread_told_ || now - unread_since_ < waiting_after) return false;
        unread_told_ = true;
        return true;
    }
    Says step(const SkaterModels &models, std::uint64_t now) noexcept {
        read();
        // Nobody looked, or could, for a while (the game stood still, say): that time is not spent waiting.
        if (now - last_ > 4 * look_every) since_ = 0;
        last_ = now;
        if (!models.loaded || models.dressing) {
            if (!since_) since_ = now;
            settled_ = false;
            count_ = 0;
            if (told_ || now - since_ < waiting_after) return Says::nothing;
            told_ = true;
            return Says::waiting;
        }
        since_ = 0;
        if (models.loaded != count_) {
            count_ = models.loaded;
            changed_ = now;
            settled_ = false;
        }
        if (told_) {
            told_ = false;
            return Says::loaded;
        }
        if (settled_ || now - changed_ < settled_after) return Says::nothing;
        settled_ = true;
        return Says::settled;
    }
    std::uint64_t made() const noexcept { return made_; }

private:
    void read() noexcept {
        unread_since_ = 0;
        unread_told_ = false;
    }
    std::uint64_t made_{}, next_{}, last_{}, since_{}, changed_{}, unread_last_{}, unread_since_{};
    std::uint32_t count_{};
    bool told_{}, settled_{}, unread_told_{};
};
} // namespace dingosdk::multiplayer
