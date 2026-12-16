#include "splitscreen_internal.h"
#include "splitscreen_scaling_model.h"
#include "splitscreen_service.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/World/world_layers.h"
#include "Extension/Rendering/graphics_labels.h"
#include "Extension/Scripting/lua_startup.h"
#include "Extension/Settings/engine_tweaks.h"
#include "Extension/Settings/job_spin.h"
#include "Extension/Settings/named_settings.h"

#include <Windows.h>
#include <Psapi.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace dingosdk::splitscreen {
namespace detail {
namespace {

std::atomic<std::uint64_t> g_last_trim_ms{0};
std::atomic<bool> g_reapply_requested{false};

std::mutex g_startup_mutex;
ScalingProfile g_guest_startup_profile{};
std::string g_guest_startup_script;

bool is_guest_process_env_or_cli() noexcept {
    wchar_t guest_val[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_GUEST", guest_val, 16) > 0 && guest_val[0] == L'1') {
        return true;
    }
    const wchar_t* cmd = GetCommandLineW();
    return cmd && wcsstr(cmd, L"-splitscreen-guest") != nullptr;
}

std::uint32_t read_env_u32(const wchar_t* name) noexcept {
    wchar_t buf[32]{};
    const DWORD len = GetEnvironmentVariableW(name, buf, 32);
    if (len == 0 || len >= 32) return 0;
    const unsigned long val = std::wcstoul(buf, nullptr, 10);
    return (val > 0 && val <= 0x7fffffffUL) ? static_cast<std::uint32_t>(val) : 0u;
}

bool read_env_bool(const wchar_t* name) noexcept {
    wchar_t buf[16]{};
    const DWORD len = GetEnvironmentVariableW(name, buf, 16);
    return len > 0 && len < 16 && buf[0] == L'1';
}

bool apply_guest_startup_lua(const lua_startup::Context& context) {
    ScalingProfile profile{};
    std::string script;
    {
        std::lock_guard lock(g_startup_mutex);
        profile = g_guest_startup_profile;
        script = g_guest_startup_script;
    }
    if (script.empty()) return false;
    const bool applied = context.execute(script);
    logging::log(applied ? logging::Level::info : logging::Level::warning,
        logging::Channel::runtime,
        "[Splitscreen] [Scaling] Startup Lua resource limits {} (workers={}, tex_pool_mb={}, mesh_pool_mb={}, replay={}, render_ahead={}, triple_buf=0)",
        applied ? "applied" : "failed",
        profile.worker_threads,
        profile.texture_pool_mb,
        profile.mesh_pool_mb,
        profile.disable_guest_replay ? "off" : "stock",
        profile.render_ahead_limit);
    return applied;
}

void log_engine_probe(const char* mode_tag, bool compact_pools) noexcept {
    const auto get_or_na = [](const char* k) -> std::string {
        return named_setting_value(k).value_or("na");
    };
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] [Scaling] Engine probe ({}): CompactPools={}, Thread.MaxProc={}, Thread.Proc={}, "
        "TexPool={}, TexOverride={}, Headroom={}, OnDemand={}, SkipMip={}, MipBiasH={}, InstUnload={}, "
        "EmitterW={}, MeshPool={}, ShadowRes={}, ShadowSlices={}, DistShadow={}, SkyEnv={}, SkyVis={}, "
        "IBLShadow={}, RenderAhead={}, TripleBuf={}, VSync={}, Dx12Trim={}, "
        "ReplayEn={}, ReplayBufMB={}, ReplayCoreMB={}, ReplayResMB={}, AudioCache={}, CasDecompCnt={}, "
        "CasDecompKB={}, ClothBudget={}, MeshCullTree={}, TexLoadProv={}, MeshLoadProv={}, VtLoadProv={}, RenderLoadProv={}",
        mode_tag,
        compact_pools ? 1 : 0,
        get_or_na("Thread.MaxProcessorCount"),
        get_or_na("Thread.ProcessorCount"),
        get_or_na("TextureStreaming.PoolSize"),
        get_or_na("TextureStreaming.OverridePoolSize"),
        get_or_na("TextureStreaming.PoolHeadroomSize"),
        get_or_na("TextureStreaming.OnDemandPoolSize"),
        get_or_na("Texture.SkipMipmapCount"),
        get_or_na("TextureStreaming.MipmapBiasHigh"),
        get_or_na("TextureStreaming.InstantUnloadingEnable"),
        get_or_na("DynamicTextureAtlas.EmitterBaseWidth"),
        get_or_na("MeshStreaming.PoolSize"),
        get_or_na("WorldRender.ShadowmapResolution"),
        get_or_na("WorldRender.ShadowmapSliceCount"),
        get_or_na("WorldRender.DistantShadowCacheEnable"),
        get_or_na("WorldRender.SkyEnvmapResolution"),
        get_or_na("WorldRender.DynamicSkyVisEnable"),
        get_or_na("WorldRender.LocalIBLShadowmapResolution"),
        get_or_na("RenderDevice.RenderAheadLimit"),
        get_or_na("RenderDevice.TripleBufferingEnable"),
        get_or_na("RenderDevice.VSyncEnable"),
        get_or_na("RenderDevice.Dx12EnableTransientTexturePoolTrim"),
        get_or_na("Replay.Enable"),
        get_or_na("Replay.BufferSizeInMB"),
        get_or_na("Replay.HeapCoreSizeInMB"),
        get_or_na("Replay.HeapReserveSizeInMB"),
        get_or_na("Audio.DataManagerCacheSize"),
        get_or_na("ResourceManager.CasBundleDecompressBufferCount"),
        get_or_na("ResourceManager.CasBundleDecompressBufferSizeKb"),
        get_or_na("ClothSystem.ClothMemoryManagerBudget"),
        get_or_na("WorldRender.MeshCullTreeEnabled"),
        get_or_na("TextureStreamingLoadStateProvider.Enabled"),
        get_or_na("MeshStreamingLoadStateProvider.Enabled"),
        get_or_na("VirtualTextureComputeStateProvider.Enabled"),
        get_or_na("RenderingLoadStateProvider.Enabled"));
}

