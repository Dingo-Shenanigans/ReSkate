#pragma once
#include "load_wait_policy.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

// What an update does with the waits that hold the screen, and in which order. The game's side of it, its memory, lock
// and providers, is `Game` (load_wait_limit.cpp), so that the tests can run the same order over one of their own.
namespace dingosdk::load_wait_limit {
// The waits that hold the screen as an update found them, in holders order (WaitClock::move, picture).
struct ScreenWaits {
    struct Wait {
        std::uintptr_t address{};
        std::uint32_t quality{};
        float limit{};
        bool over{}, timed_out{};
        std::uintptr_t active() const noexcept { return over ? 0 : address; }
    };
    std::array<Wait, 2> waits{};
    std::uint32_t sections{};
    std::size_t count{};
};

// What the game's providers say of the map.
struct Providers {
    bool only_streaming{}; // nothing but models and textures is short of low
    bool at_low{};         // nothing but those is short of high, and they are there at low (load_wait_policy.h)
};

// A teleport and the picture coming back after it, with what is known of them.
struct Trip {
    WaitClock clock;
    StallClock shares, low; // the shares alone, and those since the map was there at low
    GroundWatch ground;
    std::uint32_t waits{};           // its waits that hold the screen now
    std::array<Fallback, 2> taken{}; // why each of them was let go
};

class ScreenWatch {
public:
    // Once a frame, after the game's own update.
    template <class Game> void update(Game& game) {
        // Read before the waits: a request that comes later is for one not found yet.
        const auto latest = game.latest_request();
        const ScreenWaits screen = game.observe();
        const std::uint64_t now = game.tick();
        const float seconds = static_cast<float>(now - std::exchange(sampled_, now)) / 1000.0f;

        std::uint32_t active{}, begun{};
        for (std::size_t i = 0; i < screen.waits.size(); ++i) {
            const auto& wait = screen.waits[i];
            const auto before = std::exchange(pending_[i], wait.active());
            if (pending_[i]) active |= 1u << i;
            if (pending_[i] == before) continue;
            if (pending_[i]) begun |= 1u << i;
            if (before) ended(game, i, before == wait.address && wait.timed_out, now);
        }
        // The picture that follows a move goes where that went, so a request is not its own either.
        std::optional<Destination::Point> spot;
        if (begun && !trip_.clock.second_stage(active, begun, now)) spot = game.claim(begun, latest, now);
        follow(active, begun, now, spot);

        const std::array trips{&older_, &trip_};
        float held{};
        for (const auto* trip : trips)
            if (trip->waits) held = (std::max)(held, trip->clock.elapsed(now));
        const float meshes = active ? game.meshes_in() : std::numeric_limits<float>::quiet_NaN();
        game.show(active != 0, held, meshes, now);
        if (!active) return;

        const float textures = game.textures_in();
        std::optional<Providers> asked; // once an update at most
        const auto providers = [&] {
            if (!asked) asked = game.providers();
            return *asked;
        };
        std::array<Fallback, 2> actions{};
        std::uint32_t lowered{};
        for (std::size_t i = 0; i < trips.size(); ++i) {
            if (!trips[i]->waits) continue;
            actions[i] = judge(game, *trips[i], screen, meshes, textures, seconds, now, providers);
            if (actions[i] != Fallback::none_needed) lowered |= trips[i]->waits;
        }
        const bool released = lowered && game.release(screen, lowered);
        for (std::size_t i = 0; i < trips.size(); ++i) {
            auto& trip = *trips[i];
            if (!trip.waits) continue;
            const bool let_go = released && actions[i] != Fallback::none_needed;
            auto why = Fallback::none_needed;
            for (std::size_t stage = 0; stage < trip.taken.size(); ++stage) {
                if (!(trip.waits & (1u << stage))) continue;
                if (let_go) trip.taken[stage] = actions[i];
                why = (std::max)(why, trip.taken[stage]);
            }
            if (trip.clock.report_due() || let_go) game.progress(trip, screen, trip.clock.elapsed(now), why, meshes, textures);
        }
    }

private:
    // A stage is done: its line in the log says which, the trip may go on.
    template <class Game> void ended(Game& game, std::size_t stage, bool timed_out, std::uint64_t now) {
        auto& trip = (older_.waits & (1u << stage)) ? older_ : trip_;
        trip.waits &= ~(1u << stage);
        const auto why = std::exchange(trip.taken[stage], Fallback::none_needed);
        const float total = trip.clock.elapsed(now);
        if (total >= cover_after || timed_out || why != Fallback::none_needed) game.ended(stage, total, why, timed_out);
    }

    void follow(std::uint32_t active, std::uint32_t begun, std::uint64_t now,
                const std::optional<Destination::Point>& spot) noexcept {
        auto clock = trip_.clock;
        if (clock.step(active, begun, now, spot)) {
            // Another trip. What is still up of the last one keeps its own time and ground, and is let go on those alone.
            if (trip_.waits) older_ = trip_;
            trip_ = {};
        }
        trip_.clock = clock;
        if (older_.waits) older_.clock.step(older_.waits, 0, now);
        if (!begun) return;
        // The two stages share a deadline, but a pause in one says nothing about
        // progress in the next. Check the destination again after the move.
        trip_.waits |= begun;
        trip_.shares.reset();
        trip_.low.reset();
        trip_.ground = {};
    }

    // Whether a trip's waits may end now. The time alone, the ground and a map there at low each count for themselves.
    template <class Game, class Ask>
    static Fallback judge(Game& game, Trip& trip, const ScreenWaits& screen, float meshes, float textures, float seconds,
                          std::uint64_t now, const Ask& providers) {
        bool asks_for_quality{}, may_shorten{true};
        for (std::size_t i = 0; i < screen.waits.size(); ++i) {
            if (!(trip.waits & (1u << i))) continue;
            if (screen.waits[i].quality != none) asks_for_quality = true;
            if (!shortened(screen.waits[i].limit)) may_shorten = false;
        }
        const float total = trip.clock.elapsed(now);
        const auto& spot = trip.clock.spot();
        const bool still = trip.shares.step(meshes, textures, seconds);
        if (total >= teleport_after && trip.ground.due(spot, now)) trip.ground.found(game.ground_at(*spot));
        if (!asks_for_quality) return Fallback::none_needed;

        bool settled{};
        if (may_shorten && screen.sections == high && providers().at_low) settled = trip.low.step(meshes, textures, seconds);
        else trip.low.reset();
        const bool ready = total >= screen_limit && !spot && map_loaded(screen.sections, meshes) && providers().only_streaming;
        return fallback(total, trip.ground.ground(), still, ready, settled);
    }

    // The latest trip, and the one before it for as long as it has a wait up. There is no third: each wait is one of
    // the two holders', and a new trip begins with one of them.
    Trip trip_, older_;
    std::array<std::uintptr_t, 2> pending_{}; // each holder's wait while it is not over
    std::uint64_t sampled_{};
};
}
