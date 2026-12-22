#pragma once
#include "world_layer_catalog.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dingosdk {

// Layers ReSkate keeps switched off and does not offer: the seasons' content on San Vansterdam
// (seasons 5 and 6) and the Isle of Grom (season 5). They keep their rows in the catalog, which
// players and servers share by position, so nothing about a session's layer list changes; the
// game just treats each as "off" whatever is saved or sent for it (local_world_layers.cpp),
// and no menu or console command names it.
inline constexpr std::array<std::string_view, 8> world_layers_kept_off{
    "bam_dtn_season_05_content", "bam_dtn_season_05_inactive", "bam_dtn_season_05_permacontent",
    "bam_dev_seasonal_content_season_06", "bam_dtn_season_06_content", "bam_dtn_season_06_inactive",
    "bam_dtn_season_06_permacontent", "grom_season_05_content"};
inline bool world_layer_kept_off(std::string_view key) noexcept {
    for (const auto kept : world_layers_kept_off)
        if (kept == key) return true;
    return false;
}
// A custom map is the exception: a map that carries a level of its own (a level ported from
// another game build, say) may place its content in one of those layers, an event's decoration
// in the Isle of Grom's season 5 layer for one. While a custom map is the level being played
// (the client tick says so), such a layer is offered like any other and "on" is honoured. It is
// still off until a player or host turns it on, and the game's own maps are as before.
inline std::atomic<bool> world_layers_custom_level{false};
inline bool world_layer_withheld(std::string_view key) noexcept {
    return world_layer_kept_off(key) && !world_layers_custom_level.load(std::memory_order_acquire);
}
// What the custom map being played says its layers are (its manifest row's worldLayers): used
// for a layer the player has left at "default". Set by the client tick, read by the layer poll.
struct WorldLayerMapDefaults {
    std::mutex mutex;
    std::vector<std::pair<std::string, std::string>> choices;
};
inline WorldLayerMapDefaults& world_layer_map_defaults() {
    static WorldLayerMapDefaults defaults;
    return defaults;
}
inline void set_world_layer_map_defaults(const std::vector<std::pair<std::string, std::string>>& choices) {
    auto& defaults = world_layer_map_defaults();
    std::lock_guard lock(defaults.mutex);
    if (defaults.choices != choices) defaults.choices = choices;
}
inline std::string world_layer_map_default(std::string_view key) {
    auto& defaults = world_layer_map_defaults();
    std::lock_guard lock(defaults.mutex);
    for (const auto& [layer, mode] : defaults.choices)
        if (layer == key) return mode;
    return {};
}
// A layer's name as menus show it: its label without the developers' own marks, the words
// DEV and DTN ("DTN Season 04 Content" is "Season 04 Content").
inline std::string world_layer_title(std::string_view label) {
    std::string title;
    for (std::size_t at = 0; at < label.size();) {
        const auto end = std::min(label.find(' ', at), label.size());
        const auto word = label.substr(at, end - at);
        at = end + 1;
        const bool mark = word.size() == 3 && (word[0] == 'D' || word[0] == 'd') &&
            (((word[1] == 'E' || word[1] == 'e') && (word[2] == 'V' || word[2] == 'v')) ||
             ((word[1] == 'T' || word[1] == 't') && (word[2] == 'N' || word[2] == 'n')));
        if (mark || word.empty()) continue;
        if (!title.empty()) title += ' ';
        title += word;
    }
    return title.empty() ? std::string(label) : title;
}

