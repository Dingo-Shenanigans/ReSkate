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

    if (failures == 0) std::printf("spotify_device_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
