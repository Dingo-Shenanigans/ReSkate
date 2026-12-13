#pragma once
#include "Extension/Music/external_player.h"
#include <atomic>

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
// Whether the game, as its music plays again after it paused the player's music by itself
// (music_inject.cpp; when it does is music_inject_policy.h's), asks for that music to play
// again. Only the music it paused, as the
// player had it then: their selection is still the one there was when the game paused it
// (`paused_for`). When they have asked anything of it since (a pause, a skip, a pick, a station
// left), it is theirs as they left it: a pause made while the game had it paused was played
// over. Nor while a playlist is to be started for them in Spotify's app, the game's device
// having been given up on (`start_to_come`: the station's first try is yet to be made,
// spotify_station.h's taking_over, or the playlist it asked for is on its way, spotify_web.h's
// start_kept): that start is what plays, and a play asked first would be of whatever song the
// app had. (The fourth review of 2026-12-12.)
// Nor music the player had stopped themselves (`stopped`: external_player.h's
// paused_by_player, as it was when the game paused the music, or as it is now). The game's
// pause found it stopped already, and playing it again is not putting it back as it was: a
// pause made just before the game's own was played over, and so was one made during an
// earlier pause of the game's, at the next. (The fifth review of 2026-12-13.)
constexpr bool resumes(std::uint64_t selection, std::uint64_t paused_for, bool start_to_come, bool stopped) noexcept {
    return selection == paused_for && !start_to_come && !stopped;
}
// Whether the player has stopped their music themselves (external_player.h's
// paused_by_player), and what ends that. They stop it through the game (`asked`, with stops
// above), and ask for it again through the game, which is known as it is asked. Or they play
// it again from Spotify's own app, which the game is not told of: its own Spotify device then
// plays again, and that is what is gone by. The device has stopped since they asked (it said
// so, or was still when they asked) and after that says that it plays, or gives sound.
//
// Not sound by itself, nor the device saying that it plays. A pause takes a moment to reach
// the device (it is put in line for it, SpotifyHelper/src/lib.rs), and the song they asked to
// stop goes on meanwhile; so does music the game asked the device for just before, or
// decided to ask for before their pause and asked just after (`device_asked`), which is why
// a device asked for music is neither still nor one that has stopped since, until it says
// that it has stopped. A song's first second of sound ended the stop, whenever it came: one
// that came after their pause was asked and before the device acted on it left music they
// had paused to be played again at the game's next pause (the sixth review of 2026-12-13).
//
// What is left of that: a stop and a start of the device's, both from before their pause
// reached it and both said after it was asked, are taken for their playing it again; so is a
// start asked from another device that the game's had not said, nor given sound for, when
// they paused. And a pause asked of a device that was asked for music and never played is not
// one it says it has acted on: playing it from Spotify's app is then not seen, until they ask
// anything of their music through the game.
//
// One value, changed in one step: said from any thread, the device's sound thread among
// them, and nothing waits.
class OwnStop {
public:
    // The player asked something of their music through the game: for it to stop, or not.
    void asked(bool stops) noexcept {
        change([stops](unsigned was) { return (was & still) | (stops ? stopped_now | ((was & still) != 0 ? since : 0u) : 0u); });
    }
    // The game's own device was asked for music (by the player or by the game).
    void device_asked() noexcept {
        change([](unsigned was) { return was & ~(still | since); });
    }
    // It said whether it plays.
    void device_said(bool plays) noexcept {
        if (plays) return device_sound();
        change([](unsigned was) { return was | still | ((was & stopped_now) != 0 ? since : 0u); });
    }
    // It gave sound.
    void device_sound() noexcept {
        change([](unsigned was) { return (was & stopped_now) != 0 && (was & since) != 0 ? 0u : was & ~still; });
    }
    bool stopped() const noexcept { return (state_.load(std::memory_order_acquire) & stopped_now) != 0; }

private:
    // The player has stopped their music; the device has stopped since they asked, with no
    // music asked of it after that; and the device is still: the last it said was that it
    // does not play, with no sound given and no music asked of it since (as it is before it
    // has ever played).
    static constexpr unsigned stopped_now = 1, since = 2, still = 4;
    template <class Next> void change(Next&& next) noexcept {
        auto was = state_.load(std::memory_order_acquire);
        for (;;) {
            const unsigned to = next(was);
            if (to == was || state_.compare_exchange_weak(was, to, std::memory_order_acq_rel, std::memory_order_acquire)) return;
        }
    }
    std::atomic<unsigned> state_{still};
};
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
