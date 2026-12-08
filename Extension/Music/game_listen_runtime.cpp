#include "game_listen_runtime.h"
#include "app_audio_capture.h"
#include "Engine/Core/Log/logging.h"
#include <Windows.h>
#include <audioclient.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace dingosdk::game_listen {
namespace {
constexpr std::uint64_t asked_for_ms = 2000;  // the capture runs this long after a plugin asks
constexpr std::uint64_t retry_ms = 30000;     // and is tried again this long after Windows refuses it
constexpr std::uint64_t lost_retry_ms = 1000; // and this long after the capture was lost on the way
constexpr std::size_t most_hits = 64;
constexpr double stale_ms = 500;            // a hit not taken in this long is past: not given
constexpr unsigned rate = 48000;

std::atomic<std::uint64_t> asked_at{}, retry_at{};
std::atomic<bool> running{}, warned{};
music_listen::Tap sound; // what the capture thread took, for tick() to analyse
std::mutex mutex;        // the rest
std::unique_ptr<music_listen::Analysis> analysis;
std::uint64_t since{};   // the frames of `sound` analysed so far (Tap::written)
bool heard{};
std::vector<music_listen::Hit> hits;

void ask() noexcept { asked_at.store(GetTickCount64(), std::memory_order_relaxed); }
bool asked(std::uint64_t now) noexcept { return now - asked_at.load(std::memory_order_relaxed) <= asked_for_ms; }

bool first_warning() noexcept { return !warned.exchange(true); }

template <class T> struct Com {
    T* p{};
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// How a capture ended: no plugin asked for 2 s, Windows refused it (tried again retry_ms later), or it was lost on the
// way (the sound device changed or went away: tried again lost_retry_ms later, on the device in use then).
enum class Ended { unasked, refused, lost };

// One capture, until no plugin has asked for 2 s.
Ended capture() {
    long result{};
    Com<IAudioClient> client;
    client.p = app_audio::open_loopback(GetCurrentProcessId(), result);
    if (!client) {
        if (first_warning())
            logging::log(logging::Level::warning, logging::Channel::music,
                         "Listening to the game: its sound could not be opened (0x{:08x}; this needs Windows 10 version 2004 or later).",
                         static_cast<unsigned long>(result));
        return Ended::refused;
    }
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = 2;
    format.nSamplesPerSec = rate;
    format.wBitsPerSample = 32;
    format.nBlockAlign = 8;
    format.nAvgBytesPerSec = rate * 8;
    const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return Ended::refused;
    Com<IAudioCaptureClient> taker;
    HRESULT started = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                         0, 0, &format, nullptr);
    if (SUCCEEDED(started)) started = client->SetEventHandle(event);
    if (SUCCEEDED(started)) started = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&taker));
    if (SUCCEEDED(started)) started = client->Start();
    if (FAILED(started)) {
        if (first_warning())
            logging::log(logging::Level::warning, logging::Channel::music, "Listening to the game: its sound could not be started (0x{:08x}).",
                         static_cast<unsigned long>(started));
        CloseHandle(event);
        return Ended::refused;
    }
    std::array<float, 1024> left{}, right{};
    while (asked(GetTickCount64())) {
        WaitForSingleObject(event, 200);
        for (;;) {
            BYTE* data{};
            UINT32 frames{};
            DWORD flags{};
            if (FAILED(taker->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                // (AUDCLNT_E_DEVICE_INVALIDATED: the device it was opened on changed or went away. Waiting on it would
                // hear nothing for as long as plugins ask; opened again, it follows the device in use now.)
                client->Stop();
                CloseHandle(event);
                return Ended::lost;
            }
            if (!frames) break;
            const auto* samples = reinterpret_cast<const float*>(data);
            const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !samples;
            for (UINT32 done = 0; done < frames;) {
                const auto count = std::min<UINT32>(frames - done, static_cast<UINT32>(left.size()));
                for (UINT32 i = 0; i < count; ++i) {
                    left[i] = silent ? 0.0f : samples[(done + i) * 2];
                    right[i] = silent ? 0.0f : samples[(done + i) * 2 + 1];
                }
                sound.push(1, left.data(), right.data(), count, rate, GetTickCount64());
                done += count;
            }
            taker->ReleaseBuffer(frames);
        }
    }
    client->Stop();
    CloseHandle(event);
    return Ended::unasked;
}

void run() noexcept {
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    Ended ended = Ended::refused;
    try {
        ended = capture();
    } catch (...) {}
    if (ended != Ended::unasked) retry_at.store(GetTickCount64() + (ended == Ended::lost ? lost_retry_ms : retry_ms), std::memory_order_relaxed);
    if (com) CoUninitialize();
    running.store(false);
}
} // namespace

void tick() noexcept {
    try {
        const auto now = GetTickCount64();
        if (asked(now) && now >= retry_at.load(std::memory_order_relaxed) && !running.exchange(true)) {
            try {
                std::thread(run).detach();
            } catch (...) {
                running.store(false);
            }
        }
        std::lock_guard lock(mutex);
        if (!asked(now) || !sound.flowing(now)) {
            // (Started again from nothing when it is next heard: what was heard before is gone.)
            analysis.reset();
            heard = false;
            hits.clear();
            since = 0;
            return;
        }
        // Started (again): its first look takes in up to half a second already heard, to fill the
        // levels and the spectrum, but the beats and onsets in it are past and are not given.
        static std::array<float, rate> frames; // half a second, stereo
        const auto look = sound.read(since, frames.data(), rate / 2);
        const bool fresh = !analysis;
        if (fresh) {
            analysis = std::make_unique<music_listen::Analysis>(rate);
            hits.clear();
        }
        heard = true;
        if (!look.frames) return;
        std::vector<music_listen::Hit> reached;
        analysis->feed(frames.data(), static_cast<std::size_t>(look.frames), reached);
        since = look.from + look.frames;
        if (fresh) reached.clear();
        for (const auto& hit : reached) {
            if (hits.size() == most_hits) hits.erase(hits.begin());
            hits.push_back(hit);
        }
    } catch (...) {}
}

std::optional<music_listen::Levels> heard_levels() noexcept {
    ask();
    std::lock_guard lock(mutex);
    if (!heard || !analysis) return std::nullopt;
    return analysis->levels();
}
std::vector<float> heard_spectrum(int bands) noexcept {
    ask();
    try {
        std::lock_guard lock(mutex);
        if (heard && analysis) return analysis->spectrum(std::clamp(bands, 8, most_bands));
    } catch (...) {}
    return {};
}
std::optional<music_listen::Beat> heard_beat() noexcept {
    ask();
    std::lock_guard lock(mutex);
    if (!heard || !analysis) return std::nullopt;
    return analysis->beat();
}
std::vector<music_listen::Hit> take_hits() noexcept {
    ask();
    try {
        std::lock_guard lock(mutex);
        std::vector<music_listen::Hit> out;
        out.swap(hits);
        // (Kept while no plugin took them, as one asking for the levels keeps the analysis running: a plugin that
        // starts listening is not given a burst of the beats and onsets of the last moments.)
        if (analysis) std::erase_if(out, [now = analysis->now_ms()](const auto& hit) { return now - hit.at_ms > stale_ms; });
        return out;
    } catch (...) {}
    return {};
}
} // namespace dingosdk::game_listen
