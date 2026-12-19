#include "plugin_music.h"
#include "plugin_vorbis.h"
#include <Windows.h>
#include <xaudio2.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace dingosdk::plugin_sound {
namespace {
struct Output {
    HRESULT apartment{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    Microsoft::WRL::ComPtr<IXAudio2> engine;
    IXAudio2MasteringVoice* master{};

    bool ready() {
        if (master) return true;
        if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return false;
        if (FAILED(XAudio2Create(engine.ReleaseAndGetAddressOf()))) return false;
        return SUCCEEDED(engine->CreateMasteringVoice(&master));
    }
    ~Output() {
        if (master) master->DestroyVoice();
        engine.Reset();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
};
struct DestroySource {
    void operator()(IXAudio2SourceVoice* voice) const noexcept { voice->DestroyVoice(); }
};
using Source = std::unique_ptr<IXAudio2SourceVoice, DestroySource>;
Source source_of(unsigned channels, unsigned rate, float volume, float pitch, IXAudio2VoiceCallback* told = nullptr) {
    thread_local Output output;
    if (!output.ready()) return {};
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = static_cast<WORD>(channels);
    format.nSamplesPerSec = rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = static_cast<WORD>(channels * 2);
    format.nAvgBytesPerSec = rate * format.nBlockAlign;
    IXAudio2SourceVoice* raw{};
    if (FAILED(output.engine->CreateSourceVoice(&raw, &format, 0, 4.0f, told))) return {};
    Source source(raw);
    if (FAILED(source->SetVolume(volume)) || FAILED(source->SetFrequencyRatio(pitch))) return {};
    return source;
}
unsigned queued(IXAudio2SourceVoice& source) noexcept {
    XAUDIO2_VOICE_STATE state{};
    source.GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return state.BuffersQueued;
}
class Pcm final : public Music {
public:
    explicit Pcm(Source source) : source_(std::move(source)) {}
    bool playing() const noexcept override { return queued(*source_) != 0; }
    void set(float volume, float pitch) noexcept override {
        source_->SetVolume(volume);
        source_->SetFrequencyRatio(pitch);
    }

private:
    Source source_;
};
// An Ogg file: its thread keeps `blocks` blocks of it decoded ahead, and sleeps until the device is done with one.
class Ogg final : public Music, private IXAudio2VoiceCallback {
public:
    Ogg(std::shared_ptr<const plugins::StreamWave> file, bool loop, plugins::MusicLoop region) : file_(std::move(file)), loop_(loop) {
        if (loop) first_ = region.first, end_ = region.frames ? region.first + region.frames : file_->ogg_frames;
        else end_ = file_->ogg_frames;
    }
    ~Ogg() override {
        stop_.store(true, std::memory_order_release);
        if (wake_) SetEvent(wake_);
        if (thread_.joinable()) thread_.join();
        source_.reset(); // (after it nothing is told, and no block is read)
        if (wake_) CloseHandle(wake_);
    }
    bool start(float volume, float pitch) {
        wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!wake_) return false;
        source_ = source_of(file_->channels, file_->rate, volume, pitch, this);
        if (!source_ || FAILED(source_->Start())) return false;
        thread_ = std::thread([this] { feed(); });
        return true;
    }
    // (`done_` first: the last block is the device's before it is set.)
    bool playing() const noexcept override { return !done_.load(std::memory_order_acquire) || queued(*source_) != 0; }
    void set(float volume, float pitch) noexcept override {
        source_->SetVolume(volume);
        source_->SetFrequencyRatio(pitch);
    }

private:
    // Enough of them that nothing is missed at the highest pitch (4) with the computer busy.
    static constexpr std::size_t blocks = 4;
    static constexpr double block_seconds = 0.4;

    void feed() noexcept {
        try {
            std::string why;
            const auto sound = plugins::Vorbis::open(file_->ogg, why);
            const unsigned channels = file_->channels;
            bool more = sound != nullptr;
            for (auto& block : blocks_) block.resize(static_cast<std::size_t>(file_->rate * block_seconds) * channels);
            for (std::size_t next = 0; more; next = (next + 1) % blocks) {
                while (!stop_.load(std::memory_order_acquire) && queued(*source_) >= blocks) WaitForSingleObject(wake_, INFINITE);
                if (stop_.load(std::memory_order_acquire)) return;
                const auto frames = fill(*sound, blocks_[next], more);
                if (stop_.load(std::memory_order_acquire)) return;
                XAUDIO2_BUFFER buffer{};
                buffer.Flags = more ? 0u : XAUDIO2_END_OF_STREAM;
                buffer.pAudioData = reinterpret_cast<const BYTE*>(blocks_[next].data());
                buffer.AudioBytes = static_cast<UINT32>(frames * channels * sizeof(std::int16_t));
                if (!frames || FAILED(source_->SubmitSourceBuffer(&buffer))) break;
            }
        } catch (...) {
        }
        done_.store(true, std::memory_order_release);
    }
    // A block of it, over the loop's end and on from its start as often as that comes; how many frames, and no `more` after the last.
    std::size_t fill(plugins::Vorbis& sound, std::vector<std::int16_t>& block, bool& more) {
        const std::size_t channels = file_->channels, room = block.size() / channels;
        std::size_t made = 0;
        while (made < room && !stop_.load(std::memory_order_acquire)) { // (a loop of a few frames turns back thousands of times in a block)
            // (The first time through, the loop's start is kept as it is come to.)
            if (loop_ && !sound.kept() && at_ == first_) sound.keep(), since_ = 0;
            const auto until = loop_ && !sound.kept() ? first_ : end_;
            const auto want = std::min<std::size_t>(room - made, until - at_);
            const auto got = want ? sound.read(std::span(block).subspan(made * channels, want * channels)) : 0;
            made += got;
            at_ += static_cast<std::uint32_t>(got);
            since_ += got;
            if (got) continue;
            // (Its end, or where a damaged file breaks off. A loop with nothing in it is the end too.)
            if (!loop_ || !since_ || !sound.back()) {
                more = false;
                break;
            }
            at_ = first_;
            since_ = 0;
        }
        return made;
    }
    void STDMETHODCALLTYPE OnBufferEnd(void*) noexcept override { SetEvent(wake_); }
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}

