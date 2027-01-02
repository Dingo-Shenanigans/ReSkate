#include "mod_manager.h"
#include "text_encoding.h"
#include "thunderstore.h"

#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Vfs/mod_list.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Engine/Core/Platform/user_data_paths.h"

#include <Windows.h>
#include <shellapi.h>

#include <miniz.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <fstream>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace dingosdk::launcher_mods {
namespace {

// What the game loads from a mod (a plugin's reskate-plugin.json sits at its
// mod's top), and the files that only describe one.
constexpr std::array<std::string_view, 3> content_markers{"layout.toc", "reskate-levels.json", "reskate-plugin.json"};
constexpr std::array<std::string_view, 2> info_markers{"manifest.json", "reskate-mod.json"};
// Thunderstore requires these at the top of a package (lower case here); they
// follow the mod in when it is packed one folder deeper.
constexpr std::array<std::string_view, 4> package_files{"manifest.json", "icon.png", "readme.md", "changelog.md"};
constexpr char no_mod[] =
    " does not contain a ReSkate mod (no layout.toc, reskate-levels.json, reskate-plugin.json or manifest.json).";
// Staging lives inside Mods so the final move is a rename on one volume; the
// leading dot keeps the runtime from ever treating it as a mod.
constexpr wchar_t staging_folder[] = L".reskate-install";

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return result;
}

using launcher_text::utf8;

fs::path from_utf8(std::string_view value) {
    const auto length = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring output(static_cast<std::size_t>(std::max(length, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), length);
    return output;
}

// Folder names travel into engine paths (mod_list's valid_mod_name), so map
// anything else to '_' rather than refusing the mod. Windows drops a trailing
// '.' or ' ' from a path, so none is left at the end, after the cut to the limit
// too: a name cut to end in one made a folder a character shorter than the name
// returned, and a change waiting for the mod under its folder's name was not
// that name (same_mod). `cut`: set when the name was cut to the limit.
std::string folder_name(std::string_view proposed, bool* cut = nullptr) {
    std::string name;
    for (const auto value : proposed) {
        const auto ch = static_cast<unsigned char>(value);
        const bool plain = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            value == '_' || value == '-' || value == '.' || value == ' ';
        name += plain ? value : '_';
    }
    const auto trim_end = [&] { while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back(); };
    while (!name.empty() && (name.front() == '.' || name.front() == ' ')) name.erase(name.begin());
    trim_end();
    if (name.size() > mods::maximum_mod_name) {
        name.resize(mods::maximum_mod_name);
        trim_end();
        if (cut) *cut = true;
    }
    if (name.empty()) name = "Mod";
    return name;
}

template<std::size_t N> bool one_of(const std::array<std::string_view, N>& names, std::string_view file) {
    return std::find(names.begin(), names.end(), lower(file)) != names.end();
}

std::string last_folder(const std::string& folder) {
    auto trimmed = folder;
    if (!trimmed.empty() && trimmed.back() == '/') trimmed.pop_back();
    const auto slash = trimmed.rfind('/');
    return slash == std::string::npos ? trimmed : trimmed.substr(slash + 1);
}

struct Root {
    std::string folder;   // "a/b/", or "" for the top
    bool content{};       // holds something the game loads
};

// The shallowest folder holding game content (layout.toc, reskate-levels.json,
// reskate-plugin.json or parks/<map>.park.json), else the shallowest holding
// only a description.
// Content wins so a package's own manifest.json at the top cannot hide a mod
// packed one folder down.
std::optional<Root> mod_root(const std::vector<std::string>& files) {
    std::optional<std::string> content, info;
    std::size_t content_depth = SIZE_MAX, info_depth = SIZE_MAX;
    for (const auto& file : files) {
        const auto slash = file.rfind('/');
        auto folder = slash == std::string::npos ? std::string() : file.substr(0, slash + 1);
        const auto leaf = slash == std::string::npos ? file : file.substr(slash + 1);
        bool is_content = one_of(content_markers, leaf);
        if (!is_content && lower(leaf).ends_with(".park.json") && lower(last_folder(folder)) == "parks") {
            folder.resize(folder.size() - std::string_view("parks/").size());
            is_content = true;
        }
        const auto depth = static_cast<std::size_t>(std::count(folder.begin(), folder.end(), '/'));
        if (is_content && depth < content_depth) { content = folder; content_depth = depth; }
        if (!is_content && one_of(info_markers, leaf) && depth < info_depth) { info = folder; info_depth = depth; }
    }
    if (content) return Root{*content, true};
    if (info) return Root{*info, false};
    return std::nullopt;
}

// A file at the top of the source that goes into a mod found deeper:
// Thunderstore's package files, when the top has a manifest.json (else they
// are not a package's).
bool carried(const Root& root, const std::vector<std::string>& files, const std::string& file) {
    if (root.folder.empty() || file.find('/') != std::string::npos || !one_of(package_files, file)) return false;
    return std::any_of(files.begin(), files.end(), [](const std::string& top) { return lower(top) == "manifest.json"; }) &&
           std::any_of(files.begin(), files.end(), [&](const std::string& top) { return lower(top) == lower(file); });
}

// Where a file of the source goes inside the mod, if anywhere. Carried package
// files replace the mod's own copies of them.
std::optional<std::string> relative_in_mod(const Root& root, const std::vector<std::string>& files, const std::string& file) {
    if (carried(root, files, file)) return file;
    if (!file.starts_with(root.folder)) return std::nullopt;
    auto relative = file.substr(root.folder.size());
    if (relative.empty() || carried(root, files, relative)) return std::nullopt;
    return relative;
}

// "Team-Map-1.2.3" (a zip downloaded from Thunderstore) installs as Team-Map,
// the folder the launcher's own Thunderstore installs use. So does
// "Team-Map-1.2.3 (1)", the name a browser gives the same zip saved again.
std::string without_version(std::string name) {
    auto end = name.size();
    if (const auto open = name.rfind('('); open != std::string::npos && end - open > 2 && name.back() == ')' &&
        name.find_first_not_of("0123456789", open + 1) == end - 1)
        end = open && name[open - 1] == ' ' ? open - 1 : open;
    const auto dash = name.rfind('-', end);
    if (dash == std::string::npos || dash == 0) return name;
    const std::string_view version(name.data() + dash + 1, end - dash - 1);
    if (std::count(version.begin(), version.end(), '.') != 2 || version.empty() || version.front() == '.' ||
        version.back() == '.' || version.find("..") != std::string_view::npos ||
        version.find_first_not_of("0123456789.") != std::string_view::npos) return name;
    name.resize(dash);
    return name;
}

std::string mod_name(const Root& root, const std::string& source_name, const InstallOptions& options, bool* cut = nullptr) {
    if (!options.folder.empty()) return folder_name(options.folder, cut);
    return folder_name(root.folder.empty() ? without_version(source_name) : last_folder(root.folder), cut);
}

// The mod's manifest.json as an object, if it has a readable one. An unreadable
// manifest is the mod's own business; the game reports it.
std::optional<Json> read_manifest(const fs::path& manifest) {
    std::error_code error;
    if (!fs::is_regular_file(manifest, error)) return std::nullopt;
    try {
        std::string text;
        {
            std::ifstream input(manifest, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(input), {});
        }
        if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
        auto json = Json::parse(text, JsonLimits{1024 * 1024, 16, 65536});
        if (json.is_object()) return json;
    } catch (...) {
    }
    return std::nullopt;
}

// Last steps in staging: a source that gives the game nothing to load is
// refused when asked, unless its manifest.json lists dependencies (a mod pack:
// what it brings is those), and the author goes into manifest.json.
void finish(const fs::path& staging, const Root& root, const std::string& source_name, const InstallOptions& options) {
    const auto manifest = staging / mods::manifest_file;
    auto json = read_manifest(manifest);
    const bool pack = json && json->contains("dependencies") && json->at("dependencies").is_array() &&
        !json->at("dependencies").empty();
    if (options.require_content && !root.content && !pack)
        fail(source_name + " has nothing for ReSkate to load: no layout.toc, reskate-levels.json, reskate-plugin.json "
             "or parks folder, and no dependencies. Only mods built with ReSkate Studio, park mods, plugins and mod "
             "packs can be installed.");
    if (options.author.empty() || !json) return;
    if (json->contains("author") && json->at("author").is_string() && !json->at("author").string().empty()) return;
    json->items()["author"] = Json(options.author);
    std::ofstream(manifest, std::ios::binary | std::ios::trunc) << json->dump(4) << '\n';
}

// Entry names from an archive are untrusted: no absolute paths, drive
// letters, alternate streams or parent references may leave the target.
std::optional<std::string> safe_entry(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    if (name.empty() || name.front() == '/' || name.find(':') != std::string::npos) return std::nullopt;
    std::string_view rest(name);
    while (!rest.empty()) {
        const auto slash = rest.find('/');
        const auto part = rest.substr(0, slash);
        if (part == "..") return std::nullopt;
        if (slash == std::string_view::npos) break;
        rest.remove_prefix(slash + 1);
    }
    if (name.starts_with("__MACOSX/")) return std::string();
    return name;
}

// Package sizes come from the zip itself, so refuse one that would fill the drive.
void check_free_space(const fs::path& mods, std::uint64_t needed) {
    ULARGE_INTEGER available{};
    if (!GetDiskFreeSpaceExW(mods.c_str(), &available, nullptr, nullptr)) return;
    constexpr std::uint64_t reserve = 1ull << 30;
    if (needed > available.QuadPart || available.QuadPart - needed < reserve)
        fail("This mod needs " + std::to_string(needed >> 20) + " MB, more than the drive has free.");
}

// Moves the folders to the Recycle Bin in one shell operation. False when the shell stopped
// short: it stops at the first that will not go, and what went before it is gone.
bool recycle_all(const std::vector<fs::path>& paths) {
    std::wstring from;
    for (const auto& path : paths) {
        from += path.wstring();
        from.push_back(L'\0');
    }
    from.push_back(L'\0'); // SHFileOperation takes a double-terminated list.
    SHFILEOPSTRUCTW operation{};
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.c_str();
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&operation) == 0 && !operation.fAnyOperationsAborted;
}
std::string recycle_failure(const fs::path& path) {
    return "Could not move " + utf8(path.filename().wstring()) + " to the Recycle Bin. Close anything using its files and try again.";
}
void recycle(const fs::path& path) {
    if (!recycle_all({path})) fail(recycle_failure(path));
}

// Each install unpacks into a folder of its own in the staging folder, <id>/<name>, and holds <id>.lock beside it open
// while it runs, shared with nothing and deleted when it is closed (by Windows, too, when the process ends). Installs run
// at once: the launcher's downloads beside its Mods page, and the game's beside both. They shared <name> and the folder
// it was in: an install of the same mod deleted the first's unpacked copy and unpacked its own there, so the first put
// in the second's copy (even one cancelled) and said it had put in its own; and the first to end deleted the whole
// staging folder, with what another was still unpacking into it. The lock is made before its folder, so a folder whose
// lock is not held is in no install's use: one left by an install that never ended (the launcher closed mid-unpack, or a
// build before this one), deleted by the next install.
bool staging_held(const fs::path& lock) {
    const auto handle = CreateFileW(lock.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        CloseHandle(handle);
        return false;   // (left by a machine that stopped: no install holds it)
    }
    const auto code = GetLastError();
    return code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND;   // (a sharing violation: it is held)
}
void delete_unheld_staging(const fs::path& root) {
    std::error_code error;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) entries.push_back(it->path());
    const auto is_lock = [](const fs::path& entry) { return lower(utf8(entry.extension().wstring())) == ".lock"; };
    for (const auto& entry : entries) {
        std::error_code entry_error;
        if (!is_lock(entry) && !staging_held(fs::path(entry).concat(L".lock"))) fs::remove_all(entry, entry_error);
    }
    for (const auto& entry : entries)
        if (is_lock(entry) && !staging_held(entry)) DeleteFileW(entry.c_str());
}
class Staging {
public:
    // `cut`: the mod's folder name was cut to the limit (refuse_other_package).
    Staging(const fs::path& mods, const std::string& name, bool cut) : cut_(cut) {
        const auto root = mods / staging_folder;
        delete_unheld_staging(root);
        static std::atomic<unsigned> next{0};
        for (int attempt = 1;; ++attempt) {
            std::error_code error;
            fs::create_directories(root, error);
            const auto id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(next++);
            lock_ = CreateFileW((root / (id + L".lock")).c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (lock_ == INVALID_HANDLE_VALUE) {
                // (Taken: a lock left by a machine that stopped. Or the staging folder went between, as another install's ended.)
                const auto code = GetLastError();
                if (attempt < 100 && (code == ERROR_FILE_EXISTS || code == ERROR_PATH_NOT_FOUND)) continue;
                fail("Could not make a folder to unpack the mod in, in " + utf8(root.wstring()) + " (Windows error " + std::to_string(code) + ").");
            }
            own_ = root / id;
            fs::remove_all(own_, error);   // (left by an install of an earlier process with this id)
            path_ = own_ / from_utf8(name);
            fs::create_directories(path_, error);
            if (!error) return;
            cleanup();
            fail("Could not make a folder to unpack the mod in, " + utf8(path_.wstring()) + " (" + error.message() + ").");
        }
    }
    ~Staging() { cleanup(); }
    Staging(const Staging&) = delete;
    Staging& operator=(const Staging&) = delete;
    const fs::path& path() const { return path_; }
    bool cut() const { return cut_; }
private:
    // Its own folder, then its lock (what cannot be deleted now is deleted by a later install), then the staging folder
    // when nothing else is in it.
    void cleanup() {
        std::error_code error;
        fs::remove_all(own_, error);
        CloseHandle(lock_);
        fs::remove(own_.parent_path(), error);   // (only when empty)
    }
    fs::path own_, path_;
    HANDLE lock_{INVALID_HANDLE_VALUE};
    bool cut_{};
};

// Moves a folder that was just unpacked. Windows will not rename a folder while any file in it is
// open, and an antivirus opens the files of a fresh unpack for a moment to scan them: the install's
// last move failed now and then with Windows error 5 while other downloads were landing, and the
// same install worked when tried again. So a busy folder is waited out for a few seconds, as
// open_to_read (launcher_pe.cpp) does for a fresh download. Returns 0, or the last Windows error.
DWORD move_unpacked(const fs::path& from, const fs::path& to) {
    for (int attempt = 1;; ++attempt) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return ERROR_SUCCESS;
        const auto error = GetLastError();
        const bool busy = error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
        if (!busy || attempt == 50) return error;
        Sleep(100);
    }
}

