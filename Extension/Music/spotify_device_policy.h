#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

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

// The song in a line of librespot's log as the device tells it ("INFO: Loading <name> with
// Spotify URI <uri>", as SpotifyHelper/src/lib.rs's loading_uri reads it), or empty.
constexpr std::string_view loading_uri(std::string_view line) noexcept {
    constexpr std::string_view loading = ": Loading <", with = "> with Spotify URI <";
    const auto start = line.find(loading);
    if (start == std::string_view::npos || line.empty() || line.back() != '>') return {};
    const auto rest = line.substr(start + loading.size());
    const auto at = rest.rfind(with);
    if (at == std::string_view::npos) return {};
    return rest.substr(at + with.size(), rest.size() - at - with.size() - 1);
}

// The game asking the device for the same pick again within this many seconds is that pick, not
// another (the game asks twice for one pick at times).
inline constexpr double same_pick_seconds = 2.0;

// Counts the songs refused since a song last played, on the Spotify session that is on the device
// now. Each song once for each pick: the device asks again for a song the game picked when its key
// was not given (SpotifyHelper/src/lib.rs's `retry`, twice at the most), and one song refused on the
// first try and on both retries is one refused song, not three (the review, 2026-12-07). Three
// different songs refused in a row still give up, and so does the same song picked again by the
// player and refused each time.
struct Refusals {
    int in_a_row{};
    std::string loading;               // the song librespot last began to load
    std::vector<std::string> songs;    // the songs refused since one last played, in this pick
    std::string pick;                  // the game's last pick (its line to the device)
    double pick_at{-1e9};              // when, in seconds
    // The game picked something to play (`line`, its ask of the device, at `seconds`): a song
    // refused before is counted again if it is refused for this pick. The same line within
    // same_pick_seconds of the last is the same pick.
    void picked(std::string_view line, double seconds) {
        if (line == pick && seconds - pick_at < same_pick_seconds) return;
        pick = std::string(line);
        pick_at = seconds;
        songs.clear();
    }
    // A key was refused: whether that makes enough in a row to give up.
    constexpr bool refused() noexcept { return ++in_a_row == refused_in_a_row; }
    // `song`'s key was refused (empty: not known, counted): whether that makes enough songs in a
    // row to give up. A song already refused in this pick, since one played, is not counted again.
    bool refused(std::string_view song) {
        if (!song.empty()) {
            if (std::find(songs.begin(), songs.end(), song) != songs.end()) return false;
            songs.emplace_back(song);
        }
        return refused();
    }
    // A song played: the account can play here.
    void played() noexcept {
        in_a_row = 0;
        songs.clear();
    }
    // The session changed (an account came on, or went): what the last one was refused is not
    // counted against the next, which may be another account.
    void session_changed() noexcept { played(); }
    // A line the device told the game (SpotifyHelper/src/lib.rs: its first part and the second,
    // or empty): whether it makes enough refusals in a row to give up.
    bool heard(std::string_view kind, std::string_view text) {
        if (kind == "LOG") {
            if (const auto song = loading_uri(text); !song.empty()) {
                loading = std::string(song);
                return false;
            }
            return key_refused(text) && refused(loading);
        }
        if (kind == "TRACK") played();
        else if (kind == "CONNECTED" || kind == "DISCONNECTED") session_changed();
        return false;
    }
};
} // namespace dingosdk::spotify_device::policy
