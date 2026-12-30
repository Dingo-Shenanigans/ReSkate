#include "Launcher/store_index.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace ts = dingosdk::thunderstore;
using dingosdk::launcher_gui::StoreBrowseCache;
using dingosdk::launcher_gui::StoreIndex;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

ts::Package make_package(std::string owner, std::string name, std::string version,
                         std::vector<std::string> categories = {"Mods"},
                         std::uint64_t downloads = 10, int rating = 1,
                         std::string updated = "2026-12-01T00:00:00Z",
                         std::string description = "A skate mod") {
    ts::Package pkg;
    pkg.owner = std::move(owner);
    pkg.name = std::move(name);
    pkg.full_name = pkg.owner + "-" + pkg.name;
    pkg.categories = std::move(categories);
    pkg.downloads = downloads;
    pkg.rating = rating;
    pkg.date_created = updated;
    pkg.date_updated = std::move(updated);
    ts::Version latest;
    latest.number = std::move(version);
    latest.full_name = pkg.full_name + "-" + latest.number;
    latest.description = std::move(description);
    pkg.versions.push_back(std::move(latest));
    return pkg;
}

void lookups_and_categories_match_listing() {
    auto alpha = make_package("TeamA", "Cool_Deck", "2.0.0", {"Mods", "Decks"}, 500, 10, "2026-12-02T00:00:00Z", "Street deck");
    auto beta = make_package("TeamB", "Park_Pack", "1.2.0", {"Mods", "Maps"}, 100, 5, "2026-12-05T00:00:00Z", "Custom park");
    auto hidden_nsfw = make_package("TeamC", "Bad_Flag", "1.0.0", {"Mods", "Secret"}, 999, 99);
    hidden_nsfw.nsfw = true;
    auto cat_nsfw = make_package("TeamD", "Bad_Cat", "1.0.0", {"NSFW", "OnlyHere"}, 999, 99);

    std::vector<ts::Package> packages{alpha, beta, hidden_nsfw, cat_nsfw};
    StoreIndex index;
    index.rebuild(packages);

    expect(index.find_by_folder(packages, "TeamA-Cool_Deck") == &packages[0], "find_by_folder locates TeamA-Cool_Deck");
    expect(index.find_by_full_name(packages, "TeamB-Park_Pack") == &packages[1], "find_by_full_name locates TeamB-Park_Pack");
    expect(index.find_by_folder(packages, "Missing-Mod") == nullptr, "missing folder returns null");

    // NSFW packages must not contribute categories.
    int mods_count = 0, decks_count = 0, maps_count = 0;
    for (const auto& [name, count] : index.category_counts) {
        expect(name != "Secret" && name != "NSFW" && name != "OnlyHere", "NSFW package leaked into category counts");
        if (name == "Mods") mods_count = count;
        if (name == "Decks") decks_count = count;
        if (name == "Maps") maps_count = count;
    }
    expect(mods_count == 2 && decks_count == 1 && maps_count == 1, "category counts should match non-NSFW packages");
}

void updates_preserve_listing_order_and_versions() {
    // Include a hypothetical 64-character folder collision to verify extra_folder_collisions.
    const std::string long_owner(40, 'A');
    const std::string long_name_1 = std::string(24, 'B') + "_one";
    const std::string long_name_2 = std::string(24, 'B') + "_two";
    auto first = make_package("Alpha", "ModA", "1.5.0");
    auto second = make_package(long_owner, long_name_1, "2.0.0");
    auto third = make_package(long_owner, long_name_2, "3.0.0");
    auto up_to_date = make_package("Beta", "ModB", "1.0.0");

    std::vector<ts::Package> packages{first, second, third, up_to_date};
    StoreIndex index;
    index.rebuild(packages);

    ts::Installed installed{
        {"Alpha-ModA", "1.0.0"},
        {ts::folder_for(second.full_name), "1.9.0"},
        {"Beta-ModB", "1.0.0"},
        {"Unknown-Mod", "0.1.0"},
    };
    const auto pending = index.updates(packages, installed);
    expect(pending.size() == 3, "expected three pending updates including collided truncated folder");
    expect(pending[0] == &packages[0] && pending[1] == &packages[1] && pending[2] == &packages[2],
        "updates must preserve original listing order");
}