// A package's folder name is cut to mods::maximum_mod_name, so two packages whose names start alike
// share a folder: Valhalla_Industries' Street_Fighter_6_Skateboard_Deck_Collection_Vol1 and _Vol2 both
// go into "Valhalla_Industries-Street_Fighter_6_Skateboard_Deck_Collection_", and installing one
// replaced the other without a word. So a copy for a folder at the limit whose manifest.json names
// a different package from the one there is refused. A folder under the limit holds the whole name, and
// a mod without a manifest naming it is replaced as before. A copy is checked when it is installed
// (commit), when it is put aside for the next start (install_later), and again at that start, right
// before it goes in (apply_pending): by then the folder can hold another package. `cut`: the name was
// cut to the limit and then lost a '.' or ' ' it ended in (folder_name), so it is shorter than the limit.
void refuse_other_package(const fs::path& installed, const fs::path& incoming, const std::string& name, bool cut = false) {
    if (name.size() < mods::maximum_mod_name && !cut) return;
    const auto have = read_manifest(installed / mods::manifest_file);
    const auto coming = read_manifest(incoming / mods::manifest_file);
    const auto named = [](const std::optional<Json>& json) {
        return json && json->contains("name") && json->at("name").is_string() && !json->at("name").string().empty();
    };
    if (!named(have) || !named(coming)) return;
    const auto& have_name = have->at("name").string();
    const auto& coming_name = coming->at("name").string();
    if (lower(have_name) == lower(coming_name)) return;
    throw OtherPackageInstalled(coming_name + " was not installed: its folder, " + name + " (a name cut to " +
        std::to_string(mods::maximum_mod_name) + " characters), holds " + have_name + ". Nothing was replaced.");
}

// What the game left waiting for a mod (install_later, remove_later) and an install of that mod took back:
// its waiting copy, moved out of the queue whole, whether an uninstall of it was dropped, and whether a copy
// of it that an earlier install could not put back (kept_copy) stopped waiting to go back, in the Mods folder or
// in the queue. The functions are below, with the rest of the waiting changes.
struct TakenBack {
    fs::path copy;     // where the waiting copy went, or empty when none waited
    bool removal{};
    bool kept_mod{}, kept_update{};
};
TakenBack take_back_waiting(const fs::path& mods, const std::string& name, const std::string& doing);
std::string put_back_waiting(const fs::path& mods, const std::string& name, const TakenBack& taken);
void finish_taken(const fs::path& mods, const std::string& name, const TakenBack& taken);
// For an uninstall: what is set aside for the mod, which a start would put back once its folder is empty, goes first
// (drop_set_aside_for, below).
void drop_set_aside_for(const fs::path& mods, const std::string& name, const std::string& doing);

// Rethrows the exception being handled with `extra` added to its message, as the same kind where callers tell
// the kinds apart. Only inside a catch block.
[[noreturn]] void rethrow_adding(const std::string& extra) {
    if (extra.empty()) throw;
    try {
        throw;
    } catch (const OtherPackageInstalled& failure) {
        throw OtherPackageInstalled(failure.what() + extra);
    } catch (const QueueBusy& failure) {
        throw QueueBusy(failure.what() + extra);
    } catch (const WaitingChangeInUse& failure) {
        throw WaitingChangeInUse(failure.what() + extra);
    } catch (const std::exception& failure) {
        fail(failure.what() + extra);
    }
}

// What is at a path: nothing, a folder, or something else (a file, mostly). `error` is set only when it cannot be told: one
// that is not there is nothing, with no error (the library's own check sets one for that).
enum class Kind { none, folder, other };
Kind kind_of(const fs::path& path, std::error_code& error) {
    const auto state = fs::status(path, error);
    if (state.type() == fs::file_type::not_found) {
        error.clear();
        return Kind::none;
    }
    if (error) return Kind::none;
    return fs::is_directory(state) ? Kind::folder : Kind::other;
}
// Whether `path` is a folder, as kind_of tells.
bool is_folder(const fs::path& path, std::error_code& error) { return kind_of(path, error) == Kind::folder; }

// Where an install sets aside the copy it replaces until the new one is in: a dot folder of the folder it installs into,
// apart from the staging folder, whose cleanup deletes all it holds. A copy that cannot be put back after a failed install
// stays here, and a note for it has the next start put it back (put_back_kept). One without a note is left from an install
// that went in, never put back. The notes are a folder of their own, named as no mod can be (a leading '.'): each copy is
// set aside under its mod's own name, so a note beside the copies has a name a mod can have. Beside them, X's note
// (X.put-back) was where a mod called X.put-back is set aside, and an install of that mod deleted it: X never went back.
constexpr wchar_t replaced_folder[] = L".reskate-replaced";
constexpr wchar_t notes_folder[] = L".notes";
// How an earlier build of this change named a note: <name>.put-back, beside the copies. One left so is still read as X's
// note: moved in with the rest at the next start (put_back_kept), and out of the way when a copy is set aside there.
constexpr wchar_t old_note_suffix[] = L".put-back";

// The copy of `name` an install set aside in `folder` (the Mods folder, or the queue for install_later's), and its note.
fs::path kept_copy(const fs::path& folder, const std::string& name) { return folder / replaced_folder / from_utf8(name); }
fs::path kept_notes(const fs::path& folder) { return folder / replaced_folder / notes_folder; }
fs::path kept_note(const fs::path& folder, const std::string& name) { return kept_notes(folder) / from_utf8(name); }
fs::path old_kept_note(const fs::path& folder, const std::string& name) { return fs::path(kept_copy(folder, name)).concat(old_note_suffix); }

