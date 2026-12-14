#include "splitscreen_internal.h"
#include "splitscreen_scaling_model.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Engine/Game/World/world_layers.h"
#include "Extension/Progression/local_challenge_runtime.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Launcher/game_settings.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Extension/Boot/offline_steam.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Profile/local_profile.h"
#include "Extension/Profile/database_codec.h"
#include "Extension/Profile/runtime_internal.h"
#include "Engine/Core/Storage/save_database.h"
#include "Extension/Trainer/trainer.h"
#include "Extension/Skater/no_bail.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <Windows.h>
#include <Psapi.h>
#include <winternl.h>

namespace dingosdk::splitscreen {
using namespace detail;

namespace detail {

// Creates the Win32 Job Object configured with KILL_ON_JOB_CLOSE (Decision 39)
HANDLE create_child_job_object() noexcept {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        logging::write(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] Failed to create Win32 Job Object");
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        logging::write(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] Failed to set Job Object extended limits");
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

// Dynamically sized module path resolver to safely handle long paths (> MAX_PATH)
static std::wstring get_module_path(HMODULE module) {
    DWORD size = 1024;
    std::wstring path;
    for (;;) {
        path.resize(size);
        const DWORD len = GetModuleFileNameW(module, path.data(), size);
        if (len == 0) return {};
        if (len < size) {
            path.resize(len);
            return path;
        }
        if (size >= 65536) return {};
        size *= 2;
    }
}

// Read PEB ImageBaseAddress from remote 64-bit process
std::uintptr_t get_remote_image_base(HANDLE process) noexcept {
    using PFN_NtQueryInformationProcess = NTSTATUS(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return 0;
    const auto query = reinterpret_cast<PFN_NtQueryInformationProcess>(
        GetProcAddress(ntdll, "NtQueryInformationProcess"));
    if (!query) return 0;

    PROCESS_BASIC_INFORMATION info{};
    ULONG len = 0;
    if (query(process, ProcessBasicInformation, &info, sizeof(info), &len) != 0 || !info.PebBaseAddress) {
        return 0;
    }

    std::uintptr_t base = 0;
    SIZE_T bytes_read = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<const char*>(info.PebBaseAddress) + 0x10, &base, sizeof(base), &bytes_read) ||
        bytes_read != sizeof(base)) {
        return 0;
    }
    return base;
}

bool is_singleplayer_freeskate() noexcept {
    if (is_online_session_blocking_splitscreen()) {
        return false;
    }
    const auto& challenges = profile_runtime::challenge_runtime();
    if (!challenges.selected.empty()) {
        return false;
    }
    return true;
}

void parse_command_line(ServiceContext& c) noexcept {
    wchar_t guest_env[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_GUEST", guest_env, 16) > 0 && guest_env[0] == L'1') {
        c.is_guest = true;
        c.enabled = true;
    }
    const wchar_t* cmd = GetCommandLineW();
    if (cmd && wcsstr(cmd, L"-splitscreen-guest") != nullptr) {
        c.is_guest = true;
        c.enabled = true;
    }

    wchar_t env_preset[64]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_PRESET", env_preset, 64) > 0) {
        c.graphics_preset = path_utf8(env_preset);
        c.optimize_graphics = true;
    }
    const wchar_t* preset_arg = cmd ? wcsstr(cmd, L"-splitscreen-preset ") : nullptr;
    if (preset_arg) {
        wchar_t preset_buf[64]{};
        int i = 0;
        const wchar_t* p = preset_arg + 20;
        while (*p && *p != L' ' && i < 63) {
            preset_buf[i++] = *p++;
        }
        c.graphics_preset = path_utf8(preset_buf);
        c.optimize_graphics = true;
    }

    wchar_t env_verb[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_VERBOSE", env_verb, 8) > 0) {
        c.verbose_logging = (env_verb[0] == L'1');
    }
    if (wcsstr(cmd, L"-splitscreen-verbose") != nullptr) {
        c.verbose_logging = true;
    }

    wchar_t env_slot[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_SLOT", env_slot, 16) > 0) {
        c.guest_slot = static_cast<std::uint32_t>(_wtoi(env_slot));
    }
    const wchar_t* slot_arg = wcsstr(cmd, L"-slot ");
    if (slot_arg) {
        c.guest_slot = static_cast<std::uint32_t>(_wtoi(slot_arg + 6));
    }

    wchar_t env_pad[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_PAD", env_pad, 16) > 0) {
        c.guest_pad_slot = static_cast<std::uint32_t>(_wtoi(env_pad));
    }
    const wchar_t* pad_arg = wcsstr(cmd, L"-pad-slot ");
    if (pad_arg) {
        c.guest_pad_slot = static_cast<std::uint32_t>(_wtoi(pad_arg + 10));
    }

    if (c.is_guest) {
        if (c.guest_slot < 1 || c.guest_slot > 3) {
            c.guest_slot = 1;
        }
        if (c.guest_pad_slot < 1 || c.guest_pad_slot > 3) {
            c.guest_pad_slot = c.guest_slot;
        }
    }

    if (wcsstr(cmd, L"-loopback") != nullptr) {
        c.loopback_mode = true;
    }

    const wchar_t* layout_arg = wcsstr(cmd, L"-layout ");
    if (layout_arg) {
        wchar_t layout_buf[32]{};
        int i = 0;
        const wchar_t* p = layout_arg + 8;
        while (*p && *p != L' ' && i < 31) {
            layout_buf[i++] = *p++;
        }
        std::string narrow_layout;
        for (const wchar_t ch : layout_buf) {
            if (!ch) break;
            narrow_layout.push_back(static_cast<char>(ch & 0x7f));
        }
        c.layout = parse_layout(narrow_layout);
    }

    c.preserve_aspect_ratio = false;

    wchar_t env_audio[32]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO", env_audio, 32) > 0) {
        std::string narrow_audio;
        for (const wchar_t ch : env_audio) {
            if (!ch) break;
            narrow_audio.push_back(static_cast<char>(ch & 0x7f));
        }
        c.audio_mode = parse_audio_mode(narrow_audio);
    }
    const wchar_t* audio_arg = wcsstr(cmd, L"-audio-mode ");
    if (audio_arg) {
        wchar_t audio_buf[32]{};
        int i = 0;
        const wchar_t* p = audio_arg + 12;
        while (*p && *p != L' ' && i < 31) {
            audio_buf[i++] = *p++;
        }
        std::string narrow_audio;
        for (const wchar_t ch : audio_buf) {
            if (!ch) break;
            narrow_audio.push_back(static_cast<char>(ch & 0x7f));
        }
        c.audio_mode = parse_audio_mode(narrow_audio);
    }

    wchar_t env_invert[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO_INVERTED", env_invert, 8) > 0) {
        c.audio_inverted = (env_invert[0] == L'1');
    }
    const wchar_t* invert_arg = cmd ? wcsstr(cmd, L"-audio-inverted ") : nullptr;
    if (invert_arg) {
        c.audio_inverted = (invert_arg[16] == L'1');
    }

