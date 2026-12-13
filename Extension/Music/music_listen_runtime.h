#pragma once
#include "music_listen.h"
#include <optional>
#include <vector>

// The music analysis for plugins (music_listen.h). While the station's sound is going through the
// game (music_inject::flowing) it is fed from the station's sound buffer (app_audio_capture.h) as the
// game plays it: what is analysed is what is being heard, not what is still waiting in the buffer.
// Otherwise it is fed the game's own songs (its soundtrack and music mods) as its sound engine mixes
// them (feed_game). It runs only while a plugin has asked in the last 2 s; with no song playing it
// says nothing. Switching between the two starts it again from nothing.
namespace dingosdk::music_listen {
// The client thread, each frame.
void tick() noexcept;

// A plugin has asked in the last 2 s (any thread).
bool wanted() noexcept;
// The game's sound thread: a block of a song the game is playing, both sides, from one of its players
// (`reader`). Only one player is followed at a time; another is taken up once it has gone quiet for
// 150 ms. Kept only while wanted().
void feed_game(std::uint64_t reader, const float* left, const float* right, std::uint32_t frames, std::uint32_t rate) noexcept;

// Any thread. Each one is a plugin asking: the analysis runs for 2 s after.
std::optional<Levels> heard_levels() noexcept;
std::vector<float> heard_spectrum(int bands) noexcept; // empty when nothing is heard
std::optional<Beat> heard_beat() noexcept;
// `count` points (16 to 2048) of the mono mix, spread across its newest `frames` frames (count to
// 2048, about 43 ms at 48 kHz), as it is heard now: every frame when count == frames. With `stereo`,
// each point is both sides instead: left, right, left, right... (2 * count values). Empty when
// nothing is heard.
std::vector<float> heard_samples(int count, int frames, bool stereo = false) noexcept;
// The beats and onsets reached since the last time this was asked (at most 64), as they are heard.
std::vector<Hit> take_hits() noexcept;
} // namespace dingosdk::music_listen
