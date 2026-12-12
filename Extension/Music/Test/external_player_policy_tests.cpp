#include "Extension/Music/external_player_policy.h"
#include <cstdio>

namespace policy = dingosdk::external_player::policy;
using dingosdk::external_player::Command;
using policy::Route;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    {
        // Where a command goes.
        check(policy::route(true, false, true) == Route::youtube && policy::route(true, true, false) == Route::youtube, "YouTube Music is on: to it, whatever else");
        check(policy::route(false, false, true) == Route::device, "an account is on the game's Spotify device: to the device");
        check(policy::route(false, false, false) == Route::windows, "none is (its connection dropped, or it is off): to Windows' player");
        check(policy::route(false, true, true) == Route::windows && policy::route(false, true, false) == Route::windows, "another application's music was chosen: to Windows' player");
    }
    {
        // The game's Spotify device has lost its connection, and the player goes on from the
        // game: the command goes to Windows' player, and the device is told, so that it does not
        // take back the song from before once it is on again. A next or a previous was not told
        // (the second review of 2026-12-12), and the song before it stayed one to take back.
        const auto away = policy::route(false, false, false);
        check(policy::lets_device_go(away, Command::pause, true) && policy::lets_device_go(away, Command::pause, false), "a pause: told, as before");
        check(policy::lets_device_go(away, Command::next, true) && policy::lets_device_go(away, Command::next, false), "a next: told");
        check(policy::lets_device_go(away, Command::previous, true) && policy::lets_device_go(away, Command::previous, false), "a previous: told");
        check(policy::lets_device_go(away, Command::toggle, true), "the one button pressed while Windows' player plays, which pauses it: told, as before");
        check(!policy::lets_device_go(away, Command::toggle, false), "pressed while it does not play, which is a play: not told");
        check(!policy::lets_device_go(away, Command::play, true) && !policy::lets_device_go(away, Command::play, false), "a play asks for the music, as the taking back does: not told");
        // Where the command does not leave the device, nothing is told beside it: the device
        // has the command itself, and lets go for it there (SpotifyHelper/src/lib.rs).
        for (const auto command : {Command::play, Command::pause, Command::toggle, Command::next, Command::previous}) {
            check(!policy::lets_device_go(policy::route(false, false, true), command, true), "an account is on the device: the command is its own");
            check(!policy::lets_device_go(policy::route(true, false, false), command, true), "YouTube Music: none of the device's");
        }
    }

    {
        // Whether a command of the player's is for their music to stop (the third review of
        // 2026-12-12: what the game starts by itself is not started for music they stopped).
        check(policy::stops(Command::pause, true) && policy::stops(Command::pause, false), "a pause: stopped, whatever was playing");
        check(policy::stops(Command::toggle, true) && !policy::stops(Command::toggle, false), "the one button: stopped when it was playing, asked for when it was not");
        for (const auto command : {Command::play, Command::next, Command::previous})
            check(!policy::stops(command, true) && !policy::stops(command, false), "a play or a skip: music asked for");
    }

    if (failures == 0) std::printf("external_player_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
