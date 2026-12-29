#pragma once
#include <cstdint>
namespace dingosdk {
// Some stock worlds do not appear in the supplemental sublevel registries.
// An exact destination plus an initialized, controllable local world is an
// independent completion signal. Merely reaching state 13 (the splash also
// uses it), or retaining an actor from a different map, is insufficient.
inline constexpr bool playable_load_complete(bool transitioned, unsigned state,
        bool exact_destination, bool context_ready, bool players_available,
        unsigned local_players, unsigned controllables) noexcept {
    return transitioned && (state == 13 || state == 21) && exact_destination &&
        context_ready && players_available && local_players == 1 && controllables == 1;
}
// How long a load that was asked for has, once the client is in an active level, to show that level's
// content: then it counts as failed and another may be asked for. A client still in the level it was in
// when it was asked is counted from then. The time a load takes is not counted: on a slow PC that is
// minutes, and counted from the request it was over before the new level could be looked at.
struct ArrivalWait {
    static constexpr std::uint64_t limit_ms = 90000;
    // One look at the client's state while the load is awaited; true once it has been long enough.
    constexpr bool over(std::uint64_t now, unsigned state) noexcept {
        if (state != 13 && state != 21) active = false;
        else if (!active) active = true, since = now;
        return active && now - since >= limit_ms;
    }
    bool active{};
    std::uint64_t since{};
};
}
