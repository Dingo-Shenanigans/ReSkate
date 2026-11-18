#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/local_native_settings.h"
#include "Extension/Rendering/graphics_labels.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Extension/Settings/local_native_settings.h"
#include "Extension/Settings/named_settings.h"
#include "Launcher/game_settings.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <Windows.h>

namespace dingosdk::splitscreen {
namespace detail {

bool detect_system_hdr() noexcept {
    wchar_t env_hdr[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_HDR", env_hdr, 8) > 0) {
        return env_hdr[0] == L'1';
    }
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_HDR", env_hdr, 8) > 0) {
        return env_hdr[0] == L'1';
    }

    const auto ns1 = named_setting_value("RenderDevice.HdrEnable");
    if (ns1.has_value()) {
        if (*ns1 == "1" || *ns1 == "true" || *ns1 == "True") return true;
        if (*ns1 == "0" || *ns1 == "false" || *ns1 == "False") return false;
    }
    const auto ns2 = named_setting_value("Render.HdrEnable");
    if (ns2.has_value()) {
        if (*ns2 == "1" || *ns2 == "true" || *ns2 == "True") return true;
        if (*ns2 == "0" || *ns2 == "false" || *ns2 == "False") return false;
    }

    auto& s = profile_runtime::local_runtime();
    std::uintptr_t manager{}, begin{}, end{}, group0{};
    if (s.base && memory::peek(s.base + addr::local_native_settings::profile_settings_manager, manager) && manager &&
        memory::peek(manager, begin) && memory::peek(manager + 8, end) &&
        begin && end >= begin + 8 && memory::peek(begin, group0) && group0) {
        if (profile_runtime::native_settings().get) {
            auto* val = profile_runtime::native_settings().get(group0, "HDR");
            if (val) {
                auto j = profile_runtime::native_setting_json(val);
                if (j && j->is_boolean()) {
                    return j->get<bool>();
                }
            }
        }
    }

    try {
        std::wstring local_app(32768, L'\0');
        const auto len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app.data(), 32768);
        if (len > 0) {
            local_app.resize(len);
            const std::filesystem::path host_data = std::filesystem::path(local_app) / L"ReSkate" / L"Game" / L"Skate" / L"data";
            std::error_code ec;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(host_data, ec)) {
                if (entry.is_regular_file() && entry.path().filename() == L"DATA") {
                    std::ifstream df(entry.path(), std::ios::binary);
                    std::vector<char> buffer((std::istreambuf_iterator<char>(df)), std::istreambuf_iterator<char>());
                    for (std::size_t i = 0; i + 5 < buffer.size(); ++i) {
                        if (buffer[i] == 'H' && buffer[i+1] == 'D' && buffer[i+2] == 'R') {
                            if (i >= 1 && static_cast<unsigned char>(buffer[i-1]) == 3) {
                                const unsigned char val = static_cast<unsigned char>(buffer[i+4]);
                                if (val <= 1) return val == 1;
                            }
                        }
                    }
                }
            }
        }
    } catch (...) {}

    return false;
}

std::size_t resolve_target_monitor_index(const ServiceContext& c, bool for_guest) noexcept {
    const auto monitors = enumerate_monitors();
    return resolve_monitor_index_for_layout(c.layout, monitors.size(), c.p1_monitor, c.p2_monitor, for_guest);
}

bool resolve_hdr_for_role(const ServiceContext& c, bool for_guest) noexcept {
    const std::size_t idx = std::min<std::size_t>(resolve_target_monitor_index(c, for_guest), kMaxMonitors - 1);
    const bool want_hdr = c.monitor_hdr[idx];
    if (want_hdr && !is_monitor_windows_hdr_enabled(idx)) {
        log_verbose("[Splitscreen] [Graphics] Monitor {} has Windows HDR disabled; forcing SDR for role={}",
            idx + 1, for_guest ? "Guest" : "Host");
        return false;
    }
    return want_hdr;
}

static const char* preset_to_tier_key(std::string_view preset) noexcept {
    if (preset == "Custom") return "Custom";
    if (preset == "Ultra" || preset == "global_graphics_quality_ultra") return "global_graphics_quality_ultra";
    if (preset == "High" || preset == "global_graphics_quality_high") return "global_graphics_quality_high";
    if (preset == "Medium" || preset == "global_graphics_quality_medium") return "global_graphics_quality_medium";
    return "global_graphics_quality_low";
}

static std::string tier_key_to_preset(std::string_view key) noexcept {
    if (key == "Custom") return "Custom";
    if (key.find("ultra") != std::string_view::npos || key == "Ultra") return "Ultra";
    if (key.find("high") != std::string_view::npos || key == "High") return "High";
    if (key.find("medium") != std::string_view::npos || key == "Medium") return "Medium";
    if (key.find("low") != std::string_view::npos || key == "Low") return "Low";
    return {};
}

static const char* fps_to_tier_key(std::string_view fps) noexcept {
    if (fps.find("30") != std::string_view::npos) return "target_30_present_tltr";
    return "target_60_present_tltr";
}

static std::string tier_key_to_fps(std::string_view key) noexcept {
    if (key.find("30") != std::string_view::npos) return "30 FPS";
    return "60 FPS";
}