// Writes the note that has the next start put back the copy of `name` set aside in `folder`. False when it cannot.
bool write_kept_note(const fs::path& folder, const std::string& name) {
    std::error_code error;
    fs::create_directories(kept_notes(folder), error);
    std::ofstream note(kept_note(folder, name), std::ios::binary | std::ios::trunc);
    note << name << '\n';
    note.close();
    return static_cast<bool>(note);
}
// Deletes a note file. True when there was one; throws (`doing`) when one there cannot be deleted. A folder at that path is
// no note (a copy set aside of a mod whose name ends in .put-back), and is left alone.
bool delete_note(const fs::path& note, const std::string& doing, const std::string& name) {
    const auto attributes = GetFileAttributesW(note.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    if (DeleteFileW(note.c_str())) return true;
    const auto code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return false;
    throw WaitingChangeInUse(doing + ": a copy of " + name + " that an earlier install could not put back waits to go back at the next start, and "
                             "that could not be called off (Windows error " + std::to_string(code) + "). Close anything using " +
                             utf8(note.wstring()) + " and try again.");
}
// The notes folder, then the folder of copies set aside, when nothing is left in them.
void tidy_kept(const fs::path& folder) {
    std::error_code error;
    fs::remove(kept_notes(folder), error);         // (only when empty)
    fs::remove(folder / replaced_folder, error);   // (likewise)
}

// Puts back the copy of `name` an install set aside in `folder`, retried while it is busy as move_unpacked does. Empty when it
// went back; else the sentence for the failed install's message, saying where it is. `queue`: the install was install_later's,
// so the copy is the update that waited, not the installed one.
std::string put_back_installed(const fs::path& folder, const fs::path& target, const std::string& name, bool queue) {
    const auto aside = kept_copy(folder, name);
    if (const auto code = move_unpacked(aside, target)) {
        const auto where = (queue ? " The update of " + name + " that waited" : " The installed copy of " + name) + " could not be put back (Windows error " +
                           std::to_string(code) + "): it is in " + utf8(aside.wstring());
        if (write_kept_note(folder, name)) return where + ", and goes back at the next start.";
        return where + (queue ? ". Install the update again." : ". Move it back into the Mods folder as " + name + ".");
    }
    tidy_kept(folder);
    return {};
}

// For a change that puts another copy of `name` into `folder`, or takes back what waits for it, holding the queue's lock:
// a copy an earlier install could not put back there is out of date once the change is made, so its note comes off first,
// while the change can still be refused. Left on, the next start put that older copy back over the change, or back after
// the mod was uninstalled. True when there was one (in either naming). Throws WaitingChangeInUse (`doing`) when the note
// cannot come off, before anything changed.
bool retire_kept(const fs::path& folder, const std::string& name, const std::string& doing) {
    const bool note = delete_note(kept_note(folder, name), doing, name);
    return delete_note(old_kept_note(folder, name), doing, name) || note;
}
// For that change failing: the note goes back on, so the copy goes back at the next start as it did. Empty, or the
// sentence for the change's message when the note cannot be written.
std::string restore_kept(const fs::path& folder, const std::string& name) {
    std::error_code error;
    const auto copy = kept_copy(folder, name);
    if (!is_folder(copy, error) || write_kept_note(folder, name)) return {};
    return " A copy of " + name + " that an earlier install could not put back is in " + utf8(copy.wstring()) + ", and no longer goes back at the next start.";
}
// For that change made: the copy is deleted. What cannot be deleted has no note, so it never goes back.
void delete_kept(const fs::path& folder, const std::string& name) {
    std::error_code error;
    fs::remove_all(kept_copy(folder, name), error);
    tidy_kept(folder);
}
// Before a copy of `name` is set aside in `folder`: a note an earlier build of this change wrote there for another mod
// (`name` is "<that mod>.put-back") moves into the notes folder, rather than being deleted with whatever was set aside
// under that name before. Throws WaitingChangeInUse (`doing`) when it cannot, before anything changed.
void move_old_note_aside(const fs::path& folder, const std::string& name, const std::string& doing) {
    const auto old = kept_copy(folder, name);
    WIN32_FIND_DATAW found{};
    const auto search = FindFirstFileW(old.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return;
    FindClose(search);
    if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return;
    // (Its name as it is on disk: Windows finds X.put-back for a mod named X.PUT-BACK too, and sets that mod aside there.)
    const auto leaf = utf8(found.cFileName);
    const auto suffix = utf8(old_note_suffix);
    if (!lower(leaf).ends_with(suffix)) return;   // (not a note: deleted with the rest)
    const auto owner = leaf.substr(0, leaf.size() - suffix.size());
    if (!mods::valid_mod_name(owner)) return;
    std::error_code error;
    fs::create_directories(kept_notes(folder), error);
    const auto note = kept_note(folder, owner);
    if (fs::exists(note, error) || MoveFileExW(old.c_str(), note.c_str(), MOVEFILE_WRITE_THROUGH)) return;
    throw WaitingChangeInUse(doing + ": " + utf8(old.wstring()) + ", which has a copy of " + owner + " go back at the next start, could not be moved "
                             "out of the way (Windows error " + std::to_string(GetLastError()) + "). Close anything using it and try again.");
}

// Held for each change of what waits (queue_lock_name says why). A Windows mutex is the owning thread's until
// it lets go, however many times that thread takes it, so a change made inside another (take_back_waiting in
// commit) takes it again freely. One left held by a process that ended is the next taker's (WAIT_ABANDONED):
// each change is made so that one stopped partway leaves the queue in a state the next start can make.
constexpr DWORD queue_lock_wait_ms = 30'000;
// The skipped folders' moves wait only this long: the Mods page calls them as the player clicks.
constexpr DWORD queue_lock_click_ms = 250;
class QueueLock {
public:
    explicit QueueLock(const fs::path& mods, DWORD wait_ms = queue_lock_wait_ms)
        : handle_(CreateMutexW(nullptr, FALSE, queue_lock_name(mods).c_str())) {
        if (!handle_) fail("Could not open the lock on the mod changes waiting for the next start (Windows error " + std::to_string(GetLastError()) + ").");
        const auto waited = WaitForSingleObject(handle_, wait_ms);
        if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
            CloseHandle(handle_);
            throw QueueBusy("The mod changes waiting for the next start are being changed by the game or the launcher. Try again in a moment.");
        }
    }
    ~QueueLock() {
        ReleaseMutex(handle_);
        CloseHandle(handle_);
    }
    QueueLock(const QueueLock&) = delete;
    QueueLock& operator=(const QueueLock&) = delete;
private:
    HANDLE handle_;
};

// A waiting change names its mod folder in any case, as the Mods folder takes it.
bool same_mod(std::string_view a, std::string_view b) { return lower(a) == lower(b); }

// Moves the finished staging folder into place, replacing only when asked. The copy it
// replaces (an update, mostly) is deleted for good rather than recycled: it is moved aside
// first (replaced_folder), so a new copy that cannot go in leaves the old one where it was.
// `take_back`: this install is a mod going into its folder (not install_later's copy going into
// the queue), so it takes back what waits for it.
void commit(const fs::path& mods, const Staging& staging, const std::string& name, bool replace,
            const std::atomic<bool>& cancel, bool take_back) {
    const auto target = mods / from_utf8(name);
    // (Taken first: in install_later's install, the copy set aside below is the one waiting in the queue.)
    QueueLock lock(mods);
    // A cancel that came while this waited for the lock stops it too: nothing has moved yet. Once the installed copy
    // moves, the install finishes or puts everything back.
    if (cancel) fail("Install cancelled.");
    const auto doing = "Could not install " + name;
    std::error_code error;
    fs::path aside;
    // A copy of this mod an earlier install could not put back, waiting to go back at the next start: out of date once
    // this copy is in, whether a copy is installed now or not (its folder is empty while it waits).
    bool retired = false;
    if (fs::exists(target, error)) {
        // (Only a mod's folder is replaced: in the queue a file of that name is its list of mods to uninstall.)
        if (!fs::is_directory(target, error))
            fail("Could not install " + name + ": a file named " + name + " is where its folder would go.");
        if (!replace) throw AlreadyInstalled(name);
        refuse_other_package(target, staging.path(), name, staging.cut());
        aside = kept_copy(mods, name);
        move_old_note_aside(mods, name, doing);
        retire_kept(mods, name, doing);   // (its copy is deleted next: the copy installed now is set aside there)
        fs::remove_all(aside, error);
        fs::create_directories(aside.parent_path(), error);
        if (!MoveFileExW(target.c_str(), aside.c_str(), MOVEFILE_WRITE_THROUGH)) {
            tidy_kept(mods);
            fail("Could not replace " + name + ": close anything using its files (the game, an editor) and try again.");
        }
    } else {
        retired = retire_kept(mods, name, doing);
    }
    // Puts the installed copy back for a failed install, or the note back on the copy waiting to go back; what to add to
    // its message when that fails.
    const auto restore = [&] {
        if (!aside.empty()) return put_back_installed(mods, target, name, !take_back);
        return retired ? restore_kept(mods, name) : std::string();
    };
    // This install is what was asked for last, so an update or uninstall of the mod that the game left for the
    // next start is taken back here, and read here, right before the new copy goes in. Left waiting, that start
    // moved the older waiting copy over this one, or uninstalled the mod just installed.
    TakenBack taken;
    if (take_back) {
        try {
            taken = take_back_waiting(mods, name, doing);
        } catch (...) {
            rethrow_adding(restore());
        }
    }
    if (const auto code = move_unpacked(staging.path(), target)) {
        const auto kept = restore();
        const auto lost = put_back_waiting(mods, name, taken);
        fail("Could not move the mod into the Mods folder (Windows error " + std::to_string(code) + ")." + kept + lost);
    }
    // (Whatever of the copy set aside cannot be deleted now has no note, so it is never put back; the next start deletes it.)
    if (!aside.empty() || retired) delete_kept(mods, name);
    finish_taken(mods, name, taken);
}

// What an install does with its finished staging folder: commit, or install_later's change of the queue.
using Place = std::function<void(const Staging&, const std::string& name)>;

// miniz is built without stdio, so the archive is read through a handle.
struct Zip {
    mz_zip_archive archive{};
    HANDLE file{INVALID_HANDLE_VALUE};
    ~Zip() {
        mz_zip_reader_end(&archive);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

std::size_t read_at(void* opaque, mz_uint64 offset, void* buffer, std::size_t size) {
    OVERLAPPED position{};
    position.Offset = static_cast<DWORD>(offset);
    position.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD read{};
    if (size > MAXDWORD || !ReadFile(static_cast<HANDLE>(opaque), buffer, static_cast<DWORD>(size), &read, &position)) return 0;
    return read;
}

struct Sink {
    FILE* file{};
    std::uint64_t* written{};
    std::uint64_t total{};
    const Progress* progress{};
    const std::atomic<bool>* cancel{};
};

std::size_t write_chunk(void* opaque, mz_uint64, const void* data, std::size_t size) {
    auto& sink = *static_cast<Sink*>(opaque);
    if (sink.cancel->load()) return 0;
    if (std::fwrite(data, 1, size, sink.file) != size) return 0;
    *sink.written += size;
    if (*sink.progress && sink.total) (*sink.progress)(static_cast<float>(*sink.written) / static_cast<float>(sink.total));
    return size;
}

std::string install_zip(const fs::path& mods, const fs::path& source, bool replace,
                        const Progress& progress, const std::atomic<bool>& cancel, const InstallOptions& options,
                        const Place& place) {
    Zip zip;
    zip.file = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    LARGE_INTEGER size{};
    if (zip.file == INVALID_HANDLE_VALUE || !GetFileSizeEx(zip.file, &size))
        fail("Could not open " + utf8(source.filename().wstring()) + ".");
    zip.archive.m_pRead = read_at;
    zip.archive.m_pIO_opaque = zip.file;
    if (size.QuadPart <= 0 || !mz_zip_reader_init(&zip.archive, static_cast<mz_uint64>(size.QuadPart), 0))
        fail(utf8(source.filename().wstring()) + " is not a readable .zip file.");

    struct Entry { mz_uint index; std::string name; bool directory; std::uint64_t size; };
    std::vector<Entry> entries;
    std::vector<std::string> files;
    const auto count = mz_zip_reader_get_num_files(&zip.archive);
    for (mz_uint index = 0; index < count; ++index) {
        if (cancel) fail("Install cancelled.");
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip.archive, index, &stat)) fail("The .zip file is damaged.");
        const auto name = safe_entry(stat.m_filename);
        if (!name) fail("The .zip file contains an unsafe path (" + std::string(stat.m_filename) + "); it was not installed.");
        if (name->empty()) continue;
        const bool directory = mz_zip_reader_is_file_a_directory(&zip.archive, index);
        entries.push_back({index, *name, directory, stat.m_uncomp_size});
        if (!directory) files.push_back(*name);
    }
    const auto root = mod_root(files);
    if (!root) fail(utf8(source.filename().wstring()) + no_mod);
    bool cut = false;
    const auto name = mod_name(*root, utf8(source.stem().wstring()), options, &cut);
    std::error_code error;
    if (!replace && fs::exists(mods / from_utf8(name), error)) throw AlreadyInstalled(name);

    std::uint64_t total = 0, written = 0;
    for (const auto& entry : entries)
        if (!entry.directory && relative_in_mod(*root, files, entry.name)) total += entry.size;
    check_free_space(mods, total);
    Staging staging(mods, name, cut);
    for (const auto& entry : entries) {
        if (cancel) fail("Install cancelled.");
        const auto mapped = relative_in_mod(*root, files, entry.name);
        if (!mapped) continue;
        const auto& relative = *mapped;
        const auto target = staging.path() / from_utf8(relative);
        if (entry.directory) { fs::create_directories(target); continue; }
        fs::create_directories(target.parent_path());
        FILE* output{};
        if (_wfopen_s(&output, target.c_str(), L"wb") || !output) fail("Could not write " + relative + ".");
        Sink sink{output, &written, total, &progress, &cancel};
        const bool ok = mz_zip_reader_extract_to_callback(&zip.archive, entry.index, write_chunk, &sink, 0);
        std::fclose(output);
        if (cancel) fail("Install cancelled.");
        if (!ok) fail("Could not extract " + relative + " from the .zip file.");
    }
    finish(staging.path(), *root, utf8(source.filename().wstring()), options);
    // Cancellation is safe before replacing the installed folder, not midway through commit.
    if (progress) progress(1.f);
    if (cancel) fail("Install cancelled.");
    place(staging, name);
    return name;
}

// A symbolic link, junction or mount point: an entry that names a path somewhere else. (Cloud
// placeholders such as OneDrive's are reparse points too, but name nothing else.)
bool links_elsewhere(const fs::path& path) {
    WIN32_FIND_DATAW found{};
    const auto search = FindFirstFileW(path.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return false;
    FindClose(search);
    return (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(found.dwReserved0);
}

// A folder's files are named by where they sit in it, never by where a link leads, and checked
// as a zip's entries are. fs::relative followed links: a file link inside the folder to one
// outside it came out as ../../<file>, which was copied over that file (issue #265, first fixed
// in PR #267 by Jean-LucTch). So a link inside the folder refuses the install. Links on the way
// to the folder or to the Mods folder (a library moved to another drive) are the player's own
// and stay fine.
std::string install_folder(const fs::path& mods, const fs::path& source, bool replace,
                           const Progress& progress, const std::atomic<bool>& cancel, const InstallOptions& options,
                           const Place& place) {
    std::vector<std::string> files;
    std::vector<fs::path> paths;
    for (auto it = fs::recursive_directory_iterator(source); it != fs::recursive_directory_iterator(); ++it) {
        if (cancel) fail("Install cancelled.");
        const auto inside = it->path().lexically_relative(source);
        if (links_elsewhere(it->path()))
            fail(utf8(source.filename().wstring()) + " holds a link (" + utf8(inside.generic_wstring()) +
                 "), which a mod folder may not: copy the real files in and try again.");
        if (!fs::is_regular_file(it->symlink_status())) continue;
        auto relative = safe_entry(utf8(inside.generic_wstring()));
        if (!relative) fail("The folder contains an unsafe path (" + utf8(inside.generic_wstring()) + "); it was not installed.");
        if (relative->empty()) continue;
        paths.push_back(it->path());
        files.push_back(std::move(*relative));
    }
    const auto root = mod_root(files);
    if (!root) fail(utf8(source.filename().wstring()) + no_mod);
    bool cut = false;
    const auto name = mod_name(*root, utf8(source.filename().wstring()), options, &cut);
    std::error_code error;
    if (!replace && fs::exists(mods / from_utf8(name), error)) throw AlreadyInstalled(name);

    std::uint64_t total = 0, written = 0;
    for (std::size_t i = 0; i < files.size(); ++i)
        if (relative_in_mod(*root, files, files[i])) total += fs::file_size(paths[i]);
    Staging staging(mods, name, cut);
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (cancel) fail("Install cancelled.");
        const auto relative = relative_in_mod(*root, files, files[i]);
        if (!relative) continue;
        const auto target = staging.path() / from_utf8(*relative);
        fs::create_directories(target.parent_path());
        fs::copy_file(paths[i], target, fs::copy_options::overwrite_existing);
        written += fs::file_size(paths[i]);
        if (progress && total) progress(static_cast<float>(written) / static_cast<float>(total));
    }
    finish(staging.path(), *root, utf8(source.filename().wstring()), options);
    if (progress) progress(1.f);
    if (cancel) fail("Install cancelled.");
    place(staging, name);
    return name;
}

} // namespace

fs::path mods_root(const fs::path& game_directory) {
    const auto data = launcher::mod_data_arguments(game_directory, {}).empty()
        ? game_directory : game_directory / L"ModData" / L"Default";
    return data / mods::mods_folder;
}

namespace {
std::string install_into(const fs::path& mods, const fs::path& source, bool replace, const Progress& progress,
                         const std::atomic<bool>& cancel, const InstallOptions& options, const Place& place) {
    try {
        fs::create_directories(mods);
        std::error_code error;
        if (fs::is_directory(source, error)) {
            std::error_code same;
            if (fs::equivalent(source.parent_path(), mods, same))
                fail(utf8(source.filename().wstring()) + " is already in the Mods folder.");
            return install_folder(mods, source, replace, progress, cancel, options, place);
        }
        if (lower(utf8(source.extension().wstring())) != ".zip")
            fail("Choose a .zip file or a mod folder to install.");
        return install_zip(mods, source, replace, progress, cancel, options, place);
    } catch (const AlreadyInstalled&) {
        throw;
    } catch (const fs::filesystem_error& failure) {
        fail(std::string("Install failed: ") + failure.what());
    }
}
} // namespace

std::string install(const fs::path& mods, const fs::path& source, bool replace,
                    const Progress& progress, const std::atomic<bool>& cancel, const InstallOptions& options) {
    return install_into(mods, source, replace, progress, cancel, options,
        [&](const Staging& staging, const std::string& name) { commit(mods, staging, name, replace, cancel, true); });
}

namespace {
// The mod folders `folder`'s manifest.json lists as dependencies, folded to lower case.
std::vector<std::string> listed_dependencies(const fs::path& folder) {
    std::vector<std::string> result;
    try {
        std::string text;
        {
            std::ifstream input(folder / mods::manifest_file, std::ios::binary);
            if (!input) return result;
            text.assign(std::istreambuf_iterator<char>(input), {});
        }
        if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
        const auto json = Json::parse(text, JsonLimits{1024 * 1024, 16, 65536});
        if (!json.is_object() || !json.contains("dependencies") || !json.at("dependencies").is_array()) return result;
        for (const auto& item : json.at("dependencies")) {
            if (!item.is_string()) continue;
            const auto& name = item.string();
            // Namespace-Name-1.2.3: the folder is everything before the version.
            const auto dash = name.rfind('-');
            if (dash == std::string::npos || name.find('-') == dash) continue;
            // (A long name installs cut to the longest folder name, as thunderstore::folder_for has it.)
            result.push_back(lower(std::string_view(name).substr(0, std::min(dash, mods::maximum_mod_name))));
        }
    } catch (...) {
        result.clear();
    }
    return result;
}

Json read_brought_in(const fs::path& mods) {
    try {
        std::ifstream input(mods / brought_in_file, std::ios::binary);
        if (!input) return Json::object();
        const std::string text{std::istreambuf_iterator<char>(input), {}};
        auto json = Json::parse(text, JsonLimits{4 * 1024 * 1024, 8, 65536});
        return json.is_object() ? json : Json::object();
    } catch (...) {
        return Json::object();
    }
}

void write_brought_in(const fs::path& mods, const Json& json) {
    const auto target = mods / brought_in_file;
    auto temporary = target;
    temporary += L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("Could not write " + utf8(target.filename().wstring()) + ".");
        output << json.dump(2) << '\n';
    }
    std::error_code error;
    fs::rename(temporary, target, error);
    if (error) throw std::runtime_error("Could not write " + utf8(target.filename().wstring()) + ".");
}
}

