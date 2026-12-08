#include "Extension/Music/music_listen.h"
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>

// The shared music analysis (music_listen.h), fed made-up sound: silence, tones, and clicks at a known tempo.
namespace listen = dingosdk::music_listen;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
constexpr double rate = 48000.0;

// Stereo sound, `seconds` long, each frame made by `make(time, &left, &right)`.
template <class Make>
std::vector<float> sound(double seconds, double from, Make make) {
    const auto frames = static_cast<std::size_t>(seconds * rate);
    std::vector<float> out(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        float l = 0, r = 0;
        make(from + static_cast<double>(i) / rate, l, r);
        out[i * 2] = l, out[i * 2 + 1] = r;
    }
    return out;
}
// A short hit every `period` seconds from `first`: a sine at `hz` falling away over `decay` seconds.
float hits(double t, double period, double first, double hz, double decay, double loud) {
    if (t < first) return 0.0f;
    const double since = std::fmod(t - first, period);
    return static_cast<float>(loud * std::exp(-since / decay) * std::sin(2.0 * std::numbers::pi * hz * since));
}
std::vector<listen::Hit> feed(listen::Analysis& analysis, const std::vector<float>& frames) {
    std::vector<listen::Hit> out;
    // (In pieces of uneven sizes, as the game's ticks give it.)
    for (std::size_t at = 0, piece = 0; at < frames.size() / 2; ++piece) {
        const std::size_t count = std::min<std::size_t>(frames.size() / 2 - at, 300 + (piece % 7) * 211);
        analysis.feed(frames.data() + at * 2, count, out);
        at += count;
    }
    return out;
}
std::size_t count(const std::vector<listen::Hit>& hits, listen::Hit::Kind kind, double after_ms = 0) {
    std::size_t n = 0;
    for (const auto& h : hits) n += h.kind == kind && h.at_ms >= after_ms ? 1 : 0;
    return n;
}
// The band (of `bands`) a frequency falls in.
int band_of(double hz, int bands) {
    return static_cast<int>(std::floor(std::log(hz / listen::lowest_hz) / std::log(listen::highest_hz / listen::lowest_hz) * bands));
}
} // namespace

