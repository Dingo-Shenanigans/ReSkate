#include "plugin_vorbis.h"
#include <algorithm>
#include <array>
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
        made->memory_ = std::make_unique_for_overwrite<char[]>(static_cast<std::size_t>(size));
        const stb_vorbis_alloc memory{made->memory_.get(), size};
        decoder = stb_vorbis_open_memory(file.data(), static_cast<int>(file.size()), &error, &memory);
    }
    if (!decoder) {
        why = error == VORBIS_outofmem ? "it needs more memory than a sound should" : "it is not an Ogg Vorbis file, or it is damaged (Opus and FLAC in Ogg are not read)";
        return {};
    }
    made->decoder_ = decoder;
    const auto info = stb_vorbis_get_info(decoder);
    const auto frames = stb_vorbis_stream_length_in_samples64(decoder);
    if (info.channels < 1 || info.channels > 8 || info.sample_rate < 4000 || info.sample_rate > 192000) {
        why = "it has one to eight channels at 4 to 192 kHz";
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
    // (A block that gives no samples of its own, a long one before a short one at the start, reads as the end: asked again.)
    int got = 0;
    for (int tries = 0; got <= 0 && tries < 3; ++tries)
        got = stb_vorbis_get_samples_short_interleaved(static_cast<stb_vorbis*>(decoder_), static_cast<int>(channels_), out.data(),
                                                       static_cast<int>(want * channels_));
    if (got <= 0) return 0;
    at_ += static_cast<std::uint32_t>(got);
    return static_cast<std::size_t>(got);
}
bool Vorbis::seek(std::uint32_t frame) {
    if (frame >= frames_) return false;
    auto* const decoder = static_cast<stb_vorbis*>(decoder_);
    // (Not stb_vorbis_seek: it steps into the block by what the file says is in it, past what it decoded where a file says
    // too much, and the next read is then written in front of where it is asked for. The block it begins in is found, and
    // what is before the frame is read and thrown away.)
    stb_vorbis_int64 from = 0;
    if (frame) {
        if (!stb_vorbis_seek_frame(decoder, frame)) return false;
        from = stb_vorbis_get_sample_offset64(decoder);
        if (from < 0 || from > frame) return false;
    } else if (!stb_vorbis_seek_start(decoder)) {
        return false;
    }
    // (What was left of the block decoded last is still there to be read, until the next is decoded.)
    if (!stb_vorbis_get_frame_float(decoder, nullptr, nullptr)) return false;
    std::array<std::int16_t, 4096> passed;
    for (auto left = static_cast<std::uint32_t>(frame - from); left;) {
        const auto want = std::min<std::uint32_t>(left, static_cast<std::uint32_t>(passed.size()) / channels_);
        const int got = stb_vorbis_get_samples_short_interleaved(decoder, static_cast<int>(channels_), passed.data(), static_cast<int>(want * channels_));
        if (got <= 0) return false;
        left -= static_cast<std::uint32_t>(got);
    }
    at_ = frame;
    return true;
}
}