static const char* default_value_for_setting(const launcher_game_settings::Setting& setting, int level) noexcept {
    level = std::clamp(level, 0, 3);
    if (const char* lvl = launcher_game_settings::level_value(setting, level)) return lvl;
    const std::string_view name = setting.name;
    if (name == "Target Framerate") return "target_60_present_tltr";
    if (name == "VSync") return "v_sync_off";
    if (name == "Resolution Scale Enable") return "resolution_scaling_off";
    if (name == "Resolution") return "resolution_scale_1";
    if (name == "Frame Synthesis Mode") return "frame_synthesis_mode_none";
    if (name == "Frame Synthesis Quality DLSS") return "frame_synthesis_quality_dlss_quality";
    if (name == "Frame Synthesis Quality FSR") return "frame_synthesis_quality_fsr3_quality";
    if (name == "Frame Synthesis Quality XeSS") return "frame_synthesis_quality_xe_ss_quality";
    if (name == "Antialiasing") return "antialiasing_temporal";
    if (name == "GIBS") return "gibs_off";
    if (name == "Ambient Occlusion") {
        static constexpr const char* ao[4] = {"ambient_occlusion_off", "ambient_occlusion_ssao", "ambient_occlusion_gtao_half", "ambient_occlusion_gtao_full"};
        return ao[level];
    }
    if (name == "Depth of Field") {
        static constexpr const char* dof[4] = {"depth_of_field_off", "depth_of_field_low", "depth_of_field_medium", "depth_of_field_high"};
        return dof[level];
    }
    if (name == "Motion Blur") {
        static constexpr const char* mb[4] = {"motion_blur_off", "motion_blur_low", "motion_blur_medium", "motion_blur_high"};
        return mb[level];
    }
    if (!setting.choices.empty()) return setting.choices[0].value;
    return "";
}

static std::string ensure_complete_options(std::string_view base_options, std::string_view preset, std::string_view target_fps) {
    launcher_game_settings::Options raw_opts;
    try {
        raw_opts = launcher_game_settings::parse_options(base_options);
    } catch (...) {}

    // Deduplicate keys (later entries win, normalize "Graphics Quality" -> preset_name)
    launcher_game_settings::Options opts;
    for (const auto& item : raw_opts) {
        std::string key = (item.name == "Graphics Quality")
            ? std::string(launcher_game_settings::preset_name)
            : item.name;
        bool found = false;
        for (auto& existing : opts) {
            if (existing.name == key) {
                if (!item.value.empty()) existing.value = item.value;
                found = true;
                break;
            }
        }
        if (!found) {
            opts.push_back({std::move(key), item.value});
        }
    }

    const int level = (preset == "Ultra") ? 3 : (preset == "High") ? 2 : (preset == "Medium") ? 1 : 0;
    const auto set_or_add = [&](std::string_view name, std::string_view val, bool overwrite) {
        for (auto& item : opts) {
            if (item.name == name) {
                if (overwrite || item.value.empty()) item.value = std::string(val);
                return;
            }
        }
        opts.push_back({std::string(name), std::string(val)});
    };

    for (const auto& setting : launcher_game_settings::graphics_options()) {
        set_or_add(setting.name, default_value_for_setting(setting, level), false);
    }

    if (!target_fps.empty()) {
        const char* tf_val = "target_60_present_tltr";
        const char* sim_val = "target_60_sim";
        if (target_fps == "30 FPS") {
            tf_val = "target_30_present_tltr";
            sim_val = "target_30_sim";
        } else if (target_fps == "120 FPS") {
            tf_val = "target_uncapped_present_tltr";
            sim_val = "target_60_sim";
        }
        set_or_add("Target Framerate", tf_val, true);
        set_or_add("Target Simulation", sim_val, true);
    }

    if (preset == "Custom") {
        set_or_add(launcher_game_settings::preset_name, launcher_game_settings::preset_custom, true);
    } else if (!preset.empty()) {
        set_or_add(launcher_game_settings::preset_name, preset_to_tier_key(preset), true);
    } else {
        set_or_add(launcher_game_settings::preset_name, "global_graphics_quality_low", false);
    }

    try {
        return launcher_game_settings::join_options(opts);
    } catch (...) {
        return std::string(base_options);
    }
}

