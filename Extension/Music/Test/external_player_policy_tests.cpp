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
    {
        // The one button for the game's own device: what it comes to is decided once, from one
        // look at the device, and what the player is taken to have asked is asked of that same
        // command (the fourth review of 2026-12-12: they were each read off the device, and a
        // change of its state between the two made them differ). As external_player.cpp's send
        // has it: `seen` is the device's state at that one look, `later` what it has become by
        // the time the command is sent, which nothing asks any more.
        const auto device = policy::route(false, false, true);
        for (const bool seen : {false, true})
            for (const bool later : {false, true}) {
                const auto told = policy::resolved(device, Command::toggle, seen);
                check(told == (seen ? Command::pause : Command::play), "the device is told a pause when it was playing at that look, a play when it was not");
                check(policy::stops(told, later) == (told == Command::pause), "and the player is taken to have asked what the device is told, whatever its state has become");
            }
        check(policy::resolved(device, Command::toggle, false) == Command::play && !policy::stops(Command::play, true), "paused at the look, playing by the time it is sent: a play, and music asked for");
        check(policy::resolved(device, Command::toggle, true) == Command::pause && policy::stops(Command::pause, false), "playing at the look, stopped by the time it is sent: a pause, and music stopped");
        // The other players are given the one button as it is, and every other command goes as
        // it was asked, wherever it goes.
        for (const auto to : {policy::route(true, false, false), policy::route(false, false, false), policy::route(false, true, true)})
            check(policy::resolved(to, Command::toggle, true) == Command::toggle && policy::resolved(to, Command::toggle, false) == Command::toggle, "YouTube Music and Windows' player: the one button, theirs to decide");
        for (const auto command : {Command::play, Command::pause, Command::next, Command::previous})
            for (const auto to : {device, policy::route(true, false, false), policy::route(false, false, false)})
                check(policy::resolved(to, command, true) == command && policy::resolved(to, command, false) == command, "any other command: as it was asked");
    }
    {
        // The game's own music plays again after it paused the player's music by itself: asked
        // to play again only when it is still the music it paused, and no playlist of the game's
        // own is about to start (the fourth review of 2026-12-12).
        check(policy::resumes(5, 5, false), "nothing asked of it since the game paused it: asked to play again, as before");
        check(!policy::resumes(6, 5, false), "the player asked something else of it meanwhile (a pause, a skip, a pick): theirs as they left it");
        check(!policy::resumes(5, 5, true), "a playlist of the game's own is held to be started: that start is what plays");
        check(!policy::resumes(6, 5, true), "both: not asked either");
    }

    {
        // The player pauses the game's music while a speaker in the world goes on taking
        // Spotify's sound: the station's own song has stopped, and Spotify is paused for it
        // (reported 2026-12-12: the game went quiet and Spotify played on).
        check(!policy::own_stopped(0, 60'000, false) && !policy::own_stopped(policy::asked_within_ms - 1, 60'000, false), "the station's own song is asked for: it has not stopped");
        check(policy::own_stopped(policy::asked_within_ms, 60'000, false) && policy::own_stopped(30'000, 60'000, false), "not asked for in that long, after playing: it has stopped, however long ago");
        check(!policy::own_stopped(5'000, 60'000, true), "its sound file was begun since (the next song, being loaded): it has not stopped");
        check(!policy::own_stopped(1'900, 200, false) && !policy::own_stopped(1'900, policy::own_ran_ms - 1, false), "asked for no longer than a moment before (a station gone to): not a pause of the player's");
        check(policy::own_stopped(1'900, policy::own_ran_ms, false), "asked for that long before: one");
        // (As music_inject.cpp's tick reads them: the song's sound taken again is not stopped at
        // once, and a pause comes that long after the last of it.)
        for (std::uint64_t at = 0; at <= 5'000; at += 50) {
            const std::uint64_t last = 10'000, began = 4'000, now = last + at;
            check(policy::own_stopped(now - last, last - began, false) == (at >= policy::asked_within_ms), "a song that played for six seconds: stopped that long after its last sound, and from then on");
        }
    }

    if (failures == 0) std::printf("external_player_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
