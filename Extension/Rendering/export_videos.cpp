#include "export_videos.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Engine/Game/UI/game_window.h"
#include "Extension/Boot/user_data_redirect.h"
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cwctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace dingosdk::export_videos {
namespace {
namespace fs = std::filesystem;

fs::path from_utf8(std::string_view text) { return fs::path(std::u8string(text.begin(), text.end())); }
// Where the game writes its videos: its Videos folder under the local app data ReSkate gives it (Extension/Boot/
// user_data_redirect.h: %LOCALAPPDATA%\ReSkate\Game, or the Game folder of a separate user-data root). Never the
// unmodded game's own folder (%LOCALAPPDATA%\Skate), whose files ReSkate does not read or write. "" when there is none
// (a user-data root asked for that cannot be used).
fs::path game_folder() {
    try {
        return redirected_local_app_data() / L"Skate" / L"data" / L"Videos";
    } catch (...) {
        return {};
    }
}
bool a_video(const fs::path& path) {
    auto extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return extension == L".mp4" || extension == L".webm";
}
struct State {
    std::mutex mutex;
    bool loaded{};
    bool cleaning{}; // remove_left_parts is under way: a move waits for it (cleaned), or its .part could go mid-copy
    std::condition_variable cleaned;
    std::map<std::string, Kept, std::less<>> folders; // plugin -> its folder (UTF-8), and the fingerprint it was picked for
    std::map<std::string, std::vector<Moved>, std::less<>> results;
    std::set<std::string, std::less<>> moving; // the game's videos being moved, by name
    std::vector<Video> listed;
    std::chrono::steady_clock::time_point listed_at{};
    std::map<std::string, WindowPace, std::less<>> paces; // each plugin's windows over the game
};
double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// Under the lock.
WindowPace& pace_of(State& s, std::string_view plugin) {
    auto found = s.paces.find(plugin);
    if (found == s.paces.end()) found = s.paces.emplace(std::string(plugin), WindowPace{}).first;
    return found->second;
}
State& state() {
    static auto* s = new State; // (never destroyed: threads of its own may still finish after the game closes)
    return *s;
}
// The plugins' folders, in ReSkate's user-data root beside the plugin approvals (Engine/Core/Platform/user_data_paths.h:
// a separate root keeps its own, and never falls back to the player's).
fs::path folders_file() {
    try {
        return user_data::known_folder_root() / L"plugin_video_folders.json";
    } catch (...) {
        return {};
    }
}
void read_folders(State& s) {
    try {
        const auto file = folders_file();
        if (file.empty()) return;
        std::ifstream in(file, std::ios::binary);
        if (!in) return;
        std::stringstream text;
        text << in.rdbuf();
        const auto json = Json::parse(text.str());
        if (!json.is_object()) return;
        for (const auto& [plugin, kept] : json.items())
            if (kept.is_object() && kept.contains("folder") && kept.at("folder").is_string())
                s.folders[plugin] = {kept.at("folder").string(),
                                     kept.contains("fingerprint") && kept.at("fingerprint").is_string() ? kept.at("fingerprint").string() : std::string()};
    } catch (const std::exception& error) {
        logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins' video folders could not be read: {}.", error.what());
    }
}
// Under the lock.
void load(State& s) {
    if (std::exchange(s.loaded, true)) return;
    read_folders(s);
}
// Written beside itself and renamed into place (as plugin_approval.cpp saves the approvals): a crash mid-write leaves the
// file as it was, every plugin's folder in it.
void save(const State& s) {
    const auto file = folders_file();
    if (file.empty()) return;
    auto temporary = file;
    temporary += L".tmp";
    try {
        Json json = Json::object();
        for (const auto& [plugin, kept] : s.folders) {
            auto& item = json[plugin];
            item["folder"] = kept.folder;
            item["fingerprint"] = kept.fingerprint;
        }
        std::error_code error;
        fs::create_directories(file.parent_path(), error);
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            const auto text = json.dump(2) + "\n";
            if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) throw std::runtime_error("it cannot be written");
        }
        fs::rename(temporary, file);
    } catch (const std::exception& error) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins' video folders could not be saved: {}.", error.what());
    }
}
// A plugin's folder picker closed (or could not open): another may open, and that plugin's next waits from now.
void picker_closed(std::string_view plugin) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        pace_of(s, plugin).closed(now_ms());
    } catch (...) {
    }
}
}