void log_texture_cvars_once(bool ready) noexcept {
    static bool s_tex_cvars_dumped = false;
    if (!ready || s_tex_cvars_dumped || !is_verbose_logging()) {
        return;
    }
    s_tex_cvars_dumped = true;
    try {
        const auto names = named_setting_names();
        std::string dump;
        std::size_t count = 0;
        for (const auto& n : names) {
            if (n.starts_with("TextureStreaming.") || n.starts_with("Texture.")) {
                if (!dump.empty()) dump += ", ";
                dump += n;
                dump += "=";
                dump += named_setting_value(n).value_or("na");
                ++count;
            }
        }
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] [Scaling] Texture cvars ({}): {}", count, dump);
    } catch (...) {}
}

double query_working_set_mb() noexcept {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return 0.0;
    }
    constexpr double kBytesPerMb = 1024.0 * 1024.0;
    return static_cast<double>(pmc.WorkingSetSize) / kBytesPerMb;
}

} // namespace

std::uint32_t query_logical_core_count_scaling() noexcept {
    DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (count == 0) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        count = si.dwNumberOfProcessors;
    }
    return (count > 0) ? static_cast<std::uint32_t>(count) : 4u;
}

std::uint64_t query_physical_vram_budget_mb() noexcept {
    static std::atomic<std::uint64_t> g_cached_budget_mb{0};
    const auto existing = g_cached_budget_mb.load(std::memory_order_relaxed);
    if (existing > 0) return existing;

    // Only inspect DXGI once loaded by the host/interposer so early bootstrap never preloads dxgi.dll.
    const HMODULE dxgi_mod = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi_mod) return 0;

    using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
#pragma warning(push)
#pragma warning(disable: 4191)
    const auto create_factory = reinterpret_cast<PFN_CreateDXGIFactory1>(
        GetProcAddress(dxgi_mod, "CreateDXGIFactory1"));
#pragma warning(pop)
    if (!create_factory) return 0;

    IDXGIFactory1* factory = nullptr;
    if (FAILED(create_factory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
        return 0;
    }

    std::uint64_t best_dedicated = 0;
    std::uint64_t best_budget_mb = 0;

    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        if (!adapter) continue;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            std::uint64_t dxgi_budget_bytes = 0;
            IDXGIAdapter3* adapter3 = nullptr;
            if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3) {
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.Budget > 0) {
                    dxgi_budget_bytes = info.Budget;
                }
                adapter3->Release();
            }
            const std::uint64_t candidate_budget_mb = compute_hardware_vram_budget_mb(desc.DedicatedVideoMemory, dxgi_budget_bytes);
            if (desc.DedicatedVideoMemory > best_dedicated ||
                (desc.DedicatedVideoMemory == best_dedicated && candidate_budget_mb > best_budget_mb)) {
                best_dedicated = desc.DedicatedVideoMemory;
                best_budget_mb = candidate_budget_mb;
            }
        }
        adapter->Release();
        adapter = nullptr;
    }
    factory->Release();

    if (best_budget_mb > 0) {
        g_cached_budget_mb.store(best_budget_mb, std::memory_order_relaxed);
    }
    return best_budget_mb;
}

