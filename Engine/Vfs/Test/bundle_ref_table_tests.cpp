// Merges small tables made here, one mod's copy among them unusable, then the
// game's character bundle-reference table with a cosmetic mod's copy of it.
// Arguments for the second: <Skate folder> <cosmetic mod folder> [<another
// cosmetic mod folder>]; skipped when either of the first two is missing.
#include "Engine/Vfs/mod_merge_internal.h"
#include "Engine/Resource/bundle_ref_table.h"
#include "Engine/Resource/cas_codec.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace fb = dingosdk::frostbite;
using namespace dingosdk::mods::detail;
using dingosdk::ascii_lower;

namespace {
int failures = 0;
void check(bool condition, const char* what) {
    if (!condition) { std::cerr << "FAILED: " << what << "\n"; ++failures; }
}
struct Copy { std::vector<std::byte> bytes, meta; };
Copy read_table(const CasStore& store, const fs::path& root, const fs::path& base_root, const fs::path& game_root) {
    const auto toc = fb::read_toc(read_file(root / L"Win32" / L"items.toc"));
    for (const auto& bundle : toc.bundles) {
        if (ascii_lower(bundle.name) != "win32/characters/customization/configs/cas_main_sharedbundle") continue;
        const auto listing = list_bundle(store, root, base_root, bundle, game_root);
        if (!listing) break;
        for (std::size_t i = 0; i < listing->manifest.resources.size(); ++i) {
            const auto& resource = listing->manifest.resources[i];
            if (ascii_lower(resource.name) != "characters/customization/configs/cas_main_bundlereftable") continue;
            const auto& file = listing->files.at(listing->first + listing->manifest.ebx.size() + i);
            return {fb::decode_cas(store.read(file.location.patch ? root : base_root, file.location, file.offset, file.size),
                                   {game_root}),
                    resource.resourceMeta};
        }
    }
    throw std::runtime_error("no cas_main_bundlereftable in " + root.string());
}

std::uint64_t lookup_hash(std::string_view name) {
    std::uint64_t value = 0xCBF29CE484222325ULL;
    for (const auto c : name) value = value * 0x100000001B3ULL ^ static_cast<unsigned char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return value;
}
void put32(std::vector<std::byte>& data, std::size_t at, std::uint32_t value) { std::memcpy(data.data() + at, &value, 4); }
void put64(std::vector<std::byte>& data, std::size_t at, std::uint64_t value) { std::memcpy(data.data() + at, &value, 8); }

struct Preset {
    std::string path;
    std::uint32_t bundle{};
    // Its lookups name the descriptor's text, four bytes in, instead of the
    // descriptor: a mistake seen in a mod's table, which no reader can follow.
    bool misplaced{};
};
// A table laid out as the game's are (bundle_ref_table.cpp): the header, the
// path descriptors, four bundles (the first a sentinel), a full and a leaf
// lookup for each preset sorted by hash, and the five relocations.
Copy make_table(const std::vector<Preset>& presets) {
    constexpr std::uint32_t none = 0xFFFFFFFFU, bundle_count = 4;
    std::vector<std::byte> pool;
    const auto describe = [&](std::string_view text, bool misplaced) {
        const auto at = pool.size();
        pool.resize(at + ((4 + text.size() + 15) & ~std::size_t{15}));
        put32(pool, at, none);
        std::memcpy(pool.data() + at + 4, text.data(), text.size());
        return static_cast<std::uint32_t>(at + (misplaced ? 4 : 0)) | 0x800000U | static_cast<std::uint32_t>(text.size()) << 24;
    };
    const auto bundle = describe("win32/characters/customization/presets", false);
    struct Row { std::uint64_t hash{}; std::uint32_t bundle{}, token{}; };
    std::vector<Row> rows;
    for (const auto& preset : presets) {
        const auto token = describe(preset.path, preset.misplaced);
        rows.push_back({lookup_hash(preset.path), preset.bundle, token});
        rows.push_back({lookup_hash(preset.path.substr(preset.path.rfind('/') + 1)), preset.bundle, token});
    }
    std::ranges::sort(rows, {}, &Row::hash);
    const std::size_t bundles = 128 + pool.size(), lookups = bundles + bundle_count * 8, payload = lookups + rows.size() * 16;
    Copy table{std::vector<std::byte>(payload + 20), std::vector<std::byte>(16)};
    put64(table.bytes, 0, 128);
    put64(table.bytes, 8, lookups);
    put64(table.bytes, 16, 128);
    put64(table.bytes, 24, bundles);
    put64(table.bytes, 32, 128);
    put32(table.bytes, 72, static_cast<std::uint32_t>(rows.size()));
    put32(table.bytes, 76, bundle_count);
    put32(table.bytes, 92, 1);
    std::ranges::copy(pool, table.bytes.begin() + 128);
    put32(table.bytes, bundles, none);
    for (std::uint32_t index = 1; index < bundle_count; ++index) put32(table.bytes, bundles + index * 8, bundle);
    for (std::size_t index = 0; index < rows.size(); ++index) {
        put64(table.bytes, lookups + index * 16, rows[index].hash);
        put32(table.bytes, lookups + index * 16 + 8, rows[index].bundle);
        put32(table.bytes, lookups + index * 16 + 12, rows[index].token);
    }
    for (std::uint32_t index = 0; index < 5; ++index) put32(table.bytes, payload + index * 4, index * 8);
    put32(table.meta, 0, static_cast<std::uint32_t>(payload));
    put32(table.meta, 4, 20);
    return table;
}

// One mod's copy that cannot be read, or that moves one of the game's presets,
// is left out on its own: the other mods' presets are still added, wherever the
// bad copy is among them. (It used to fail the whole merge, so the merge kept
// the highest mod's copy and every other cosmetic mod lost to it.)
void a_bad_copy_is_left_out_alone() {
    const Preset game{"cust_tops/game_ap", 1};
    const auto base = make_table({game});
    const auto first = make_table({game, {"mod_a/cust_tops/1_ap", 2}});
    const auto second = make_table({game, {"mod_b/cust_tops/2_ap", 3}});
    const auto both = make_table({game, {"mod_a/cust_tops/1_ap", 2}, {"mod_b/cust_tops/2_ap", 3}});
    const auto unreadable = make_table({game, {"mod_c/cust_tops/3_ap", 1, true}});
    const auto moved = make_table({{game.path, 2}, {"mod_d/cust_tops/4_ap", 1}});
    const fb::bundle_ref::Table base_table{base.bytes, base.meta}, both_table{both.bytes, both.meta};
    for (const auto* bad : {&unreadable, &moved})
        for (std::size_t place = 0; place < 3; ++place) {
            std::vector<fb::bundle_ref::Table> edits{{first.bytes, first.meta}, {second.bytes, second.meta}};
            edits.insert(edits.begin() + static_cast<std::ptrdiff_t>(place), fb::bundle_ref::Table{bad->bytes, bad->meta});
            try {
                const auto merged = fb::bundle_ref::merge(base_table, edits);
                check(merged.added == 2, "the other copies' presets are added beside a bad one");
                check(merged.refused.size() == 1 && merged.refused.front().edit == place &&
                          !merged.refused.front().why.empty(),
                      "the bad copy is the one left out, with the reason");
                const fb::bundle_ref::Table result{merged.resource, merged.resourceMeta};
                const auto again = fb::bundle_ref::merge(result, std::span(&both_table, 1));
                check(!again.added && again.refused.empty(), "the merged table reads back with both mods' presets");
            } catch (const std::exception& error) {
                std::cerr << "FAILED: one bad copy failed the merge of the others: " << error.what() << "\n";
                ++failures;
            }
        }
}
} // namespace

