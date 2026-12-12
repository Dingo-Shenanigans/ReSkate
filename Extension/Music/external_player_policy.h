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
// Whether the game's Spotify device is told that the player has gone on by themselves (its
// "let-go", spotify_device.h), for a command that goes to Windows' player in the device's
// place. The device's connection to Spotify has dropped then, and once it is on again it takes
// back what it was playing (SpotifyHelper/src/lib.rs), unless it is told. A pause (or the one
// button's press while the player Windows has is playing, `app_playing`, which is a pause), and
// a next or a previous: the song from before is not the one meant any longer. Only the pause
// was told, and a song skipped while the connection was down stayed one to take back (the
// second review of 2026-12-12). Not a play: that asks for the music, as the taking back does.
// Whether a command of the player's own is for their music to stop: a pause, or the one button
// pressed while it plays (`playing`: on whichever player the command goes to). The others ask
// for music.
constexpr bool stops(Command command, bool playing) noexcept {
    return command == Command::pause || (command == Command::toggle && playing);
}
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