std::vector<std::string> brought_in(const fs::path& mods, const std::string& pack) {
    std::vector<std::string> result;
    const auto json = read_brought_in(mods);
    for (const auto& [name, list] : json.items())
        if (lower(name) == lower(pack) && list.is_array())
            for (const auto& item : list)
                if (item.is_string() && mods::valid_mod_name(item.string())) result.push_back(item.string());
    return result;
}

void record_brought_in(const fs::path& mods, const std::string& pack, const std::vector<std::string>& dependencies) {
    if (dependencies.empty()) return;
    auto json = read_brought_in(mods);
    auto names = brought_in(mods, pack);
    for (const auto& name : dependencies)
        if (std::none_of(names.begin(), names.end(), [&](const std::string& have) { return lower(have) == lower(name); }))
            names.push_back(name);
    auto list = Json::array();
    for (const auto& name : names) list.push_back(Json(name));
    for (auto it = json.items().begin(); it != json.items().end();)
        it = lower(it->first) == lower(pack) ? json.items().erase(it) : std::next(it);
    json.items()[pack] = std::move(list);
    write_brought_in(mods, json);
}

void forget_brought_in(const fs::path& mods, const std::vector<std::string>& removed) {
    auto json = read_brought_in(mods);
    bool changed = false;
    for (auto it = json.items().begin(); it != json.items().end();) {
        const bool gone = std::any_of(removed.begin(), removed.end(), [&](const std::string& name) { return lower(name) == lower(it->first); });
        if (gone) { it = json.items().erase(it); changed = true; }
        else ++it;
    }
    if (changed) write_brought_in(mods, json);
}

std::vector<std::string> orphaned_dependencies(const fs::path& mods, const std::vector<std::string>& removing,
                                               const std::vector<std::string>& installed) {
    std::vector<std::string> folded;
    for (const auto& name : installed) folded.push_back(lower(name));
    const auto is_installed = [&](const std::string& name) { return std::find(folded.begin(), folded.end(), name) != folded.end(); };
    std::vector<std::string> gone;
    for (const auto& name : removing) gone.push_back(lower(name));
    const auto listed = [&](const std::string& name) {
        const auto at = std::find(folded.begin(), folded.end(), name);
        return at == folded.end() ? std::vector<std::string>{} : listed_dependencies(mods / from_utf8(installed[at - folded.begin()]));
    };
    // What the removed mods brought in when they were installed (their dependencies' dependencies too):
    // only these, so a mod that was installed before them is never offered.
    std::vector<std::string> candidates;
    for (const auto& pack : removing)
        for (const auto& name : brought_in(mods, pack)) {
            const auto dependency = lower(name);
            if (is_installed(dependency) && std::find(gone.begin(), gone.end(), dependency) == gone.end() &&
                std::find(candidates.begin(), candidates.end(), dependency) == candidates.end())
                candidates.push_back(dependency);
        }
    // What a mod that stays still lists stays too, with what that one lists in turn.
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t i = 0; i < folded.size(); ++i) {
            const auto& name = folded[i];
            if (std::find(gone.begin(), gone.end(), name) != gone.end() ||
                std::find(candidates.begin(), candidates.end(), name) != candidates.end())
                continue;
            for (const auto& dependency : listed(name))
                if (const auto at = std::find(candidates.begin(), candidates.end(), dependency); at != candidates.end()) {
                    candidates.erase(at);
                    changed = true;
                }
        }
    }
    std::vector<std::string> result;
    for (std::size_t i = 0; i < folded.size(); ++i)
        if (std::find(candidates.begin(), candidates.end(), folded[i]) != candidates.end()) result.push_back(installed[i]);
    return result;
}

std::string game_data_signature(const std::vector<DataMod>& mods, const std::map<std::string, std::string, std::less<>>& variants) {
    std::string text;
    for (const auto& mod : mods) text += mod.name + '=' + mods::mod_fingerprint(mod.directory) + ';';
    for (const auto& [mod, variant] : variants) text += "variant " + mod + '=' + variant + ';';
    return text;
}

std::string game_data_signature(const mods::Catalog& catalog) {
    std::vector<DataMod> data;
    for (const auto& mod : catalog.mods)
        if (mod.provides_layout) data.push_back({mod.name, mod.directory});
    auto variants = catalog.variants_in_play;
    for (const auto& shape : catalog.board_shapes) variants.erase(shape.owner);
    return game_data_signature(data, variants);
}

std::filesystem::path game_shader_cache() {
    // The redirected game's cache: under a separate user-data root in a test launch, so clearing it
    // never empties the player's own. Empty when that folder cannot be used.
    try { return user_data::root() / L"Game" / L"Skate" / L"cache"; } catch (...) { return {}; }
}

std::vector<std::string> empty_folder(const std::filesystem::path& folder) {
    std::vector<std::string> failed;
    std::error_code error;
    if (folder.empty() || !fs::is_directory(folder, error)) return failed;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code removing;
        fs::remove_all(it->path(), removing);
        if (removing) failed.push_back(utf8(it->path().filename().wstring()) + ": " + removing.message());
    }
    if (error) failed.push_back("the folder could not be read: " + error.message());
    return failed;
}

void remove(const fs::path& mods, const std::string& name) {
    if (!mods::valid_mod_name(name)) fail("\"" + name + "\" is not a mod folder.");
    const auto target = mods / from_utf8(name);
    std::error_code error;
    if (!fs::is_directory(target, error)) fail("\"" + name + "\" is not installed.");
    drop_set_aside_for(mods, name, "Could not uninstall " + name);
    recycle(target);
}

std::vector<std::string> remove_many(const fs::path& mods, const std::vector<std::string>& names, std::string& failure) {
    failure.clear();
    // Up to the first that is no mod folder here: nothing after it is touched.
    std::vector<fs::path> targets;
    for (const auto& name : names) {
        std::error_code error;
        if (!mods::valid_mod_name(name)) failure = "\"" + name + "\" is not a mod folder.";
        else if (!fs::is_directory(mods / from_utf8(name), error)) failure = "\"" + name + "\" is not installed.";
        else try {
            drop_set_aside_for(mods, name, "Could not uninstall " + name);
        } catch (const std::exception& refused) {
            failure = refused.what();
        }
        if (!failure.empty()) break;
        targets.push_back(mods / from_utf8(name));
    }
    std::vector<std::string> removed;
    if (targets.empty()) return removed;
    const bool all = recycle_all(targets);
    // Whatever the shell said, a folder that is still there did not go.
    for (std::size_t at = 0; at < targets.size(); ++at) {
        std::error_code error;
        if (fs::exists(targets[at], error)) {
            failure = recycle_failure(targets[at]);
            return removed;
        }
        removed.push_back(names[at]);
    }
    if (!all && failure.empty()) failure = "The Recycle Bin did not take every folder. Try again.";
    return removed;
}

namespace {
// How many folders into a skipped folder its mod is looked for (pack/Mods/Name/layout.toc, as
// release zips have it), and at most how many of its files are read: enough to find a mod
// unpacked into a folder of its own, without reading all of a big folder that holds none.
constexpr int skipped_depth = 3;
constexpr std::size_t skipped_files = 4096;

// A folder's files down to skipped_depth folders, named as install() names a folder's, never
// read through a link. A level at a time, so the files nearest the top are in before the cap.
std::vector<std::string> shallow_files(const fs::path& folder, const std::function<bool()>& cancelled = {}) {
    std::vector<std::string> files;
    std::deque<std::pair<fs::path, int>> folders{{folder, 0}};
    while (!folders.empty() && files.size() < skipped_files) {
        if (cancelled && cancelled()) return {};
        const auto [at, depth] = std::move(folders.front());
        folders.pop_front();
        std::error_code error;
        for (fs::directory_iterator it(at, fs::directory_options::skip_permission_denied, error), end;
             !error && it != end && files.size() < skipped_files; it.increment(error)) {
            if (cancelled && cancelled()) return {};
            std::error_code entry;
            if (links_elsewhere(it->path())) continue;
            if (it->is_directory(entry)) {
                if (depth < skipped_depth) folders.emplace_back(it->path(), depth + 1);
                continue;
            }
            if (!it->is_regular_file(entry)) continue;
            if (auto name = safe_entry(utf8(it->path().lexically_relative(folder).generic_wstring())); name && !name->empty())
                files.push_back(std::move(*name));
        }
    }
    return files;
}

// Why the game does not take `name` (UTF-8) for a mod folder's (mods::valid_mod_name), in words
// for the player; empty when it does.
std::string name_problem(const std::string& name) {
    if (mods::valid_mod_name(name)) return {};
    for (std::size_t at = 0; at < name.size(); ++at) {
        const auto ch = static_cast<unsigned char>(name[at]);
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '_' || ch == '-' || ch == '.' || ch == ' ')
            continue;
        auto end = at + 1;   // all of a character that UTF-8 spells in more than one byte
        while (ch >= 0xc0 && end < name.size() && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) ++end;
        return "its name has \"" + name.substr(at, end - at) +
               "\", and only letters, digits, spaces, _, - and . can be in a mod folder's name";
    }
    if (name.size() > mods::maximum_mod_name)
        return "its name is " + std::to_string(name.size()) + " characters long, and a mod folder's can be " +
               std::to_string(mods::maximum_mod_name) + " at most";
    return "the game does not take its name for a mod folder's";
}

// The version a mod's manifest.json gives (Thunderstore's version_number), or "" when it has none.
std::string manifest_version(const fs::path& folder) {
    const auto json = read_manifest(folder / mods::manifest_file);
    if (!json) return {};
    for (const auto* key : {"version_number", "version"})
        if (json->contains(key) && json->at(key).is_string() && json->at(key).string().size() <= 32) return json->at(key).string();
    return {};
}

