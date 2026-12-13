#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <vector>

// The music's sound, analysed once for every plugin that asks (reskate.music.levels, spectrum, beat and
// samples, and the beat and onset events; music_listen_runtime.h feeds it). Kept apart from where the
// sound comes from, so it can be tested with made-up sound.
//
// The sound is taken in steps of `hop` frames. Each step:
// - the levels: each side's peak (falling over about 300 ms) and the sound's RMS (over about 100 ms);
// - the spectrum: an FFT of the last fft_size frames (mono, Hann window), its power smoothed (rising at
//   once, falling over about 200 ms), read out in log-spaced bands from 40 Hz to 16 kHz;
// - onsets: the spectral flux (how much louder each frequency got since the step before), against the
//   last 0.7 s of it: a step whose flux is a peak over its mean and spread is an onset (at most one in
//   100 ms), said with the part of the spectrum it was loudest in;
// - the beat: the onsets' flux over the last 5.5 s, autocorrelated, gives the tempo (60 to 200 BPM, the
//   ones near 120 preferred, so a song is not taken at half or double its speed); a grid of beats at
//   that tempo follows the onsets, and each beat it reaches is said.
namespace dingosdk::music_listen {
inline constexpr std::size_t fft_size = 2048;
inline constexpr std::size_t hop = 512;
inline constexpr int fewest_bands = 8;
inline constexpr int most_bands = 64;
inline constexpr double lowest_hz = 40.0;
inline constexpr double highest_hz = 16000.0;
inline constexpr double slowest_bpm = 60.0;
inline constexpr double fastest_bpm = 200.0;
inline constexpr double onset_gap_ms = 100.0;  // at most one onset in this long
inline constexpr double steady_confidence = 0.25; // under it, no tempo is said, and no beats

struct Levels {
    float left{}, right{}; // each side's peak, 0 to 1
    float peak{};          // the louder of the two
    float rms{};           // the sound's RMS, 0 to 1
};
struct Beat {
    std::optional<double> bpm; // none while no steady beat is heard
    double confidence{};       // 0 to 1: how clearly the tempo stands out
    double phase{};            // 0 at a beat, to 1 at the next
    std::optional<double> since_ms; // since the last beat said
};
// A beat reached, or an onset (a sharp hit): what the events say.
struct Hit {
    enum class Kind : std::uint8_t { beat, onset } kind{};
    double at_ms{};    // the analysis's time (the sound fed so far)
    double strength{}; // 0 to 1
    double bpm{};      // beat: the tempo
    int band{};        // onset: 0 low (under 250 Hz), 1 mid, 2 high (over 4 kHz)
};

class Analysis {
public:
    explicit Analysis(double rate = 48000.0) : rate_(rate) {
        for (std::size_t i = 0; i < fft_size; ++i)
            window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(fft_size)));
        for (std::size_t i = 0; i < fft_size / 2; ++i)
            twiddles_[i] = std::polar(1.0f, static_cast<float>(-2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(fft_size)));
        for (std::size_t i = 0, j = 0; i < fft_size; ++i) {
            reversed_[i] = static_cast<std::uint16_t>(j);
            std::size_t bit = fft_size >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j |= bit;
        }
    }
    double rate() const noexcept { return rate_; }
    // The analysis's time: the sound fed so far, in milliseconds.
    double now_ms() const noexcept { return static_cast<double>(fed_) * 1000.0 / rate_; }

    // Stereo frames (left, right interleaved), in order. What the steps they complete reached (beats,
    // onsets) is added to `hits`.
    void feed(const float* interleaved, std::size_t frames, std::vector<Hit>& hits) {
        for (std::size_t i = 0; i < frames; ++i) {
            const float l = finite(interleaved[i * 2]), r = finite(interleaved[i * 2 + 1]);
            mono_[mono_at_] = 0.5f * (l + r);
            stereo_[mono_at_ * 2] = l;
            stereo_[mono_at_ * 2 + 1] = r;
            mono_at_ = (mono_at_ + 1) % fft_size;
            step_peak_[0] = std::max(step_peak_[0], std::abs(l));
            step_peak_[1] = std::max(step_peak_[1], std::abs(r));
            step_square_ += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
            ++fed_;
            if (++in_step_ == hop) step(hits);
        }
    }

    Levels levels() const noexcept {
        return {peak_[0], peak_[1], std::max(peak_[0], peak_[1]), rms_};
    }
    // `bands` log-spaced bands (fewest_bands to most_bands), lowest first, each 0 (60 dB under full scale,
    // or quieter) to 1 (full scale).
    std::vector<float> spectrum(int bands) const {
        bands = std::clamp(bands, fewest_bands, most_bands);
        std::vector<float> out(static_cast<std::size_t>(bands));
        const double bin_hz = rate_ / static_cast<double>(fft_size);
        const double ratio = std::log(highest_hz / lowest_hz);
        for (int b = 0; b < bands; ++b) {
            const double from = lowest_hz * std::exp(ratio * b / bands), to = lowest_hz * std::exp(ratio * (b + 1) / bands);
            auto first = static_cast<std::size_t>(std::lround(from / bin_hz));
            auto last = static_cast<std::size_t>(std::lround(to / bin_hz));
            first = std::clamp<std::size_t>(first, 1, fft_size / 2);
            last = std::clamp<std::size_t>(std::max(last, first + 1), first + 1, fft_size / 2 + 1);
            double power = 0;
            for (std::size_t k = first; k < last; ++k) power = std::max(power, static_cast<double>(power_[k]));
            const double db = 10.0 * std::log10(power + 1e-12);
            out[static_cast<std::size_t>(b)] = static_cast<float>(std::clamp((db + 60.0) / 60.0, 0.0, 1.0));
        }
        return out;
    }
    Beat beat() const noexcept {
        Beat out;
        out.confidence = confidence_;
        if (bpm_ > 0 && confidence_ >= steady_confidence) out.bpm = bpm_;
        if (grid_ && out.bpm) {
            const double period = 60.0 / bpm_ * rate_;
            out.phase = std::clamp((static_cast<double>(fed_) - last_beat_) / period, 0.0, 1.0);
        }
        if (said_beat_) out.since_ms = (static_cast<double>(fed_) - said_beat_at_) * 1000.0 / rate_;
        return out;
    }
    // The last `count` sounds of the mono mix (at most fft_size), oldest first.
    std::vector<float> recent(std::size_t count) const {
        count = std::min(count, fft_size);
        std::vector<float> out(count);
        for (std::size_t i = 0; i < count; ++i) out[i] = mono_[(mono_at_ + fft_size - count + i) % fft_size];
        return out;
    }
    // The same frames as both sides: left, right, left, right... (2 * count values).
    std::vector<float> recent_stereo(std::size_t count) const {
        count = std::min(count, fft_size);
        std::vector<float> out(count * 2);
        for (std::size_t i = 0; i < count; ++i) {
            const auto at = (mono_at_ + fft_size - count + i) % fft_size;
            out[i * 2] = stereo_[at * 2];
            out[i * 2 + 1] = stereo_[at * 2 + 1];
        }
        return out;
    }

