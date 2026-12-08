#include "user_data_redirect.h"

#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Extension/Splitscreen/splitscreen_service.h"
#include "Extension/Splitscreen/splitscreen_model.h"
#include "Extension/Splitscreen/splitscreen_scaling_model.h"
#include "Launcher/game_settings.h"

#include <Windows.h>
#include <ShlObj.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;

#ifndef CSIDL_FOLDER_MASK
#define CSIDL_FOLDER_MASK 0x00ff
#endif

namespace dingosdk {
namespace {

using FolderPath = HRESULT (WINAPI*)(HWND, int, HANDLE, DWORD, LPWSTR);
using KnownFolderPath = HRESULT (WINAPI*)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*);

using CreateFileW_Fn = HANDLE (WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using GetFileAttributesW_Fn = DWORD (WINAPI*)(LPCWSTR);
using GetFileAttributesExW_Fn = BOOL (WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using CreateDirectoryW_Fn = BOOL (WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);

std::atomic<FolderPath> original_folder_path{};
std::atomic<KnownFolderPath> original_known_folder_path{};
std::atomic<bool> redirect_ready{};

std::atomic<CreateFileW_Fn> original_create_file_w{};
std::atomic<GetFileAttributesW_Fn> original_get_file_attributes_w{};
std::atomic<GetFileAttributesExW_Fn> original_get_file_attributes_ex_w{};
std::atomic<CreateDirectoryW_Fn> original_create_directory_w{};

std::atomic<bool> g_splitscreen_profile_redirect{false};
std::uintptr_t game_begin{}, game_end{};

bool from_game(const void* return_address) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(return_address);
    return address >= game_begin && address < game_end;
}

static bool from_reskate(const void* return_address) noexcept {
    static const auto [reskate_begin, reskate_end] = []() -> std::pair<std::uintptr_t, std::uintptr_t> {
        HMODULE reskate = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&from_game), &reskate);
        if (!reskate) return {0, 0};
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(reskate);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(reinterpret_cast<std::uintptr_t>(reskate) + dos->e_lfanew);
        return {reinterpret_cast<std::uintptr_t>(reskate), reinterpret_cast<std::uintptr_t>(reskate) + nt->OptionalHeader.SizeOfImage};
    }();
    const auto addr = reinterpret_cast<std::uintptr_t>(return_address);
    return addr >= reskate_begin && addr < reskate_end;
}

thread_local bool t_in_redirect_hook{false};
thread_local int t_redirect_bypass_depth{0};

struct ScopedRedirectGuard {
    ScopedRedirectGuard() noexcept { t_in_redirect_hook = true; }
    ~ScopedRedirectGuard() noexcept { t_in_redirect_hook = false; }
};

fs::path local_app_data() {
    std::wstring value(32768, L'\0');
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), static_cast<DWORD>(value.size()));
    if (!length || length >= value.size()) throw std::runtime_error("LOCALAPPDATA is unavailable");
    value.resize(length);
    return value;
}

static bool is_guest_process() noexcept {
    const auto* cmd = GetCommandLineW();
    return cmd && wcsstr(cmd, L"-splitscreen-guest") != nullptr;
}

static std::wstring redirect_if_splitscreen(LPCWSTR path) {
    if (!path) return {};
    return splitscreen::redirect_splitscreen_profile_path(
        std::wstring_view(path),
        g_splitscreen_profile_redirect.load(std::memory_order_relaxed),
        is_guest_process(),
        t_redirect_bypass_depth > 0);
}

static std::string narrow_path(LPCWSTR wstr) {
    if (!wstr) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string s(static_cast<std::size_t>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, s.data(), size, nullptr, nullptr);
    return s;
}

