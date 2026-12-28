#include "plugin_vorbis.h"
#include <algorithm>
#include <cstring>
#include <limits>
#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>

namespace dingosdk::plugins {
bool is_ogg(std::span<const std::uint8_t> file) noexcept { return file.size() >= 4 && !std::memcmp(file.data(), "OggS", 4); }
std::unique_ptr<Vorbis> Vorbis::open(std::span<const std::uint8_t> file, std::string& why) {
    why.clear();
    if (!is_ogg(file) || file.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        why = "it is not an Ogg file";
        return {};
    }
    std::unique_ptr<Vorbis> made(new Vorbis);
    // All it works in is one block, as big as this file needs: without one it takes what a block of sound needs from the
    // thread's stack, as much as the file says.
    int error = VORBIS_outofmem;
    stb_vorbis* decoder = nullptr;
    for (int size = 256 << 10; !decoder && error == VORBIS_outofmem && size <= 16 << 20; size *= 2) {
        made->size_ = static_cast<std::size_t>(size);
        made->memory_ = std::make_unique_for_overwrite<char[]>(made->size_);
        const stb_vorbis_alloc memory{made->memory_.get(), size};
        decoder = stb_vorbis_open_memory(file.data(), static_cast<int>(file.size()), &error, &memory);
    }
    if (!decoder) {
        why = error == VORBIS_outofmem ? "it needs more memory than a sound should" : "it is not an Ogg Vorbis file, or it is damaged (Opus and FLAC in Ogg are not read)";
        return {};
    }
    made->decoder_ = decoder; // (itself in the block)
    const auto info = stb_vorbis_get_info(decoder);
    const auto frames = stb_vorbis_stream_length_in_samples64(decoder);
    if (info.channels < 1 || info.channels > 8 || info.sample_rate < 4000 || info.sample_rate > 192000) {
        why = "it does not have one to eight channels at 4 to 192 kHz";
        return {};
    }
    if (frames <= 0 || frames > std::numeric_limits<std::uint32_t>::max()) {
        why = "it has no length: it is cut short, or damaged";
        return {};
    }
    made->rate_ = info.sample_rate;
    made->channels_ = static_cast<unsigned>(info.channels);
    made->frames_ = static_cast<std::uint32_t>(frames);
    return made;
}
Vorbis::~Vorbis() {
    if (decoder_) stb_vorbis_close(static_cast<stb_vorbis*>(decoder_));
}
std::size_t Vorbis::read(std::span<std::int16_t> out) {
    // (No more than it says it holds: what comes after that is not its sound.)
    const auto want = std::min<std::size_t>({out.size() / channels_, frames_ - at_, 1u << 20});
    if (!want) return 0;
    // (A block that gives no samples of its own reads as the end: asked again. A file cut to begin with a long block before
    // short ones has some in a row, at most the 63 of the longest, 8192, before the shortest, 64.)
    constexpr int most_empty = 64;
    int got = 0;
    for (int tries = 0; got <= 0 && tries <= most_empty; ++tries)
        got = stb_vorbis_get_samples_short_interleaved(static_cast<stb_vorbis*>(decoder_), static_cast<int>(channels_), out.data(),
                                                       static_cast<int>(want * channels_));
    if (got <= 0) return 0;
    at_ += static_cast<std::uint32_t>(got);
    return static_cast<std::size_t>(got);
}
// (What it works in holds no place of its own but in that block and in the file, and both stay where they are.)
void Vorbis::keep() {
    if (!kept_) kept_ = std::make_unique_for_overwrite<char[]>(size_);
    std::memcpy(kept_.get(), memory_.get(), size_);
    kept_at_ = at_;
}
bool Vorbis::back() noexcept {
    if (!kept_) return false;
    std::memcpy(memory_.get(), kept_.get(), size_);
    at_ = kept_at_;
    return true;
}
std::size_t VorbisRun::read(std::span<std::int16_t> block, bool& more, const std::atomic<bool>& stop) {
    const std::size_t channels = sound_.channels(), room = block.size() / channels;
    std::size_t made = 0;
    while (made < room && !stop.load(std::memory_order_acquire)) {
        // (The first time through, the loop's start is kept as it is come to.)
        if (loop_ && !sound_.kept() && at_ == first_) sound_.keep(), since_ = 0;
        const auto until = loop_ && !sound_.kept() ? first_ : end_;
        const auto want = std::min<std::size_t>(room - made, until - at_);
        const auto got = want ? sound_.read(block.subspan(made * channels, want * channels)) : 0;
        made += got;
        at_ += static_cast<std::uint32_t>(got);
        since_ += got;
        if (got) continue;
        // (Its end, or where a damaged file breaks off. A loop with nothing in it is the end too.)
        if (!loop_ || !since_ || !sound_.back()) {
            more = false;
            break;
        }
        // (A loop all in this block is the same again as often as it still fits: copied, not decoded. Turning back costs a
        // copy of all the decoder works in, and one of a few frames would turn thousands of times in a block.)
        if (since_ <= made)
            for (; room - made >= since_; made += since_)
                std::copy_n(block.begin() + static_cast<std::ptrdiff_t>((made - since_) * channels), since_ * channels,
                            block.begin() + static_cast<std::ptrdiff_t>(made * channels));
        at_ = first_;
        since_ = 0;
    }
    return made;
}
}
