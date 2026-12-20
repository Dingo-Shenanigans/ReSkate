#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Engine/Core/Storage/save_database.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Boot/offline_steam.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Multiplayer/Steam/steam_social.h"
#include "Extension/Profile/database_codec.h"
#include "Extension/Profile/local_profile.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Profile/runtime_internal.h"
#include "Extension/Progression/local_challenge_runtime.h"
#include "Extension/Skater/no_bail.h"
#include "Extension/Trainer/trainer.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Launcher/game_settings.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <Windows.h>
#include <Psapi.h>
#include <winternl.h>

namespace dingosdk::splitscreen {
using namespace detail;

namespace {

constexpr std::uint64_t kFallbackLoopbackHostId = 0x0110000100000001ull;

std::wstring get_module_path(HMODULE module) {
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
    if (!ReadProcessMemory(process, reinterpret_cast<const char*>(info.PebBaseAddress) + 0x10,
            &base, sizeof(base), &bytes_read) || bytes_read != sizeof(base)) {
        return 0;
    }
    return base;
}

void copy_dir_recursive(const std::filesystem::path& src, const std::filesystem::path& dst) {
    std::error_code ec;
    if (!std::filesystem::exists(src, ec)) return;
    std::filesystem::create_directories(dst, ec);
    std::filesystem::copy(src, dst,
        std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
}

// Seeds a guest's isolated Game/Skate/data and offline profile DB (never touches plugin_approvals.json).
void prepare_guest_data_container(std::uint32_t slot) noexcept {
    try {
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

        std::filesystem::path host_container;
        for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
            const auto path = host_data / L"2" / candidate;
            if (std::filesystem::exists(path, ec)) {
                host_container = path;
                break;
            }
        }
        if (!host_container.empty()) {
            for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                const auto guest_account_dir = guest_data / L"2" / candidate;
                if (!std::filesystem::exists(guest_account_dir, ec)) {
                    copy_dir_recursive(host_container, guest_account_dir);
                }
            }
            auto saved = launcher_game_settings::load(guest_data);
            if (!saved.folders.empty()) {
                launcher_game_settings::Values changes;
                if (const auto it_wm = saved.values.find("WindowedMode");
                    it_wm != saved.values.end() && std::holds_alternative<std::int32_t>(it_wm->second)) {
                    changes["WindowedMode"] = std::int32_t{0};
                }
                if (saved.values.contains("Accessibility_Party_Menu_Narration")) {
                    changes["Accessibility_Party_Menu_Narration"] = false;
                }
                const auto host_saved = launcher_game_settings::load(host_data);
                for (const auto& audio_key : {
                    "AudioMainVolume_V2",
                    "StoredGlobalAudioMusic_V2",
                    "StoredGlobalAudioSFX_V2",
                    "VoiceChatVolumeSetting"
                }) {
                    if (const auto it = host_saved.values.find(audio_key); it != host_saved.values.end()) {
                        changes[audio_key] = it->second;
                    }
                }
                if (saved.values.contains("StoredGlobalAudioVO_V2") || host_saved.values.contains("StoredGlobalAudioVO_V2")) {
                    changes["StoredGlobalAudioVO_V2"] = std::int32_t{0};
                }
                launcher_game_settings::save(saved, changes, "");
            }
        }

        // Mirror only Player 1's legitimately owned cosmetics into GuestProfile_<slot>.
        const auto guest_db_path = root.parent_path() / L"reskate.sqlite3";
        if (!std::filesystem::exists(guest_db_path, ec)) {
            try { profile::Store guest_init(guest_db_path); } catch (...) {}
        }
        if (std::filesystem::exists(guest_db_path, ec)) {
            try {
                std::optional<profile::Snapshot> host_snap;
                if (profile_runtime::local_runtime().store) {
                    host_snap = profile_runtime::local_runtime().store->snapshot();
                } else {
                    const auto host_db_path = reskate_root / L"profiles" / L"offline" / L"reskate.sqlite3";
                    if (std::filesystem::exists(host_db_path, ec)) {
                        profile::Store host_store(host_db_path);
                        host_snap = host_store.snapshot();
                    }
                }
                if (host_snap.has_value()) {
                    dingosdk::Json patch_doc = dingosdk::Json::object();
                    for (const auto& [id, owned] : host_snap->entitlements) {
                        if (owned) {
                            patch_doc["entitlements"][storage::row_key(dingosdk::Json::array({id}), 1)] =
                                dingosdk::Json::array({id, 1});
                        }
                    }
                    if (host_snap->customization.contains("inventory") && host_snap->customization["inventory"].is_object()) {
                        for (const auto& [id, val] : host_snap->customization["inventory"].items()) {
                            if (val.is_boolean() && val.get<bool>()) {
                                patch_doc["inventory"][storage::row_key(dingosdk::Json::array({"cosmetic", id}), 2)] =
                                    dingosdk::Json::array({"cosmetic", id, 1});
                            }
                        }
                    }
                    if (host_snap->customization.contains("catalog") && host_snap->customization["catalog"].is_object()) {
                        for (const auto& [id, def] : host_snap->customization["catalog"].items()) {
                            patch_doc["catalog_entries"][storage::row_key(dingosdk::Json::array({"cosmetic", id}), 2)] =
                                dingosdk::Json::array({"cosmetic", id, def.dump()});
                        }
                    }
                    const auto opt_it = host_snap->bool_options.find(std::string(profile::unlock_cosmetics_option));
                    if (opt_it != host_snap->bool_options.end()) {
                        patch_doc["player_settings"][storage::row_key(
                            dingosdk::Json::array({"options", std::string(profile::unlock_cosmetics_option)}), 2)] =
                            dingosdk::Json::array({"options", std::string(profile::unlock_cosmetics_option), opt_it->second ? "true" : "false"});
                    }
                    if (!patch_doc.empty()) {
                        storage::SaveDatabase guest_db(guest_db_path, profile::database::profile_schema());
                        if (guest_db.exists()) guest_db.patch(std::move(patch_doc));
                    }
                }
            } catch (const std::exception& db_ex) {
                logging::log(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] Failed to mirror cosmetics to GuestProfile_{}: {}", slot, db_ex.what());
            } catch (...) {}
        }
    } catch (const std::exception& e) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] Error preparing guest data container: {}", e.what());
    } catch (...) {}
}

