#include "splitscreen_internal.h"
#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Progression/local_challenge_runtime.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Launcher/game_settings.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Profile/local_profile_runtime.h"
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
    if (multiplayer_session_active()) {
        const auto& c = ctx();
        if (!c.ipc_state || !c.ipc_state->host_session_active) {
            return false;
        }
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

    const wchar_t* slot_arg = wcsstr(cmd, L"-slot ");
    if (slot_arg) {
        c.guest_slot = static_cast<std::uint32_t>(_wtoi(slot_arg + 6));
    }

    const wchar_t* pad_arg = wcsstr(cmd, L"-pad-slot ");
    if (pad_arg) {
        c.guest_pad_slot = static_cast<std::uint32_t>(_wtoi(pad_arg + 10));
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

    wchar_t env_aspect[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_ASPECT", env_aspect, 8) > 0) {
        c.preserve_aspect_ratio = (env_aspect[0] == L'1');
    }
    const wchar_t* aspect_arg = wcsstr(cmd, L"-preserve-aspect ");
    if (aspect_arg) {
        c.preserve_aspect_ratio = (_wtoi(aspect_arg + 17) != 0);
    }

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
static std::vector<wchar_t> create_guest_environment_block(std::uint32_t width, std::uint32_t height, std::uint32_t p2_pad, const std::wstring& wide_layout, bool verbose, bool preserve_aspect, const std::wstring& wide_audio, bool mute_guest, bool audio_inverted, const std::wstring& wide_preset, bool show_fps, bool hdr_enabled) {
    LPWCH env_strings = GetEnvironmentStringsW();
    if (!env_strings) return {};

    auto env_map = parse_environment_block(env_strings);
    FreeEnvironmentStringsW(env_strings);

    env_map[L"RESKATE_SPLITSCREEN_GUEST"] = L"1";
    env_map[L"RESKATE_SPLITSCREEN_SLOT"] = L"1";
    env_map[L"RESKATE_SPLITSCREEN_PAD"] = std::to_wstring(p2_pad);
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
        env_map[L"RESKATE_OFFLINE_STEAM_ID"] = std::to_wstring(launcher::offline_steam_id());
    }
    env_map[L"RESKATE_FORCE_WINDOWED"] = L"1";
    env_map[L"RESKATE_WINDOW_WIDTH"] = std::to_wstring(width);
    env_map[L"RESKATE_WINDOW_HEIGHT"] = std::to_wstring(height);
    env_map[L"RESKATE_SPLITSCREEN_VERBOSE"] = verbose ? L"1" : L"0";
    env_map[L"RESKATE_SPLITSCREEN_ASPECT"] = preserve_aspect ? L"1" : L"0";

    std::vector<wchar_t> buffer;
    for (const auto& [k, v] : env_map) {
        const std::wstring line = k + L"=" + v;
        buffer.insert(buffer.end(), line.begin(), line.end());
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');
    return buffer;
}

} // namespace detail

void prepare_guest_data_container(std::uint32_t slot, bool want_hdr, std::string_view preset, std::string_view options_str) noexcept {
    try {
        log_verbose("[Splitscreen] [GuestPrep] prepare_guest_data_container: slot={}, want_hdr={}, preset='{}', options_len={}",
            slot, want_hdr ? "true" : "false", preset, options_str.size());
        std::wstring local_app(32768, L'\0');
        const auto len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app.data(), 32768);
        if (len == 0) return;
        local_app.resize(len);

        const auto local_dir = std::filesystem::path(local_app);
        const auto root = local_dir / L"ReSkate" / L"Splitscreen" / (L"GuestProfile_" + std::to_wstring(slot)) / L"Game";
        std::error_code ec;
        std::filesystem::create_directories(root / L"Skate" / L"cache", ec);
        std::filesystem::create_directories(root / L"Skate" / L"CrashDumps", ec);
        std::filesystem::create_directories(root / L"Skate" / L"data", ec);

        const auto host_data = local_dir / L"ReSkate" / L"Game" / L"Skate" / L"data";
        const auto guest_data = root / L"Skate" / L"data";
        for (const auto& fname : {L"savedcpu.score", L"device_signature.txt", L"tier-manager-cache.json"}) {
            const auto src = host_data / fname;
            const auto dst = guest_data / fname;
            if (std::filesystem::exists(src, ec) && !std::filesystem::exists(dst, ec)) {
                std::filesystem::copy_file(src, dst, std::filesystem::copy_options::skip_existing, ec);
            }
        }

        ensure_splitscreen_profile_container();
        auto ss_path = splitscreen_profile_container_path();
        if (ss_path.empty()) {
            ss_path = singleplayer_profile_container_path();
        }
        if (!ss_path.empty() && std::filesystem::exists(ss_path, ec)) {
            for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                const auto guest_account_dir = guest_data / L"2" / candidate;
                copy_container_directory(ss_path, guest_account_dir);
                auto saved = launcher_game_settings::load(guest_account_dir);
                if (!saved.folders.empty()) {
                    launcher_game_settings::Values changes;
                    changes["HDR"] = want_hdr;
                    std::string fallback_opts;
                    if (!preset.empty() && preset != "Custom") {
                        fallback_opts = launcher_game_settings::preset_options("", preset_to_level(preset));
                    }
                    const std::string resolved_opts = guest_options_to_write(options_str, fallback_opts);
                    if (!resolved_opts.empty()) {
                        changes[launcher_game_settings::options_key] = resolved_opts;
                    }
                    launcher_game_settings::save(saved, changes, "");
                    log_verbose("[Splitscreen] [GuestPrep] Successfully prepared guest settings container: Preset='{}', HDR={}, OptionsLen={}",
                        preset, want_hdr ? "true" : "false", resolved_opts.size());
                }
            }
        }
    } catch (const std::exception& e) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] [GuestPrep] Error preparing guest data container: {}", e.what());
    } catch (...) {}
}