// A game closed in the middle of a copy to another drive leaves "<video>.part" in the player's folder: the plugins' folders
// (a move writes its .part there, never in the game's) are cleaned once as ReSkate starts, on a thread of its own (the
// folders' file is read there too). Only names left_part_name accepts go, never another file of the player's. The plugins
// load after it has started: a move started before the cleanup is done waits for it (`cleaning`, for 30 s at most), so
// that a slow scan (a folder on a network or a USB drive) never removes the .part of a copy under way.
void remove_left_parts() {
    auto& s = state();
    {
        std::lock_guard lock(s.mutex);
        s.cleaning = true;
    }
    const auto done = [&s] {
        {
            std::lock_guard lock(s.mutex);
            s.cleaning = false;
        }
        s.cleaned.notify_all();
    };
    try {
        std::thread([&s, done] {
            try {
                std::set<fs::path> folders;
                {
                    std::lock_guard lock(s.mutex);
                    load(s);
                    for (const auto& [plugin, kept] : s.folders) // (every folder kept: a .part is left by whoever's move)
                        if (!kept.folder.empty()) folders.insert(from_utf8(kept.folder));
                }
                for (const auto& folder : folders)
                    for (const auto& name : remove_left_parts_in(folder))
                        logging::log(logging::Level::info, logging::Channel::plugins, "Removed {}, left by a video move that did not finish.", path_utf8(folder / from_utf8(name)));
            } catch (...) {
            }
            done();
        }).detach();
    } catch (...) {
        done();
    }
}

std::vector<Video> list() {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const auto now = std::chrono::steady_clock::now();
    if (now - s.listed_at < std::chrono::milliseconds(500)) return s.listed;
    s.listed_at = now;
    s.listed.clear();
    std::error_code error;
    const auto folder = game_folder();
    if (folder.empty()) return s.listed;
    // Every video, then the newest 500 of them: a folder lists its files by name (NTFS) or in the order they were made (FAT,
    // exFAT), and the game's names start with a timestamp, so the first 500 listed would be the oldest, and a player with
    // more than 500 exports would never see a new one.
    std::vector<std::pair<fs::path, Video>> found;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code one;
        if (!it->is_regular_file(one) || !a_video(it->path())) continue;
        Video video;
        video.name = path_utf8(it->path().filename());
        video.bytes = it->file_size(one);
        const auto written = it->last_write_time(one);
        if (!one)
            video.written = std::chrono::duration<double>(std::chrono::clock_cast<std::chrono::system_clock>(written).time_since_epoch()).count();
        found.emplace_back(it->path(), std::move(video));
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.second.written > b.second.written; });
    if (found.size() > 500) found.resize(500);
    for (auto& [path, video] : found) {
        // Only one written lately can still be the game's (opening every video alone took most of a second with fifty).
        const double age = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count() - video.written;
        video.ready = !s.moving.contains(video.name) && (age > 120.0 || let_go(path));
        s.listed.push_back(std::move(video));
    }
    return s.listed;
}

std::string folder(const Owner& owner) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    load(s);
    const auto found = s.folders.find(owner.id);
    if (found == s.folders.end() || !owns(owner, found->second)) return {};
    if (found->second.fingerprint != owner.fingerprint) { // (developer mode: the folder follows the plugin's files, as its approval does)
        found->second.fingerprint = owner.fingerprint;
        save(s);
    }
    return found->second.folder;
}

std::string folder_shown(const Owner& owner) {
    const auto chosen = folder(owner);
    if (chosen.empty()) return {};
    static const std::string profile = [] { // (the player's user folder, C:\Users\<name>)
        PWSTR raw{};
        std::string result;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DONT_VERIFY, nullptr, &raw)) && raw) result = path_utf8(fs::path(raw));
        CoTaskMemFree(raw);
        return result;
    }();
    return folder_name(chosen, profile);
}

std::string pick_folder(const Owner& who, std::string_view title) {
    const std::string_view plugin = who.id;
    {
        // One picker at a time, every plugin's counted (the paces say whose is open).
        auto& s = state();
        std::lock_guard lock(s.mutex);
        for (const auto& [other, pace] : s.paces)
            if (pace.picker_open && other != plugin) return "a folder picker is open already";
        if (auto why = pace_of(s, plugin).picker(now_ms()); !why.empty()) return why;
    }
    try {
        std::wstring caption;
        {
            const auto wide = from_utf8(title.empty() ? std::string_view("Where your videos go") : title).wstring();
            caption = wide.substr(0, 120);
        }
        const auto start_in = [&] {
            const auto chosen = folder(who);
            return chosen.empty() ? game_folder() : from_utf8(chosen);
        }();
        std::thread([owner = std::string(plugin), fingerprint = who.fingerprint, caption, start_in] {
            // (Nothing may leave a thread of its own: the game would close.)
            try {
                std::string chosen;
                if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
                    {
                        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
                        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
                            DWORD options{};
                            (void)dialog->GetOptions(&options);
                            (void)dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
                            (void)dialog->SetTitle(caption.c_str());
                            (void)dialog->SetOkButtonLabel(L"Use this folder");
                            Microsoft::WRL::ComPtr<IShellItem> start;
                            std::error_code error;
                            if (!start_in.empty() && fs::is_directory(start_in, error) &&
                                SUCCEEDED(SHCreateItemFromParsingName(start_in.c_str(), nullptr, IID_PPV_ARGS(&start))))
                                (void)dialog->SetFolder(start.Get());
                            if (SUCCEEDED(dialog->Show(nullptr))) {
                                Microsoft::WRL::ComPtr<IShellItem> item;
                                PWSTR path{};
                                if (SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                                    chosen = path_utf8(fs::path(path));
                                    CoTaskMemFree(path);
                                }
                            }
                        }
                    }
                    CoUninitialize();
                }
                if (const auto window = static_cast<HWND>(game_window())) SetForegroundWindow(window);
                if (!chosen.empty()) {
                    auto& s = state();
                    std::lock_guard lock(s.mutex);
                    load(s);
                    s.folders[owner] = {chosen, fingerprint};
                    save(s);
                    logging::log(logging::Level::info, logging::Channel::plugins, "Plugin {}: its videos go to {}.", owner, chosen);
                }
            } catch (...) {
            }
            picker_closed(owner);
        }).detach();
    } catch (...) {
        picker_closed(plugin);
        return "the folder picker could not open";
    }
    return {};
}

