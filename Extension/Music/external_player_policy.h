#pragma once
#include "Extension/Music/external_player.h"

// Where a command of the game's for the music goes, and what else is told for it. By themselves,
// so that they can be tested: external_player.cpp's send does as they say.
namespace dingosdk::external_player::policy {

// YouTube Music when that is on; the game's own Spotify device when an account is on it and the
// player has not chosen another application's music (`others`); otherwise the player Windows has.
enum class Route { youtube, device, windows };
constexpr Route route(bool youtube, bool others, bool device_connected) noexcept {
    return youtube ? Route::youtube : !others && device_connected ? Route::device : Route::windows;
}
// Whether a command of the player's own is for their music to stop: a pause, or the one button
// pressed while it plays (`playing`: on whichever player the command goes to). The others ask
// for music.
constexpr bool stops(Command command, bool playing) noexcept {
    return command == Command::pause || (command == Command::toggle && playing);
}
// The one button, as the command the player it goes to is told. For the game's own device it
// is decided here, once: a pause when the device plays (`playing`), a play otherwise. What the
// player is taken to have asked (stops) and what the device is told are then the same command.
// They were each read off the device's state, one after the other, and a change of it between
// the two told the device to pause for a player taken to want music, or to play what they were
// taken to have stopped (the fourth review of 2026-12-12). The other players are given the one
// button as it is, and decide by themselves.
constexpr Command resolved(Route to, Command command, bool playing) noexcept {
    return to == Route::device && command == Command::toggle ? (playing ? Command::pause : Command::play) : command;
}
// Whether the station's own song has stopped being asked for while another of the game's sounds
// goes on taking Spotify's sound (a speaker's in the world, which has it too while a station is
// on): the player paused the game's music, and Spotify is paused for it as it is when nothing
// asks for the sound at all (music_inject.cpp). With a speaker's sound going on, nothing was
// paused: the game went quiet while Spotify, and what the game shows of it, played on (reported
// 2026-12-12). `own_ms`: how long ago the station's own song was last asked for. `ran_ms`: how
// long it had been asked for without a stop before that. `begun_since`: its sound file was
// begun since. A song that is only being loaded is not one that stopped (the game has begun
// it, and its sound is yet to come), nor is one that was asked for no longer than a moment,
// as the first is when a station is gone to.
inline constexpr std::uint64_t asked_within_ms = 700, own_ran_ms = 1'000;
constexpr bool own_stopped(std::uint64_t own_ms, std::uint64_t ran_ms, bool begun_since) noexcept {
    return own_ms >= asked_within_ms && ran_ms >= own_ran_ms && !begun_since;
}
// Whether the game, as its music plays again after it paused the player's music by itself
// (music_inject.cpp), asks for that music to play again. Only the music it paused, as the
// player had it then: their selection is still the one there was when the game paused it
// (`paused_for`). When they have asked anything of it since (a pause, a skip, a pick, a station
// left), it is theirs as they left it: a pause made while the game had it paused was played
// over. Nor while a playlist is to be started for them in Spotify's app, the game's device
// having been given up on (`start_to_come`: the station's first try is yet to be made,
// spotify_station.h's taking_over, or the playlist it asked for is held or being started,
// spotify_web.h's start_kept): that start is what plays, and a play asked first would be of
// whatever song the app had. (The fourth review of 2026-12-12.)
constexpr bool resumes(std::uint64_t selection, std::uint64_t paused_for, bool start_to_come) noexcept {
    return selection == paused_for && !start_to_come;
}
// Whether the game's Spotify device is told that the player has gone on by themselves (its
// "let-go", spotify_device.h), for a command that goes to Windows' player in the device's
// place. The device's connection to Spotify has dropped then, and once it is on again it takes
// back what it was playing (SpotifyHelper/src/lib.rs), unless it is told. A pause (or the one
// button's press while the player Windows has is playing, `app_playing`, which is a pause), and
// a next or a previous: the song from before is not the one meant any longer. Only the pause
// was told, and a song skipped while the connection was down stayed one to take back (the
// second review of 2026-12-12). Not a play: that asks for the music, as the taking back does.
constexpr bool lets_device_go(Route to, Command command, bool app_playing) noexcept {
    if (to != Route::windows) return false;
    switch (command) {
    case Command::pause:
    case Command::next:
    case Command::previous: return true;
    case Command::toggle: return app_playing;
    case Command::play: break;
    }
    return false;
}

} // namespace dingosdk::external_player::policy
