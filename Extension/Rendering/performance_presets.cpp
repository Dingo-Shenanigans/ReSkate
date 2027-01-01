#include "performance_presets.h"
#include "frame_limiter.h"
#include "Engine/Core/Json/json.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Settings/engine_tweaks.h"
#include "Extension/Settings/named_settings.h"
#include <Windows.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dingosdk::perf_presets {
namespace {

constexpr std::uint64_t reapply_interval_ms = 2000;
constexpr std::uint64_t retry_interval_ms = 500;

struct State {
    std::mutex mutex;
    Settings settings;
    bool loaded{false};
    bool apply_dirty{false};
    bool persist_dirty{false};
    bool apply_incomplete{false};
    std::uint64_t last_apply_ms{0};
    std::optional<int> pending_fps_cap;
    std::optional<Settings> pending_full_update;
    std::unordered_set<std::string> overridden_cvars;
    bool gi_owned{false};
};

State& state() {
    static State s;
    return s;
}

int sanitize_fps_cap(int raw) noexcept {
    if (raw == frame_limiter::cap_off) return frame_limiter::cap_off;
    if (raw < 0) return frame_limiter::cap_match_monitor;
    return std::clamp(raw, frame_limiter::min_custom_fps, frame_limiter::max_custom_fps);
}

int sanitize_gi_rate(int raw) noexcept {
    switch (raw) {
    case 60:
    case 30:
    case 15: return raw;
    default: return 0;
    }
}

int sanitize_texture_pool(int raw) noexcept {
    switch (raw) {
    case 1024:
    case 768:
    case 512: return raw;
    default: return 0;
    }
}

Settings sanitize(Settings s) noexcept {
    s.fps_cap = sanitize_fps_cap(s.fps_cap);
    s.gi_rate = sanitize_gi_rate(s.gi_rate);
    s.lod_mode = std::clamp(s.lod_mode, 0, 2);
    s.texture_pool_mb = sanitize_texture_pool(s.texture_pool_mb);
    return s;
}

Settings preset_values(Preset preset, int fps_cap) noexcept {
    Settings s;
    s.fps_cap = sanitize_fps_cap(fps_cap);
    switch (preset) {
    case Preset::stock:
    case Preset::custom:
        break;
    case Preset::balanced:
        s.gi_rate = 30;
        s.disable_contact_shadows = true;
        s.disable_sss = true;
        break;
    case Preset::low_spec:
        s.gi_rate = 30;
        s.disable_contact_shadows = true;
        s.disable_sss = true;
        s.disable_volumetric_clouds = true;
        s.lod_mode = 1;
        s.texture_pool_mb = 768;
        break;
    case Preset::potato:
        s.gi_rate = 15;
        s.disable_volumetric_clouds = true;
        s.disable_contact_shadows = true;
        s.disable_sss = true;
        s.disable_decals = true;
        s.disable_sun_shadows = true;
        s.lod_mode = 2;
        s.texture_pool_mb = 512;
        break;
    }
    return s;
}

bool same_graphics(const Settings& a, const Settings& b) noexcept {
    return a.gi_rate == b.gi_rate &&
           a.disable_volumetric_clouds == b.disable_volumetric_clouds &&
           a.disable_contact_shadows == b.disable_contact_shadows &&
           a.disable_sss == b.disable_sss &&
           a.disable_decals == b.disable_decals &&
           a.disable_sun_shadows == b.disable_sun_shadows &&
           a.lod_mode == b.lod_mode &&
           a.texture_pool_mb == b.texture_pool_mb;
}

bool has_any_cvar_override(const Settings& s) noexcept {
    return s.disable_volumetric_clouds || s.disable_contact_shadows || s.disable_sss ||
           s.disable_decals || s.disable_sun_shadows || s.lod_mode != 0 || s.texture_pool_mb != 0;
}

int read_int(std::string_view key, int fallback) noexcept {
    const auto v = profile_runtime::local_value(key);
    if (!v) return fallback;
    if (v->is_number_integer()) return static_cast<int>(v->get<std::int64_t>());
    if (v->is_number_float()) return static_cast<int>(v->get<double>());
    return fallback;
}

bool read_bool(std::string_view key, bool fallback) noexcept {
    const auto v = profile_runtime::local_value(key);
    if (!v || !v->is_boolean()) return fallback;
    return v->get<bool>();
}

void persist(const Settings& s) noexcept {
    std::vector<std::pair<std::string, Json>> values;
    values.reserve(9);
    values.emplace_back("Perf.FpsCap", Json(static_cast<std::int64_t>(s.fps_cap)));
    values.emplace_back("Perf.GiRate", Json(static_cast<std::int64_t>(s.gi_rate)));
    values.emplace_back("Perf.DisableVolumetricClouds", Json(s.disable_volumetric_clouds));
    values.emplace_back("Perf.DisableContactShadows", Json(s.disable_contact_shadows));
    values.emplace_back("Perf.DisableSss", Json(s.disable_sss));
    values.emplace_back("Perf.DisableDecals", Json(s.disable_decals));
    values.emplace_back("Perf.DisableSunShadows", Json(s.disable_sun_shadows));
    values.emplace_back("Perf.LodMode", Json(static_cast<std::int64_t>(s.lod_mode)));
    values.emplace_back("Perf.TexturePoolMb", Json(static_cast<std::int64_t>(s.texture_pool_mb)));
    profile_runtime::set_local_values(values);
}

bool parse_double(std::string_view sv, double& out) noexcept {
    const char* begin = sv.data();
    const char* end = begin + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, out);
    return ec == std::errc{} && ptr == end;
}