void forget_folder(std::string_view plugin) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    load(s);
    if (s.folders.erase(std::string(plugin))) save(s);
}

std::string open_folder(const Owner& who) {
    const std::string_view plugin = who.id;
    const auto chosen = folder(who);
    const auto path = chosen.empty() ? game_folder() : from_utf8(chosen);
    if (path.empty()) return "there is no folder to open";
    {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (auto why = pace_of(s, plugin).explorer(now_ms()); !why.empty()) return why;
    }
    try {
        std::thread([path] {
            try {
                std::error_code error;
                fs::create_directories(path, error);
                // (COM up on this thread first: ShellExecuteW's verbs may use it)
                const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                ShellExecuteW(nullptr, L"explore", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                if (SUCCEEDED(com)) CoUninitialize();
            } catch (...) {
            }
        }).detach();
    } catch (...) {
        return "File Explorer could not be opened";
    }
    return {};
}

std::string move(const Owner& who, std::string_view name) {
    const std::string_view plugin = who.id;
    if (!plain_name(name)) return "a video is named by its file's name";
    const auto chosen = folder(who);
    if (chosen.empty()) return "the player has picked no folder for its videos (reskate.videos.pick_folder)";
    const auto game = game_folder();
    if (game.empty()) return "the game has no videos folder";
    const auto source = game / from_utf8(name);
    std::error_code error;
    if (!a_video(source) || !fs::is_regular_file(source, error)) return "the game has no such video";
    auto& s = state();
    {
        std::lock_guard lock(s.mutex);
        if (s.moving.contains(name)) return "it is being moved already";
        if (!let_go(source)) return "the game is still writing it";
        s.moving.insert(std::string(name));
        s.listed_at = {};
    }
    try {
        std::thread([owner = std::string(plugin), video = std::string(name), source, to = from_utf8(chosen)] {
            Moved result{video, {}, {}};
            try {
                // The start-up cleanup, if it is still under way, but for 30 s at most: a scan stuck in a folder out of
                // reach (a network share that is gone) holds up no move to a folder that is there. Should the cleanup then
                // remove this move's .part mid-copy, the rename fails and the game's file stays where it is.
                bool waited_out{};
                {
                    auto& s = state();
                    std::unique_lock lock(s.mutex);
                    waited_out = !s.cleaned.wait_for(lock, std::chrono::seconds(30), [&] { return !s.cleaning; });
                }
                if (waited_out)
                    logging::log(logging::Level::warning, logging::Channel::plugins, "Plugin {}: the start-up cleanup of the plugins' video folders is not done after 30 s; the video {} moves without waiting for it.", owner, video);
                result = move_file(source, to);
                if (!result.to.empty())
                    logging::log(logging::Level::info, logging::Channel::plugins, "Plugin {}: the video {} went to {}.", owner, video, path_utf8(to / from_utf8(result.to)));
                if (!result.why.empty())
                    logging::log(logging::Level::warning, logging::Channel::plugins, "Plugin {}: the video {}: {}.", owner, video, result.why);
            } catch (...) {
                result = {video, {}, "it could not be moved"}; // (not the error's own text: a file system error's names the paths)
            }
            try {
                auto& s = state();
                std::lock_guard lock(s.mutex);
                s.moving.erase(video);
                s.listed_at = {};
                auto& results = s.results[owner];
                if (results.size() < 64) results.push_back(std::move(result));
            } catch (...) {
            }
        }).detach();
    } catch (...) {
        std::lock_guard lock(s.mutex);
        s.moving.erase(std::string(name));
        return "the move could not start";
    }
    return {};
}

std::vector<Moved> moved(std::string_view plugin) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const auto found = s.results.find(plugin);
    if (found == s.results.end()) return {};
    auto results = std::move(found->second);
    s.results.erase(found);
    return results;
}

void forget(std::string_view plugin) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (const auto found = s.results.find(plugin); found != s.results.end()) s.results.erase(found);
}
}
