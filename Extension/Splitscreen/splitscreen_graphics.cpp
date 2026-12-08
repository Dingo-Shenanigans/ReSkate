#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "splitscreen_pacer_model.h"
#include "splitscreen_scaling_model.h"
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

std::size_t resolve_target_monitor_index_for_slot(const ServiceContext& c, std::uint32_t slot) noexcept {
    const auto monitors = enumerate_monitors();
    const std::array<std::uint32_t, 4> player_monitors{
        c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor
    };
    return resolve_monitor_index_for_slot(c.layout, monitors.size(), player_monitors, slot);
}

std::size_t resolve_target_monitor_index(const ServiceContext& c, bool for_guest) noexcept {
    const std::uint32_t slot = for_guest
        ? ((c.guest_slot >= 1u && c.guest_slot <= 3u) ? c.guest_slot : 1u)
        : 0u;
    return resolve_target_monitor_index_for_slot(c, slot);
}

bool resolve_hdr_for_slot(const ServiceContext& c, std::uint32_t slot) noexcept {
    const std::size_t idx = std::min<std::size_t>(resolve_target_monitor_index_for_slot(c, slot), kMaxMonitors - 1);
    const bool want_hdr = c.monitor_hdr[idx];
    if (want_hdr && !is_monitor_windows_hdr_enabled(idx)) {
        log_verbose("[Splitscreen] [Graphics] Monitor {} has Windows HDR disabled; forcing SDR for P{} (slot {})",
            idx + 1, slot + 1, slot);
        return false;
    }
    return want_hdr;
}