    wchar_t env_fps[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_FPS", env_fps, 8) > 0) {
        c.show_fps = (env_fps[0] == L'1');
        g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    }
    const wchar_t* fps_arg = cmd ? wcsstr(cmd, L"-splitscreen-fps ") : nullptr;
    if (fps_arg) {
        c.show_fps = (fps_arg[17] == L'1');
        g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    }

    wchar_t env_hdr[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_HDR", env_hdr, 8) > 0) {
        c.monitor_hdr.fill(env_hdr[0] == L'1');
    }
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_HDR", env_hdr, 8) > 0) {
        c.monitor_hdr.fill(env_hdr[0] == L'1');
    }
    const wchar_t* hdr_arg = cmd ? wcsstr(cmd, L"-splitscreen-hdr ") : nullptr;
    if (hdr_arg) {
        c.monitor_hdr.fill(hdr_arg[17] == L'1');
    }
}

// Builds an environment block for the guest process inheriting the parent environment
// but overriding splitscreen-specific settings (resolution, forced windowed, offline steam)
static std::vector<wchar_t> create_guest_environment_block(std::uint32_t slot, std::uint32_t width, std::uint32_t height, std::uint32_t pad_slot, const std::wstring& wide_layout, bool verbose, [[maybe_unused]] bool preserve_aspect, const std::wstring& wide_audio, bool mute_guest, bool audio_inverted, const std::wstring& wide_preset, bool show_fps, bool hdr_enabled, const ScalingProfile& scaling, bool custom_map, std::uint32_t planned_players) {
    LPWCH env_strings = GetEnvironmentStringsW();
    if (!env_strings) return {};

    auto env_map = parse_environment_block(env_strings);
    FreeEnvironmentStringsW(env_strings);

    env_map[L"RESKATE_SPLITSCREEN_GUEST"] = L"1";
    env_map[L"RESKATE_SPLITSCREEN_SLOT"] = std::to_wstring(slot);
    env_map[L"RESKATE_SPLITSCREEN_PAD"] = std::to_wstring(pad_slot);
    env_map[L"RESKATE_SPLITSCREEN_LAYOUT"] = wide_layout;
    env_map[L"RESKATE_SPLITSCREEN_AUDIO"] = wide_audio;
    env_map[L"RESKATE_SPLITSCREEN_AUDIO_INVERTED"] = audio_inverted ? L"1" : L"0";
    if (mute_guest) {
        env_map[L"RESKATE_MUTE"] = L"1";
    }
    if (!wide_preset.empty()) {
        env_map[L"RESKATE_SPLITSCREEN_PRESET"] = wide_preset;
    }
    env_map[L"RESKATE_SPLITSCREEN_FPS"] = show_fps ? L"1" : L"0";
    env_map[L"RESKATE_SPLITSCREEN_HDR"] = hdr_enabled ? L"1" : L"0";
    env_map[L"RESKATE_HDR"] = hdr_enabled ? L"1" : L"0";
    if (launcher::offline_mode()) {
        env_map[L"RESKATE_OFFLINE"] = L"1";
        env_map[L"RESKATE_OFFLINE_STEAM_ID"] = std::to_wstring(launcher::offline_steam_id() + slot);
    } else {
        env_map.erase(L"RESKATE_OFFLINE");
    }
    env_map[L"RESKATE_FORCE_WINDOWED"] = L"1";
    env_map[L"RESKATE_WINDOW_WIDTH"] = std::to_wstring(width);
    env_map[L"RESKATE_WINDOW_HEIGHT"] = std::to_wstring(height);
    env_map[L"RESKATE_SPLITSCREEN_VERBOSE"] = verbose ? L"1" : L"0";
    env_map[L"RESKATE_SPLITSCREEN_ASPECT"] = L"0";
    env_map[L"RESKATE_SPLITSCREEN_CUSTOM_MAP"] = custom_map ? L"1" : L"0";
    env_map[L"RESKATE_SPLITSCREEN_PLAYERS"] = std::to_wstring(planned_players);
    env_map[L"RESKATE_SPLITSCREEN_WORKER_THREADS"] = std::to_wstring(scaling.worker_threads);
    env_map[L"RESKATE_SPLITSCREEN_TEX_POOL_KB"] = std::to_wstring(scaling.texture_pool_kb());
    // Cap Frostbite's per-guest mesh streaming pool on stock maps via RESKATE_SPLITSCREEN_GUEST_MESH_POOL_MB
    // (Runtime/client_tick.cpp) so switching to a custom map later can still size its pool for custom meshes.
    if (!custom_map && env_map.find(L"RESKATE_MESH_POOL_MB") == env_map.end()) {
        env_map[L"RESKATE_SPLITSCREEN_GUEST_MESH_POOL_MB"] = std::to_wstring(scaling.mesh_pool_mb);
    }

    std::vector<wchar_t> buffer;
    for (const auto& [k, v] : env_map) {
        const std::wstring line = k + L"=" + v;
        buffer.insert(buffer.end(), line.begin(), line.end());
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');
    return buffer;
}

void begin_guest_dropout_exit(unsigned next_state) noexcept {
    static std::atomic<bool> s_guest_exiting{false};
    if (s_guest_exiting.exchange(true)) return;

    perf_emit_summary(next_state == 25u ? "game_shutdown" : "guest_dropout", true);

    std::uint32_t slot_val = 1u;
    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        if (!c.is_guest) return;
        slot_val = c.guest_slot;
        if (c.ipc_state && slot_val >= 1u && slot_val <= 3u) {
            c.ipc_state->peer_dropout_requested[slot_val] = 1u;
            c.ipc_state->peer_in_world[slot_val] = 0u;
            c.ipc_state->peer_present_fps_x100[slot_val] = 0u;
            c.ipc_state->peer_work_ms_x100[slot_val] = 0u;
            c.ipc_state->peer_heartbeat_ms[slot_val] = 0u;
            ++c.ipc_state->sequence;
        }
    }

    if (HWND wnd = find_current_process_window(); wnd && IsWindow(wnd)) {
        ShowWindow(wnd, SW_HIDE);
    }

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Guest slot {} entered native exit state {}; signaling Host dropout and exiting cleanly.",
        slot_val, next_state);

    try {
        std::thread([]() noexcept {
            Sleep(500);
            ExitProcess(0);
        }).detach();
    } catch (...) {
        ExitProcess(0);
    }
}

} // namespace detail

bool is_online_session_blocking_splitscreen() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    const auto mp = multiplayer::model();
    const bool mp_active = mp.active || multiplayer_session_active();
    const bool loopback_host = c.loopback_host_active || ((c.ipc_state != nullptr) && c.ipc_state->host_session_active);
    return is_online_multiplayer_blocking_splitscreen(
        mp_active,
        mp.lobby_joining,
        loopback_host,
        static_cast<std::uint32_t>(active_guest_count(c)),
        c.is_guest);
}

