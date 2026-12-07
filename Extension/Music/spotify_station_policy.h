#pragma once
#include <cstdint>

// What Spotify is told when a Spotify station comes on (spotify_station.cpp), for the stations
// that are Spotify's own (not External Audio's or YouTube Music's).
namespace dingosdk::spotify_station::policy {
// How long after a row was picked the station coming on is taken to be that row's doing.
inline constexpr std::uint64_t picked_lately_ms = 1500;

// What the row picked lately did (spotify_station.cpp, where a picked row is handled).
enum class Picked {
    none,    // no row was picked lately, or one that starts nothing (a playlist's "Play <name>")
    started, // it started Spotify at its track (or it was asked for with no menu up, and Spotify
             // is left as it is)
    current, // it is the song Spotify is on, which is left where it is
};
// A row picked `since_ms` ago counts while it is lately.
constexpr Picked lately(Picked picked, std::uint64_t since_ms) noexcept { return since_ms <= picked_lately_ms ? picked : Picked::none; }

enum class OnEntry {
    start_playlist, // the station's playlist, from its start
    leave,          // nothing: a row of it was just picked, which has started Spotify at its track
    start_radio,    // the plain station on the game's device: what Spotify was playing, or Liked Songs
    play,           // the player is asked to play (where Spotify is)
    nothing,
};

// A station came on: `has_playlist` when it is a playlist's, `picked` what a row picked lately
// did, `device` when the game's Spotify device has an account on it, `first` when no station was
// on before.
//
// A row picked in a playlist whose station is not on yet comes a moment before the station does
// (the game asks for the row, then binds the playlist). The station is then left as the row
// started it: it is not the plain station, and starting the radio there played a shuffle of the
// player's Liked Songs over the song they picked (seen 2026-12-06). A row that started nothing
// has its playlist started, as a station coming on by itself does; the row of the song Spotify
// is on has it played from where it is.
constexpr OnEntry on_entry(bool has_playlist, Picked picked, bool device, bool first) noexcept {
    if (has_playlist) return picked == Picked::started ? OnEntry::leave : picked == Picked::current ? OnEntry::play : OnEntry::start_playlist;
    if (device) return OnEntry::start_radio;
    return first ? OnEntry::play : OnEntry::nothing;
}
} // namespace dingosdk::spotify_station::policy
