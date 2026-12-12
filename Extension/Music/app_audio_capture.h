#pragma once
#include "app_audio_source.h"
#include <cstdint>
#include <string>

struct IAudioClient;

// The sound one application is playing, taken from Windows as it is played (an application
// loopback capture, Windows 10 version 2004 and later), for the game's radio to play in the
// place of a song (music_inject.h). The application's own sound to the speakers can be turned
// down to nothing meanwhile, so it is heard once.
namespace dingosdk::app_audio {
struct State {
    bool capturing{};
    unsigned long process{};       // the application's process id, 0 when it is not running
    std::uint64_t frames{};        // stereo frames captured so far
    std::uint64_t read{};          // frames handed to the reader so far
    std::uint64_t starved{};       // frames the reader wanted and was not given
    unsigned readers{};            // readers that read in the last second
    float level{};                 // the loudest sample of the last second, 0 to 1
    bool muted{};                  // its own output is turned down by this
    std::string problem;           // why it is not capturing, or empty
};
inline constexpr unsigned capture_rate = 48000;

// Starts capturing `executable` ("Spotify.exe"), on a thread of its own; it waits for the
// application when it is not running and follows it when it restarts. Once.
void start(const wchar_t* executable) noexcept;
void stop() noexcept;
// Starts it when it is not, and has it capture this application from now on.
void target(const wchar_t* executable) noexcept;
// Turns the application's own output down to nothing, or puts it back. Any thread; done by
// the capture thread.
void mute_source(bool mute) noexcept;
// A reader (the game's audio threads; no locks, no allocation): fills `frames` frames of
// `left` and `right` at `rate` Hz with what was captured. Whatever it has not got is silence.
// Returns the frames that were real. Each `reader` (any number that tells one from another)
// has its own place in what was captured, so two of them reading at once both get all of it;
// up to eight at a time, one that has not read for a second giving up its place.
// Puts back an application's output that was left turned down (the game ended before it could).
// On a thread of its own.
void restore_source(const wchar_t* executable) noexcept;
unsigned read(std::uint64_t reader, float* left, float* right, unsigned frames, float rate) noexcept;
State state();
// Sound from somewhere else in the place of what is captured (spotify_device.h, youtube_music.h):
// while the buffer is given to one of them, what is captured is not kept, and that one's `push`
// fills the buffer, with frames of two floats at `rate` Hz. A push from any other than the one
// the buffer is given to is let go, and so is one that comes while another writer is still in
// the buffer (app_audio_source.h): there is one writer at a time, whoever thinks it is theirs.
void set_source(Source source, unsigned rate) noexcept;
void push(Source from, const float* interleaved, unsigned frames) noexcept;
// Whose the buffer is now, and the count of frames (State::frames) from which its sound is that
// one's: where it stood when that one's first writer took its turn, the one before having
// left, so the last block of the one before is before it. `not_begun` from when the buffer
// becomes another's until that writer comes: none of what is in it is the new one's yet.
inline constexpr std::uint64_t not_begun = Ownership::not_begun;
Source source() noexcept;
std::uint64_t source_began() noexcept;
// How far what was last pushed or captured is ahead of the reader that has read the most (in
// frames), or a great many when nothing has read for a second: how much there is yet to hear.
std::uint64_t ahead_frames() noexcept;
// A look at what was put in the buffer, without being one of its readers (the readers' places,
// their count in state() and ahead_frames() are left as they are): the frames after frame
// `since` (counted as State::frames counts them) up to the newest, at most `most` of them and at
// most the last half second, copied to `interleaved` (two floats a frame). Any thread.
struct Look {
    unsigned frames{};      // copied: the newest frames, oldest first
    std::uint64_t end{};    // the newest frame's count (State::frames): `since` for the next look
    unsigned rate{};        // their rate, in Hz
    bool skipped{};         // frames after `since` were left out (more than `most`, or too old)
};
Look look(std::uint64_t since, float* interleaved, unsigned most) noexcept;
// A loopback capture of what `process` and the processes it started are playing (game_listen_runtime.h
// captures the game's own this way): not yet initialized, for the caller to Initialize (shared, with
// AUDCLNT_STREAMFLAGS_LOOPBACK), start and Release. Null when Windows refuses, and `result` says why.
// Not on the game's audio threads: it waits up to 5 s for Windows.
IAudioClient* open_loopback(unsigned long process, long& result);
}