HANDLE WINAPI hooked_create_file_w(LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    if (t_in_redirect_hook || t_redirect_bypass_depth > 0 || from_reskate(_ReturnAddress())) {
        return original_create_file_w.load()(lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
            dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
    }
    ScopedRedirectGuard guard;
    const auto redirected = redirect_if_splitscreen(lpFileName);
    const LPCWSTR path = !redirected.empty() ? redirected.c_str() : lpFileName;
    // Always permit shared reading and writing for splitscreen container and save profile files so
    // Host and Guest instances can concurrently access and update profiles without sharing violations.
    const bool is_save_or_profile = path && (
        wcsstr(path, L"splitscreen.") != nullptr ||
        wcsstr(path, L"skate.") != nullptr ||
        wcsstr(path, L"ProfileSettings") != nullptr ||
        wcsstr(path, L"GuestProfile_") != nullptr ||
        wcsstr(path, L"savedcpu.score") != nullptr ||
        wcsstr(path, L"device_signature") != nullptr ||
        wcsstr(path, L"tier-manager") != nullptr
    );
    if (is_save_or_profile) {
        dwShareMode |= (FILE_SHARE_READ | FILE_SHARE_WRITE);
    }
    const DWORD orig_share_mode = dwShareMode;
    const DWORD orig_flags = dwFlagsAndAttributes;
    const auto archive_adj = splitscreen::compute_archive_open_flags(
        path ? std::wstring_view(path) : std::wstring_view{},
        dwDesiredAccess,
        dwCreationDisposition,
        dwShareMode,
        dwFlagsAndAttributes);
    if (archive_adj.modified) {
        dwShareMode = archive_adj.share_mode;
        dwFlagsAndAttributes = archive_adj.flags_and_attributes;
        if (splitscreen::is_verbose_logging()) {
            static std::atomic<unsigned> s_archive_flag_logs{0};
            if (s_archive_flag_logs.fetch_add(1, std::memory_order_relaxed) < 5u) {
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] [Scaling] Archive CreateFileW cache hint: {} (share 0x{:x}->0x{:x}, flags 0x{:x}->0x{:x})",
                    narrow_path(path), orig_share_mode, dwShareMode, orig_flags, dwFlagsAndAttributes);
            }
        }
    }
    const auto handle = original_create_file_w.load()(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
        dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
    if (is_save_or_profile && splitscreen::is_verbose_logging()) {
        const auto err = (handle == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
        logging::log(handle == INVALID_HANDLE_VALUE ? logging::Level::warning : logging::Level::debug,
            logging::Channel::runtime,
            "[Splitscreen] CreateFileW {}: {} (share=0x{:x}, access=0x{:x}, err={})",
            handle == INVALID_HANDLE_VALUE ? "FAILED" : "OK",
            narrow_path(path), dwShareMode, dwDesiredAccess, err);
    }
    return handle;
}

DWORD WINAPI hooked_get_file_attributes_w(LPCWSTR lpFileName) {
    if (t_in_redirect_hook || t_redirect_bypass_depth > 0 || from_reskate(_ReturnAddress())) {
        return original_get_file_attributes_w.load()(lpFileName);
    }
    ScopedRedirectGuard guard;
    const auto redirected = redirect_if_splitscreen(lpFileName);
    const LPCWSTR path = !redirected.empty() ? redirected.c_str() : lpFileName;
    return original_get_file_attributes_w.load()(path);
}

BOOL WINAPI hooked_get_file_attributes_ex_w(LPCWSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInformation) {
    if (t_in_redirect_hook || t_redirect_bypass_depth > 0 || from_reskate(_ReturnAddress())) {
        return original_get_file_attributes_ex_w.load()(lpFileName, fInfoLevelId, lpFileInformation);
    }
    ScopedRedirectGuard guard;
    const auto redirected = redirect_if_splitscreen(lpFileName);
    const LPCWSTR path = !redirected.empty() ? redirected.c_str() : lpFileName;
    return original_get_file_attributes_ex_w.load()(path, fInfoLevelId, lpFileInformation);
}

BOOL WINAPI hooked_create_directory_w(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes) {
    if (t_in_redirect_hook || t_redirect_bypass_depth > 0 || from_reskate(_ReturnAddress())) {
        return original_create_directory_w.load()(lpPathName, lpSecurityAttributes);
    }
    ScopedRedirectGuard guard;
    const auto redirected = redirect_if_splitscreen(lpPathName);
    const LPCWSTR path = !redirected.empty() ? redirected.c_str() : lpPathName;
    return original_create_directory_w.load()(path, lpSecurityAttributes);
}

// How logs name the redirect target: without the Windows user name (logs travel with crash
// reports), and without path::string(), which throws on characters outside the ANSI code page.
std::string shown_target() {
    const std::string base = user_data::development_requested() ? R"(%RESKATE_DATA_ROOT%)" : R"(%LOCALAPPDATA%\ReSkate)";
    const auto* cmd = GetCommandLineW();
    if (cmd && wcsstr(cmd, L"-splitscreen-guest") != nullptr) {
        int slot = 1;
        const auto* slot_arg = wcsstr(cmd, L"-slot ");
        if (slot_arg) {
            slot = _wtoi(slot_arg + 6);
            if (slot <= 0) slot = 1;
        }
        return base + "\\Splitscreen\\GuestProfile_" + std::to_string(slot) + "\\Game";
    }
    return base + R"(\Game)";
}

// Logs each distinct folder the game asks for once, so any other live-game
// location that still leaks through is visible in ReSkate.log.
void note(const char* api, unsigned long folder, bool redirected) {
    static std::mutex mutex;
    static std::set<std::pair<const char*, unsigned long>> seen;
    {
        std::lock_guard lock(mutex);
        if (!seen.emplace(api, folder).second) return;
    }
    logging::log(logging::Level::info, logging::Channel::runtime, "Game user-data lookup: {} 0x{:x}{}",
        api, folder, redirected ? std::string(" -> ") + shown_target() : "");
}

HRESULT WINAPI folder_path(HWND owner, int folder, HANDLE token, DWORD flags, LPWSTR path) {
    const auto result = original_folder_path.load()(owner, folder, token, flags, path);
    if (!from_game(_ReturnAddress())) return result;
    const bool local = (folder & CSIDL_FOLDER_MASK) == CSIDL_LOCAL_APPDATA;
    // A launch with a separate user-data root fails the lookup rather than hand the game the
    // player's own LocalAppData.
    const bool isolated = local && user_data::development_requested();
    try {
        note("SHGetFolderPathW", static_cast<unsigned long>(folder & CSIDL_FOLDER_MASK), local && SUCCEEDED(result));
        if (splitscreen::is_verbose_logging() && path) {
            logging::log(logging::Level::debug, logging::Channel::runtime,
                "[Splitscreen] SHGetFolderPathW (folder=0x{:x}, redirected={}) -> {}",
                folder, (local && SUCCEEDED(result)), narrow_path(path));
        }
        if (!local || FAILED(result) || !path) return result;
        const auto target = redirected_local_app_data().wstring();
        if (target.size() >= MAX_PATH) {
            if (isolated) { path[0] = L'\0'; return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE); }
            return result;
        }
        wcscpy_s(path, MAX_PATH, target.c_str());
    } catch (...) {
        if (isolated) { if (path) path[0] = L'\0'; return E_FAIL; }
    }
    return result;
}

