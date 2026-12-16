#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Extension/Music/local_music_playback.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Build/20260929/audio_core.h"

#include <Windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>

#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "ole32.lib")

namespace dingosdk::splitscreen {
namespace detail {

namespace ac = game::build::v20260929::audio_core;

template <class T>
struct ComPtr {
    T* p{nullptr};
    ~ComPtr() { if (p) p->Release(); }
    T** operator&() noexcept { return &p; }
    T* operator->() const noexcept { return p; }
    T* get() const noexcept { return p; }
    explicit operator bool() const noexcept { return p != nullptr; }
};

static std::string get_device_name(IMMDevice* device) noexcept {
    if (!device) return "Unknown Audio Device";
    ComPtr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &store))) {
        return "Default Audio Device";
    }
    PROPVARIANT prop;
    PropVariantInit(&prop);
    std::string name = "Default Audio Device";
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &prop))) {
        if (prop.vt == VT_LPWSTR && prop.pwszVal) {
            std::wstring wide(prop.pwszVal);
            name.clear();
            for (const wchar_t ch : wide) {
                if (ch >= 0x20 && ch <= 0x7E) {
                    name.push_back(static_cast<char>(ch));
                } else if (ch > 0) {
                    name.push_back('?');
                }
            }
        }
    }
    PropVariantClear(&prop);
    return name;
}

static bool apply_wasapi_channel_volumes(float left_volume, float right_volume, std::string& out_device_name, std::size_t& out_sessions_affected) noexcept {
    out_sessions_affected = 0;
    out_device_name = "Default Audio Endpoint";

    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || !device) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
    }
    if (FAILED(hr) || !device) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    out_device_name = get_device_name(device.get());

    ComPtr<IAudioSessionManager2> session_mgr;
    hr = device->Activate(
        __uuidof(IAudioSessionManager2),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(&session_mgr));
    if (FAILED(hr) || !session_mgr) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    // 1. Apply to the default audio session for this process
    ComPtr<IAudioSessionControl> default_ctrl;
    if (SUCCEEDED(session_mgr->GetAudioSessionControl(nullptr, 0, &default_ctrl)) && default_ctrl) {
        ComPtr<IChannelAudioVolume> channel_vol;
        if (SUCCEEDED(default_ctrl->QueryInterface(__uuidof(IChannelAudioVolume), reinterpret_cast<void**>(&channel_vol))) && channel_vol) {
            UINT32 channel_count = 0;
            if (SUCCEEDED(channel_vol->GetChannelCount(&channel_count)) && channel_count >= 2) {
                channel_vol->SetChannelVolume(0, left_volume, nullptr);
                channel_vol->SetChannelVolume(1, right_volume, nullptr);
                for (UINT32 ch = 2; ch < channel_count; ++ch) {
                    channel_vol->SetChannelVolume(ch, (left_volume == 0.0f || right_volume == 0.0f) ? 0.0f : 1.0f, nullptr);
                }
                ++out_sessions_affected;
            }
        }
        ComPtr<ISimpleAudioVolume> simple_vol;
        if (SUCCEEDED(default_ctrl->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&simple_vol))) && simple_vol) {
            const BOOL mute = (left_volume <= 0.0f && right_volume <= 0.0f) ? TRUE : FALSE;
            simple_vol->SetMute(mute, nullptr);
        }
    }

    // 2. Enumerate all active audio sessions matching our PID to catch explicit sessions
    ComPtr<IAudioSessionEnumerator> session_enum;
    if (SUCCEEDED(session_mgr->GetSessionEnumerator(&session_enum)) && session_enum) {
        int session_count = 0;
        if (SUCCEEDED(session_enum->GetCount(&session_count))) {
            const DWORD my_pid = GetCurrentProcessId();
            for (int i = 0; i < session_count; ++i) {
                ComPtr<IAudioSessionControl> ctrl;
                if (FAILED(session_enum->GetSession(i, &ctrl)) || !ctrl) continue;

                ComPtr<IAudioSessionControl2> ctrl2;
                if (FAILED(ctrl->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&ctrl2))) || !ctrl2) continue;

                DWORD session_pid = 0;
                if (SUCCEEDED(ctrl2->GetProcessId(&session_pid)) && session_pid == my_pid) {
                    ComPtr<IChannelAudioVolume> channel_vol;
                    if (SUCCEEDED(ctrl->QueryInterface(__uuidof(IChannelAudioVolume), reinterpret_cast<void**>(&channel_vol))) && channel_vol) {
                        UINT32 channel_count = 0;
                        if (SUCCEEDED(channel_vol->GetChannelCount(&channel_count)) && channel_count >= 2) {
                            channel_vol->SetChannelVolume(0, left_volume, nullptr);
                            channel_vol->SetChannelVolume(1, right_volume, nullptr);
                            for (UINT32 ch = 2; ch < channel_count; ++ch) {
                                channel_vol->SetChannelVolume(ch, (left_volume == 0.0f || right_volume == 0.0f) ? 0.0f : 1.0f, nullptr);
                            }
                            ++out_sessions_affected;
                        }
                    }
                    ComPtr<ISimpleAudioVolume> simple_vol;
                    if (SUCCEEDED(ctrl->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&simple_vol))) && simple_vol) {
                        const BOOL mute = (left_volume <= 0.0f && right_volume <= 0.0f) ? TRUE : FALSE;
                        simple_vol->SetMute(mute, nullptr);
                    }
                }
            }
        }
    }

    if (need_uninit) CoUninitialize();
    return true;
}