void prepare_guest_data_container(std::uint32_t slot, bool want_hdr, std::string_view preset, std::string_view options_str) noexcept {
    try {
        log_verbose("[Splitscreen] [GuestPrep] prepare_guest_data_container: slot={}, want_hdr={}, preset='{}', options_len={}",
            slot, want_hdr ? "true" : "false", preset, options_str.size());
        const auto reskate_root = user_data::root();
        const auto root = splitscreen_paths::guest_game_root(reskate_root, static_cast<int>(slot));
        std::error_code ec;
        std::filesystem::create_directories(root / L"Skate" / L"cache", ec);
        std::filesystem::create_directories(root / L"Skate" / L"CrashDumps", ec);
        std::filesystem::create_directories(root / L"Skate" / L"data", ec);

        const auto host_data = reskate_root / L"Game" / L"Skate" / L"data";
        const auto guest_data = root / L"Skate" / L"data";
        for (const auto& fname : {L"savedcpu.score", L"device_signature.txt", L"tier-manager-cache.json"}) {
            const auto src = host_data / fname;
            const auto dst = guest_data / fname;
            if (std::filesystem::exists(src, ec) && !std::filesystem::exists(dst, ec)) {
                std::filesystem::copy_file(src, dst, std::filesystem::copy_options::skip_existing, ec);
            }
        }

        {
            static std::mutex s_profile_seed_mutex;
            std::lock_guard seed_lock(s_profile_seed_mutex);
            ensure_splitscreen_profile_container();
        }
        auto ss_path = splitscreen_profile_container_path();
        if (ss_path.empty()) {
            ss_path = singleplayer_profile_container_path();
        }
        if (!ss_path.empty() && std::filesystem::exists(ss_path, ec)) {
            for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                const auto guest_account_dir = guest_data / L"2" / candidate;
                if (!std::filesystem::exists(guest_account_dir, ec)) {
                    copy_container_directory(ss_path, guest_account_dir);
                }
            }
            auto saved = launcher_game_settings::load(guest_data);
            if (!saved.folders.empty()) {
                launcher_game_settings::Values changes;
                changes["HDR"] = want_hdr;
                if (const auto it_wm = saved.values.find("WindowedMode");
                    it_wm != saved.values.end() && std::holds_alternative<std::int32_t>(it_wm->second)) {
                    changes["WindowedMode"] = std::int32_t{0};
                }
                if (saved.values.contains("Accessibility_Party_Menu_Narration")) {
                    changes["Accessibility_Party_Menu_Narration"] = false;
                }
                std::string fallback_opts;
                if (!preset.empty() && preset != "Custom") {
                    fallback_opts = launcher_game_settings::preset_options("", preset_to_level(preset));
                }
                const std::string resolved_opts = guest_options_to_write(options_str, fallback_opts);
                if (!resolved_opts.empty()) {
                    changes[launcher_game_settings::options_key] = resolved_opts;
                }

                // Mirror Player 1's audio volume and audio settings upon join (Slice 3.6)
                const auto host_saved = launcher_game_settings::load(host_data);
                for (const auto& audio_key : {
                    "AudioMainVolume_V2",
                    "StoredGlobalAudioMusic_V2",
                    "StoredGlobalAudioSFX_V2",
                    "StoredGlobalAudioVO_V2",
                    "VoiceChatVolumeSetting"
                }) {
                    if (const auto it = host_saved.values.find(audio_key); it != host_saved.values.end()) {
                        changes[audio_key] = it->second;
                    }
                }
                launcher_game_settings::save(saved, changes, "");
                log_verbose("[Splitscreen] [GuestPrep] Successfully prepared guest settings container: Preset='{}', HDR={}, OptionsLen={}",
                    preset, want_hdr ? "true" : "false", resolved_opts.size());
            }
        }

        // Mirror Player 1's unlocked cosmetics and inventory into GuestProfile_<slot> (Slice 4.2, Decision 40)
        // Strict compliance with AGENTS.md: copy only legitimately owned items (owned == 1).
        // Never overwrite cosmetic_loadouts or player_card so P2's customized outfits and board art persist.
        const auto guest_profile_dir = root.parent_path();
        const auto guest_db_path = guest_profile_dir / L"reskate.sqlite3";
        if (!std::filesystem::exists(guest_db_path, ec)) {
            try {
                profile::Store guest_init(guest_db_path);
            } catch (...) {}
        }
        if (std::filesystem::exists(guest_db_path, ec)) {
            try {
                std::optional<profile::Snapshot> host_snapshot_opt;
                if (profile_runtime::local_runtime().store) {
                    host_snapshot_opt = profile_runtime::local_runtime().store->snapshot();
                } else {
                    const auto host_db_path = reskate_root / L"profiles" / L"offline" / L"reskate.sqlite3";
                    if (std::filesystem::exists(host_db_path, ec)) {
                        profile::Store host_store(host_db_path);
                        host_snapshot_opt = host_store.snapshot();
                    }
                }

                if (host_snapshot_opt.has_value()) {
                    const auto& host_snap = *host_snapshot_opt;
                    dingosdk::Json patch_doc = dingosdk::Json::object();
                    std::size_t count_entitlements = 0;
                    std::size_t count_inventory = 0;
                    std::size_t count_catalog = 0;

                    // 1. Entitlements: copy only items owned by Player 1
                    for (const auto& [id, owned] : host_snap.entitlements) {
                        if (owned) {
                            const auto key = storage::row_key(dingosdk::Json::array({id}), 1);
                            patch_doc["entitlements"][key] = dingosdk::Json::array({id, 1});
                            ++count_entitlements;
                        }
                    }

                    // 2. Cosmetic Inventory: copy only items owned by Player 1
                    if (host_snap.customization.contains("inventory") && host_snap.customization["inventory"].is_object()) {
                        for (const auto& [id, val] : host_snap.customization["inventory"].items()) {
                            if (val.is_boolean() && val.get<bool>()) {
                                const auto key = storage::row_key(dingosdk::Json::array({"cosmetic", id}), 2);
                                patch_doc["inventory"][key] = dingosdk::Json::array({"cosmetic", id, 1});
                                ++count_inventory;
                            }
                        }
                    }

                    // 3. Cosmetic Catalog entries: item definitions
                    if (host_snap.customization.contains("catalog") && host_snap.customization["catalog"].is_object()) {
                        for (const auto& [id, def] : host_snap.customization["catalog"].items()) {
                            const auto key = storage::row_key(dingosdk::Json::array({"cosmetic", id}), 2);
                            patch_doc["catalog_entries"][key] = dingosdk::Json::array({"cosmetic", id, def.dump()});
                            ++count_catalog;
                        }
                    }

                    // 4. Host UnlockCosmetics option parity
                    const auto opt_it = host_snap.bool_options.find(std::string(profile::unlock_cosmetics_option));
                    if (opt_it != host_snap.bool_options.end()) {
                        const auto key = storage::row_key(dingosdk::Json::array({"options", std::string(profile::unlock_cosmetics_option)}), 2);
                        patch_doc["player_settings"][key] = dingosdk::Json::array({"options", std::string(profile::unlock_cosmetics_option), opt_it->second ? "true" : "false"});
                    }

                    if (!patch_doc.empty()) {
                        storage::SaveDatabase guest_db(guest_db_path, profile::database::profile_schema());
                        if (guest_db.exists()) {
                            guest_db.patch(std::move(patch_doc));
                            log_verbose("[Splitscreen] [GuestPrep] Mirrored cosmetics to GuestProfile_{}: {} entitlements, {} inventory items, {} catalog entries",
                                slot, count_entitlements, count_inventory, count_catalog);
                        }
                    }
                }
            } catch (const std::exception& db_ex) {
                logging::log(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] [GuestPrep] Failed to mirror cosmetics to GuestProfile_{}: {}", slot, db_ex.what());
            } catch (...) {}
        }

        // Mirror and approve plugins for GuestProfile_<slot>:
        // Ensure splitscreen plugin is approved (on: true) so it executes immediately without prompts
        const auto host_approvals_path = reskate_root / L"plugin_approvals.json";
        const auto guest_approvals_path = guest_profile_dir / L"plugin_approvals.json";
        try {
            dingosdk::Json approvals_json = dingosdk::Json::object();
            if (std::filesystem::exists(host_approvals_path, ec)) {
                std::ifstream in(host_approvals_path, std::ios::binary);
                std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                approvals_json = dingosdk::Json::parse(content, {1 << 20, 4, 65536});
            }
            if (!approvals_json.contains("splitscreen") || !approvals_json["splitscreen"].is_object()) {
                approvals_json["splitscreen"] = dingosdk::Json::object();
            }
            approvals_json["splitscreen"]["on"] = true;
            std::filesystem::create_directories(guest_profile_dir, ec);
            std::ofstream out(guest_approvals_path, std::ios::binary | std::ios::trunc);
            out << approvals_json.dump(2);
            log_verbose("[Splitscreen] [GuestPrep] Synchronized plugin approvals to GuestProfile_{}", slot);
        } catch (const std::exception& ex) {
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "[Splitscreen] [GuestPrep] Failed to sync plugin approvals: {}", ex.what());
        }
    } catch (const std::exception& e) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] [GuestPrep] Error preparing guest data container: {}", e.what());
    } catch (...) {}
}