void dropout() noexcept {
    if (g_is_guest.load(std::memory_order_relaxed)) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Guest requested dropout. Exiting secondary instance.");
        ExitProcess(0);
    } else {
        despawn_p2();
    }
}

void spawn_p2() noexcept {
    auto& c = ctx();
    std::wstring exe_path_str;
    std::wstring wide_layout;
    std::wstring wide_audio;
    std::wstring wide_preset;
    bool opt_graphics = false;
    bool mute_guest = false;
    bool audio_inverted = false;
    std::uint32_t p2_pad = 1;
    HANDLE job = nullptr;
    std::uint32_t p2_w = 960;
    std::uint32_t p2_h = 1080;
    bool verbose = false;
    bool preserve = true;
    bool show_fps = false;
    bool hdr_enabled = false;
    std::string guest_options;
    {
        std::lock_guard lock(c.mutex);
        if (c.is_guest || c.child_process || c.is_spawning.load()) return;

        if (!is_singleplayer_freeskate()) {
            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                "Splitscreen can only be initiated in singleplayer freeskate.");
            return;
        }

        c.is_spawning.store(true);
        sync_atomics(c);

        // Resolve current executable path (Skate.exe) with dynamic buffer
        exe_path_str = get_module_path(nullptr);
        if (exe_path_str.empty()) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to determine executable path");
            c.is_spawning.store(false);
            c.pending_restore_host.store(true);
            sync_atomics(c);
            return;
        }

        // Verify resolved executable is Skate.exe to prevent spawning wrappers or launchers
        if (!is_expected_game_executable(exe_path_str)) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Executable '{}' is not Skate.exe, aborting spawn", path_utf8(exe_path_str));
            c.is_spawning.store(false);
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
        p2_pad = c.p2_pad;
        job = c.job_object;

        opt_graphics = c.optimize_graphics;
        // Reload splitscreen.T from disk: the in-memory copy can predate edits made while
        // in singleplayer, and must not win over the saved splitscreen profile.
        const auto ss_state = get_splitscreen_graphics_state(true);
        const auto preset_str = !ss_state.preset.empty() ? ss_state.preset : std::string("Low");
        c.graphics_preset = preset_str;
        c.target_framerate = !ss_state.target_framerate.empty() ? ss_state.target_framerate : "60 FPS";
        c.options_str = ss_state.options_str;
        guest_options = c.options_str;
        wide_preset = std::wstring(preset_str.begin(), preset_str.end());
        show_fps = c.show_fps;
        c.monitor_hdr = ss_state.monitor_hdr;
        c.hdr_initialized = true;
        c.host_monitor_index = static_cast<std::uint32_t>(get_window_monitor_index(c.host_window));
        hdr_enabled = resolve_hdr_for_role(c, true);

        if (c.ipc_state) {
            strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
            strncpy_s(c.ipc_state->target_framerate, c.target_framerate.c_str(), sizeof(c.ipc_state->target_framerate) - 1);
            strncpy_s(c.ipc_state->options_str, c.options_str.c_str(), sizeof(c.ipc_state->options_str) - 1);
            c.ipc_state->optimize_graphics = opt_graphics;
            for (std::size_t m = 0; m < kMaxMonitors; ++m) {
                c.ipc_state->monitor_hdr[m] = c.monitor_hdr[m];
            }
            c.ipc_state->host_monitor_index = c.host_monitor_index;
            c.ipc_state->show_fps = show_fps;
            c.ipc_state->layout = c.layout;
            c.ipc_state->preserve_aspect_ratio = c.preserve_aspect_ratio;
            ++c.ipc_state->sequence;
            log_verbose("[Splitscreen] [Spawn] IPC state initialized for P2 launch: seq={}, Preset='{}', TargetFPS='{}', HDR=[M1:{}, M2:{}], P2_HDR={}, ShowFPS={}",
                c.ipc_state->sequence, c.ipc_state->graphics_preset, c.ipc_state->target_framerate,
                c.ipc_state->monitor_hdr[0] ? "On" : "Off", c.ipc_state->monitor_hdr[1] ? "On" : "Off",
                hdr_enabled ? "On" : "Off", show_fps ? "true" : "false");
        }

        const auto monitors = enumerate_monitors();
        if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
            const std::size_t m2_idx = (c.p2_monitor < monitors.size()) ? c.p2_monitor : 1;
            p2_w = static_cast<std::uint32_t>(monitors[m2_idx].right - monitors[m2_idx].left);
            p2_h = static_cast<std::uint32_t>(monitors[m2_idx].bottom - monitors[m2_idx].top);
        } else {
            const std::size_t mon_idx = (c.p1_monitor < monitors.size()) ? c.p1_monitor : 0;
            const auto& mon_rect = (mon_idx < monitors.size()) ? monitors[mon_idx] : RECT{0, 0, 1920, 1080};
            const std::uint32_t screen_w = static_cast<std::uint32_t>(mon_rect.right - mon_rect.left);
            const std::uint32_t screen_h = static_cast<std::uint32_t>(mon_rect.bottom - mon_rect.top);
            const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
            p2_w = viewports[1].width;
            p2_h = viewports[1].height;
        }

        verbose = c.verbose_logging;
        preserve = c.preserve_aspect_ratio;
    }

    // Queue graphics runtime override and FPS counter updates on the game update thread
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    c.pending_fps_update.store(true, std::memory_order_relaxed);

    // Immediately tile Host Window 1 and display loading banner on Viewport 2 OUTSIDE c.mutex!
    set_splitscreen_profile_active(true);
    partition_cpu(false);
    if (c.tick_thread_id != 0 && GetCurrentThreadId() != c.tick_thread_id) {
        c.pending_tile_windows.store(true, std::memory_order_relaxed);
    } else {
        tile_windows_edge_to_edge(c);
    }

    // Ensure the host is in an active local multiplayer session on port 25200 (Decision 3)
    if (!multiplayer_session_active()) {
        logging::write(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] spawn_p2: Initiating local multiplayer host session on port 25200");
        multiplayer::command("host", "25200");
    }

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] spawn_p2: Initiating Player 2 launch. Layout={}, P2 dimensions={}x{}, P2 physical pad={}, OptGraphics={}, HDR={}",
        path_utf8(wide_layout), p2_w, p2_h, p2_pad, opt_graphics ? path_utf8(wide_preset) : "Disabled", hdr_enabled ? "Enabled" : "Disabled");

    // Launch secondary instance and remote injection asynchronously to prevent freezing host frame loop
    std::thread([exe_path_str, guest_options, wide_layout, wide_audio, audio_inverted, wide_preset, opt_graphics, mute_guest, p2_pad, p2_w, p2_h, job, verbose, preserve, show_fps, hdr_enabled]() {
        std::wstring cmd_args = std::format(
            L"\"{}\" -splitscreen-guest -slot 1 -pad-slot {} -layout {} -preserve-aspect {} -audio-mode {} -audio-inverted {}"
            L" -Window.Width {} -Window.Height {} -Window.AutoSize 0 -Window.FullscreenAutoSize 0"
            L" -RenderDevice.FullscreenModeEnable 0 -RenderDevice.WindowedBorderless 0",
            exe_path_str, p2_pad, wide_layout, preserve ? 1 : 0, wide_audio, audio_inverted ? 1 : 0, p2_w, p2_h);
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
            cmd_args += L" -splitscreen-verbose -log -verbose -debug -stdout";
        }

        std::vector<wchar_t> cmd_buffer(cmd_args.begin(), cmd_args.end());
        cmd_buffer.push_back(L'\0');

        auto env_block = create_guest_environment_block(p2_w, p2_h, p2_pad, wide_layout, verbose, preserve, wide_audio, mute_guest, audio_inverted, wide_preset, show_fps, hdr_enabled);
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] spawn_p2: Creating secondary process: {}", path_utf8(cmd_args));
        const auto working_dir = std::filesystem::path(exe_path_str).parent_path().wstring();

        STARTUPINFOW si{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION pi{};

        prepare_guest_data_container(1, hdr_enabled, path_utf8(wide_preset), guest_options);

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
                "[Splitscreen] spawn_p2: CreateProcessW failed (error {:#x})", GetLastError());
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        if (job) {
            if (!AssignProcessToJobObject(job, pi.hProcess)) {
                logging::log(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: AssignProcessToJobObject failed (error {:#x})", GetLastError());
            }
        }

        const auto image_base = get_remote_image_base(pi.hProcess);
        if (!image_base) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to determine child process image base");
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        launcher::LoaderGate loader_gate;
        try {
            loader_gate = launcher::prepare_loader_for_injection(
                pi.hProcess, pi.hThread, pi.dwProcessId, image_base);
        } catch (const std::exception& e) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: prepare_loader_for_injection failed: {}", e.what());
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        HMODULE h_self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&init), &h_self)) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to get current module handle");
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        const auto dll_path_str = get_module_path(h_self);
        if (dll_path_str.empty()) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to get ReSkate.dll path");
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        const auto byte_count = (dll_path_str.size() + 1) * sizeof(wchar_t);
        void* remote_path = VirtualAllocEx(pi.hProcess, nullptr, byte_count, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!remote_path || !WriteProcessMemory(pi.hProcess, remote_path, dll_path_str.c_str(), byte_count, nullptr)) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to allocate/write DLL path in remote process");
            if (remote_path) VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        std::string hook_note;
        const auto loader = launcher::validated_remote_load_library(pi.hProcess, &hook_note);
        if (!hook_note.empty()) {
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: {}", hook_note);
        }

        HANDLE h_loader_thread = CreateRemoteThread(pi.hProcess, nullptr, 0,
            reinterpret_cast<LPTHREAD_START_ROUTINE>(loader), remote_path, 0, nullptr);
        if (!h_loader_thread) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: CreateRemoteThread for LoadLibraryW failed");
            VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        WaitForSingleObject(h_loader_thread, 15000);
        CloseHandle(h_loader_thread);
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

        // Call DingoSDKDebugInitialize in child process
        if (remote_dll_base) {
            auto local_init_proc = reinterpret_cast<std::uintptr_t>(GetProcAddress(h_self, "DingoSDKDebugInitialize"));
            if (local_init_proc) {
                auto init_rva = local_init_proc - reinterpret_cast<std::uintptr_t>(h_self);
                auto remote_init_addr = remote_dll_base + init_rva;
                HANDLE h_init_thread = CreateRemoteThread(pi.hProcess, nullptr, 0,
                    reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_init_addr), nullptr, 0, nullptr);
                if (h_init_thread) {
                    WaitForSingleObject(h_init_thread, 15000);
                    CloseHandle(h_init_thread);
                    logging::write(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] spawn_p2: Successfully initialized ReSkate.dll in secondary instance");
                }
            }
        }

        loader_gate.resume();

        {
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.child_process = pi.hProcess;
            ctx_ref.child_thread = pi.hThread;
            ctx_ref.child_pid = pi.dwProcessId;
            sync_atomics(ctx_ref);
            update_audio_routing(ctx_ref, true);
        }

        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] spawn_p2: Secondary instance running (PID {}). Waiting for window...", pi.dwProcessId);

        // Wait up to 30 seconds for secondary instance window to appear and tile it
        HWND child_wnd = nullptr;
        for (int i = 0; i < 300 && !child_wnd; ++i) {
            DWORD exit_code = 0;
            if (GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code != STILL_ACTIVE) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: Secondary instance terminated prematurely with code {:#x} after {} ms",
                    exit_code, (i + 1) * 100);
                break;
            }
            if (verbose && (i % 20 == 0)) {
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] [Verbose] spawn_p2: Polling for window (attempt {}/300, PID {} still running)...",
                    i + 1, pi.dwProcessId);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            child_wnd = find_child_process_window(pi.dwProcessId);
        }

        {
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            if (child_wnd) {
                ctx_ref.pending_tile_windows.store(true);
                logging::write(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: Secondary instance window tiled successfully");
            } else {
                logging::write(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: Failed to acquire secondary window or child exited; restoring host window");
                ctx_ref.join_prompt.reset();
                ctx_ref.pending_restore_host.store(true);
                if (pi.hProcess) CloseHandle(pi.hProcess);
                if (pi.hThread) CloseHandle(pi.hThread);
                ctx_ref.child_process = nullptr;
                ctx_ref.child_thread = nullptr;
                ctx_ref.child_pid = 0;
            }
            sync_atomics(ctx_ref);
        }
    }).detach();
}

