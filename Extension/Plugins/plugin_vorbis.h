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
    // The next frame read is this one (below frames()). False where it is not found: what is read next is then not told.
    bool seek(std::uint32_t frame);

private:
    Vorbis() = default;
    std::unique_ptr<char[]> memory_; // all it works in
    void* decoder_{};
    unsigned rate_{}, channels_{};
    std::uint32_t frames_{}, at_{};
};
}