std::vector<wchar_t> create_guest_environment_block(
    std::uint32_t slot,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t pad_slot,
    const std::wstring& wide_layout,
    bool verbose,
    const std::wstring& wide_audio,
    bool mute_guest,
    bool audio_inverted)
{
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
    if (mute_guest) env_map[L"RESKATE_MUTE"] = L"1";
    if (launcher::offline_mode()) {
        env_map[L"RESKATE_OFFLINE"] = L"1";
        env_map[L"RESKATE_OFFLINE_STEAM_ID"] = std::to_wstring(offline_steam::guest_steam_id(slot));
    } else {
        env_map.erase(L"RESKATE_OFFLINE");
    }
    env_map[L"RESKATE_FORCE_WINDOWED"] = L"1";
    env_map[L"RESKATE_WINDOW_WIDTH"] = std::to_wstring(width);
    env_map[L"RESKATE_WINDOW_HEIGHT"] = std::to_wstring(height);
    env_map[L"RESKATE_SPLITSCREEN_VERBOSE"] = verbose ? L"1" : L"0";

    std::vector<wchar_t> buffer;
    for (const auto& [k, v] : env_map) {
        const std::wstring line = k + L"=" + v;
        buffer.insert(buffer.end(), line.begin(), line.end());
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');
    return buffer;
}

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
            if (!GetExitCodeThread(thread, &out_exit_code)) out_exit_code = 0;
            return RemoteWaitStatus::completed;
        }
        if (wait_res != WAIT_TIMEOUT) return RemoteWaitStatus::wait_failed;
        DWORD proc_exit = 0;
        if (GetExitCodeProcess(process, &proc_exit) && proc_exit != STILL_ACTIVE) {
            return RemoteWaitStatus::process_exited;
        }
        if (GetTickCount64() - start_ms >= timeout_ms) return RemoteWaitStatus::timed_out;
    }
}

std::wstring narrow_ascii_to_wide(std::string_view sv) {
    std::wstring out;
    out.reserve(sv.size());
    for (char ch : sv) out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
    return out;
}

std::string wide_to_narrow_ascii(const wchar_t* buf) {
    std::string out;
    for (const wchar_t* p = buf; p && *p; ++p) out.push_back(static_cast<char>(*p & 0x7f));
    return out;
}

} // namespace