// Polls a remote thread with periodic process-liveness checks so a crashed guest
// or long initialization never leaves spawn_guest blind on a short wait timeout.
RemoteWaitStatus wait_for_remote_thread(
    HANDLE process,
    HANDLE thread,
    std::uint32_t timeout_ms,
    DWORD& out_exit_code) noexcept
{
    out_exit_code = 0;
    const ULONGLONG start_ms = GetTickCount64();
    for (;;) {
        const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
        const ULONGLONG remaining_ms = (elapsed_ms < timeout_ms) ? (timeout_ms - elapsed_ms) : 0ull;
        const DWORD slice_ms = static_cast<DWORD>(
            (remaining_ms < kGuestWaitPollMs) ? remaining_ms : static_cast<ULONGLONG>(kGuestWaitPollMs));
        const DWORD wait_res = WaitForSingleObject(thread, slice_ms);
        if (wait_res == WAIT_OBJECT_0) {
            if (!GetExitCodeThread(thread, &out_exit_code)) {
                out_exit_code = 0;
            }
            return RemoteWaitStatus::completed;
        }
        if (wait_res != WAIT_TIMEOUT) {
            return RemoteWaitStatus::wait_failed;
        }
        DWORD proc_exit = 0;
        if (GetExitCodeProcess(process, &proc_exit) && proc_exit != STILL_ACTIVE) {
            return RemoteWaitStatus::process_exited;
        }
        if (GetTickCount64() - start_ms >= timeout_ms) {
            return RemoteWaitStatus::timed_out;
        }
    }
}

