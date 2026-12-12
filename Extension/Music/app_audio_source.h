#pragma once
#include <atomic>
#include <cstdint>

// Whose sound the buffer the game's radio reads (app_audio_capture.h) is filled with, and the
// one writer in it at a time.
//
// The buffer is written by the capture thread (what the Spotify app plays), or by one of those
// that push their own sound in its place (the game's Spotify device, YouTube Music), each on a
// thread of its own. The game says whose it is, a moment after it finds out (music_inject.cpp's
// tick); a writer found out for itself, and wrote when it thought so. So when a device that had
// been held off became the player again (a song played on it, on its own sound thread), it
// wrote while the capture was still writing: two threads in a buffer made for one, at two
// rates (the review, 2026-12-12). Now a writer takes its turn here before it writes: given only
// to the source the buffer is for, and only while no other writer is in it. It is not waited
// for (these are sound threads): a block that cannot be written now is let go.
namespace dingosdk::app_audio {
enum class Source : std::uint32_t {
    capture, // what is captured from an application
    device,  // the game's own Spotify device (spotify_device.h)
    youtube, // YouTube Music (youtube_music.h)
};

class Ownership {
public:
    // The buffer is `source`'s from now on, at `rate` Hz: both as one value, so a writer never
    // has one source's turn with another's rate.
    void give(Source source, unsigned rate) noexcept { state_.store(pack(source, rate), std::memory_order_release); }
    Source source() const noexcept { return static_cast<Source>(state_.load(std::memory_order_acquire) >> 32); }
    unsigned rate() const noexcept { return static_cast<unsigned>(state_.load(std::memory_order_acquire)); }

    // A writer's turn in the buffer, let go of when it goes out of scope.
    class Turn {
    public:
        Turn() = default;
        Turn(Turn&& other) noexcept : busy_(other.busy_), rate_(other.rate_) { other.busy_ = nullptr; }
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;
        Turn& operator=(Turn&&) = delete;
        ~Turn() {
            if (busy_) busy_->clear(std::memory_order_release);
        }
        explicit operator bool() const noexcept { return busy_ != nullptr; }
        // The rate the buffer was at when the turn was taken.
        unsigned rate() const noexcept { return rate_; }

    private:
        friend class Ownership;
        Turn(std::atomic_flag* busy, unsigned rate) noexcept : busy_(busy), rate_(rate) {}
        std::atomic_flag* busy_{};
        unsigned rate_{};
    };
    // `from`'s turn: none when the buffer is not `from`'s, or another writer is in it. Whose the
    // buffer is, is looked at with the turn held, so it is as it was when the last writer left:
    // one given the buffer while another is still in it has its first block let go, and the other
    // gets no turn after the one it has.
    Turn turn(Source from) noexcept {
        if (busy_.test_and_set(std::memory_order_acquire)) return {};
        const auto state = state_.load(std::memory_order_acquire);
        if (static_cast<Source>(state >> 32) != from) {
            busy_.clear(std::memory_order_release);
            return {};
        }
        return {&busy_, static_cast<unsigned>(state)};
    }

private:
    static constexpr std::uint64_t pack(Source source, unsigned rate) noexcept { return (static_cast<std::uint64_t>(source) << 32) | rate; }
    std::atomic<std::uint64_t> state_{pack(Source::capture, 48000)};
    std::atomic_flag busy_{};
};
} // namespace dingosdk::app_audio
