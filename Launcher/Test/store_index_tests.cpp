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

} // namespace

int main() {
    try {
        lookups_and_categories_match_listing();
        updates_preserve_listing_order_and_versions();
        visible_filtering_sorting_and_cache_invalidation();
        std::cout << "Launcher store index tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