bool resolve_hdr_for_role(const ServiceContext& c, bool for_guest) noexcept {
    const std::uint32_t slot = for_guest
        ? ((c.guest_slot >= 1u && c.guest_slot <= 3u) ? c.guest_slot : 1u)
        : 0u;
    return resolve_hdr_for_slot(c, slot);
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

static std::string normalize_target_framerate(std::string_view fps) {
    return std::format("{} FPS", parse_clamped_target_fps_int(fps));
}

static const char* sim_tier_key_for_fps(std::uint32_t fps) noexcept {
    return (fps < 45u) ? "target_30_sim" : "target_60_sim";
}

static const char* fps_to_tier_key(std::string_view fps) noexcept {
    const std::uint32_t fps_int = parse_clamped_target_fps_int(fps);
    if (fps_int < 45u) return "target_30_present_tltr";
    if (fps_int <= 60u) return "target_60_present_tltr";
    return "target_uncapped_present_tltr";
}

static std::string tier_key_to_fps(std::string_view key) noexcept {
    if (key.find("30") != std::string_view::npos) return "30 FPS";
    if (key.find("120") != std::string_view::npos || key.find("uncapped") != std::string_view::npos) return "120 FPS";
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
        const std::uint32_t fps_int = parse_clamped_target_fps_int(target_fps);
        set_or_add("Target Framerate", fps_to_tier_key(target_fps), true);
        set_or_add("Target Simulation", sim_tier_key_for_fps(fps_int), true);
        set_or_add("SplitscreenTargetFPS", std::to_string(fps_int), true);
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

static std::uintptr_t resolve_local_profile_settings_group0(const ServiceContext& c) noexcept {
    const auto base = c.base ? c.base : profile_runtime::local_runtime().base;
    std::uintptr_t manager{}, begin{}, end{}, group0{};
    if (base && memory::peek(base + addr::local_native_settings::profile_settings_manager, manager) && manager &&
        memory::peek(manager, begin) && memory::peek(manager + 8, end) &&
        begin && end >= begin + 8 && memory::peek(begin, group0) && group0) {
        return group0;
    }
    return 0;
}

static std::string read_native_profile_string(const ServiceContext& c, const char* key) noexcept {
    try {
        const auto group0 = resolve_local_profile_settings_group0(c);
        if (!group0 || !profile_runtime::native_settings().get) return {};
        if (auto* val = profile_runtime::native_settings().get(group0, key)) {
            const auto j = profile_runtime::native_setting_json(val);
            if (j && j->is_string()) {
                return j->string();
            }
        }
    } catch (...) {}
    return {};
}

static void capture_singleplayer_state(
    const ServiceContext& c,
    std::string& out_preset,
    std::string& out_fps,
    std::string& out_options_str,
    std::string& out_raw_options_str,
    bool& out_hdr) noexcept
{
    out_preset.clear();
    out_fps.clear();
    out_options_str.clear();
    out_raw_options_str.clear();
    out_hdr = detect_system_hdr();

    // 1. Read Frostbite's live in-memory LocalPerDevice ProfileSettings (group0) first,
    //    falling back to the singleplayer skate.T container on disk (bypassing splitscreen.T
    //    redirect because std::ifstream calls CreateFileW from ucrtbase.dll, not ReSkate.dll).
    //    Never overlay read_tier_user_setting() (manager + 0x1c8): that reflected UI cache holds
    //    hardware-detected boot defaults rather than live user settings (BUG-003).
    std::string live_profile_opts;
    if (!c.is_guest && !c.graphics_overridden) {
        live_profile_opts = read_native_profile_string(c, launcher_game_settings::options_key);
    }

    std::string disk_profile_opts;
    try {
        ScopedSplitscreenRedirectBypass bypass;
        const auto sp_dir = singleplayer_profile_container_path();
        if (!sp_dir.empty()) {
            const auto saved = launcher_game_settings::load(sp_dir);
            if (!saved.folders.empty()) {
                const auto it_opts = saved.values.find(launcher_game_settings::options_key);
                if (it_opts != saved.values.end() && std::holds_alternative<std::string>(it_opts->second)) {
                    disk_profile_opts = std::get<std::string>(it_opts->second);
                }
                const auto it_hdr = saved.values.find("HDR");
                if (it_hdr != saved.values.end() && std::holds_alternative<bool>(it_hdr->second)) {
                    out_hdr = std::get<bool>(it_hdr->second);
                }
            }
        }
    } catch (...) {}

    const std::string_view chosen_source = select_singleplayer_options_source(live_profile_opts, disk_profile_opts);
    const char* source_label = !live_profile_opts.empty() ? "live_profile" : (!disk_profile_opts.empty() ? "disk" : "defaults");

    launcher_game_settings::Options opts;
    try {
        opts = launcher_game_settings::parse_options(chosen_source);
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

    // 2. Overlay any live singleplayer TierManager::set_user_setting edits observed from the game
    //    in this session (covers same-session Settings -> Graphics changes before disk/profile flush).
    std::size_t live_edit_count = 0;
    if (!c.is_guest && !c.graphics_overridden) {
        const auto recorded = recorded_singleplayer_tier_settings();
        live_edit_count = recorded.size();
        for (const auto& [key, val] : recorded) {
            if (key == "HDR") {
                if (val == "1" || val == "true" || val == "True") out_hdr = true;
                else if (val == "0" || val == "false" || val == "False") out_hdr = false;
                continue;
            }
            set_opt(key, val);
        }
    }

    std::string fallback_sim_fps;
    std::string captured_dlss, captured_res_scale, captured_motion_blur;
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
        } else if (opt.name == "Frame Synthesis Quality DLSS") {
            captured_dlss = opt.value;
        } else if (opt.name == "Resolution Scale Enable") {
            captured_res_scale = opt.value;
        } else if (opt.name == "Motion Blur") {
            captured_motion_blur = opt.value;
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
        const std::string joined = launcher_game_settings::join_options(opts);
        out_raw_options_str = strip_splitscreen_only_options(joined);
        out_options_str = ensure_complete_options(joined, out_preset, out_fps);
    } catch (...) {
        out_raw_options_str = strip_splitscreen_only_options(chosen_source);
        out_options_str = ensure_complete_options("", out_preset, out_fps);
    }

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] [Graphics] Captured singleplayer state (source={}, live_edits={}): Preset='{}', TargetFPS='{}', HDR={}, DLSS='{}', ResScale='{}', MotionBlur='{}'",
        source_label, live_edit_count, out_preset, out_fps, out_hdr ? "true" : "false",
        captured_dlss, captured_res_scale, captured_motion_blur);
}