HRESULT WINAPI known_folder_path(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* path) {
    const auto result = original_known_folder_path.load()(id, flags, token, path);
    if (!from_game(_ReturnAddress())) return result;
    const bool local = IsEqualGUID(id, FOLDERID_LocalAppData) != FALSE;
    const bool isolated = local && user_data::development_requested();
    try {
        note("SHGetKnownFolderPath", id.Data1, local && SUCCEEDED(result));
        if (splitscreen::is_verbose_logging() && path && *path) {
            logging::log(logging::Level::debug, logging::Channel::runtime,
                "[Splitscreen] SHGetKnownFolderPath (redirected={}) -> {}",
                (local && SUCCEEDED(result)), narrow_path(*path));
        }
        if (!local || FAILED(result) || !path) return result;
        const auto target = redirected_local_app_data().wstring();
        const auto bytes = (target.size() + 1) * sizeof(wchar_t);
        const auto copy = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
        if (!copy) {
            if (isolated) { CoTaskMemFree(*path); *path = nullptr; return E_OUTOFMEMORY; }
            return result;
        }
        std::memcpy(copy, target.c_str(), bytes);
        CoTaskMemFree(*path);
        *path = copy;
    } catch (...) {
        if (isolated) { if (path) { CoTaskMemFree(*path); *path = nullptr; } return E_FAIL; }
    }
    return result;
}

template<class Fn>
void hook(HMODULE module, const char* name, void* replacement, std::atomic<Fn>& original) {
    const auto target = reinterpret_cast<void*>(GetProcAddress(module, name));
    if (!target) throw std::runtime_error(std::string("Missing ") + name);
    void* relay{};
    const auto create = hook_prepare(target, replacement, &relay);
    if (create != HookOk) throw std::runtime_error(std::string("Cannot hook ") + name + ": " + hook_status_string(create));
    original.store(reinterpret_cast<Fn>(relay));
    const auto enable = hook_enable(target);
    if (enable != HookOk) throw std::runtime_error(std::string("Cannot enable ") + name + ": " + hook_status_string(enable));
}

} // namespace

