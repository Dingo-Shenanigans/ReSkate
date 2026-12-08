#pragma once
#include "music_listen.h"
#include <optional>
#include <vector>

// The game's own sound for plugins (game.listen): everything the game plays, its music, its sounds and
// other players' voice chat, taken from Windows as it is played (a loopback capture of the game's own
// process, app_audio::open_loopback) and analysed as the music is (music_listen.h), apart from it.
// Only what the analysis makes of it is given: the loudness, a coarse spectrum, the beat and the onsets.
// Never the sound itself, as voice chat is in it. The capture runs on a thread of its own only while a
// plugin has asked in the last 2 s, and is closed after. When Windows refuses it, it is tried again
// 30 s later, and the log says why once; lost on the way (the sound device changed), it is opened again 1 s later.
namespace dingosdk::game_listen {
// The spectrum's bands, at most: coarse, as voice chat is in the sound.
inline constexpr int most_bands = 16;

// The client thread, each frame.
void tick() noexcept;

// Any thread. Each one is a plugin asking: the capture runs for 2 s after. None (or empty) while
// nothing is heard (a moment after the first ask, or while Windows refuses the capture).
std::optional<music_listen::Levels> heard_levels() noexcept;
std::vector<float> heard_spectrum(int bands) noexcept; // 8 to most_bands
std::optional<music_listen::Beat> heard_beat() noexcept;
// The beats and onsets reached since the last time this was asked (at most 64), as they are heard.
std::vector<music_listen::Hit> take_hits() noexcept;
} // namespace dingosdk::game_listen
