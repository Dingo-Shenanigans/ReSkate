#pragma once
#include <string_view>

// When Spotify will not give the game's device the keys to its songs (spotify_device.cpp).
//
// Spotify gives the key to each song's sound only to accounts it still lets play on devices
// like this one (librespot's issue 1649: since late 2025, newer accounts get none). Without it,
// librespot logs "error audio key 0 1" for each song, cannot play it, and skips to the next one.
// Spotify's app then shows "Playing on ReSkate" stuck at 0:00, with the songs skipping by
// themselves, and the game has no song to show. Code 1 is a refusal; code 2 is Spotify asking
// for fewer requests, which goes away by itself, and is not counted.
namespace dingosdk::spotify_device::policy {
// Songs in a row whose key was refused, with none played between them, before the device is
// given up on. (One song can be refused for a reason of its own; several in a row cannot.)
inline constexpr int refused_in_a_row = 3;

// Whether a line of librespot's log ("ERROR: error audio key 0 1") is a song's key refused.
constexpr bool key_refused(std::string_view line) noexcept {
    constexpr std::string_view said = "error audio key 0 1";
    const auto at = line.find(said);
    return at != std::string_view::npos && at + said.size() == line.size();
}

// Counts the refusals since a song last played, on the Spotify session that is on the device now.
struct Refusals {
    int in_a_row{};
    // A key was refused: whether that makes enough in a row to give up.
    constexpr bool refused() noexcept { return ++in_a_row == refused_in_a_row; }
    // A song played: the account can play here.
    constexpr void played() noexcept { in_a_row = 0; }
    // The session changed (an account came on, or went): what the last one was refused is not
    // counted against the next, which may be another account.
    constexpr void session_changed() noexcept { in_a_row = 0; }
    // A line the device told the game (SpotifyHelper/src/lib.rs: its first part and the second,
    // or empty): whether it makes enough refusals in a row to give up.
    constexpr bool heard(std::string_view kind, std::string_view text) noexcept {
        if (kind == "LOG") return key_refused(text) && refused();
        if (kind == "TRACK") played();
        else if (kind == "CONNECTED" || kind == "DISCONNECTED") session_changed();
        return false;
    }
};
} // namespace dingosdk::spotify_device::policy