void visible_filtering_sorting_and_cache_invalidation() {
    auto pinned = make_package("PinOwner", "Zed_Pin", "1.0.0", {"Mods"}, 5, 1, "2026-11-01T00:00:00Z", "Pinned helper");
    pinned.pinned = true;
    auto popular = make_package("PopOwner", "Alpha_Mod", "1.0.0", {"Mods", "Decks"}, 5000, 10, "2026-12-01T00:00:00Z", "Popular deck");
    auto newer = make_package("NewOwner", "Beta_Park", "1.0.0", {"Mods", "Maps"}, 50, 20, "2026-12-10T00:00:00Z", "Fresh skatepark");
    auto deprecated = make_package("OldOwner", "Legacy_Mod", "1.0.0", {"Mods"}, 9999, 50, "2026-12-12T00:00:00Z", "Old");
    deprecated.deprecated = true;

    std::vector<ts::Package> packages{popular, newer, pinned, deprecated};
    StoreIndex index;
    index.rebuild(packages);
    StoreBrowseCache cache;
    ts::Installed installed;
    ts::CategoryFilter none;

    // Default sort (0 = date_updated), pinned first, deprecated hidden when not installed.
    const auto& initial = cache.resolve(index, packages, installed, none, "", 0);
    expect(initial.size() == 3 && initial[0] == 2 && initial[1] == 1 && initial[2] == 0,
        "pinned comes first, then newest updated, with uninstalled deprecated hidden");

    // Repeated call with identical inputs hits cache.
    const auto* cached_data = initial.data();
    const auto& repeated = cache.resolve(index, packages, installed, none, "", 0);
    expect(repeated.data() == cached_data && repeated.size() == 3, "identical query should reuse cached vector");

    // Installing the deprecated package invalidates the cache and makes it visible.
    installed["OldOwner-Legacy_Mod"] = "1.0.0";
    const auto& with_deprecated = cache.resolve(index, packages, installed, none, "", 0);
    expect(with_deprecated.size() == 4 && with_deprecated[1] == 3,
        "installing a deprecated package should invalidate cache and show it");

    // Changing sort mode to downloads (1) re-sorts.
    const auto& by_downloads = cache.resolve(index, packages, installed, none, "", 1);
    expect(by_downloads[0] == 2 && by_downloads[1] == 3 && by_downloads[2] == 0 && by_downloads[3] == 1,
        "sort by downloads keeps pinned first then descending downloads");

    // Search filters by description/owner/title case-insensitively.
    const auto& searched = cache.resolve(index, packages, installed, none, "SKATEPARK", 0);
    expect(searched.size() == 1 && searched[0] == 1, "search matches description case-insensitively");

    // Category filter narrows results.
    ts::CategoryFilter decks_only{{"Decks"}, {}};
    const auto& decks = cache.resolve(index, packages, installed, decks_only, "", 0);
    expect(decks.size() == 1 && decks[0] == 0, "category filter narrows to Decks");
}