void despawn_p2() noexcept {
    auto& c = ctx();
    HANDLE proc_to_close = nullptr;
    HANDLE thread_to_close = nullptr;
    DWORD pid_to_close = 0;
    {
        std::lock_guard lock(c.mutex);
        c.is_spawning.store(false);
        c.join_prompt.reset();
        c.windows_tiled = false;
        if (c.child_process) {
            proc_to_close = c.child_process;
            thread_to_close = c.child_thread;
            pid_to_close = c.child_pid;
            c.child_process = nullptr;
            c.child_thread = nullptr;
            c.child_pid = 0;
            c.child_window = nullptr;
        }
        sync_atomics(c);
    }

    set_splitscreen_profile_active(false);
    c.pending_restore_host.store(true, std::memory_order_relaxed);

    destroy_backdrop_window(c);
    destroy_loading_banner(c);
    restore_host_window(c);
    restore_cpu();
    reset_audio_routing();

    if (proc_to_close) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] despawn_p2: Terminating child process (PID {})", pid_to_close);

        const HWND guest_hwnd = find_child_process_window(pid_to_close);
        if (guest_hwnd) {
            PostMessageW(guest_hwnd, WM_CLOSE, 0, 0);
        }

        if (WaitForSingleObject(proc_to_close, 2000) != WAIT_OBJECT_0) {
            TerminateProcess(proc_to_close, 0);
        }

        CloseHandle(proc_to_close);
        if (thread_to_close) CloseHandle(thread_to_close);
    }
}

