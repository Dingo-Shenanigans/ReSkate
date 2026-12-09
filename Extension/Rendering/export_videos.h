#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The videos the game exports from its replay editor (MP4 or WebM, in its own Videos folder under the local app data
// ReSkate gives it: Extension/Boot/user_data_redirect.h, so a launch with a separate user-data root sees that root's
// videos and never the player's, and the unmodded game's folder is never read), listed for plugins and moved for them
// into a folder the player picks with Windows' folder picker, which ReSkate keeps for each plugin while its files are the
// ones it was picked for (Owner; plugin_video_folders.json in ReSkate's user-data root, beside the plugin approvals). A
// plugin names a video by its
// file's name alone: it never has a path (of its folder it is told the name alone: folder_name), and never reads or
// writes a file of the player's. (reskate.videos)
//
// The file work (free_name on) is in export_videos_files.cpp, apart from the game and its logging, so that the tests
// run it on a folder of their own (plugin_tests.cpp); the rest is export_videos.cpp.
namespace dingosdk::export_videos {
struct Video {
    std::string name; // UTF-8
    std::uint64_t bytes{};
    double written{}; // when it was last written: seconds since 1970
    bool ready{};     // the game has let it go (it is not being written)
};
// The game's videos, newest first, at most 500 (the oldest past that are left out; looked at again at most twice a second).
std::vector<Video> list();
// Whose folder: a plugin, by its id (its folder's name) and the fingerprint of its files as its approval is kept by
// (Extension/Plugins/plugin_approval.h). The folder the player picks is kept with that fingerprint, and is the plugin's
// while its files are the ones it was picked for: another plugin installed later under the same folder name has none until
// the player picks one for it, nor has the plugin once its files change (an update, which the player approves again). In
// developer mode (`follows`), where a plugin's approval follows its files as they change, its folder follows them too.
struct Owner {
    std::string id, fingerprint;
    bool follows{};
};
// A folder kept for a plugin: where the player picked, and the fingerprint of the plugin's files then.
struct Kept {
    std::string folder, fingerprint;
};
// Whether a folder kept is the owner's: picked for these files, or in developer mode for any of a plugin under that name
// (as its approval is). Never while the plugin's fingerprint is not known. Pure (tested).
inline bool owns(const Owner& owner, const Kept& kept) {
    return !owner.fingerprint.empty() && !kept.folder.empty() && (owner.follows || kept.fingerprint == owner.fingerprint);
}
// The folder the player picked for the plugin's videos ("" none): its path, ReSkate's own.
std::string folder(const Owner& owner);
// What the plugin is told of it (reskate.videos.folder): folder_name of that path, "" while there is none.
std::string folder_shown(const Owner& owner);
// A folder's own name, never its path (which names the Windows user, as C:\Users\<name>\... does): "Clips" for
// D:\Videos\Clips, and a drive's root its drive ("D:"). The player's user folder itself (`profile`, C:\Users\<name>;
// picking it is common) is "your user folder", so that its name is not handed over either. What a plugin is told is still
// the name the player gave a folder, which can say something of them (a OneDrive folder's names its organisation), and a
// plugin with web access could send it on: the approval card says so. Pure (tested).
inline std::string folder_name(std::string_view path, std::string_view profile) {
    const auto trimmed = [](std::string_view p) {
        while (p.size() > 1 && (p.back() == '\\' || p.back() == '/')) p.remove_suffix(1);
        return p;
    };
    const auto same = [](std::string_view a, std::string_view b) { // (as Windows compares paths: the case and the slash apart)
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const auto plain = [](char c) { return c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            if (plain(a[i]) != plain(b[i])) return false;
        }
        return true;
    };
    path = trimmed(path);
    if (!profile.empty() && same(path, trimmed(profile))) return "your user folder";
    const auto cut = path.find_last_of("\\/");
    return std::string(cut == std::string_view::npos ? path : path.substr(cut + 1));
}
// Windows' folder picker over the game, on a thread of its own: the folder picked becomes the plugin's. "" when it
// opened, else why not (one picker at a time, every plugin's counted, and a plugin's paced: WindowPace).
std::string pick_folder(const Owner& owner, std::string_view title);
void forget_folder(std::string_view plugin);
// File Explorer on the plugin's folder (the game's Videos folder while it has none). "" when it opened, else why not
// (paced: WindowPace).
std::string open_folder(const Owner& owner);

// How often a plugin opens a window over the game, so that none, buggy or not, buries the game in them: File Explorer
// once every window_pause_ms at most, and its folder picker one at a time and not again until window_pause_ms after the
// last one closed, however long that one was open. Times in milliseconds on any one steady clock. Pure (tested):
// export_videos.cpp keeps one for each plugin, for as long as the game runs (a plugin started again keeps its own).
inline constexpr double window_pause_ms = 5000;
struct WindowPace {
    std::optional<double> explorer_at, picker_closed_at;
    bool picker_open{};
    // Why File Explorer does not open now (empty: it opens, and the pause starts).
    std::string explorer(double now) {
        if (explorer_at && now - *explorer_at < window_pause_ms) return "File Explorer opens once every 5 seconds";
        explorer_at = now;
        return {};
    }
    // Why the folder picker does not open now (empty: it opens, and is open until closed).
    std::string picker(double now) {
        if (picker_open) return "a folder picker is open already";
        if (picker_closed_at && now - *picker_closed_at < window_pause_ms) return "the folder picker opens again 5 seconds after it closed";
        picker_open = true;
        return {};
    }
    void closed(double now) {
        picker_open = false;
        picker_closed_at = now;
    }
};
// One of the game's videos moved into the plugin's folder (a name in it not taken yet), on a thread of its own: on the
// same drive it is renamed; to another drive it is copied to "<name>.part" in the folder, written through to the disk,
// renamed to its name once whole, and only then is the game's file deleted (move_file). A game closed, or the power cut,
// mid-copy therefore leaves a ".part" file and never a partial video under a real name; the next start removes it
// (remove_left_parts) from the plugins' folders. "" when it started, else why not.
std::string move(const Owner& owner, std::string_view name);
// Once as ReSkate starts, on a thread of its own: deletes the ".part" files left by moves that did not finish, in the
// plugins' folders (only names left_part_name accepts). A move started before it is done waits for it, for 30 s at most.
void remove_left_parts();
// Whether a file name is one a move of ReSkate's can leave behind: "<a name the game exports>.part", that is
// skate-YYYY-MM-DD_HH-MM-SS, optionally " (N)" (what a taken name gets), then ".mp4" or ".webm" in any case, then ".part".
// Nothing else, so that a player's other ".part" files are never touched. Pure (tested).
inline bool left_part_name(std::string_view name) {
    const auto ends = [&](std::string_view tail) {
        if (name.size() < tail.size()) return false;
        for (std::size_t i = 0; i < tail.size(); ++i) {
            const char c = name[name.size() - tail.size() + i];
            if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != tail[i]) return false;
        }
        return true;
    };
    if (!ends(".part")) return false;
    name.remove_suffix(5);
    if (ends(".mp4")) name.remove_suffix(4);
    else if (ends(".webm")) name.remove_suffix(5);
    else return false;
    constexpr std::string_view stamp = "skate-0000-00-00_00-00-00"; // 0: a digit
    if (name.size() < stamp.size()) return false;
    for (std::size_t i = 0; i < stamp.size(); ++i)
        if (stamp[i] == '0' ? (name[i] < '0' || name[i] > '9') : name[i] != stamp[i]) return false;
    name.remove_prefix(stamp.size());
    if (name.empty()) return true;
    if (name.size() < 4 || name.substr(0, 2) != " (" || name.back() != ')') return false; // " (N)"
    for (const char c : name.substr(2, name.size() - 3))
        if (c < '0' || c > '9') return false;
    return true;
}
// A name a plugin gave for one of the game's videos: one file's name, with no folder in it, UTF-8 (so that a path is made
// of it without an error), of at most 260 bytes. Pure (tested).
inline bool plain_name(std::string_view name) {
    if (name.empty() || name.size() > 260 || name == "." || name == ".." || name.find_first_of("/\\:*?\"<>|") != std::string_view::npos) return false;
    for (std::size_t at = 0; at < name.size();) {
        const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(name[i]); };
        const unsigned lead = byte(at);
        std::size_t size = 1;
        char32_t c = lead;
        if (lead >= 0xc2 && lead <= 0xdf) { size = 2; c = lead & 0x1f; }
        else if (lead >= 0xe0 && lead <= 0xef) { size = 3; c = lead & 0x0f; }
        else if (lead >= 0xf0 && lead <= 0xf4) { size = 4; c = lead & 0x07; }
        else if (lead >= 0x80 || lead < 0x20) return false;
        if (at + size > name.size()) return false;
        for (std::size_t i = 1; i < size; ++i) {
            if ((byte(at + i) & 0xc0) != 0x80) return false;
            c = c << 6 | (byte(at + i) & 0x3f);
        }
        if ((size == 3 && (c < 0x800 || (c >= 0xd800 && c <= 0xdfff))) || (size == 4 && (c < 0x10000 || c > 0x10ffff))) return false;
        at += size;
    }
    return true;
}
struct Moved {
    // `to`: its name in the folder ("" it is not there); `why`: "" moved, else what went wrong. Both at once: it was copied
    // there, but the game's file could not be deleted, so the game lists it still.
    std::string name, to, why;
};
// How the plugin's moves have ended since it last asked.
std::vector<Moved> moved(std::string_view plugin);
// The plugin stopped: what its moves came to is let go (its folder is kept for when it is back). A move of its still
// under way finishes and adds its result afterwards, for the plugin to read if it is started again.
void forget(std::string_view plugin);