static void capture_singleplayer_state(
    const ServiceContext& c,
    std::string& out_preset,
    std::string& out_fps,
    std::string& out_options_str,
    bool& out_hdr) noexcept
{
    out_preset.clear();
    out_fps.clear();
    out_options_str.clear();
    out_hdr = detect_system_hdr();

    // 1. Load baseline from singleplayer profile container on disk
    try {
        const auto sp_dir = singleplayer_profile_container_path();
        if (!sp_dir.empty()) {
            const auto saved = launcher_game_settings::load(sp_dir);
            if (!saved.folders.empty()) {
                const auto it_opts = saved.values.find(launcher_game_settings::options_key);
                if (it_opts != saved.values.end() && std::holds_alternative<std::string>(it_opts->second)) {
                    out_options_str = std::get<std::string>(it_opts->second);
                }
                const auto it_hdr = saved.values.find("HDR");
                if (it_hdr != saved.values.end() && std::holds_alternative<bool>(it_hdr->second)) {
                    out_hdr = std::get<bool>(it_hdr->second);
                }
            }
        }
    } catch (...) {}

    launcher_game_settings::Options opts;
    try {
        opts = launcher_game_settings::parse_options(out_options_str);
    } catch (...) {}

    const auto set_opt = [&](std::string_view name, std::string_view val) {
        if (val.empty()) return;
        for (auto& o : opts) {
            if (o.name == name) {
                o.value = std::string(val);
                return;
            }
        }
        opts.push_back({std::string(name), std::string(val)});
    };

    // 2. If singleplayer is currently active in memory on Host, overlay live TierManager values
    if (!c.is_guest && !c.graphics_overridden) {
        const auto live_preset_key = read_tier_user_setting("Global Graphics Quality");
        if (!live_preset_key.empty()) {
            set_opt("Global Graphics Quality", live_preset_key);
            out_preset = tier_key_to_preset(live_preset_key);
        }
        for (const auto& setting : launcher_game_settings::graphics_options()) {
            auto live_val = read_tier_user_setting(setting.name);
            if (!live_val.empty()) {
                set_opt(setting.name, live_val);
            }
        }
    }

    std::string fallback_sim_fps;
    for (const auto& opt : opts) {
        if (opt.name == "Global Graphics Quality" || opt.name == "Graphics Quality") {
            const auto p = tier_key_to_preset(opt.value);
            if (!p.empty()) out_preset = p;
        } else if (opt.name == "Target Framerate") {
            const auto f = tier_key_to_fps(opt.value);
            if (!f.empty()) out_fps = f;
        } else if (opt.name == "Target Simulation") {
            const auto f = tier_key_to_fps(opt.value);
            if (!f.empty()) fallback_sim_fps = f;
        }
    }
    if (out_fps.empty()) out_fps = fallback_sim_fps;
    if (out_preset.empty()) {
        for (const auto& opt : opts) {
            if (opt.name == "Texture Quality" || opt.name == "Mesh Quality") {
                out_preset = tier_key_to_preset(opt.value);
                if (!out_preset.empty()) break;
            }
        }
    }
    if (out_preset.empty()) out_preset = "Low";
    if (out_fps.empty()) out_fps = "60 FPS";

    try {
        out_options_str = ensure_complete_options(launcher_game_settings::join_options(opts), out_preset, out_fps);
    } catch (...) {
        out_options_str = ensure_complete_options("", out_preset, out_fps);
    }
}

