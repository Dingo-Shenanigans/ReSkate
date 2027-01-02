#pragma once
#include "pending_levels.h"
#include "Engine/Vfs/mod_list.h"
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Live mods: applying Mods/ and mods.json while the game runs, so a change
// takes effect at the next level load instead of the next launch.
//
// The engine re-reads the root level, customization, buildkititems and each
// destination's superbundle TOC at every load, and opens an archive only when
// it first reads from it (sharing it with writers). The launch's merge places
// the enabled mods' archives, so for those a live merge only rewrites TOCs and
// appends manifests; a mod enabled since (it was disabled at launch, or was
// installed later) has its archives appended to the patch's own, and a superbundle the game did not
// know at launch is registered with it and listed under its install chunk.
// Globals and items are read once at launch; the merged patch always carries
// its own copy of both, which a live apply hands to the game in memory, so
// maps, loading screens and cosmetics (the ownables system reloads its bundle
// at every level load) change too. It does so at the next level load, once
// nothing of the last level is left (pending_tables.h). The UI and language
// packs still need a restart.
namespace dingosdk::live_mods {
// Re-reads mods.json and starts a merge of the enabled mods on a worker
// thread. Returns what happened to the request; the outcome is logged.
// With reload_level, the level being played is loaded again once the merge
// finishes (see level_manifests), so the change shows straight away; it is not
// when only maps changed, which show up in the level list instead.
std::string apply(bool reload_level = false);
// The client is about to go to the state `next` (Engine/Game/World/client_state.h). Between two levels the game is
// given the tables a live merge kept for it. On the client thread.
void before_level_transition(unsigned next) noexcept;
// What applying the pending changes in `list` will do to the level being
// played, for the overlay's apply button.
enum class ApplyEffect {
    maps_only,         // only maps added or taken away; nothing to reload
    hotload_cosmetics, // only cosmetic mods added; loads live with no reload
    reload_level,      // something the level shows changed (cosmetics, settings)
    leave_level,       // the map being played goes away, so San Van is loaded
};
ApplyEffect preview(const mods::ModList& list);
// The apply button's label for an effect, shared by the overlay and native menu.
inline const char* apply_label(ApplyEffect effect) {
    return effect == ApplyEffect::maps_only         ? "Apply"
         : effect == ApplyEffect::hotload_cosmetics ? "Load live (no reload)"
         : effect == ApplyEffect::leave_level       ? "Apply and go to San Van"
                                                    : "Apply and reload level";
}
// The level being played (its level-manager destination, else the level),
// kept current by the client tick.
void set_current_level(std::string level);
// True while a live merge runs.
bool busy() noexcept;
// Apply a newly installed variant now. Empty on success, otherwise why the merge could not start.
std::string apply_variant(std::string_view owner, std::string_view variant);
// How far it is: steps done of all, and the step in hand ("Merging items from 12 mods").
struct Progress {
    std::size_t done{}, total{};
    std::string step;
};
Progress progress();
// The last live apply's outcome for the overlay, or empty before the first.
std::string status();
// Folder names of the mods in effect now: the launch's, or the last live apply's.
std::vector<std::string> applied_mods();
// True when the launch's merge placed this mod's archives: it was enabled then.
bool placed_at_launch(const std::string& name);
// Whether a mod folder holds maps and nothing else: level bundles and the two files maps
// register themselves in (its layout and globals). Reads the folder; not cached.
bool only_maps(const std::filesystem::path& directory);
// Whether a mod folder holds cosmetic items and nothing else (layout.toc + Win32/items.toc only).
bool only_cosmetics(const std::filesystem::path& directory);
// Records a cosmetic mod that was hot-loaded without running a full merge.
void note_hotloaded(const std::string& folder);
bool is_hotloaded(const std::string& folder);
// The latest apply's reskate-levels.json paths, highest priority first. Read them outside
// the lock and accept the result only if no newer apply has taken its place.
PendingLevels::Snapshot level_manifests();
bool finish_level_manifests(const PendingLevels::Snapshot& read);
// The folder of the mod in effect that registers the level `asset` (any case): the last live
// apply's mods, else the launch's. Empty for a level no mod registers. Any thread.
std::filesystem::path level_mod_directory(std::string_view asset);
// Swaps the in-memory TOC for a superbundle mounted at launch (e.g. "Win32/items").
bool refresh_toc(const std::string& superbundle, const std::filesystem::path& file, std::string& problem);
}
