#include "Extension/Music/spotify_device_policy.h"
#include <array>
#include <cstdio>
#include <string>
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
    check(policy::key_error("ERROR: error audio key 0 2") == 2 && policy::key_error("ERROR: error audio key 0 10") == 16,
          "the code of a key not given is read (hex)");
    check(policy::key_error("ERROR: error audio key 0 ") == -1 && policy::key_error("ERROR: error audio key 0 1x") == -1 &&
              policy::key_error("INFO: Loading <A> with Spotify URI <spotify:track:a>") == -1,
          "not a key error: -1");

    constexpr std::string_view refused = "ERROR: error audio key 0 1";
    constexpr std::string_view fewer = "ERROR: error audio key 0 2";
    constexpr std::string_view warning = "WARN: Unable to load key, continuing without decryption: Service unavailable { audio key error }";
    // One song's key refused, as the device tells it: librespot's error line, then the song's own
    // NO_KEY from the thread loading it (SpotifyHelper/src/lib.rs's Log), then the warning.
    const auto refuse = [&](policy::Refusals& refusals, std::string_view uri, double at = 0.0) {
        const std::string loading = "INFO: Loading <song> with Spotify URI <" + std::string(uri) + ">";
        bool gave_up = refusals.heard("LOG", loading, {}, at);
        gave_up = refusals.heard("LOG", refused, {}, at) || gave_up;
        gave_up = refusals.heard("NO_KEY", uri, "answered", at) || gave_up;
        return refusals.heard("LOG", warning, {}, at) || gave_up;
    };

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
        // A, B and C loading at once, each refused (the review, 2026-12-07): A starts loading,
        // then B (the next song, loaded ahead of time); both keys are refused, and only then do
        // their loads say so. The song last logged as loading is B, but A's refusal is A's.
        policy::Refusals refusals;
        refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>");
        refusals.heard("LOG", "INFO: Loading <B> with Spotify URI <spotify:track:b>");
        check(!refusals.heard("LOG", refused) && !refusals.heard("LOG", refused), "the two refusals alone name no song");
        check(!refusals.heard("NO_KEY", "spotify:track:a", "answered") && refusals.in_a_row == 1, "A's refusal is counted for A");
        check(!refusals.heard("NO_KEY", "spotify:track:b", "answered") && refusals.in_a_row == 2, "B's for B: two songs, not one");
        refusals.heard("LOG", warning);
        check(refuse(refusals, "spotify:track:c"), "C refused as well: three songs, given up on");
    }
    {
        // A retried: refused on the first try and on both of the device's retries (SpotifyHelper's
        // `retry`), with B loading ahead of time in between; A still counts once.
        policy::Refusals refusals;
        bool gave_up = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            gave_up = refusals.heard("LOG", "INFO: Loading <A> with Spotify URI <spotify:track:a>") || gave_up;
            gave_up = refusals.heard("LOG", "INFO: Loading <B> with Spotify URI <spotify:track:b>") || gave_up;
            gave_up = refusals.heard("LOG", refused) || gave_up;
            gave_up = refusals.heard("NO_KEY", "spotify:track:a", "answered") || gave_up;
            gave_up = refusals.heard("LOG", warning) || gave_up;
        }
        check(!gave_up && refusals.in_a_row == 1, "A retried three times counts once, not against B");
        check(!refuse(refusals, "spotify:track:b") && refusals.in_a_row == 2, "B refused: two songs");
        check(!refuse(refusals, "spotify:track:a") && refusals.in_a_row == 2, "A asked for again: still two songs");
        check(refuse(refusals, "spotify:track:c"), "a third song refused gives up");
    }
    {
        // The review (2026-12-08): A and B already refused. A is retried and refused again (code 1)
        // while C is only asked to wait (code 2), and their NO_KEYs come either way round. Which
        // error is whose is not known, so neither is counted: two songs were refused, not three.
        for (const bool c_first : {true, false}) {
            policy::Refusals refusals;
            refuse(refusals, "spotify:track:a");
            refuse(refusals, "spotify:track:b");
            refusals.heard("LOG", refused); // A's retry
            refusals.heard("LOG", fewer);   // C's
            bool gave_up = false;
            for (const std::string_view song : c_first ? std::array{"spotify:track:c", "spotify:track:a"} : std::array{"spotify:track:a", "spotify:track:c"})
                gave_up = refusals.heard("NO_KEY", song, "answered") || gave_up;
            check(!gave_up && refusals.in_a_row == 2, c_first ? "C only asked to wait, its NO_KEY first: not a third refusal"
                                                              : "the same with A's NO_KEY first: not a third refusal either");
            check(refuse(refusals, "spotify:track:d"), "once all are answered for, a third song refused still gives up");
        }
    }
    {
        // Only codes 2 waiting: none counted. Only codes 1, in either order: each counted.
        policy::Refusals refusals;
        refusals.heard("LOG", fewer);
        refusals.heard("LOG", fewer);
        check(!refusals.heard("NO_KEY", "spotify:track:a", "answered") && !refusals.heard("NO_KEY", "spotify:track:b", "answered") && refusals.in_a_row == 0,
              "songs only asked to wait are not counted");
        refusals.heard("LOG", refused);
        refusals.heard("LOG", refused);
        refusals.heard("NO_KEY", "spotify:track:b", "answered");
        refusals.heard("NO_KEY", "spotify:track:a", "answered");
        check(refusals.in_a_row == 2, "two refusals said the other way round: both counted");
    }
    {
        // Mixed codes: those waiting then, and any that come before they are all answered for, are
        // not counted; after that, counting goes on.
        policy::Refusals refusals;
        refusals.heard("LOG", refused);
        refusals.heard("LOG", fewer);
        refusals.heard("NO_KEY", "spotify:track:a", "answered");
        refusals.heard("LOG", refused); // B's, while C's is still waiting
        refusals.heard("NO_KEY", "spotify:track:b", "answered");
        refusals.heard("NO_KEY", "spotify:track:c", "answered");
        check(refusals.in_a_row == 0 && refusals.keys.empty() && !refusals.keys_unsure, "none of the mixed ones counted, and none left waiting");
        check(!refuse(refusals, "spotify:track:d") && refusals.in_a_row == 1, "then counted again");
    }
    {
        // A key that got no answer (a timeout) is not paired with another song's error, and no error
        // said at all is not counted.
        policy::Refusals refusals;
        refusals.heard("LOG", refused); // A's
        check(!refusals.heard("NO_KEY", "spotify:track:b", "unanswered") && refusals.in_a_row == 0, "B timed out: not counted");
        check(!refusals.heard("NO_KEY", "spotify:track:a", "answered") && refusals.in_a_row == 1, "A's refusal is still A's");
        check(!refusals.heard("NO_KEY", "spotify:track:c", "answered") && refusals.in_a_row == 1, "a key not given with no error said is not counted");
        check(!refusals.heard("NO_KEY", "spotify:track:c") && refusals.in_a_row == 1, "nor one with no reason told");
    }
    {
        // One account handed over to another, as the device tells the game (SpotifyHelper/src/lib.rs):
        // account A is refused twice and goes; account B comes on and is refused once. B is not
        // given up on; three in a row of B's own still are.
        policy::Refusals refusals;
        check(!refusals.heard("CONNECTED", "account-a"), "A comes on");
        check(!refuse(refusals, "spotify:track:a") && !refuse(refusals, "spotify:track:b"), "A is refused twice: not given up on yet");
        check(!refusals.heard("DISCONNECTED", ""), "A goes");
        check(!refusals.heard("CONNECTED", "account-b"), "B comes on");
        check(!refuse(refusals, "spotify:track:c"), "B's first refusal is not counted with A's: B stays on");
        check(!refuse(refusals, "spotify:track:d"), "nor B's second");
        check(refuse(refusals, "spotify:track:e"), "B's third in a row gives up");
    }
    {
        // The same without the DISCONNECTED in between (another account handed over in Spotify's app
        // while one is on: the device takes the new one up straight away).
        policy::Refusals refusals;
        refuse(refusals, "spotify:track:a");
        refuse(refusals, "spotify:track:b");
        check(!refusals.heard("CONNECTED", "account-b") && !refuse(refusals, "spotify:track:c"), "a new session alone starts the count again");
    }
    {
        // A key error from before the session changed is not paired with a song after it.
        policy::Refusals refusals;
        refusals.heard("LOG", refused);
        refusals.heard("CONNECTED", "account-b");
        check(!refusals.heard("NO_KEY", "spotify:track:a", "answered") && refusals.in_a_row == 0, "an error from the last session pairs with nothing");
    }
    {
        // The lines that are not a refusal count for nothing; a song that loads starts it again.
        policy::Refusals refusals;
        refuse(refusals, "spotify:track:a");
        refusals.heard("STATE", "playing");
        refuse(refusals, "spotify:track:b");
        check(refusals.in_a_row == 2, "only the refusals are counted");
        refusals.heard("PLAYED", {});
        check(!refuse(refusals, "spotify:track:a") && !refuse(refusals, "spotify:track:b") && refuse(refusals, "spotify:track:c"),
              "a song that plays starts the count again, its songs too");
    }
    {
        // A song that only loads (the device's TRACK) has not played: one whose key did not come can
        // load, and gives no sound. The count goes on over it.
        policy::Refusals refusals;
        refuse(refusals, "spotify:track:a");
        refuse(refusals, "spotify:track:b");
        refusals.heard("TRACK", "spotify:track:b");
        check(refusals.in_a_row == 2, "a song loaded is not a song played");
        check(refuse(refusals, "spotify:track:c"), "and the third refused gives up");
    }
    {
        // Key errors whose song is never said are not kept for ever.
        policy::Refusals refusals;
        for (std::size_t i = 0; i < policy::most_unpaired_keys; ++i) refusals.heard("LOG", fewer);
        refusals.heard("LOG", refused);
        check(!refusals.heard("NO_KEY", "spotify:track:a", "answered") && refusals.in_a_row == 0,
              "past most_unpaired_keys waiting, one was lost: none is counted");
        check(!refuse(refusals, "spotify:track:b", policy::key_answer_seconds + 1) && refusals.in_a_row == 1,
              "once those waiting are let go of (key_answer_seconds), counting goes on");
    }
    {
        // The review (2026-12-08): the song changes while an answer is on its way. C is asked to wait
        // (code 2), then the song changes before C's NO_KEY comes; B is refused, and C's late NO_KEY
        // comes before B's. Either could be either's: neither is counted. B refused again and D: two.
        for (const bool c_first : {true, false}) {
            policy::Refusals refusals;
            refusals.heard("LOG", fewer, {}, 1.0);                  // C's
            refusals.heard("PLAYED", {}, {}, 1.1);
            check(refusals.in_a_row == 0 && refusals.keys.size() == 1, "the count starts again, C's answer still waited for");
            refusals.heard("LOG", refused, {}, 1.2);                // B's
            bool gave_up = false;
            for (const std::string_view song : c_first ? std::array{"spotify:track:c", "spotify:track:b"} : std::array{"spotify:track:b", "spotify:track:c"})
                gave_up = refusals.heard("NO_KEY", song, "answered", 1.3) || gave_up;
            check(!gave_up && refusals.in_a_row == 0, c_first ? "C's late answer first: neither counted" : "B's first: neither counted either");
            gave_up = refuse(refusals, "spotify:track:b", 4.0) || gave_up; // B's retry
            gave_up = refuse(refusals, "spotify:track:d", 6.0) || gave_up;
            check(!gave_up && refusals.in_a_row == 2, "B and D refused: two songs, the pairing kept");
            check(refuse(refusals, "spotify:track:e", 8.0), "a third song refused still gives up");
        }
    }
    {
        // A song changing with no answers on their way changes nothing about the next ones; an answer
        // whose NO_KEY never comes (its load let go of) holds the ones after it back only a moment.
        policy::Refusals refusals;
        refusals.heard("PLAYED", {}, {}, 1.0);
        check(!refuse(refusals, "spotify:track:a", 1.5) && refusals.in_a_row == 1, "nothing on its way: counted");
        refusals.heard("LOG", refused, {}, 2.0);                    // a load let go of while it waited
        refusals.heard("PLAYED", {}, {}, 2.1);
        check(!refuse(refusals, "spotify:track:b", 3.0) && refusals.in_a_row == 0, "with it waiting: not counted");
        check(!refuse(refusals, "spotify:track:c", 2.0 + policy::key_answer_seconds + 0.5) && refusals.in_a_row == 1,
              "once it is let go of: counted again");
    }
    {
        // Once for each pick: the player picks song A, refused on the first try and both retries,
        // then picks A again, and again; each pick of it refused counts, and the third gives up.
        policy::Refusals refusals;
        constexpr std::string_view pick_a = "load spotify:playlist:p spotify:track:a";
        const auto tries = [&](int attempts) {
            bool gave_up = false;
            for (int attempt = 0; attempt < attempts; ++attempt) gave_up = refuse(refusals, "spotify:track:a") || gave_up;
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
        refusals.picked("load spotify:playlist:p spotify:track:a", 10.0);
        refuse(refusals, "spotify:track:a");
        refusals.picked("load spotify:playlist:p spotify:track:a", 11.0);
        refuse(refusals, "spotify:track:a");
        check(refusals.in_a_row == 1, "the same pick asked twice within 2 s: one");
        refusals.picked("tracks 0 spotify:track:a spotify:track:b", 11.5);
        refuse(refusals, "spotify:track:a");
        check(refusals.in_a_row == 2, "another pick of A at once: counted again");
    }
    {
        // Whether the count is one to keep for the next start (the review, 2026-12-12): three songs
        // refused, each with its own error and answer, is; the same count with an error let go of
        // unanswered on the way is given up on for the run all the same, and not kept.
        policy::Refusals refusals;
        refusals.heard("CONNECTED", "account-a");
        check(!refuse(refusals, "spotify:track:a", 1.0) && !refuse(refusals, "spotify:track:b", 2.0) && refuse(refusals, "spotify:track:c", 3.0) && refusals.sure,
              "three refusals each answered at once: given up on, and sure");
    }
    {
        // The late answer of the review of 2026-12-08: C was only asked to wait (code 2) and its
        // answer is held up past the 5 s; D is refused, and its load let go of before it says so.
        // C's late answer is counted with D's error. With A and B refused before, that gives up:
        // for this run, not the next.
        policy::Refusals refusals;
        refusals.heard("CONNECTED", "account-a");
        refuse(refusals, "spotify:track:a", 1.0);
        refuse(refusals, "spotify:track:b", 2.0);
        check(refusals.sure && refusals.in_a_row == 2, "two refused, each answered: sure so far");
        refusals.heard("LOG", "ERROR: error audio key 0 2", {}, 3.0);
        refusals.heard("LOG", refused, {}, 8.1);
        const bool gave_up = refusals.heard("NO_KEY", "spotify:track:c", "answered", 8.2);
        check(gave_up && !refusals.sure, "a late answer counted with a newer error gives up, and is not sure");
    }
    {
        // An error let go of unanswered makes the count unsure for the rest of the session (its
        // answer may still come, whatever plays meanwhile); errors of two kinds waiting together
        // do until a song plays, and so do more of them waiting than are kept.
        policy::Refusals refusals;
        refusals.heard("CONNECTED", "account-a");
        refusals.heard("LOG", refused, {}, 1.0);
        check(!refuse(refusals, "spotify:track:b", 7.0) && !refusals.sure, "an error unanswered after 5 s: not sure");
        refusals.heard("PLAYED", {}, {}, 8.0);
        check(!refusals.sure && refusals.in_a_row == 0, "a song plays: the count starts again, and is not sure while that answer may still come");
        refusals.heard("CONNECTED", "account-a");
        check(refusals.sure && refusals.in_a_row == 0, "another session: sure again");
        refusals.heard("LOG", refused, {}, 9.0);
        refusals.heard("LOG", "ERROR: error audio key 0 2", {}, 9.1);
        refusals.heard("NO_KEY", "spotify:track:c", "answered", 9.2);
        check(!refusals.sure, "a refusal and an ask to wait together: not sure");
        refusals.heard("NO_KEY", "spotify:track:d", "answered", 9.3);
        refusals.heard("LOG", refused, {}, 10.0);
        refusals.heard("PLAYED", {}, {}, 10.1);
        check(!refusals.sure, "a song plays with an error still waiting, which may go unanswered: not sure yet");
        refusals.heard("NO_KEY", "spotify:track:e", "answered", 10.2);
        refusals.heard("CONNECTED", "account-b");
        check(refusals.sure, "another session, with none waiting: sure again");
        for (int i = 0; i <= static_cast<int>(policy::most_unpaired_keys); ++i) refusals.heard("LOG", refused, {}, 20.0);
        check(!refusals.sure, "more errors waiting than are kept: not sure");
        while (!refusals.keys.empty()) refusals.heard("NO_KEY", "spotify:track:f", "answered", 20.1);
        refusals.heard("PLAYED", {}, {}, 21.0);
        check(!refusals.sure, "nor once the rest are answered and a song plays: the one not kept may still be");
    }
    {
        // The ordering of the second review of 2026-12-12. C is asked to wait (code 2) and its
        // answer is held up. X is asked to wait 5.1 s later, which lets go of C's error, and X's
        // own answer leaves none waiting. A song plays. Then B is picked and refused: C's late
        // answer comes between B's error and B's own answer, and takes B's error. B is refused
        // again when it is asked for again, and D after it: three counted, C, B and D, of which
        // only B and D were refused. Given up on for the run, and not kept for the next.
        policy::Refusals refusals;
        refusals.heard("CONNECTED", "account-a");
        refusals.heard("LOG", fewer, {}, 1.0);
        refusals.heard("LOG", fewer, {}, 6.1);
        check(!refusals.heard("NO_KEY", "spotify:track:x", "answered", 6.2) && refusals.keys.empty() && refusals.in_a_row == 0, "C's error let go of, X's answered: none waiting, none counted");
        refusals.heard("PLAYED", {}, {}, 7.2);
        check(!refusals.sure, "a song plays with none waiting: C's answer may still come, so not sure");
        refusals.picked("load spotify:playlist:p spotify:track:b", 8.0);
        refusals.heard("LOG", refused, {}, 8.1);
        bool gave_up = refusals.heard("NO_KEY", "spotify:track:c", "answered", 8.2);
        gave_up = refusals.heard("NO_KEY", "spotify:track:b", "answered", 8.3) || gave_up;
        check(!gave_up && refusals.in_a_row == 1, "C's late answer is counted with B's error, and B's own finds none");
        gave_up = refuse(refusals, "spotify:track:b", 9.0);
        check(!gave_up && refusals.in_a_row == 2, "B refused again");
        gave_up = refuse(refusals, "spotify:track:d", 10.0);
        check(gave_up && !refusals.sure, "then D: given up on for the run, but the count is not one to keep");
        // The first review's ordering, a song playing before C's error is let go of, as before.
        policy::Refusals before;
        before.heard("CONNECTED", "account-a");
        before.heard("LOG", fewer, {}, 1.0);
        before.heard("PLAYED", {}, {}, 2.0);
        before.heard("LOG", fewer, {}, 6.1);
        before.heard("NO_KEY", "spotify:track:x", "answered", 6.2);
        before.picked("load spotify:playlist:p spotify:track:b", 8.0);
        before.heard("LOG", refused, {}, 8.1);
        before.heard("NO_KEY", "spotify:track:c", "answered", 8.2);
        before.heard("NO_KEY", "spotify:track:b", "answered", 8.3);
        refuse(before, "spotify:track:b", 9.0);
        check(refuse(before, "spotify:track:d", 10.0) && !before.sure, "a song played before the error was let go of: not kept either");
    }
    {
        // What is kept for the next start, and whom it holds off the device.
        using policy::Kept;
        check(policy::kept_line(Kept::Why::keys_refused, "account-a") == "keys-refused account-a" && policy::kept_line(Kept::Why::not_premium, "account-a") == "not-premium",
              "the line kept: refused keys with the account, not Premium without");
        check(policy::kept_line(Kept::Why::keys_refused, "").empty() && policy::kept_line(Kept::Why::none, "account-a").empty(), "refused keys with no account to name are not kept");
        const auto kept = policy::kept_of("keys-refused account-a\r");
        check(kept.why == Kept::Why::keys_refused && kept.account == "account-a", "read back at the next start");
        check(policy::kept_holds_off(kept, "account-a"), "the same account is held off the device");
        check(!policy::kept_holds_off(kept, "account-b") && !policy::kept_holds_off(kept, ""), "another account, or one not named, is not");
        check(policy::kept_of("not-premium\n").why == Kept::Why::not_premium && !policy::kept_holds_off(policy::kept_of("not-premium"), "account-a"),
              "an account that was not Premium holds no one off: its file only keeps Spotify's tile");
        check(policy::kept_of("keys-refused").why == Kept::Why::none && policy::kept_of("keys-refused ").why == Kept::Why::none &&
                  !policy::kept_holds_off(policy::kept_of("keys-refused"), ""),
              "a refusal kept with no account (as first written) holds no one off");
        check(policy::kept_of("").why == Kept::Why::none && policy::kept_of("keys-refusedaccount-a").why == Kept::Why::none && policy::kept_of("something else").why == Kept::Why::none,
              "nor does a line that is not one of these");
        check(policy::kept_of(policy::kept_line(Kept::Why::keys_refused, "an account")).account == "an account", "a name with a space in it is kept whole");
    }

    {
        // Which of the lines the game asks of the device ask it for music (the sixth review of
        // 2026-12-13: a device asked for music may be giving sound a moment later, whatever
        // it last said of itself).
        for (const std::string_view line : {"play", "next", "prev", "transfer", "load spotify:playlist:q", "load spotify:playlist:q spotify:track:a", "tracks 0 spotify:track:a spotify:track:b", "shuffle spotify:user:u:collection"})
            check(policy::asks_for_music(line), "to play, to skip, to bring the playing over, or something to play: music asked for");
        for (const std::string_view line : {"pause", "activate", "let-go", "quit", "", "player", "playing", "loaded", " play"})
            check(!policy::asks_for_music(line), "a pause, being made the one playing, being let go or ended, and anything else: not");
    }

    if (failures == 0) std::printf("spotify_device_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