void teleport_p2_to_p1() noexcept {
    auto& c = ctx();
    if (c.is_guest) {
        // Guest instance: teleport local skater to Host
        const auto model = multiplayer::model();
        if (model.active) {
            logging::write(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] Guest: Teleporting local skater to Host");
            multiplayer::command("tp", std::to_string(model.host_id));
        }
        return;
    }

    // Host instance: calculate safe placement beside Host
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
        // Compute 2m lateral offset perpendicular to P1's heading
        const auto offset = compute_lateral_offset(telem.heading, 2.0f);
        const float target_x = telem.position[0] + offset.x;
        const float target_z = telem.position[2] + offset.z;
        float target_y = telem.position[1];

        // Raycast down to query safe collision ground surface height
        if (const auto hit = local_ground_height(target_x, target_z, target_y + 2.0f, target_y - 4.0f)) {
            target_y = *hit + 0.1f;
        }
        target_pos = {target_x, target_y, target_z};
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Computed 2m lateral placement at ({:.2f}, {:.2f}, {:.2f}) beside Host",
            target_pos[0], target_pos[1], target_pos[2]);
    }

    // Teleport Guest to target_pos via host_teleport
    const auto model = multiplayer::model();
    std::uint64_t guest_id = 0;
    for (const auto& player : model.roster) {
        if (player.id != model.local_id && player.connected) {
            guest_id = player.id;
            break;
        }
    }
    if (guest_id == 0) {
        guest_id = 0x0110000100000002ull;
    }

    const auto err = multiplayer::host_teleport(guest_id, target_pos);
    if (!err.empty()) {
        logging::log(logging::Level::warning, logging::Channel::runtime,
            "[Splitscreen] teleport_p2_to_p1: host_teleport returned '{}'", err);
    } else {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] teleport_p2_to_p1: Teleported Guest (ID {:#x}) to ({:.2f}, {:.2f}, {:.2f})",
            guest_id, target_pos[0], target_pos[1], target_pos[2]);
    }
}

} // namespace dingosdk::splitscreen
