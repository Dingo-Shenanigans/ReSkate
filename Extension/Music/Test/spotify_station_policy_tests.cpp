#include "Extension/Music/spotify_station_policy.h"
#include <cstdio>

namespace policy = dingosdk::spotify_station::policy;
using policy::OnEntry;
using policy::Picked;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    // A row picked in a playlist whose station was not on: the game asks for the row, then the
    // station comes on a moment later. Spotify was started at the row's track; nothing more.
    check(policy::on_entry(true, Picked::started, true, false) == OnEntry::leave, "a playlist's station after its row was picked, on the device: left as the row started it, not the radio");
    check(policy::on_entry(true, Picked::started, true, true) == OnEntry::leave, "the same as the first station of the session");
    check(policy::on_entry(true, Picked::started, false, true) == OnEntry::leave, "and without the device: Spotify's app is not asked to play over it");

    // A row that started nothing (a playlist's "Play <name>"): its playlist is started.
    check(policy::on_entry(true, Picked::none, true, false) == OnEntry::start_playlist, "a playlist's station after its \"Play\" row: its playlist");
    check(policy::on_entry(true, Picked::none, false, true) == OnEntry::start_playlist, "the same without the device");
    // The row of the song Spotify is on: it is played from where it is.
    check(policy::on_entry(true, Picked::current, true, false) == OnEntry::play, "a playlist's station after the row of the song Spotify is on: played where it is");
    check(policy::on_entry(true, Picked::current, false, true) == OnEntry::play, "the same without the device");

    // How long a pick counts.
    check(policy::lately(Picked::started, 200) == Picked::started, "a row picked a moment ago counts");
    check(policy::lately(Picked::started, policy::picked_lately_ms) == Picked::started, "up to the end of the moment a row is taken to cause");
    check(policy::lately(Picked::started, policy::picked_lately_ms + 1) == Picked::none, "and not after it");
    check(policy::on_entry(true, policy::lately(Picked::started, 60000), true, false) == OnEntry::start_playlist, "a playlist's station with no row picked lately: its playlist");

    // The plain station (no playlist), as before, whatever was picked.
    check(policy::on_entry(false, Picked::started, true, false) == OnEntry::start_radio, "the plain station on the device: the radio");
    check(policy::on_entry(false, Picked::none, true, true) == OnEntry::start_radio, "whenever it comes on");
    check(policy::on_entry(false, Picked::none, false, true) == OnEntry::play, "the plain station without the device, as the first: the player is asked to play");
    check(policy::on_entry(false, Picked::none, false, false) == OnEntry::nothing, "and when another station was on before: nothing");

    // The device was given up on while a station was on: the Spotify app takes over.
    {
        using policy::Playlist;
        using policy::TakeOver;
        int asked{};
        const auto has = [&] { ++asked; return Playlist::started; };
        const auto has_none = [&] { ++asked; return Playlist::none; };
        const auto cancelled = [&] { ++asked; return Playlist::cancelled; };
        // (Whether the player's music is one to start again: the third review of 2026-12-12.)
        check(policy::wanted(4, 4, false), "as the player left it when the device stopped, and not stopped by them: wanted");
        check(!policy::wanted(5, 4, false), "they have asked something else since: not");
        check(!policy::wanted(4, 4, true), "they had stopped it just before the device was given up on: not, though the selection is the same");
        check(policy::take_over(policy::wanted(4, 4, true), false, false, 0, has) == TakeOver::let_go && policy::take_over(policy::wanted(4, 4, true), false, false, 1, has) == TakeOver::let_go && asked == 0,
            "and neither the playlist nor the app's Play is asked for over that pause");
        check(policy::take_over(policy::wanted(4, 4, false), false, false, 0, has_none) == TakeOver::play && asked == 1, "music wanted and no playlist to start again: the app is asked to play");
        asked = 0;
        check(policy::take_over(true, false, true, 0, has) == TakeOver::heard && asked == 0, "the app's sound is coming: nothing is started over it");
        check(policy::take_over(true, false, false, 0, has) == TakeOver::playlist && asked == 1, "the first try: the playlist the device stopped over is started in the app");
        check(policy::take_over(true, false, false, 0, has_none) == TakeOver::play && asked == 2, "with no playlist to start: the app is asked to play what it has");
        check(policy::take_over(true, false, false, 1, has) == TakeOver::play && asked == 2, "a later try: the app is asked to play, and the playlist is not begun over");
        check(policy::take_over(true, false, false, 2, has) == TakeOver::play && asked == 2, "and the one after");
        check(policy::take_over(true, false, true, 2, has) == TakeOver::heard && asked == 2, "until its sound comes");
        // The player has asked something else of their music since the device stopped (the review,
        // 2026-12-12): a pause between two tries is not played over, nor a playlist started over
        // what they picked since.
        check(policy::take_over(false, false, false, 0, has) == TakeOver::let_go && asked == 2, "picked, paused, skipped or left before the first try: no playlist is started");
        check(policy::take_over(false, false, false, 1, has) == TakeOver::let_go && policy::take_over(false, false, false, 2, has) == TakeOver::let_go && asked == 2, "or between two tries: the app is not asked to play");
        check(policy::take_over(false, false, true, 1, has) == TakeOver::let_go && policy::take_over(false, true, false, 0, has) == TakeOver::let_go, "whatever is heard, or held");
        // (The second review, the same day.) The playlist's start says so itself when the player
        // asked something else in the moment between: that is not "none to start", and the app
        // is not asked to play over it.
        check(policy::take_over(true, false, false, 0, cancelled) == TakeOver::let_go && asked == 3, "cancelled as the playlist was asked for: nothing, and no more tries");
        // And nothing is started while the game has the music paused by itself: looked at again later.
        check(policy::take_over(true, true, false, 0, has) == TakeOver::wait && policy::take_over(true, true, false, 1, has) == TakeOver::wait && asked == 3, "the game's music paused: no playlist, and the app is not asked to play");
        check(policy::take_over(true, true, true, 0, has) == TakeOver::wait && asked == 3, "whatever is heard meanwhile: the try waits");
    }
    {
        // Whether the app's sound is coming is told by what has come of it since the last look.
        const float quiet[8]{}, loud[8]{0.0f, 0.0f, 0.0f, -0.2f, 0.0f, 0.0f, 0.0f, 0.0f}, faint[4]{policy::heard_level, -policy::heard_level, 0.0f, 0.0f};
        check(policy::sound_comes(loud, 4), "new frames with sound in them: it comes");
        check(!policy::sound_comes(quiet, 4), "new frames of silence: it does not");
        check(!policy::sound_comes(loud, 0), "none new: it does not, however loud the last that came was");
        check(!policy::sound_comes(loud, 1) && policy::sound_comes(loud, 2), "only the new frames are looked at");
        check(!policy::sound_comes(faint, 2), "nothing louder than the level counted as heard");
        check(policy::take_over_after_ms + (policy::most_take_overs - 1) * policy::take_over_again_ms < policy::picked_for_device_ms, "the tries are over while the pick still counts as the one stopped over");
    }

    if (failures == 0) std::printf("spotify_station_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
