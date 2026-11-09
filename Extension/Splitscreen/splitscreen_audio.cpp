#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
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

void update_audio_routing(ServiceContext& c, bool force) noexcept {
    const auto now_ms = current_time_ms();
    const bool ss_active = is_splitscreen_active_ctx(c);

    if (!ss_active) {
        // Splitscreen audio routing only applies while in an active splitscreen session.
        // During singleplayer, restore default stereo mix (1.0, 1.0) if previously altered.
        if (c.audio_initialized && (c.last_applied_left != 1.0f || c.last_applied_right != 1.0f)) {
            reset_audio_routing();
            c.last_applied_left = 1.0f;
            c.last_applied_right = 1.0f;
            c.last_audio_apply_ms = now_ms;
        }
        return;
    }

    const auto target_vols = compute_channel_volumes(c.audio_mode, c.is_guest, c.layout, c.audio_inverted);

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
                "[Splitscreen Audio] Applied {} Audio to '{}' (PID {}): Channel Matrix [L: {:.2f}, R: {:.2f}], Inverted={}, CenterMix={}",
                audio_mode_name(c.audio_mode), device_name, GetCurrentProcessId(),
                target_vols.left, target_vols.right,
                c.audio_inverted ? "true" : "false",
                is_center_mix_music_active() ? "Active" : "Disabled");
        } else {
            log_verbose("[Splitscreen Audio] [Verbose] Routine sync to '{}': Matrix [L: {:.2f}, R: {:.2f}] across {} active session(s)",
                device_name, target_vols.left, target_vols.right, sessions_count);
        }
    }
}

void reset_audio_routing() noexcept {
    std::string device_name;
    std::size_t sessions = 0;
    apply_wasapi_channel_volumes(1.0f, 1.0f, device_name, sessions);
    auto& c = ctx();
    c.last_applied_left = 1.0f;
    c.last_applied_right = 1.0f;
    c.last_audio_apply_ms = current_time_ms();
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen Audio] Restored default stereo mix [L: 1.00, R: 1.00] on '{}'", device_name);
}

bool is_center_mix_music_active() noexcept {
    return g_splitscreen_active.load(std::memory_order_relaxed) &&
           (g_audio_mode.load(std::memory_order_relaxed) == AudioMode::spatial_pan);
}

void process_music_stream(void* buffer, std::uint32_t frames, std::uint32_t channels) noexcept {
    if (!buffer || frames == 0 || channels < 2) return;
    if (!is_center_mix_music_active()) return;

    __try {
        const auto buf_addr = reinterpret_cast<std::uintptr_t>(buffer);
        const auto data = *reinterpret_cast<const std::uintptr_t*>(buf_addr + ac::buffer_data);
        const bool together = *reinterpret_cast<const std::uint8_t*>(buf_addr + ac::buffer_together) != 0;
        const auto stride = *reinterpret_cast<const std::uint16_t*>(buf_addr + ac::buffer_stride);
        if (!data || (together && stride < frames)) return;

        const auto channel = [&](std::uint32_t index) {
            return together ? reinterpret_cast<float*>(data + std::size_t{stride} * index * 4) : *reinterpret_cast<float**>(data + std::size_t{index} * 8);
        };
        float* const left = channel(0);
        float* const right = channel(1);
        if (!left || !right) return;

        downmix_stereo_to_mono(left, right, frames);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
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

bool is_center_mix_music_active() noexcept {
    return detail::is_center_mix_music_active();
}

void process_music_stream(void* buffer, std::uint32_t frames, std::uint32_t channels) noexcept {
    detail::process_music_stream(buffer, frames, channels);
}

} // namespace dingosdk::splitscreen