// Checklist #5 & #6: Replacing a listing invalidates cached queries even with same count/search/sort/installed,
// and a smaller or empty replacement listing cannot leave an out-of-range row index behind.
void listing_replacement_invalidates_cache_and_handles_shrink_or_empty() {
    using dingosdk::launcher_gui::StoreSnapshot;
    using dingosdk::launcher_gui::apply_store_listing;

    auto pkg_a = make_package("Team", "Alpha", "1.0.0", {"Mods"}, 10, 1, "2026-12-01T00:00:00Z");
    auto pkg_b = make_package("Team", "Beta", "1.0.0", {"Mods"}, 20, 2, "2026-12-02T00:00:00Z");

    std::vector<ts::Package> packages;
    StoreIndex index;
    StoreBrowseCache cache;
    std::map<std::string, std::vector<std::string>, std::less<>> cats_by_folder;
    std::uint64_t listing_gen = 0;
    bool loaded = false;
    std::string error;
    ts::Installed installed;
    ts::CategoryFilter none;

    // 1. Initial listing [A, B], search for "Beta" -> returns index 1 (Beta).
    apply_store_listing(StoreSnapshot::build({pkg_a, pkg_b}), {},
                        packages, index, cache, cats_by_folder, listing_gen, loaded, error);
    const auto& first = cache.resolve(index, packages, installed, none, "Beta", 0);
    expect(first.size() == 1 && first[0] == 1 && packages[first[0]].full_name == "Team-Beta",
        "initial search finds Beta at index 1");

    // 2. Replace with [B, A] (same package count, same search/sort/installed, worker built fresh StoreIndex).
    apply_store_listing(StoreSnapshot::build({pkg_b, pkg_a}), {},
                        packages, index, cache, cats_by_folder, listing_gen, loaded, error);
    expect(index.generation == 2, "worker-built replacement listing receives monotonic generation");
    const auto& swapped = cache.resolve(index, packages, installed, none, "Beta", 0);
    expect(swapped.size() == 1 && swapped[0] == 0 && packages[swapped[0]].full_name == "Team-Beta",
        "replacing listing [A, B] -> [B, A] invalidates cache and resolves Beta at index 0");

    // 3. Replace with smaller listing [B] (would be OOB if stale index 1 survived).
    apply_store_listing(StoreSnapshot::build({pkg_b}), {},
                        packages, index, cache, cats_by_folder, listing_gen, loaded, error);
    const auto& smaller = cache.resolve(index, packages, installed, none, "Beta", 0);
    expect(smaller.size() == 1 && smaller[0] == 0 && smaller[0] < packages.size(),
        "smaller replacement listing leaves no out-of-range index");

    // 4. Replace with empty listing {}.
    apply_store_listing(StoreSnapshot::build({}), {},
                        packages, index, cache, cats_by_folder, listing_gen, loaded, error);
    const auto& empty = cache.resolve(index, packages, installed, none, "Beta", 0);
    expect(empty.empty(), "empty replacement listing yields empty browse results");
}

