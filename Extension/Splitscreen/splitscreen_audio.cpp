#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Extension/Music/local_music_playback.h"
#include "Extension/Settings/local_native_settings.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/local_native_settings.h"

#include <Windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "ole32.lib")

namespace dingosdk::splitscreen {
namespace detail {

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
    if (FAILED(device->OpenPropertyStore(STGM_READ, &store))) return "Default Audio Device";
    PROPVARIANT prop;
    PropVariantInit(&prop);
    std::string name = "Default Audio Device";
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &prop)) && prop.vt == VT_LPWSTR && prop.pwszVal) {
        name.clear();
        for (const wchar_t* p = prop.pwszVal; *p; ++p) {
            name.push_back((*p >= 0x20 && *p <= 0x7E) ? static_cast<char>(*p) : '?');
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
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) || !enumerator) {
        if (need_uninit) CoUninitialize();
        return false;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) || !device) {
            if (need_uninit) CoUninitialize();
            return false;
        }
    }
    out_device_name = get_device_name(device.get());

    ComPtr<IAudioSessionManager2> session_mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(&session_mgr))) || !session_mgr) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    auto apply_to_ctrl = [&](IAudioSessionControl* ctrl) {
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
            simple_vol->SetMute((left_volume <= 0.0f && right_volume <= 0.0f) ? TRUE : FALSE, nullptr);
        }
    };

    ComPtr<IAudioSessionControl> default_ctrl;
    if (SUCCEEDED(session_mgr->GetAudioSessionControl(nullptr, 0, &default_ctrl)) && default_ctrl) {
        apply_to_ctrl(default_ctrl.get());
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
                    apply_to_ctrl(ctrl.get());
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
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) || !enumerator) {
        if (need_uninit) CoUninitialize();
        return false;
    }
    ComPtr<IMMDevice> device;
    if ((FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) &&
        (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) || !device)) {
        if (need_uninit) CoUninitialize();
        return false;
    }
    ComPtr<IAudioSessionManager2> session_mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(&session_mgr))) || !session_mgr) {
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
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) || !enumerator) {
        if (need_uninit) CoUninitialize();
        return false;
    }
    ComPtr<IMMDevice> device;
    if ((FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) &&
        (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) || !device)) {
        if (need_uninit) CoUninitialize();
        return false;
    }
    ComPtr<IAudioSessionManager2> session_mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(&session_mgr))) || !session_mgr) {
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

static std::uintptr_t resolve_audio_group0(const ServiceContext& c) noexcept {
    const auto base = c.base ? c.base : profile_runtime::local_runtime().base;
    std::uintptr_t manager{}, begin{}, end{}, group0{};
    if (base && memory::peek(base + addr::local_native_settings::profile_settings_manager, manager) && manager &&
        memory::peek(manager, begin) && memory::peek(manager + 8, end) &&
        begin && end >= begin + 8 && memory::peek(begin, group0) && group0) {
        return group0;
    }
    return 0;
}

static void update_host_vo_routing(ServiceContext& c, bool mute_vo) noexcept {
    if (c.is_guest) return;
    try {
        const auto group0 = resolve_audio_group0(c);
        if (!group0 || !profile_runtime::native_settings().get || !profile_runtime::native_settings().set) return;
        if (mute_vo) {
            if (!c.host_vo_muted_for_spatial) {
                auto* vo_val = profile_runtime::native_settings().get(group0, "StoredGlobalAudioVO_V2");
                if (!vo_val) return;
                const auto cur = profile_runtime::native_setting_json(vo_val);
                if (cur && cur->is_number_integer()) {
                    const auto cur_vol = static_cast<std::int32_t>(cur->get<std::int64_t>());
                    c.saved_host_vo_volume = cur_vol;
                    if (cur_vol != 0) {
                        (void)profile_runtime::restore_native_setting(
                            group0, "StoredGlobalAudioVO_V2", vo_val->type, dingosdk::Json(std::int32_t{0}));
                    }
                    c.host_vo_muted_for_spatial = true;
                }
            }
        } else if (c.host_vo_muted_for_spatial) {
            if (c.saved_host_vo_volume >= 0) {
                if (auto* vo_val = profile_runtime::native_settings().get(group0, "StoredGlobalAudioVO_V2")) {
                    (void)profile_runtime::restore_native_setting(
                        group0, "StoredGlobalAudioVO_V2", vo_val->type, dingosdk::Json(c.saved_host_vo_volume));
                }
            }
            c.host_vo_muted_for_spatial = false;
            c.saved_host_vo_volume = -1;
        }
    } catch (...) {}
}

void update_audio_routing(ServiceContext& c, bool force) noexcept {
    try {
        const auto now_ms = current_time_ms();
        if (!is_splitscreen_active_ctx(c)) {
            if ((c.audio_initialized && (c.last_applied_left != 1.0f || c.last_applied_right != 1.0f || c.last_applied_master_vol != 1.0f)) ||
                c.host_vo_muted_for_spatial) {
                reset_audio_routing();
            }
            return;
        }

        const auto mask = active_players_mask(c);
        const std::uint32_t my_player_index = c.is_guest ? c.guest_slot : 0u;
        const auto target_vols = compute_channel_volumes(c.audio_mode, my_player_index, mask, c.layout, c.audio_inverted);
        const bool vols_changed = (std::fabs(target_vols.left - c.last_applied_left) > 0.001f ||
                                   std::fabs(target_vols.right - c.last_applied_right) > 0.001f);
        const bool periodic_refresh = (!c.audio_initialized || (now_ms - c.last_audio_apply_ms > 2500));
        const bool want_host_vo_mute = !c.is_guest && (c.audio_mode == AudioMode::spatial_pan);
        const bool vo_state_changed = !c.is_guest && (want_host_vo_mute != c.host_vo_muted_for_spatial);
        if (!force && !vols_changed && !periodic_refresh && !vo_state_changed) return;

        std::string device_name;
        std::size_t sessions_count = 0;
        if (apply_wasapi_channel_volumes(target_vols.left, target_vols.right, device_name, sessions_count)) {
            c.last_applied_left = target_vols.left;
            c.last_applied_right = target_vols.right;
            c.last_audio_apply_ms = now_ms;
            c.audio_initialized = true;
        }

        if (!c.is_guest) {
            float host_vol = 1.0f;
            if (query_wasapi_master_volume(host_vol) && c.ipc_state &&
                std::fabs(c.ipc_state->master_volume - host_vol) > 0.01f) {
                c.ipc_state->master_volume = host_vol;
                ++c.ipc_state->sequence;
            }
        } else if (c.ipc_state) {
            const float target_vol = c.ipc_state->master_volume;
            if (std::fabs(c.last_applied_master_vol - target_vol) > 0.01f || force) {
                if (apply_wasapi_master_volume(target_vol)) {
                    c.last_applied_master_vol = target_vol;
                }
            }
        }
        update_host_vo_routing(c, want_host_vo_mute);
    } catch (...) {}
}

void reset_audio_routing() noexcept {
    try {
        std::string device_name;
        std::size_t sessions = 0;
        apply_wasapi_channel_volumes(1.0f, 1.0f, device_name, sessions);
        apply_wasapi_master_volume(1.0f);
        auto& c = ctx();
        update_host_vo_routing(c, false);
        c.last_applied_left = 1.0f;
        c.last_applied_right = 1.0f;
        c.last_applied_master_vol = 1.0f;
        c.last_audio_apply_ms = current_time_ms();
    } catch (...) {}
}

void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept {
    auto& c = ctx();
    if (!c.ipc_state) return;
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&c.ipc_state->grab_playlist_id), static_cast<LONG>(playlist_id));
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&c.ipc_state->grab_sequence));
}

void apply_music_grab_on_host(std::uint32_t playlist_id) noexcept {
    (void)profile_runtime::bind_music_playlist_on_host(playlist_id);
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
    if (c.ipc_state) {
        c.ipc_state->audio_inverted = inverted;
        ++c.ipc_state->sequence;
    }
    if (detail::is_splitscreen_active_ctx(c)) {
        detail::update_audio_routing(c, true);
    }
}

void on_environmental_music_grabbed(std::uint32_t playlist_id) noexcept {
    detail::on_environmental_music_grabbed(playlist_id);
}

} // namespace dingosdk::splitscreen