void trim_process_working_set(std::string_view reason, bool is_transition) noexcept {
    const std::uint64_t now_ms = current_time_ms();
    const double before_mb = query_working_set_mb();
    const bool split_active = g_splitscreen_active.load(std::memory_order_relaxed) ||
                              g_is_guest.load(std::memory_order_relaxed);

    std::uint64_t prev_ms = g_last_trim_ms.load(std::memory_order_relaxed);
    if (!should_trim_working_set(split_active, now_ms, prev_ms, before_mb, is_transition)) {
        return;
    }
    if (!g_last_trim_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed)) {
        return;
    }

    BOOL ok = SetProcessWorkingSetSizeEx(
        GetCurrentProcess(),
        static_cast<SIZE_T>(-1),
        static_cast<SIZE_T>(-1),
        0);
    if (!ok) {
        ok = EmptyWorkingSet(GetCurrentProcess());
    }

    if (is_verbose_logging()) {
        const double after_mb = query_working_set_mb();
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] [Scaling] Working set trimmed ({}): {:.1f} MB -> {:.1f} MB (freed {:.1f} MB, ok={})",
            reason,
            before_mb,
            after_mb,
            (std::max)(0.0, before_mb - after_mb),
            ok ? "yes" : "no");
    }
}

std::unordered_map<std::string, std::string> g_saved_originals;
std::unordered_set<std::string> g_unsupported_settings;
double g_last_applied_gi_hz = -1.0;

void request_scaling_reapply() noexcept {
    g_reapply_requested.store(true, std::memory_order_relaxed);
}

