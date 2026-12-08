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

// The code in a line of librespot's log saying Spotify did not give a song's key ("ERROR: error
// audio key 0 1": 1; the code is hex), or -1 for any other line.
constexpr int key_error(std::string_view line) noexcept {
    constexpr std::string_view said = "error audio key 0 ";
    const auto at = line.find(said);
    if (at == std::string_view::npos) return -1;
    const auto code = line.substr(at + said.size());
    if (code.empty() || code.size() > 2) return -1;
    int value = 0;
    for (const char c : code) {
        if (c >= '0' && c <= '9') value = value * 16 + (c - '0');
        else if (c >= 'a' && c <= 'f') value = value * 16 + (c - 'a' + 10);
        else return -1;
    }
    return value;
}

// Whether a line of librespot's log ("ERROR: error audio key 0 1") is a song's key refused.
constexpr bool key_refused(std::string_view line) noexcept { return key_error(line) == 1; }

// The game asking the device for the same pick again within this many seconds is that pick, not
// another (the game asks twice for one pick at times).
inline constexpr double same_pick_seconds = 2.0;

// Key errors kept waiting for their song at the most (each is paired as its load says so; past
// this, one was lost, and none waiting is counted until a song plays).
inline constexpr int most_unpaired_keys = 8;

// Counts the songs refused since a song last played, on the Spotify session that is on the device
// now. Each song once for each pick: the device asks again for a song the game picked when its key
// was not given (SpotifyHelper/src/lib.rs's `retry`, twice at the most), and one song refused on the
// first try and on both retries is one refused song, not three (the review, 2026-12-07). Three
// different songs refused in a row still give up, and so does the same song picked again by the
// player and refused each time.
//
// Which song a refusal belongs to: librespot logs "error audio key 0 1" with no song in it, and
// can be loading two songs at once (the one asked for, and the next one ahead of time), so the
// song last logged as loading is not always the one refused (the review, 2026-12-07). The device
// says `NO_KEY <uri> answered` from the thread that was loading that song when Spotify answered
// its ask for the key with an error (`unanswered` when no answer came: not counted), and the
// error's line comes before it (SpotifyHelper/src/lib.rs's `Log`). The code is not in that
// answer (librespot logs it where the song is not known), and two songs' NO_KEY can come in the
// other order from their errors. So a NO_KEY is counted only when every error waiting for its song
// has the same code, when which one is its own does not matter: all refusals (code 1), counted;
// all Spotify asking for fewer requests (code 2), not. Once the codes waiting are mixed, none of
// them is counted, nor any after them, until all have been answered for or a song plays: a pairing
// is not let go of on a guess (the review, 2026-12-08).
struct Refusals {
    int in_a_row{};
    int keys_refused{};                // key errors waiting for their song's NO_KEY: refusals (code 1),
    int keys_other{};                  // other codes,
    int keys_unsure{};                 // and ones whose code is no longer known (those mixed)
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
        keys_refused = keys_other = keys_unsure = 0;
    }
    // The session changed (an account came on, or went): what the last one was refused is not
    // counted against the next, which may be another account.
    void session_changed() noexcept { played(); }
    // A line the device told the game (SpotifyHelper/src/lib.rs: its first part, the second and
    // the third, or empty): whether it makes enough refusals in a row to give up.
    bool heard(std::string_view kind, std::string_view text, std::string_view more = {}) {
        if (kind == "LOG") {
            if (const int code = key_error(text); code >= 0) {
                if (const int waiting = keys_refused + keys_other + keys_unsure; keys_unsure > 0 || waiting >= most_unpaired_keys) {
                    keys_unsure = waiting + 1;
                    keys_refused = keys_other = 0;
                } else {
                    ++(code == 1 ? keys_refused : keys_other);
                }
            }
            return false;
        }
        if (kind == "NO_KEY") {
            if (more != "answered") return false; // no answer came (its error is not one of those waiting)
            if (keys_unsure > 0) {
                --keys_unsure;
                return false;
            }
            if (keys_refused > 0 && keys_other > 0) {
                keys_unsure = keys_refused + keys_other - 1;
                keys_refused = keys_other = 0;
                return false;
            }
            if (keys_refused > 0) {
                --keys_refused;
                return refused(text);
            }
            if (keys_other > 0) --keys_other;
            return false;
        }
        if (kind == "TRACK") played();
        else if (kind == "CONNECTED" || kind == "DISCONNECTED") session_changed();
        return false;
    }
};
} // namespace dingosdk::spotify_device::policy
