#pragma once

#include "thunderstore.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Precomputed lookups and browse cache for the Thunderstore package listing. Built on the listing
// worker thread when a listing arrives (instead of stalling the UI thread or scanning and sorting
// thousands of packages every frame).
namespace dingosdk::launcher_gui {

inline std::string ascii_lower_copy(std::string_view text) {
    std::string out(text);
    for (char& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return out;
}

inline bool package_is_nsfw(const thunderstore::Package& package) {
    return package.nsfw || std::any_of(package.categories.begin(), package.categories.end(),
        [](const std::string& category) { return ascii_lower_copy(category) == "nsfw"; });
}

// True when `candidate` should supersede an earlier `existing` listing entry sharing the same
// full_name: non-NSFW beats NSFW (so a hidden duplicate never shadows a visible package), then
// non-deprecated beats deprecated (so a deprecated newer entry never hides an active release),
// then newer version, then later entry.
inline bool supersedes_duplicate_package(const thunderstore::Package& candidate,
                                         const thunderstore::Package& existing) {
    const bool cand_nsfw = package_is_nsfw(candidate);
    const bool cur_nsfw = package_is_nsfw(existing);
    if (cand_nsfw != cur_nsfw) return !cand_nsfw;
    if (candidate.deprecated != existing.deprecated) return !candidate.deprecated;
    const auto cand_ver = candidate.versions.empty() ? std::string_view{} : std::string_view(candidate.latest().number);
    const auto cur_ver = existing.versions.empty() ? std::string_view{} : std::string_view(existing.latest().number);
    return thunderstore::compare_versions(cand_ver, cur_ver) >= 0;
}

// Collapses duplicate full_name entries consistently so the visible row, overview popup, download
// size, and installer always agree on the exact same package.
inline void deduplicate_listing(std::vector<thunderstore::Package>& packages) {
    std::vector<thunderstore::Package> deduped;
    deduped.reserve(packages.size());
    std::map<std::string, std::size_t, std::less<>> slot_by_name;
    for (auto& pkg : packages) {
        const auto [it, inserted] = slot_by_name.try_emplace(pkg.full_name, deduped.size());
        if (inserted) {
            deduped.push_back(std::move(pkg));
        } else if (supersedes_duplicate_package(pkg, deduped[it->second])) {
            deduped[it->second] = std::move(pkg);
        }
    }
    packages = std::move(deduped);
}

struct StoreIndex {
    struct Entry {
        std::string folder;
        std::string title_lower;
        std::string owner_lower;
        std::string description_lower;
        bool nsfw{};
        bool shadowed{};   // superseded by another entry with the same full_name
    };

    std::uint64_t generation{};
    std::vector<Entry> entries;
    // Winning package index for each installed folder name / full_name.
    std::map<std::string, std::size_t, std::less<>> by_folder;
    std::map<std::string, std::size_t, std::less<>> by_full_name;
    // Any additional non-shadowed indices whose truncated folder name collided with an earlier
    // package, so updates() stays identical to a full scan under 64-char prefix collisions.
    std::vector<std::size_t> extra_folder_collisions;
    std::vector<std::pair<std::string, int>> category_counts;

    static std::string ascii_lower(std::string_view text) { return ascii_lower_copy(text); }

    void rebuild(std::span<const thunderstore::Package> packages, std::uint64_t explicit_generation = 0) {
        generation = explicit_generation ? explicit_generation : (generation + 1);
        entries.clear();
        entries.reserve(packages.size());
        by_folder.clear();
        by_full_name.clear();
        extra_folder_collisions.clear();
        category_counts.clear();

        // First pass: resolve duplicate full_name entries so visible_indices(), by_full_name,
        // by_folder, and category_counts all agree even if caller passed an undeduplicated span.
        for (std::size_t i = 0; i < packages.size(); ++i) {
            const auto& package = packages[i];
            Entry entry;
            entry.folder = thunderstore::folder_for(package.full_name);
            entry.title_lower = ascii_lower(package.title());
            entry.owner_lower = ascii_lower(package.owner);
            entry.description_lower = package.versions.empty() ? std::string{} : ascii_lower(package.latest().description);
            entry.nsfw = package_is_nsfw(package);

            const auto [it, inserted] = by_full_name.try_emplace(package.full_name, i);
            if (!inserted) {
                if (supersedes_duplicate_package(package, packages[it->second])) {
                    entries[it->second].shadowed = true;
                    it->second = i;
                } else {
                    entry.shadowed = true;
                }
            }
            entries.push_back(std::move(entry));
        }

        // Second pass: index non-shadowed entries for folder lookups, updates(), and categories.
        std::map<std::string, std::size_t, std::less<>> category_slot;
        for (std::size_t i = 0; i < packages.size(); ++i) {
            const auto& entry = entries[i];
            if (entry.shadowed) continue;
            if (!by_folder.try_emplace(entry.folder, i).second)
                extra_folder_collisions.push_back(i);
            if (!entry.nsfw) {
                for (const auto& category : packages[i].categories) {
                    const auto [it, inserted] = category_slot.try_emplace(category, category_counts.size());
                    if (inserted) category_counts.emplace_back(category, 1);
                    else ++category_counts[it->second].second;
                }
            }
        }
    }

    const thunderstore::Package* find_by_folder(std::span<const thunderstore::Package> packages,
                                                std::string_view folder) const noexcept {
        const auto found = by_folder.find(folder);
        if (found == by_folder.end() || found->second >= packages.size()) return nullptr;
        return &packages[found->second];
    }

    const thunderstore::Package* find_by_full_name(std::span<const thunderstore::Package> packages,
                                                   std::string_view full_name) const noexcept {
        const auto found = by_full_name.find(full_name);
        if (found == by_full_name.end() || found->second >= packages.size()) return nullptr;
        return &packages[found->second];
    }

    std::vector<const thunderstore::Package*> updates(std::span<const thunderstore::Package> packages,
                                                      const thunderstore::Installed& installed) const {
        std::vector<std::size_t> matched;
        matched.reserve(installed.size());
        const auto check = [&](std::size_t index, const std::string& installed_version) {
            if (index >= packages.size() || installed_version.empty()) return;
            const auto& package = packages[index];
            if (!package.versions.empty() && thunderstore::compare_versions(package.latest().number, installed_version) > 0)
                matched.push_back(index);
        };
        for (const auto& [folder, version] : installed) {
            if (version.empty()) continue;
            if (const auto found = by_folder.find(folder); found != by_folder.end())
                check(found->second, version);
        }
        for (const std::size_t index : extra_folder_collisions) {
            if (index >= entries.size()) continue;
            if (const auto found = installed.find(entries[index].folder); found != installed.end())
                check(index, found->second);
        }
        std::sort(matched.begin(), matched.end());
        std::vector<const thunderstore::Package*> result;
        result.reserve(matched.size());
        for (const std::size_t index : matched) result.push_back(&packages[index]);
        return result;
    }

    std::vector<std::size_t> visible_indices(std::span<const thunderstore::Package> packages,
                                             const thunderstore::Installed& installed,
                                             const thunderstore::CategoryFilter& categories,
                                             std::string_view search, int sort) const {
        const auto query = ascii_lower(search);
        const auto count = std::min(packages.size(), entries.size());
        std::vector<std::size_t> result;
        result.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& package = packages[i];
            const auto& entry = entries[i];
            if (entry.shadowed || entry.nsfw) continue;
            if (package.deprecated && !installed.contains(entry.folder)) continue;
            if (!thunderstore::shown_by(package, categories)) continue;
            if (!query.empty() &&
                entry.title_lower.find(query) == std::string::npos &&
                entry.owner_lower.find(query) == std::string::npos &&
                entry.description_lower.find(query) == std::string::npos)
                continue;
            result.push_back(i);
        }
        const auto order = [&](std::size_t ai, std::size_t bi) {
            const auto& a = packages[ai];
            const auto& b = packages[bi];
            if (a.pinned != b.pinned) return a.pinned;
            switch (sort) {
            case 1: if (a.downloads != b.downloads) return a.downloads > b.downloads; break;
            case 2: if (a.date_created != b.date_created) return a.date_created > b.date_created; break;
            case 3: if (a.rating != b.rating) return a.rating > b.rating; break;
            case 4: break;
            default: if (a.date_updated != b.date_updated) return a.date_updated > b.date_updated; break;
            }
            return entries[ai].title_lower < entries[bi].title_lower;
        };
        std::stable_sort(result.begin(), result.end(), order);
        return result;
    }
};

// Memoises visible_indices() across frames until the listing, search, sort, categories, or
// installed set actually changes.
struct StoreBrowseCache {
    bool valid{};
    std::uint64_t generation{};
    std::string search;
    int sort{};
    std::vector<std::string> only;
    std::vector<std::string> hidden;
    std::vector<std::string> installed_folders;
    std::vector<std::size_t> indices;

