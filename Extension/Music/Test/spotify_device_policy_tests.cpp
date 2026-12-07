#include "Extension/Music/spotify_device_policy.h"
#include <cstdio>
#include <string_view>

namespace policy = dingosdk::spotify_device::policy;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    // The line as librespot's log reaches spotify_device.cpp (SpotifyHelper/src/lib.rs's Log).
    check(policy::key_refused("ERROR: error audio key 0 1"), "a refused key (code 1) is seen");
    check(!policy::key_refused("ERROR: error audio key 0 2"), "Spotify asking for fewer requests (code 2) is not a refusal");
    check(!policy::key_refused("ERROR: error audio key 0 10"), "another code that starts with 1 is not a refusal");
    check(!policy::key_refused("WARN: Unable to load key, continuing without decryption: Service unavailable { audio key error }"),
          "the warning after it is not counted a second time");
    check(!policy::key_refused("ERROR: Skipping to next track, unable to load track <spotify:track:x>: ()"),
          "a skip for another reason is not a refusal");
    check(!policy::key_refused(""), "an empty line is not a refusal");

    {
        policy::Refusals refusals;
        check(!refusals.refused() && !refusals.refused(), "one or two refused songs are not given up on");
        check(refusals.refused(), "the third refused song in a row gives up");
        check(!refusals.refused(), "giving up is said once, not again for each song after");
    }
    {
        policy::Refusals refusals;
        refusals.refused();
        refusals.refused();
        refusals.played();
        check(!refusals.refused() && !refusals.refused(), "a song that plays starts the count again");
        check(refusals.refused(), "three in a row after it still give up");
    }
    {
        // One account handed over to another, as the device tells the game (SpotifyHelper/src/lib.rs):
        // account A is refused twice and goes; account B comes on and is refused once. B is not
        // given up on; three in a row of B's own still are.
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        check(!refusals.heard("CONNECTED", "account-a"), "A comes on");
        check(!refusals.heard("LOG", refused) && !refusals.heard("LOG", refused), "A is refused twice: not given up on yet");
        check(!refusals.heard("DISCONNECTED", ""), "A goes");
        check(!refusals.heard("CONNECTED", "account-b"), "B comes on");
        check(!refusals.heard("LOG", refused), "B's first refusal is not counted with A's: B stays on");
        check(!refusals.heard("LOG", refused), "nor B's second");
        check(refusals.heard("LOG", refused), "B's third in a row gives up");
    }
    {
        // The same without the DISCONNECTED in between (another account handed over in Spotify's app
        // while one is on: the device takes the new one up straight away).
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        refusals.heard("LOG", refused);
        refusals.heard("LOG", refused);
        check(!refusals.heard("CONNECTED", "account-b") && !refusals.heard("LOG", refused), "a new session alone starts the count again");
    }
    {
        // The lines that are not a refusal count for nothing; a song that loads starts it again.
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        refusals.heard("LOG", refused);
        refusals.heard("LOG", "WARN: Unable to load key, continuing without decryption: Service unavailable { audio key error }");
        refusals.heard("STATE", "playing");
        refusals.heard("LOG", refused);
        check(refusals.in_a_row == 2, "only the refusals are counted");
        refusals.heard("TRACK", "spotify:track:x");
        check(!refusals.heard("LOG", refused) && !refusals.heard("LOG", refused) && refusals.heard("LOG", refused), "a song that loads starts the count again");
    }
    {
        // The song librespot is loading, from its log.
        check(policy::loading_uri("INFO: Loading <Song <B-side>> with Spotify URI <spotify:track:a>") == "spotify:track:a", "the song being loaded");
        check(policy::loading_uri("ERROR: error audio key 0 1").empty(), "not a song being loaded");
        check(policy::loading_uri("INFO: Loading <x> with Spotify URI <spotify:track:a").empty(), "cut short: not read");
    }
    {
        // One song refused on the first try and on both of the device's retries (SpotifyHelper's
        // `retry`): one refused song, and the pairing is kept (the review, 2026-12-07).
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        bool gave_up = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
            gave_up = refusals.heard("LOG", refused) || gave_up;
            refusals.heard("LOG", "WARN: Unable to load key, continuing without decryption: Service unavailable { audio key error }");
        }
        check(!gave_up && refusals.in_a_row == 1, "one song refused three times keeps the pairing");
        // A refused song skipped to the next, refused too, then the first asked for again: two songs.
        refusals.heard("LOG", "INFO: Loading <B> with Spotify URI <spotify:track:b>");
        check(!refusals.heard("LOG", refused), "a second song refused: not given up on yet");
        refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        check(!refusals.heard("LOG", refused) && refusals.in_a_row == 2, "the first asked for again: still two songs");
        refusals.heard("LOG", "INFO: Loading <C> with Spotify URI <spotify:track:c>");
        check(refusals.heard("LOG", refused), "a third song refused gives up");
    }
    {
        // Three different songs refused in a row still give up; a song that plays starts again, its
        // songs too.
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        const auto refuse = [&](std::string_view uri) {
            refusals.heard("LOG", "INFO: Loading <song> with Spotify URI <" + std::string(uri) + ">");
            return refusals.heard("LOG", refused);
        };
        check(!refuse("spotify:track:a") && !refuse("spotify:track:b") && refuse("spotify:track:c"), "three different songs refused in a row give up");
        policy::Refusals again;
        again.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        again.heard("LOG", refused);
        again.heard("TRACK", "spotify:track:x");
        again.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        again.heard("LOG", refused);
        check(again.in_a_row == 1, "after a song plays, a song refused before counts again");
    }
    {
        // Once for each pick: the player picks song A, refused on the first try and both retries,
        // then picks A again, and again; each pick of it refused counts, and the third gives up.
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        constexpr std::string_view pick_a = "load spotify:playlist:p spotify:track:a";
        const auto tries = [&](int attempts) {
            bool gave_up = false;
            for (int attempt = 0; attempt < attempts; ++attempt) {
                refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
                gave_up = refusals.heard("LOG", refused) || gave_up;
            }
            return gave_up;
        };
        refusals.picked(pick_a, 10.0);
        check(!tries(3) && refusals.in_a_row == 1, "a pick of A, refused with both retries: one");
        refusals.picked(pick_a, 30.0);
        check(!tries(3) && refusals.in_a_row == 2, "A picked again and refused: two");
        refusals.picked(pick_a, 50.0);
        check(tries(1), "A picked a third time and refused: given up on");
    }
    {
        // The game asking for the same pick twice at once is one pick; a different pick at once is
        // another.
        policy::Refusals refusals;
        constexpr std::string_view refused = "ERROR: error audio key 0 1";
        refusals.picked("load spotify:playlist:p spotify:track:a", 10.0);
        refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        refusals.heard("LOG", refused);
        refusals.picked("load spotify:playlist:p spotify:track:a", 11.0);
        refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        refusals.heard("LOG", refused);
        check(refusals.in_a_row == 1, "the same pick asked twice within 2 s: one");
        refusals.picked("tracks 0 spotify:track:a spotify:track:b", 11.5);
        refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        refusals.heard("LOG", refused);
        check(refusals.in_a_row == 2, "another pick of A at once: counted again");
    }

    if (failures == 0) std::printf("spotify_device_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
