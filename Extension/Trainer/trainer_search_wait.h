#pragma once
#include <algorithm>
#include <cstdint>

// How long the trainer waits, on one level, before it looks for the game's tuning classes again. A search reads
// all of the game's writable memory: 17 to 41 seconds on a fast PC, longer on a slow one, where it also brings
// back what Windows had moved to the page file. One is asked for again when a new skater comes or something the
// trainer wrote is gone, and most of those find nothing they did not know: each such search doubles the wait
// before the next. Something gone that the last search still saw is worth a new one after the shortest wait.
namespace dingosdk::trainer {
struct SearchWait {
    static constexpr std::uint64_t shortest_ms = 20000, longest_ms = 600000;

    // A search is asked for. `known` (here and below): class_search_found(), what is known at that moment.
    void asked(std::uint64_t known) noexcept {
        before = known;
        running = true;
    }
    // It has ended.
    void ended(std::uint64_t now, std::uint64_t known) noexcept {
        if (!running) return;
        running = false;
        wait = known == before ? std::min(wait * 2, longest_ms) : shortest_ms;
        at_end = known;
        ended_at = now;
    }
    // Whether another may begin.
    bool over(std::uint64_t now, std::uint64_t known) const noexcept {
        return !running && now >= ended_at + (known == at_end ? wait : shortest_ms);
    }

    std::uint64_t before{}, at_end{}, ended_at{}, wait{shortest_ms};
    bool running{};
};

// A map can be missing the same tuning object for good. Searches for it can wait minutes,
// but a respawn can bring new copies even when every old address is still there. Give repeated
// respawns their own wait, and let a single walk serve both requests.
struct SearchSchedule {
    SearchWait missing, skater;
    bool lost{}, respawn{};

    // A missing object is reported again each second while it is missing. A new skater is
    // reported only once. The next walk covers all skaters seen before it actually starts.
    void observe(bool missing_now, bool new_skater) noexcept {
        lost = missing_now;
        respawn = respawn || new_skater;
    }
    void started() noexcept { lost = respawn = false; }
    bool pending() const noexcept { return lost || respawn || missing.running || skater.running; }

    // Called once the current search (including any retries) is over.
    bool due(std::uint64_t now, std::uint64_t known) noexcept {
        missing.ended(now, known);
        skater.ended(now, known);
        if (now < std::max(missing.ended_at, skater.ended_at) + SearchWait::shortest_ms) return false;
        const bool for_missing = lost && missing.over(now, known);
        const bool for_skater = respawn && skater.over(now, known);
        if (!for_missing && !for_skater) return false;
        if (for_missing) missing.asked(known);
        if (for_skater) skater.asked(known);
        return true;
    }
};
} // namespace dingosdk::trainer