void scaling_tick(bool is_guest, std::uint32_t active_players, bool ready) noexcept {
    static std::uint32_t s_last_players = 0;
    static bool s_last_custom_map = false;
    static std::uint64_t s_last_periodic_trim_ms = 0;
    static std::uint64_t s_pending_settle_trim_ms = 0;
    static std::uint64_t s_pending_verify_reapply_ms = 0;
    static std::uint64_t s_last_enforce_ms = 0;
    static double s_last_applied_spin = -1.0;
    static int s_last_applied_mesh_tree = -1;
    static bool s_probe_1p_logged = false;
    static bool s_probe_active_logged = false;
    auto& s_saved_originals = g_saved_originals;
    auto& s_unsupported_settings = g_unsupported_settings;
    auto& s_last_applied_gi_hz = g_last_applied_gi_hz;

    const std::uint64_t now_ms = current_time_ms();
    const std::uint32_t cores = query_logical_core_count_scaling();
    const std::uint64_t vram_budget_mb = query_physical_vram_budget_mb();
    const bool custom_map = world_layers_custom_level.load(std::memory_order_acquire) ||
                            (is_guest && read_env_bool(L"RESKATE_SPLITSCREEN_CUSTOM_MAP"));
    const bool compact_pools = is_guest && should_use_compact_guest_pools_env();
    const ScalingProfile profile = compute_scaling_profile(is_guest, active_players, cores, vram_budget_mb, custom_map);

    if (profile.active) {
        engine_tweaks::ensure_simulation_stall_guards();
    }

    const auto map_switch = get_map_switch_status();
    const std::uint32_t my_slot = is_guest ? guest_slot() : 0u;
    const bool slot_switch_pending = is_map_switch_pending_for_slot(
        map_switch.active, map_switch.active_slot, my_slot);
    const bool allow_enforcement = should_run_scaling_enforcement(
        profile.active, ready, ready, slot_switch_pending);

    // Apply job worker idle spin scaling even prior to full level readiness once the job system exists.
    if (job_spin::microseconds().has_value()) {
        const double target_spin = profile.active ? profile.job_spin_us : job_spin::default_microseconds;
        if (s_last_applied_spin < 0.0 || std::fabs(s_last_applied_spin - target_spin) > 0.01) {
            if (job_spin::set_microseconds(target_spin)) {
                s_last_applied_spin = target_spin;
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] [Scaling] Job thread idle spin -> {:.0f} us (role={}, players={})",
                    target_spin, is_guest ? "Guest" : "Host", active_players);
            }
        }
    }

    // Dynamic Enlighten GI rate throttling (paused and restored to stock every-frame during level loads).
    if (engine_tweaks::available(engine_tweaks::Tweak::gi) && (!profile.active || allow_enforcement)) {
        const double target_gi = (profile.active && allow_enforcement) ? profile.gi_throttle_hz : 0.0;
        if (s_last_applied_gi_hz < 0.0) {
            if (target_gi > 0.0) {
                std::string gi_err;
                if (engine_tweaks::set(engine_tweaks::Tweak::gi, target_gi, gi_err)) {
                    s_last_applied_gi_hz = target_gi;
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] [Scaling] Enlighten GI throttled to {:.0f} Hz (role={}, players={})",
                        target_gi, is_guest ? "Guest" : "Host", active_players);
                }
            }
        } else if (std::fabs(s_last_applied_gi_hz - target_gi) > 0.01) {
            std::string gi_err;
            if (engine_tweaks::set(engine_tweaks::Tweak::gi, target_gi, gi_err)) {
                s_last_applied_gi_hz = target_gi;
                if (target_gi > 0.0) {
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] [Scaling] Enlighten GI throttled to {:.0f} Hz (role={}, players={})",
                        target_gi, is_guest ? "Guest" : "Host", active_players);
                } else {
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] [Scaling] Enlighten GI restored to stock every-frame (role={}, players={})",
                        is_guest ? "Guest" : "Host", active_players);
                }
            }
        }
    }

    // Octree mesh culling during splitscreen (cuts flat N-chunks-vs-view CPU culling cost).
    if (ready && engine_tweaks::available(engine_tweaks::Tweak::mesh_tree)) {
        const int target_tree = (profile.active && profile.enable_mesh_cull_tree) ? 1 : 0;
        if (s_last_applied_mesh_tree < 0) {
            if (target_tree == 1) {
                std::string mt_err;
                if (engine_tweaks::set(engine_tweaks::Tweak::mesh_tree, 1.0, mt_err)) {
                    s_last_applied_mesh_tree = 1;
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] [Scaling] Octree mesh culling enabled (role={}, players={})",
                        is_guest ? "Guest" : "Host", active_players);
                }
            }
        } else if (s_last_applied_mesh_tree != target_tree) {
            std::string mt_err;
            if (engine_tweaks::set(engine_tweaks::Tweak::mesh_tree, static_cast<double>(target_tree), mt_err)) {
                s_last_applied_mesh_tree = target_tree;
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] [Scaling] Octree mesh culling {} (role={}, players={})",
                    target_tree ? "enabled" : "restored to stock",
                    is_guest ? "Guest" : "Host", active_players);
            }
        }
    }

    if (s_pending_settle_trim_ms != 0 && now_ms >= s_pending_settle_trim_ms &&
        allow_enforcement && !map_switch.active) {
        s_pending_settle_trim_ms = 0;
        trim_process_working_set("player_count_settled", true);
    }

    if (allow_enforcement && !map_switch.active && (now_ms - s_last_periodic_trim_ms) >= 15000) {
        s_last_periodic_trim_ms = now_ms;
        trim_process_working_set("high_watermark", false);
    }

    const bool settings_probe_ready = ready || named_setting_value("TextureStreaming.PoolSize").has_value();
    if (!settings_probe_ready) {
        return;
    }

    // Always keep Frostbite's streaming LoadStateProviders disabled while splitscreen is active
    // (including during level transitions and sequential map switches while general enforcement is
    // paused) so multi-instance VRAM/mesh budget caps never stall skater spawning or block
    // LoadScreenControlEntity from dismissing RimeLoadScreen. Restored automatically via
    // s_saved_originals when Host returns to 1P.
    if (profile.active) {
        for (const char* name : kSplitscreenLoadStateProviderCVars) {
            const std::string key(name);
            if (s_unsupported_settings.contains(key)) continue;
            const auto cur = named_setting_value(name);
            if (cur.has_value() && !s_saved_originals.contains(key)) {
                s_saved_originals.emplace(key, *cur);
            }
            if (!cur.has_value() || (*cur != "0" && *cur != "false")) {
                const auto res = change_named_setting(name, "0", false);
                if (res.starts_with("error: ") && ready) {
                    s_unsupported_settings.insert(key);
                    log_verbose("[Splitscreen] [Scaling] Native setting unavailable '{}': {}", name, res);
                }
            }
        }
    }

    // Pause active splitscreen CVar enforcement (especially downward TextureStreaming.PoolSize
    // clamps and TrimFallbackOverflow=1) while loading or while a sequential map switch is in
    // progress. When transitioning onto a custom map, raise TextureStreaming.PoolSize upward
    // immediately if it is still below the custom-map floor so UI icons and skater textures do
    // not get evicted during the custom-map load.
    if (profile.active && !allow_enforcement) {
        if (custom_map && profile.texture_pool_kb() > 0u) {
            if (const auto cur_tex = named_setting_value("TextureStreaming.PoolSize"); cur_tex.has_value()) {
                char* end_ptr = nullptr;
                const unsigned long parsed = std::strtoul(cur_tex->c_str(), &end_ptr, 10);
                if (end_ptr != cur_tex->c_str() && parsed < profile.texture_pool_kb()) {
                    (void)change_named_setting("TextureStreaming.PoolSize", std::to_string(profile.texture_pool_kb()), false);
                }
            }
        }
        return;
    }

    const bool players_changed = (s_last_players != active_players);
    const bool map_type_changed = (s_last_custom_map != custom_map);
    const bool forced_reapply = g_reapply_requested.exchange(false, std::memory_order_relaxed);
    const bool policy_changed = players_changed || map_type_changed || forced_reapply;
    const bool verify_due = (s_pending_verify_reapply_ms != 0 && now_ms >= s_pending_verify_reapply_ms);
    if (verify_due) {
        s_pending_verify_reapply_ms = 0;
    }
    const bool enforce_due = profile.active &&
        (s_last_enforce_ms == 0 || (now_ms >= s_last_enforce_ms && (now_ms - s_last_enforce_ms) >= kScalingEnforceIntervalMs));
    const bool need_restore = !profile.active && !s_saved_originals.empty();

    if (!policy_changed && !verify_due && !enforce_due && !need_restore) {
        if (is_verbose_logging() && ready) {
            if (!profile.active && !s_probe_1p_logged) {
                s_probe_1p_logged = true;
                log_engine_probe("1P", false);
            } else if (profile.active && !s_probe_active_logged) {
                s_probe_active_logged = true;
                log_engine_probe("active", compact_pools);
            }
            log_texture_cvars_once(ready);
        }
        return;
    }

    const std::uint32_t prev_players = s_last_players;
    s_last_players = active_players;
    s_last_custom_map = custom_map;

    if (profile.active) {
        s_last_enforce_ms = now_ms;
        const bool track_drift = !policy_changed;
        std::string drifted_keys;

        const auto values_equal = [](const std::optional<std::string>& cur, const std::string& target, bool float_eq) {
            if (!cur.has_value()) return false;
            if (!float_eq) return *cur == target;
            const float a = std::strtof(cur->c_str(), nullptr);
            const float b = std::strtof(target.c_str(), nullptr);
            return std::fabs(a - b) <= 0.02f;
        };

        const auto record_drift = [&](const char* name, const std::optional<std::string>& cur, const std::string& target) {
            if (!track_drift) return;
            if (!drifted_keys.empty()) drifted_keys += ", ";
            drifted_keys += name;
            drifted_keys += '(';
            drifted_keys += cur.value_or("na");
            drifted_keys += "->";
            drifted_keys += target;
            drifted_keys += ')';
        };

        const auto apply_setting = [&](const char* name, const std::string& target, bool float_eq = false, bool log_drift = true) {
            const std::string key(name);
            if (s_unsupported_settings.contains(key)) return;
            const auto cur = named_setting_value(name);
            if (cur.has_value() && !s_saved_originals.contains(key)) {
                s_saved_originals.emplace(key, *cur);
            }
            if (!values_equal(cur, target, float_eq)) {
                const auto res = change_named_setting(name, target, false);
                if (res.starts_with("error: ")) {
                    if (ready) {
                        s_unsupported_settings.insert(key);
                        log_verbose("[Splitscreen] [Scaling] Native setting unavailable '{}': {}", name, res);
                    }
                } else if (log_drift) {
                    record_drift(name, cur, target);
                }
            }
        };

        // Caps a numeric CVar downward only (never raises it above what TierManager's Low/Medium preset set).
        const auto apply_setting_cap_u32 = [&](const char* name, std::uint32_t max_val) {
            const std::string key(name);
            if (s_unsupported_settings.contains(key)) return;
            const auto cur = named_setting_value(name);
            if (cur.has_value() && !s_saved_originals.contains(key)) {
                s_saved_originals.emplace(key, *cur);
            }
            if (cur.has_value()) {
                char* end_ptr = nullptr;
                const unsigned long parsed = std::strtoul(cur->c_str(), &end_ptr, 10);
                if (end_ptr != cur->c_str() && parsed <= max_val) {
                    return;
                }
            }
            const std::string target = std::to_string(max_val);
            const auto res = change_named_setting(name, target, false);
            if (res.starts_with("error: ")) {
                if (ready) {
                    s_unsupported_settings.insert(key);
                    log_verbose("[Splitscreen] [Scaling] Native setting unavailable '{}': {}", name, res);
                }
            } else {
                record_drift(name, cur, target);
            }
        };

        const auto apply_setting_cap_float = [&](const char* name, float max_val) {
            const std::string key(name);
            if (s_unsupported_settings.contains(key)) return;
            const auto cur = named_setting_value(name);
            if (cur.has_value() && !s_saved_originals.contains(key)) {
                s_saved_originals.emplace(key, *cur);
            }
            if (cur.has_value()) {
                char* end_ptr = nullptr;
                const float parsed = std::strtof(cur->c_str(), &end_ptr);
                if (end_ptr != cur->c_str() && std::isfinite(parsed) && parsed <= max_val + 0.02f) {
                    return;
                }
            }
            const std::string target = std::format("{:.2f}", max_val);
            const auto res = change_named_setting(name, target, false);
            if (res.starts_with("error: ")) {
                if (ready) {
                    s_unsupported_settings.insert(key);
                    log_verbose("[Splitscreen] [Scaling] Native setting unavailable '{}': {}", name, res);
                }
            } else {
                record_drift(name, cur, target);
            }
        };

        const auto restore_if_saved = [&](const char* name, bool float_eq = false) {
            const std::string key(name);
            const auto it = s_saved_originals.find(key);
            if (it == s_saved_originals.end() || s_unsupported_settings.contains(key)) return;
            const auto cur = named_setting_value(name);
            if (!values_equal(cur, it->second, float_eq)) {
                const auto res = change_named_setting(name, it->second, false);
                if (!res.starts_with("error: ")) {
                    record_drift(name, cur, it->second);
                }
            }
        };

        const std::string trim_age_str = std::to_string(
            profile.transient_trim_age_frames > 0 ? profile.transient_trim_age_frames : kTransientTrimAgeFrames);
        const std::uint32_t headroom_kb = (profile.texture_headroom_kb > 0) ? profile.texture_headroom_kb : 32768u;
        const std::uint32_t on_demand_kb = (profile.on_demand_pool_kb > 0) ? profile.on_demand_pool_kb : 2048u;

        apply_setting("TextureStreaming.OverridePoolSize", "1");
        {
            const std::string key("TextureStreaming.PoolSize");
            if (!s_unsupported_settings.contains(key)) {
                const auto cur = named_setting_value(key.c_str());
                if (cur.has_value() && !s_saved_originals.contains(key)) {
                    s_saved_originals.emplace(key, *cur);
                }
                std::uint32_t cur_kb = 0u;
                bool parsed_ok = false;
                if (cur.has_value()) {
                    char* end_ptr = nullptr;
                    const unsigned long parsed = std::strtoul(cur->c_str(), &end_ptr, 10);
                    if (end_ptr != cur->c_str()) {
                        cur_kb = static_cast<std::uint32_t>(parsed);
                        parsed_ok = true;
                    }
                }
                const std::uint32_t target_kb = profile.texture_pool_kb();
                if (!parsed_ok || should_reclamp_texture_pool_kb(cur_kb, target_kb, policy_changed)) {
                    const std::string target_str = std::to_string(target_kb);
                    const auto res = change_named_setting(key.c_str(), target_str, false);
                    if (res.starts_with("error: ")) {
                        if (ready) {
                            s_unsupported_settings.insert(key);
                            log_verbose("[Splitscreen] [Scaling] Native setting unavailable '{}': {}", key, res);
                        }
                    } else {
                        record_drift(key.c_str(), cur, target_str);
                    }
                }
            }
        }
        apply_setting("TextureStreaming.PoolHeadroomSize", std::to_string(headroom_kb));
        apply_setting("TextureStreaming.OnDemandPoolSize", std::to_string(on_demand_kb));
        if (profile.sweepable_initial_virtual_bytes > 0) {
            apply_setting("TextureStreaming.SweepableVirtualPoolInitialVirtualSize",
                std::to_string(profile.sweepable_initial_virtual_bytes));
        }
        if (profile.sweepable_extend_virtual_bytes > 0) {
            apply_setting("TextureStreaming.SweepableVirtualPoolExtendVirtualSize",
                std::to_string(profile.sweepable_extend_virtual_bytes));
        }
        // Trigger TrimFallbackOverflow only when shrinking pools (player join or forced reapply),
        // never every 2 seconds during normal gameplay (which otherwise purges UI/skater textures).
        if ((players_changed && active_players > prev_players) || forced_reapply) {
            apply_setting("TextureStreaming.TrimFallbackOverflow", "1", false, false);
        }
        apply_setting("TextureStreaming.UnloadInPlaceEnable", "1");
        if (profile.instant_unloading) {
            apply_setting("TextureStreaming.InstantUnloadingEnable", "1");
        } else {
            restore_if_saved("TextureStreaming.InstantUnloadingEnable");
        }
        if (profile.mipmap_bias > 0.0f) {
            const std::string bias_str = std::format("{:.2f}", profile.mipmap_bias);
            apply_setting("TextureStreaming.MipmapBiasHigh", bias_str, true);
            apply_setting("TextureStreaming.MipmapBiasLow", bias_str, true);
        } else if (players_changed && prev_players >= 3u) {
            restore_if_saved("TextureStreaming.MipmapBiasHigh", true);
            restore_if_saved("TextureStreaming.MipmapBiasLow", true);
        }
        if (profile.max_streaming_load_mb > 0) {
            apply_setting("TextureStreaming.MaxStreamingLoadSizeMB", std::to_string(profile.max_streaming_load_mb));
        } else if (players_changed && prev_players >= 4u) {
            restore_if_saved("TextureStreaming.MaxStreamingLoadSizeMB");
        }
        if (profile.skip_mipmap_count > 0) {
            apply_setting("Texture.SkipMipmapCount", std::to_string(profile.skip_mipmap_count));
        } else if (players_changed && prev_players >= 3u) {
            restore_if_saved("Texture.SkipMipmapCount");
        }
        // Cap TierManager-owned shadow/envmap CVars downward only at 3P/4P.
        // Never restore stale boot-time Ultra originals inside the 2s watchdog on 2P;
        // instead trigger a single TierManager rebuild when stepping down from 3P/4P to 2P.
        if (profile.shadowmap_res > 0) {
            apply_setting_cap_u32("WorldRender.ShadowmapResolution", profile.shadowmap_res);
        }
        if (profile.shadowmap_slices > 0) {
            apply_setting_cap_u32("WorldRender.ShadowmapSliceCount", profile.shadowmap_slices);
        }
        if (profile.sky_envmap_res > 0) {
            apply_setting_cap_u32("WorldRender.SkyEnvmapResolution", profile.sky_envmap_res);
        }
        if (profile.local_ibl_shadow_res > 0) {
            apply_setting_cap_u32("WorldRender.LocalIBLShadowmapResolution", profile.local_ibl_shadow_res);
        }
        if (profile.disable_distant_shadow_cache) {
            apply_setting("WorldRender.DistantShadowCacheEnable", "0");
        }
        if (profile.disable_dynamic_sky_vis) {
            apply_setting("WorldRender.DynamicSkyVisEnable", "0");
        }
        if (players_changed && prev_players >= 3u && active_players <= 2u) {
            request_tier_rebuild();
        }
        apply_setting("RenderDevice.RenderAheadLimit", std::to_string(profile.render_ahead_limit));
        apply_setting("RenderDevice.TripleBufferingEnable", "0");
        if (profile.disable_vsync) {
            apply_setting("RenderDevice.VSyncEnable", "0");
        } else {
            restore_if_saved("RenderDevice.VSyncEnable");
        }
        apply_setting("RenderDevice.Dx12EnableTransientTexturePoolTrim", "1");
        apply_setting("RenderDevice.Dx12TransientTexturePoolHeapTrimAgeThreshold", trim_age_str);
        apply_setting("RenderDevice.Dx12TransientTexturePoolResourceCacheTrimAgeThreshold", trim_age_str);
        apply_setting("RenderDevice.TransientResourceAllocatorTrimEnable", "1");
        apply_setting("RenderDevice.TransientResourceAllocatorTrimDelayFrames", trim_age_str);
        apply_setting("RenderDevice.TransientResourceAllocatorCacheExpireFrames", trim_age_str);
        apply_setting("RenderDevice.FrameResourceFreeEnable", "1");
        apply_setting("RenderDevice.FrameResourceFreeFrameCount", "2");
        if (profile.parallel_transform_jobs > 0) {
            apply_setting("EcsWorldTransform.ParallelWorldTransformUpdateJobCount",
                std::to_string(profile.parallel_transform_jobs));
        }
        // Reduce Host background subsystem overhead at 3P/4P (restored automatically on 1P exit)
        if (!is_guest && active_players >= 3u) {
            apply_setting("Replay.Enable", "0");
            apply_setting("Enlighten.JobCount", "1");
            apply_setting("Enlighten.LightProbeJobsMax", "1");
            apply_setting("ClothSystem.ClientClothWorldThreadCount", "1");
            apply_setting("Ant.SceneOpMatrixThreadCount", "1");
            apply_setting("WorldRender.TransformProviderWideProcessThreads", "1");
        } else if (!is_guest && players_changed && prev_players >= 3u) {
            restore_if_saved("Replay.Enable");
            restore_if_saved("Enlighten.JobCount");
            restore_if_saved("Enlighten.LightProbeJobsMax");
            restore_if_saved("ClothSystem.ClientClothWorldThreadCount");
            restore_if_saved("Ant.SceneOpMatrixThreadCount");
            restore_if_saved("WorldRender.TransformProviderWideProcessThreads");
        }
        if (profile.mesh_lod_scale > 0.0f) {
            // Cap downward only so Low Mesh Quality's native 0.41 is never raised to 0.75/0.85.
            apply_setting_cap_float("Mesh.GlobalLodScale", profile.mesh_lod_scale);
        }

        if (!drifted_keys.empty() && is_verbose_logging()) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Scaling] Re-enforced drifted CVars (role={}, players={}): {}",
                is_guest ? "Guest" : "Host", active_players, drifted_keys);
        }

        if (players_changed || forced_reapply) {
            s_pending_verify_reapply_ms = now_ms + 1200u;
        }
        if (players_changed) {
            s_pending_settle_trim_ms = now_ms + 5000;
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Scaling] Active profile updated (role={}, players={}, vram_budget={} MB, tex_pool={} MB, skip_mip={}, mip_bias={:.2f}, shadow={}x{}, mesh_pool={} MB, workers_cli={}, job_spin={:.0f} us, gi={:.0f} Hz, lod={:.2f}, compact_pools={})",
                is_guest ? "Guest" : "Host",
                active_players,
                vram_budget_mb,
                profile.texture_pool_mb,
                profile.skip_mipmap_count,
                profile.mipmap_bias,
                profile.shadowmap_res,
                profile.shadowmap_slices,
                profile.mesh_pool_mb,
                profile.worker_threads,
                profile.job_spin_us,
                profile.gi_throttle_hz,
                profile.mesh_lod_scale,
                compact_pools ? 1 : 0);
        }
    } else {
        s_pending_verify_reapply_ms = 0;
        s_last_enforce_ms = 0;
        if (!s_saved_originals.empty()) {
            for (const auto& [name, orig_val] : s_saved_originals) {
                if (!s_unsupported_settings.contains(name)) {
                    (void)change_named_setting(name, orig_val, false);
                }
            }
            s_saved_originals.clear();
            s_probe_active_logged = false;
            s_pending_settle_trim_ms = now_ms + 2000;
            logging::write(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Scaling] Restored Host 1P resource settings after all guests despawned");
        }
    }

    if (is_verbose_logging() && ready) {
        if (!profile.active && !s_probe_1p_logged) {
            s_probe_1p_logged = true;
            log_engine_probe("1P", false);
        } else if (profile.active && !s_probe_active_logged) {
            s_probe_active_logged = true;
            log_engine_probe("active", compact_pools);
        }
        log_texture_cvars_once(ready);
    }
}

} // namespace detail