    void invalidate() noexcept {
        valid = false;
        indices.clear();
    }

    const std::vector<std::size_t>& resolve(const StoreIndex& index,
                                            std::span<const thunderstore::Package> packages,
                                            const thunderstore::Installed& installed,
                                            const thunderstore::CategoryFilter& categories,
                                            std::string_view search_text, int sort_mode) {
        bool installed_same = valid && installed.size() == installed_folders.size();
        if (installed_same) {
            std::size_t at = 0;
            for (const auto& [folder, version] : installed) {
                (void)version;
                if (installed_folders[at++] != folder) { installed_same = false; break; }
            }
        }
        if (valid && installed_same && generation == index.generation && sort == sort_mode &&
            search == search_text && only == categories.only && hidden == categories.hidden)
            return indices;

        valid = true;
        generation = index.generation;
        search.assign(search_text);
        sort = sort_mode;
        only = categories.only;
        hidden = categories.hidden;
        installed_folders.clear();
        installed_folders.reserve(installed.size());
        for (const auto& [folder, version] : installed) {
            (void)version;
            installed_folders.push_back(folder);
        }
        indices = index.visible_indices(packages, installed, categories, search_text, sort_mode);
        return indices;
    }
};

// Complete Thunderstore listing payload prepared on the worker thread so collect_listing() only
// swaps pointers on the UI thread.
struct StoreSnapshot {
    std::vector<thunderstore::Package> packages;
    StoreIndex index;
    std::map<std::string, std::vector<std::string>, std::less<>> categories_by_folder;

