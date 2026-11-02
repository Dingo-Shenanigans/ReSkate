#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/local_native_settings.h"
#include "Extension/Settings/local_native_settings.h"
#include "Extension/Settings/named_settings.h"
#include <cstdint>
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

// Runtime graphics optimization overrides (Slice 1.8, Decision 56)
void restore_graphics_overrides(ServiceContext& c) noexcept {
    if (!c.graphics_overridden) return;
    for (const auto& [name, val] : c.saved_graphics_settings) {
        const auto res = change_named_setting(name, val, false);
        if (c.verbose_logging) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Verbose] Graphics restore: {} restored to {} -> {}",
                name, val, res);
        }
    }
    c.saved_graphics_settings.clear();
    c.graphics_overridden = false;
    c.preset_apply_pending = false;
    logging::write(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Graphics settings restored to authored values");
}

void apply_graphics_overrides(ServiceContext& c) noexcept {
    if (!c.optimize_graphics) {
        if (c.graphics_overridden) {
            restore_graphics_overrides(c);
        }
        return;
    }

    struct SettingCandidate {
        const char* name;
        const char* low_val;
        const char* med_val;
        const char* high_val;
        const char* ultra_val;
    };

    static constexpr SettingCandidate candidates[] = {
        {"Render.ResolutionScale", "0.75", "0.85", "1.0", "1.0"},
        {"WorldRender.ShadowsEnable", "0", "1", "1", "1"},
        {"WorldRender.MotionBlurEnable", "0", "0", "1", "1"},
        {"WorldRender.LightTileQuality", "0", "1", "2", "3"},
        {"WorldRender.PlanarReflectionEnable", "0", "0", "1", "1"},
        {"PostProcess.Quality", "0", "1", "2", "3"},
        {"MeshStreaming.PoolSize", "32768", "65536", "131072", "262144"}
    };

    bool any_error = false;
    for (const auto& cand : candidates) {
        const char* target = cand.low_val;
        if (c.graphics_preset == "Medium" || c.graphics_preset == "Balanced") {
            target = cand.med_val;
        } else if (c.graphics_preset == "High" || c.graphics_preset == "Quality") {
            target = cand.high_val;
        } else if (c.graphics_preset == "Ultra" || c.graphics_preset == "Ultra Quality" || c.graphics_preset == "Max") {
            target = cand.ultra_val;
        }

        if (!c.graphics_overridden) {
            const auto cur = named_setting_value(cand.name);
            if (cur.has_value()) {
                c.saved_graphics_settings.push_back({cand.name, *cur});
            }
        }

        const auto res = change_named_setting(cand.name, target, false);
        if (res.starts_with("error: ")) {
            any_error = true;
        } else if (c.verbose_logging) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Verbose] Graphics override: {} = {} -> {}",
                cand.name, target, res);
        }
    }

    c.graphics_overridden = true;
    c.preset_apply_pending = any_error;
    if (!any_error) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Applied graphics optimization preset '{}'",
            c.graphics_preset);
    }
}

} // namespace detail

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
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        c.ipc_state->optimize_graphics = enabled;
        ++c.ipc_state->sequence;
    }
}

std::string get_graphics_preset() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.graphics_preset;
}

void set_graphics_preset(std::string_view preset) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
    c.graphics_preset = std::string(preset);
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
        c.ipc_state->optimize_graphics = c.optimize_graphics;
        ++c.ipc_state->sequence;
    }
}

std::vector<std::string> get_graphics_presets() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (!c.discovered_presets.empty()) {
        return c.discovered_presets;
    }
    return default_graphics_presets();
}

void cycle_next_graphics_preset() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
    const auto available = !c.discovered_presets.empty() ? c.discovered_presets : default_graphics_presets();
    c.graphics_preset = next_graphics_preset(c.graphics_preset, available);
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
        c.ipc_state->optimize_graphics = c.optimize_graphics;
        ++c.ipc_state->sequence;
    }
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
    c.pending_fps_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        c.ipc_state->show_fps = show;
        ++c.ipc_state->sequence;
    }
}

bool is_hdr_enabled() noexcept {
    auto& c = ctx();
    if (c.hdr_enabled) return true;
    return detect_system_hdr();
}

void set_hdr_enabled(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.hdr_enabled = enabled;
    if (c.ipc_state) {
        c.ipc_state->hdr_enabled = enabled;
        ++c.ipc_state->sequence;
    }
}

} // namespace dingosdk::splitscreen