bool should_use_compact_guest_pools_env() noexcept {
    return should_use_compact_guest_pools(
        detail::is_guest_process_env_or_cli(),
        detail::read_env_bool(L"RESKATE_SPLITSCREEN_CUSTOM_MAP"),
        detail::read_env_bool(L"RESKATE_SPLITSCREEN_FULL_POOLS"));
}

void notify_tier_rebuilt() noexcept {
    detail::request_scaling_reapply();
    auto& c = detail::ctx();
    if (c.pending_hdr_display_reinit.exchange(false, std::memory_order_relaxed)) {
        std::lock_guard lock(c.mutex);
        if (c.is_guest) {
            c.last_applied_guest_w = 0;
            c.last_applied_guest_h = 0;
            c.windows_tiled = false;
        } else {
            c.last_applied_host_w = 0;
            c.last_applied_host_h = 0;
            c.pending_tile_windows.store(true, std::memory_order_relaxed);
        }
        logging::write(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] [Graphics] HDR state changed across tier rebuild; forcing display swapchain re-init.");
    }
}

bool install_startup_scaling(std::uintptr_t base) noexcept {
    if (!base) return false;
    if (!detail::is_guest_process_env_or_cli()) {
        return true; // Preserve Host singleplayer startup defaults until a guest joins.
    }

    const bool custom_map = detail::read_env_bool(L"RESKATE_SPLITSCREEN_CUSTOM_MAP");
    const std::uint32_t env_players = detail::read_env_u32(L"RESKATE_SPLITSCREEN_PLAYERS");
    const std::uint32_t planned_players = (env_players > 0) ? std::clamp(env_players, 2u, 4u) : 2u;
    const std::uint32_t cores = detail::query_logical_core_count_scaling();
    ScalingProfile profile = compute_scaling_profile(
        true, planned_players, cores, detail::query_physical_vram_budget_mb(), custom_map);

    if (const std::uint32_t env_workers = detail::read_env_u32(L"RESKATE_SPLITSCREEN_WORKER_THREADS"); env_workers > 0) {
        profile.worker_threads = std::clamp(env_workers, 2u, 16u);
    }
    if (const std::uint32_t env_tex_kb = detail::read_env_u32(L"RESKATE_SPLITSCREEN_TEX_POOL_KB"); env_tex_kb > 0) {
        profile.texture_pool_mb = (std::max)(128u, env_tex_kb / 1024u);
    }
    if (const std::uint32_t env_mesh_mb = detail::read_env_u32(L"RESKATE_MESH_POOL_MB"); env_mesh_mb > 0) {
        profile.mesh_pool_mb = std::clamp(env_mesh_mb, kGuestCompactMeshPoolMinMb, 3584u);
    }

    {
        std::lock_guard lock(detail::g_startup_mutex);
        detail::g_guest_startup_profile = profile;
        detail::g_guest_startup_script = build_guest_startup_lua_script(profile);
    }

    std::string error;
    const bool ready = lua_startup::add_callback(base, &detail::apply_guest_startup_lua, error);
    if (!ready) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] [Scaling] Startup Lua resource hook unavailable: {}", error);
    }
    return ready;
}