bool apply_profile_container_settings_impl(bool splitscreen) noexcept {
    try {
        auto& c = ctx();

        // Capture singleplayer state on Host before overriding for splitscreen
        if (splitscreen && !c.graphics_overridden && !c.is_guest) {
            capture_singleplayer_state(c, c.saved_sp_preset, c.saved_sp_target_framerate, c.saved_sp_options_str, c.saved_sp_hdr);
            log_verbose("[Splitscreen] [Graphics] Captured singleplayer state before override: Preset='{}', TargetFPS='{}', HDR={}",
                c.saved_sp_preset, c.saved_sp_target_framerate, c.saved_sp_hdr ? "true" : "false");
        }

        std::string want_preset;
        std::string want_fps;
        std::string want_options_str;
        bool want_hdr = false;
        const std::size_t active_mon_idx = resolve_target_monitor_index(c, c.is_guest);

        if (splitscreen) {
            if (c.is_guest) {
                // For Guest, authoritative profile settings are pushed from Host via IPC
                want_preset = !c.graphics_preset.empty() ? c.graphics_preset : "Low";
                want_fps = !c.target_framerate.empty() ? c.target_framerate : "60 FPS";
                want_options_str = !c.options_str.empty() ? c.options_str : ensure_complete_options("", want_preset, want_fps);
                want_hdr = resolve_hdr_for_role(c, true);
            } else {
                // Host reads in-memory state; only reads disk if in-memory is not initialized (force_disk_load = false)
                const auto ss_state = get_splitscreen_graphics_state(false);
                want_preset = !ss_state.preset.empty() ? ss_state.preset : "Low";
                want_fps = !ss_state.target_framerate.empty() ? ss_state.target_framerate : "60 FPS";
                want_options_str = !ss_state.options_str.empty() ? ss_state.options_str : ensure_complete_options("", want_preset, want_fps);
                want_hdr = resolve_hdr_for_role(c, false);
            }
        } else {
            if (c.saved_sp_options_str.empty()) {
                capture_singleplayer_state(c, c.saved_sp_preset, c.saved_sp_target_framerate, c.saved_sp_options_str, c.saved_sp_hdr);
            }
            want_preset = c.saved_sp_preset;
            want_fps = c.saved_sp_target_framerate;
            want_options_str = c.saved_sp_options_str;
            want_hdr = c.saved_sp_hdr;
        }

        const auto before_preset = read_tier_user_setting("Global Graphics Quality");
        if (before_preset.empty() && !apply_tier_user_setting("Target Framerate", fps_to_tier_key(want_fps))) {
            static unsigned s_wait_log_counter = 0;
            if ((s_wait_log_counter++ % 60) == 0) {
                log_verbose("[Splitscreen] [Graphics] TierManager not ready yet; will retry on subsequent game tick");
            }
            return false;
        }

        // 1. If a standard preset (Low/Medium/High/Ultra) is active, apply Global Graphics Quality first
        if (want_preset == "Custom") {
            (void)apply_tier_user_setting("Global Graphics Quality", "Custom");
        } else {
            const char* tier_preset_key = preset_to_tier_key(want_preset);
            (void)apply_tier_user_setting("Global Graphics Quality", tier_preset_key);
        }

        // 2. Apply individual options across Resolution Scaling, Upscaling, Frame Rate, and (when Custom) Graphics
        launcher_game_settings::Options parsed_opts;
        try {
            parsed_opts = launcher_game_settings::parse_options(want_options_str);
        } catch (...) {}

        const auto is_graphics_category_setting = [](std::string_view name) noexcept {
            for (const auto& s : launcher_game_settings::graphics_options()) {
                if (s.name == name) return std::string_view(s.category) == "GRAPHICS";
            }
            return false;
        };

        // Pass 2a: Apply GRAPHICS category settings (always applied to keep TierManager exact and parity across instances)
        for (const auto& opt : parsed_opts) {
            if (!is_graphics_category_setting(opt.name)) continue;

            std::string tier_val = opt.value;
            if (opt.name == "Ambient Occlusion" && opt.value == "ambient_occlusion_off") {
                tier_val = "ambient_occlusion_ssao";
            }
            (void)apply_tier_user_setting(opt.name, tier_val);

            if (opt.name == "Mesh Quality") {
                if (opt.value.find("ultra") != std::string::npos) {
                    (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_ultra");
                } else if (opt.value.find("high") != std::string::npos) {
                    (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_high");
                } else if (opt.value.find("medium") != std::string::npos) {
                    (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_medium");
                } else {
                    (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_low");
                }
            }
        }

        // Pass 2b: Apply non-GRAPHICS settings (VSync, Resolution Scaling, Upscaling, Antialiasing)
        for (const auto& opt : parsed_opts) {
            if (opt.name == "Global Graphics Quality" || opt.name == "Graphics Quality" ||
                opt.name == "Target Framerate" || opt.name == "Target Simulation" ||
                opt.name == "Scalablearchitecture" || opt.name.starts_with("SplitscreenHDR_") ||
                is_graphics_category_setting(opt.name)) {
                continue;
            }
            (void)apply_tier_user_setting(opt.name, opt.value);
        }
        for (const auto& opt : parsed_opts) {
            if (opt.name == "Target Framerate") {
                const auto parsed_fps = tier_key_to_fps(opt.value);
                if (!parsed_fps.empty()) want_fps = parsed_fps;
            }
        }

        // Pass 2c: Apply Target Simulation and Target Framerate LAST so preset bundles never clobber FPS
        const char* sim_key = (want_fps == "30 FPS") ? "target_30_sim" : "target_60_sim";
        (void)apply_tier_user_setting("Target Simulation", sim_key);
        (void)apply_tier_user_setting("Target Framerate", fps_to_tier_key(want_fps));

        // 3. Apply frame rate regulator cvars immediately and schedule post-TierManager reapply ticks
        if (want_fps == "30 FPS") {
            (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "30.0", false);
        } else {
            (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "60.0", false);
        }
        c.fps_reapply_ticks = 15;

        // 4. Apply per-instance HDR
        static bool s_last_hdr = false;
        static bool s_has_applied_hdr = false;
        [[maybe_unused]] const bool hdr_changed = !s_has_applied_hdr || (s_last_hdr != want_hdr);
        s_last_hdr = want_hdr;
        s_has_applied_hdr = true;

        (void)apply_tier_user_setting("HDR", want_hdr ? "1" : "0");
        (void)change_named_setting("RenderDevice.HdrEnable", want_hdr ? "1" : "0", false);
        (void)change_named_setting("Render.HdrEnable", want_hdr ? "1" : "0", false);

        const auto base = c.base ? c.base : profile_runtime::local_runtime().base;
        std::uintptr_t manager{}, begin{}, end{}, group0{};
        if (base && memory::peek(base + addr::local_native_settings::profile_settings_manager, manager) && manager &&
            memory::peek(manager, begin) && memory::peek(manager + 8, end) &&
            begin && end >= begin + 8 && memory::peek(begin, group0) && group0) {
            auto get_fn = profile_runtime::native_settings().get;
            if (!get_fn) get_fn = reinterpret_cast<decltype(get_fn)>(base + 0x5cd3d0);
            if (get_fn) {
                if (auto* hdr_val = get_fn(group0, "HDR")) {
                    profile_runtime::restore_native_setting(group0, "HDR", hdr_val->type, dingosdk::Json(want_hdr));
                }
            }
        }

        // Always request a tier rebuild when applying settings so Frostbite recompiles pipeline
        request_tier_rebuild();

        c.graphics_overridden = splitscreen;
        c.preset_apply_pending = false;

        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Applied {} graphics settings live via TierManager (role={}, Monitor={}, Preset='{}' [from '{}'], TargetFPS='{}', HDR={})",
            splitscreen ? "splitscreen" : "singleplayer",
            c.is_guest ? "Guest" : "Host",
            active_mon_idx + 1,
            want_preset, before_preset, want_fps, want_hdr ? "On" : "Off");
        return true;
    } catch (const std::exception& e) {
        logging::log(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] apply_profile_container_settings_impl error: {}", e.what());
        return false;
    } catch (...) {
        logging::write(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] apply_profile_container_settings_impl unknown exception");
        return false;
    }
}

// Runtime graphics optimization overrides (Slice 1.8, Decision 56)
void restore_graphics_overrides(ServiceContext& c) noexcept {
    if (!c.graphics_overridden) return;
    if (!apply_profile_container_settings_impl(false)) {
        c.pending_preset_update.store(true, std::memory_order_relaxed);
    }
    logging::write(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Graphics settings restored to singleplayer values");
}

void apply_graphics_overrides(ServiceContext& c) noexcept {
    if (!c.optimize_graphics && !c.splitscreen_profile_active) {
        if (c.graphics_overridden) {
            restore_graphics_overrides(c);
        }
        return;
    }
    (void)apply_profile_container_settings_impl(true);
}

} // namespace detail

bool apply_profile_container_settings(bool splitscreen) noexcept {
    return detail::apply_profile_container_settings_impl(splitscreen);
}

using namespace detail;

bool is_optimize_graphics() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.optimize_graphics;
}

void set_optimize_graphics(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
    c.optimize_graphics = enabled;
    if (is_splitscreen_active_ctx(c) || c.splitscreen_profile_active) {
        c.pending_preset_update.store(true, std::memory_order_relaxed);
    }
    if (c.ipc_state) {
        c.ipc_state->optimize_graphics = enabled;
        ++c.ipc_state->sequence;
    }
}

std::string get_graphics_preset() noexcept {
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        if (!c.graphics_preset.empty()) {
            return c.graphics_preset;
        }
    }
    return get_splitscreen_graphics_state().preset;
}

void set_graphics_preset(std::string_view preset) noexcept {
    apply_splitscreen_graphics_preset(preset);
}

std::vector<std::string> get_graphics_presets() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (!c.discovered_presets.empty()) {
        return c.discovered_presets;
    }
    return default_graphics_presets();
}