fs::path redirected_local_app_data() {
    static const auto path = [] {
        const auto* cmd = GetCommandLineW();
        if (cmd && wcsstr(cmd, L"-splitscreen-guest") != nullptr) {
            int slot = 1;
            const auto* slot_arg = wcsstr(cmd, L"-slot ");
            if (slot_arg) {
                slot = _wtoi(slot_arg + 6);
                if (slot <= 0) slot = 1;
            }
            auto root = user_data::root() / L"Splitscreen" / (L"GuestProfile_" + std::to_wstring(slot)) / L"Game";
            std::error_code ec;
            fs::create_directories(root / L"Skate" / L"cache", ec);
            fs::create_directories(root / L"Skate" / L"CrashDumps", ec);
            fs::create_directories(root / L"Skate" / L"data", ec);

            const auto host_data = user_data::root() / L"Game" / L"Skate" / L"data";
            const auto guest_data = root / L"Skate" / L"data";
            for (const auto& fname : {L"savedcpu.score", L"device_signature.txt", L"tier-manager-cache.json"}) {
                const auto src = host_data / fname;
                const auto dst = guest_data / fname;
                if (fs::exists(src, ec) && !fs::exists(dst, ec)) {
                    fs::copy_file(src, dst, fs::copy_options::skip_existing, ec);
                }
            }

            // Ensure guest account container (account 2) inherits splitscreen container (or host's container)
            for (const auto& candidate : {L"skate.\u2122", L"skate.T"}) {
                const auto guest_account_dir = guest_data / L"2" / candidate;
                if (!fs::exists(guest_account_dir, ec)) {
                    for (const auto& entry : fs::directory_iterator(host_data, ec)) {
                        if (entry.is_directory(ec) && entry.path().filename() != L"cache" && entry.path().filename() != L"catalog") {
                            const auto host_ss = entry.path() / L"splitscreen.T";
                            const auto host_skate_tm = entry.path() / L"skate.\u2122";
                            const auto host_skate_t = entry.path() / L"skate.T";
                            const auto host_container = fs::exists(host_ss, ec) ? host_ss :
                                (fs::exists(host_skate_tm, ec) ? host_skate_tm : host_skate_t);
                            if (fs::exists(host_container, ec)) {
                                copy_container_directory(host_container, guest_account_dir);
                                break;
                            }
                        }
                    }
                }
            }

            // Synchronize settings (HDR and graphics preset) in guest save containers
            const bool want_hdr = (cmd && wcsstr(cmd, L"-splitscreen-hdr 1") != nullptr);
            const wchar_t* preset_arg = cmd ? wcsstr(cmd, L"-splitscreen-preset ") : nullptr;
            std::string preset = "Low";
            if (preset_arg) {
                char buf[64]{};
                int p_idx = 0;
                const wchar_t* p = preset_arg + 20;
                while (*p && *p != L' ' && p_idx < 63) {
                    buf[p_idx++] = static_cast<char>(*p++);
                }
                preset = buf;
            }
            splitscreen::prepare_guest_data_container(static_cast<std::uint32_t>(slot), want_hdr, preset);

            return root;
        }
        auto root = user_data::root() / L"Game";
        std::error_code ec;
        fs::create_directories(root / L"Skate" / L"cache", ec);
        fs::create_directories(root / L"Skate" / L"CrashDumps", ec);
        fs::create_directories(root / L"Skate" / L"data", ec);
        return root;
    }();
    return path;
}

void set_splitscreen_profile_redirect(bool active) noexcept {
    if (active) {
        ensure_splitscreen_profile_container();
    }
    g_splitscreen_profile_redirect.store(active, std::memory_order_release);
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Save container profile redirect: {}", active ? "splitscreen.T" : "skate.T");
}

bool is_splitscreen_profile_redirect() noexcept {
    return g_splitscreen_profile_redirect.load(std::memory_order_acquire);
}

