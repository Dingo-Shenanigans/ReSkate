#pragma once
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
// and `stopped` asked by the client thread; each value is one that can be read alone.
class OwnSong {
public:
    static constexpr std::uint64_t proven_ms = 1'000;

    // Its sound file was begun: another song, or the same one again.
    void begun() noexcept { loading_.store(true, std::memory_order_release); }
    // A block of its sound was taken.
    void taken(std::uint64_t now) noexcept {
        const auto last = last_.load(std::memory_order_relaxed);
        if (loading_.exchange(false, std::memory_order_acq_rel)) {
            // (The first of a song: its time starts here.)
            proven_.store(false, std::memory_order_relaxed);
            since_.store(now, std::memory_order_relaxed);
        } else if (!proven_.load(std::memory_order_relaxed) && (last == 0 || !asked_lately(now, last))) {
            since_.store(now, std::memory_order_relaxed); // (it had stopped before it counted: from the start)
        }
        if (elapsed(now, since_.load(std::memory_order_relaxed)) >= proven_ms) proven_.store(true, std::memory_order_relaxed);
        last_.store(now, std::memory_order_relaxed);
    }
    // Whether it has stopped, by which Spotify is paused. `paused`: Spotify is paused by the
    // game now, which a song that is loading leaves as it is: what is said then is of the
    // song before it, whose sound was the last taken.
    bool stopped(std::uint64_t now, bool paused) const noexcept {
        if (!paused && loading_.load(std::memory_order_acquire)) return false;
        const auto last = last_.load(std::memory_order_relaxed);
        return last != 0 && proven_.load(std::memory_order_relaxed) && !asked_lately(now, last);
    }

private:
    std::atomic<std::uint64_t> since_{}, last_{};
    std::atomic<bool> loading_{}, proven_{};
};
} // namespace dingosdk::music_inject::policy