std::string get_target_framerate() noexcept {
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        if (!c.target_framerate.empty()) {
            return c.target_framerate;
        }
    }
    return get_splitscreen_graphics_state().target_framerate;
}

void set_target_framerate(std::string_view fps) noexcept {
    auto state = get_splitscreen_graphics_state();
    if (state.target_framerate == fps) return;
    state.target_framerate = fps;
    set_splitscreen_graphics_state(state);
}

void cycle_next_graphics_preset() noexcept {
    auto& c = ctx();
    std::string next;
    {
        std::lock_guard lock(c.mutex);
        if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
        const auto available = !c.discovered_presets.empty() ? c.discovered_presets : default_graphics_presets();
        const auto cur = c.graphics_preset.empty() ? "Low" : c.graphics_preset;
        next = next_graphics_preset(cur, available);
    }
    apply_splitscreen_graphics_preset(next);
}

void set_discovered_presets(const std::vector<std::string>& presets) noexcept {
    if (presets.empty()) return;
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.discovered_presets = presets;
}

bool is_show_fps() noexcept {
    return g_show_fps.load(std::memory_order_relaxed);
}

void set_show_fps(bool show) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only
    c.show_fps = show;
    g_show_fps.store(show, std::memory_order_relaxed);
    if (is_splitscreen_active_ctx(c) || c.splitscreen_profile_active) {
        c.pending_fps_update.store(true, std::memory_order_relaxed);
    }
    if (c.ipc_state) {
        c.ipc_state->show_fps = show;
        ++c.ipc_state->sequence;
    }
}

bool is_monitor_hdr_enabled(std::size_t monitor_index) noexcept {
    const std::size_t idx = std::min<std::size_t>(monitor_index, kMaxMonitors - 1);
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        if (c.hdr_initialized) return c.monitor_hdr[idx];
    }
    return get_splitscreen_graphics_state().monitor_hdr[idx];
}

void set_monitor_hdr_enabled(std::size_t monitor_index, bool enabled) noexcept {
    const std::size_t idx = std::min<std::size_t>(monitor_index, kMaxMonitors - 1);
    auto state = get_splitscreen_graphics_state();
    if (state.monitor_hdr[idx] == enabled) return;
    state.monitor_hdr[idx] = enabled;
    set_splitscreen_graphics_state(state);
}

bool is_hdr_enabled() noexcept {
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        if (c.hdr_initialized) return resolve_hdr_for_role(c, c.is_guest);
    }
    (void)get_splitscreen_graphics_state();
    std::lock_guard lock(c.mutex);
    return resolve_hdr_for_role(c, c.is_guest);
}

void set_hdr_enabled(bool enabled) noexcept {
    auto& c = ctx();
    std::size_t mon_idx = 0;
    {
        std::lock_guard lock(c.mutex);
        mon_idx = resolve_target_monitor_index(c, false);
    }
    set_monitor_hdr_enabled(mon_idx, enabled);
}

bool is_splitscreen_profile_active() noexcept {
    auto& c = ctx();
    return c.splitscreen_profile_active || is_splitscreen_profile_redirect();
}

static std::atomic<bool> g_editing_splitscreen_profile_in_sp{false};

bool is_editing_splitscreen_profile_in_sp() noexcept {
    return g_editing_splitscreen_profile_in_sp.load(std::memory_order_relaxed);
}

void set_editing_splitscreen_profile_in_sp(bool editing) noexcept {
    g_editing_splitscreen_profile_in_sp.store(editing, std::memory_order_relaxed);
}

void set_splitscreen_profile_active(bool active) noexcept {
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        if (c.splitscreen_profile_active == active) return;
        c.splitscreen_profile_active = active;
        if (c.ipc_state) {
            c.ipc_state->splitscreen_profile_active = active;
            ++c.ipc_state->sequence;
        }
    }
    set_splitscreen_profile_redirect(active);
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    c.pending_fps_update.store(true, std::memory_order_relaxed);
}