namespace detail {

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

bool is_singleplayer_freeskate() noexcept {
    if (is_online_session_blocking_splitscreen()) return false;
    return profile_runtime::challenge_runtime().selected.empty();
}

void parse_command_line(ServiceContext& c) noexcept {
    const wchar_t* cmd = GetCommandLineW();
    if (splitscreen_paths::is_guest_process()) {
        c.is_guest = true;
        c.enabled = true;
    }

    wchar_t env_verb[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_VERBOSE", env_verb, 8) > 0) {
        c.verbose_logging = splitscreen_paths::parse_guest_env_flag(env_verb);
    }
    if (cmd && wcsstr(cmd, L"-splitscreen-verbose") != nullptr) {
        c.verbose_logging = true;
    }

    if (const auto slot = splitscreen_paths::current_guest_slot()) {
        c.guest_slot = static_cast<std::uint32_t>(*slot);
    }

    wchar_t env_pad[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_PAD", env_pad, 16) > 0) {
        c.guest_pad_slot = static_cast<std::uint32_t>(_wtoi(env_pad));
    }
    if (const wchar_t* pad_arg = cmd ? wcsstr(cmd, L"-pad-slot ") : nullptr) {
        c.guest_pad_slot = static_cast<std::uint32_t>(_wtoi(pad_arg + 10));
    }

    if (c.is_guest) {
        if (c.guest_slot < 1 || c.guest_slot > 3) c.guest_slot = 1;
        if (c.guest_pad_slot > 3) c.guest_pad_slot = c.guest_slot;
    }

    if (const wchar_t* layout_arg = cmd ? wcsstr(cmd, L"-layout ") : nullptr) {
        wchar_t buf[32]{};
        int i = 0;
        for (const wchar_t* p = layout_arg + 8; *p && *p != L' ' && i < 31; ++p) buf[i++] = *p;
        c.layout = parse_layout(wide_to_narrow_ascii(buf));
    }

    wchar_t env_audio[32]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO", env_audio, 32) > 0) {
        c.audio_mode = parse_audio_mode(wide_to_narrow_ascii(env_audio));
    }
    if (const wchar_t* audio_arg = cmd ? wcsstr(cmd, L"-audio-mode ") : nullptr) {
        wchar_t buf[32]{};
        int i = 0;
        for (const wchar_t* p = audio_arg + 12; *p && *p != L' ' && i < 31; ++p) buf[i++] = *p;
        c.audio_mode = parse_audio_mode(wide_to_narrow_ascii(buf));
    }

    wchar_t env_invert[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO_INVERTED", env_invert, 8) > 0) {
        c.audio_inverted = (env_invert[0] == L'1');
    }
    if (const wchar_t* invert_arg = cmd ? wcsstr(cmd, L"-audio-inverted ") : nullptr) {
        c.audio_inverted = (invert_arg[16] == L'1');
    }
}

void start_local_loopback_host_on_client_thread() noexcept {
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        if (c.is_guest || (c.loopback_host_active && multiplayer::is_local_loopback_session())) return;
    }

    std::uint64_t host_id = 0;
    if (launcher::offline_mode()) {
        host_id = offline_steam::steam_id();
    } else if (const auto social = multiplayer::steam_social_snapshot(); social && social->local.id != 0) {
        host_id = social->local.id;
    }
    if (host_id == 0 || (host_id >= 0x0110000100000002ull && host_id <= 0x0110000100000004ull)) {
        host_id = kFallbackLoopbackHostId;
    }

    std::string status;
    // Ephemeral port (0) on 127.0.0.1 with 128-bit BCryptGenRandom token transmitted only via IPC.
    const auto info = multiplayer::host_local_loopback(host_id, 0, 4, status);
    if (!info) {
        logging::log(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] Failed to start local loopback host: {}", status);
        return;
    }

    std::lock_guard lock(c.mutex);
    ensure_host_resources_locked(c);
    c.loopback_host_active = true;
    if (c.ipc_state) {
        c.ipc_state->host_steam_id = info->host_id;
        c.ipc_state->host_secret = info->secret;
        c.ipc_state->host_loopback_port = info->port;
        std::memcpy(c.ipc_state->host_loopback_token, info->token.data(), 16);
        c.ipc_state->host_session_active = true;
        ++c.ipc_state->sequence;
    }
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Started authenticated local loopback host on 127.0.0.1:{}", info->port);
}

void begin_guest_dropout_exit(unsigned next_state) noexcept {
    static std::atomic<bool> s_guest_exiting{false};
    if (s_guest_exiting.exchange(true)) return;
    std::uint32_t slot_val = 1u;
    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        if (!c.is_guest) return;
        slot_val = c.guest_slot;
        if (c.ipc_state && slot_val >= 1u && slot_val <= 3u) {
            c.ipc_state->peer_dropout_requested[slot_val] = 1u;
            c.ipc_state->peer_in_world[slot_val] = 0u;
            ++c.ipc_state->sequence;
        }
    }
    if (HWND wnd = find_current_process_window(); wnd && IsWindow(wnd)) {
        ShowWindow(wnd, SW_HIDE);
    }
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Guest slot {} entered native exit state {}; exiting cleanly.", slot_val, next_state);
    try {
        std::thread([]() noexcept {
            Sleep(500);
            ExitProcess(0);
        }).detach();
    } catch (...) {
        ExitProcess(0);
    }
}

