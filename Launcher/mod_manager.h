#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace dingosdk::mods {
struct Catalog;
struct ModList;
}

// The launcher's side of the Mods folder: installing mods from a .zip or a
// folder, and removing them. Order and enabled state live in mods.json
// (Engine/Vfs/mod_list.h), which the runtime reads when the game starts.
namespace dingosdk::launcher_mods {

// The Mods folder the game will read: <game>/ModData/Default/Mods when the
// game is started with that data path (a ModData folder exists), else <game>/Mods.
std::filesystem::path mods_root(const std::filesystem::path& game_directory);

// Thrown when a mod with the same folder name is already installed and the
// caller did not ask to replace it.
struct AlreadyInstalled : std::runtime_error {
    explicit AlreadyInstalled(std::string folder)
        : std::runtime_error("A mod named \"" + folder + "\" is already installed."), name(std::move(folder)) {}
    std::string name;
};

// Thrown when the folder a package goes into holds another package. Folder names are cut to 64
// characters (mods::maximum_mod_name), so two Thunderstore packages whose names start alike are given
// the same folder (thunderstore::folder_for). Nothing is replaced: the installed package stays as it was.
// An update put aside for the next start is checked when it is put aside (install_later) and again at that
// start (apply_pending), where it is deleted rather than thrown.
struct OtherPackageInstalled : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Thrown when a mod going into its folder would take back a change of it that the game left for its next
// start (install_later, remove_later), and that change cannot be taken back: a file of the waiting copy is
// open, so the copy cannot leave the queue, the list of mods to uninstall cannot be read or changed (or is
// over 1 MiB, longer than any list written here), or a copy an earlier install could not put back, noted to go
// back at the next start, cannot be called off.
// Nothing was changed. Its own kind, so the in-game Mod Manager shows it as it is rather than putting the
// update aside too, which would have to change the same queue that is in use.
struct WaitingChangeInUse : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// Thrown when a change gives up waiting for the queue's lock (queue_lock_name): the game or the launcher held it past
// the limit. Nothing was changed. A WaitingChangeInUse, so the in-game Mod Manager does not put the update aside instead,
// and an uninstall there is not noted for the next start instead: either would wait for the same lock again, as long.
struct QueueBusy : WaitingChangeInUse {
    using WaitingChangeInUse::WaitingChangeInUse;
};

using Progress = std::function<void(float fraction)>;

struct InstallOptions {
    // Install under this folder name instead of one taken from the source
    // (Thunderstore packages: Namespace-Name).
    std::string folder;
    // Written into manifest.json as "author" when it names none (Thunderstore
    // manifests have no author; the team is the author).
    std::string author;
    // Refuse a source with nothing the game loads, unless its manifest.json
    // lists dependencies (a mod pack).
    bool require_content{};
};

// Installs `source` (a .zip, or a folder) as Mods/<name> and returns <name>, which never ends in '.' or ' ' (Windows
// drops those from a folder's name), cut to 64 characters or not.
// The mod is the shallowest folder holding layout.toc, reskate-levels.json,
// reskate-plugin.json or parks/<map>.park.json, else the shallowest holding manifest.json or
// reskate-mod.json. Thunderstore's manifest.json, icon.png, README.md and
// CHANGELOG.md at the top of a package are copied in when the mod sits one
// folder deeper. A top-level mod takes the archive's name without a trailing
// version ("Team-Map-1.0.0.zip" installs as Team-Map). With `replace`, an
// installed mod of the same name is deleted for good once the new copy is in, unless its folder
// name is cut to the limit and its manifest.json names another package (OtherPackageInstalled). A file
// (not a folder) of that name is never replaced.
// The install is what was asked for last, so it takes back an update or uninstall of the mod that the
// game left waiting for its next start (install_later, remove_later); one that cannot be taken back fails it
// (WaitingChangeInUse). Throws a user-facing message; a failed or cancelled install leaves the Mods folder,
// and what waits, as it was. A cancel that comes while the install waits for the queue's lock still stops it.
// Should the installed copy, set aside in Mods/.reskate-replaced, not go back into its folder, it stays there
// and the next start puts it back (apply_pending), unless a copy of the mod goes in before that start: an install
// or a skipped folder's move calls it off. Should what it took back fail to wait again, the message says so.
std::string install(const std::filesystem::path& mods_root, const std::filesystem::path& source, bool replace,
                    const Progress& progress, const std::atomic<bool>& cancel, const InstallOptions& options = {});

// Moves Mods/<name> to the Recycle Bin. Throws a user-facing message. What is set aside for the mod that a start
// would put back once its folder is empty is deleted first: a copy an install could not put back (noted to go back),
// and, with an update of it waiting for the next start, the copy a start set aside while an update went in, or an older
// ReSkate's start left in that queue (<name>.replaced). While one cannot be, the uninstall is refused
// (WaitingChangeInUse): left, it came back as the mod.
void remove(const std::filesystem::path& mods_root, const std::string& name);
// The same for several, in one shell operation: the Recycle Bin takes about a third less time for
// forty folders that way than asked for each (2.2 s against 1.5 s, measured 2026-11-14). Stops at
// the first that will not go, or is no mod folder here: returns the ones that went, in the order
// given, and `failure` says why it stopped (empty when all went), as remove() would have. Does not throw for those.
std::vector<std::string> remove_many(const std::filesystem::path& mods_root, const std::vector<std::string>& names, std::string& failure);

// A folder in the Mods folder holding a mod the game passes by without a word. mods::scan_mods
// lists only a folder whose name it takes (mods::valid_mod_name) and that holds a file of its own
// or a parks folder, so a name with an accent, "&" or "(1)" in it, a name over 64 characters, or a
// mod unpacked into a folder of its own (Mods/Pack/Pack/layout.toc) is never seen. One unpacked
// with a package's files at its top (Mods/Pack/manifest.json beside Mods/Pack/Pack/layout.toc) is
// listed, but the game finds nothing there to load.
struct SkippedFolder {
    std::string folder;   // its name in the Mods folder (UTF-8)
    std::string reason;   // why the game does not load it, for the player: "its name has "&", and ..."
    std::string name;     // the folder fix_skipped moves the mod to
    bool copy{};          // a folder of that name is in Mods already: this is most likely a second copy
    // For a copy, the versions the two copies' manifest.json give (empty when one has none), and
    // whether this one's is the newer: then replace_with_skipped is the way out, not remove_skipped.
    std::string version, installed_version;
    bool newer{};
};
// The folders in `list`'s Mods folder (mods::scan_mods) that it does not list, or lists with
// nothing at their top for the game to load, and that hold game content (layout.toc,
// reskate-levels.json, reskate-plugin.json or parks/<map>.park.json) within three folders of their
// top: where install() would find a mod in them. ReSkate's own folders (a leading '.'), links, and
// folders with nothing the game loads (a tool's saved data) are left out. By folder name. Never throws.
std::vector<SkippedFolder> skipped_folders(const mods::ModList& list) noexcept;
// Same as skipped_folders(list), checking `cancelled` between directory entries so background scans
// can abort promptly without holding handles open.
std::vector<SkippedFolder> skipped_folders(const mods::ModList& list, const std::function<bool()>& cancelled) noexcept;
// Moves a skipped folder's mod to Mods/<name>, where the game loads it: the folder renamed, or the
// mod's own folder moved out of it, with Thunderstore's package files from the top as install()
// takes them. Nothing is copied or deleted: a folder left holding only empty folders is removed,
// one holding anything else stays (when the mod takes its name, as "<folder> (rest)"). Returns the
// new name. Throws a user-facing message, or AlreadyInstalled when a folder of that name is in Mods.
// Like install(), it is what was asked for last, so it takes back a change of <name> that the game left
// waiting for its next start (WaitingChangeInUse when that cannot be done, before anything moved). The folders
// are read holding the queue's lock, and the page calls this as the player clicks, so while the game or the
// launcher is changing what waits, it says so at once rather than waiting.
std::string fix_skipped(const std::filesystem::path& mods_root, const std::string& folder);
// For a skipped folder that is a second copy (SkippedFolder::copy): moves the installed copy to the
// Recycle Bin, where it can be restored, and this one's mod to Mods/<name> as fix_skipped does, taking
// back what waits for <name> the same way. `offered` is the row the player chose from (skipped_folders):
// should the folder or the installed copy no longer be what it showed (another install went in since, say),
// nothing is moved and the message asks to look at the list again. Returns the name. Throws a user-facing message.
std::string replace_with_skipped(const std::filesystem::path& mods_root, const SkippedFolder& offered);
// Moves a skipped folder to the Recycle Bin, where it can be restored: a second copy of a mod that
// is installed. Throws a user-facing message.
void remove_skipped(const std::filesystem::path& mods_root, const std::string& folder);

// Which mods a mod pack brought in: the dependencies a Thunderstore install of it downloaded that
// were not installed before (theirs too), kept by the launcher in Mods/brought-in.json, pack folder
// to dependency folders. A mod the player had already is never in it.
inline constexpr char brought_in_file[] = "brought-in.json";
std::vector<std::string> brought_in(const std::filesystem::path& mods_root, const std::string& pack);
// Adds to `pack`'s list. Throws a user-facing message when the file cannot be written.
void record_brought_in(const std::filesystem::path& mods_root, const std::string& pack,
    const std::vector<std::string>& dependencies);
// Drops the lists of mods that are gone; nothing when there were none.
void forget_brought_in(const std::filesystem::path& mods_root, const std::vector<std::string>& removed);

// The installed mods a pack brought in that nothing else needs, to offer with its uninstall: what
// the mods in `removing` brought in (brought_in), without the ones `removing` already has and without
// any that a mod staying installed (the rest of `installed`) lists as a dependency in its
// manifest.json ("Namespace-Name-1.2.3" is the folder Namespace-Name), or that one's dependencies in
// turn. In `installed`'s order. A pack installed before this was kept brought nothing in.
std::vector<std::string> orphaned_dependencies(const std::filesystem::path& mods_root,
    const std::vector<std::string>& removing, const std::vector<std::string>& installed);

// Changes the game cannot make while it runs, because it holds the mod's files open (an update or
// uninstall of a mod it has loaded), wait in Mods/.reskate-pending until the next start: the new
// copy of a mod as a folder there, and the mods to uninstall in its remove.txt, a folder name a
// line. apply_pending makes them; the launcher calls it before each launch's merge.
inline constexpr char pending_folder[] = ".reskate-pending";
// The game and the launcher both change what waits, and the launcher's Mods page works while the game
// runs, so every change of the queue (install_later, remove_later, an install or a skipped folder's move
// taking back what waits, apply_pending) holds a mutex both processes take. This is its name, the same for
// a Mods folder however its path is spelt (case, links, its pending folder given instead), and another for
// another Mods folder. A change that waits for it over 30 s fails with a user-facing message (QueueBusy).
std::wstring queue_lock_name(const std::filesystem::path& mods_root);
// Installs `source` as install() does, into the pending folder, and returns the mod's name. Only for a
// mod that is installed: the game puts an update aside when it holds the mod's files, and apply_pending
// drops a waiting copy whose mod is gone, so one for a mod not installed is refused here and does not
// wait. A removal waiting for the same mod is dropped: the update is what was asked for last. A copy
// that would replace another package (OtherPackageInstalled) is refused and does not wait; apply_pending
// checks again at the start, as the folder can hold another package by then. Unpacked without the queue's
// lock; the checks, the removal dropped and the copy put in the queue are one change holding it, so one that
// fails or is cancelled leaves what waits as it was. A copy of the mod that an earlier start set aside and could
// not delete is deleted first; while it cannot be, the update is refused (WaitingChangeInUse). A mod named as the
// queue's own files (remove.txt, remove.txt.tmp) or as an older start's copy of a mod (<name>.replaced, which no
// start ever took for an update) cannot wait there: its update is refused, and goes in from the launcher.
std::string install_later(const std::filesystem::path& mods_root, const std::filesystem::path& source,
                          const Progress& progress, const std::atomic<bool>& cancel, const InstallOptions& options = {});
// Marks Mods/<name> to be uninstalled at the next start, dropping an update waiting for it. Waiting
// changes name a mod in any case, as the Mods folder does. Throws a user-facing message.
void remove_later(const std::filesystem::path& mods_root, const std::string& name);
struct Pending {
    std::vector<std::string> updates, removals;
};
// What waits. A missing or unreadable folder is nothing; never throws.
Pending pending(const std::filesystem::path& mods_root) noexcept;
// Moves each waiting copy into place (the old copy deleted for good, as an update's is) and moves
// each mod to remove to the Recycle Bin. What could not be done stays for the next try, except a
// copy whose folder now holds another package (OtherPackageInstalled): the installed package is left
// as it was and the copy moved out of the queue, then deleted (kept whole, and refused again, only if
// it cannot be moved). A copy whose mod is no longer installed (uninstalled after the update was put aside)
// is dropped the same way. First it puts back what an earlier start or install set aside and could not
// put back: a start stopped between taking the installed copy out and moving its update in leaves the mod
// set aside, not uninstalled; one it cannot put back keeps its update and its uninstall waiting, all kept whole.
// An older ReSkate's start set that copy aside as <name>.replaced at the top of the queue: one found there with the
// mod's folder empty and its update waiting is put back first the same way, and any other is out of date and deleted.
// Only a mod's folder is replaced, put back into or uninstalled: a file where one goes is the player's, and what waits
// for it waits.
// Never throws; returns what happened, a line each, for the log.
std::vector<std::string> apply_pending(const std::filesystem::path& mods_root) noexcept;

// What the mods give the game's data, as one line: each mod that ships a layout, in load order, with
// its folder name and its files' fingerprint (Engine/Vfs/mod_list.h mod_fingerprint), then the
// variants in play. A mod that only holds a plugin, or loose files the game does not draw with, is not
// in it. When it changes between launches, the launcher empties the game's shader cache: shaders built
// for the last set of mods, kept and reused, were found to break the picture after many changes.
struct DataMod {
    std::string name;
    std::filesystem::path directory;
};
std::string game_data_signature(const std::vector<DataMod>& mods, const std::map<std::string, std::string, std::less<>>& variants);
// The same for a loaded catalog. Board shapes are all in the game whichever of them the player's board has,
// so which one it is changes nothing the shaders were built from.
std::string game_data_signature(const mods::Catalog& catalog);
// The game's own shader cache, kept apart from the normal game's (Extension/Boot/user_data_redirect.cpp):
// %LOCALAPPDATA%\ReSkate\Game\Skate\cache. Not the shader_cache folder the game ships with.
std::filesystem::path game_shader_cache();
// Removes everything in `folder`, never the folder itself. What could not be removed, a line each.
std::vector<std::string> empty_folder(const std::filesystem::path& folder);


} // namespace dingosdk::launcher_mods