bool apply_profile_container_settings_impl(bool splitscreen) noexcept {
    try {
        auto& c = ctx();

        // Capture singleplayer state on Host before overriding for splitscreen
        if (splitscreen && !c.graphics_overridden && !c.is_guest) {
            capture_singleplayer_state(
                c, c.saved_sp_preset, c.saved_sp_target_framerate, c.saved_sp_options_str, c.saved_sp_raw_options_str, c.saved_sp_hdr);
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
                capture_singleplayer_state(
                    c, c.saved_sp_preset, c.saved_sp_target_framerate, c.saved_sp_options_str, c.saved_sp_raw_options_str, c.saved_sp_hdr);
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

        // Compute viewport-megapixel-aware tier offset for asymmetric multi-monitor 3P/4P setups
        int vp_tier_offset = 0;
        if (splitscreen && c.layout == Layout::multi_monitor) {
            const auto monitors = enumerate_monitors();
            if (monitors.size() >= 2) {
                const auto mask = active_players_mask(c);
                bool active_slots[4]{mask[0], mask[1], mask[2], mask[3]};
                const std::uint32_t my_slot = c.is_guest
                    ? ((c.guest_slot >= 1u && c.guest_slot <= 3u) ? c.guest_slot : 1u)
                    : 0u;
                active_slots[my_slot] = true;
                std::uint32_t active_cnt = 0u;
                for (bool b : active_slots) {
                    if (b) ++active_cnt;
                }
                const std::uint32_t p_mons[4]{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
                const auto vps = compute_assigned_viewports_win32(
                    monitors, active_slots, p_mons, c.layout, false, c.monitor_layouts.data());
                std::uint32_t my_w = 0u, my_h = 0u, max_w = 0u, max_h = 0u;
                std::uint64_t max_px = 0ull;
                for (const auto& vp : vps) {
                    const std::uint64_t px = static_cast<std::uint64_t>(vp.local_rect.width) * vp.local_rect.height;
                    if (px > max_px) {
                        max_px = px;
                        max_w = vp.local_rect.width;
                        max_h = vp.local_rect.height;
                    }
                    if (vp.slot == my_slot) {
                        my_w = vp.local_rect.width;
                        my_h = vp.local_rect.height;
                    }
                }
                vp_tier_offset = compute_viewport_quality_tier_offset(
                    my_w, my_h, max_w, max_h, active_cnt, true);
            }
        }

        // Pass 2b: Apply non-GRAPHICS settings (VSync, Resolution Scaling, Upscaling, Antialiasing)
        for (const auto& opt : parsed_opts) {
            if (opt.name == "Global Graphics Quality" || opt.name == "Graphics Quality" ||
                opt.name == "Target Framerate" || opt.name == "Target Simulation" ||
                opt.name == "Scalablearchitecture" || opt.name == "SplitscreenTargetFPS" ||
                opt.name.starts_with("SplitscreenHDR_") ||
                is_graphics_category_setting(opt.name)) {
                continue;
            }
            const std::string resolved_val = (vp_tier_offset != 0)
                ? adjust_tier_option_for_viewport(opt.name, opt.value, vp_tier_offset)
                : opt.value;
            (void)apply_tier_user_setting(opt.name, resolved_val);
        }
        bool has_custom_target_fps = false;
        for (const auto& opt : parsed_opts) {
            if (opt.name == "SplitscreenTargetFPS") {
                want_fps = normalize_target_framerate(opt.value);
                has_custom_target_fps = true;
            }
        }
        if (!has_custom_target_fps) {
            for (const auto& opt : parsed_opts) {
                if (opt.name == "Target Framerate") {
                    const auto parsed_fps = tier_key_to_fps(opt.value);
                    if (!parsed_fps.empty()) want_fps = parsed_fps;
                }
            }
        }

        // Pass 2c: Apply Target Simulation and Target Framerate LAST so preset bundles never clobber FPS.
        // During active splitscreen, unblock Frostbite's internal present cap so the Equalized DXGI pacer
        // governs all instances dynamically above target while Target Simulation preserves exact physics cadence.
        const bool pacer_active = splitscreen && is_splitscreen_active_ctx(c);
        const std::uint32_t fps_int = parse_clamped_target_fps_int(want_fps);
        const char* sim_key = sim_tier_key_for_fps(fps_int);
        (void)apply_tier_user_setting("Target Simulation", sim_key);
        (void)apply_tier_user_setting("Target Framerate",
            pacer_active ? "target_uncapped_present_tltr" : fps_to_tier_key(want_fps));

        // 3. Apply frame rate regulator cvars immediately and schedule post-TierManager reapply ticks
        if (pacer_active) {
            (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "300.0", false);
        } else if (fps_int < 45u) {
            (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "30.0", false);
        } else if (fps_int <= 60u) {
            (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "60.0", false);
        } else {
            (void)change_named_setting("ThreeLaneTimeRegulator.DefaultRenderFrequency", "300.0", false);
        }
        c.fps_reapply_ticks = 3;

        // 4. Apply per-instance HDR
        static bool s_last_hdr = false;
        static bool s_has_applied_hdr = false;
        const bool hdr_changed = !s_has_applied_hdr || (s_last_hdr != want_hdr);
        s_last_hdr = want_hdr;
        s_has_applied_hdr = true;

        (void)apply_tier_user_setting("HDR", want_hdr ? "1" : "0");

        bool native_hdr_set = false;
        const auto group0 = resolve_local_profile_settings_group0(c);
        if (group0 && profile_runtime::native_settings().get && profile_runtime::native_settings().set) {
            if (auto* hdr_val = profile_runtime::native_settings().get(group0, "HDR")) {
                native_hdr_set = profile_runtime::restore_native_setting(group0, "HDR", hdr_val->type, dingosdk::Json(want_hdr));
            }
            if (!splitscreen && !c.saved_sp_raw_options_str.empty()) {
                if (auto* opts_val = profile_runtime::native_settings().get(group0, launcher_game_settings::options_key)) {
                    (void)profile_runtime::restore_native_setting(
                        group0, launcher_game_settings::options_key, opts_val->type, dingosdk::Json(c.saved_sp_raw_options_str));
                }
            }
        }
        if (hdr_changed) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Graphics] HDR transition -> {} (native_profile_set={})",
                want_hdr ? "On" : "Off", native_hdr_set ? "true" : "false");
        }

        // Always request a tier rebuild when applying settings so Frostbite recompiles pipeline.
        // When HDR toggles (e.g. moving between HDR and SDR monitors), request an urgent rebuild
        // and force a post-rebuild display re-init so DXGI recreates the swapchain in the new color space.
        if (hdr_changed) {
            c.pending_hdr_display_reinit.store(true, std::memory_order_relaxed);
        }
        request_tier_rebuild(hdr_changed || !splitscreen);
        request_scaling_reapply();

        c.graphics_overridden = splitscreen;
        c.preset_apply_pending = false;
        sync_atomics(c);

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
    const std::string normalized = normalize_target_framerate(fps);
    if (state.target_framerate == normalized) return;
    state.target_framerate = normalized;
    set_splitscreen_graphics_state(state);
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

bool is_splitscreen_profile_active() noexcept {
    auto& c = ctx();
    return c.splitscreen_profile_active || is_splitscreen_profile_redirect();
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
                        std::string custom_fps_opt;
                        for (const auto& opt : options) {
                            if (opt.name == "SplitscreenTargetFPS") {
                                custom_fps_opt = normalize_target_framerate(opt.value);
                            } else if (opt.name == "Target Framerate") {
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
                        if (!custom_fps_opt.empty()) {
                            state.target_framerate = custom_fps_opt;
                        } else if (state.target_framerate.empty()) {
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

    // Only pull Target Framerate / SplitscreenTargetFPS from options_str if caller left target_framerate empty
    if (state.target_framerate.empty()) {
        try {
            const auto raw_opts = launcher_game_settings::parse_options(state.options_str);
            for (const auto& opt : raw_opts) {
                if (opt.name == "SplitscreenTargetFPS") {
                    resolved_fps = normalize_target_framerate(opt.value);
                } else if (opt.name == "Target Framerate") {
                    const auto parsed_fps = tier_key_to_fps(opt.value);
                    if (!parsed_fps.empty()) resolved_fps = parsed_fps;
                }
            }
        } catch (...) {}
    }

    resolved_fps = normalize_target_framerate(resolved_fps);
    const std::uint32_t resolved_fps_int = parse_clamped_target_fps_int(resolved_fps);

    std::string resolved_opts = ensure_complete_options(state.options_str, resolved_preset, resolved_fps);

    // Sync target_framerate, SplitscreenTargetFPS, Target Simulation, and per-monitor HDR flags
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

        set_opt("SplitscreenTargetFPS", std::to_string(resolved_fps_int));
        set_opt("Target Framerate", fps_to_tier_key(resolved_fps));
        set_opt("Target Simulation", sim_tier_key_for_fps(resolved_fps_int));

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

    log_verbose("[Splitscreen] [Graphics] set_splitscreen_graphics_state: Preset='{}', TargetFPS='{}', HDR=[M1:{}, M2:{}, M3:{}, M4:{}], ShowFPS={}",
        resolved_preset, resolved_fps,
        state.monitor_hdr[0] ? "On" : "Off", state.monitor_hdr[1] ? "On" : "Off",
        state.monitor_hdr[2] ? "On" : "Off", state.monitor_hdr[3] ? "On" : "Off",
        state.show_fps ? "true" : "false");

    // 1. Update in-memory state and IPC state immediately under lock
    std::array<bool, 4> want_slot_hdr{false, false, false, false};
    {
        std::lock_guard lock(c.mutex);
        c.show_fps = state.show_fps;
        c.graphics_preset = resolved_preset;
        c.target_framerate = resolved_fps;
        c.options_str = resolved_opts;
        c.monitor_hdr = state.monitor_hdr;
        c.hdr_initialized = true;
        c.host_monitor_index = static_cast<std::uint32_t>(get_window_monitor_index(c.host_window));
        for (std::uint32_t s = 0; s < 4; ++s) {
            want_slot_hdr[s] = resolve_hdr_for_slot(c, s);
        }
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
            log_verbose("[Splitscreen] [Graphics] Updated IPC state: sequence={}, Preset='{}', TargetFPS='{}', HDR=[M1:{}, M2:{}, M3:{}, M4:{}]",
                c.ipc_state->sequence, c.ipc_state->graphics_preset, c.ipc_state->target_framerate,
                c.ipc_state->monitor_hdr[0] ? "On" : "Off", c.ipc_state->monitor_hdr[1] ? "On" : "Off",
                c.ipc_state->monitor_hdr[2] ? "On" : "Off", c.ipc_state->monitor_hdr[3] ? "On" : "Off");
        }
        c.fps_reapply_ticks = 3;
        c.pending_preset_update.store(true, std::memory_order_relaxed);
        c.pending_fps_update.store(true, std::memory_order_relaxed);
        sync_atomics(c);
        log_verbose("[Splitscreen] [Graphics] Queued live TierManager and FPS regulator update on game thread.");
    }

    // 2. Persist to splitscreen.T on disk asynchronously so the calling thread (UI / Lua) is never stalled
    std::thread([resolved_opts, want_slot_hdr, resolved_preset] {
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
                        changes["HDR"] = want_slot_hdr[0];
                    }
                    launcher_game_settings::save(saved, changes, "");
                    log_verbose("[Splitscreen] [Graphics] Successfully saved splitscreen profile container to disk.");
                }
            }
        } catch (const std::exception& e) {
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "[Splitscreen] [Graphics] Failed to save splitscreen profile container: {}", e.what());
        } catch (...) {}

        for (std::uint32_t s = 1; s <= 3; ++s) {
            prepare_guest_data_container(s, want_slot_hdr[s], resolved_preset, resolved_opts);
        }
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
        sync_atomics(c);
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

    if (key == "Texture Quality" || key == "Shadows" ||
        key == "Mesh Quality" || key == "Global Graphics Quality") {
        request_scaling_reapply();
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
