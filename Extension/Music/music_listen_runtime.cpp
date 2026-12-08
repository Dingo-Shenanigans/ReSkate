#include "music_listen_runtime.h"
#include "app_audio_capture.h"
#include "music_inject.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>

namespace dingosdk::music_listen {
namespace {
constexpr std::uint64_t asked_for_ms = 2000;     // the analysis runs this long after a plugin asks
constexpr std::size_t most_hits = 64;
constexpr double stale_ms = 500;            // a hit not taken in this long is past: not given

std::atomic<std::uint64_t> asked_at{};
Tap game_songs; // the game's own songs (music_inject.cpp puts them in: feed_game)
std::mutex mutex; // the rest
std::unique_ptr<Analysis> analysis;
enum class Source { none, station, game };
Source source{};              // where the sound analysed comes from
std::uint64_t since{};        // that source's frames analysed so far (app_audio::State::frames, Tap::written)
bool heard{};                 // something is heard, and analysed
std::vector<Hit> hits;

void ask() noexcept { asked_at.store(GetTickCount64(), std::memory_order_relaxed); }
bool asked(std::uint64_t now) noexcept { return now - asked_at.load(std::memory_order_relaxed) <= asked_for_ms; }
} // namespace

bool wanted() noexcept { return asked(GetTickCount64()); }

void feed_game(std::uint64_t reader, const float* left, const float* right, std::uint32_t frames, std::uint32_t rate) noexcept {
    const auto now = GetTickCount64();
    if (asked(now)) game_songs.push(reader, left, right, frames, rate, now);
}

void tick() noexcept {
    try {
        const auto now = GetTickCount64();
        std::lock_guard lock(mutex);
        // The station's sound while it goes through the game; else the game's own songs.
        const Source from_now = !asked(now) ? Source::none
            : music_inject::flowing()       ? Source::station
            : game_songs.flowing(now)       ? Source::game
                                            : Source::none;
        if (from_now != source) {
            // (Started again from nothing: what was heard before is gone.)
            analysis.reset();
            heard = false;
            hits.clear();
            source = from_now;
            since = 0;
        }
        if (source == Source::none) return;
        static std::array<float, 48000> frames; // half a second, stereo, at up to 96 kHz
        std::uint64_t from = 0, heard_to = 0;
        unsigned rate = 0;
        if (source == Source::station) {
            // What came into the buffer since, up to what the game is playing now: the newest frames
            // are still ahead of the game's reader (by about 80 ms), and are analysed when it reaches them.
            auto look = app_audio::look(since, frames.data(), static_cast<unsigned>(frames.size() / 2));
            if (!look.rate) return;
            rate = look.rate;
            const std::uint64_t ahead = std::min<std::uint64_t>(app_audio::ahead_frames(), look.rate / 2);
            heard_to = look.end > ahead ? look.end - ahead : 0;
            from = look.end - look.frames;
        } else {
            // The game's song as its sound engine made it, all of it: it is mixed only a moment before
            // it is played.
            rate = game_songs.rate();
            if (!rate) return;
            const auto look = game_songs.read(since, frames.data(), std::min<std::size_t>(frames.size() / 2, rate / 2));
            from = look.from;
            heard_to = look.from + look.frames;
        }
        // Started (again): its first look takes in up to half a second already heard, to fill the
        // levels and the spectrum, but the beats and onsets in it are past and are not given.
        const bool fresh = !analysis || analysis->rate() != rate;
        if (fresh) {
            analysis = std::make_unique<Analysis>(rate);
            hits.clear();
        }
        if (heard_to <= from) {
            heard = true;
            return;
        }
        const auto count = static_cast<std::size_t>(heard_to - from);
        std::vector<Hit> reached;
        analysis->feed(frames.data(), count, reached);
        since = heard_to;
        heard = true;
        if (fresh) reached.clear();
        for (const auto& hit : reached) {
            if (hits.size() == most_hits) hits.erase(hits.begin());
            hits.push_back(hit);
        }
    } catch (...) {}
}

std::optional<Levels> heard_levels() noexcept {
    ask();
    std::lock_guard lock(mutex);
    if (!heard || !analysis) return std::nullopt;
    return analysis->levels();
}
std::vector<float> heard_spectrum(int bands) noexcept {
    ask();
    try {
        std::lock_guard lock(mutex);
        if (heard && analysis) return analysis->spectrum(bands);
    } catch (...) {}
    return {};
}
std::optional<Beat> heard_beat() noexcept {
    ask();
    std::lock_guard lock(mutex);
    if (!heard || !analysis) return std::nullopt;
    return analysis->beat();
}
std::vector<float> heard_samples(int count, int frames, bool stereo) noexcept {
    ask();
    try {
        std::lock_guard lock(mutex);
        if (!heard || !analysis) return {};
        const auto points = static_cast<std::size_t>(std::clamp(count, 16, static_cast<int>(fft_size)));
        const auto span = std::clamp(static_cast<std::size_t>(std::max(frames, 0)), points, fft_size);
        if (stereo) {
            const auto newest = analysis->recent_stereo(span);
            const auto frames_had = newest.size() / 2;
            std::vector<float> out(points * 2);
            for (std::size_t i = 0; i < points; ++i) {
                const auto at = i * frames_had / points;
                out[i * 2] = newest[at * 2];
                out[i * 2 + 1] = newest[at * 2 + 1];
            }
            return out;
        }
        const auto newest = analysis->recent(span);
        std::vector<float> out(points);
        for (std::size_t i = 0; i < points; ++i) out[i] = newest[i * newest.size() / points];
        return out;
    } catch (...) {}
    return {};
}
std::vector<Hit> take_hits() noexcept {
    ask();
    try {
        std::lock_guard lock(mutex);
        std::vector<Hit> out;
        out.swap(hits);
        // (Kept while no plugin took them, as one asking for the levels keeps the analysis running: a plugin that
        // starts listening is not given a burst of the beats and onsets of the last moments.)
        if (analysis) std::erase_if(out, [now = analysis->now_ms()](const auto& hit) { return now - hit.at_ms > stale_ms; });
        return out;
    } catch (...) {}
    return {};
}
} // namespace dingosdk::music_listen