// Whether the game finds anything to load at a listed folder's top (mods::describe_mod). One that
// holds only a package's manifest.json and icon.png, with the mod a folder further in, is listed
// and loads nothing.
bool loads_something(const mods::Mod& mod) {
    std::error_code error;
    return mod.provides_layout || mod.provides_levels || mod.provides_objects || mod.provides_music ||
           !mod.park_maps.empty() || fs::is_regular_file(mod.directory / mods::plugin_manifest_file, error);
}

// A folder the game passes by, looked into: where install() would find its mod, if it holds one.
struct Look {
    SkippedFolder skipped;
    Root root;
    std::vector<std::string> files;
};
std::optional<Look> look_into(const fs::path& mods, const std::string& folder,
                              const std::function<bool()>& cancelled = {}) {
    if (cancelled && cancelled()) return std::nullopt;
    Look look;
    look.files = shallow_files(mods / from_utf8(folder), cancelled);
    if (cancelled && cancelled()) return std::nullopt;
    const auto root = mod_root(look.files);
    if (!root || !root->content) return std::nullopt;
    look.root = *root;
    auto& skipped = look.skipped;
    skipped.folder = folder;
    if (!root->folder.empty()) {
        skipped.reason = "its mod is a folder further in, at " + folder + "/" + root->folder.substr(0, root->folder.size() - 1);
    } else {
        skipped.reason = name_problem(folder);
        // (A folder with a name the game takes and its mod at its top loads: it came in after the list was read.)
        if (skipped.reason.empty()) return std::nullopt;
    }
    skipped.name = mod_name(*root, folder, {});
    std::error_code error;
    skipped.copy = lower(skipped.name) != lower(folder) && fs::exists(mods / from_utf8(skipped.name), error);
    if (skipped.copy) {
        // The manifest.json that would go in with it: the package's at the top when it carries one there.
        const auto top = mods / from_utf8(folder);
        skipped.version = manifest_version(carried(*root, look.files, "manifest.json") ? top : top / from_utf8(root->folder));
        skipped.installed_version = manifest_version(mods / from_utf8(skipped.name));
        skipped.newer = !skipped.version.empty() && !skipped.installed_version.empty() &&
                        thunderstore::compare_versions(skipped.version, skipped.installed_version) > 0;
    }
    return look;
}

// Whether anything but folders is in `folder`, all the way down. A link counts: it is the
// player's, and what it leads to is not ReSkate's to remove.
bool holds_anything(const fs::path& folder) {
    std::error_code error;
    for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code entry;
        if (links_elsewhere(it->path()) || !it->is_directory(entry)) return true;
    }
    return static_cast<bool>(error);   // (one that cannot be read may hold anything)
}

void move_folder(const fs::path& from, const fs::path& to) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return;
    const auto code = GetLastError();
    fail("Could not move " + utf8(from.filename().wstring()) + " to " + utf8(to.filename().wstring()) +
         ": close anything using its files and try again (Windows error " + std::to_string(code) + ").");
}

// Only a folder of the Mods folder itself, named as it is there, and never one of ReSkate's own.
void need_skipped_name(const std::string& folder) {
    if (folder.empty() || folder.front() == '.' || folder.find_first_of("/\\:") != std::string::npos)
        fail("\"" + folder + "\" is not a folder of the Mods folder.");
}

// Whether the game lists `folder` and finds something at its top to load.
bool loads(const mods::ModList& list, const std::string& folder) {
    return std::any_of(list.entries.begin(), list.entries.end(),
        [&](const mods::ModEntry& entry) { return lower(entry.mod.name) == lower(folder) && loads_something(entry.mod); });
}
} // namespace

std::vector<SkippedFolder> skipped_folders(const mods::ModList& list) noexcept {
    return skipped_folders(list, {});
}

std::vector<SkippedFolder> skipped_folders(const mods::ModList& list, const std::function<bool()>& cancelled) noexcept {
    std::vector<SkippedFolder> result;
    try {
        if (cancelled && cancelled()) return result;
        // A listed folder is looked into only when the game finds nothing at its top to load: a
        // package unpacked whole, its manifest.json at the top and the mod a folder further in.
        std::set<std::string> loading;
        for (const auto& entry : list.entries)
            if (loads_something(entry.mod)) loading.insert(lower(entry.mod.name));
        std::error_code error;
        for (fs::directory_iterator it(list.root, error), end; !error && it != end; it.increment(error)) {
            if (cancelled && cancelled()) return {};
            std::error_code entry;
            if (!it->is_directory(entry) || links_elsewhere(it->path())) continue;
            const auto folder = utf8(it->path().filename().wstring());
            if (folder.empty() || folder.front() == '.' || loading.contains(lower(folder))) continue;
            if (auto look = look_into(list.root, folder, cancelled)) result.push_back(std::move(look->skipped));
        }
        if (cancelled && cancelled()) return {};
        std::sort(result.begin(), result.end(),
            [](const SkippedFolder& a, const SkippedFolder& b) { return lower(a.folder) < lower(b.folder); });
    } catch (...) {
        result.clear();
    }
    return result;
}

namespace {
// The moves of fix_skipped, once nothing is in the way at Mods/<name>.
void move_mod(const fs::path& mods, const std::string& folder, const Look& look) {
    const auto& skipped = look.skipped;
    const auto source = mods / from_utf8(folder), target = mods / from_utf8(skipped.name);
    if (look.root.folder.empty()) {
        move_folder(source, target);
        return;
    }
    // The mod is further in. When it takes the name of the folder it is in, that folder steps aside
    // first, keeping what else it holds.
    auto outer = source;
    if (lower(skipped.name) == lower(folder)) {
        std::error_code error;
        for (int n = 1;; ++n) {
            outer = mods / from_utf8(folder + (n == 1 ? std::string(" (rest)") : " (rest " + std::to_string(n) + ")"));
            if (!fs::exists(outer, error)) break;
            if (n == 9) fail("Could not move " + folder + " aside: rename or remove the " + folder + " (rest) folders first.");
        }
        move_folder(source, outer);
    }
    auto inner = outer / from_utf8(look.root.folder.substr(0, look.root.folder.size() - 1));
    inner.make_preferred();
    try {
        move_folder(inner, target);
    } catch (...) {
        if (outer != source) MoveFileExW(outer.c_str(), source.c_str(), MOVEFILE_WRITE_THROUGH);
        throw;
    }
    // Thunderstore's package files at the top go in with it, over the mod's own copies, as an install takes them.
    for (const auto& file : look.files)
        if (file.find('/') == std::string::npos && carried(look.root, look.files, file))
            MoveFileExW((outer / from_utf8(file)).c_str(), (target / from_utf8(file)).c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    // Nothing but empty folders left behind goes; anything else stays where the player can find it.
    std::error_code error;
    if (!holds_anything(outer)) fs::remove_all(outer, error);
}

// fix_skipped, and replace_with_skipped when `offered` is the row chosen: then the installed copy goes to the
// Recycle Bin first, and if the move fails after that, the message says where it is.
std::string move_skipped(const fs::path& mods, const std::string& folder, const SkippedFolder* offered) {
    const bool replace = offered != nullptr;
    need_skipped_name(folder);
    // Everything below is read and done holding the queue's lock, so another install (in the launcher, or the game's)
    // cannot change these folders between the reading and the moves. One in hand is a busy answer at once.
    QueueLock lock(mods, queue_lock_click_ms);
    if (loads(mods::scan_mods(mods.parent_path()), folder)) fail(folder + " loads already.");
    const auto look = look_into(mods, folder);
    if (!look) fail(folder + " holds no mod for the game to load.");
    const auto& name = look->skipped.name;
    const auto installed = mods / from_utf8(name);
    if (!replace && look->skipped.copy) throw AlreadyInstalled(name);
    if (replace) {
        if (!look->skipped.copy) fail("No other copy of " + name + " is in the Mods folder for " + folder + " to replace.");
        // The Recycle Bin gets the installed copy the player saw, for the copy they saw, or nothing does.
        const auto& now = look->skipped;
        if (lower(now.name) != lower(offered->name) || now.version != offered->version || now.installed_version != offered->installed_version)
            fail(folder + " or the installed " + offered->name + " changed since the list was read, so nothing was moved. "
                 "Look at the list again and choose.");
        if (links_elsewhere(installed)) fail(name + " in the Mods folder is a link: remove it yourself first.");
    }
    // The mod moved in is what was asked for last, as an install is (commit), so a change of <name> that the game left
    // for the next start is taken back, before anything moves: a waiting copy in use stops it with nothing changed. Left
    // waiting, that start moved the older waiting copy over the one chosen here, or, after an uninstall, put it back
    // over a folder this fixed. So is a copy of <name> an earlier install could not put back, in Mods or in the queue.
    const auto taken = take_back_waiting(mods, name, "Could not move " + folder + " in as " + name);
    if (replace) {
        try {
            recycle(installed);
        } catch (const std::exception& failure) {
            fail(failure.what() + put_back_waiting(mods, name, taken));
        }
    }
    try {
        move_mod(mods, folder, *look);
    } catch (const std::exception& failure) {
        const auto lost = put_back_waiting(mods, name, taken);
        if (replace) fail(std::string(failure.what()) + " The other copy of " + name + " is in the Recycle Bin, where it can be restored." + lost);
        if (lost.empty()) throw;
        fail(failure.what() + lost);
    }
    finish_taken(mods, name, taken);
    return name;
}
} // namespace

std::string fix_skipped(const fs::path& mods, const std::string& folder) { return move_skipped(mods, folder, nullptr); }

std::string replace_with_skipped(const fs::path& mods, const SkippedFolder& offered) { return move_skipped(mods, offered.folder, &offered); }

void remove_skipped(const fs::path& mods, const std::string& folder) {
    need_skipped_name(folder);
    if (loads(mods::scan_mods(mods.parent_path()), folder))
        fail(folder + " is a mod the game loads: uninstall it from the list instead.");
    const auto target = mods / from_utf8(folder);
    std::error_code error;
    if (!fs::is_directory(target, error) || links_elsewhere(target)) fail("\"" + folder + "\" is not a folder of the Mods folder.");
    recycle(target);
}

namespace {
constexpr wchar_t removals_file[] = L"remove.txt";
fs::path pending_root(const fs::path& mods) { return mods / from_utf8(pending_folder); }
[[noreturn]] void removals_in_use(const std::string& doing, const char* what, DWORD code) {
    throw WaitingChangeInUse(doing + ": the list of mods to uninstall at the next start could not be " + what + " (Windows error " +
                             std::to_string(code) + "). Close anything using it and try again.");
}
// The most remove.txt holds: far more than any list of uninstalls written here (a name is 64 characters at most).
constexpr std::size_t removals_limit = std::size_t{1} << 20;
// remove.txt for a change of the queue. One that is not there is nothing to uninstall, but one that is there and cannot be
// read fails the change (`doing`): read as empty, an install took back nothing, and the start still uninstalled the mod
// just installed. So does one over the limit, left as it is: read up to the limit, its last name could be cut short
// into another mod's ("Team-" for "Team-X"), and the start uninstalled that one.
// Whether a folder is where the queue keeps one of its own files: an update of a mod of that name an older ReSkate put aside
// there, before install_later refused such names. It goes in at the next start like any other.
bool folder_at(const fs::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}
std::vector<std::string> read_removals(const fs::path& mods, const std::string& doing) {
    const auto file = pending_root(mods) / removals_file;
    if (folder_at(file)) return {};   // (no list: folder_at)
    const auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const auto code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return {};
        removals_in_use(doing, "read", code);
    }
    std::string text;
    char buffer[4096];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(handle, buffer, sizeof buffer, &got, nullptr)) {
            const auto code = GetLastError();
            CloseHandle(handle);
            removals_in_use(doing, "read", code);
        }
        if (!got) break;
        text.append(buffer, got);
        if (text.size() > removals_limit) {
            CloseHandle(handle);
            throw WaitingChangeInUse(doing + ": the list of mods to uninstall at the next start, " + utf8(file.wstring()) +
                                     ", is over 1 MiB, longer than any list ReSkate writes, so it is left as it is. Delete it, then uninstall those mods again.");
        }
    }
    CloseHandle(handle);
    std::vector<std::string> names;
    for (std::size_t start = 0; start < text.size();) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        auto line = text.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (mods::valid_mod_name(line) && std::none_of(names.begin(), names.end(), [&](const std::string& name) { return same_mod(name, line); }))
            names.push_back(line);
    }
    return names;
}
// The same for showing what waits (pending): one that cannot be read is nothing.
std::vector<std::string> read_removals(const fs::path& mods) noexcept {
    try { return read_removals(mods, {}); } catch (...) { return {}; }
}
// Replaces remove.txt, or deletes it when there is nothing in it. Throws (`doing`) when it cannot: a list left as it
// was uninstalls the mods it names at the next start.
void write_removals(const fs::path& mods, const std::vector<std::string>& names, const std::string& doing) {
    const auto file = pending_root(mods) / removals_file;
    if (names.empty()) {
        if (folder_at(file)) return;   // (no list there to delete)
        if (!DeleteFileW(file.c_str())) {
            const auto code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) removals_in_use(doing, "changed", code);
        }
        return;
    }
    const auto temporary = fs::path(file).concat(L".tmp");
    for (const auto& path : {file, temporary})
        if (folder_at(path))
            throw WaitingChangeInUse(doing + ": the list of mods to uninstall at the next start cannot be written while " + utf8(path.wstring()) +
                                     ", an update an older ReSkate put aside for a mod of that name, is where it goes. That update goes in at the next start.");
    std::size_t size = 0;
    for (const auto& name : names) size += name.size() + 1;
    if (size > removals_limit) fail(doing + ": the list of mods to uninstall at the next start would be over 1 MiB. Start the game once to empty it.");
    fs::create_directories(file.parent_path());
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        for (const auto& name : names) out << name << '\n';
        if (!out) fail(doing + ": the list of mods to uninstall at the next start could not be written (is the disk full?).");
    }
    if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const auto code = GetLastError();
        DeleteFileW(temporary.c_str());
        removals_in_use(doing, "changed", code);
    }
}