void spawn_guest(std::uint32_t slot, std::uint32_t pad_slot) noexcept {
    if (slot < 1 || slot > 3) return;
    const std::size_t g_idx = slot - 1;
    auto& c = ctx();
    std::wstring exe_path_str;
    std::wstring wide_layout;
    std::wstring wide_audio;
    std::wstring wide_preset;
    bool opt_graphics = false;
    bool mute_guest = false;
    bool audio_inverted = false;
    HANDLE job = nullptr;
    std::uint32_t guest_w = 960;
    std::uint32_t guest_h = 1080;
    bool verbose = false;
    bool preserve = true;
    bool show_fps = false;
    bool hdr_enabled = false;
    bool custom_map = false;
    std::uint32_t planned_players = 2;
    std::string guest_options;
    ScalingProfile scaling{};
    {
        std::lock_guard lock(c.mutex);
        if (c.is_guest || c.guests[g_idx].process || c.guests[g_idx].is_spawning.load(std::memory_order_relaxed)) return;

        if (is_online_session_blocking_splitscreen()) {
            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                std::string(kOnlineBlocksSplitscreenToast));
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] spawn_guest (slot {}) refused: connected to online multiplayer session", slot);
            return;
        }

        if (!is_singleplayer_freeskate()) {
            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                "Splitscreen can only be initiated in singleplayer freeskate.");
            return;
        }

        c.enabled = true;
        std::array<bool, 4> phys_conn{false, false, false, false};
        for (std::size_t s = 0; s < 4; ++s) {
            phys_conn[s] = is_pad_connected(static_cast<std::uint32_t>(s));
        }
        c.controller_mgr.on_guest_spawned(slot, pad_slot, active_players_mask(c), phys_conn);
        pad_slot = c.controller_mgr.get_player_pad(slot);
        c.guests[g_idx].pad_slot = pad_slot;
        if (slot == 1) c.p2_pad = pad_slot;
        else if (slot == 2) c.p3_pad = pad_slot;
        else if (slot == 3) c.p4_pad = pad_slot;

        c.guests[g_idx].is_spawning.store(true);
        sync_legacy_child_fields(c);
        sync_atomics(c);

        exe_path_str = get_module_path(nullptr);
        if (exe_path_str.empty()) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_guest: Failed to determine executable path");
            c.guests[g_idx].is_spawning.store(false);
            sync_legacy_child_fields(c);
            c.pending_restore_host.store(true);
            sync_atomics(c);
            return;
        }

        if (!is_expected_game_executable(exe_path_str)) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_guest: Executable '{}' is not Skate.exe, aborting spawn", path_utf8(exe_path_str));
            c.guests[g_idx].is_spawning.store(false);
            sync_legacy_child_fields(c);
            c.pending_restore_host.store(true);
            sync_atomics(c);
            return;
        }

        const auto lay_str = layout_name(c.layout);
        wide_layout = std::wstring(lay_str.begin(), lay_str.end());
        const auto audio_str = audio_mode_name(c.audio_mode);
        wide_audio = std::wstring(audio_str.begin(), audio_str.end());
        mute_guest = (c.audio_mode == AudioMode::mute_guest);
        audio_inverted = c.audio_inverted;
        job = c.job_object;

        opt_graphics = c.optimize_graphics;
        const auto ss_state = get_splitscreen_graphics_state(false);
        const auto preset_str = !ss_state.preset.empty() ? ss_state.preset : std::string("Low");
        c.graphics_preset = preset_str;
        c.target_framerate = !ss_state.target_framerate.empty() ? ss_state.target_framerate : "60 FPS";
        c.options_str = ss_state.options_str;
        guest_options = c.options_str;
        wide_preset = std::wstring(preset_str.begin(), preset_str.end());
        show_fps = c.show_fps;
        c.monitor_hdr = ss_state.monitor_hdr;
        c.hdr_initialized = true;

        const auto monitors = enumerate_monitors();
        const auto resolved_mons = ensure_distinct_monitors_for_layout(
            c.p1_monitor, c.p2_monitor, static_cast<std::uint32_t>(monitors.size()), c.layout);
        c.p1_monitor = resolved_mons.p1_monitor;
        c.p2_monitor = resolved_mons.p2_monitor;
        c.host_monitor_index = c.p1_monitor;
        hdr_enabled = resolve_hdr_for_slot(c, slot);

        const std::size_t n_players = total_active_players(c);
        planned_players = static_cast<std::uint32_t>(n_players);
        custom_map = world_layers_custom_level.load(std::memory_order_acquire);
        scaling = compute_scaling_profile(
            true,
            planned_players,
            query_logical_core_count_scaling(),
            query_physical_vram_budget_mb(),
            custom_map);
        bool act_slots[4]{true, false, false, false};
        for (std::size_t i = 0; i < 3; ++i) {
            act_slots[i + 1] = (c.guests[i].pid != 0 || c.guests[i].is_spawning.load(std::memory_order_relaxed));
        }
        act_slots[slot] = true;
        const std::uint32_t p_mons[4]{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
        const auto assigned_vps = compute_assigned_viewports_win32(
            monitors, act_slots, p_mons, c.layout, false, c.monitor_layouts.data());
        const auto* vp = find_viewport_for_slot(assigned_vps, slot);
        if (vp) {
            guest_w = vp->local_rect.width;
            guest_h = vp->local_rect.height;
        } else {
            const std::size_t mon_idx = (slot < 4 && p_mons[slot] < monitors.size()) ? p_mons[slot] : 0;
            const auto& mon_rect = (mon_idx < monitors.size()) ? monitors[mon_idx] : RECT{0, 0, 1920, 1080};
            guest_w = static_cast<std::uint32_t>(mon_rect.right - mon_rect.left) / 2;
            guest_h = static_cast<std::uint32_t>(mon_rect.bottom - mon_rect.top);
        }

        verbose = c.verbose_logging;
        preserve = false;

        if (c.ipc_state) {
            c.ipc_state->player_count = static_cast<std::uint32_t>(n_players);
            c.ipc_state->active_slots[0] = true;
            for (std::size_t i = 0; i < 3; ++i) {
                c.ipc_state->active_slots[i + 1] = (c.guests[i].pid != 0 || c.guests[i].is_spawning.load(std::memory_order_relaxed));
            }
            if (slot < 4u) {
                c.ipc_state->peer_present_fps_x100[slot] = 0;
                c.ipc_state->peer_work_ms_x100[slot] = 0;
                c.ipc_state->peer_in_world[slot] = 0;
                c.ipc_state->peer_heartbeat_ms[slot] = 0;
                c.ipc_state->peer_dropout_requested[slot] = 0;
            }
            strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
            strncpy_s(c.ipc_state->target_framerate, c.target_framerate.c_str(), sizeof(c.ipc_state->target_framerate) - 1);
            strncpy_s(c.ipc_state->options_str, c.options_str.c_str(), sizeof(c.ipc_state->options_str) - 1);
            c.ipc_state->optimize_graphics = opt_graphics;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
                c.ipc_state->monitor_layouts[m] = c.monitor_layouts[m];
            }
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            c.ipc_state->p1_monitor = c.p1_monitor;
            c.ipc_state->p2_monitor = c.p2_monitor;
            c.ipc_state->p3_monitor = c.p3_monitor;
            c.ipc_state->p4_monitor = c.p4_monitor;
            c.ipc_state->show_fps = show_fps;
            c.ipc_state->layout = c.layout;
            c.ipc_state->preserve_aspect_ratio = false;
            c.ipc_state->verbose_logging = c.verbose_logging;
            ++c.ipc_state->sequence;
        }
    }

    c.pending_preset_update.store(true, std::memory_order_relaxed);
    c.pending_fps_update.store(true, std::memory_order_relaxed);
    update_audio_routing(c, true);

    set_splitscreen_profile_active(true);
    partition_cpu(false);
    // Defer tiling to the game tick so pending_preset_update applies per-monitor HDR
    // before tile_windows_edge_to_edge moves the Host window and re-initializes the swapchain.
    c.pending_tile_windows.store(true, std::memory_order_relaxed);

    if (!multiplayer_session_active()) {
        logging::write(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] spawn_guest: Initiating local multiplayer host session on port 25200 (capacity 4)");
        multiplayer::command("host", "25200 4");
    }

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] spawn_guest: Initiating Player {} (slot {}) launch. Layout={}, dimensions={}x{}, pad={}, OptGraphics={}, HDR={}",
        slot + 1, slot, path_utf8(wide_layout), guest_w, guest_h, pad_slot, opt_graphics ? path_utf8(wide_preset) : "Disabled", hdr_enabled ? "Enabled" : "Disabled");

    std::thread([slot, g_idx, exe_path_str, guest_options, wide_layout, wide_audio, audio_inverted, wide_preset, opt_graphics, mute_guest, pad_slot, guest_w, guest_h, job, verbose, preserve, show_fps, hdr_enabled, scaling, custom_map, planned_players]() {
        PROCESS_INFORMATION pi{};
        bool handed_off = false;

        auto abort_spawn = [&]() noexcept {
            if (!handed_off) {
                if (pi.hProcess) {
                    TerminateProcess(pi.hProcess, 0);
                    CloseHandle(pi.hProcess);
                    pi.hProcess = nullptr;
                }
                if (pi.hThread) {
                    CloseHandle(pi.hThread);
                    pi.hThread = nullptr;
                }
            }
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.guests[g_idx].is_spawning.store(false);
            sync_legacy_child_fields(ctx_ref);
            if (active_guest_count(ctx_ref) == 0) {
                ctx_ref.pending_restore_host.store(true);
            }
            sync_atomics(ctx_ref);
        };

        try {
            std::wstring cmd_args = std::format(
                L"\"{}\" -splitscreen-guest -slot {} -pad-slot {} -layout {} -preserve-aspect 0 -audio-mode {} -audio-inverted {}"
                L" -Window.Width {} -Window.Height {} -Window.AutoSize 0 -Window.FullscreenAutoSize 0"
                L" -RenderDevice.FullscreenModeEnable 0 -RenderDevice.WindowedBorderless 0",
                exe_path_str, slot, pad_slot, wide_layout, wide_audio, audio_inverted ? 1 : 0, guest_w, guest_h);
            // Boot all guests with the proven-safe 2P CLI profile (P3/P4-only boot CVars such as
            // -Texture.SkipMipmapCount / -TextureStreaming.PoolHeadroomSize 16384 / shadowmap caps
            // are applied dynamically by scaling_tick once in-world, matching P2's clean 4P behavior).
            const ScalingProfile boot_scaling = compute_scaling_profile(
                true, 2u, query_logical_core_count_scaling(), query_physical_vram_budget_mb(), custom_map);
            cmd_args += L" " + build_guest_scaling_cli_args(boot_scaling);
            if (mute_guest) {
                cmd_args += L" -Audio.Mute 1 -AudioDevice.AudioVolume 0";
            }
            if (!wide_preset.empty()) {
                cmd_args += std::format(L" -splitscreen-preset {}", wide_preset);
            }
            if (show_fps) {
                cmd_args += L" -splitscreen-fps 1";
            }
            if (hdr_enabled) {
                cmd_args += L" -splitscreen-hdr 1";
            } else {
                cmd_args += L" -splitscreen-hdr 0";
            }
            if (verbose) {
                cmd_args += L" -splitscreen-verbose";
            }

            std::vector<wchar_t> cmd_buffer(cmd_args.begin(), cmd_args.end());
            cmd_buffer.push_back(L'\0');

            auto env_block = create_guest_environment_block(slot, guest_w, guest_h, pad_slot, wide_layout, verbose, preserve, wide_audio, mute_guest, audio_inverted, wide_preset, show_fps, hdr_enabled, scaling, custom_map, planned_players);
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] spawn_guest: Creating guest instance (slot {}): {}", slot, path_utf8(cmd_args));
            const auto working_dir = std::filesystem::path(exe_path_str).parent_path().wstring();

            STARTUPINFOW si{sizeof(STARTUPINFOW)};

            prepare_guest_data_container(slot, hdr_enabled, path_utf8(wide_preset), guest_options);

            const BOOL created = CreateProcessW(
                exe_path_str.c_str(),
                cmd_buffer.data(),
                nullptr,
                nullptr,
                FALSE,
                CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                env_block.empty() ? nullptr : env_block.data(),
                working_dir.c_str(),
                &si,
                &pi);

            if (!created) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): CreateProcessW failed (error {:#x})", slot, GetLastError());
                abort_spawn();
                return;
            }

            if (job) {
                if (!AssignProcessToJobObject(job, pi.hProcess)) {
                    logging::log(logging::Level::warning, logging::Channel::runtime,
                        "[Splitscreen] spawn_guest (slot {}): AssignProcessToJobObject failed (error {:#x})", slot, GetLastError());
                }
            }

            const auto image_base = get_remote_image_base(pi.hProcess);
            if (!image_base) {
                logging::write(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: Failed to determine child process image base");
                abort_spawn();
                return;
            }

            launcher::LoaderGate loader_gate;
            try {
                loader_gate = launcher::prepare_loader_for_injection(
                    pi.hProcess, pi.hThread, pi.dwProcessId, image_base);
            } catch (const std::exception& e) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: prepare_loader_for_injection failed: {}", e.what());
                abort_spawn();
                return;
            }

            HMODULE h_self = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&init), &h_self)) {
                logging::write(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: Failed to get current module handle");
                abort_spawn();
                return;
            }

            const auto dll_path_str = get_module_path(h_self);
            if (dll_path_str.empty()) {
                logging::write(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: Failed to get ReSkate.dll path");
                abort_spawn();
                return;
            }

            const auto byte_count = (dll_path_str.size() + 1) * sizeof(wchar_t);
            void* remote_path = VirtualAllocEx(pi.hProcess, nullptr, byte_count, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!remote_path || !WriteProcessMemory(pi.hProcess, remote_path, dll_path_str.c_str(), byte_count, nullptr)) {
                logging::write(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: Failed to allocate/write DLL path in remote process");
                if (remote_path) VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
                abort_spawn();
                return;
            }

            std::string hook_note;
            std::uintptr_t loader = 0;
            try {
                loader = launcher::validated_remote_load_library(pi.hProcess, &hook_note);
            } catch (const std::exception& e) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): validated_remote_load_library failed: {}", slot, e.what());
                VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
                abort_spawn();
                return;
            }
            if (!hook_note.empty()) {
                logging::log(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: {}", hook_note);
            }

            HANDLE h_loader_thread = CreateRemoteThread(pi.hProcess, nullptr, 0,
                reinterpret_cast<LPTHREAD_START_ROUTINE>(loader), remote_path, 0, nullptr);
            if (!h_loader_thread) {
                logging::write(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: CreateRemoteThread for LoadLibraryW failed");
                VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
                abort_spawn();
                return;
            }

            DWORD loader_exit = 0;
            const auto loader_wait = wait_for_remote_thread(pi.hProcess, h_loader_thread, kGuestLoaderWaitMs, loader_exit);
            CloseHandle(h_loader_thread);
            if (loader_wait != RemoteWaitStatus::completed) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): LoadLibraryW wait failed (status={}, exit={:#x})",
                    slot, static_cast<unsigned>(loader_wait), loader_exit);
                abort_spawn();
                return;
            }
            VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);

            // Locate remote ReSkate.dll base
            std::uintptr_t remote_dll_base = 0;
            std::vector<HMODULE> modules(512);
            DWORD needed = 0;
            for (int attempt = 0; attempt < 8 && !remote_dll_base; ++attempt) {
                if (EnumProcessModulesEx(pi.hProcess, modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed, LIST_MODULES_DEFAULT)) {
                    modules.resize(needed / sizeof(HMODULE));
                    std::vector<wchar_t> mod_name(32768);
                    for (auto mod : modules) {
                        const auto mod_len = GetModuleFileNameExW(pi.hProcess, mod, mod_name.data(), static_cast<DWORD>(mod_name.size()));
                        if (mod_len > 0 && mod_len < mod_name.size()) {
                            if (_wcsicmp(mod_name.data(), dll_path_str.c_str()) == 0) {
                                remote_dll_base = reinterpret_cast<std::uintptr_t>(mod);
                                break;
                            }
                        }
                    }
                }
                if (!remote_dll_base) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }

            if (!remote_dll_base) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): Failed to locate remote ReSkate.dll module", slot);
                abort_spawn();
                return;
            }

            const auto local_init_proc = reinterpret_cast<std::uintptr_t>(GetProcAddress(h_self, "DingoSDKDebugInitialize"));
            if (!local_init_proc) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): Failed to resolve DingoSDKDebugInitialize", slot);
                abort_spawn();
                return;
            }

            const auto init_rva = local_init_proc - reinterpret_cast<std::uintptr_t>(h_self);
            const auto remote_init_addr = remote_dll_base + init_rva;
            HANDLE h_init_thread = CreateRemoteThread(pi.hProcess, nullptr, 0,
                reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_init_addr), nullptr, 0, nullptr);
            if (!h_init_thread) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): CreateRemoteThread(DingoSDKDebugInitialize) failed (error {:#x})",
                    slot, GetLastError());
                abort_spawn();
                return;
            }

            DWORD init_exit = 0;
            const auto init_wait = wait_for_remote_thread(pi.hProcess, h_init_thread, kGuestInitWaitMs, init_exit);
            CloseHandle(h_init_thread);
            const auto init_eval = evaluate_remote_init_result(init_wait, init_exit);
            if (!init_eval.ok) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): {} (exit={:#x})",
                    slot, init_eval.failure_reason, init_exit);
                abort_spawn();
                return;
            }
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] spawn_guest (slot {}): Successfully initialized ReSkate.dll in secondary instance", slot);

            try {
                loader_gate.resume();
            } catch (const std::exception& e) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): loader_gate.resume failed: {}", slot, e.what());
                abort_spawn();
                return;
            }

            {
                auto& ctx_ref = ctx();
                std::lock_guard ctx_lock(ctx_ref.mutex);
                ctx_ref.guests[g_idx].process = pi.hProcess;
                ctx_ref.guests[g_idx].thread = pi.hThread;
                ctx_ref.guests[g_idx].pid = pi.dwProcessId;
                handed_off = true;
                sync_legacy_child_fields(ctx_ref);
                sync_atomics(ctx_ref);
                update_audio_routing(ctx_ref, true);
            }

            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] spawn_guest (slot {}): Secondary instance running (PID {}). Waiting for window...", slot, pi.dwProcessId);

            HWND child_wnd = nullptr;
            for (int i = 0; i < 300 && !child_wnd; ++i) {
                DWORD exit_code = 0;
                if (GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code != STILL_ACTIVE) {
                    logging::log(logging::Level::error, logging::Channel::runtime,
                        "[Splitscreen] spawn_guest (slot {}): Secondary instance terminated prematurely with code {:#x} after {} ms",
                        slot, exit_code, (i + 1) * 100);
                    break;
                }
                if (verbose && (i % 20 == 0)) {
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] [Verbose] spawn_guest (slot {}): Polling for window (attempt {}/300, PID {} still running)...",
                        slot, i + 1, pi.dwProcessId);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                child_wnd = find_child_process_window(pi.dwProcessId);
            }

            {
                auto& ctx_ref = ctx();
                std::lock_guard ctx_lock(ctx_ref.mutex);
                ctx_ref.guests[g_idx].is_spawning.store(false);
                if (child_wnd) {
                    ctx_ref.guests[g_idx].window = child_wnd;
                    ctx_ref.pending_tile_windows.store(true);
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] spawn_guest (slot {}): Secondary instance window tiled successfully", slot);
                } else {
                    logging::log(logging::Level::warning, logging::Channel::runtime,
                        "[Splitscreen] spawn_guest (slot {}): Failed to acquire secondary window or child exited", slot);
                    if (pi.hProcess) CloseHandle(pi.hProcess);
                    if (pi.hThread) CloseHandle(pi.hThread);
                    ctx_ref.guests[g_idx].process = nullptr;
                    ctx_ref.guests[g_idx].thread = nullptr;
                    ctx_ref.guests[g_idx].pid = 0;
                    ctx_ref.guests[g_idx].window = nullptr;
                    if (active_guest_count(ctx_ref) == 0) {
                        ctx_ref.pending_restore_host.store(true);
                    } else {
                        ctx_ref.pending_tile_windows.store(true);
                    }
                }
                sync_legacy_child_fields(ctx_ref);
                sync_atomics(ctx_ref);
            }
        } catch (const std::exception& e) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_guest (slot {}): Unhandled exception: {}", slot, e.what());
            abort_spawn();
        } catch (...) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_guest (slot {}): Unknown unhandled exception", slot);
            abort_spawn();
        }
    }).detach();
}