SplitscreenGraphicsState get_splitscreen_graphics_state(bool force_disk_load) noexcept {
    auto& c = ctx();
    SplitscreenGraphicsState state{};
    state.show_fps = is_show_fps();

    bool need_disk_load = false;
    {
        std::lock_guard lock(c.mutex);
        state.preset = c.graphics_preset;
        state.target_framerate = c.target_framerate;
        state.options_str = c.options_str;
        state.monitor_hdr = c.monitor_hdr;
        need_disk_load = force_disk_load || state.preset.empty() || state.target_framerate.empty() || state.options_str.empty() || !c.hdr_initialized;
    }

    if (need_disk_load) {
        std::array<bool, kMaxMonitors> found_hdr{false, false, false, false};

        try {
            ensure_splitscreen_profile_container();
            const auto ss_path = splitscreen_profile_container_path();
            if (!ss_path.empty()) {
                const auto saved = launcher_game_settings::load(ss_path);
                if (!saved.folders.empty()) {
                    const auto it_hdr = saved.values.find("HDR");
                    if (it_hdr != saved.values.end() && std::holds_alternative<bool>(it_hdr->second)) {
                        state.monitor_hdr[0] = std::get<bool>(it_hdr->second);
                        found_hdr[0] = true;
                    }
                    const auto it_opts = saved.values.find(launcher_game_settings::options_key);
                    if (it_opts != saved.values.end() && std::holds_alternative<std::string>(it_opts->second)) {
                        state.options_str = std::get<std::string>(it_opts->second);
                        const auto options = launcher_game_settings::parse_options(state.options_str);
                        std::string fallback_sim_fps;
                        for (const auto& opt : options) {
                            if (opt.name == "Target Framerate") {
                                const auto f = tier_key_to_fps(opt.value);
                                if (!f.empty()) state.target_framerate = f;
                            } else if (opt.name == "Target Simulation") {
                                const auto f = tier_key_to_fps(opt.value);
                                if (!f.empty()) fallback_sim_fps = f;
                            } else if (opt.name == "Graphics Quality" || opt.name == "Global Graphics Quality") {
                                const auto p = tier_key_to_preset(opt.value);
                                if (!p.empty()) state.preset = p;
                            } else if (opt.name == "SplitscreenHDR_M1" || opt.name == "SplitscreenHDR_P1") {
                                state.monitor_hdr[0] = (opt.value == "1" || opt.value == "true");
                                found_hdr[0] = true;
                            } else if (opt.name == "SplitscreenHDR_M2" || opt.name == "SplitscreenHDR_P2") {
                                state.monitor_hdr[1] = (opt.value == "1" || opt.value == "true");
                                found_hdr[1] = true;
                            } else if (opt.name == "SplitscreenHDR_M3") {
                                state.monitor_hdr[2] = (opt.value == "1" || opt.value == "true");
                                found_hdr[2] = true;
                            } else if (opt.name == "SplitscreenHDR_M4") {
                                state.monitor_hdr[3] = (opt.value == "1" || opt.value == "true");
                                found_hdr[3] = true;
                            }
                        }
                        if (state.target_framerate.empty()) {
                            state.target_framerate = fallback_sim_fps;
                        }
                        if (state.preset.empty()) {
                            for (const auto& opt : options) {
                                if (opt.name == "Texture Quality" || opt.name == "Mesh Quality") {
                                    state.preset = tier_key_to_preset(opt.value);
                                    if (!state.preset.empty()) break;
                                }
                            }
                        }
                    }
                }
            }
        } catch (...) {}

        for (std::size_t m = 0; m < kMaxMonitors; ++m) {
            if (!found_hdr[m]) {
                state.monitor_hdr[m] = is_monitor_windows_hdr_enabled(m);
            }
        }
        if (state.preset.empty()) state.preset = "Low";
        if (state.target_framerate.empty()) state.target_framerate = "60 FPS";
        state.options_str = ensure_complete_options(state.options_str, state.preset, state.target_framerate);

        {
            std::lock_guard lock(c.mutex);
            c.graphics_preset = state.preset;
            c.target_framerate = state.target_framerate;
            c.options_str = state.options_str;
            c.monitor_hdr = state.monitor_hdr;
            c.hdr_initialized = true;
        }
    }

    log_verbose("[Splitscreen] [Graphics] get_splitscreen_graphics_state: Preset='{}', TargetFPS='{}', HDR=[M1:{}, M2:{}], ShowFPS={}",
        state.preset, state.target_framerate,
        state.monitor_hdr[0] ? "On" : "Off", state.monitor_hdr[1] ? "On" : "Off",
        state.show_fps ? "true" : "false");

    return state;
}

