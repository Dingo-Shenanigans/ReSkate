#pragma once

#include "thunderstore.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Precomputed lookups and browse cache for the Thunderstore package listing. Rebuilt once when a
// listing arrives (instead of scanning and sorting thousands of packages every UI frame).
namespace dingosdk::launcher_gui {

struct StoreIndex {
    struct Entry {
        std::string folder;
        std::string title_lower;
        std::string owner_lower;
        std::string description_lower;
        bool nsfw{};
    };

    std::uint64_t generation{};
    std::vector<Entry> entries;
    // First package index for each installed folder name / full_name.
    std::map<std::string, std::size_t, std::less<>> by_folder;
    std::map<std::string, std::size_t, std::less<>> by_full_name;
    // Any additional indices whose truncated folder name collided with an earlier package, so
    // updates() stays identical to a full scan even under hypothetical 64-char prefix collisions.
    std::vector<std::size_t> extra_folder_collisions;
    std::vector<std::pair<std::string, int>> category_counts;

    static std::string ascii_lower(std::string_view text) {
        std::string out(text);
        for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return out;
    }

    void rebuild(std::span<const thunderstore::Package> packages) {
        ++generation;
        entries.clear();
        entries.reserve(packages.size());
        by_folder.clear();
        by_full_name.clear();
        extra_folder_collisions.clear();
        category_counts.clear();
        std::map<std::string, std::size_t, std::less<>> category_slot;

        for (std::size_t i = 0; i < packages.size(); ++i) {
            const auto& package = packages[i];
            Entry entry;
            entry.folder = thunderstore::folder_for(package.full_name);
            entry.title_lower = ascii_lower(package.title());
            entry.owner_lower = ascii_lower(package.owner);
            entry.description_lower = package.versions.empty() ? std::string{} : ascii_lower(package.latest().description);
            entry.nsfw = package.nsfw || std::any_of(package.categories.begin(), package.categories.end(),
                [](const std::string& category) { return ascii_lower(category) == "nsfw"; });

            if (!by_folder.try_emplace(entry.folder, i).second)
                extra_folder_collisions.push_back(i);
            by_full_name.try_emplace(package.full_name, i);

            if (!entry.nsfw) {
                for (const auto& category : package.categories) {
                    const auto [it, inserted] = category_slot.try_emplace(category, category_counts.size());
                    if (inserted) category_counts.emplace_back(category, 1);
                    else ++category_counts[it->second].second;
                }
            }
            entries.push_back(std::move(entry));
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
            if (entry.nsfw) continue;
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

} // namespace dingosdk::launcher_gui