void spawn_p2() noexcept {
    auto& c = ctx();
    spawn_guest(1, c.p2_pad);
}

void despawn_guest(std::uint32_t slot) noexcept {
    if (slot < 1 || slot > 3) return;
    const std::size_t g_idx = slot - 1;
    auto& c = ctx();
    HANDLE proc_to_close = nullptr;
    HANDLE thread_to_close = nullptr;
    DWORD pid_to_close = 0;
    bool teardown_loopback = false;
    bool all_guests_gone = false;
    bool same_tick_thread = false;
    {
        std::lock_guard lock(c.mutex);
        const bool was_slot_active =
            c.guests[g_idx].process != nullptr || c.guests[g_idx].is_spawning.load(std::memory_order_relaxed);
        if (!was_slot_active) return;

        const auto prev_guests = static_cast<std::uint32_t>(active_guest_count(c));
        const bool was_loopback = c.loopback_host_active || ((c.ipc_state != nullptr) && c.ipc_state->host_session_active);
        c.guests[g_idx].is_spawning.store(false);
        c.join_prompt.reset();
        if (c.guests[g_idx].process) {
            proc_to_close = c.guests[g_idx].process;
            thread_to_close = c.guests[g_idx].thread;
            pid_to_close = c.guests[g_idx].pid;
            c.guests[g_idx].process = nullptr;
            c.guests[g_idx].thread = nullptr;
            c.guests[g_idx].pid = 0;
            c.guests[g_idx].window = nullptr;
            c.guests[g_idx].connected_to_session = false;
            c.guests[g_idx].initial_teleported = false;
        }
        destroy_loading_banner_for_slot(c, slot);
        sync_legacy_child_fields(c);
        sync_atomics(c);

        const auto remaining_guests = static_cast<std::uint32_t>(active_guest_count(c));
        const bool any_spawning = is_any_guest_spawning(c);
        all_guests_gone = (remaining_guests == 0 && !any_spawning);
        same_tick_thread = (c.tick_thread_id != 0 && GetCurrentThreadId() == c.tick_thread_id);
        teardown_loopback = should_teardown_loopback_session_on_dropout(
            prev_guests, remaining_guests, any_spawning, was_loopback, c.is_guest);

        if (all_guests_gone) {
            c.loopback_host_active = false;
        }
        if (c.ipc_state) {
            c.ipc_state->player_count = static_cast<std::uint32_t>(total_active_players(c));
            const auto mask = active_players_mask(c);
            for (std::size_t s = 0; s < 4; ++s) {
                c.ipc_state->active_slots[s] = mask[s];
                if (!mask[s]) {
                    c.ipc_state->peer_present_fps_x100[s] = 0;
                    c.ipc_state->peer_work_ms_x100[s] = 0;
                    c.ipc_state->peer_in_world[s] = 0;
                    c.ipc_state->peer_heartbeat_ms[s] = 0;
                    c.ipc_state->peer_dropout_requested[s] = 0;
                }
            }
            if (all_guests_gone) {
                c.ipc_state->host_session_active = false;
                c.ipc_state->host_steam_id = 0;
                c.ipc_state->host_secret = 0;
            }
            ++c.ipc_state->sequence;
        }
    }

    if (proc_to_close) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] despawn_guest: Terminating guest slot {} (PID {})", slot, pid_to_close);

        const HWND guest_hwnd = find_child_process_window(pid_to_close);
        if (guest_hwnd) {
            PostMessageW(guest_hwnd, WM_CLOSE, 0, 0);
        }

        // Wait for graceful WM_CLOSE exit off the main/plugin thread so the
        // 1000 ms Luau plugin watchdog is not tripped when despawning guests.
        try {
            std::thread([proc_to_close, thread_to_close]() {
                if (WaitForSingleObject(proc_to_close, 2000) != WAIT_OBJECT_0) {
                    TerminateProcess(proc_to_close, 0);
                }
                CloseHandle(proc_to_close);
                if (thread_to_close) CloseHandle(thread_to_close);
            }).detach();
        } catch (...) {
            TerminateProcess(proc_to_close, 0);
            CloseHandle(proc_to_close);
            if (thread_to_close) CloseHandle(thread_to_close);
        }
    }

    if (all_guests_gone) {
        if (teardown_loopback) {
            const auto mp = multiplayer::model();
            if (mp.active && mp.hosting && !mp.public_host && mp.public_lobby == 0) {
                logging::write(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] Last guest despawned; tearing down local loopback session (127.0.0.1:25200)");
                if (same_tick_thread) {
                    (void)multiplayer::command("stop");
                } else {
                    (void)multiplayer::queue_command("stop", "", "");
                }
            } else {
                clear_host_session();
            }
        }
        // Keep splitscreen.T redirection active until do_restore_host runs restore_graphics_overrides(c)
        // on the game tick, so Frostbite cannot flush splitscreen settings into skate.™ in the interim.
        c.pending_restore_host.store(true, std::memory_order_relaxed);
        destroy_loading_banner(c);
        restore_host_window(c);
        restore_cpu();
        reset_audio_routing();
        perf_emit_summary("session_stop", false);
    } else {
        update_audio_routing(c, true);
        c.pending_tile_windows.store(true, std::memory_order_relaxed);
    }
}

