#pragma once
#include <algorithm>
#include <cstdint>

namespace dingosdk::multiplayer::map_fetch_policy {
inline constexpr std::uint64_t second_us = 1000000;
// How long a session waits on a map being fetched: checking, confirmation, download, install,
// apply and join. The download itself is not cut short by it: one the session gave up on goes
// on to the end and installs, and the player joins again (map_download.cpp).
inline constexpr std::uint64_t session_us = 30ull * 60 * second_us;
inline constexpr std::uint64_t confirmation_us = 2ull * 60 * second_us;
// How long the game has, once a fetched map is installed and applied, to be asked for it. The load that begins
// then takes as long as any other.
inline constexpr std::uint64_t installed_load_us = 30ull * second_us;
// How long loading a session's map may take: a join, a change of map, or a reload of it, as the player's own
// game counts it, and as a host or a server waits for a guest's. The slowest loads that did finish took up to five
// minutes, most of them of San Van (level_loading.cpp, watch_for_stuck_loads): a minute more than those.
inline constexpr std::uint64_t map_load_us = 6ull * 60 * second_us;

// Readiness at exactly six minutes is still on time, even on the last update before timeout.
constexpr bool load_expired(std::uint64_t started, std::uint64_t now) noexcept {
    return started && now > started && now - started > map_load_us;
}

// A guest downloading the host's next map has two clocks. The host link dates
// from the world change. Only the local clock sees the download and the start
// of native loading. Use that later start within the original fetch deadline.
// A host waiting on a remote guest still uses that peer's own clock.
constexpr bool travel_expired(std::uint64_t peer_since, std::uint64_t local_since, std::uint64_t now) noexcept {
    return peer_since && load_expired((std::max)(peer_since, local_since), now);
}

// All timestamps belong to one process's monotonic clock; none go on the wire.
constexpr bool expired(std::uint64_t deadline, std::uint64_t now) noexcept {
    return deadline && now >= deadline;
}
constexpr std::uint64_t remaining(std::uint64_t deadline, std::uint64_t now) noexcept {
    return now < deadline ? deadline - now : 0;
}
constexpr bool host_expired(std::uint64_t started, std::uint64_t now) noexcept {
    return started && now >= started && now - started >= session_us;
}
}
