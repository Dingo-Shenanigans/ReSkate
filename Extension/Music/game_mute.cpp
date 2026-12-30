#include "game_mute.h"
#include "Engine/Core/Log/logging.h"
#include <Windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dingosdk::game_mute {
namespace {
using Microsoft::WRL::ComPtr;
using logging::Channel;
using logging::Level;

struct Sound {
    std::mutex mutex;
    std::condition_variable wake;
    bool wanted{}; // muted, as asked
    bool worker{}; // the thread that does it is running
    std::filesystem::path note;
    // The sessions ReSkate muted and has not put back yet, this run's and any an earlier run left, as the
    // note has them. Only the worker changes it (and start, before there is one).
    std::set<std::wstring> owed;
    // Looks for owed sessions that were not there (a device unplugged, or a sound the game has not started
    // yet): after 40 the rest are left in the note, for the next start.
    int misses{};
    bool earlier{}; // what is owed was left by an earlier run
};
Sound& sound() {
    static auto* s = new Sound;
    return *s;
}

// Under Wine (Proton on Linux, CrossOver on macOS), as ntdll says. There, every look at the audio sessions leaks:
// MMDevAPI kept what each enumeration made, and a game looked at every few seconds grew by gigabytes. So under
// Wine the game's sound is left alone.
} // namespace
bool under_wine() noexcept {
    static const bool wine = [] {
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll && (GetProcAddress(ntdll, "wine_get_version") || GetProcAddress(ntdll, "wine_get_host_version"));
    }();
    return wine;
}

namespace {
// Every audio session of this process on every playback device, given to `each` with its session
// identifier: the name Windows keeps its volume and mute under from one run to the next.
template <typename Each> void our_sessions(Each&& each) {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDeviceCollection> outputs;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) ||
        FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &outputs)))
        return;
    UINT device_count{};
    outputs->GetCount(&device_count);
    const DWORD self = GetCurrentProcessId();
    for (UINT d = 0; d < device_count; ++d) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(outputs->Item(d, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) ||
            FAILED(manager->GetSessionEnumerator(&sessions)))
            continue;
        int count{};
        sessions->GetCount(&count);
        for (int i = 0; i < count; ++i) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> detail;
            ComPtr<ISimpleAudioVolume> volume;
            DWORD owner{};
            LPWSTR id{};
            if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&detail)) || FAILED(detail->GetProcessId(&owner)) || owner != self ||
                FAILED(control.As(&volume)) || FAILED(detail->GetSessionIdentifier(&id)) || !id)
                continue;
            std::wstring name(id);
            CoTaskMemFree(id);
            each(name, volume.Get());
        }
    }
}

// Whether the note's folder takes a file: a mute is only made where it can be written down.
bool note_writable(const std::filesystem::path& note) {
    std::error_code error;
    std::filesystem::create_directories(note.parent_path(), error);
    auto probe = note; // (not the worker's .tmp, which it may be writing just now)
    probe += ".probe";
    const bool ok = static_cast<bool>(std::ofstream(probe, std::ios::binary | std::ios::trunc));
    std::filesystem::remove(probe, error);
    return ok;
}

void work(Sound& s);
void worker() noexcept {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto& s = sound();
    try {
        work(s);
    } catch (...) {
        // (A thread of its own: an exception out of it would end the game.) The next set() starts another.
        try {
            logging::log(Level::warning, Channel::plugins, "Plugins: the game's sound could not be changed.");
            std::lock_guard lock(s.mutex);
            s.worker = false;
        } catch (...) {
        }
    }
    if (SUCCEEDED(com)) CoUninitialize();
}
void work(Sound& s) {
    for (;;) {
        bool wanted{};
        std::filesystem::path note;
        std::set<std::wstring> owed;
        {
            std::lock_guard lock(s.mutex);
            wanted = s.wanted;
            note = s.note;
            owed = s.owed;
        }
        const auto before = owed;
        if (wanted) {
            // Each of the game's sessions not muted yet is written down first, then muted; one already muted
            // and not ReSkate's is the player's own, left alone (and never unmuted by ReSkate).
            struct Session {
                std::wstring id;
                ComPtr<ISimpleAudioVolume> volume;
            };
            std::vector<Session> to_mute;
            our_sessions([&](const std::wstring& id, ISimpleAudioVolume* volume) {
                BOOL already{};
                if (FAILED(volume->GetMute(&already))) return;
                if (!already) to_mute.push_back({id, volume});
            });
            auto noted = owed;
            for (const auto& session : to_mute) noted.insert(session.id);
            const bool written = noted == owed || write_note(note, noted);
            if (written) {
                owed = std::move(noted);
                for (const auto& session : to_mute) session.volume->SetMute(TRUE, nullptr);
            } else if (!to_mute.empty()) {
                logging::log(Level::warning, Channel::plugins, "Plugins: the game's sound was not muted; the note that puts it back cannot be written.");
            }
        } else if (!owed.empty()) {
            our_sessions([&](const std::wstring& id, ISimpleAudioVolume* volume) {
                if (owed.contains(id) && SUCCEEDED(volume->SetMute(FALSE, nullptr))) owed.erase(id);
            });
            if (owed != before) write_note(note, owed);
        }
        std::unique_lock lock(s.mutex);
        s.owed = owed;
        if (!wanted && owed.empty() && s.earlier) {
            s.earlier = false;
            logging::log(Level::info, Channel::plugins, "Plugins: the game's sound, left muted last time, is on again.");
        }
        if (!wanted) s.misses = owed.empty() ? 0 : s.misses + 1;
        // Done: nothing asked and nothing owed; or what is owed was not found in 40 looks (2 minutes), which
        // the note keeps for the next start.
        if (!s.wanted && (s.owed.empty() || s.misses >= 40)) {
            s.worker = false;
            break;
        }
        // While muted it looks again now and then, for a sound the game starts meanwhile; a change of what is
        // asked is done at once.
        s.wake.wait_for(lock, std::chrono::milliseconds(wanted ? 1500 : 3000), [&] { return s.wanted != wanted; });
    }
}

// With the lock held: the worker started when there is something for it to do.
void wake(Sound& s) {
    if (s.worker) {
        s.wake.notify_all();
        return;
    }
    if (!s.wanted && s.owed.empty()) return;
    s.misses = 0;
    s.worker = true;
    try {
        std::thread(worker).detach();
    } catch (...) {
        s.worker = false;
    }
}
} // namespace

void start(const std::filesystem::path& note) noexcept {
    try {
        auto& s = sound();
        std::lock_guard lock(s.mutex);
        if (!s.note.empty()) return;
        s.note = note;
        if (under_wine()) {
            // Never a look at the sessions (above); a note an older run left is put away.
            std::error_code error;
            std::filesystem::remove(note, error);
            return;
        }
        if (auto earlier = read_note(note)) {
            s.owed = std::move(*earlier);
            s.earlier = !s.owed.empty();
            if (s.owed.empty()) write_note(note, s.owed);
        }
        wake(s);
    } catch (...) {
    }
}

std::string set(bool muted) noexcept {
    try {
        auto& s = sound();
        std::lock_guard lock(s.mutex);
        if (under_wine()) return muted ? "the game's sound cannot be muted under Wine" : std::string{};
        if (s.wanted == muted) return {};
        if (muted && (s.note.empty() || !note_writable(s.note)))
            return "the game's sound cannot be muted: ReSkate cannot write down what it mutes";
        s.wanted = muted;
        s.misses = 0; // (a running worker looks for what is owed afresh)
        wake(s);
        return {};
    } catch (...) {
        return "the game's sound cannot be muted now";
    }
}
} // namespace dingosdk::game_mute