// A waiting copy that is refused (OtherPackageInstalled), dropped or taken back leaves the queue whole before any
// of it is deleted.
// Deleted where it waited, it was cut short at a file still open, often with its manifest.json gone already, and
// the next start took what was left for a copy that names no package and moved it over the package installed.
// So it is moved into this dot folder of the pending folder, which pending() passes by, and deleted there; what
// cannot be deleted yet is deleted at the next start. A copy that cannot be moved (Windows will not rename a folder
// while a file in it is open) stays as it is, manifest and all, and is refused (or dropped) again at the next start.
constexpr wchar_t refused_folder[] = L".refused";
// Where a start sets aside the installed copy of a mod while its update goes in (apply_pending): a dot folder of the
// queue, so no mod's own name can be taken for one ("Team-X.replaced" is a name as good as any). One left there is the
// mod itself only while its update still waits: install_later, the change that makes an update wait, deletes one left
// from an earlier update first, and is refused when it cannot.
constexpr wchar_t updating_folder[] = L".reskate-updating";
// Moves the copy waiting for `name` into the refused folder, whole. Returns 0 and where it went, or the
// Windows error that kept it in the queue. A leftover of the same name there (one that could not be deleted
// before) is deleted first; when a file of it is still open, this copy goes in under a name of its own beside it
// ("<name>.2"), so a leftover the next start deletes anyway cannot make a copy that is free look in use.
// `from` is the copy waiting, or another folder of the queue that leaves it the same way (`leaf`: its name there).
DWORD leave_queue(const fs::path& mods, const fs::path& from, const std::string& leaf, fs::path& out) {
    const auto refused = pending_root(mods) / refused_folder;
    std::error_code error;
    fs::create_directories(refused, error);
    out = refused / from_utf8(leaf);
    fs::remove_all(out, error);
    for (int n = 2; n < 100 && fs::exists(out, error); ++n) out = refused / from_utf8(leaf + "." + std::to_string(n));
    return MoveFileExW(from.c_str(), out.c_str(), MOVEFILE_WRITE_THROUGH) ? ERROR_SUCCESS : GetLastError();
}
DWORD leave_queue(const fs::path& mods, const std::string& name, fs::path& out) {
    return leave_queue(mods, pending_root(mods) / from_utf8(name), name, out);
}
// Deletes a copy leave_queue moved out (empty `copy`: none), then the refused folder and the queue's own folder if
// nothing is left in them.
void delete_taken(const fs::path& mods, const fs::path& copy) {
    std::error_code error;
    if (!copy.empty()) fs::remove_all(copy, error);
    fs::remove(pending_root(mods) / refused_folder, error);   // (only when empty)
    if (fs::is_empty(pending_root(mods), error)) fs::remove(pending_root(mods), error);
}
// Returns 0 once the copy is out of the queue, or the Windows error that kept it there.
DWORD drop_refused(const fs::path& mods, const std::string& name) {
    fs::path out;
    const auto kept = leave_queue(mods, name, out);
    delete_taken(mods, kept ? fs::path() : out);
    return kept;
}
// The same for another folder of the queue (an installed copy a start set aside, below).
DWORD drop_whole(const fs::path& mods, const fs::path& from, const std::string& leaf) {
    fs::path out;
    const auto kept = leave_queue(mods, from, leaf, out);
    delete_taken(mods, kept ? fs::path() : out);
    return kept;
}

// Before this layout, a start set the installed copy of a mod aside at the top of the queue, as <name>.replaced beside its
// update (now updating_folder), and never took a folder named so for an update: pending() passed it by, and the start
// deleted <name>.replaced before each update of <name> went in. So a folder named so is an older start's copy of that mod:
// from a start that stopped between its two moves (the mod's folder empty, its update still waiting), or left from one
// that went in. It is never an update, as it never was: install_later refuses to put one aside under such a name, so no
// note kept beside the queue can be needed to tell them apart, nor go stale when an older ReSkate runs on the same folder.
// Returns the mod an older start would have set aside under `leaf`, or "" when `leaf` is not named so (the ending in any
// case, as Windows finds the folder).
constexpr std::string_view old_aside_suffix = ".replaced";
bool named_as_old_aside(std::string_view leaf) { return lower(leaf).ends_with(old_aside_suffix); }
std::string old_aside_of(const std::string& leaf) {
    if (!named_as_old_aside(leaf)) return {};
    auto mod = leaf.substr(0, leaf.size() - old_aside_suffix.size());
    return mods::valid_mod_name(mod) ? mod : std::string();
}
// Whether a folder `name` at the top of the queue is a mod's update: never one of the queue's own files (a mod may be called
// remove.txt) or folders (a dot folder), nor an older start's copy of a mod (named_as_old_aside).
bool is_update(const std::string& name) { return mods::valid_mod_name(name) && !named_as_old_aside(name); }
// Whether a copy of `name` waits in the queue, as pending() has it.
bool update_waits(const fs::path& mods, const std::string& name) {
    std::error_code error;
    return is_update(name) && is_folder(pending_root(mods) / from_utf8(name), error);
}

// For a change that has `name` installed and makes an update of it wait, or uninstalls it while one waits, holding the
// queue's lock: the copy of it an older start left at the top of the queue (old_aside_of) is out of date, so it goes now,
// out of the queue whole, then deleted. That older start deleted it too, before the update went in. Left with an update of
// the mod waiting, a start after the mod was uninstalled took it for the mod set aside at a start that stopped between its
// two moves, and put it back. Throws WaitingChangeInUse (`doing`) when it cannot go, before anything changed.
void drop_old_aside(const fs::path& mods, const std::string& name, const std::string& doing) {
    const auto leaf = name + std::string(old_aside_suffix);
    const auto copy = pending_root(mods) / from_utf8(leaf);
    std::error_code error;
    const bool there = is_folder(copy, error);
    if (error) throw WaitingChangeInUse(doing + ": " + utf8(copy.wstring()) + " could not be looked at (" + error.message() + ").");
    if (!there) return;
    if (const auto code = drop_whole(mods, copy, leaf))
        throw WaitingChangeInUse(doing + ": a copy of " + name + " that an older ReSkate set aside at a start, in " + utf8(copy.wstring()) +
                                 ", is in use (Windows error " + std::to_string(code) + "). Close anything using its files and try again.");
}
// The same for the copy of it this build's start set aside while an update of it went in (updating_folder) and could not
// delete after.
void drop_updating(const fs::path& mods, const std::string& name, const std::string& doing) {
    const auto updating = pending_root(mods) / updating_folder;
    const auto copy = updating / from_utf8(name);
    std::error_code error;
    const bool there = fs::exists(copy, error);
    if (error) throw WaitingChangeInUse(doing + ": " + utf8(copy.wstring()) + " could not be looked at (" + error.message() + ").");
    if (!there) return;
    if (const auto code = drop_whole(mods, copy, name))
        throw WaitingChangeInUse(doing + ": a copy of " + name + " that an earlier start set aside, in " + utf8(copy.wstring()) +
                                 ", is in use (Windows error " + std::to_string(code) + "). Close anything using its files and try again.");
    fs::remove(updating, error);   // (only when empty)
}

// For an uninstall in the launcher (remove, remove_many), before the mod goes to the Recycle Bin: whatever is set aside for
// it that a start puts back into an empty folder goes first, holding the queue's lock. Out of date while the mod is
// installed, it would be the mod at the start after the uninstall, and went back in: the installed copy an install could
// not put back (kept_copy, with its note), and, with an update of the mod waiting, the copy a start set aside while one
// went in (updating_folder) or an older ReSkate's start left (old_aside_of). Throws WaitingChangeInUse (`doing`) while one
// cannot go, and the mod stays installed. What went is out of date whether the uninstall goes then or not: the mod's own
// folder is there.
void drop_set_aside_for(const fs::path& mods, const std::string& name, const std::string& doing) {
    // (The lock is taken only when something is set aside, nearly never, so an uninstall goes on as it did otherwise.)
    const auto there = [](const fs::path& path) {
        std::error_code error;
        return fs::exists(path, error) || error;
    };
    const auto queue = pending_root(mods);
    if (!there(queue / from_utf8(name + std::string(old_aside_suffix))) && !there(queue / updating_folder / from_utf8(name)) &&
        !there(kept_note(mods, name)) && !there(old_kept_note(mods, name)))
        return;
    QueueLock lock(mods);
    // (With no update of the mod waiting, a start puts neither of these back, and deletes them.)
    if (update_waits(mods, name)) {
        drop_updating(mods, name, doing);
        drop_old_aside(mods, name, doing);
    }
    if (retire_kept(mods, name, doing)) delete_kept(mods, name);
}

// For commit and the skipped folders' moves, holding the queue's lock: the waiting copy of `name` leaves the queue the
// way a refused one does, whole and before any of it is deleted, so a copy cut short cannot be left to go in at the
// next start. An uninstall of `name` waiting is dropped. A copy of `name` an earlier install could not put back, waiting
// to go back at the next start, waits no longer (retire_kept): in the Mods folder, the copy that was installed; in the
// queue, an update that waited. When any of it cannot be done (a file of the copy is open, the list of mods to uninstall
// cannot be read or changed), it fails with `doing` (WaitingChangeInUse) and what waits is as it was. The list is read
// first, so one that cannot be read stops it before anything changes.
TakenBack take_back_waiting(const fs::path& mods, const std::string& name, const std::string& doing) {
    TakenBack taken;
    auto removals = read_removals(mods, doing);
    try {
        taken.kept_mod = retire_kept(mods, name, doing);
        taken.kept_update = retire_kept(pending_root(mods), name, doing);
    } catch (...) {
        rethrow_adding(put_back_waiting(mods, name, taken));
    }
    if (update_waits(mods, name)) {
        if (const auto code = leave_queue(mods, name, taken.copy)) {
            taken.copy.clear();
            delete_taken(mods, {});
            throw WaitingChangeInUse(doing + ": an update of " + name + " that the game left for the next start is in use (Windows error " +
                                     std::to_string(code) + "). Close anything using its files and try again." + put_back_waiting(mods, name, taken));
        }
    }
    if (std::erase_if(removals, [&](const std::string& other) { return same_mod(other, name); })) {
        try {
            write_removals(mods, removals, doing);
        } catch (...) {
            rethrow_adding(put_back_waiting(mods, name, taken));
        }
        taken.removal = true;
    }
    return taken;
}

// For a change that failed after take_back_waiting, still holding the lock: what it took back waits again, as it did.
// Returns what could not be put back, as sentences to add to that change's message (empty when all of it waits again).
// A copy that cannot be moved back stays in the refused folder, which the next start empties.
std::string put_back_waiting(const fs::path& mods, const std::string& name, const TakenBack& taken) {
    std::string lost;
    if (!taken.copy.empty()) {
        if (!MoveFileExW(taken.copy.c_str(), (pending_root(mods) / from_utf8(name)).c_str(), MOVEFILE_WRITE_THROUGH))
            lost += " The update of " + name + " that waited for the next start could not wait again (Windows error " +
                    std::to_string(GetLastError()) + "), so it is dropped.";
        delete_taken(mods, {});
    }
    if (taken.removal) {
        try {
            const auto doing = "Could not note the uninstall of " + name + " again";
            auto removals = read_removals(mods, doing);
            if (std::none_of(removals.begin(), removals.end(), [&](const std::string& other) { return same_mod(other, name); }))
                removals.push_back(name);
            write_removals(mods, removals, doing);
        } catch (const std::exception&) {
            lost += " The uninstall of " + name + " that waited for the next start could not be noted again: uninstall it again to have it go.";
        }
    }
    if (taken.kept_mod) lost += restore_kept(mods, name);
    if (taken.kept_update) lost += restore_kept(pending_root(mods), name);
    return lost;
}

