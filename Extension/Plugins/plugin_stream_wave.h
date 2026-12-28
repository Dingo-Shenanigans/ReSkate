#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

namespace dingosdk::plugins {
struct MusicLoop {
    std::uint32_t first{}, frames{};
};
// A music file read from where it is on disk: 16-bit PCM as it is, or Ogg Vorbis, which whoever plays it decodes as it
// goes (plugin_vorbis.h). The mapping stays alive until its source voice is destroyed.
// Long music files do not occupy the decoded short-sound cache.
struct StreamWave {
    unsigned rate{}, channels{};
    std::span<const std::uint8_t> pcm; // empty for an Ogg file
    std::span<const std::uint8_t> ogg; // the whole file; empty for PCM
    std::uint32_t ogg_frames{};
    std::shared_ptr<void> storage;
    std::size_t frames() const noexcept { return ogg.empty() ? pcm.size() / (channels * 2) : ogg_frames; }
};
std::shared_ptr<const StreamWave> open_stream_wave(const std::filesystem::path& file, std::string& why);
}
