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
// each of them reads or changes it in one step: which file was the last begun, which was the
// last to give sound, whether that one has counted, for how long its sound has been taken
// without a stop (up to what counting takes), and when the last of it was. What is read is
// then always of one song, and nothing waits, on the audio threads or any other. (They were
// four values, changed one after the other: between a new song's first block clearing
// "loading" and clearing what the song before it had proven, that song's proof and its last
// sound, by then old, read as a stop, and Spotify was paused for a tick with the new song's
// sound already taken. The sixth review of 2026-12-13.)
//
// The files begun are numbered, and a block of sound is of the file that was the last begun
// when the block came (`file`, read by the audio thread before the block is made). A song is
// loading while the last file begun is not the one that last gave sound, and a block is its
// file's first when the file that last gave sound is one from before it. So a file begun
// while a block of the one before it is being made or counted keeps its own first block, which
// starts its time anew. (Loading was one mark, set by a file begun and cleared by a first
// block. A file begun while another was still loading changed nothing, and that other's first
// block, counted beside it, cleared the mark for both: the newer song's time was then added to
// the older one's, and a song taken for 400 ms counted as one that had played and could stop.
// The seventh review of 2026-12-14.)
class OwnSong {
public:
    static constexpr std::uint64_t proven_ms = 1'000;
    // Which of the files begun: a number that goes around, of use beside the others of its time.
    using File = std::uint64_t;

    // Its sound file was begun: another song, or the same one again.
    void begun() noexcept {
        auto was = state_.load(std::memory_order_acquire);
        for (;;) {
            // (The number goes around, and steps over the one of the file that last gave
            // sound: however many are begun with no sound between, it still reads as loading.)
            auto next = ((was & file_most) + 1) & file_most;
            if (next == ((was >> sounded_shift) & file_most)) next = (next + 1) & file_most;
            if (state_.compare_exchange_weak(was, (was & ~file_most) | next, std::memory_order_acq_rel, std::memory_order_acquire)) return;
        }
    }
    // The last file begun, as a block of sound comes: what that block is of.
    File file() const noexcept { return state_.load(std::memory_order_acquire) & file_most; }
    // A block of its sound was taken, of the file `of`.
    void taken(File of, std::uint64_t now) noexcept {
        of &= file_most;
        auto was = state_.load(std::memory_order_acquire);
        for (;;) {
            // How many files back from the last one begun this block's is, and the one that
            // last gave sound. (Read anew at every try: a file may be begun meanwhile, and
            // another audio thread may have taken this file's first block.)
            const auto newest = was & file_most;
            const auto back = (newest - of) & file_most, sounded_back = (newest - ((was >> sounded_shift) & file_most)) & file_most;
            // (A block of a file from before the one that last gave sound, counted late: it
            // says nothing of that one.)
            if (back > sounded_back) return;
            const bool first = back < sounded_back;
            const auto last = was >> last_shift;
            const bool had_proven = !first && (was & proven) != 0;
            // (The first of a song: its time starts here. So it does for one that had stopped
            // before it counted.)
            const bool anew = first || (!had_proven && (last == 0 || !asked_lately(now, last)));
            const auto run = anew ? 0 : std::min<std::uint64_t>(((was >> run_shift) & run_most) + elapsed(now, last), run_most);
            // (The file that last gave sound is now this block's, and the last begun is left
            // as it is: one begun after this block's file is still to give its first.)
            const auto to = (std::max(last, now & last_most) << last_shift) | (run << run_shift) | (had_proven || run >= proven_ms ? proven : 0) |
                            (of << sounded_shift) | newest;
            if (state_.compare_exchange_weak(was, to, std::memory_order_acq_rel, std::memory_order_acquire)) return;
        }
    }
    // (Of the last file begun: a block that comes now.)
    void taken(std::uint64_t now) noexcept { taken(file(), now); }
    // Whether it has stopped, by which Spotify is paused. `paused`: Spotify is paused by the
    // game now, which a song that is loading leaves as it is: what is said then is of the
    // song before it, whose sound was the last taken.
    bool stopped(std::uint64_t now, bool paused) const noexcept {
        const auto is = state_.load(std::memory_order_acquire);
        const bool loading = (is & file_most) != ((is >> sounded_shift) & file_most);
        if (!paused && loading) return false;
        const auto last = is >> last_shift;
        return last != 0 && (is & proven) != 0 && !asked_lately(now, last);
    }

private:
    // From the lowest bit: the number of the last file begun and of the one that last gave
    // sound (6 bits each, going around: which of two files is the older is told rightly while
    // fewer than 63 were begun since it), counted, the run in milliseconds (11 bits: to 2047,
    // which is past proven_ms), and the time of the last block in what is left (40 bits of
    // milliseconds since the computer started, which is 34 years; 0 while none was taken).
    static constexpr std::uint64_t file_most = 0x3f, sounded_shift = 6, proven = std::uint64_t{1} << 12, run_shift = 13, run_most = 0x7ff, last_shift = 24,
                                   last_most = (std::uint64_t{1} << 40) - 1;
    static_assert(proven_ms <= run_most);
    std::atomic<std::uint64_t> state_{};
};
} // namespace dingosdk::music_inject::policy