// ---- the file work (export_videos_files.cpp; Windows) ------------------------------------------------------------------
// A name in `folder` not taken yet: "name.mp4", else "name (2).mp4", "name (3).mp4", ... (a name whose ".part" is there is
// taken too: a copy of it may be under way, or left).
std::filesystem::path free_name(const std::filesystem::path& folder, const std::filesystem::path& name);
// The game still has a video while it cannot be opened for reading beside its other readers (the game is writing or
// finishing it): a handle open for writing refuses it, one open for reading does not.
bool let_go(const std::filesystem::path& path);
// `source` moved into `folder` under a name not taken yet (free_name). Blocking: for a thread of its own. On the same
// drive it is renamed, which is atomic: the file is whole under its real name or not there at all. To another drive (or
// when `copy` says so: the tests have one drive) it is copied to "<name>.part" in the folder, that copy is written through
// to the disk (FlushFileBuffers), renamed to its name once whole, and only then is the source deleted: a game closed, or
// the power cut, mid-copy leaves a ".part" file and never a partial video under a real name. Either way a name taken
// meanwhile is tried again with the next free one, and a rename or a delete refused with a sharing violation or "access
// denied" (an antivirus or an indexer has the file open for a moment) is tried again for a second or so. `name` is the
// source's file name.
Moved move_file(const std::filesystem::path& source, const std::filesystem::path& folder, bool copy = false);
// The ".part" files left in `folder` by moves that did not finish, deleted: only names left_part_name accepts, never
// another file of the player's. The names deleted.
std::vector<std::string> remove_left_parts_in(const std::filesystem::path& folder);
}
