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

    if (failures == 0) std::printf("spotify_station_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