// For a change made after take_back_waiting: what it took back is deleted.
void finish_taken(const fs::path& mods, const std::string& name, const TakenBack& taken) {
    if (taken.kept_mod) delete_kept(mods, name);
    if (taken.kept_update) delete_kept(pending_root(mods), name);
    delete_taken(mods, taken.copy);   // (last: the queue's folder goes too when that leaves it empty)
}

// The Mods folder whose queue `mods` is: install_later installs into the pending folder itself.
fs::path queue_owner(const fs::path& mods) {
    return lower(utf8(mods.filename().wstring())) == pending_folder ? mods.parent_path() : mods;
}

// At a start, holding the queue's lock: the copies an install set aside in `folder` (replaced_folder, in the Mods folder
// or, for install_later's, in the queue) and could not put back when it failed go back to where they were, unless a
// copy is there again by then. Left there, the mod was missing from Mods, and its waiting update was dropped as if
// it had been uninstalled. One with a copy in its place is out of date: its note comes off first, then it is deleted. One
// with no note is never put back: left from an install that went in, or one whose note could not be written. In the Mods
// folder its message asked the player to move that back, so it is left alone (deleted only when empty); in the queue it goes.
// One with something else in its place (a file of that name) waits: that is the player's, never deleted or moved over.
// What waits for a mod that does not go back now waits with it (`held`, folded to lower case): its update went in over
// nothing and was dropped as if the mod had been uninstalled, and its uninstall was dropped for a mod not there, and the
// mod came back at the start after. False when the folder cannot be read whole: then nothing is known of what it holds.
bool put_back_kept(const fs::path& folder, bool queue, std::vector<std::string>& lines, std::set<std::string>& held) {
    const auto kept = folder / replaced_folder;
    std::error_code error;
    const auto unread = [&] {
        lines.push_back("The changes waiting from the game wait: " + utf8(kept.wstring()) + ", which holds copies an install could not put back, could not be read (" +
                        error.message() + ").");
        return false;
    };
    if (!is_folder(kept, error)) return error ? unread() : true;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(kept, error), end; !error && it != end; it.increment(error)) entries.push_back(it->path());
    if (error) return unread();
    const auto what = [&](const std::string& name) { return queue ? "The update of " + name + " that waited" : name; };
    const auto hold = [&](const std::string& name, const fs::path& where, const std::string& why) {
        held.insert(lower(name));
        lines.push_back(what(name) + ", which an install that failed could not put back, is still in " + utf8(where.wstring()) + " (" + why +
                        "): it goes back at the next start, and what waits for " + name + " waits until then.");
    };
    // Notes an earlier build of this change wrote beside the copies (<name>.put-back, the ending in any case, as
    // move_old_note_aside reads it) go in with the rest first.
    const auto suffix = utf8(old_note_suffix);
    std::set<std::string> unmoved;   // (whose note is still beside it: the copy is left as it is, folded to lower case)
    for (const auto& entry : entries) {
        const auto leaf = utf8(entry.filename().wstring());
        std::error_code entry_error;
        if (!lower(leaf).ends_with(suffix) || !fs::is_regular_file(entry, entry_error)) continue;
        const auto name = leaf.substr(0, leaf.size() - suffix.size());
        if (!mods::valid_mod_name(name)) continue;
        fs::create_directories(kept_notes(folder), entry_error);
        const auto note = kept_note(folder, name);
        if (fs::exists(note, entry_error) ? DeleteFileW(entry.c_str()) : MoveFileExW(entry.c_str(), note.c_str(), MOVEFILE_WRITE_THROUGH)) continue;
        hold(name, kept_copy(folder, name), "its note, " + utf8(entry.wstring()) + ", could not be moved: Windows error " + std::to_string(GetLastError()));
        unmoved.insert(lower(name));
    }
    for (const auto& entry : entries) {
        const auto leaf = entry.filename().wstring();
        if (leaf.starts_with(L'.')) continue;   // (the notes)
        const auto name = utf8(leaf);
        if (unmoved.contains(lower(name))) continue;
        const bool directory = is_folder(entry, error);
        if (error) { hold(name, entry, error.message()); continue; }
        if (!directory) continue;
        const auto note = kept_note(folder, name);
        const bool noted = fs::exists(note, error);
        if (error) { hold(name, entry, error.message()); continue; }
        const auto target = folder / entry.filename();
        const auto there = kind_of(target, error);
        if (error) { hold(name, entry, error.message()); continue; }
        if (there == Kind::folder) {
            // Out of date. Its note comes off before any of it is deleted, so what a delete leaves of it (a file of it open)
            // is never put back. With the note left on, a later start put that back, cut short, once its folder was empty:
            // over the update that had gone in since, or after the mod was uninstalled. While the note cannot come off, the
            // copy stays whole and what waits for the mod waits with it.
            if (const auto code = noted && !DeleteFileW(note.c_str()) ? GetLastError() : ERROR_SUCCESS; code && code != ERROR_FILE_NOT_FOUND) {
                held.insert(lower(name));
                lines.push_back(what(name) + ", which an install that failed could not put back, is out of date, and its note, " + utf8(note.wstring()) +
                                ", could not be deleted (Windows error " + std::to_string(code) + "): what waits for " + name + " waits until it can be.");
                continue;
            }
            fs::remove_all(entry, error);
            continue;
        }
        if (!noted) {
            // Left from an install that went in, or with a note that could not be written. In the queue that is no one's: its
            // message asked for the update to be installed again. In the Mods folder its message asked the player to move it
            // back, so it stays, unless nothing is left in it.
            if (queue) fs::remove_all(entry, error);
            else fs::remove(entry, error);   // (only when empty)
            continue;
        }
        if (!mods::valid_mod_name(name)) {
            continue;
        } else if (there == Kind::other) {
            hold(name, entry, "something that is not a mod's folder, " + utf8(target.wstring()) + ", is where it goes back: move that out of the way");
            continue;
        } else if (const auto code = move_unpacked(entry, target)) {
            hold(name, entry, "Windows error " + std::to_string(code));
            continue;
        } else {
            lines.push_back(what(name) + (queue ? " is put back in the queue" : " is put back") + ": an install that failed could not put it back then.");
        }
        fs::remove(note, error);
    }
    // Notes with no copy left beside them, then the folders when they are empty.
    for (fs::directory_iterator it(kept_notes(folder), error), end; !error && it != end; it.increment(error)) {
        std::error_code entry_error;
        if (!is_folder(kept / it->path().filename(), entry_error) && !entry_error) fs::remove(it->path(), entry_error);
    }
    tidy_kept(folder);
    return true;
}
// At a start, before anything else of the queue is read: the copies older starts left at its top (old_aside_of). One set
// aside at a start that stopped between its two moves (its mod's folder empty, the mod's update still waiting) is the mod,
// never uninstalled: it goes where this build's starts set a copy aside, and goes back as one of those does, before its
// update goes in (apply_pending). That older start deleted it at its next try and moved the update in; put back first,
// the mod is there again should the update not go in. Nothing else is ever moved there: a mod installed under the copy's
// own name ("X.replaced") is another mod, and is left alone. Any other copy is out of date (left from an update that went
// in, or of a mod uninstalled since): it goes, out of the queue whole first, as the next update of its mod would have
// deleted it. What waits for a mod whose copy cannot go back waits with it (`held`). False when the queue cannot be read.
bool sort_old_asides(const fs::path& mods, std::vector<std::string>& lines, std::set<std::string>& held) {
    const auto root = pending_root(mods);
    std::error_code error;
    if (!is_folder(root, error) && !error) return true;
    std::vector<fs::path> found;
    if (!error)
        for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
            std::error_code entry;
            if (!old_aside_of(utf8(it->path().filename().wstring())).empty() && it->is_directory(entry)) found.push_back(it->path());
        }
    if (error) {
        lines.push_back("The changes waiting from the game wait: " + utf8(root.wstring()) + " could not be read (" + error.message() + ").");
        return false;
    }
    for (const auto& copy : found) {
        const auto leaf = utf8(copy.filename().wstring());
        const auto mod = old_aside_of(leaf);
        const auto there = kind_of(mods / from_utf8(mod), error);
        if (error) {
            held.insert(lower(mod));
            lines.push_back("The changes waiting for " + mod + " wait: its folder could not be looked at (" + error.message() + "), so " + utf8(copy.wstring()) +
                            ", which an older ReSkate's start left, is left as it is.");
            continue;
        }
        if (there == Kind::folder || !update_waits(mods, mod)) {
            const auto code = drop_whole(mods, copy, leaf);
            lines.push_back(code ? utf8(copy.wstring()) + ", an out-of-date copy of " + mod + " that an older ReSkate's start left, is in use (Windows error " +
                                       std::to_string(code) + "), and is deleted at a later start."
                                 : "Deleted " + utf8(copy.wstring()) + ", an out-of-date copy of " + mod + " that an older ReSkate's start left.");
            continue;
        }
        // The mod itself, from a start that stopped between its moves: it goes back first, below (its line comes then).
        const auto to = root / updating_folder / from_utf8(mod);
        const bool beside = fs::exists(to, error) || error;
        if (!beside) fs::create_directories(to.parent_path(), error);
        if (!beside && MoveFileExW(copy.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) continue;
        held.insert(lower(mod));
        lines.push_back("The update of " + mod + " waits: " + mod + ", which an older ReSkate set aside at a start that did not finish, is in " + utf8(copy.wstring()) +
                        (beside ? ", and another copy of " + mod + " set aside is in " + utf8(to.wstring()) + ": move the newer of them into the Mods folder as " + mod + "."
                                : ", and could not be moved (Windows error " + std::to_string(GetLastError()) + ")."));
    }
    return true;
}
} // namespace

std::wstring queue_lock_name(const fs::path& mods) {
    // Both processes must come to the same name: the launcher has the Mods folder from the game folder it was given,
    // the game from its own data path, so the path is made whole (links followed, long names) and folded to one case.
    std::error_code error;
    auto whole = fs::absolute(mods, error).lexically_normal();
    if (whole.has_relative_path() && whole.filename().empty()) whole = whole.parent_path();   // (a trailing separator)
    whole = queue_owner(whole);
    auto path = fs::weakly_canonical(whole, error);
    if (error || path.empty()) path = whole;
    auto text = path.wstring();
    while (text.size() > 3 && (text.back() == L'\\' || text.back() == L'/')) text.pop_back();
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    std::uint64_t hash = 14695981039346656037ull;   // FNV-1a, the same in every build of both
    for (const auto unit : text) {
        hash ^= static_cast<std::uint16_t>(unit);
        hash *= 1099511628211ull;
    }
    wchar_t hex[17]{};
    swprintf_s(hex, L"%016llx", static_cast<unsigned long long>(hash));
    return std::wstring(L"Local\\ReSkate-mod-queue-") + hex;
}

std::string install_later(const fs::path& mods, const fs::path& source, const Progress& progress,
                          const std::atomic<bool>& cancel, const InstallOptions& options) {
    const auto queue = pending_root(mods);
    // Unpacked into the queue's staging folder without the lock. The rest is one change holding it: the checks, the
    // waiting uninstall dropped, and the copy put in the queue. Taken twice, with the copy in the queue between, a
    // change that then waited too long failed with its copy left to go in at the next start.
    const auto place = [&](const Staging& staging, const std::string& name) {
        QueueLock lock(mods);
        if (cancel) fail("Install cancelled.");
        // apply_pending drops a waiting copy whose mod is gone, as that mod was uninstalled after the update was put
        // aside, so an update is put aside only for a mod that is installed: here, where the queue is written.
        std::error_code error;
        const auto installed = mods / from_utf8(name);
        if (!fs::is_directory(installed, error)) fail(name + " is not installed, so no update of it can wait for the next start.");
        // The waiting copy goes over the installed one at the next start, so it is held to the same check
        // now, and apply_pending checks it again then.
        refuse_other_package(installed, staging.path(), name, staging.cut());
        const auto doing = "Could not put the update of " + name + " aside for the next start";
        // The queue keeps its own files at its top, beside the waiting copies, under names a mod can have: remove.txt, the
        // list of uninstalls, and the remove.txt.tmp it is written through. A copy of a mod of either name went in where the
        // list goes, and every change of the queue after it failed to read or write the list, whether a list was there yet or
        // not. A copy named <name>.replaced is how an older start set a mod aside, which it never took for an update: one
        // waiting so is not told from one an older ReSkate left (old_aside_of). The game's own updates are Thunderstore
        // packages, whose names have no '.', so none of its own is refused here.
        if (same_mod(name, "remove.txt") || same_mod(name, "remove.txt.tmp") || named_as_old_aside(name))
            fail(doing + ": the folder for waiting changes keeps files of its own under that name, so an update of " + name +
                 " cannot wait there. Close the game and install it from the launcher.");
        // What an earlier start set aside for this mod while an update of it went in, and could not delete, is out of date
        // while the mod is installed. Left there with this update waiting, a start after the mod was uninstalled took it for
        // the mod set aside at a start that did not finish, and put it back (apply_pending). So it goes first, or nothing
        // waits. The same for a copy of it an older ReSkate's start left (drop_old_aside).
        drop_updating(mods, name, doing);
        drop_old_aside(mods, name, doing);
        auto removals = read_removals(mods, doing);
        const bool removal = std::erase_if(removals, [&](const std::string& other) { return same_mod(other, name); }) != 0;
        if (removal) write_removals(mods, removals, doing);
        try {
            commit(queue, staging, name, true, cancel, false);
        } catch (...) {
            TakenBack taken;
            taken.removal = removal;
            rethrow_adding(put_back_waiting(mods, name, taken));
        }
    };
    try {
        return install_into(queue, source, true, progress, cancel, options, place);
    } catch (...) {
        // (A refused copy never reached the queue: only the staging folder held it. The folder goes if that left it empty.
        // The lock is only tried: a change that failed for waiting on it reports that once, and a start removes the folder.)
        try {
            QueueLock lock(mods, 0);
            std::error_code error;
            fs::remove(queue, error);   // (only when empty)
        } catch (...) {}
        throw;
    }
}