bool cvar_matches(std::string_view current_val, std::string_view target_val) noexcept {
    if (current_val == target_val) return true;
    double va = 0.0, vb = 0.0;
    if (parse_double(current_val, va) && parse_double(target_val, vb)) {
        return std::fabs(va - vb) < 1e-4;
    }
    return false;
}

bool sync_cvar(std::unordered_set<std::string>& overridden, std::string_view name, std::string_view target, bool active) {
    if (active) {
        const auto cur = named_setting_value(name);
        if (cur && cvar_matches(*cur, target)) {
            overridden.emplace(name);
            return true;
        }
        const auto res = change_named_setting(name, target, false);
        if (!res.starts_with("error:")) {
            overridden.emplace(name);
            return true;
        }
        return false;
    }
    if (overridden.empty()) return true;
    const auto it = overridden.find(std::string(name));
    if (it != overridden.end()) {
        const auto res = change_named_setting(name, {}, true);
        if (!res.starts_with("error:") || !named_setting_value(name)) {
            overridden.erase(it);
            return true;
        }
        return false;
    }
    return true;
}

bool apply_all(const Settings& s, std::unordered_set<std::string>& overridden, bool& gi_owned) {
    bool all_ok = true;
    if (engine_tweaks::available(engine_tweaks::Tweak::gi)) {
        if (s.gi_rate > 0) {
            const double wanted = static_cast<double>(s.gi_rate);
            if (engine_tweaks::value(engine_tweaks::Tweak::gi) != wanted) {
                std::string error;
                if (engine_tweaks::set(engine_tweaks::Tweak::gi, wanted, error)) {
                    gi_owned = true;
                } else {
                    all_ok = false;
                }
            } else {
                gi_owned = true;
            }
        } else if (gi_owned) {
            std::string error;
            if (engine_tweaks::set(engine_tweaks::Tweak::gi, 0.0, error)) {
                gi_owned = false;
            } else {
                all_ok = false;
            }
        }
    }

    all_ok &= sync_cvar(overridden, "WorldRender.VolumetricCloudsEnabled", "0", s.disable_volumetric_clouds);
    all_ok &= sync_cvar(overridden, "WorldRender.CloudShadowEnable", "0", s.disable_volumetric_clouds);
    all_ok &= sync_cvar(overridden, "WorldRender.ScreenSpaceContactShadowsEnable", "0", s.disable_contact_shadows);
    all_ok &= sync_cvar(overridden, "WorldRender.SubSurfaceScatteringEnable", "0", s.disable_sss);
    all_ok &= sync_cvar(overridden, "WorldRender.DecalVolumeEnable", "0", s.disable_decals);
    all_ok &= sync_cvar(overridden, "WorldRender.ShadowmapsEnable", "0", s.disable_sun_shadows);

    all_ok &= sync_cvar(overridden, "Mesh.GlobalLodScale", s.lod_mode == 2 ? "0.4" : "0.65", s.lod_mode != 0);
    all_ok &= sync_cvar(overridden, "WorldRender.CullScreenAreaScale", s.lod_mode == 2 ? "2.2" : "1.5", s.lod_mode != 0);

    const std::string pool_kb = std::to_string(static_cast<std::int64_t>(s.texture_pool_mb) * 1024);
    all_ok &= sync_cvar(overridden, "TextureStreaming.OverridePoolSize", "1", s.texture_pool_mb > 0);
    all_ok &= sync_cvar(overridden, "TextureStreaming.PoolSize", pool_kb, s.texture_pool_mb > 0);
    return all_ok;
}

} // namespace

Settings current() noexcept {
    auto& st = state();
    std::lock_guard lock(st.mutex);
    return st.settings;
}

Preset active_preset(const Settings& s) noexcept {
    for (const Preset p : {Preset::stock, Preset::balanced, Preset::low_spec, Preset::potato}) {
        if (same_graphics(s, preset_values(p, s.fps_cap))) return p;
    }
    return Preset::custom;
}