void set_splitscreen_graphics_state(const SplitscreenGraphicsState& state) noexcept {
    auto& c = ctx();
    if (c.is_guest) return;

    const std::string resolved_preset = state.preset.empty() ? "Low" : state.preset;
    std::string resolved_fps = state.target_framerate.empty() ? "60 FPS" : state.target_framerate;

    // Check if Target Framerate in state.options_str was modified by the caller before normalizing
    try {
        const auto raw_opts = launcher_game_settings::parse_options(state.options_str);
        for (const auto& opt : raw_opts) {
            if (opt.name == "Target Framerate") {
                const auto parsed_fps = tier_key_to_fps(opt.value);
                if (!parsed_fps.empty() && parsed_fps != resolved_fps) {
                    if (state.target_framerate == c.target_framerate || state.target_framerate.empty()) {
                        resolved_fps = parsed_fps;
                    }
                }
            }
        }
    } catch (...) {}

    if (resolved_fps != "30 FPS") resolved_fps = "60 FPS";

    std::string resolved_opts = ensure_complete_options(state.options_str, resolved_preset, resolved_fps);

    // Sync target_framerate, Target Simulation, and per-monitor HDR flags into resolved_opts
    try {
        auto options = launcher_game_settings::parse_options(resolved_opts);
        const auto set_opt = [&](std::string_view name, std::string_view val) {
            for (auto& opt : options) {
                if (opt.name == name) {
                    opt.value = std::string(val);
                    return;
                }
            }
            options.push_back({std::string(name), std::string(val)});
        };

        set_opt("Target Framerate", fps_to_tier_key(resolved_fps));
        set_opt("Target Simulation", (resolved_fps == "30 FPS") ? "target_30_sim" : "target_60_sim");

        if (resolved_preset == "Custom") {
            set_opt(launcher_game_settings::preset_name, launcher_game_settings::preset_custom);
        } else {
            set_opt(launcher_game_settings::preset_name, preset_to_tier_key(resolved_preset));
        }
        for (std::size_t m = 0; m < kMaxMonitors; ++m) {
            set_opt(std::format("SplitscreenHDR_M{}", m + 1), state.monitor_hdr[m] ? "1" : "0");
        }
        resolved_opts = launcher_game_settings::join_options(options);
    } catch (...) {}

    log_verbose("[Splitscreen] [Graphics] set_splitscreen_graphics_state: Preset='{}', TargetFPS='{}', HDR=[M1:{}, M2:{}], ShowFPS={}",
        resolved_preset, resolved_fps,
        state.monitor_hdr[0] ? "On" : "Off", state.monitor_hdr[1] ? "On" : "Off",
        state.show_fps ? "true" : "false");

    // 1. Update in-memory state and IPC state immediately under lock
    bool want_p1_hdr = false;
    bool want_p2_hdr = false;
    {
        std::lock_guard lock(c.mutex);
        c.show_fps = state.show_fps;
        c.graphics_preset = resolved_preset;
        c.target_framerate = resolved_fps;
        c.options_str = resolved_opts;
        c.monitor_hdr = state.monitor_hdr;
        c.hdr_initialized = true;
        c.host_monitor_index = static_cast<std::uint32_t>(get_window_monitor_index(c.host_window));
        want_p1_hdr = resolve_hdr_for_role(c, false);
        want_p2_hdr = resolve_hdr_for_role(c, true);
        g_show_fps.store(state.show_fps, std::memory_order_relaxed);

        if (c.ipc_state) {
            c.ipc_state->show_fps = c.show_fps;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
            }
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
            strncpy_s(c.ipc_state->target_framerate, c.target_framerate.c_str(), sizeof(c.ipc_state->target_framerate) - 1);
            strncpy_s(c.ipc_state->options_str, c.options_str.c_str(), sizeof(c.ipc_state->options_str) - 1);
            ++c.ipc_state->sequence;
            log_verbose("[Splitscreen] [Graphics] Updated IPC state: sequence={}, Preset='{}', TargetFPS='{}', HDR=[M1:{}, M2:{}]",
                c.ipc_state->sequence, c.ipc_state->graphics_preset, c.ipc_state->target_framerate,
                c.ipc_state->monitor_hdr[0] ? "On" : "Off", c.ipc_state->monitor_hdr[1] ? "On" : "Off");
        }
        c.fps_reapply_ticks = 20;
        c.pending_preset_update.store(true, std::memory_order_relaxed);
        c.pending_fps_update.store(true, std::memory_order_relaxed);
        log_verbose("[Splitscreen] [Graphics] Queued live TierManager and FPS regulator update on game thread.");
    }

    // 2. Persist to splitscreen.T on disk asynchronously so the calling thread (UI / Lua) is never stalled
    std::thread([resolved_opts, want_p1_hdr, want_p2_hdr, resolved_preset] {
        static std::mutex s_disk_save_mutex;
        std::lock_guard disk_lock(s_disk_save_mutex);
        try {
            ensure_splitscreen_profile_container();
            const auto ss_path = splitscreen_profile_container_path();
            if (!ss_path.empty()) {
                auto saved = launcher_game_settings::load(ss_path);
                if (!saved.folders.empty()) {
                    launcher_game_settings::Values changes;
                    changes[launcher_game_settings::options_key] = resolved_opts;
                    if (saved.values.find("HDR") != saved.values.end()) {
                        changes["HDR"] = want_p1_hdr;
                    }
                    launcher_game_settings::save(saved, changes, "");
                    log_verbose("[Splitscreen] [Graphics] Successfully saved splitscreen profile container to disk.");
                }
            }
        } catch (const std::exception& e) {
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "[Splitscreen] [Graphics] Failed to save splitscreen profile container: {}", e.what());
        } catch (...) {}

        prepare_guest_data_container(1, want_p2_hdr, resolved_preset, resolved_opts);
    }).detach();
}

void apply_splitscreen_graphics_preset(std::string_view preset) noexcept {
    auto current = get_splitscreen_graphics_state();
    if (current.preset == preset) {
        return;
    }
    current.preset = std::string(preset);
    if (preset != "Custom") {
        const int level = (preset == "Ultra") ? 3 : (preset == "High") ? 2 : (preset == "Medium") ? 1 : 0;
        current.options_str = launcher_game_settings::preset_options(current.options_str, level);
    }
    set_splitscreen_graphics_state(current);
    auto& c = ctx();
    if (is_splitscreen_active_ctx(c) || c.splitscreen_profile_active) {
        c.pending_preset_update.store(true, std::memory_order_relaxed);
    }
}