void despawn_p2() noexcept {
    despawn_guest(1);
}

void despawn_all_guests() noexcept {
    for (std::uint32_t s = 1; s <= 3; ++s) {
        despawn_guest(s);
    }
}

void dropout() noexcept {
    bool guest_mode = false;
    std::uint32_t slot_val = 1u;
    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        guest_mode = c.is_guest;
        slot_val = c.guest_slot;
        if (guest_mode && c.ipc_state && slot_val >= 1u && slot_val <= 3u) {
            c.ipc_state->peer_dropout_requested[slot_val] = 1u;
            c.ipc_state->peer_in_world[slot_val] = 0u;
            c.ipc_state->peer_present_fps_x100[slot_val] = 0u;
            c.ipc_state->peer_work_ms_x100[slot_val] = 0u;
            c.ipc_state->peer_heartbeat_ms[slot_val] = 0u;
            ++c.ipc_state->sequence;
        }
    }
    if (guest_mode) {
        if (HWND wnd = find_current_process_window(); wnd && IsWindow(wnd)) {
            ShowWindow(wnd, SW_HIDE);
        }
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Guest slot {} requested dropout. Exiting instance.", slot_val);
        perf_emit_summary("guest_dropout", true);
        ExitProcess(0);
    } else {
        despawn_all_guests();
    }
}