private:
    static constexpr std::size_t flux_kept = 64;   // about 0.7 s of steps at 48 kHz: what an onset stands out of
    static constexpr std::size_t envelope_kept = 512; // about 5.5 s: what the tempo is found in
    static constexpr std::size_t tempo_every = 32;    // steps between looks at the tempo

    static float finite(float value) noexcept { return std::isfinite(value) ? std::clamp(value, -4.0f, 4.0f) : 0.0f; }
    double steps_per_second() const noexcept { return rate_ / static_cast<double>(hop); }
    // How much of `seconds` is left after one step, for a smoothing that falls over that long.
    double falling(double seconds) const noexcept { return std::exp(-1.0 / (seconds * steps_per_second())); }

    void step(std::vector<Hit>& hits) {
        in_step_ = 0;
        ++steps_;
        // The levels.
        const auto fall = static_cast<float>(falling(0.3));
        for (std::size_t side = 0; side < 2; ++side) peak_[side] = std::max(std::min(step_peak_[side], 1.0f), peak_[side] * fall);
        const double step_rms = std::sqrt(step_square_ / static_cast<double>(hop));
        const double keep = falling(0.1);
        rms_ = static_cast<float>(std::min(1.0, keep * rms_ + (1.0 - keep) * step_rms));
        step_peak_ = {}, step_square_ = 0;
        // The spectrum.
        for (std::size_t i = 0; i < fft_size; ++i)
            bins_[reversed_[i]] = {mono_[(mono_at_ + i) % fft_size] * window_[i], 0.0f};
        for (std::size_t size = 2; size <= fft_size; size <<= 1) {
            const std::size_t half = size / 2, stride = fft_size / size;
            for (std::size_t start = 0; start < fft_size; start += size)
                for (std::size_t k = 0; k < half; ++k) {
                    const auto t = twiddles_[k * stride] * bins_[start + k + half];
                    bins_[start + k + half] = bins_[start + k] - t;
                    bins_[start + k] += t;
                }
        }
        const auto power_fall = static_cast<float>(falling(0.2));
        const double bin_hz = rate_ / static_cast<double>(fft_size);
        std::array<double, 3> flux{};
        std::array<std::size_t, 3> counted{};
        for (std::size_t k = 1; k <= fft_size / 2; ++k) {
            // (A full-scale sine is 1 at its bin: the Hann window's sum is fft_size / 2.)
            const float magnitude = std::abs(bins_[k]) * 4.0f / static_cast<float>(fft_size);
            const float power = magnitude * magnitude;
            power_[k] = std::max(power, power_[k] * power_fall);
            const double hz = static_cast<double>(k) * bin_hz;
            if (hz > highest_hz) continue;
            const float compressed = std::log1p(1000.0f * magnitude);
            const int band = hz < 250.0 ? 0 : hz < 4000.0 ? 1 : 2;
            flux[static_cast<std::size_t>(band)] += std::max(0.0f, compressed - last_compressed_[k]);
            ++counted[static_cast<std::size_t>(band)];
            last_compressed_[k] = compressed;
        }
        double total = 0;
        for (std::size_t b = 0; b < 3; ++b) {
            total += flux[b];
            flux[b] = counted[b] ? flux[b] / static_cast<double>(counted[b]) : 0.0;
        }
        std::size_t bins = counted[0] + counted[1] + counted[2];
        total = bins ? total / static_cast<double>(bins) : 0.0;
        if (steps_ <= fft_size / hop) total = 0, flux = {}; // (the window not yet full of sound)
        envelope_[steps_ % envelope_kept] = total;
        find_onset(total, flux, hits);
        if (steps_ % tempo_every == 0) find_tempo();
        follow_grid(hits);
    }

    // An onset: the step before this one, when its flux was a peak, over the last flux_kept steps' mean
    // and spread, and not within onset_gap_ms of the last onset.
    void find_onset(double total, const std::array<double, 3>& flux, std::vector<Hit>& hits) {
        const double candidate = previous_flux_;
        const auto candidate_bands = previous_bands_;
        const bool peak = candidate > before_previous_flux_ && candidate >= total;
        double mean = 0, spread = 0;
        for (const double f : recent_flux_) mean += f;
        mean /= static_cast<double>(flux_kept);
        for (const double f : recent_flux_) spread += (f - mean) * (f - mean);
        spread = std::sqrt(spread / static_cast<double>(flux_kept));
        const double threshold = std::max(mean + 1.5 * spread, 0.01);
        const double at = static_cast<double>(fed_) - static_cast<double>(hop); // (the step before)
        if (peak && candidate > threshold && (!onset_ || (at - last_onset_) * 1000.0 / rate_ >= onset_gap_ms)) {
            onset_ = true;
            last_onset_ = at;
            last_onset_strength_ = std::clamp(1.0 - threshold / candidate, 0.0, 1.0);
            const auto loudest = std::max_element(candidate_bands.begin(), candidate_bands.end()) - candidate_bands.begin();
            hits.push_back({Hit::Kind::onset, at * 1000.0 / rate_, last_onset_strength_, 0.0, static_cast<int>(loudest)});
            lean_grid(at);
        }
        recent_flux_[steps_ % flux_kept] = total;
        before_previous_flux_ = previous_flux_;
        previous_flux_ = total;
        previous_bands_ = flux;
    }

    // The tempo: the lag (60 to 200 BPM) at which the flux over the last envelope_kept steps is most like
    // itself, preferring tempos near 120 BPM (a song's beat is heard at its half and double too).
    void find_tempo() {
        if (steps_ < envelope_kept / 2) return;
        const std::size_t kept = std::min<std::size_t>(steps_, envelope_kept);
        std::vector<double> e(kept);
        double mean = 0;
        for (std::size_t i = 0; i < kept; ++i) mean += e[i] = envelope_[(steps_ + 1 + envelope_kept - kept + i) % envelope_kept];
        mean /= static_cast<double>(kept);
        for (double& v : e) v -= mean;
        const auto correlation = [&](std::size_t lag) {
            double sum = 0;
            for (std::size_t i = lag; i < kept; ++i) sum += e[i] * e[i - lag];
            return sum / static_cast<double>(kept - lag);
        };
        const double zero = correlation(0);
        if (zero <= 1e-12) {
            confidence_ *= 0.5;
            return;
        }
        const double steps_rate = steps_per_second();
        const auto shortest = static_cast<std::size_t>(std::floor(steps_rate * 60.0 / fastest_bpm));
        const auto longest = std::min(static_cast<std::size_t>(std::ceil(steps_rate * 60.0 / slowest_bpm)), kept / 2);
        if (shortest < 2 || longest <= shortest + 2) return;
        std::vector<double> c(longest + 2);
        for (std::size_t lag = shortest - 1; lag <= longest + 1; ++lag) c[lag] = correlation(lag);
        std::size_t best = 0;
        double best_score = 0;
        for (std::size_t lag = shortest; lag <= longest; ++lag) {
            if (c[lag] < c[lag - 1] || c[lag] < c[lag + 1]) continue; // (a peak)
            const double bpm = 60.0 * steps_rate / static_cast<double>(lag);
            const double octaves = std::log2(bpm / 120.0);
            const double score = c[lag] * std::exp(-0.5 * octaves * octaves);
            if (score > best_score) best_score = score, best = lag;
        }
        if (!best) {
            confidence_ *= 0.5;
            return;
        }
        // Between the steps: a parabola through the peak and its neighbours.
        const double left = c[best - 1], middle = c[best], right = c[best + 1];
        const double denominator = left - 2.0 * middle + right;
        const double offset = std::abs(denominator) > 1e-12 ? std::clamp(0.5 * (left - right) / denominator, -0.5, 0.5) : 0.0;
        const double bpm = 60.0 * steps_rate / (static_cast<double>(best) + offset);
        confidence_ = std::clamp(middle / zero, 0.0, 1.0);
        bpm_ = bpm_ > 0 && std::abs(bpm - bpm_) / bpm_ < 0.06 ? 0.7 * bpm_ + 0.3 * bpm : bpm;
    }

    // The beats' grid leans toward an onset near one of its beats (or starts at one).
    void lean_grid(double at) {
        if (!(bpm_ > 0 && confidence_ >= steady_confidence)) return;
        const double period = 60.0 / bpm_ * rate_;
        if (!grid_) {
            grid_ = true;
            last_beat_ = at;
            next_beat_ = at + period;
            return;
        }
        const double to_last = at - last_beat_, to_next = at - next_beat_;
        const double error = std::abs(to_last) < std::abs(to_next) ? to_last : to_next;
        if (std::abs(error) > 0.25 * period) return;
        last_beat_ += 0.4 * error;
        next_beat_ += 0.4 * error;
    }
    // The beats the grid reached in this step, said while the tempo is steady; with no onset for 4 s
    // (silence, a pause), the grid is let go.
    void follow_grid(std::vector<Hit>& hits) {
        const double now = static_cast<double>(fed_);
        if (grid_ && (!onset_ || (now - last_onset_) / rate_ > 4.0)) grid_ = false;
        if (!grid_ || !(bpm_ > 0)) return;
        const double period = 60.0 / bpm_ * rate_;
        next_beat_ = last_beat_ + period; // (the tempo may have moved)
        while (now >= next_beat_) {
            last_beat_ = next_beat_;
            next_beat_ += period;
            if (confidence_ < steady_confidence) continue;
            said_beat_ = true;
            said_beat_at_ = last_beat_;
            hits.push_back({Hit::Kind::beat, last_beat_ * 1000.0 / rate_, confidence_, bpm_, 0});
        }
    }

    double rate_;
    std::uint64_t fed_{}, steps_{};
    std::size_t in_step_{};
    std::array<float, fft_size> mono_{};
    std::array<float, fft_size * 2> stereo_{}; // (the same frames, each side: for recent_stereo)
    std::size_t mono_at_{};
    std::array<float, fft_size> window_{};
    std::array<std::complex<float>, fft_size / 2> twiddles_{};
    std::array<std::uint16_t, fft_size> reversed_{};
    std::array<std::complex<float>, fft_size> bins_{};
    std::array<float, fft_size / 2 + 1> power_{};
    std::array<float, fft_size / 2 + 1> last_compressed_{};
    std::array<float, 2> step_peak_{};
    double step_square_{};
    std::array<float, 2> peak_{};
    float rms_{};
    std::array<double, flux_kept> recent_flux_{};
    double previous_flux_{}, before_previous_flux_{};
    std::array<double, 3> previous_bands_{};
    bool onset_{};
    double last_onset_{}, last_onset_strength_{};
    std::array<double, envelope_kept> envelope_{};
    double bpm_{}, confidence_{};
    bool grid_{};
    double last_beat_{}, next_beat_{};
    bool said_beat_{};
    double said_beat_at_{};
};

