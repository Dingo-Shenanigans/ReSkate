#include "Extension/Music/spotify_device_policy.h"
#include <cstdio>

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

    if (failures == 0) std::printf("spotify_device_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