void reset_splitscreen_graphics_to_defaults() noexcept {
    try {
        bool sp_hdr = detect_system_hdr();

        SplitscreenGraphicsState reset_state{};
        reset_state.preset = "Low";
        reset_state.target_framerate = "60 FPS";
        reset_state.options_str = launcher_game_settings::preset_options("", 0);
        try {
            auto opts = launcher_game_settings::parse_options(reset_state.options_str);
            const auto set_opt = [&](std::string_view name, std::string_view val) {
                for (auto& o : opts) {
                    if (o.name == name) { o.value = std::string(val); return; }
                }
                opts.push_back({std::string(name), std::string(val)});
            };
            set_opt("Resolution Scale Enable", "resolution_scaling_on");
            set_opt("Resolution", "resolution_scale_1");
            set_opt("Frame Synthesis Mode", "frame_synthesis_mode_off");
            set_opt("Target Framerate", "target_60_present_tltr");
            set_opt("Target Simulation", "target_60_sim");
            set_opt("Global Graphics Quality", "global_graphics_quality_low");
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                set_opt(std::format("SplitscreenHDR_M{}", m + 1), is_monitor_windows_hdr_enabled(m) ? "1" : "0");
            }
            reset_state.options_str = launcher_game_settings::join_options(opts);
        } catch (...) {}

        for (std::size_t m = 0; m < kMaxMonitors; ++m) {
            reset_state.monitor_hdr[m] = is_monitor_windows_hdr_enabled(m);
        }
        reset_state.show_fps = is_show_fps();
        log_verbose("[Splitscreen] [Graphics] Reset state resolved: Preset='{}', TargetFPS='{}', HDR={}, ShowFPS={}",
            reset_state.preset, reset_state.target_framerate, sp_hdr ? "On" : "Off", reset_state.show_fps ? "true" : "false");

        set_splitscreen_graphics_state(reset_state);

        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Reset splitscreen graphics to defaults: Preset={}, Target={}, HDR={}",
            reset_state.preset, reset_state.target_framerate, sp_hdr ? "On" : "Off");
    } catch (const std::exception& e) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] reset_splitscreen_graphics_to_defaults error: {}", e.what());
    } catch (...) {
        logging::write(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] reset_splitscreen_graphics_to_defaults unknown error");
    }
}

bool splitscreen_apply_tier_setting(std::string_view key, std::string_view value) noexcept {
    auto& c = ctx();

    {
        std::lock_guard lock(c.mutex);
        if (c.options_str.empty()) {
            const auto state = get_splitscreen_graphics_state(false);
            c.options_str = state.options_str;
            c.graphics_preset = state.preset;
            c.target_framerate = state.target_framerate;
        }

        launcher_game_settings::Options opts;
        try {
            opts = launcher_game_settings::parse_options(c.options_str);
        } catch (...) {}

        bool found = false;
        for (auto& o : opts) {
            if (o.name == key) {
                o.value = std::string(value);
                found = true;
                break;
            }
        }
        if (!found) {
            opts.push_back({std::string(key), std::string(value)});
        }

        if (key == "Target Framerate") {
            const auto fps = tier_key_to_fps(value);
            if (!fps.empty()) c.target_framerate = fps;
        } else if (key == "Global Graphics Quality" || key == "Graphics Quality") {
            const auto p = tier_key_to_preset(value);
            if (!p.empty()) c.graphics_preset = p;
        } else if (c.graphics_preset != "Custom") {
            c.graphics_preset = "Custom";
            for (auto& o : opts) {
                if (o.name == "Global Graphics Quality" || o.name == "Graphics Quality") {
                    o.value = "Custom";
                }
            }
        }

        try {
            c.options_str = launcher_game_settings::join_options(opts);
        } catch (...) {}

        if (c.ipc_state) {
            strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
            strncpy_s(c.ipc_state->target_framerate, c.target_framerate.c_str(), sizeof(c.ipc_state->target_framerate) - 1);
            strncpy_s(c.ipc_state->options_str, c.options_str.c_str(), sizeof(c.ipc_state->options_str) - 1);
            ++c.ipc_state->sequence;
        }
    }

    const bool ok = apply_tier_user_setting(key, value);

    if (key == "Mesh Quality") {
        if (value.find("ultra") != std::string_view::npos) {
            (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_ultra");
        } else if (value.find("high") != std::string_view::npos) {
            (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_high");
        } else if (value.find("medium") != std::string_view::npos) {
            (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_medium");
        } else {
            (void)apply_tier_user_setting("Scalablearchitecture", "scalable_architecture_low");
        }
    }

    return ok;
}

std::string splitscreen_read_tier_setting(std::string_view key) noexcept {
    auto& c = ctx();
    // 1. Authoritative check: live in-memory options_str (reflects splitscreen_apply_tier_setting immediately)
    {
        std::lock_guard lock(c.mutex);
        if (!c.options_str.empty()) {
            try {
                const auto opts = launcher_game_settings::parse_options(c.options_str);
                for (const auto& o : opts) {
                    if (o.name == key) return o.value;
                }
            } catch (...) {}
        }
    }

    // 2. Check splitscreen state options_str from disk / cache
    const auto state = get_splitscreen_graphics_state(false);
    try {
        const auto opts = launcher_game_settings::parse_options(state.options_str);
        for (const auto& o : opts) {
            if (o.name == key) return o.value;
        }
    } catch (...) {}

    // 3. Fall back to reading live TierManager UI tree
    return read_tier_user_setting(key);
}

} // namespace dingosdk::splitscreen
