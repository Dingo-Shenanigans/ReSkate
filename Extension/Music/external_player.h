#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

// What a music player outside the game is playing, and its transport buttons: Spotify's
// desktop app first, else whichever player Windows counts as the current one. This goes through
// Windows' own media session interface (the one the volume flyout and media keys use), so it
// needs no login and no account with anyone; the sound stays that player's own.
namespace dingosdk::external_player {
struct Track {
    bool available{}; // a player with a session is running
    bool spotify{};   // that player is Spotify
    bool playing{};
    bool can_next{}, can_previous{}, can_pause{}, can_play{};
    std::string app;                    // the player's application id, as Windows names it
    std::string title, artist, album;   // UTF-8
    std::vector<std::uint8_t> artwork;  // the cover as the player gives it (PNG or JPEG bytes), or empty
    std::uint64_t revision{};           // changes whenever anything above does
    std::uint64_t artwork_revision{};   // changes whenever the cover does
    // Where the song is and how long it is, in milliseconds, each -1 when the player does not say.
    // The position is the one the player gave, as of `position_at`: `position_now` goes on from
    // it. Neither is part of `revision`, which a song merely playing on does not change.
    std::int64_t position_ms{-1}, duration_ms{-1};
    std::chrono::steady_clock::time_point position_at{};
};
enum class Command { play, pause, toggle, next, previous };

// Starts the watcher (a thread of its own); once. Nothing is read before this.
void start() noexcept;
// Stops it and waits for its thread. Safe when it was never started.
void stop() noexcept;
// The last track seen. Any thread; a copy.
Track now();
// Where a track's song is now, in milliseconds, or -1: where its player last said it was, and
// on from there for as long as it has been playing since (no further than the song's end).
std::int64_t position_now(const Track& track) noexcept;
// Only what changes often, without copying the cover. Any thread.
std::uint64_t revision() noexcept;
// Asks the player to do it. Any thread; done by the watcher, a moment later. `players`: the
// player asked for it (a button, a plugin, a station they went to or left), which is not so of
// what the game does by itself (music_inject.cpp pausing Spotify while the game's music is
// paused, spotify_station.cpp starting Spotify's app when the game's device is given up on).
void send(Command command, bool players = true) noexcept;
// Counts what the player has asked of their music: each command of theirs (send), and each thing
// they picked to play or station they went to or left (selected, said by those who know). What
// the game does for the player by itself a moment later is for the selection there was when it
// set out, and is let go when this has moved on since: they have paused, skipped, picked or
// left meanwhile (spotify_station.cpp, spotify_web.cpp).
std::uint64_t selection() noexcept;
void selected() noexcept;
// Whether the last the player asked of their music was for it to stop (a pause, or the one
// button pressed while it played), and not since for it to play, skip, or play something they
// picked (`picked`: counted as `selected` is). What the game would start for the player by
// itself is not started for music they stopped, however long ago they did: a pause made just
// before the game's Spotify device was given up on was played over (the third review of
// 2026-12-12; spotify_device.h's refused_paused). Nor is it once they have played it again
// from Spotify's own app, which the game is not told of: that is gone by what the game's own
// Spotify device says and gives (external_player_policy.h's OwnStop), each said here by the
// device as it happens: it was asked for music, it said whether it plays, it gave sound. None
// of that is counted as a selection of theirs.
bool paused_by_player() noexcept;
void picked() noexcept;
void device_asked() noexcept;
void device_said(bool plays) noexcept;
void device_sound() noexcept;
// Whether the game has the player's music paused by itself: music_inject.cpp pauses Spotify when
// the game stops asking for the song's sound, and plays it again when the game does. What the
// game would start for the player by itself is not started meanwhile.
bool game_paused() noexcept;
void game_paused(bool paused) noexcept;
// Whose session it is: Spotify's (empty, as it begins), or that of the application of this
// name ("chrome.exe"), for which Windows' current one is taken when it has none of its own.
void use_app(const std::string& executable);
}
