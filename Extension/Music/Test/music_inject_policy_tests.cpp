#include "Extension/Music/music_inject_policy.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <thread>
#include <vector>

namespace policy = dingosdk::music_inject::policy;
using policy::OwnSong;

namespace {
// The station's own song's sound taken from `from` to `to`, a block every 10 ms, as the game's
// audio thread says it (music_inject.cpp's process_hook).
void blocks(OwnSong& song, std::uint64_t from, std::uint64_t to) {
    for (auto at = from; at <= to; at += 10) song.taken(at);
}
// Whether it reads as stopped at every look from `from` to `to`, a look every 50 ms, as the
// client thread asks it (tick), with Spotify paused for it or not.
bool always(const OwnSong& song, std::uint64_t from, std::uint64_t to, bool paused, bool stopped) {
    for (auto at = from; at <= to; at += 50)
        if (song.stopped(at, paused) != stopped) return false;
    return true;
}
} // namespace

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    {
        // How long ago a time was, and whether the sound was asked for lately. A time the audio
        // thread took after the client thread took `now` is of this moment: subtracted as it
        // was, it wrapped, the sound read as stopped, and Spotify was paused for one tick and
        // played again on the next (the fifth review of 2026-12-13).
        check(policy::elapsed(1'000, 1'016) == 0 && policy::asked_lately(1'000, 1'016), "a block stamped after the look: of this moment, and asked for");
        check(policy::elapsed(1'000, 1'000) == 0 && policy::asked_lately(1'000, 1'000), "stamped in the same moment: the same");
        check(policy::elapsed(1'699, 1'000) == 699 && policy::asked_lately(1'699, 1'000), "699 ms ago: still asked for");
        check(policy::elapsed(1'700, 1'000) == 700 && !policy::asked_lately(1'700, 1'000), "700 ms ago: no longer");
        check(!policy::asked_lately(50'000, 0) && policy::asked_lately(699, 0), "none taken yet: not asked for, once the game has run that long");
        check(policy::elapsed(0, ~0ull) == 0 && policy::elapsed(~0ull, 0) == ~0ull, "at the ends of the clock: no wrapping either way");
    }
    {
        // The player pauses the game's music while a speaker in the world goes on taking
        // Spotify's sound: the station's own song has stopped, and Spotify is paused for it
        // (reported 2026-12-12: the game went quiet and Spotify played on).
        OwnSong song;
        check(always(song, 0, 10'000, false, false) && always(song, 0, 10'000, true, false), "no station song known: never stopped, so the rule is the old one");
        song.begun();
        blocks(song, 1'000, 7'000);
        check(always(song, 7'000, 7'699, false, false), "its sound taken until a moment ago: not stopped");
        check(always(song, 7'700, 40'000, false, true) && always(song, 7'700, 40'000, true, true), "none for 700 ms, after six seconds of it: stopped, and for as long as none comes");
        song.taken(9'000);
        check(!song.stopped(9'000, true) && !song.stopped(9'016, true), "taken again: not stopped, so Spotify plays again");
        // (A block the audio thread stamped a moment after the look.)
        song.taken(9'032);
        check(!song.stopped(9'016, false), "a block stamped after the look: not stopped");
        // A song that has played keeps counting through its pauses: paused again 400 ms after
        // it played again, it has stopped again. (It had to play a whole second anew.)
        blocks(song, 9'040, 9'400);
        check(always(song, 9'400, 10'099, false, false) && always(song, 10'100, 14'000, false, true), "paused again 400 ms after playing again: stopped again");
    }
    {
        // Each song proves itself: one that follows a song that played, and is itself asked
        // for only for a moment, has not stopped. (The time the song before it had played was
        // counted for it when it began within 700 ms of that one's last sound.)
        for (const std::uint64_t gap : {100ull, 800ull}) {
            OwnSong song;
            song.begun();
            blocks(song, 1'000, 2'500); // (A, for a second and a half)
            song.begun(); // (the game names B)
            blocks(song, 2'500 + gap, 2'700 + gap); // (B, for 200 ms)
            check(always(song, 2'700 + gap, 2'700 + gap + 4'000, false, false), gap < 700 ? "a short song 100 ms after one that played: not a pause" : "a short song 800 ms after one that played: not a pause");
        }
        // (And one that has itself played for a second is one that can stop.)
        OwnSong song;
        song.begun();
        blocks(song, 1'000, 2'500);
        song.begun();
        blocks(song, 2'600, 2'600 + OwnSong::proven_ms - 10);
        check(always(song, 2'600 + OwnSong::proven_ms, 8'000, false, false), "the song after it, taken for just under a second: not a pause");
        song.begun();
        blocks(song, 9'100, 9'100 + OwnSong::proven_ms);
        check(always(song, 9'100 + OwnSong::proven_ms, 9'100 + OwnSong::proven_ms + 699, false, false) && always(song, 9'100 + OwnSong::proven_ms + 700, 20'000, false, true),
            "the next, taken for a second: stopped 700 ms after its last sound");
    }
    {
        // The first song of a station gone to is asked for a moment and begun again: neither
        // run counts, nor do the two together.
        OwnSong song;
        song.begun();
        blocks(song, 1'000, 1'200);
        check(always(song, 1'200, 3'100, false, false), "asked for 200 ms and then not for two seconds: not a pause");
        blocks(song, 3'100, 3'700);
        check(always(song, 3'700, 5'000, false, false), "and for 600 ms after that stop: not a pause, the 200 ms before it not added");
        blocks(song, 5'000, 6'000);
        check(always(song, 6'700, 9'000, false, true), "then for a whole second: one that can stop");
    }
    {
        // A song whose file the game has begun and that has given no sound is loading: it has
        // not stopped, so no pause comes of it, however long it takes.
        OwnSong song;
        song.begun();
        blocks(song, 1'000, 5'000);
        song.begun(); // (the next song, as the last of this one sounds)
        check(always(song, 5'000, 30'000, false, false), "the next song named and yet to sound: no pause comes of it");
        blocks(song, 6'500, 9'000);
        check(always(song, 9'000, 9'699, false, false) && always(song, 9'700, 12'000, false, true), "it sounds for a while and stops: stopped then");
    }
    {
        // Nor is it playing: a pause there already is stays until its first sound. (A file only
        // named undid the pause, with none of its sound taken.)
        OwnSong song;
        song.begun();
        blocks(song, 1'000, 5'000);
        check(song.stopped(5'700, false), "the song played and stopped: Spotify is paused for it");
        check(always(song, 5'700, 30'000, true, true), "no file begun: paused for as long as it is not taken");
        song.begun();
        check(always(song, 8'000, 600'000, true, true), "the next song named while paused: still paused, however long none of its sound is taken");
        song.taken(600'000);
        check(!song.stopped(600'000, true) && !song.stopped(600'016, false), "its first sound: no longer stopped, and Spotify plays again");
        // (The pause that is left as it was is one this rule made. One made because nothing at
        // all asked for the song's sound, with the song before not one that had stopped by
        // this rule, ends as it always did: when the sound is asked for again.)
        OwnSong unproven;
        unproven.begun();
        blocks(unproven, 1'000, 1'200);
        unproven.begun();
        check(always(unproven, 1'200, 60'000, true, false) && always(unproven, 1'200, 60'000, false, false), "named after a song that had not counted: nothing is held by it");
    }

    {
        // The sixth review of 2026-12-13. A has played and counted, B is named, and a speaker
        // goes on for 900 ms while B loads: A's last sound is old by then. B's first block
        // puts B in A's place in one step. Before it the song is loading, after it the song
        // is B, with nothing proven and its sound just taken: at neither is it stopped, and
        // no look comes between. (Between "loading" being cleared and A's proof being
        // cleared, A's proof and A's old last sound read as a stop.)
        OwnSong song;
        song.begun();
        blocks(song, 1'000, 2'500);
        song.begun();
        check(always(song, 2'500, 3'400, false, false), "B loading with a speaker going: no pause comes of it");
        check(song.stopped(3'400, true), "(and a pause there already was would be left as it was)");
        song.taken(3'400);
        check(!song.stopped(3'400, false) && !song.stopped(3'400, true) && !song.stopped(3'416, false), "B's first block: not stopped, so neither a pause nor a play comes of it");
        check(always(song, 3'400, 30'000, false, false) && always(song, 3'400, 30'000, true, false), "nor later of that one block: B has proven nothing yet");
        // (A stamp a moment behind the last one taken does not take the last sound back.)
        blocks(song, 3'410, 4'500);
        song.taken(4'480);
        check(!song.stopped(5'199, false) && song.stopped(5'200, false), "a block stamped behind the one before it: the last sound is still the later of the two");
    }
    {
        // The same with the client thread looking all the while, on other songs each time: it
        // sees each one from when B was named, as B's first block is taken beside it, and
        // none may read as stopped.
        constexpr int songs = 20'000;
        std::vector<OwnSong> each(songs);
        std::atomic<int> named{-1}, stops{};
        std::atomic<bool> over{};
        std::thread client([&] {
            while (!over.load(std::memory_order_acquire))
                if (const int at = named.load(std::memory_order_acquire); at >= 0 && each[static_cast<std::size_t>(at)].stopped(3'400, false)) stops.fetch_add(1);
        });
        for (int at = 0; at < songs; ++at) {
            auto& song = each[static_cast<std::size_t>(at)];
            song.begun();
            for (const std::uint64_t taken : {1'000ull, 1'500ull, 2'000ull, 2'500ull}) song.taken(taken);
            song.begun();
            named.store(at, std::memory_order_release);
            song.taken(3'400);
        }
        over.store(true, std::memory_order_release);
        client.join();
        check(stops.load() == 0, "looked at all through the change of song, twenty thousand times: never stopped");
    }
    {
        // A file begun while a block is being counted is the next song's: it is not lost,
        // and what the song before had proven is not kept for it. An audio thread takes
        // blocks all the while, of a song that has counted; the file is begun beside it, and
        // two blocks later the song is one that has proven nothing.
        constexpr int songs = 2'000;
        std::vector<OwnSong> each(songs);
        std::atomic<int> playing{-1};
        std::atomic<std::uint64_t> blocks_taken{};
        std::atomic<bool> over{};
        std::thread audio([&] {
            while (!over.load(std::memory_order_acquire)) {
                if (const int at = playing.load(std::memory_order_acquire); at >= 0) each[static_cast<std::size_t>(at)].taken(3'000);
                blocks_taken.fetch_add(1, std::memory_order_release);
            }
        });
        const auto two_more = [&] {
            const auto from = blocks_taken.load(std::memory_order_acquire);
            while (blocks_taken.load(std::memory_order_acquire) < from + 2) std::this_thread::yield();
        };
        int kept = 0, lost = 0;
        for (int at = 0; at < songs; ++at) {
            auto& song = each[static_cast<std::size_t>(at)];
            song.begun();
            for (const std::uint64_t taken : {1'000ull, 1'500ull, 2'000ull, 2'500ull, 3'000ull}) song.taken(taken);
            if (!song.stopped(60'000, true)) ++lost; // (it has counted: one that can stop)
            playing.store(at, std::memory_order_release);
            two_more();
            song.begun();
            two_more();
            if (song.stopped(60'000, true) || song.stopped(60'000, false)) ++kept;
        }
        over.store(true, std::memory_order_release);
        audio.join();
        check(lost == 0, "(each song had counted before its next was named)");
        check(kept == 0, "a file begun beside a block being counted, two thousand times: the song after it has proven nothing");
    }

    if (failures == 0) std::printf("music_inject_policy: all passed\n");
    return failures == 0 ? 0 : 1;
}
