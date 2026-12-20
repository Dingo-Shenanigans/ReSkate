#pragma once
#include "plugin_stream_wave.h"
#include <cstddef>
#include <memory>
#include <span>

namespace dingosdk::plugin_sound {
// Music, or a sound of the player's own, going straight to the sound device. Ending it (its destructor) is at once.
class Music {
public:
    virtual ~Music() = default;
    // Whether any of it is still to be heard.
    virtual bool playing() const noexcept = 0;
    virtual void set(float volume, float pitch) noexcept = 0;
};
// 16-bit samples as they are: the caller holds them until the music is gone. No `region` (0 frames) loops all of it.
std::unique_ptr<Music> play_pcm(std::span<const std::byte> samples, unsigned channels, unsigned rate, bool loop,
                                plugins::MusicLoop region, float volume, float pitch);
// A music file. An Ogg one is decoded on a thread of its own, a little ahead of what is heard.
std::unique_ptr<Music> play_music(std::shared_ptr<const plugins::StreamWave> file, bool loop, plugins::MusicLoop region, float volume, float pitch);
}