bool try_teleport_guest_to_p1(std::uint32_t slot) noexcept {
    auto& c = ctx();
    if (c.is_guest) {
        const auto model = multiplayer::model();
        if (model.active) {
            multiplayer::command("tp", std::to_string(model.host_id));
            return true;
        }
        return false;
    }

    const auto telem = trainer::telemetry();
    const auto phys_watch = watched_physics_state();
    std::array<float, 3> target_pos = telem.position;
    bool placed_at_marker = false;
    const bool p1_unstable = !telem.skater || telem.airborne || (telem.speed > 4.1667f) ||
                             (phys_watch.valid && phys_watch.ragdoll);
    if (p1_unstable) {
        const auto v = trainer::view();
        if (v && v->slot >= 0 && v->slot < static_cast<int>(v->markers.size()) &&
            v->markers[static_cast<std::size_t>(v->slot)].set) {
            target_pos = v->markers[static_cast<std::size_t>(v->slot)].position;
            placed_at_marker = true;
        }
    }
    if (!placed_at_marker && telem.skater) {
        const auto offset = compute_slot_spawn_offset(telem.heading, slot, 2.0f);
        const float target_x = telem.position[0] + offset.x;
        const float target_z = telem.position[2] + offset.z;
        float target_y = telem.position[1];
        if (const auto hit = local_ground_height(target_x, target_z, target_y + 2.0f, target_y - 4.0f)) {
            target_y = *hit + 0.1f;
        }
        target_pos = {target_x, target_y, target_z};
    }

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
    if (guest_id == 0) return false;

    const auto err = multiplayer::host_teleport(guest_id, target_pos);
    if (!err.empty()) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] teleport_guest_to_p1 (slot {}): {}", slot, err);
        return false;
    }
    return true;
}

} // namespace detail

bool is_online_session_blocking_splitscreen() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    const auto mp = multiplayer::model();
    const bool mp_active = mp.active || multiplayer_session_active();
    const bool loopback_host = c.loopback_host_active ||
                               (c.ipc_state && c.ipc_state->host_session_active);
    return is_online_multiplayer_blocking_splitscreen(
        mp_active, mp.lobby_joining, loopback_host,
        static_cast<std::uint32_t>(active_guest_count(c)), c.is_guest);
}