inline constexpr std::array<std::string_view, 3> world_layer_modes{"default", "on", "off"};
// One choice per catalog row (world_layers()), in catalog order.
using WorldLayerChoices = std::vector<std::string>;
inline WorldLayerChoices default_world_layers() { return WorldLayerChoices(world_layers().size(), "default"); }
inline bool valid_world_layer_mode(std::string_view mode) {
    return mode == "default" || mode == "on" || mode == "off";
}
using WorldLayerState = std::vector<std::uint8_t>;
inline WorldLayerState pack_world_layers(const WorldLayerChoices &choices) {
    if (choices.size() != world_layers().size()) throw std::invalid_argument("World layer choices do not match the catalog");
    WorldLayerState result(choices.size());
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (!valid_world_layer_mode(choices[i])) throw std::invalid_argument("Invalid world layer choice");
        result[i] = choices[i] == "on" ? 1 : choices[i] == "off" ? 2 : 0;
    }
    return result;
}
inline WorldLayerChoices unpack_world_layers(const WorldLayerState &state) {
    if (state.size() != world_layers().size()) throw std::invalid_argument("World layer state does not match the catalog");
    WorldLayerChoices result(state.size());
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (state[i] >= world_layer_modes.size()) throw std::invalid_argument("Invalid world layer mode");
        result[i] = world_layer_modes[state[i]];
    }
    return result;
}
struct WorldLayersModel {
    bool available{}, ready{};
    bool controlled_by_host{};
    WorldMap map{WorldMap::none};
    WorldLayerChoices choices{default_world_layers()};
    // A row is supported when the active level exposes the root controller
    // needed to reach it. Standalone custom levels intentionally carry only a
    // subset of their donor's controllers, so map family and row availability
    // cannot be inferred from one canonical retail root alone.
    std::vector<bool> supported = std::vector<bool>(world_layers().size());
    // Observed requested/loaded state, including ancestors. Unknown while the
    // reference is unavailable; never invent a live state from AutoLoad alone.
    std::vector<std::optional<bool>> enabled = std::vector<std::optional<bool>>(world_layers().size());
    std::vector<std::string> status = std::vector<std::string>(world_layers().size());
    std::string feedback;
    // Clear the per-row live state, sized to the catalog.
    void clear_live() {
        supported.assign(world_layers().size(), false);
        enabled.assign(world_layers().size(), std::nullopt);
        status.assign(world_layers().size(), {});
    }
};

// An override is session-only. Repeated rosters must never replace the saved
// local choices with a previous host snapshot, including across map changes.
struct WorldLayerOverride {
    std::optional<WorldLayerChoices> local;
    bool apply(WorldLayersModel &model, bool forced, const WorldLayerChoices &choices) {
        if (forced) {
            if (choices.size() != world_layers().size()) return false;
            for (const auto &choice : choices) if (!valid_world_layer_mode(choice)) return false;
            if (!local) local = model.choices;
            model.choices = choices;
        } else if (local) {
            model.choices = std::move(*local);
            local.reset();
        }
        model.controlled_by_host = forced;
        return true;
    }
};

struct WorldLayerMapSelection {
    WorldMap map{WorldMap::none};
    std::size_t root{world_layer_nodes().size()};
    bool canonical{};
    bool ambiguous{};
};

inline std::size_t world_layer_root_slot(std::size_t slot) noexcept {
    if (slot >= world_layer_nodes().size()) return world_layer_nodes().size();
    while (world_layer_nodes()[slot].parent >= 0)
        slot = static_cast<std::size_t>(world_layer_nodes()[slot].parent);
    return slot;
}

// Select the one map family represented by live SubWorldReference controllers.
// Retail maps expose their generated-catalog anchor. A standalone Studio level
// can deliberately omit that anchor while retaining a smaller, self-contained
// set such as BAM lighting/VFX/core; in that case a stable top-level controller
// is the fallback anchor. Mixed map families are a transition, never a choice.
inline WorldLayerMapSelection select_world_layer_map(
        const std::vector<bool>& present,
        WorldMap fallback_map = WorldMap::none) noexcept {
    WorldLayerMapSelection result;
    // Preserve the native rule: one canonical retail anchor is authoritative,
    // even if a departing world's non-anchor references have not died yet.
    std::size_t native_root = world_layer_nodes().size();
    for (const auto slot : world_map_anchors())
        if (slot < present.size() && present[slot]) {
            if (native_root != world_layer_nodes().size())
                return {WorldMap::none, world_layer_nodes().size(), false, true};
            native_root = slot;
        }
    if (native_root != world_layer_nodes().size())
        return {world_layer_nodes()[native_root].map, native_root, true, false};

    // No native anchor: fallback is authorized only by the active custom-level
    // manifest. Require at least one matching live controller and reject a
    // mixed family rather than guessing during a transition.
    if (fallback_map == WorldMap::none) return {};
    std::size_t fallback = world_layer_nodes().size();
    std::size_t any = world_layer_nodes().size();
    for (std::size_t slot = 0; slot < present.size(); ++slot) {
        if (!present[slot]) continue;
        if (world_layer_nodes()[slot].map != fallback_map)
            return {WorldMap::none, world_layer_nodes().size(), false, true};
        if (any == world_layer_nodes().size()) any = slot;
        if (world_layer_nodes()[slot].parent < 0 && fallback == world_layer_nodes().size())
            fallback = slot;
    }
    if (fallback == world_layer_nodes().size()) fallback = any;
    if (fallback == world_layer_nodes().size()) return {};
    result.map = fallback_map;
    result.root = fallback;
    return result;
}