    static StoreSnapshot build(std::vector<thunderstore::Package> raw_packages, std::uint64_t generation = 1) {
        StoreSnapshot snap;
        deduplicate_listing(raw_packages);
        snap.packages = std::move(raw_packages);
        snap.index.rebuild(snap.packages, generation);
        for (std::size_t i = 0; i < snap.packages.size(); ++i)
            snap.categories_by_folder[snap.index.entries[i].folder] = snap.packages[i].categories;
        return snap;
    }
};

// Applies a completed worker listing handover onto the UI state. On error, retains the previous
// successful packages, index, category map, and generation untouched.
inline void apply_store_listing(StoreSnapshot&& incoming, std::string&& incoming_error,
                                std::vector<thunderstore::Package>& packages, StoreIndex& index,
                                StoreBrowseCache& browse_cache,
                                std::map<std::string, std::vector<std::string>, std::less<>>& categories_by_folder,
                                std::uint64_t& listing_generation, bool& loaded, std::string& error) {
    if (incoming_error.empty()) {
        packages = std::move(incoming.packages);
        index = std::move(incoming.index);
        index.generation = ++listing_generation;
        browse_cache.invalidate();
        loaded = true;
        categories_by_folder = std::move(incoming.categories_by_folder);
        error.clear();
    } else {
        error = std::move(incoming_error);
    }
}

} // namespace dingosdk::launcher_gui