void spawn_guest(std::uint32_t slot, std::uint32_t pad_slot) noexcept {
    if (slot < 1 || slot > 3) return;
    const std::size_t g_idx = slot - 1;
    auto& c = ctx();
    std::wstring exe_path_str;
    std::wstring wide_layout;
    std::wstring wide_audio;
    bool mute_guest = false;
    bool audio_inverted = false;
    bool verbose = false;
    bool start_loopback_now = false;
    bool need_loopback = false;
    HANDLE job = nullptr;
    std::uint32_t guest_w = 960;
    std::uint32_t guest_h = 1080;
    std::uint64_t spawn_gen = 0;
    {
        std::lock_guard lock(c.mutex);
        if (c.is_guest || c.guests[g_idx].process || c.guests[g_idx].is_spawning.load(std::memory_order_relaxed)) {
            return;
        }
        if (is_online_session_blocking_splitscreen()) {
            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                std::string(kOnlineBlocksSplitscreenToast));
            return;
        }
        if (!is_singleplayer_freeskate()) {
            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                "Splitscreen can only be initiated in singleplayer freeskate.");
            return;
        }

        ensure_host_resources_locked(c);
        c.enabled = true;

        std::array<bool, 4> phys_conn{false, false, false, false};
        for (std::size_t s = 0; s < 4; ++s) {
            phys_conn[s] = is_pad_connected(static_cast<std::uint32_t>(s));
        }
        c.controller_mgr.on_guest_spawned(slot, pad_slot, active_players_mask(c), phys_conn);
        pad_slot = c.controller_mgr.get_player_pad(slot);
        c.guests[g_idx].pad_slot = pad_slot;
        c.guests[g_idx].is_spawning.store(true, std::memory_order_relaxed);
        c.guests[g_idx].initial_teleported = false;
        spawn_gen = ++c.guests[g_idx].spawn_generation;
        sync_atomics(c);

        exe_path_str = get_module_path(nullptr);
        if (exe_path_str.empty() || !is_expected_game_executable(exe_path_str)) {
            c.guests[g_idx].is_spawning.store(false, std::memory_order_relaxed);
            if (active_guest_count(c) == 0) c.pending_restore_host.store(true, std::memory_order_relaxed);
            sync_atomics(c);
            return;
        }

        wide_layout = narrow_ascii_to_wide(canonical_layout(c.layout));
        wide_audio = narrow_ascii_to_wide(canonical_audio_mode(c.audio_mode));
        mute_guest = (c.audio_mode == AudioMode::mute_guest);
        audio_inverted = c.audio_inverted;
        verbose = c.verbose_logging;
        job = c.job_object;

        const auto monitors = enumerate_monitors();
        bool act_slots[4]{true, false, false, false};
        for (std::size_t i = 0; i < 3; ++i) {
            act_slots[i + 1] = (c.guests[i].pid != 0 || c.guests[i].is_spawning.load(std::memory_order_relaxed));
        }
        act_slots[slot] = true;
        const auto assigned_vps = compute_assigned_viewports_win32(
            monitors, act_slots, c.player_monitors.data(), c.layout, c.monitor_layouts.data());
        if (const auto* vp = find_viewport_for_slot(assigned_vps, slot)) {
            guest_w = vp->local_rect.width;
            guest_h = vp->local_rect.height;
        } else if (!monitors.empty()) {
            const std::size_t mon_idx = (c.player_monitors[slot] < monitors.size()) ? c.player_monitors[slot] : 0;
            guest_w = static_cast<std::uint32_t>(monitors[mon_idx].right - monitors[mon_idx].left) / 2;
            guest_h = static_cast<std::uint32_t>(monitors[mon_idx].bottom - monitors[mon_idx].top);
        }

        if (c.ipc_state) {
            c.ipc_state->player_count = static_cast<std::uint32_t>(total_active_players(c));
            c.ipc_state->active_slots[0] = true;
            for (std::size_t i = 0; i < 3; ++i) {
                c.ipc_state->active_slots[i + 1] = act_slots[i + 1];
            }
            c.ipc_state->peer_in_world[slot] = 0;
            c.ipc_state->peer_dropout_requested[slot] = 0;
            c.ipc_state->layout = c.layout;
            c.ipc_state->audio_mode = c.audio_mode;
            c.ipc_state->audio_inverted = c.audio_inverted;
            c.ipc_state->verbose_logging = c.verbose_logging;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) c.ipc_state->monitor_layouts[m] = c.monitor_layouts[m];
            for (std::size_t i = 0; i < 4; ++i) c.ipc_state->player_monitors[i] = c.player_monitors[i];
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            ++c.ipc_state->sequence;
        }

        need_loopback = !multiplayer_session_active() || !c.loopback_host_active;
        start_loopback_now = need_loopback && (c.tick_thread_id != 0 && GetCurrentThreadId() == c.tick_thread_id);
        if (need_loopback && !start_loopback_now) {
            c.pending_start_loopback.store(true, std::memory_order_release);
        }
    }

    update_audio_routing(c, true);
    partition_cpu(false);
    c.pending_tile_windows.store(true, std::memory_order_relaxed);
    if (start_loopback_now) {
        start_local_loopback_host_on_client_thread();
    }

    std::thread([slot, g_idx, spawn_gen, exe_path_str, wide_layout, wide_audio, audio_inverted, mute_guest, pad_slot, guest_w, guest_h, job, verbose]() {
        std::shared_ptr<void> proc_handle;
        std::shared_ptr<void> thread_handle;
        bool handed_off = false;

        auto abort_spawn = [&]() noexcept {
            if (!handed_off && proc_handle) {
                TerminateProcess(raw_handle(proc_handle), 0);
            }
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            if (ctx_ref.guests[g_idx].spawn_generation != spawn_gen) return;
            ctx_ref.guests[g_idx].is_spawning.store(false, std::memory_order_relaxed);
            ctx_ref.guests[g_idx].process.reset();
            ctx_ref.guests[g_idx].thread.reset();
            ctx_ref.guests[g_idx].pid = 0;
            ctx_ref.guests[g_idx].window = nullptr;
            if (active_guest_count(ctx_ref) == 0) {
                ctx_ref.pending_restore_host.store(true, std::memory_order_relaxed);
            }
            sync_atomics(ctx_ref);
        };

        try {
            // Only numeric values and strict canonical allowlist strings are placed on the CLI.
            std::wstring cmd_args = std::format(
                L"\"{}\" -splitscreen-guest -slot {} -pad-slot {} -layout {} -audio-mode {} -audio-inverted {}"
                L" -Window.Width {} -Window.Height {} -Window.AutoSize 0 -Window.FullscreenAutoSize 0"
                L" -RenderDevice.FullscreenModeEnable 0 -RenderDevice.WindowedBorderless 0",
                exe_path_str, slot, pad_slot, wide_layout, wide_audio, audio_inverted ? 1 : 0, guest_w, guest_h);
            if (mute_guest) cmd_args += L" -Audio.Mute 1 -AudioDevice.AudioVolume 0";
            if (verbose) cmd_args += L" -splitscreen-verbose";

            std::vector<wchar_t> cmd_buffer(cmd_args.begin(), cmd_args.end());
            cmd_buffer.push_back(L'\0');

            auto env_block = create_guest_environment_block(
                slot, guest_w, guest_h, pad_slot, wide_layout, verbose, wide_audio, mute_guest, audio_inverted);
            const auto working_dir = std::filesystem::path(exe_path_str).parent_path().wstring();

            prepare_guest_data_container(slot);

            STARTUPINFOW si{sizeof(STARTUPINFOW)};
            PROCESS_INFORMATION pi{};
            const BOOL created = CreateProcessW(
                exe_path_str.c_str(), cmd_buffer.data(), nullptr, nullptr, FALSE,
                CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                env_block.empty() ? nullptr : env_block.data(),
                working_dir.c_str(), &si, &pi);
            if (!created) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): CreateProcessW failed (error {:#x})", slot, GetLastError());
                abort_spawn();
                return;
            }
            proc_handle = own_handle(pi.hProcess);
            thread_handle = own_handle(pi.hThread);
            const DWORD child_pid = pi.dwProcessId;

            if (job && !AssignProcessToJobObject(job, raw_handle(proc_handle))) {
                logging::log(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): AssignProcessToJobObject failed (error {:#x})", slot, GetLastError());
            }

            const auto image_base = get_remote_image_base(raw_handle(proc_handle));
            if (!image_base) {
                abort_spawn();
                return;
            }

            launcher::LoaderGate loader_gate;
            try {
                loader_gate = launcher::prepare_loader_for_injection(
                    raw_handle(proc_handle), raw_handle(thread_handle), child_pid, image_base);
            } catch (const std::exception& e) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest: prepare_loader_for_injection failed: {}", e.what());
                abort_spawn();
                return;
            }

            HMODULE h_self = nullptr;
            if (!GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&init), &h_self)) {
                abort_spawn();
                return;
            }
            const auto dll_path_str = get_module_path(h_self);
            if (dll_path_str.empty()) {
                abort_spawn();
                return;
            }

            const auto byte_count = (dll_path_str.size() + 1) * sizeof(wchar_t);
            void* remote_path = VirtualAllocEx(raw_handle(proc_handle), nullptr, byte_count,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!remote_path || !WriteProcessMemory(raw_handle(proc_handle), remote_path,
                    dll_path_str.c_str(), byte_count, nullptr)) {
                if (remote_path) VirtualFreeEx(raw_handle(proc_handle), remote_path, 0, MEM_RELEASE);
                abort_spawn();
                return;
            }

            std::string hook_note;
            std::uintptr_t loader = 0;
            try {
                loader = launcher::validated_remote_load_library(raw_handle(proc_handle), &hook_note);
            } catch (const std::exception& e) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): validated_remote_load_library failed: {}", slot, e.what());
                VirtualFreeEx(raw_handle(proc_handle), remote_path, 0, MEM_RELEASE);
                abort_spawn();
                return;
            }
            if (!hook_note.empty()) {
                logging::log(logging::Level::warning, logging::Channel::runtime, "[Splitscreen] {}", hook_note);
            }

            HANDLE h_loader_thread = CreateRemoteThread(raw_handle(proc_handle), nullptr, 0,
                reinterpret_cast<LPTHREAD_START_ROUTINE>(loader), remote_path, 0, nullptr);
            if (!h_loader_thread) {
                VirtualFreeEx(raw_handle(proc_handle), remote_path, 0, MEM_RELEASE);
                abort_spawn();
                return;
            }
            DWORD loader_exit = 0;
            const auto loader_wait = wait_for_remote_thread(raw_handle(proc_handle), h_loader_thread, kGuestLoaderWaitMs, loader_exit);
            CloseHandle(h_loader_thread);
            VirtualFreeEx(raw_handle(proc_handle), remote_path, 0, MEM_RELEASE);
            if (loader_wait != RemoteWaitStatus::completed) {
                abort_spawn();
                return;
            }

            std::uintptr_t remote_dll_base = 0;
            std::vector<HMODULE> modules(512);
            DWORD needed = 0;
            for (int attempt = 0; attempt < 8 && !remote_dll_base; ++attempt) {
                if (EnumProcessModulesEx(raw_handle(proc_handle), modules.data(),
                        static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed, LIST_MODULES_DEFAULT)) {
                    modules.resize(needed / sizeof(HMODULE));
                    std::vector<wchar_t> mod_name(32768);
                    for (auto mod : modules) {
                        const auto mod_len = GetModuleFileNameExW(raw_handle(proc_handle), mod,
                            mod_name.data(), static_cast<DWORD>(mod_name.size()));
                        if (mod_len > 0 && mod_len < mod_name.size() &&
                            _wcsicmp(mod_name.data(), dll_path_str.c_str()) == 0) {
                            remote_dll_base = reinterpret_cast<std::uintptr_t>(mod);
                            break;
                        }
                    }
                }
                if (!remote_dll_base) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!remote_dll_base) {
                abort_spawn();
                return;
            }

            const auto local_init_proc = reinterpret_cast<std::uintptr_t>(GetProcAddress(h_self, "DingoSDKDebugInitialize"));
            if (!local_init_proc) {
                abort_spawn();
                return;
            }
            const auto remote_init_addr = remote_dll_base + (local_init_proc - reinterpret_cast<std::uintptr_t>(h_self));
            HANDLE h_init_thread = CreateRemoteThread(raw_handle(proc_handle), nullptr, 0,
                reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_init_addr), nullptr, 0, nullptr);
            if (!h_init_thread) {
                abort_spawn();
                return;
            }
            DWORD init_exit = 0;
            const auto init_wait = wait_for_remote_thread(raw_handle(proc_handle), h_init_thread, kGuestInitWaitMs, init_exit);
            CloseHandle(h_init_thread);
            const auto init_eval = evaluate_remote_init_result(init_wait, init_exit);
            if (!init_eval.ok) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_guest (slot {}): {} (exit={:#x})", slot, init_eval.failure_reason, init_exit);
                abort_spawn();
                return;
            }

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
                if (ctx_ref.guests[g_idx].spawn_generation != spawn_gen) {
                    TerminateProcess(raw_handle(proc_handle), 0);
                    return;
                }
                ctx_ref.guests[g_idx].process = proc_handle;
                ctx_ref.guests[g_idx].thread = thread_handle;
                ctx_ref.guests[g_idx].pid = child_pid;
                handed_off = true;
                sync_atomics(ctx_ref);
                update_audio_routing(ctx_ref, true);
            }

            HWND child_wnd = nullptr;
            for (int i = 0; i < 300 && !child_wnd; ++i) {
                {
                    auto& ctx_ref = ctx();
                    std::lock_guard ctx_lock(ctx_ref.mutex);
                    if (ctx_ref.guests[g_idx].spawn_generation != spawn_gen) return;
                }
                DWORD exit_code = 0;
                if (GetExitCodeProcess(raw_handle(proc_handle), &exit_code) && exit_code != STILL_ACTIVE) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                child_wnd = find_child_process_window(child_pid);
            }

            {
                auto& ctx_ref = ctx();
                std::lock_guard ctx_lock(ctx_ref.mutex);
                if (ctx_ref.guests[g_idx].spawn_generation != spawn_gen) return;
                ctx_ref.guests[g_idx].is_spawning.store(false, std::memory_order_relaxed);
                if (child_wnd) {
                    ctx_ref.guests[g_idx].window = child_wnd;
                    ctx_ref.pending_tile_windows.store(true, std::memory_order_relaxed);
                } else {
                    ctx_ref.guests[g_idx].process.reset();
                    ctx_ref.guests[g_idx].thread.reset();
                    ctx_ref.guests[g_idx].pid = 0;
                    ctx_ref.guests[g_idx].window = nullptr;
                    if (active_guest_count(ctx_ref) == 0) {
                        ctx_ref.pending_restore_host.store(true, std::memory_order_relaxed);
                    } else {
                        ctx_ref.pending_tile_windows.store(true, std::memory_order_relaxed);
                    }
                }
                sync_atomics(ctx_ref);
            }
        } catch (const std::exception& e) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_guest (slot {}): Unhandled exception: {}", slot, e.what());
            abort_spawn();
        } catch (...) {
            abort_spawn();
        }
    }).detach();
}

