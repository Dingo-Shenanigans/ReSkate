// Small bundle-reference tables laid out as the game's are, for the tests that
// merge them: bundle_ref_table_tests and the merge's own (mod_merge_added_assets_tests).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace ref_table_test {
struct Copy { std::vector<std::byte> bytes, meta; };

inline std::uint64_t lookup_hash(std::string_view name) {
    std::uint64_t value = 0xCBF29CE484222325ULL;
    for (const auto c : name) value = value * 0x100000001B3ULL ^ static_cast<unsigned char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return value;
}
inline void put32(std::vector<std::byte>& data, std::size_t at, std::uint32_t value) { std::memcpy(data.data() + at, &value, 4); }
inline void put64(std::vector<std::byte>& data, std::size_t at, std::uint64_t value) { std::memcpy(data.data() + at, &value, 8); }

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
inline Copy make_table(const std::vector<Preset>& presets) {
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
} // namespace ref_table_test