bool query_wasapi_master_volume(float& out_volume) noexcept {
    out_volume = 1.0f;
    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || !device) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
    }
    if (FAILED(hr) || !device) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IAudioSessionManager2> session_mgr;
    hr = device->Activate(
        __uuidof(IAudioSessionManager2),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(&session_mgr));
    if (FAILED(hr) || !session_mgr) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IAudioSessionControl> default_ctrl;
    if (SUCCEEDED(session_mgr->GetAudioSessionControl(nullptr, 0, &default_ctrl)) && default_ctrl) {
        ComPtr<ISimpleAudioVolume> simple_vol;
        if (SUCCEEDED(default_ctrl->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&simple_vol))) && simple_vol) {
            float vol = 1.0f;
            if (SUCCEEDED(simple_vol->GetMasterVolume(&vol))) {
                out_volume = vol;
                if (need_uninit) CoUninitialize();
                return true;
            }
        }
    }

    if (need_uninit) CoUninitialize();
    return false;
}

bool apply_wasapi_master_volume(float volume) noexcept {
    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || !device) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
    }
    if (FAILED(hr) || !device) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IAudioSessionManager2> session_mgr;
    hr = device->Activate(
        __uuidof(IAudioSessionManager2),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(&session_mgr));
    if (FAILED(hr) || !session_mgr) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    ComPtr<IAudioSessionControl> default_ctrl;
    if (SUCCEEDED(session_mgr->GetAudioSessionControl(nullptr, 0, &default_ctrl)) && default_ctrl) {
        ComPtr<ISimpleAudioVolume> simple_vol;
        if (SUCCEEDED(default_ctrl->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&simple_vol))) && simple_vol) {
            simple_vol->SetMasterVolume(volume, nullptr);
        }
    }

    ComPtr<IAudioSessionEnumerator> session_enum;
    if (SUCCEEDED(session_mgr->GetSessionEnumerator(&session_enum)) && session_enum) {
        int session_count = 0;
        if (SUCCEEDED(session_enum->GetCount(&session_count))) {
            const DWORD my_pid = GetCurrentProcessId();
            for (int i = 0; i < session_count; ++i) {
                ComPtr<IAudioSessionControl> ctrl;
                if (FAILED(session_enum->GetSession(i, &ctrl)) || !ctrl) continue;

                ComPtr<IAudioSessionControl2> ctrl2;
                if (FAILED(ctrl->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&ctrl2))) || !ctrl2) continue;

                DWORD session_pid = 0;
                if (SUCCEEDED(ctrl2->GetProcessId(&session_pid)) && session_pid == my_pid) {
                    ComPtr<ISimpleAudioVolume> simple_vol;
                    if (SUCCEEDED(ctrl->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&simple_vol))) && simple_vol) {
                        simple_vol->SetMasterVolume(volume, nullptr);
                    }
                }
            }
        }
    }

    if (need_uninit) CoUninitialize();
    return true;
}