bool copy_container_directory(const fs::path& src, const fs::path& dst) noexcept {
    try {
        std::error_code ec;
        if (!fs::exists(src, ec)) return false;
        fs::create_directories(dst, ec);
        for (const auto& entry : fs::recursive_directory_iterator(src, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            const auto rel = fs::relative(entry.path(), src, ec);
            if (ec) continue;
            const auto target = dst / rel;
            if (entry.is_directory(ec)) {
                fs::create_directories(target, ec);
            } else if (entry.is_regular_file(ec)) {
                fs::copy_file(entry.path(), target, fs::copy_options::overwrite_existing, ec);
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

void ensure_splitscreen_profile_container() noexcept {
    ScopedSplitscreenRedirectBypass bypass;
    try {
        const auto local = local_app_data();
        const auto host_data = local / L"ReSkate" / L"Game" / L"Skate" / L"data";
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(host_data, ec)) {
            if (entry.is_directory(ec)) {
                const auto name = entry.path().filename().wstring();
                if (name != L"cache" && name != L"catalog") {
                    fs::path sp_dir;
                    for (const auto& sub : fs::directory_iterator(entry.path(), ec)) {
                        if (sub.is_directory(ec)) {
                            const auto subname = sub.path().filename().wstring();
                            if (subname.rfind(L"skate.", 0) == 0 && subname != L"splitscreen.T") {
                                sp_dir = sub.path();
                                break;
                            }
                        }
                    }
                    const auto ss_dir = entry.path() / L"splitscreen.T";
                    if (!sp_dir.empty() && !fs::exists(ss_dir, ec)) {
                        copy_container_directory(sp_dir, ss_dir);
                        try {
                            auto saved = launcher_game_settings::load(ss_dir);
                            if (!saved.folders.empty()) {
                                launcher_game_settings::Values changes;
                                const std::string low_opts = launcher_game_settings::preset_options("", 0);
                                auto opts = launcher_game_settings::parse_options(low_opts);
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
                                changes[launcher_game_settings::options_key] = launcher_game_settings::join_options(opts);
                                launcher_game_settings::save(saved, changes, "");
                            }
                        } catch (...) {}
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] Created splitscreen.T with Low preset defaults");
                    }
                }
            }
        }
    } catch (...) {}
}

ScopedSplitscreenRedirectBypass::ScopedSplitscreenRedirectBypass() noexcept {
    ++t_redirect_bypass_depth;
}

ScopedSplitscreenRedirectBypass::~ScopedSplitscreenRedirectBypass() noexcept {
    if (t_redirect_bypass_depth > 0) {
        --t_redirect_bypass_depth;
    }
}

fs::path singleplayer_profile_container_path() noexcept {
    ScopedSplitscreenRedirectBypass bypass;
    try {
        const auto local = local_app_data();
        const auto host_data = local / L"ReSkate" / L"Game" / L"Skate" / L"data";
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(host_data, ec)) {
            if (entry.is_directory(ec)) {
                const auto name = entry.path().filename().wstring();
                if (name != L"cache" && name != L"catalog") {
                    for (const auto& sub : fs::directory_iterator(entry.path(), ec)) {
                        if (sub.is_directory(ec)) {
                            const auto subname = sub.path().filename().wstring();
                            if (subname.rfind(L"skate.", 0) == 0 && subname != L"splitscreen.T") {
                                return sub.path();
                            }
                        }
                    }
                }
            }
        }
    } catch (...) {}
    return {};
}

fs::path splitscreen_profile_container_path() noexcept {
    try {
        const auto local = local_app_data();
        const auto host_data = local / L"ReSkate" / L"Game" / L"Skate" / L"data";
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(host_data, ec)) {
            if (entry.is_directory(ec)) {
                const auto name = entry.path().filename().wstring();
                if (name != L"cache" && name != L"catalog") {
                    const auto ss_dir = entry.path() / L"splitscreen.T";
                    if (fs::exists(ss_dir, ec)) return ss_dir;
                    for (const auto& sub : fs::directory_iterator(entry.path(), ec)) {
                        if (sub.is_directory(ec)) {
                            const auto subname = sub.path().filename().wstring();
                            if (subname.rfind(L"skate.", 0) == 0) return ss_dir;
                        }
                    }
                }
            }
        }
    } catch (...) {}
    return {};
}

bool start_user_data_redirect(std::string& error) noexcept {
    redirect_ready.store(false, std::memory_order_release);
    try {
        // Checked again in the game (the launcher did it first), before anything uses the folder.
        user_data::initialize_development_root();
        const auto game = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(game);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(game + dos->e_lfanew);
        game_begin = game;
        game_end = game + nt->OptionalHeader.SizeOfImage;
        redirected_local_app_data();
        ensure_splitscreen_profile_container();
        const auto shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!shell) throw std::runtime_error("Cannot load shell32.dll");
#pragma warning(push)
#pragma warning(disable: 4191)
        hook(shell, "SHGetFolderPathW", reinterpret_cast<void*>(&folder_path), original_folder_path);
        hook(shell, "SHGetKnownFolderPath", reinterpret_cast<void*>(&known_folder_path), original_known_folder_path);

        const auto kernel32 = LoadLibraryExW(L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (kernel32) {
            hook(kernel32, "CreateFileW", reinterpret_cast<void*>(&hooked_create_file_w), original_create_file_w);
            hook(kernel32, "GetFileAttributesW", reinterpret_cast<void*>(&hooked_get_file_attributes_w), original_get_file_attributes_w);
            hook(kernel32, "GetFileAttributesExW", reinterpret_cast<void*>(&hooked_get_file_attributes_ex_w), original_get_file_attributes_ex_w);
            hook(kernel32, "CreateDirectoryW", reinterpret_cast<void*>(&hooked_create_directory_w), original_create_directory_w);
        }
#pragma warning(pop)
        error = shown_target();
        redirect_ready.store(true, std::memory_order_release);
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool user_data_redirect_ready() noexcept {
    return redirect_ready.load(std::memory_order_acquire);
}

} // namespace dingosdk