void despawn_guest(std::uint32_t slot) noexcept {
    if (slot < 1 || slot > 3) return;
    const std::size_t g_idx = slot - 1;
    auto& c = ctx();
    std::shared_ptr<void> proc_to_close;
    DWORD pid_to_close = 0;
    bool teardown_loopback = false;
    bool all_guests_gone = false;
    bool same_tick_thread = false;
    {
        std::lock_guard lock(c.mutex);
        const bool was_slot_active =
            c.guests[g_idx].process || c.guests[g_idx].is_spawning.load(std::memory_order_relaxed);
        if (!was_slot_active) return;

        const auto prev_guests = static_cast<std::uint32_t>(active_guest_count(c));
        const bool was_loopback = c.loopback_host_active ||
                                  (c.ipc_state && c.ipc_state->host_session_active);
        ++c.guests[g_idx].spawn_generation;
        c.guests[g_idx].is_spawning.store(false, std::memory_order_relaxed);
        c.join_prompt.reset();
        if (c.guests[g_idx].process) {
            proc_to_close = std::move(c.guests[g_idx].process);
            c.guests[g_idx].thread.reset();
            pid_to_close = c.guests[g_idx].pid;
            c.guests[g_idx].pid = 0;
            c.guests[g_idx].window = nullptr;
            c.guests[g_idx].initial_teleported = false;
        }
        destroy_loading_banner_for_slot(c, slot);
        sync_atomics(c);

        const auto remaining_guests = static_cast<std::uint32_t>(active_guest_count(c));
        const bool any_spawning = is_any_guest_spawning(c);
        all_guests_gone = (remaining_guests == 0 && !any_spawning);
        same_tick_thread = (c.tick_thread_id != 0 && GetCurrentThreadId() == c.tick_thread_id);
        teardown_loopback = should_teardown_loopback_session_on_dropout(
            prev_guests, remaining_guests, any_spawning, was_loopback, c.is_guest);

        if (all_guests_gone) c.loopback_host_active = false;
        if (c.ipc_state) {
            c.ipc_state->player_count = static_cast<std::uint32_t>(total_active_players(c));
            const auto mask = active_players_mask(c);
            for (std::size_t s = 0; s < 4; ++s) {
                c.ipc_state->active_slots[s] = mask[s];
                if (!mask[s]) {
                    c.ipc_state->peer_in_world[s] = 0;
                    c.ipc_state->peer_dropout_requested[s] = 0;
                }
            }
            if (all_guests_gone) {
                c.ipc_state->host_session_active = false;
                c.ipc_state->host_steam_id = 0;
                c.ipc_state->host_secret = 0;
                c.ipc_state->host_loopback_port = 0;
                std::memset(c.ipc_state->host_loopback_token, 0, sizeof(c.ipc_state->host_loopback_token));
            }
            ++c.ipc_state->sequence;
        }
    }

    if (proc_to_close) {
        if (const HWND guest_hwnd = find_child_process_window(pid_to_close)) {
            PostMessageW(guest_hwnd, WM_CLOSE, 0, 0);
        }
        try {
            std::thread([proc_to_close]() noexcept {
                if (WaitForSingleObject(raw_handle(proc_to_close), 2000) != WAIT_OBJECT_0) {
                    TerminateProcess(raw_handle(proc_to_close), 0);
                }
            }).detach();
        } catch (...) {
            TerminateProcess(raw_handle(proc_to_close), 0);
        }
    }

    if (all_guests_gone) {
        if (teardown_loopback && multiplayer::is_local_loopback_session()) {
            if (same_tick_thread) (void)multiplayer::command("stop");
            else (void)multiplayer::queue_command("stop", "", "");
        }
        c.pending_restore_host.store(true, std::memory_order_relaxed);
        destroy_loading_banner(c);
        restore_host_window(c);
        restore_cpu();
        reset_audio_routing();
    } else {
        update_audio_routing(c, true);
        c.pending_tile_windows.store(true, std::memory_order_relaxed);
    }
}