namespace detail {

bool try_teleport_guest_to_p1(std::uint32_t slot) noexcept {
    auto& c = ctx();
    if (c.is_guest) {
        // Guest instance: teleport local skater to Host
        const auto model = multiplayer::model();
        if (model.active) {
            logging::write(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] Guest: Teleporting local skater to Host");
            multiplayer::command("tp", std::to_string(model.host_id));
            return true;
        }
        return false;
    }

    // Host instance: calculate safe placement beside/behind Host
    const auto telem = trainer::telemetry();
    const auto phys_watch = watched_physics_state();

    std::array<float, 3> target_pos = telem.position;
    bool placed_at_marker = false;

    // If P1 is moving at high speed (>15 km/h, i.e. >4.1667 m/s), airborne, or ragdoll bailing,
    // fallback to Player 1's Session Marker
    const bool p1_unstable = !telem.skater || telem.airborne || (telem.speed > 4.1667f) || (phys_watch.valid && phys_watch.ragdoll);
    if (p1_unstable) {
        const auto v = trainer::view();
        if (v && v->slot >= 0 && v->slot < static_cast<int>(v->markers.size()) && v->markers[static_cast<std::size_t>(v->slot)].set) {
            target_pos = v->markers[static_cast<std::size_t>(v->slot)].position;
            placed_at_marker = true;
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] Host is moving ({:.1f} km/h), airborne ({}), or bailing ({}). Falling back to session marker at ({:.2f}, {:.2f}, {:.2f})",
                telem.speed * 3.6f, telem.airborne ? "yes" : "no", (phys_watch.valid && phys_watch.ragdoll) ? "yes" : "no",
                target_pos[0], target_pos[1], target_pos[2]);
        }
    }

    if (!placed_at_marker && telem.skater) {
        // P2 (slot 1) -> left, P3 (slot 2) -> right, P4 (slot 3) -> behind P1 (BUG-009)
        const auto offset = compute_slot_spawn_offset(telem.heading, slot, 2.0f);
        const float target_x = telem.position[0] + offset.x;
        const float target_z = telem.position[2] + offset.z;
        float target_y = telem.position[1];

        // Raycast down to query safe collision ground surface height
        if (const auto hit = local_ground_height(target_x, target_z, target_y + 2.0f, target_y - 4.0f)) {
            target_y = *hit + 0.1f;
        }
        target_pos = {target_x, target_y, target_z};
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Computed slot {} placement at ({:.2f}, {:.2f}, {:.2f}) relative to Host (heading={:.1f})",
            slot, target_pos[0], target_pos[1], target_pos[2], telem.heading);
    }

    // Resolve the specific guest's session ID: exact match on guest_steam_id(slot) first,
    // then fall back to the N-th connected non-local peer in the roster.
    const auto model = multiplayer::model();
    const std::uint64_t expected_id = offline_steam::guest_steam_id(slot);
    std::uint64_t guest_id = 0;
    for (const auto& player : model.roster) {
        if (player.id == expected_id && player.connected) {
            guest_id = player.id;
            break;
        }
    }
    if (guest_id == 0) {
        std::size_t guest_count = 0;
        for (const auto& player : model.roster) {
            if (player.id != model.local_id && player.connected) {
                ++guest_count;
                if (guest_count == slot) {
                    guest_id = player.id;
                    break;
                }
            }
        }
    }
    if (guest_id == 0) {
        return false;
    }

    const auto err = multiplayer::host_teleport(guest_id, target_pos);
    if (!err.empty()) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] teleport_guest_to_p1 (slot {}): host_teleport returned '{}'", slot, err);
        return false;
    }
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] teleport_guest_to_p1: Teleported Guest slot {} (ID {:#x}) to ({:.2f}, {:.2f}, {:.2f})",
        slot, guest_id, target_pos[0], target_pos[1], target_pos[2]);
    return true;
}

} // namespace detail

void teleport_guest_to_p1(std::uint32_t slot) noexcept {
    (void)detail::try_teleport_guest_to_p1(slot);
}

void teleport_p2_to_p1() noexcept {
    teleport_guest_to_p1(1);
}

} // namespace dingosdk::splitscreen
