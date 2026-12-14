#include "Extension/Music/external_player_policy.h"
#include "Extension/Music/spotify_device_policy.h"
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace policy = dingosdk::external_player::policy;
using dingosdk::external_player::Command;
using policy::Route;

namespace {
// The game's own Spotify device with the player's music on it, as far as whether they have
// stopped that music goes: what the player asks through the game (external_player.cpp's send),
// what the device is asked, says and gives (spotify_device.cpp's ask, told and sound), and the
// game's own music pausing and playing again (music_inject.cpp's tick). `asked`: every line
// asked of the device, in order. `played`: how often a song reached its first second of sound
// (song_plays), which says that Spotify gives the account its keys and nothing else.
struct Device {
    static constexpr std::uint64_t rate = 44'100;
    policy::OwnStop stop;
    std::vector<std::string> asked;
    std::uint64_t sounded{};
    int played{};
    bool paused_stopped{};

    void ask(const std::string& line) {
        if (dingosdk::spotify_device::policy::asks_for_music(line)) stop.device_asked();
        asked.push_back(line);
    }
    // The player's own: said, then asked of the device.
    void players(Command command) {
        stop.asked(policy::stops(command, false));
        ask(command == Command::pause ? "pause" : command == Command::next ? "next" : "play");
    }
    // A song begins on it (its TRACK), it says whether it plays (its STATE), and gives blocks
    // of sound, 256 frames each.
    void track() { sounded = 0; }
    void says(bool plays) { stop.device_said(plays); }
    void blocks(int count) {
        for (int block = 0; block < count; ++block) {
            stop.device_sound();
            if (sounded < rate && sounded + 256 >= rate) ++played;
            sounded += 256;
        }
    }
    // The game's music pauses and plays again, with nothing else asked meanwhile.
    void game_pauses_and_plays() {
        paused_stopped = stop.stopped();
        ask("pause");
        if (policy::resumes(1, 1, false, paused_stopped || stop.stopped())) ask("play");
    }
    // A song a moment short of its first second: 172 blocks, 44'032 of its 44'100 frames.
    void nearly_a_second() {
        ask("load spotify:playlist:q");
        track();
        says(true);
        blocks(172);
    }
};
} // namespace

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
        // own is about to start (the fourth review of 2026-12-12). Nor music the player had
        // stopped themselves, before the game paused it or since (the fifth, 2026-12-13).
        check(policy::resumes(5, 5, false, false), "nothing asked of it since the game paused it: asked to play again, as before");
        check(!policy::resumes(6, 5, false, false), "the player asked something else of it meanwhile (a pause, a skip, a pick): theirs as they left it");
        check(!policy::resumes(5, 5, true, false), "a playlist of the game's own is on its way: that start is what plays");
        check(!policy::resumes(5, 5, false, true), "music the player had stopped themselves: not played again for them");
        check(!policy::resumes(6, 5, true, true) && !policy::resumes(6, 5, true, false) && !policy::resumes(6, 5, false, true) && !policy::resumes(5, 5, true, true), "any two, or all three: not asked either");
    }

    {
        // The sixth review of 2026-12-13. The player's pause of their music lasts until they
        // ask for music through the game, or play it again from Spotify's own app: the device
        // then plays again after having stopped. The song they asked to stop reaching its
        // first second of sound says nothing of that, whichever side of their pause the block
        // that does it falls on.
        const std::vector<std::string> pauses{"load spotify:playlist:q", "pause", "pause"}, pauses_play{"load spotify:playlist:q", "pause", "pause", "play"};
        {
            // The last block of the first second, then their pause.
            Device device;
            device.nearly_a_second();
            device.blocks(1);
            device.players(Command::pause);
            device.says(false);
            device.game_pauses_and_plays();
            check(device.played == 1 && device.stop.stopped() && device.asked == pauses, "the first second ends, then their pause: kept through the game's pause, and no play asked");
        }
        {
            // Their pause, then that block, the pause not having reached the device yet.
            Device device;
            device.nearly_a_second();
            device.players(Command::pause);
            device.blocks(1);
            check(device.played == 1 && device.stop.stopped(), "the first second ends after their pause was asked: the song plays for its account, and is still one they stopped");
            device.says(false);
            device.game_pauses_and_plays();
            check(device.stop.stopped() && device.asked == pauses, "kept through the game's pause, and no play asked");
            device.game_pauses_and_plays();
            check(device.stop.stopped() && device.asked.size() == 4 && device.asked.back() == "pause", "nor at the game's next");
        }
        {
            // The same with the game's pause coming before the device says it has stopped,
            // and with more of the song given before it does.
            Device device;
            device.nearly_a_second();
            device.players(Command::pause);
            device.blocks(40);
            device.game_pauses_and_plays();
            device.says(false);
            check(device.stop.stopped() && device.asked == pauses, "however much sound comes before the device stops: still stopped by them");
        }
        {
            // And they do play it again from Spotify's own app: the device, having stopped,
            // says that it plays, and gives sound. Either is their music playing.
            Device said;
            said.nearly_a_second();
            said.players(Command::pause);
            said.blocks(1);
            said.says(false);
            said.says(true);
            check(!said.stop.stopped(), "stopped, then said to play again: their music plays");
            said.game_pauses_and_plays();
            check(said.asked == pauses_play, "and the game plays it again after its own pause");
            Device gave;
            gave.nearly_a_second();
            gave.players(Command::pause);
            gave.blocks(1);
            gave.says(false);
            check(gave.stop.stopped(), "stopped: theirs to play again");
            gave.blocks(1);
            check(!gave.stop.stopped(), "sound after it had stopped: their music plays");
            gave.game_pauses_and_plays();
            check(gave.asked == pauses_play, "and the game plays it again after its own pause");
            // (Paused half a second in and played again from the app: the first second is
            // reached by a song that plays, as before.)
            Device half;
            half.ask("load spotify:playlist:q");
            half.track();
            half.says(true);
            half.blocks(86);
            half.players(Command::pause);
            half.says(false);
            check(half.stop.stopped() && half.played == 0, "paused half a second in");
            half.says(true);
            half.blocks(87);
            check(!half.stop.stopped() && half.played == 1, "played again from the app: their music plays, and the song reaches its first second");
            // (And the next song the app goes to, after the pause.)
            Device next;
            next.nearly_a_second();
            next.players(Command::pause);
            next.says(false);
            next.track();
            next.says(true);
            next.blocks(173);
            check(!next.stop.stopped() && next.played == 1, "another song started from the app after the pause: their music plays");
        }
        {
            // What the device says late is of before their pause: that it plays, said after
            // the pause was asked and before the device stopped, is the song they asked to stop.
            Device device;
            device.nearly_a_second();
            device.players(Command::pause);
            device.says(true);
            device.blocks(3);
            check(device.stop.stopped(), "said to play, and sound, before it has stopped: still stopped by them");
            device.says(false);
            device.game_pauses_and_plays();
            check(device.stop.stopped() && device.asked == pauses, "and kept through the game's pause");
        }
        {
            // A play asked just before their pause, of a device that had stopped: its sound
            // comes after the pause was asked, and is not their playing it again.
            Device device;
            device.nearly_a_second();
            device.blocks(1);
            device.ask("pause"); // (the game's own, its music paused)
            device.says(false);
            device.ask("play"); // (and playing again)
            device.players(Command::pause);
            device.says(true);
            device.blocks(2);
            check(device.stop.stopped(), "the game's play, then their pause, then the device plays for a moment: still stopped by them");
            device.says(false);
            device.game_pauses_and_plays();
            check(device.stop.stopped() && device.asked.back() == "pause", "and kept through the game's next pause");
            // (The game's play decided before their pause and asked just after it, the device
            // having been still: the tick had found nothing stopped, and asks a moment later.)
            Device late;
            late.nearly_a_second();
            late.blocks(1);
            late.ask("pause"); // (the game's own)
            late.says(false);
            late.players(Command::pause);
            late.ask("play"); // (the game's, decided before their pause was said)
            late.says(true);
            late.blocks(2);
            check(late.stop.stopped(), "their pause, then the game's play asked a moment after it: the device playing for it is not their playing it again");
            late.says(false);
            late.game_pauses_and_plays();
            check(late.stop.stopped() && late.asked.back() == "pause", "and kept through the game's next pause");
            late.says(true);
            check(!late.stop.stopped(), "played again from the app after that: their music plays");
            // (The same for a play of their own, pressed just before the pause.)
            Device own;
            own.says(false);
            own.players(Command::play);
            own.players(Command::pause);
            own.says(true);
            own.blocks(2);
            own.says(false);
            check(own.stop.stopped(), "their play, then their pause, the device playing for a moment between: stopped");
            own.says(true);
            check(!own.stop.stopped(), "and played again from the app after that: their music plays");
        }
        {
            // Paused by them while the device was still: it had stopped already (the game's
            // own pause), or has never played. Its playing after that is theirs, from the app.
            Device still;
            still.nearly_a_second();
            still.blocks(1);
            still.ask("pause"); // (the game's own)
            still.says(false);
            still.players(Command::pause);
            check(still.stop.stopped(), "paused by them during the game's pause");
            still.says(true);
            check(!still.stop.stopped(), "played again from the app, with nothing more said by the device between: their music plays");
            Device never;
            never.stop.asked(true); // (asked of another player: the device is not on)
            check(never.stop.stopped(), "paused by them with the device never having played");
            never.track();
            never.says(true);
            never.blocks(173);
            check(!never.stop.stopped() && never.played == 1, "then a song started on it from the app: their music plays");
        }
        {
            // What they ask through the game is known as it is asked, as before.
            policy::OwnStop stop;
            check(!stop.stopped(), "nothing asked: not stopped");
            stop.asked(true);
            check(stop.stopped(), "a pause: stopped");
            stop.asked(true);
            check(stop.stopped(), "another: still");
            stop.asked(false);
            check(!stop.stopped(), "music asked for: not stopped");
            stop.device_said(false);
            stop.device_said(true);
            stop.device_sound();
            stop.device_asked();
            check(!stop.stopped(), "whatever the device says or gives then: not stopped by them");
            stop.asked(true);
            stop.device_said(false);
            stop.asked(false);
            stop.asked(true);
            stop.device_said(true);
            check(!stop.stopped(), "stopped, asked for, and stopped again with the device still: its playing after that is theirs");
        }
    }

    if (failures == 0) std::printf("external_player_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