void update_audio_routing(ServiceContext& c, bool force) noexcept {
    const auto now_ms = current_time_ms();
    const bool ss_active = is_splitscreen_active_ctx(c);

    if (!ss_active) {
        // Splitscreen audio routing only applies while in an active splitscreen session.
        // During singleplayer, restore default stereo mix (1.0, 1.0) and master volume if not yet initialized or altered.
        if (!c.audio_initialized || c.last_applied_left != 1.0f || c.last_applied_right != 1.0f || c.last_applied_master_vol != 1.0f) {
            reset_audio_routing();
            c.audio_initialized = true;
            c.last_applied_left = 1.0f;
            c.last_applied_right = 1.0f;
            c.last_applied_master_vol = 1.0f;
            c.last_audio_apply_ms = now_ms;
        }
        return;
    }

    const std::uint32_t my_player_index = c.is_guest ? c.guest_slot : 0;
    const auto active_mask = active_players_mask(c);
    const std::uint32_t active_count = static_cast<std::uint32_t>(total_active_players(c));
    const auto target_vols = compute_channel_volumes(
        c.audio_mode,
        my_player_index,
        active_mask,
        c.layout,
        c.audio_inverted);

    const bool vols_changed = (std::fabs(target_vols.left - c.last_applied_left) > 0.001f ||
                               std::fabs(target_vols.right - c.last_applied_right) > 0.001f);
    const bool periodic_refresh = (!c.audio_initialized || (now_ms - c.last_audio_apply_ms > 2500));

    if (!force && !vols_changed && !periodic_refresh) {
        return;
    }

    std::string device_name;
    std::size_t sessions_count = 0;
    const bool ok = apply_wasapi_channel_volumes(target_vols.left, target_vols.right, device_name, sessions_count);

    if (ok) {
        c.last_applied_left = target_vols.left;
        c.last_applied_right = target_vols.right;
        c.last_audio_apply_ms = now_ms;
        c.audio_initialized = true;

        if (vols_changed || force) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen Audio] Applied {} Audio to '{}' (Player {}, PID {}): Channel Matrix [L: {:.2f}, R: {:.2f}] (Active Players: {}), Inverted={}",
                audio_mode_name(c.audio_mode), device_name, my_player_index + 1, GetCurrentProcessId(),
                target_vols.left, target_vols.right, active_count,
                c.audio_inverted ? "true" : "false");
        } else {
            log_verbose("[Splitscreen Audio] [Verbose] Routine sync to '{}' (Player {}): Matrix [L: {:.2f}, R: {:.2f}] across {} active session(s)",
                device_name, my_player_index + 1, target_vols.left, target_vols.right, sessions_count);
        }
    }

    // Dynamic live master volume synchronization (Slice 3.6)
    if (!c.is_guest) {
        float host_vol = 1.0f;
        if (query_wasapi_master_volume(host_vol)) {
            if (c.ipc_state && std::fabs(c.ipc_state->master_volume - host_vol) > 0.01f) {
                c.ipc_state->master_volume = host_vol;
                ++c.ipc_state->sequence;
            }
        }
    } else {
        if (c.ipc_state) {
            const float target_vol = c.ipc_state->master_volume;
            if (std::fabs(c.last_applied_master_vol - target_vol) > 0.01f || force) {
                if (apply_wasapi_master_volume(target_vol)) {
                    c.last_applied_master_vol = target_vol;
                    log_verbose("[Splitscreen Audio] Mirrored Host Master Volume: {:.2f}", target_vol);
                }
            }
        }
    }
}

void reset_audio_routing() noexcept {
    std::string device_name;
    std::size_t sessions = 0;
    apply_wasapi_channel_volumes(1.0f, 1.0f, device_name, sessions);
    apply_wasapi_master_volume(1.0f);
    auto& c = ctx();
    c.last_applied_left = 1.0f;
    c.last_applied_right = 1.0f;
    c.last_applied_master_vol = 1.0f;
    c.last_audio_apply_ms = current_time_ms();
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen Audio] Restored default stereo mix [L: 1.00, R: 1.00] on '{}'", device_name);
}

void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept {
    auto& c = ctx();
    if (!c.ipc_state) return;
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&c.ipc_state->grab_playlist_id), static_cast<LONG>(playlist_id));
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&c.ipc_state->grab_sequence));
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen Audio] Guest grabbed environmental music (Playlist ID: 0x{:X}), signaled Host via IPC", playlist_id);
}

void apply_music_grab_on_host(std::uint32_t playlist_id) noexcept {
    const bool ok = profile_runtime::bind_music_playlist_on_host(playlist_id);
    if (ok) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen Audio] Host bound soundtrack player to grabbed Playlist ID: 0x{:X}", playlist_id);
    } else {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen Audio] Could not bind soundtrack player to Playlist ID: 0x{:X} on Host", playlist_id);
    }
}

} // namespace detail

bool is_audio_inverted() noexcept {
    auto& c = detail::ctx();
    std::lock_guard lock(c.mutex);
    return c.audio_inverted;
}

void set_audio_inverted(bool inverted) noexcept {
    auto& c = detail::ctx();
    std::lock_guard lock(c.mutex);
    if (c.audio_inverted == inverted) return;
    c.audio_inverted = inverted;
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO_INVERTED", inverted ? L"1" : L"0");
    if (c.ipc_state) {
        c.ipc_state->audio_inverted = inverted;
        ++c.ipc_state->sequence;
    }
    detail::update_audio_routing(c, true);
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen Audio] Audio channel inversion set to {}", inverted ? "ON" : "OFF");
}

void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept {
    detail::on_environmental_music_grabbed(playlist_id);
}

void apply_music_grab_on_host(std::uint32_t playlist_id) noexcept {
    detail::apply_music_grab_on_host(playlist_id);
}

} // namespace dingosdk::splitscreen