int main(int argc, char** argv) {
    a_bad_copy_is_left_out_alone();
    if (failures) return 1;
    if (argc < 3 || !fs::exists(argv[1]) || !fs::exists(fs::path(argv[2]) / L"Win32" / L"items.toc")) {
        std::cout << "No game or cosmetic mod given; skipped.\n";
        return 0;
    }
    try {
        const fs::path game_root = argv[1], mod = argv[2], base_root = game_root / L"Data";
        const auto layout = dingosdk::vfs::read_layout(mod / L"layout.toc");
        const CasStore store(base_root, fs::temp_directory_path() / L"reskate-bundle-ref-test", layout.root);
        const auto base = read_table(store, base_root, base_root, game_root);
        const auto copy = read_table(store, mod, base_root, game_root);
        const fb::bundle_ref::Table base_table{base.bytes, base.meta}, mod_table{copy.bytes, copy.meta};
        const auto once = fb::bundle_ref::merge(base_table, std::span(&mod_table, 1));
        check(once.added > 0, "the mod's presets are added");
        const std::array twice_tables{mod_table, mod_table};
        const auto twice = fb::bundle_ref::merge(base_table, twice_tables);
        check(twice.added == once.added && !twice.conflicts, "the same preset from two mods is added once");
        const fb::bundle_ref::Table merged{once.resource, once.resourceMeta};
        const auto again = fb::bundle_ref::merge(merged, std::span(&mod_table, 1));
        check(again.added == 0, "the merged table already holds every preset");
        std::cout << "base " << base.bytes.size() << " bytes, mod " << copy.bytes.size() << " bytes, merged "
                  << once.resource.size() << " bytes; " << once.added << " preset(s) added.\n";
        if (argc > 3 && fs::exists(fs::path(argv[3]) / L"Win32" / L"items.toc")) {
            // Mods number their presets alike (cust_tops/1_ap, cust_bottoms/1_ap), so two
            // mods can share leaf names. Every preset of both still has to go in.
            const auto other = read_table(store, argv[3], base_root, game_root);
            const fb::bundle_ref::Table other_table{other.bytes, other.meta};
            const auto alone = fb::bundle_ref::merge(base_table, std::span(&other_table, 1));
            const std::array both_tables{mod_table, other_table}, reversed_tables{other_table, mod_table};
            const auto both = fb::bundle_ref::merge(base_table, both_tables);
            const auto reversed = fb::bundle_ref::merge(base_table, reversed_tables);
            check(both.added >= std::max(once.added, alone.added) && both.added <= once.added + alone.added,
                  "two mods' presets are all added");
            check(reversed.added == both.added && reversed.shadowed.size() == both.shadowed.size(),
                  "the order of the mods changes which preset keeps a shared leaf name, not what is added");
            for (const auto& clash : both.shadowed)
                check(clash.edit == 1 && !clash.path.empty() && !clash.holder.empty() && clash.path != clash.holder,
                      "a shared leaf name is reported with the preset that holds it");
            std::cout << "two mods: " << both.added << " preset(s) added, " << both.shadowed.size()
                      << " under their full path only.\n";
        }
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << "\n";
        return 1;
    }
    return failures ? 1 : 0;
}