void update(const Settings& next) noexcept {
    const Settings clean = sanitize(next);
    auto& st = state();
    {
        std::lock_guard lock(st.mutex);
        if (!st.loaded) {
            st.pending_full_update = clean;
            st.pending_fps_cap.reset();
        }
        st.settings = clean;
        st.apply_dirty = true;
        st.persist_dirty = true;
    }
    frame_limiter::set_cap(clean.fps_cap);
}

void apply_preset(Preset preset) noexcept {
    int fps_cap = 0;
    auto& st = state();
    {
        std::lock_guard lock(st.mutex);
        fps_cap = st.settings.fps_cap;
    }
    update(preset_values(preset, fps_cap));
}

void set_fps_cap(int cap) noexcept {
    const int clean_cap = sanitize_fps_cap(cap);
    auto& st = state();
    {
        std::lock_guard lock(st.mutex);
        if (!st.loaded) {
            st.pending_fps_cap = clean_cap;
            if (st.pending_full_update) st.pending_full_update->fps_cap = clean_cap;
        }
        st.settings.fps_cap = clean_cap;
        st.persist_dirty = true;
    }
    frame_limiter::set_cap(clean_cap);
}

void tick() noexcept {
    auto& st = state();
    Settings snapshot;
    std::unordered_set<std::string> overridden_copy;
    bool gi_owned_copy = false;
    bool should_apply = false;
    bool should_persist = false;
    const auto now_ms = GetTickCount64();

    {
        std::lock_guard lock(st.mutex);
        if (!st.loaded) {
            Settings loaded;
            loaded.fps_cap = read_int("Perf.FpsCap", 0);
            wchar_t env_buf[32]{};
            const DWORD env_len = GetEnvironmentVariableW(L"RESKATE_FPS_CAP", env_buf, 32);
            if (env_len > 0 && env_len < 32) {
                char narrow[32]{};
                int n = 0;
                for (DWORD i = 0; i < env_len; ++i) {
                    if (env_buf[i] > 127) { n = -1; break; }
                    narrow[n++] = static_cast<char>(env_buf[i]);
                }
                if (n > 0) {
                    int parsed = 0;
                    const auto [ptr, ec] = std::from_chars(narrow, narrow + n, parsed);
                    if (ec == std::errc{} && ptr == narrow + n &&
                        (parsed == 0 || parsed == -1 || (parsed >= 30 && parsed <= 500))) {
                        loaded.fps_cap = parsed;
                    }
                }
            }
            loaded.gi_rate = read_int("Perf.GiRate", 0);
            loaded.disable_volumetric_clouds = read_bool("Perf.DisableVolumetricClouds", false);
            loaded.disable_contact_shadows = read_bool("Perf.DisableContactShadows", false);
            loaded.disable_sss = read_bool("Perf.DisableSss", false);
            loaded.disable_decals = read_bool("Perf.DisableDecals", false);
            loaded.disable_sun_shadows = read_bool("Perf.DisableSunShadows", false);
            loaded.lod_mode = read_int("Perf.LodMode", 0);
            loaded.texture_pool_mb = read_int("Perf.TexturePoolMb", 0);

            if (st.pending_full_update) {
                loaded = *st.pending_full_update;
                st.pending_full_update.reset();
            }
            if (st.pending_fps_cap) {
                loaded.fps_cap = *st.pending_fps_cap;
                st.pending_fps_cap.reset();
            }

            st.settings = sanitize(loaded);
            st.loaded = true;
            st.apply_dirty = has_any_cvar_override(st.settings) || st.settings.gi_rate > 0;
            frame_limiter::set_cap(st.settings.fps_cap);
        }

        if (st.persist_dirty) {
            snapshot = st.settings;
            st.persist_dirty = false;
            should_persist = true;
        }

        const bool any_cvar = has_any_cvar_override(st.settings) || !st.overridden_cvars.empty();
        const std::uint64_t interval = st.apply_incomplete ? retry_interval_ms : reapply_interval_ms;
        if (st.apply_dirty || ((any_cvar || st.apply_incomplete) && now_ms - st.last_apply_ms >= interval)) {
            snapshot = st.settings;
            overridden_copy = st.overridden_cvars;
            gi_owned_copy = st.gi_owned;
            st.apply_dirty = false;
            st.last_apply_ms = now_ms;
            should_apply = true;
        }
    }

    if (should_persist) {
        persist(snapshot);
    }

    if (!should_apply) return;

    const bool all_ok = apply_all(snapshot, overridden_copy, gi_owned_copy);

    std::lock_guard lock(st.mutex);
    st.overridden_cvars = std::move(overridden_copy);
    st.gi_owned = gi_owned_copy;
    st.apply_incomplete = !all_ok;
}

} // namespace dingosdk::perf_presets
