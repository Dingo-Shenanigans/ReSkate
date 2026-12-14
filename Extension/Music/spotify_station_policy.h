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

// The game's own Spotify device was given up on while a station of Spotify's was on (Spotify
// refused the keys to its songs, spotify_device.h): the Spotify app on this computer takes over.
// The first try comes this long after the device stops, for Spotify to see that it has gone
// (asked sooner, the app may ask the device that is no longer there); the others this long
// apart, so many in all, while none of the app's sound comes.
inline constexpr std::uint64_t take_over_after_ms = 1500, take_over_again_ms = 3000;
inline constexpr int most_take_overs = 3;
// A playlist the game asked the device for no longer ago than this is the one it stopped over
// (it gives up within seconds of the songs asked of it): that one is started in the app. An older
// one is not what the player was hearing last (they have picked in Spotify's app since).
inline constexpr std::uint64_t picked_for_device_ms = 60'000;
// The app's sound is coming when the last of what is taken from it is louder than this (samples
// of -1 to 1).
inline constexpr float heard_level = 0.001f;
// Whether the app's sound is coming, by what has come of it since the last look: `frames` frames
// (two samples each) in `samples`, some of it louder than heard_level. With none new it is not
// coming, however loud the last that came was.
inline bool sound_comes(const float* samples, unsigned frames) noexcept {
    for (unsigned i = 0; i < frames * 2; ++i)
        if (samples[i] > heard_level || samples[i] < -heard_level) return true;
    return false;
}

// What came of asking for the playlist the game last asked the device for to be started in the
// app (spotify_web.h's play_again_here): started; none to start (not signed in, none picked
// lately, or the player has moved on in it since they picked it); or cancelled, the player
// having asked something else of their music since the device stopped.
enum class Playlist { started, none, cancelled };
// Whether the player's music is still one to start again for them: as they had left it when
// the device stopped (their selection then, `stopped_for`, is the one now), and not stopped by
// themselves by then (`stopped_paused`: a pause that came just before the device was given up
// on is already in that selection). A player who wants music and has no playlist to start
// again (they skipped since they picked) is still wanted: the app is asked to play.
constexpr bool wanted(std::uint64_t selection, std::uint64_t stopped_for, bool stopped_paused) noexcept { return selection == stopped_for && !stopped_paused; }
enum class TakeOver {
    let_go,   // the player has asked something else of their music since: nothing, and no more tries
    wait,     // the game has the music paused, or the playlist is on its way: nothing for now, not counted as a try
    heard,    // the app's sound is coming: nothing to do, and no more tries
    playlist, // the playlist the game last asked the device for is asked to be started in the app
    play,     // the app is asked to play what it has
};
// One try, the `tries`-th (from 0). `wanted` (above): the player had not stopped their music
// when the device stopped, and has asked nothing of it since (they have not paused, skipped,
// picked or left: external_player's selection is as it was); otherwise the tries are over, and
// their music is left as they have it. `held`: the game has their music paused by itself
// (external_player::game_paused: the game's music is paused, a menu say), or the playlist of the
// first try is still on its way: in line for Spotify's thread, being started (the look for the
// player to start it on can take longer than the time between two tries), or held for later,
// having met that pause or a wait Spotify asked for (spotify_web::start_kept). Nothing is
// started under that, nor is the app asked to play another song ahead of the playlist, and the
// try is made again later. `heard` when the app's sound is coming;
// `start_playlist` is asked on the first try only (a second start would begin the playlist's
// song over), and says what came of it: with none to start the app is asked to play what it
// has, and one cancelled ends the tries like `wanted` being false (the player asked something
// else in the moment between).
template <class StartPlaylist> constexpr TakeOver take_over(bool wanted, bool held, bool heard, int tries, StartPlaylist&& start_playlist) {
    if (!wanted) return TakeOver::let_go;
    if (held) return TakeOver::wait;
    if (heard) return TakeOver::heard;
    if (tries == 0) {
        switch (start_playlist()) {
        case Playlist::started: return TakeOver::playlist;
        case Playlist::cancelled: return TakeOver::let_go;
        case Playlist::none: break;
        }
    }
    return TakeOver::play;
}
} // namespace dingosdk::spotify_station::policy