    std::shared_ptr<const plugins::StreamWave> file_;
    bool loop_{};
    std::uint32_t first_{}, end_{}, at_{}; // frames: the loop's start, where it turns back (or ends), and where the decoder is
    std::size_t since_{};                  // frames decoded since it last turned back
    std::array<std::vector<std::int16_t>, blocks> blocks_;
    HANDLE wake_{};
    std::atomic<bool> stop_{}, done_{};
    Source source_;
    std::thread thread_;
};
}

std::unique_ptr<Music> play_pcm(std::span<const std::byte> samples, unsigned channels, unsigned rate, bool loop,
                                plugins::MusicLoop region, float volume, float pitch) {
    auto source = source_of(channels, rate, volume, pitch);
    if (!source) return {};
    XAUDIO2_BUFFER buffer{};
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    buffer.pAudioData = reinterpret_cast<const BYTE*>(samples.data());
    buffer.AudioBytes = static_cast<UINT32>(samples.size());
    buffer.LoopCount = loop ? XAUDIO2_LOOP_INFINITE : 0;
    buffer.LoopBegin = region.first;
    buffer.LoopLength = region.frames;
    if (FAILED(source->SubmitSourceBuffer(&buffer)) || FAILED(source->Start())) return {};
    return std::make_unique<Pcm>(std::move(source));
}
std::unique_ptr<Music> play_music(std::shared_ptr<const plugins::StreamWave> file, bool loop, plugins::MusicLoop region, float volume, float pitch) {
    if (file->ogg.empty()) return play_pcm(std::as_bytes(file->pcm), file->channels, file->rate, loop, region, volume, pitch);
    try {
        auto music = std::make_unique<Ogg>(std::move(file), loop, region);
        if (music->start(volume, pitch)) return music;
    } catch (...) { // (no thread to be had, or no memory)
    }
    return {};
}
}
