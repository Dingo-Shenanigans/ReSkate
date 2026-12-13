#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

// What music_inject.cpp makes of the times at which the game takes the song's sound, apart
// from the game: whether the sound is being asked for, and whether the station's own song has
// stopped while a speaker's in the world goes on.
namespace dingosdk::music_inject::policy {
// How long ago `at` was. The times are taken by the game's audio threads as they give the
// sound, and `now` by the client thread before it reads them: a time newer than `now` is of
// this moment. (Subtracted as it was, a block given between the two wrapped to an age of
// 2^64 ms, the sound read as stopped, and Spotify was paused for one tick and played again
// on the next: the fifth review of 2026-12-13.)
constexpr std::uint64_t elapsed(std::uint64_t now, std::uint64_t at) noexcept { return now > at ? now - at : 0; }
// The song's sound counts as asked for while the last of it was taken less than this long ago.
inline constexpr std::uint64_t asked_within_ms = 700;
constexpr bool asked_lately(std::uint64_t now, std::uint64_t at) noexcept { return elapsed(now, at) < asked_within_ms; }

// The station's own song, as its sound is taken. Spotify is paused when nothing asks for the
// song's sound, which is what the player pausing the game's music comes to; but with the
// speakers' sound replaced too (mode 1), a speaker in the world goes on taking it, nothing was
// paused, and the game went quiet while Spotify, and what the game shows of it, played on
// (reported 2026-12-12). So the station's own song having stopped is a pause as well.
//
// Not every stop of it is the player's doing:
//  - A song whose sound file the game has begun and that has given no sound yet is loading. It
//    has not stopped, so no pause comes of it; nor is it playing, so a pause there already is
//    stays as it was, by the song before it, until its first sound.
//  - A song counts once it has been taken for `proven_ms` without a stop: the first one of a
//    station gone to is asked for a moment and begun again. That is each song's own to prove
//    (the one before it having played says nothing of it), and once proven it stays so through
//    its pauses, however soon after playing again it is paused.
// (The time taken was counted across songs and anew after every pause, and a file only named
// undid a pause: the fifth review of 2026-12-13.)
//
// `begun` is said by the game's thread that asks for the file, `taken` by the audio threads,
// and `stopped` asked by the client thread. All that is known of the song is one value, and
// each of them reads or changes it in one step: whether it is loading, whether it has counted,
// for how long its sound has been taken without a stop (up to what counting takes), and when
// the last of it was. What is read is then always of one song, and nothing waits, on the audio
// threads or any other. (They were four values, changed one after the other: between a new
// song's first block clearing "loading" and clearing what the song before it had proven, that
// song's proof and its last sound, by then old, read as a stop, and Spotify was paused for a
// tick with the new song's sound already taken. The sixth review of 2026-12-13.)
class OwnSong {
public:
    static constexpr std::uint64_t proven_ms = 1'000;

    // Its sound file was begun: another song, or the same one again.
    void begun() noexcept { state_.fetch_or(loading, std::memory_order_acq_rel); }
    // A block of its sound was taken.
    void taken(std::uint64_t now) noexcept {
        auto was = state_.load(std::memory_order_acquire);
        // (Whether it is a song's first block is as things were when the block came. A file
        // begun while this block is being counted is of a song after it: left as loading, for
        // that song's own first block.)
        const bool came_loading = (was & loading) != 0;
        for (;;) {
            // (Another audio thread may have taken the song's first block meanwhile.)
            const bool first = came_loading && (was & loading) != 0;
            const auto last = was >> last_shift;
            const bool had_proven = !first && (was & proven) != 0;
            // (The first of a song: its time starts here. So it does for one that had stopped
            // before it counted.)
            const bool anew = first || (!had_proven && (last == 0 || !asked_lately(now, last)));
            const auto run = anew ? 0 : std::min<std::uint64_t>(((was >> run_shift) & run_most) + elapsed(now, last), run_most);
            const auto to = (std::max(last, now & last_most) << last_shift) | (run << run_shift) | (had_proven || run >= proven_ms ? proven : 0) |
                            (came_loading ? 0 : was & loading);
            if (state_.compare_exchange_weak(was, to, std::memory_order_acq_rel, std::memory_order_acquire)) return;
        }
    }
    // Whether it has stopped, by which Spotify is paused. `paused`: Spotify is paused by the
    // game now, which a song that is loading leaves as it is: what is said then is of the
    // song before it, whose sound was the last taken.
    bool stopped(std::uint64_t now, bool paused) const noexcept {
        const auto is = state_.load(std::memory_order_acquire);
        if (!paused && (is & loading) != 0) return false;
        const auto last = is >> last_shift;
        return last != 0 && (is & proven) != 0 && !asked_lately(now, last);
    }

private:
    // From the lowest bit: loading, counted, the run in milliseconds (11 bits: to 2047, which
    // is past proven_ms), and the time of the last block in what is left (51 bits of
    // milliseconds since the computer started; 0 while none was taken).
    static constexpr std::uint64_t loading = 1, proven = 2, run_shift = 2, run_most = 0x7ff, last_shift = 13, last_most = (std::uint64_t{1} << 51) - 1;
    static_assert(proven_ms <= run_most);
    std::atomic<std::uint64_t> state_{};
};
} // namespace dingosdk::music_inject::policy