void remove_later(const fs::path& mods, const std::string& name) {
    if (!mods::valid_mod_name(name)) fail("\"" + name + "\" is not a mod folder.");
    QueueLock lock(mods);
    const auto doing = "Could not note " + name + " to uninstall";
    auto removals = read_removals(mods, doing);
    if (std::none_of(removals.begin(), removals.end(), [&](const std::string& other) { return same_mod(other, name); })) {
        removals.push_back(name);
        write_removals(mods, removals, doing);
    }
    // The update waiting for it is taken back once the uninstall is noted, leaving the queue whole before it is deleted,
    // as every waiting copy does. One in use stays whole: the start moves it in, then uninstalls the mod.
    if (update_waits(mods, name)) drop_refused(mods, name);
}

Pending pending(const fs::path& mods) noexcept {
    Pending result;
    try {
        std::error_code error;
        for (fs::directory_iterator it(pending_root(mods), error), end; !error && it != end; it.increment(error)) {
            const auto name = utf8(it->path().filename().wstring());
            // (install()'s own staging folder is a dot folder too. A copy an older start set aside is no update: is_update.)
            std::error_code entry;
            if (it->is_directory(entry) && is_update(name)) result.updates.push_back(name);
        }
        result.removals = read_removals(mods);
    } catch (...) {}
    return result;
}

std::vector<std::string> apply_pending(const fs::path& mods) noexcept {
    std::vector<std::string> lines;
    try {
        // (The game is not running at a start, but nothing else changes the queue while this does.)
        QueueLock lock(mods);
        const auto root = pending_root(mods);
        {
            // What was left of copies refused at an earlier start: out of the queue already, so only deleted.
            std::error_code error;
            fs::remove_all(root / refused_folder, error);
        }
        // The copies an older ReSkate's start left go first, as one may be a mod whose update waits (sort_old_asides). Then
        // what an install could not put back when it failed: the waiting copies it set aside, then the mods, so that an update
        // waiting for one goes in over it rather than being dropped for a mod not installed. What waits for one that does
        // not go back now waits with it (`held`); every change waits when a folder of them cannot be read (`hold_all`), as
        // nothing is known then of what goes back.
        std::set<std::string> held;   // mods whose changes wait for what is set aside to go back, folded to lower case
        bool hold_all = !sort_old_asides(mods, lines, held);
        hold_all = !put_back_kept(root, true, lines, held) || hold_all;
        hold_all = !put_back_kept(mods, false, lines, held) || hold_all;
        // What an earlier start set aside (an installed copy, in updating_folder, while its update went in, below) and did
        // not see through. Its update still waiting with the mod's folder empty: that start stopped between its two moves,
        // or could neither move the update in nor put the mod back. What is set aside is the mod, still installed, so it
        // goes back, and its update after it as any other. One that cannot go back keeps its update waiting: both stay
        // whole, and the line says where. So does one whose folder holds something else now (a file of that name), which
        // is the player's and is never moved over. Anything else is left from an update that went in, or of a mod
        // uninstalled since: out of the queue whole, then deleted, never put back.
        const auto updating = root / updating_folder;
        {
            std::error_code error;
            std::vector<fs::path> asides;
            if (is_folder(updating, error))
                for (fs::directory_iterator it(updating, error), end; !error && it != end; it.increment(error)) asides.push_back(it->path());
            if (error) {
                hold_all = true;
                lines.push_back("The changes waiting from the game wait: " + utf8(updating.wstring()) + ", which holds mods an earlier start set aside, could not be read (" +
                                error.message() + ").");
                asides.clear();
            }
            for (const auto& aside : asides) {
                const auto name = utf8(aside.filename().wstring());
                const bool directory = is_folder(aside, error);
                if (error) {
                    held.insert(lower(name));
                    lines.push_back("The changes waiting for " + name + " wait: " + utf8(aside.wstring()) + " could not be looked at (" + error.message() + ").");
                    continue;
                }
                // (A mod whose copy an install set aside could not go back keeps this one too, for the next start.)
                if (!directory || !mods::valid_mod_name(name) || held.contains(lower(name))) continue;
                const auto target = mods / from_utf8(name);
                const auto there = kind_of(target, error);
                if (error) {
                    held.insert(lower(name));
                    lines.push_back("The update of " + name + " waits: its folder could not be looked at (" + error.message() + ").");
                    continue;
                }
                const bool waits = update_waits(mods, name);
                if (waits && there == Kind::other) {
                    held.insert(lower(name));
                    lines.push_back("The update of " + name + " waits: " + name + ", set aside at an earlier start that did not finish, is in " + utf8(aside.wstring()) +
                                    ", and something that is not a mod's folder, " + utf8(target.wstring()) + ", is where it goes back. Move that out of the Mods folder.");
                } else if (waits && there == Kind::none) {
                    if (const auto code = move_unpacked(aside, target)) {
                        held.insert(lower(name));
                        lines.push_back("The update of " + name + " waits: " + name + ", set aside at an earlier start that did not finish, could not be put back (Windows error " +
                                        std::to_string(code) + "). It is in " + utf8(aside.wstring()) + ", and its update in " + utf8((root / from_utf8(name)).wstring()) + ".");
                    } else {
                        lines.push_back("Put back " + name + ": an earlier start set it aside and did not finish its update.");
                    }
                } else if (const auto code = drop_whole(mods, aside, name); code && waits) {
                    held.insert(lower(name));
                    lines.push_back("The update of " + name + " waits: " + utf8(aside.wstring()) + ", left from an earlier start, is in use (Windows error " +
                                    std::to_string(code) + ").");
                }
            }
            fs::remove(updating, error);   // (only when empty)
        }
        const auto updates = hold_all ? std::vector<std::string>() : pending(mods).updates;
        // The uninstalls are read as any change of the queue reads them: a list there that cannot be read waits, unread
        // and unchanged, rather than being taken for none and deleted.
        std::optional<std::vector<std::string>> removals;
        try {
            removals = read_removals(mods, "The uninstalls asked for in game wait");
        } catch (const std::exception& failure) {
            lines.push_back(failure.what());
        }
        for (const auto& name : updates) {
            if (held.contains(lower(name))) continue;
            const auto target = mods / from_utf8(name), copy = root / from_utf8(name);
            const auto aside = updating / from_utf8(name);
            std::error_code error;
            const auto there = kind_of(target, error);
            if (error) {
                lines.push_back("The update of " + name + " waits: its folder could not be looked at (" + error.message() + ").");
                continue;
            }
            if (there == Kind::other) {
                // (Only a mod's folder is replaced, as install() has it: whatever else is there is the player's.)
                lines.push_back("The update of " + name + " waits: something that is not a mod's folder, " + utf8(target.wstring()) +
                                ", is where it goes. Move that out of the Mods folder.");
                continue;
            }
            if (there == Kind::folder) {
                // install_later checked the copy against the package installed when it was put aside, but the
                // folder can hold another package by now: the installed one moved out of Mods and one whose name
                // is cut to the same folder installed in its place. A copy put aside by an older build was never
                // checked. The installed package stays, and the copy is dropped rather than refused again at
                // every start (drop_refused: out of the queue first, then deleted).
                try {
                    refuse_other_package(target, copy, name);
                } catch (const OtherPackageInstalled& other) {
                    const auto kept = drop_refused(mods, name);
                    lines.push_back(kept ? "The update of " + name + " is refused, and its copy waits whole to be refused again at the next start: it is in use (Windows error " +
                                               std::to_string(kept) + "). " + other.what()
                                         : "The update of " + name + " was dropped: " + other.what());
                    continue;
                }
                fs::create_directories(updating, error);
                if (!MoveFileExW(target.c_str(), aside.c_str(), MOVEFILE_WRITE_THROUGH)) {
                    lines.push_back("The update of " + name + " waits: its folder is in use (Windows error " + std::to_string(GetLastError()) + ").");
                    continue;
                }
            } else {
                // The game puts an update aside only for a mod that is installed (install_later), so one whose mod is
                // gone now was uninstalled since: in the launcher, or its folder deleted. Moved in, it put back the mod
                // that was taken out. It is dropped the way a refused one is.
                const auto kept = drop_refused(mods, name);
                lines.push_back(kept ? "The update of " + name + " is dropped, as " + name + " is no longer installed, but its copy is in use (Windows error " +
                                           std::to_string(kept) + ") and waits to be dropped at the next start."
                                     : "The update of " + name + " was dropped: " + name + " is no longer installed.");
                continue;
            }
            if (!MoveFileExW(copy.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
                const auto code = GetLastError();
                if (const auto back = move_unpacked(aside, target)) {
                    held.insert(lower(name));
                    lines.push_back("The update of " + name + " waits: it could not be moved in (Windows error " + std::to_string(code) + "), and " + name +
                                    " could not be put back (Windows error " + std::to_string(back) + "). It is in " + utf8(aside.wstring()) +
                                    ", and goes back at the next start.");
                } else
                    lines.push_back("The update of " + name + " waits: it could not be moved in (Windows error " + std::to_string(code) + ").");
                continue;
            }
            // (Out of the queue whole, then deleted: a copy set aside is put back only with its update still waiting.)
            drop_whole(mods, aside, name);
            lines.push_back("Updated " + name + " (installed in game, waiting for this start).");
        }
        {
            std::error_code error;
            fs::remove(updating, error);   // (only when empty)
        }
        if (removals && !hold_all) {
            std::vector<std::string> kept;
            for (const auto& name : *removals) {
                // (Its folder is empty while the mod is set aside: dropped for that, the uninstall was lost, and the mod came back.)
                if (held.contains(lower(name))) {
                    kept.push_back(name);
                    lines.push_back("Uninstalling " + name + " waits: what is set aside for " + name + " is seen to first (the line about it says why).");
                    continue;
                }
                // (As for an update: only a mod's folder goes. Anything else there is the player's, and the uninstall waits;
                // dropped for that, it was lost, and the mod went back in once its folder did.)
                std::error_code error;
                const auto there = kind_of(mods / from_utf8(name), error);
                if (error) {
                    kept.push_back(name);
                    lines.push_back("Uninstalling " + name + " waits: its folder could not be looked at (" + error.message() + ").");
                    continue;
                }
                if (there == Kind::none) continue;   // (gone already)
                if (there == Kind::other) {
                    kept.push_back(name);
                    lines.push_back("Uninstalling " + name + " waits: something that is not a mod's folder, " + utf8((mods / from_utf8(name)).wstring()) +
                                    ", is where it is. Move that out of the Mods folder.");
                    continue;
                }
                try {
                    recycle(mods / from_utf8(name));
                    lines.push_back("Uninstalled " + name + " (asked for in game).");
                } catch (const std::exception& failure) {
                    kept.push_back(name);
                    lines.push_back("Uninstalling " + name + " waits: " + failure.what());
                }
            }
            try { write_removals(mods, kept, "The uninstalls asked for in game are made"); } catch (const std::exception& failure) { lines.push_back(failure.what()); }
        }
        std::error_code error;
        if (fs::is_empty(root, error)) fs::remove(root, error);
    } catch (const std::exception& failure) {
        lines.push_back(std::string("Mod changes waiting from the game could not be made: ") + failure.what());
    } catch (...) {}
    return lines;
}

} // namespace dingosdk::launcher_mods