void before_level_transition([[maybe_unused]] std::uintptr_t base, unsigned next) noexcept {
    const bool is_guest = detail::g_is_guest.load(std::memory_order_relaxed);
    if (should_guest_exit_on_level_transition(is_guest, next)) {
        detail::begin_guest_dropout_exit(next);
        return;
    }
    // Frostbite Shutdown = 25 (triggers on native Quit before DestroyWindow/ExitProcess).
    if (next == 25u) {
        detail::perf_emit_summary("game_shutdown", true);
        return;
    }
    if (next == 24u) {
        return;
    }
    const bool split_active = detail::g_splitscreen_active.load(std::memory_order_relaxed);
    if (split_active || is_guest) {
        for (const char* name : kSplitscreenLoadStateProviderCVars) {
            const std::string key(name);
            if (detail::g_unsupported_settings.contains(key)) continue;
            const auto cur = named_setting_value(name);
            if (cur.has_value() && !detail::g_saved_originals.contains(key)) {
                detail::g_saved_originals.emplace(key, *cur);
            }
            if (!cur.has_value() || (*cur != "0" && *cur != "false")) {
                (void)change_named_setting(name, "0", false);
            }
        }
    }
    if (should_trim_on_level_transition_state(split_active, is_guest, next)) {
        detail::trim_process_working_set("level_transition", true);
    }
    detail::request_scaling_reapply();
}

} // namespace dingosdk::splitscreen