// A TOD_<n>_<name> layer (or a lighting tier's <tier>_TOD_<n>_<name>): one time of day among its siblings.
inline bool world_layer_time_of_day(std::size_t slot) {
    const auto& bundle = world_layer_nodes()[slot].bundle;
    auto leaf = bundle.substr(bundle.find_last_of('/') + 1);
    for (auto& c : leaf) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    const auto mid = leaf.find("_tod_");
    const auto at = leaf.starts_with("tod_") ? 4 : mid == std::string::npos ? leaf.size() : mid + 5;
    return at < leaf.size() && leaf[at] >= '1' && leaf[at] <= '9';
}

// How a map's time layers' keys end, "<stem>_tod_<n>_<name>": 1 morning to 7 weathernight.
inline constexpr std::array<std::string_view, 7> time_of_day_names{
    "1_morning", "2_noon", "3_afternoon", "4_evening", "5_night", "6_weatherday", "7_weathernight"};
// A map's layers for each time of day (time_of_day_names' order), as positions in world_layers(): its own
// "<map>_tod_<n>_<name>" first, then those of each lighting tier that has all seven ("<map>_<tier>_tod_<n>_<name>",
// the bundle's whole path where two leaves share a name), in the catalog's order. Forcing a time switches them all
// together: a tier left out keeps the level's own time, and San Vansterdam's high one stayed at noon under a forced
// night, lighting everything high over the map by it. All empty when the map has no seven of its own.
inline std::array<std::vector<std::size_t>, 7> time_of_day_layers(WorldMap map) {
    std::array<std::vector<std::size_t>, 7> out;
    if (map == WorldMap::none) return out;
    constexpr auto none = static_cast<std::size_t>(-1);
    std::vector<std::pair<std::string, std::array<std::size_t, 7>>> stems; // (in the order first met)
    std::array<std::string, 7> tails;
    for (std::size_t n = 0; n < tails.size(); ++n) tails[n] = "_tod_" + std::string(time_of_day_names[n]);
    const auto& layers = world_layers();
    for (std::size_t i = 0; i < layers.size(); ++i) {
        if (layers[i].map != map) continue;
        const auto& key = layers[i].key;
        for (std::size_t n = 0; n < tails.size(); ++n) {
            const auto& tail = tails[n];
            if (key.size() <= tail.size() || !key.ends_with(tail)) continue;
            const auto stem = key.substr(0, key.size() - tail.size());
            auto at = std::find_if(stems.begin(), stems.end(), [&](const auto& s) { return s.first == stem; });
            if (at == stems.end()) {
                std::array<std::size_t, 7> empty;
                empty.fill(none);
                stems.emplace_back(stem, empty);
                at = stems.end() - 1;
            }
            if (at->second[n] == none) at->second[n] = i;
        }
    }
    const auto complete = [&](const std::array<std::size_t, 7>& slots) {
        return std::none_of(slots.begin(), slots.end(), [&](std::size_t s) { return s == none; });
    };
    const std::string own(world_map_key(map));
    const auto main = std::find_if(stems.begin(), stems.end(), [&](const auto& s) { return s.first == own; });
    if (main == stems.end() || !complete(main->second)) return out;
    for (std::size_t n = 0; n < out.size(); ++n) out[n].push_back(main->second[n]);
    for (const auto& [stem, slots] : stems)
        if (stem != own && complete(slots))
            for (std::size_t n = 0; n < out.size(); ++n) out[n].push_back(slots[n]);
    return out;
}