void despawn_all_guests() noexcept {
    for (std::uint32_t s = 1; s <= 3; ++s) despawn_guest(s);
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
            ++c.ipc_state->sequence;
        }
    }
    if (guest_mode) {
        if (HWND wnd = find_current_process_window(); wnd && IsWindow(wnd)) ShowWindow(wnd, SW_HIDE);
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Guest slot {} requested dropout. Exiting instance.", slot_val);
        ExitProcess(0);
    } else {
        despawn_all_guests();
    }
}

void teleport_guest_to_p1(std::uint32_t slot) noexcept {
    (void)detail::try_teleport_guest_to_p1(slot);
}

void before_level_transition(std::uintptr_t, unsigned next) noexcept {
    if (should_guest_exit_on_level_transition(is_guest(), next)) {
        begin_guest_dropout_exit(next);
    }
}

void on_window_closing() noexcept {
    if (is_guest()) {
        dropout();
        return;
    }
    auto& c = ctx();
    std::vector<std::shared_ptr<void>> procs;
    {
        std::lock_guard lock(c.mutex);
        for (auto& g : c.guests) {
            ++g.spawn_generation;
            g.is_spawning.store(false, std::memory_order_relaxed);
            if (g.process) {
                procs.push_back(std::move(g.process));
                g.thread.reset();
                g.pid = 0;
                g.window = nullptr;
            }
        }
        sync_atomics(c);
    }
    for (const auto& proc : procs) {
        TerminateProcess(raw_handle(proc), 0);
    }
    stop_protoinput_focus_loop();
}

} // namespace dingosdk::splitscreen