int main() {
    {
        // Silence: nothing heard, no tempo, nothing said.
        listen::Analysis analysis(rate);
        const auto said = feed(analysis, sound(3.0, 0.0, [](double, float& l, float& r) { l = r = 0; }));
        const auto levels = analysis.levels();
        check(levels.peak == 0.0f && levels.rms == 0.0f, "silence: no level");
        bool any = false;
        for (const float band : analysis.spectrum(16)) any = any || band > 0.0f;
        check(!any, "silence: an empty spectrum");
        check(!analysis.beat().bpm && said.empty(), "silence: no tempo, no beats or onsets");
        check(analysis.now_ms() > 2999.0 && analysis.now_ms() < 3001.0, "the analysis's time is the sound fed");
    }
    {
        // A 1 kHz tone at half of full scale on both sides, then on the left only.
        listen::Analysis analysis(rate);
        feed(analysis, sound(1.0, 0.0, [](double t, float& l, float& r) { l = r = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * t)); }));
        auto levels = analysis.levels();
        check(levels.left > 0.49f && levels.left < 0.51f && levels.right > 0.49f && levels.peak > 0.49f, "a tone at half of full scale: peaks of 0.5");
        check(levels.rms > 0.34f && levels.rms < 0.37f, "and an RMS of 0.35");
        const auto bands = analysis.spectrum(32);
        const int loudest = static_cast<int>(std::max_element(bands.begin(), bands.end()) - bands.begin());
        check(loudest == band_of(1000.0, 32), "the spectrum's loudest band is the tone's");
        check(bands[static_cast<std::size_t>(loudest)] > 0.85f && bands[static_cast<std::size_t>(loudest)] < 0.95f, "half of full scale is 6 dB under it: about 0.9");
        check(bands[0] < 0.2f && bands[31] < 0.2f, "the bands far from it are quiet");
        check(analysis.spectrum(2).size() == 8 && analysis.spectrum(500).size() == 64, "8 to 64 bands");
        feed(analysis, sound(1.0, 1.0, [](double t, float& l, float& r) { l = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * t)), r = 0; }));
        levels = analysis.levels();
        check(levels.left > 0.49f && levels.right < 0.03f, "on the left only: the right side falls away (over about 300 ms)");
        const auto recent = analysis.recent(4);
        check(recent.size() == 4 && std::abs(recent[3] - 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * (2.0 - 1.0 / rate)))) < 1e-3f,
              "the recent sound is the mono mix, newest last");
        check(analysis.recent(100000).size() == listen::fft_size, "at most fft_size of it");
        const auto sides = analysis.recent_stereo(4);
        check(sides.size() == 8 && std::abs(sides[6] - 2.0f * recent[3]) < 1e-3f && sides[7] == 0.0f, "and each side, left then right: the left's tone, the right silent");
        check(analysis.recent_stereo(100000).size() == listen::fft_size * 2, "at most fft_size frames of them");
    }
    {
        // Clicks at 120 BPM for 12 s: an onset for each, the tempo found, and beats on the clicks.
        listen::Analysis analysis(rate);
        const double first = 0.25;
        const auto said = feed(analysis, sound(12.0, 0.0, [&](double t, float& l, float& r) { l = r = hits(t, 0.5, first, 1500.0, 0.02, 0.8); }));
        const auto onsets = count(said, listen::Hit::Kind::onset, 2000.0);
        check(onsets >= 19 && onsets <= 21, "a click every half second over 10 s: about 20 onsets");
        const auto beat = analysis.beat();
        check(beat.bpm && *beat.bpm > 118.0 && *beat.bpm < 122.0, "the tempo: 120 BPM");
        check(beat.confidence >= listen::steady_confidence, "and steady");
        std::vector<double> beats;
        for (const auto& h : said)
            if (h.kind == listen::Hit::Kind::beat && h.at_ms > 7000.0) beats.push_back(h.at_ms);
        check(beats.size() >= 9 && beats.size() <= 11, "a beat each half second, once it has the tempo");
        bool spaced = true, on_clicks = true;
        for (std::size_t i = 1; i < beats.size(); ++i) spaced = spaced && std::abs(beats[i] - beats[i - 1] - 500.0) < 20.0;
        for (const double at : beats) {
            const double off = std::fmod(at / 1000.0 - first + 10.0, 0.5);
            on_clicks = on_clicks && std::min(off, 0.5 - off) < 0.035;
        }
        check(spaced, "the beats half a second apart");
        check(on_clicks, "the beats on the clicks");
        check(beat.since_ms && *beat.since_ms < 520.0 && beat.phase >= 0.0 && beat.phase <= 1.0, "since the last beat, and the phase");
        // Then silence: the grid is let go, and no more beats are said.
        const auto after = feed(analysis, sound(8.0, 12.0, [](double, float& l, float& r) { l = r = 0; }));
        check(count(after, listen::Hit::Kind::beat, 17000.0) == 0, "silence after: the beats stop");
        check(count(after, listen::Hit::Kind::onset) == 0, "and no onsets");
    }
    {
        // 90 BPM is taken at 90, not at its half or double.
        listen::Analysis analysis(rate);
        feed(analysis, sound(12.0, 0.0, [](double t, float& l, float& r) { l = r = hits(t, 60.0 / 90.0, 0.1, 1500.0, 0.02, 0.8); }));
        const auto beat = analysis.beat();
        check(beat.bpm && *beat.bpm > 88.0 && *beat.bpm < 92.0, "the tempo: 90 BPM");
    }
    {
        // An onset says where in the spectrum it was loudest: a kick low, a hi-hat high.
        listen::Analysis kick(rate), hat(rate);
        const auto kicks = feed(kick, sound(4.0, 0.0, [](double t, float& l, float& r) { l = r = hits(t, 0.5, 0.25, 60.0, 0.08, 0.9); }));
        const auto hats = feed(hat, sound(4.0, 0.0, [](double t, float& l, float& r) { l = r = hits(t, 0.5, 0.25, 8000.0, 0.01, 0.6); }));
        bool low = count(kicks, listen::Hit::Kind::onset) > 0, high = count(hats, listen::Hit::Kind::onset) > 0;
        for (const auto& h : kicks) low = low && (h.kind != listen::Hit::Kind::onset || h.band == 0);
        for (const auto& h : hats) high = high && (h.kind != listen::Hit::Kind::onset || h.band == 2);
        check(low, "a kick's onsets are low");
        check(high, "a hi-hat's onsets are high");
        bool strengths = true;
        for (const auto& h : kicks) strengths = strengths && h.strength >= 0.0 && h.strength <= 1.0;
        check(strengths, "strengths from 0 to 1");
    }
    {
        // Sound that is not a number is taken as silence.
        listen::Analysis analysis(rate);
        const float nan = std::numeric_limits<float>::quiet_NaN(), infinite = std::numeric_limits<float>::infinity();
        const std::vector<float> bad(listen::fft_size * 4, nan), worse(listen::fft_size * 4, infinite);
        std::vector<listen::Hit> said;
        analysis.feed(bad.data(), bad.size() / 2, said);
        analysis.feed(worse.data(), worse.size() / 2, said);
        const auto levels = analysis.levels();
        check(std::isfinite(levels.rms) && levels.peak == 0.0f, "NaN and infinity: silence");
    }
    {
        // The game's own songs: one followed at a time, read back in order.
        auto tap = std::make_unique<listen::Tap>();
        std::vector<float> left(480), right(480), other(480, 0.9f), out(48000 * 2);
        for (std::size_t i = 0; i < left.size(); ++i) {
            left[i] = static_cast<float>(i) / 1000.0f;
            right[i] = -left[i];
        }
        check(!tap->flowing(0) && tap->rate() == 0 && tap->written() == 0, "the tap: nothing before a song");
        tap->push(1, left.data(), right.data(), 480, 48000, 1000);
        tap->push(1, left.data(), right.data(), 480, 48000, 1010);
        check(tap->flowing(1100) && !tap->flowing(1400) && tap->rate() == 48000 && tap->written() == 960, "a song coming in, at its rate");
        auto look = tap->read(0, out.data(), 24000);
        check(look.from == 0 && look.frames == 960 && out[2 * 481] == left[1] && out[2 * 481 + 1] == right[1], "read back in order, left then right");
        tap->push(2, other.data(), other.data(), 480, 48000, 1050);
        check(tap->written() == 960, "another song's blocks are left out while the first keeps coming");
        tap->push(2, other.data(), other.data(), 480, 44100, 1200);
        look = tap->read(960, out.data(), 24000);
        check(tap->written() == 1440 && tap->rate() == 44100 && look.from == 960 && look.frames == 480 && out[0] == 0.9f,
              "once the first has stopped for 150 ms, the next is followed");
        tap->push(1, left.data(), right.data(), 480, 48000, 1250);
        check(tap->written() == 1440, "and the first is now the one left out");
        look = tap->read(0, out.data(), 100);
        check(look.from == 1340 && look.frames == 100, "at most the newest `most` frames");
        for (int i = 0; i < 200; ++i) tap->push(2, other.data(), other.data(), 480, 48000, 1300 + i);
        look = tap->read(0, out.data(), 48000);
        check(look.frames == listen::Tap::size / 2 && look.from + look.frames == tap->written(), "none older than half of what is kept");
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::vector<float> bad(480, nan);
        tap->push(2, bad.data(), bad.data(), 480, 48000, 1600);
        look = tap->read(tap->written() - 480, out.data(), 480);
        check(look.frames == 480 && out[0] == 0.0f && out[959] == 0.0f, "NaN comes in as silence");
        const auto had = tap->written();
        tap->push(2, nullptr, right.data(), 480, 48000, 1610);
        tap->push(2, left.data(), right.data(), 480, 4000, 1620);
        tap->push(2, left.data(), right.data(), listen::Tap::size, 48000, 1630);
        check(tap->written() == had, "no sides, a rate under 8 kHz, or a block too big: left out");
        // Minutes later a song comes again: started again from nothing, only what came after the gap is read.
        tap->push(2, other.data(), other.data(), 480, 48000, 300000);
        look = tap->read(0, out.data(), 24000);
        check(look.from == had && look.frames == 480 && out[0] == 0.9f, "nothing from before a gap is read again");
        tap->push(2, other.data(), other.data(), 480, 48000, 300100);
        look = tap->read(0, out.data(), 24000);
        check(look.from == had && look.frames == 960, "the flow after the gap is all read");
    }
    if (failures == 0) std::printf("music_listen: all passed\n");
    return failures == 0 ? 0 : 1;
}