// Checklist #7: Duplicate full names cannot substitute a hidden or different version for the selected package.
void duplicate_full_names_stay_consistent_across_row_overview_and_install() {
    using dingosdk::launcher_gui::StoreSnapshot;

    auto hidden_v1 = make_package("Team", "Deck", "1.0.0", {"Mods", "NSFW"}, 5, 1, "2026-12-01T00:00:00Z");
    hidden_v1.nsfw = true;
    auto visible_v2 = make_package("Team", "Deck", "2.0.0", {"Mods", "Decks"}, 50, 5, "2026-12-05T00:00:00Z");
    visible_v2.nsfw = false;

    // Case A: Direct StoreIndex::rebuild on an undeduplicated listing.
    {
        std::vector<ts::Package> raw{hidden_v1, visible_v2};
        StoreIndex index;
        index.rebuild(raw);
        ts::Installed installed;
        ts::CategoryFilter none;
        const auto rows = index.visible_indices(raw, installed, none, "", 0);
        expect(rows.size() == 1 && raw[rows[0]].latest().number == "2.0.0",
            "visible_indices shows non-NSFW 2.0.0 row");
        const auto* by_name = index.find_by_full_name(raw, "Team-Deck");
        const auto* by_folder = index.find_by_folder(raw, "Team-Deck");
        expect(by_name && !by_name->nsfw && by_name->latest().number == "2.0.0",
            "find_by_full_name agrees with visible row (2.0.0, not hidden 1.0.0 NSFW)");
        expect(by_folder == by_name, "find_by_folder agrees with find_by_full_name");
    }

    // Case B: Worker-built StoreSnapshot::build deduplicates consistently.
    {
        auto snap = StoreSnapshot::build({hidden_v1, visible_v2});
        expect(snap.packages.size() == 1 && !snap.packages[0].nsfw && snap.packages[0].latest().number == "2.0.0",
            "StoreSnapshot::build collapses duplicate full_name onto visible 2.0.0 package");
        const auto* by_name = snap.index.find_by_full_name(snap.packages, "Team-Deck");
        expect(by_name == &snap.packages[0], "deduplicated overview/install lookup matches visible row");
        expect(snap.categories_by_folder.contains("Team-Deck") && snap.categories_by_folder["Team-Deck"].size() == 2,
            "categories_by_folder reflects the winning 2.0.0 entry");
    }

    // Case C: A newer deprecated duplicate must not hide an active entry in either listing order.
    {
        auto active_v1 = make_package("Team", "Deck", "1.0.0", {"Mods", "Decks"}, 20, 2, "2026-12-01T00:00:00Z");
        active_v1.deprecated = false;
        auto deprecated_v2 = make_package("Team", "Deck", "2.0.0", {"Mods", "Decks"}, 40, 4, "2026-12-05T00:00:00Z");
        deprecated_v2.deprecated = true;

        ts::Installed installed;
        ts::CategoryFilter none;
        for (const auto& order : {std::vector<ts::Package>{active_v1, deprecated_v2},
                                  std::vector<ts::Package>{deprecated_v2, active_v1}}) {
            auto snap = StoreSnapshot::build(order);
            expect(snap.packages.size() == 1 && !snap.packages[0].deprecated &&
                       snap.packages[0].latest().number == "1.0.0",
                   "non-deprecated 1.0.0 beats deprecated 2.0.0 regardless of listing order");
            const auto rows = snap.index.visible_indices(snap.packages, installed, none, "", 0);
            expect(rows.size() == 1 && snap.packages[rows[0]].latest().number == "1.0.0",
                   "non-deprecated 1.0.0 remains visible when a newer duplicate is deprecated");
        }
    }
}

// Checklist #8: A failed refresh retains a consistent previous listing, index, and category map.
void failed_refresh_retains_consistent_previous_listing() {
    using dingosdk::launcher_gui::StoreSnapshot;
    using dingosdk::launcher_gui::apply_store_listing;

    auto pkg_a = make_package("Team", "Alpha", "1.0.0", {"Mods", "Decks"});
    std::vector<ts::Package> packages;
    StoreIndex index;
    StoreBrowseCache cache;
    std::map<std::string, std::vector<std::string>, std::less<>> cats_by_folder;
    std::uint64_t listing_gen = 0;
    bool loaded = false;
    std::string error;

    apply_store_listing(StoreSnapshot::build({pkg_a}), {},
                        packages, index, cache, cats_by_folder, listing_gen, loaded, error);
    expect(loaded && error.empty() && packages.size() == 1 && listing_gen == 1,
        "initial listing loaded cleanly");

    // Failed refresh delivers an empty StoreSnapshot + error string.
    apply_store_listing(StoreSnapshot{}, "network timeout",
                        packages, index, cache, cats_by_folder, listing_gen, loaded, error);
    expect(loaded && error == "network timeout", "failed refresh records error while staying loaded");
    expect(packages.size() == 1 && packages[0].full_name == "Team-Alpha",
        "failed refresh retains previous packages");
    expect(index.generation == 1 && index.find_by_full_name(packages, "Team-Alpha") == &packages[0],
        "failed refresh retains consistent previous index");
    expect(cats_by_folder.contains("Team-Alpha") && cats_by_folder["Team-Alpha"].size() == 2,
        "failed refresh retains consistent previous categories_by_folder");
}

} // namespace

int main() {
    try {
        lookups_and_categories_match_listing();
        updates_preserve_listing_order_and_versions();
        visible_filtering_sorting_and_cache_invalidation();
        listing_replacement_invalidates_cache_and_handles_shrink_or_empty();
        duplicate_full_names_stay_consistent_across_row_overview_and_install();
        failed_refresh_retains_consistent_previous_listing();
        std::cout << "Launcher store index tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