// A change of a world layer for a time of day.
struct TimeOfDayChange {
    std::size_t layer{}; // in world_layers()
    const char* mode{};  // "on", "off" or "default"
};
// What forcing time of day `slot` (1 to 7, time_of_day_names' order; 0 the level's own) on `map` sets, in order: the other
// times' layers first, off (or back to the level's own), then this one's on, so two never load together. Each time's
// layers go with it: the map's own, and each lighting tier's where `has(layer)` says this level has it, in use or not, so
// a tier the game takes up later (another quality setting) has the time too. Where the choices are applied, a tier not
// in use is left at the level's own (time_of_day_left_out). Empty when the map has no seven of its own. (The console's
// `tod`, the World page's button, the plugins' world.set_time and a dedicated server's `tod` all set these.)
template <class Has>
std::vector<TimeOfDayChange> time_of_day_changes(WorldMap map, std::size_t slot, Has&& has) {
    std::vector<TimeOfDayChange> out;
    const auto groups = time_of_day_layers(map);
    if (groups.front().empty() || slot > groups.size()) return out;
    const auto add = [&](const std::vector<std::size_t>& group, const char* mode) {
        for (std::size_t k = 0; k < group.size(); ++k)
            if (k == 0 || has(group[k])) out.push_back({group[k], mode});
    };
    for (std::size_t i = 0; i < groups.size(); ++i)
        if (i + 1 != slot) add(groups[i], slot ? "off" : "default");
    if (slot) add(groups[slot - 1], "on");
    return out;
}
// The lighting tiers' time layers left at the level's own where the choices are applied, whatever was chosen for them:
// those of a tier not in use, none of its seven loaded as the level had them before ReSkate changed any
// (`was_loaded(layer)`). The game loads one tier, by its quality setting, and a layer forced on loads its tier with it:
// forced beside the game's, a second tier was loaded. Told from what the level had, not what is loaded now, so a tier
// between two times (the old one gone, the new not yet asked for) is still in use: told from what was loaded when the
// time was picked, it went back to the level's own noon under a forced night. Indexed as world_layers(); `layers` as
// time_of_day_layers gives them.
template <class WasLoaded>
std::vector<bool> time_of_day_left_out(const std::array<std::vector<std::size_t>, 7>& layers, WasLoaded&& was_loaded) {
    std::vector<bool> out(world_layers().size());
    for (std::size_t k = 1; k < layers.front().size(); ++k) {
        bool in_use = false;
        for (const auto& time : layers) in_use = in_use || was_loaded(time[k]);
        if (!in_use)
            for (const auto& time : layers) out[time[k]] = true;
    }
    return out;
}
// The lighting tiers' time layers (each time's past its first in `layers`, as time_of_day_layers gives them), indexed as
// world_layers(). Forced on, one is wanted alone, not the layers it sits under: which tier is loaded stays the game's (by
// its quality setting), and one it changes to during play is not loaded beside the one it left.
inline std::vector<bool> time_of_day_tier_layers(const std::array<std::vector<std::size_t>, 7>& layers) {
    std::vector<bool> out(world_layers().size());
    for (const auto& time : layers)
        for (std::size_t k = 1; k < time.size(); ++k)
            if (time[k] < out.size()) out[time[k]] = true;
    return out;
}
// What each layer of `map` had before ReSkate changed any (`original`, indexed as world_layer_nodes(): loaded or asked
// for), read again at each look from `live(slot)` (its state now, the same; nullopt where it cannot be read). Read while
// it is not known, and while ReSkate does not hold it (`managed`), unless the layer it sits under is one ReSkate holds on
// that the level had off: what is under that one is ReSkate's doing, so the first reading stands (on it, the layer's
// autoload, which loads it on its parent's first tick). Under a layer the level had on, what loads is still the level's
// to choose, ReSkate holding that one or not: a lighting tier the game asks for after the first look (by its quality
// setting, the level still loading) is in use (time_of_day_left_out). Parents are read before their children, as the
// catalog has them.
template <class Live>
void world_layer_baselines(WorldMap map, std::vector<std::optional<bool>>& original, const std::vector<bool>& managed, Live&& live) {
    const auto& nodes = world_layer_nodes();
    for (std::size_t slot = 0; slot < nodes.size() && slot < original.size() && slot < managed.size(); ++slot) {
        if (nodes[slot].map != map) continue;
        const int parent = nodes[slot].parent;
        const auto up = static_cast<std::size_t>(parent);
        const bool parent_held = parent >= 0 && up < managed.size() && managed[up];
        const bool under_ours = parent_held && !original[up].value_or(false);
        if (original[slot] && (managed[slot] || under_ours)) continue;
        if (const std::optional<bool> now = live(slot))
            original[slot] = *now || (!original[slot] && parent_held && nodes[slot].autoload);
    }
}

// A sibling time of day that is to be off but not fully unloaded yet, which `slot` must wait for;
// world_layer_nodes().size() when there is none.
template <class FullyOff>
std::size_t world_layer_old_time_of_day(std::size_t slot, const std::vector<std::optional<bool>>& desired, FullyOff&& fully_off) {
    const auto& nodes = world_layer_nodes();
    if (!world_layer_time_of_day(slot)) return nodes.size();
    for (std::size_t at = 0; at < nodes.size(); ++at)
        if (at != slot && nodes[at].parent == nodes[slot].parent && nodes[at].map == nodes[slot].map &&
            desired[at] == false && world_layer_time_of_day(at) && !fully_off(at))
            return at;
    return nodes.size();
}

inline bool world_layer_supported(
        std::size_t choice,
        const std::vector<bool>& present) noexcept {
    if (choice >= world_layers().size()) return false;
    const auto leaf_root = world_layer_root_slot(world_layers()[choice].leaf);
    const auto switch_root = world_layer_root_slot(world_layers()[choice].switch_slot);
    return leaf_root < present.size() && switch_root < present.size() &&
        present[leaf_root] && present[switch_root];
}
}
