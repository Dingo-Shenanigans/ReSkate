#pragma once

namespace dingosdk::perf_presets {

struct Settings {
    int fps_cap{0};                    // 0 = off, -1 = match monitor, 30..500 = custom
    int gi_rate{0};                    // 0 = stock, 60, 30, 15
    bool disable_volumetric_clouds{false};
    bool disable_contact_shadows{false};
    bool disable_sss{false};
    bool disable_decals{false};
    bool disable_sun_shadows{false};
    int lod_mode{0};                   // 0 = stock, 1 = low, 2 = ultra-low
    int texture_pool_mb{0};            // 0 = stock, 1024, 768, 512 (converted to KB for TextureStreaming.PoolSize)
    bool operator==(const Settings&) const = default;
};

enum class Preset { stock, balanced, low_spec, potato, custom };

Settings current() noexcept;
Preset active_preset(const Settings& s) noexcept;
void update(const Settings& next) noexcept;
void apply_preset(Preset preset) noexcept;
void set_fps_cap(int cap) noexcept;

// Runs on the verified client update thread to load persisted settings and keep
// engine tweaks + Frostbite cvars synchronized.
void tick() noexcept;

} // namespace dingosdk::perf_presets
