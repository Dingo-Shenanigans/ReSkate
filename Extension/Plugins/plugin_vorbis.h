#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <string>

// Ogg Vorbis files plugins ship (reskate.audio), decoded a piece at a time: a tenth or so of a WAVE file's size.
// The file's bytes stay the caller's, and stay where they are while it is open. One thread at a time. Portable.
namespace dingosdk::plugins {
bool is_ogg(std::span<const std::uint8_t> file) noexcept;
class Vorbis {
public:
    // Empty, and `why` says why, for a file that is not one it can play.
    static std::unique_ptr<Vorbis> open(std::span<const std::uint8_t> file, std::string& why);
    ~Vorbis();
    Vorbis(const Vorbis&) = delete;
    Vorbis& operator=(const Vorbis&) = delete;
    unsigned rate() const noexcept { return rate_; }
    unsigned channels() const noexcept { return channels_; }
    std::uint32_t frames() const noexcept { return frames_; } // as the file says: a damaged one may end sooner
    // The next frames (a sample for each channel) into `out`; how many, 0 at the end or where the file is damaged.
    std::size_t read(std::span<std::int16_t> out);
    // Kept: the place it has been read to. Back: the next frame read is the one after that place again, as often as asked
    // (false with none kept). There is no other way to go to a place: looking for one in a file made to mislead can take
    // minutes, and may find another.
    void keep();
    bool back() noexcept;
    bool kept() const noexcept { return kept_ != nullptr; }

private:
    Vorbis() = default;
    std::unique_ptr<char[]> memory_, kept_; // all it works in, and that as it was at the place kept
    std::size_t size_{};                    // of each
    void* decoder_{};
    unsigned rate_{}, channels_{};
    std::uint32_t frames_{}, at_{}, kept_at_{};
};
}