// The game's own music (music_inject.cpp's process hook): the blocks of one of the game's songs as its
// sound engine makes them, kept for the analysis to read (music_listen_runtime.cpp) while the station
// isn't going through the game. One song is followed at a time: while it keeps coming, another song's
// blocks (the other file of a crossfade, a speaker in the world playing one) are left out; once it has
// stopped for `switch_ms`, the next song to come is followed. Blocks come in on the game's audio
// threads and are read on the client thread: no locks or allocation where they come in, and a block is
// dropped when another thread is putting one in at that moment.
class Tap {
public:
    static constexpr std::size_t size = std::size_t{1} << 16; // frames kept, stereo (about 1.4 s at 48 kHz)
    static constexpr std::uint64_t switch_ms = 150;
    // Sound after a gap this long (no song came) starts a new flow: what came before it is never read again.
    static constexpr std::uint64_t gap_ms = 300;

    // A block of `frames` of the song `reader` (a stream: a player's file in one mix) at `rate` Hz.
    void push(std::uint64_t reader, const float* left, const float* right, std::uint32_t frames, std::uint32_t rate,
              std::uint64_t now_ms) noexcept {
        if (!left || !right || !frames || rate < 8000 || frames > size / 4) return;
        const auto held = following_.load(std::memory_order_relaxed);
        if (held != reader) {
            if (held && now_ms - last_ms_.load(std::memory_order_relaxed) < switch_ms) return;
            following_.store(reader, std::memory_order_relaxed);
        }
        bool idle = false;
        if (!busy_.compare_exchange_strong(idle, true, std::memory_order_acquire)) return;
        const auto at = written_.load(std::memory_order_relaxed);
        // (A restart reads up to half a second back: never from before the gap, which may be minutes old.)
        if (!at || now_ms - last_ms_.load(std::memory_order_relaxed) >= gap_ms) flow_from_.store(at, std::memory_order_relaxed);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const auto k = static_cast<std::size_t>((at + i) % size) * 2;
            ring_[k] = std::isfinite(left[i]) ? left[i] : 0.0f;
            ring_[k + 1] = std::isfinite(right[i]) ? right[i] : 0.0f;
        }
        rate_.store(rate, std::memory_order_relaxed);
        written_.store(at + frames, std::memory_order_release);
        last_ms_.store(now_ms, std::memory_order_relaxed);
        busy_.store(false, std::memory_order_release);
    }
    // Whether a song came in the last `within_ms`.
    bool flowing(std::uint64_t now_ms, std::uint64_t within_ms = gap_ms) const noexcept {
        return written_.load(std::memory_order_acquire) > 0 && now_ms - last_ms_.load(std::memory_order_relaxed) < within_ms;
    }
    std::uint32_t rate() const noexcept { return rate_.load(std::memory_order_relaxed); }
    std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }
    // The frames after frame `since` (the newest `most` of them at most, none older than half of what is
    // kept: the rest may be being written over, and none from before the last gap), left and right, into
    // `out`. {the first frame given, how many}.
    struct Look {
        std::uint64_t from{}, frames{};
    };
    Look read(std::uint64_t since, float* out, std::size_t most) const noexcept {
        const auto end = written_.load(std::memory_order_acquire);
        auto from = std::max<std::uint64_t>(std::min(since, end), end > size / 2 ? end - size / 2 : 0);
        from = std::max(from, std::min(flow_from_.load(std::memory_order_relaxed), end));
        if (end - from > most) from = end - most;
        for (std::uint64_t f = from; f < end; ++f) {
            const auto k = static_cast<std::size_t>(f % size) * 2;
            out[(f - from) * 2] = ring_[k];
            out[(f - from) * 2 + 1] = ring_[k + 1];
        }
        return {from, end - from};
    }

private:
    std::array<float, size * 2> ring_{};
    std::atomic<std::uint64_t> written_{}, last_ms_{}, following_{}, flow_from_{};
    std::atomic<std::uint32_t> rate_{};
    std::atomic<bool> busy_{};
};
} // namespace dingosdk::music_listen
