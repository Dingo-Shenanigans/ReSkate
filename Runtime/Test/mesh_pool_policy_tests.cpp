// Whose memory is really the PC's RAM, what a custom map's meshes get, and what they get once the last map has gone
// (mesh_pool_policy.h), with the numbers Linux's driver and DXVK give for a Steam Deck and for cards of their own memory,
// and those of an 8 GB card's logs.
#include "Runtime/mesh_detail.h"
#include "Runtime/mesh_pool_policy.h"
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace dingosdk::mesh_pool_policy;
using dingosdk::mesh_detail::Detail, dingosdk::mesh_detail::lowered_text;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

constexpr std::uint64_t mb = 1ull << 20, gb = 1ull << 30;
constexpr std::uint32_t amd = 0x1002, nvidia = 0x10de, intel = 0x8086;

// As the driver splits what such a GPU may use (two thirds, in whole pages of 4 KB, and the rest), and DXVK hands it on.
CardFacts split(std::uint32_t device, std::uint64_t total) {
    const auto as_dxvk = [](std::uint64_t size) { return size && !(size & 0xffffffffull) ? size - 32 * mb : size; };
    const auto own = (total * 2 / 3 + 4095) / 4096 * 4096;
    return {amd, device, as_dxvk(own), as_dxvk(total - own)};
}

void whose_memory_it_is() {
    // A Deck: 1 GB set aside for the GPU, and what Linux lets it use of the rest.
    check(linux_shares_ram(split(0x163f, 1024 * mb + 8128 * mb)), "a Steam Deck");
    check(linux_shares_ram(split(0x1435, 1024 * mb + 7400 * mb)), "a Steam Deck OLED");
    check(linux_shares_ram({amd, 0x163f, 9152 * mb, 9152 * mb}), "a Deck by its number, however its memory is shown");
    // Other GPUs inside AMD processors, by the split alone, for any amount.
    for (std::uint64_t total = 2 * gb; total <= 48 * gb; total += 97 * mb)
        check(linux_shares_ram(split(0x15bf, total)), "another handheld or a laptop");
    for (const auto total : {6 * gb, 12 * gb, 24 * gb}) check(linux_shares_ram(split(0x15bf, total)), "sizes DXVK takes 32 MB off");
    // Cards with memory of their own, in a PC with 8 to 64 GB of RAM (Linux lets a card use half of what it sees of it).
    for (const auto own : {4080 * mb, 6128 * mb, 8176 * mb, 12272 * mb, 16368 * mb, 24560 * mb})
        for (const auto seen : {7880 * mb, 15900 * mb, 31900 * mb, 64200 * mb})
            check(!linux_shares_ram({amd, 0x7480, own, seen / 2}), "an AMD card of its own memory");
    check(!linux_shares_ram({nvidia, 0x2684, 8 * gb, 4 * gb}), "only AMD's is shown so");
    check(!linux_shares_ram({intel, 0x46a6, 8 * gb, 4 * gb}), "nor Intel's");
    check(!linux_shares_ram({amd, 0x15bf, 512 * mb, 7950 * mb}), "as Windows shows one: known by the game's device (integrated)");
    check(!linux_shares_ram({amd, 0x15bf, 0, 0}) && !linux_shares_ram({}), "nothing known");
    // Linux shows a little less RAM than the PC has.
    check(little_ram(14848 * mb) && little_ram(7 * gb) && little_ram(16 * gb), "16 GB and less is little");
    check(!little_ram(23 * gb) && !little_ram(31 * gb), "24 GB and more is not");
}

void what_a_map_gets() {
    const auto in_mb = [](std::uint64_t meshes, bool limited) { return map_kb(meshes * mb, limited) / 1024; };
    // The maps of pull request 402, by what it says they got on a Mac with 16 GB.
    check(in_mb(515, true) == 777 || in_mb(515, true) == 778, "DHS");
    check(in_mb(1277, true) == 1158 || in_mb(1277, true) == 1159, "Skate 3 Improved");
    check(in_mb(2040, true) == 1280, "Skate 2 Improved: the limit");
    // The same on a card of its own memory, as before.
    check(in_mb(1277, false) == 2435 || in_mb(1277, false) == 2436, "Skate 3 Improved");
    check(in_mb(2040, false) == 3580 && in_mb(6758, false) == 3584, "the most the engine holds");
    for (const bool limited : {false, true}) {
        check(map_kb(0, limited) == stock_kb, "never under the game's own");
        for (std::uint64_t meshes = 0; meshes < 8 * gb; meshes += 37 * mb) {
            const auto kb = map_kb(meshes, limited);
            check(kb >= stock_kb && kb <= (limited ? most_shared_kb : most_kb), "within its bounds");
            check(kb <= map_kb(meshes + mb, limited) && map_kb(meshes, true) <= map_kb(meshes, false), "more meshes, more room");
        }
    }
}

// Integrated graphics under Windows, by what RAM and page file have left instead of by the RAM that is free.
void on_integrated_graphics() {
    const auto in_mb = [](std::uint64_t meshes, std::uint32_t pool_kb, std::uint64_t free, std::uint64_t left) {
        return integrated_kb(meshes * mb, pool_kb, static_cast<std::uint32_t>(free * 1024), left * mb) / 1024;
    };
    constexpr std::uint32_t skate_3 = 1158;   // what a limited card gets for that map
    // A laptop with 16 GB: its GPU may use some 7.4 GB (the game has 4.4 of it, so half of the rest is 1.7), 6 GB are left.
    check(in_mb(1277, stock_kb, 1700, 6144) == skate_3, "Skate 3 Improved");
    check(in_mb(2040, stock_kb, 1700, 6144) == 1280, "Skate 2 Improved: the limit");
    check(in_mb(127, stock_kb, 1700, 6144) == 583, "a small map: no more than it needs");
    check(integrated_kb(0, stock_kb, 1700 * 1024, 6 * gb) == stock_kb, "meshes not known: the game's own");
    // RAM and page file nearly full: what keeps 2 GB of them over, and then nothing more than before.
    check(in_mb(1277, stock_kb, 1700, 2700) == skate_3, "just room for all of it");
    check(in_mb(1277, stock_kb, 1700, 2560) == 1032, "room for a part");
    for (const std::uint64_t left : {2048, 2000, 1000, 0}) check(in_mb(1277, stock_kb, 1700, left) == 520, "no room");
    // From one custom map to the next: the pool in use is given back, so it does not come out smaller for being there.
    const auto in_use = map_kb(1277 * mb, true);
    check(in_mb(1277, in_use, 1700, 2048) == skate_3, "the same again");
    check(in_mb(1277, in_use, 1700, 1900) == 1010 && in_mb(1277, in_use, 1700, 1000) == 520, "less, to get back to 2 GB");
    // What the GPU may still use is short, as on a PC with 8 GB.
    check(in_mb(1277, stock_kb, 800, 6144) == 800 && in_mb(1277, stock_kb, 300, 6144) == 520, "half of the GPU's share");
    for (const std::uint32_t pool_kb : {stock_kb, 900u * 1024, most_shared_kb})
        for (std::uint64_t meshes = 0; meshes < 8 * gb; meshes += 211 * mb)
            for (std::uint64_t left = 0; left < 9 * gb; left += 97 * mb)
                for (const std::uint32_t free_kb : {stock_kb, 1000u * 1024, most_kb}) {
                    const auto kb = integrated_kb(meshes, pool_kb, free_kb, left);
                    check(kb >= stock_kb && kb <= map_kb(meshes, true) && kb <= free_kb, "within its bounds");
                    check(kb == stock_kb || pool_kb * 1024ull + left >= kb * 1024ull + kept_free, "raised only with 2 GB over");
                    check(kb <= integrated_kb(meshes, pool_kb, free_kb, left + mb), "more left, more room");
                }
}

// What a pool takes: its size and the engine's headroom.
constexpr std::uint32_t whole(std::uint32_t kb) { return kb + 24576; }

// Count the whole heap, including the engine's 24 MB. Even the map's own part has to fit.
void check_overlap(std::uint32_t kb, std::uint64_t free, std::uint64_t left) {
    const auto available = std::min(free, left);
    if (available < stock_kb * 1024ull + spare) {
        check(kb == stock_kb, "only the game's minimum when there is no room to raise it");
        return;
    }
    check(whole(kb) * 1024ull <= available, "the new heap fits while the GPU holds the last one");
    check(kb * 1024ull + spare <= available, "with the rest of the reserve too");
}

// With other players: the map of the logs where most of them were only boards, and the bounds a map has on its own.
void with_other_players() {
    const auto alone = map_kb(53 * mb, false), with_others = with_players_kb(alone, false);
    check(alone / 1024 == 599 || alone / 1024 == 600, "what the map got, too little for them");
    check(with_others / 1024 == 1199 || with_others / 1024 == 1200, "the size they had their bodies with");
    // On that card, with what it had free as the load was asked for: all of it.
    check(half_free_kb(7256 * mb, (7256 - 2750) * mb, whole(stock_kb)) >= with_others, "an 8 GB card has room for it");
    for (const bool limited : {false, true})
        for (std::uint64_t meshes = 0; meshes < 8 * gb; meshes += 97 * mb) {
            const auto map = map_kb(meshes, limited), kb = with_players_kb(map, limited);
            check(kb >= map && kb <= (limited ? most_shared_kb : most_kb), "never less than the map alone, nor over its limit");
            check(kb == map + players_kb || kb == (limited ? most_shared_kb : most_kb), "all of their room, or up to the limit");
        }
}

// The size as the runtime decides it, as the load is asked for and while the last map goes.
void their_room_has_to_fit() {
    constexpr std::uint64_t plenty = 18 * gb, budget = 7200 * mb, small = 53 * mb;
    const auto with = [](std::uint64_t free, std::uint32_t pool_mb, std::uint64_t left) {
        return Memory{budget, budget - free * mb, budget, left, pool_mb * 1024, false, false};
    };
    const auto alone = map_kb(small, false), all = with_players_kb(alone, false);
    const auto fits_map = [&](std::uint32_t kb) { return !short_of_room(kb, small, false); };

    // From the game's own pool, with room for all of it.
    const auto roomy = first_size(small, with(2750, 544, plenty));
    check(roomy.kb == all && roomy.floor_kb == alone, "all of their room");
    // From a big custom map's pool of 1600 MB: half of what is free once that is gone would do, but it is not gone yet.
    const auto tight = with(900, 1600, plenty);
    check(custom_kb(small, tight) == all, "by half of what is free alone they would get all of it");
    const auto part = first_size(small, tight);
    check(part.kb == (900 - 128) * 1024 && part.floor_kb == alone && fits_map(part.kb), "a part of it, and the map is not short");
    // Room that goes again while the last map does, and room that comes.
    const auto before = first_size(small, with(1500, 1600, plenty));
    check(before.kb == all, "room for all of it as the load is asked for");
    const auto taken_back = next_size(before.floor_kb, before.kb, small, tight);
    check(taken_back == part.kb && fits_map(taken_back), "taken back when it no longer fits");
    check(next_size(before.floor_kb, taken_back, small, with(200, 1600, plenty)) == stock_kb, "even the map has to give some back");
    check(next_size(part.floor_kb, part.kb, small, with(1500, 1600, plenty)) == all, "given once there is room");
    // Video memory enough, RAM and page file not.
    check(first_size(small, with(2750, 2000, 1024 * mb)).kb == (1024 - 128) * 1024, "a part, by what RAM and page file hold");
    check(first_size(small, with(2750, 544, 1800 * mb)).kb == alone, "nothing where that would not leave 2 GB of them");
    // Those 2 GB are left with the new pool's headroom taken too, as the load is asked for and while the last map goes.
    const auto over = [](std::uint32_t kb, const Memory& now) { return now.left + now.pool_kb * 1024ull - whole(kb) * 1024ull; };
    const auto low = with(2750, 544, 2400 * mb);
    const auto kept = first_size(small, low);
    check(kept.kb == 872 * 1024 && over(kept.kb, low) == kept_free, "2 GB left to the byte");
    const auto lowered = next_size(roomy.floor_kb, roomy.kb, small, low);
    check(roomy.kb > lowered && lowered == kept.kb && over(lowered, low) == kept_free, "and when a larger size is reduced");
    // A Steam Deck with 4 GB of RAM and swap left, and a Mac with the 1.8 GB that Wine gives as left on one of 16 GB.
    const auto on_limited = [&](std::uint64_t left) {
        auto now = with(2750, 544, left);
        now.limited = true;
        return first_size(small, now).kb;
    };
    check(on_limited(4 * gb) == with_players_kb(map_kb(small, true), true), "all of their room on the one");
    check(on_limited(1800 * mb) == map_kb(small, true), "and on the other the map's own part, as before");
    // No room at all beside the last pool.
    const auto none = first_size(small, with(300, 1600, plenty));
    check(none.kb == stock_kb && none.floor_kb == stock_kb && !fits_map(none.kb), "the game's minimum and coarser detail");
    // A map that is short of room by itself has none for them, and is short.
    const auto big = first_size(1909 * mb, with(900, 1600, plenty));
    check(big.kb == 772 * 1024 && big.floor_kb == big.kb && short_of_room(big.kb, 1909 * mb, false), "a big map still has to fit");
    // The same limit when the meshes are not known.
    const auto unknown = first_size(0, with(900, 1600, plenty));
    check(unknown.kb == 772 * 1024 && unknown.floor_kb == unknown.kb && !short_of_room(unknown.kb, 0, false), "meshes not known");

    // No budget reported: nothing tells what is free, so what the map needs at most, by the card's size.
    check(by_card_kb(0, small, false, plenty) == stock_kb, "an 8 GB card: the game's own");
    check(by_card_kb(2048 * 1024, small, false, plenty) == alone, "a larger one: the map's own part and no more");
    check(by_card_kb(2048 * 1024, 0, false, plenty) == 2048 * 1024, "by the card alone when the meshes are not known");
    check(by_card_kb(2048 * 1024, 53 * mb, true, plenty) == map_kb(53 * mb, true), "a limited card's part is smaller");

    // On any PC the map gets its own part first, up to the room beside the last pool.
    for (const bool limited : {false, true})
        for (const bool integrated : {false, true})
            for (const std::uint64_t meshes : {0ull, 53ull, 270ull, 700ull, 1909ull, 5000ull})
                for (const std::uint32_t pool_mb : {0u, 544u, 1600u, 2200u, 3608u})
                    for (std::uint64_t free = 0; free <= 7200; free += 450)
                        for (std::uint64_t left = 0; left < 9 * gb; left += 611 * mb) {
                            auto now = with(free, pool_mb, left);
                            now.limited = limited;
                            // (An integrated GPU's budget goes by the RAM that is free: half of the rest here.)
                            now.integrated = integrated;
                            if (integrated) now.budget = now.usage + free * mb / 2;
                            const auto bytes = meshes * mb;
                            const auto map = map_kb(bytes, limited);
                            auto was = std::min(half_free_kb(now.budget, now.usage, now.pool_kb), limited ? most_shared_kb : most_kb);
                            if (bytes) was = std::min(was, map);
                            if (integrated)
                                was = std::max(was, integrated_kb(bytes, now.pool_kb, half_free_kb(now.reported, now.usage, now.pool_kb), left));
                            const auto [floor, kb] = first_size(bytes, now);
                            check(floor == std::min(was, overlap_kb(std::min(free * mb, left))), "the map comes first where it fits");
                            check(kb >= floor && kb <= (limited ? most_shared_kb : most_kb), "within its bounds");
                            check(!bytes || kb <= map + players_kb, "never more than the map and they need");
                            const auto check_size = [&](std::uint32_t size) {
                                check_overlap(size, free * mb, left);
                                check(size <= floor || whole(size) * 1024ull + kept_free <= left + now.pool_kb * 1024ull,
                                      "extra room leaves 2 GB over");
                            };
                            check_size(kb);
                            check(short_of_room(kb, bytes, limited) == short_of_room(floor, bytes, limited), "their room says nothing of the map's");
                            for (const auto set : {floor, kb, most_kb}) {
                                const auto next = next_size(floor, set, bytes, now);
                                check_size(next);
                                check(next >= floor, "and the map keeps its part");
                            }
                        }
}

// From one map to the next on an 8 GB card, from its logs: what was in use as the load was asked for, and while the last
// map went. The one loaded is a big one, with 1909 MB of meshes.
void from_one_map_to_the_next() {
    constexpr std::uint64_t plenty = 18 * gb;   // of RAM and page file left
    const auto needs = map_kb(1909 * mb, false);
    const auto first = [&](std::uint64_t budget, std::uint64_t usage, std::uint32_t pool) {
        return std::min(needs, half_free_kb(budget * mb, usage * mb, pool));
    };
    const auto then = [&](std::uint32_t first_kb, std::uint64_t budget, std::uint64_t usage, std::uint32_t pool, std::uint64_t left) {
        return raised_kb(first_kb, first(budget, usage, pool), pool, (budget - usage) * mb, left);
    };
    // Free memory rises from 1600 MB to 2800 MB and falls again before the pool is made.
    constexpr auto old = 1600u * 1024;
    const auto initial = first(7200, 5600, old);
    auto current = initial;
    const auto measure = [&](std::uint64_t free) {
        current = next_size(initial, current, 1909 * mb, {7200 * mb, (7200 - free) * mb, 7200 * mb, plenty, old});
        return current / 1024;
    };
    check(initial == old && measure(2800) == 2200 && measure(1950) == 1775, "give back an increase that no longer fits");
    check(measure(1960) == 1775 && measure(1948) == 1774, "only increases have a threshold");
    check(measure(1500) == 1372, "the first size no longer fits");
    // From San Van, whose pool is the game's own: 1 GB of it was still there as the load was asked for.
    const auto from_san_van = first(7256, 4359, whole(stock_kb));
    check(from_san_van / 1024 == 1720, "as the load is asked for");
    const auto pool = then(from_san_van, 7256, 3356, whole(stock_kb), plenty);
    check(pool / 1024 == 2222, "once San Van has gone");
    // The same map again, with the pool it had then (1709 MB).
    const auto again = first(7200, 5558, whole(1709 * 1024));
    check(again / 1024 == 1687 && then(again, 7200, 4669, whole(1709 * 1024), plenty) / 1024 == 2132, "from a custom map to itself");
    // And with the larger one, which has to fit beside the new one for a moment: a little less.
    const auto beside = first(7200, 6071, whole(pool));
    check(beside / 1024 == 1687 && then(beside, 7200, 5182, whole(pool), plenty) / 1024 == 1890, "room for both pools");
    // RAM and page file: enough of them for both, and 2 GB over once the last one has gone.
    const auto with = [&](std::uint64_t left) { return then(from_san_van, 7256, 3356, whole(stock_kb), left * mb) / 1024; };
    check(with(3751) == 2222 && with(3500) == 1972, "all of it, or a part");
    check(with(3200) == 1720 && with(2048) == 1720, "the first size still fits");
    check(with(1000) == 872 && with(0) == stock_kb / 1024, "the first size no longer fits in RAM and page file");
    check(raised_kb(1000 * 1024, most_kb, whole(most_kb), 8 * gb, 3000 * mb) / 1024 == 2872, "a large pool given back is not free yet");
    // A map that has all it needs gets no more.
    const auto small = map_kb(270 * mb, false);
    check(raised_kb(small, small, whole(stock_kb), 4 * gb, plenty) == small, "a small map");

    check(half_free_kb(0, 0, 0) == stock_kb && half_free_kb(4 * gb, 5 * gb, 0) == stock_kb, "nothing free: the game's own");
    check(half_free_kb(24 * gb, 3 * gb, 0) == most_kb, "the most the engine holds");
    check(half_free_kb(6 * gb, 1 * gb, whole(1024 * 1024 * 3)) == 3 * 1024 * 1024, "a pool that is not all counted");
    for (const std::uint32_t first_kb : {stock_kb, 1700u * 1024, most_kb})
        for (const std::uint32_t pool_kb : {0u, whole(stock_kb), whole(2200 * 1024), whole(most_kb)})
            for (const std::uint32_t fits_kb : {stock_kb, 1300u * 1024, 2500u * 1024, most_kb})
                for (std::uint64_t free = 0; free < 9 * gb; free += 211 * mb)
                    for (std::uint64_t left = 0; left < 9 * gb; left += 307 * mb) {
                        const auto kb = raised_kb(first_kb, fits_kb, pool_kb, free, left);
                        check(kb >= stock_kb && kb <= std::max(first_kb, fits_kb), "within bounds");
                        check_overlap(kb, free, left);
                        check(kb <= first_kb || whole(kb) * 1024ull + kept_free <= left + pool_kb * 1024ull, "and with 2 GB over");
                        check(kb <= raised_kb(first_kb, fits_kb, pool_kb, free + mb, left), "more free, more room");
                        check(kb <= raised_kb(first_kb, fits_kb, pool_kb, free, left + mb), "more left, more room");
                    }
}

// A game that does not always take the size, and makes its pool of the setting as that is by then. `fails` says which of the
// tries do not work, counted from 0.
struct Game {
    std::vector<int> fails;
    std::uint32_t kb = stock_kb;            // the setting as it is
    std::vector<std::uint32_t> tried{};
    std::uint32_t pool_kb = 0;              // the size of its new pool, once there is one
    int unreadable = 0;                     // how many of the next looks at that pool do not work
    std::string lod = "1.5";                // Mesh.GlobalLodScale
    int lod_fails = 0;                      // how many of the next tries to set that do not work
    std::uint64_t ms = 0;                   // the time
    bool operator()(std::uint32_t size) {
        const int at = static_cast<int>(tried.size());
        tried.push_back(size);
        if (std::find(fails.begin(), fails.end(), at) != fails.end()) return false;
        kb = size;
        return true;
    }
    bool set_lod(const std::string& value) {
        if (lod_fails > 0) { --lod_fails; return false; }
        lod = value;
        return true;
    }
    std::optional<std::uint32_t> read_pool() {
        if (unreadable > 0) { --unreadable; return std::nullopt; }
        return pool_kb;
    }
    bool coarse() const { return lod == lowered_text; }   // coarser levels of detail from nearer
    void graphics_quality() { kb = stock_kb; }   // its script sets the game's own size whenever settings are applied
    void make_pool() { pool_kb = kb; }
};

// The load of a custom map, one update at a time as the runtime does it (client_tick.cpp, apply_mesh_streaming_pool).
struct Load {
    std::uint64_t meshes{};
    Detail detail{};
    bool automatic{}, limited{};
    BudgetRetry retry{};
    Sizing sizing{};
    Memory previous{};
    std::vector<Detail::Did> said{};   // what became of the detail each time, for the log
    int asked = 0;                     // how often the driver was asked for its budget
    PoolSize size{};
    PoolLook new_pool{};
    Stage stage = Stage::leaving;
    // `last`: the detail as the map before left it. `chosen_kb`: the size set in the launcher. `card_kb`: the size by the
    // card's, for when no budget is reported (0: a card of 8 GB or less).
    Load(Game& game, std::uint64_t mesh_bytes, const Memory& now, const Detail& last = {}, std::uint32_t chosen_kb = 0,
         std::uint32_t card_kb = 0, unsigned players = 0)
        : meshes(mesh_bytes), detail(last), automatic(!chosen_kb), limited(now.limited), sizing{mesh_bytes}, previous(now) {
        retry.missing = automatic && !now.reported;
        size.wanted_kb = automatic ? sizing.first(now, card_kb, players) : chosen_kb;
        size.put(game);
    }
    void want(Game& game, bool coarser) {
        detail.coarser = coarser;
        set_detail(game);
    }
    void set_detail(Game& game) {
        const auto result = detail.apply([&] { return std::optional<std::string>(game.lod); },
                                         [&](const std::string& value) { return game.set_lod(value); });
        if (result.did != Detail::Did::nothing) said.push_back(result.did);
    }
    void end(bool came) { stage = ended(stage, came); }
    // What is done every 2 seconds besides, wherever the client is.
    void every_2_seconds(Game& game) {
        game.ms += 2000;
        size.put(game);
        set_detail(game);
    }
    // With no change in memory, the driver reports the same numbers again.
    void update(Game& game, unsigned state) { update(game, state, previous); }
    void update(Game& game, unsigned state, Memory reading) {
        previous = reading;
        game.ms += 16;
        const auto action = step(stage, state);
        if (automatic && measures(action, state)) {
            if (retry.due(action, game.ms)) {
                ++asked;
                retry.checked(reading.reported != 0, game.ms);
            } else {
                reading.budget = reading.usage = reading.reported = 0;
            }
            size.measured(sizing.next(size.wanted_kb, reading, action), action, game);
        }
        if (action == Step::settle) {
            stage = Stage::making;
            size.put(game);
            want(game, coarser_as_settled(size, meshes, limited));
        } else if (action == Step::look) {
            const auto found = new_pool.look(game.read_pool(), game.ms, state);
            if (found == PoolLook::Found::made || found == PoolLook::Found::given_up) {
                stage = Stage::none;
                want(game, short_of_room(detail_kb(found, game.pool_kb), meshes, limited));
            }
        }
        if (set_again(stage, state)) size.put(game);
        if (action == Step::recheck)
            if (const bool coarser = coarser_as_settled(size, meshes, limited); coarser != detail.coarser) want(game, coarser);
    }
};

// Of an 8 GB card with RAM enough, `free` MB free and the last map's pool taking `pool_mb`.
Memory card_with(std::uint64_t free, std::uint32_t pool_mb) {
    constexpr std::uint64_t budget = 7200 * mb;
    return {budget, budget - free * mb, budget, 18 * gb, pool_mb * 1024, false, false};
}

// Setting the size can fail and work the next time. What was measured last counts all the same: the size before it may be
// more than there is room for, and the game may make the new pool before another measurement.
void when_the_game_does_not_take_it() {
    constexpr std::uint64_t small = 53 * mb;
    const auto with = [](std::uint64_t free) { return card_with(free, 1600); };
    const auto first = first_size(small, with(1500));
    const auto all = with_players_kb(map_kb(small, false), false);
    constexpr std::uint32_t fits = (900 - 128) * 1024;
    check(first.kb == all && next_size(first.floor_kb, all, small, with(900)) == fits, "1200 MB as asked for, 772 at the end");

    // The size asked for, a look for each of `free` while the last map goes, then settled, and the new pool two updates later.
    const auto load = [&](Game& game, std::initializer_list<std::uint64_t> free) {
        Load run(game, small, with(1500));
        for (const auto mb_free : free) run.update(game, 14, with(mb_free));
        for (const unsigned state : {6u, 7u, 7u}) run.update(game, state);
        game.make_pool();
        run.update(game, 8);
        check(run.stage == Stage::none, "looked at");
        return run;
    };
    // Whether every try but the first was for that size.
    const auto then_only = [](const Game& game, std::uint32_t kb) {
        return std::all_of(game.tried.begin() + 1, game.tried.end(), [&](std::uint32_t size) { return size == kb; });
    };

    Game fine{{}};
    check(load(fine, {1500, 900}).size.taken() && fine.pool_kb == fits && fine.tried[0] == all && then_only(fine, fits), "nothing fails");
    // The last look's smaller size is not taken, the last map's pool goes, and the next try works.
    Game last_look{{1}};
    check(load(last_look, {1500, 900}).size.taken() && last_look.pool_kb == fits, "settled with the smaller size");
    check(then_only(last_look, fits), "and the larger one is not set again");
    // Nor is it taken as it is settled: again by the next update, not a while later.
    for (const auto& fails : {std::vector{1, 2}, std::vector{1, 2, 3}, std::vector{1, 2, 3, 4}}) {
        Game settling{fails};
        check(load(settling, {1500, 900}).size.taken() && settling.pool_kb == fits, "in time for the new pool");
    }
    // As the load is asked for, and at an earlier look: again at the next one, though that measures the same.
    Game asked{{0, 1}};
    Load same(asked, small, with(900));
    check(!same.size.taken(), "not as the load is asked for");
    same.update(asked, 14, with(900));
    check(!same.size.taken(), "nor at the first look");
    same.update(asked, 14, with(900));
    check(same.size.taken() && asked.kb == fits, "until it is");
    // An increase that is not taken, and no longer fits by the next look.
    Game rising{{1}};
    Load up(rising, small, with(900));
    up.update(rising, 14, with(1500));
    check(up.size.wanted_kb == all && up.size.set_kb == fits && !up.size.taken(), "what is wanted and what is set are told apart");
    up.update(rising, 14, with(900));
    check(up.size.taken() && rising.kb == fits, "back to what fits");

    // Whichever tries fail, one or two of them: the pool is of the size that the last look allowed.
    for (int one = 0; one < 10; ++one)
        for (int two = one; two < 10; ++two)
            for (const std::uint64_t end : {200, 760, 900, 1100, 1500}) {
                Game game{{one, two}};
                const auto run = load(game, {1500, 1000, 2000, end});
                check(game.pool_kb == run.size.wanted_kb, "taken in time");
                check_overlap(game.pool_kb, end * mb, 18 * gb);
            }
}

// The graphics quality script sets the game's own size again whenever settings are applied. That the game took a size
// before says nothing then: a try to put it back that fails is made again before the new pool is.
void when_something_else_sets_it() {
    constexpr std::uint64_t small = 53 * mb;
    constexpr std::uint32_t fits = (900 - 128) * 1024;
    Game game{{2, 3}};
    Load run(game, small, card_with(1500, 1600));
    run.update(game, 14, card_with(900, 1600));
    check(run.size.taken() && game.kb == fits, "the smaller size is taken");
    game.graphics_quality();
    run.update(game, 6);
    check(run.size.set_kb == fits && run.size.wanted_kb == fits, "it was taken before");
    check(!run.size.taken() && game.kb == stock_kb, "but the game does not have it now");
    run.update(game, 7);
    game.make_pool();
    check(run.size.taken() && game.pool_kb == fits, "back in time for the new pool");

    // Set once more after it was settled, with nothing that failed.
    Game later{{}};
    Load settled(later, small, card_with(900, 1600));
    settled.update(later, 6);
    check(settled.size.taken(), "settled");
    later.graphics_quality();
    settled.update(later, 7);
    later.make_pool();
    check(later.pool_kb == fits, "put back all the same");

    // At any update of a load, with up to two tries in a row that fail after it. (The last updates have too few left.)
    constexpr unsigned states[] = {14, 14, 5, 6, 7, 7, 7};
    for (int at = 0; at <= 4; ++at)
        for (int failing = 0; failing <= 2; ++failing) {
            Game any{{}};
            Load load(any, small, card_with(1500, 1600));
            for (int i = 0; i < 7; ++i) {
                if (i == at) {
                    any.graphics_quality();
                    for (int n = 0; n < failing; ++n) any.fails.push_back(static_cast<int>(any.tried.size()) + n);
                }
                load.update(any, states[i], card_with(i ? 900u : 1500u, 1600));
            }
            any.make_pool();
            check(any.pool_kb == fits, "the pool is of the size wanted");
        }

    for (const auto stage : {Stage::none, Stage::leaving, Stage::making}) check(ended(stage, false) == Stage::none, "no load, no pool");
    check(ended(Stage::none, true) == Stage::none && ended(Stage::leaving, true) == Stage::making && ended(Stage::making, true) == Stage::making,
          "looked at until its pool was seen");
    for (unsigned state = 0; state <= 26; ++state) {
        check(!set_again(Stage::none, state) && !set_again(Stage::leaving, state), "not once the pool is there, nor on the map");
        check(set_again(Stage::making, state) == ((state >= 6 && state <= 13) || (state >= 16 && state <= 21)), "at every update from then on");
    }
}

// The map needs just over 1570 MB. An extra 8 MB falls short and 12 MB lets it keep full detail.
void a_small_increase_can_restore_detail() {
    constexpr auto meshes = 700 * mb;
    const auto before = card_with(1690, 1600);
    Game game{{}};
    Load load(game, meshes, before);
    check(game.kb == 1562 * 1024, "the old heap leaves the map short");
    load.update(game, leaving_level, card_with(1698, 1600));
    check(game.kb == 1562 * 1024 && game.tried.size() == 1, "ignore a small increase that still falls short");
    load.update(game, starting_server, card_with(1702, 1600));
    check(game.kb == 1574 * 1024, "take a small increase that lets the map fit");
    load.update(game, starting_server, card_with(1705, 1600));
    check(game.tried.size() == 2, "ignore small increases again once the map fits");
    load.update(game, waiting_for_server, card_with(3305, 0));
    game.make_pool();
    load.update(game, starting_level_load);
    check(game.pool_kb == 1574 * 1024 && game.lod == "1.5", "the game keeps full detail");

    for (const bool limited : {false, true}) {
        const auto target = map_kb(meshes, limited);
        auto exact = card_with(3500, 1600);
        exact.limited = limited;
        exact.usage = exact.budget - (target * 1024ull + spare);
        check(next_size(stock_kb, target - 1, meshes, exact) == target, "even the last KiB counts");
        exact.usage += 1024;
        check(next_size(stock_kb, target, meshes, exact) == target - 1, "give it back as soon as it no longer fits");
        exact.pool_kb = 0;
        exact.usage = exact.budget - target * 2048ull;
        check(next_size(stock_kb, target - 1, meshes, exact) == target - 1, "no growth after release");
    }
}

// How detailed a map is goes by the pool the game made for it, not by a size that it did not take or took too late.
void detail_goes_by_the_pool_there_is() {
    constexpr std::uint64_t meshes = 700 * mb;
    const auto low = card_with(1500, 544), high = card_with(3900, 544);
    constexpr std::uint32_t first = 1022 * 1024;
    const auto needs = map_kb(meshes, false), all = with_players_kb(needs, false);
    check(first_size(meshes, low).kb == first && needs / 1024 == 1570, "too little for its meshes as it is asked for");
    check(next_size(first, first, meshes, high) == all, "and enough, with room for others, once the last map left");

    const Detail lowered{true, "1.5", true};   // as a map that was short of room leaves it

    // Taken: the game's own detail is back as the size is settled, and stays.
    Game fine{{}};
    fine.lod = lowered_text;
    Load good(fine, meshes, low, lowered);
    good.update(fine, 14, high);
    check(fine.coarse(), "that of the last map while it goes");
    good.update(fine, 6);
    check(fine.lod == "1.5", "its own detail once the game has the size");
    fine.make_pool();
    good.update(fine, 8);
    check(fine.lod == "1.5" && fine.pool_kb == all && good.stage == Stage::none, "and with the pool it made");
    // Too little to the end.
    Game tight{{}};
    Load less(tight, meshes, low);
    less.update(tight, 14, low);
    check(!tight.coarse(), "that of the last map while it goes");
    less.update(tight, 6);
    check(tight.coarse(), "coarser as the size is settled");
    tight.make_pool();
    less.update(tight, 8);
    check(tight.coarse() && tight.pool_kb == first && less.stage == Stage::none, "and with the pool it made");

    // There before any update in which its size was settled.
    Game at_once{{}};
    Load jumped(at_once, meshes, low);
    jumped.update(at_once, 14, low);
    at_once.make_pool();
    jumped.update(at_once, 13);
    check(!at_once.coarse() && jumped.stage == Stage::leaving, "not known to be there yet");
    jumped.end(true);
    jumped.update(at_once, 13);
    check(at_once.coarse() && jumped.stage == Stage::none, "by the pool it made all the same");

    // Not taken until the pool is there, which is of the first size then.
    Game never{{1, 2, 3, 4}};
    Load late(never, meshes, low);
    late.update(never, 14, high);
    late.update(never, 6);
    check(never.coarse() && !late.size.taken(), "coarser: the game has only the first size");
    late.update(never, 7);
    never.make_pool();
    late.update(never, 8);
    check(never.coarse() && never.pool_kb == first && late.stage == Stage::none, "and that is what its pool is of");
    late.every_2_seconds(never);
    for (const unsigned state : {9u, 12u, 13u, 13u}) late.update(never, state);
    late.every_2_seconds(never);
    check(late.size.taken() && never.kb == all && never.coarse(), "a setting taken after that changes nothing");

    // Taken between the new pool and the look at it.
    Game between{{1, 2, 3}};
    Load unsure(between, meshes, low);
    unsure.update(between, 14, high);
    unsure.update(between, 6);
    between.make_pool();
    unsure.update(between, 7);
    check(unsure.size.taken() && between.coarse(), "too late, or not: that is not known yet");
    unsure.update(between, 8);
    check(between.coarse() && between.pool_kb == first, "it was too late");

    // Taken at a later try, but in time.
    Game retried{{1, 2, 3}};
    Load soon(retried, meshes, low);
    soon.update(retried, 14, high);
    soon.update(retried, 6);
    soon.update(retried, 7);
    check(soon.size.taken() && retried.coarse(), "the same");
    retried.make_pool();
    soon.update(retried, 8);
    check(retried.lod == "1.5" && retried.pool_kb == all, "it was in time");

    // Taken as it is settled, and the game makes another one all the same: the level's own size, or the graphics quality's.
    Game other{{}};
    Load own(other, meshes, low);
    own.update(other, 14, high);
    own.update(other, 6);
    check(!other.coarse(), "its own detail");
    other.graphics_quality();
    other.make_pool();
    own.update(other, 8);
    check(other.coarse() && other.pool_kb == stock_kb, "coarser again with a pool that is too small");

    // From a map that was coarser to one with room: not before the game has its size, or has a pool that will do.
    Game next{{0, 1, 2}, first};
    next.lod = lowered_text;
    Load small(next, 53 * mb, high, lowered);
    check(next.coarse(), "as it is asked for");
    small.update(next, 6);
    check(next.coarse(), "nor as it is settled without the size");
    next.make_pool();
    small.update(next, 8);
    check(next.lod == "1.5" && next.pool_kb == first, "the last size is more than its meshes need");
}

// A size that was set in the launcher, or by the card's as no budget is reported: the detail goes by the pool there is too.
void detail_whoever_chose_the_size() {
    constexpr std::uint64_t meshes = 700 * mb;
    const auto high = card_with(3900, 544);
    const auto all = with_players_kb(map_kb(meshes, false), false);
    for (const std::uint32_t chosen_mb : {600u, 1000u, 1570u, 1571u, 2000u, 3584u}) {
        const bool enough = chosen_mb > 1570;
        Game game{{}};
        Load picked(game, meshes, high, {}, chosen_mb * 1024);
        picked.update(game, 14, high);
        check(game.kb == chosen_mb * 1024 && game.tried.size() == 1, "what was chosen, whatever is free");
        picked.update(game, 6);
        check(game.coarse() == !enough, "by the size that was chosen");
        game.make_pool();
        picked.update(game, 8);
        check(game.coarse() == !enough && picked.stage == Stage::none, "and by its pool");
        Game other{{}};
        Load made(other, meshes, high, {}, chosen_mb * 1024);
        made.update(other, 6);
        other.pool_kb = stock_kb;
        made.update(other, 8);
        check(other.coarse(), "and by another one that the game made");
    }

    // No budget at all: the card's size, and the detail that goes with it.
    const Memory unknown{0, 0, 0, 18 * gb, 544 * 1024};
    Game never{{}};
    Load by_card(never, meshes, unknown);
    for (const unsigned state : {14u, 14u, 5u}) by_card.update(never, state, unknown);
    check(never.kb == stock_kb && never.tried.size() == 1, "nothing to measure by");
    by_card.update(never, 6);
    never.make_pool();
    by_card.update(never, 8);
    check(never.coarse() && never.pool_kb == stock_kb, "too little for its meshes");
    // Only not as the load was asked for: measured while the last map goes, as any other.
    Game later{{}};
    Load found(later, meshes, unknown);
    check(later.kb == stock_kb, "by the card's size");
    found.update(later, 14, unknown);
    found.update(later, 14, high);
    check(later.kb == stock_kb, "wait before trying the driver again");
    found.update(later, 6, high);
    check(later.kb == all, "one last try before the pool is made");
    later.make_pool();
    found.update(later, 8);
    check(!later.coarse() && later.pool_kb == all, "all of it, in full detail");
    // The driver answers just once before settlement. Keep the part that fit for the map,
    // even if that was only half of 1500 + 544 MB. Give up any extra room for players.
    const auto one_budget = [&](const Memory& budget, std::uint32_t measured, std::uint32_t part) {
        Game lost{{}};
        Load gone(lost, meshes, unknown);
        gone.update(lost, leaving_level, budget);
        check(lost.kb == measured, "what the one budget allows");
        gone.update(lost, starting_server, unknown);
        check(lost.kb == part, "only the map's measured share without another budget");
        gone.update(lost, waiting_for_server, unknown);
        check(lost.kb == part && lost.coarse() == (part < map_kb(meshes, false)), "detail by the share that fit");
    };
    one_budget(high, all, map_kb(meshes, false));
    one_budget(card_with(4600, 0), all, map_kb(meshes, false));   // the first budget comes after the old pool goes
    const auto low = card_with(1500, 544);
    one_budget(low, 1022u * 1024, 1022u * 1024);
    Game short_on_ram{{}};
    Load limited_by_ram(short_on_ram, meshes, unknown);
    limited_by_ram.update(short_on_ram, leaving_level, high);
    auto tight = unknown;
    tight.left = 1024 * mb;
    limited_by_ram.update(short_on_ram, waiting_for_server, tight);
    check(short_on_ram.kb == 896 * 1024 && short_on_ram.coarse(), "the measured share still has to fit in RAM and page file");
    // A card whose size gives the map all it needs, and little of it free: no more than with the budget all along.
    constexpr std::uint32_t by_size = 3584u * 1024u;
    auto no_budget = unknown;
    no_budget.left = 1200 * mb;
    Game constrained{{}};
    Load fallback(constrained, meshes, no_budget, {}, 0, by_size);
    check(constrained.kb == 1072 * 1024, "without a budget the heap still has to fit in RAM and page file");
    no_budget.left = 900 * mb;
    fallback.update(constrained, waiting_for_server, no_budget);
    check(constrained.kb == 772 * 1024 && constrained.coarse(), "check that again at settlement");
    // Waiting for server is the last chance to catch a budget, even within the 200 ms between retries.
    for (const unsigned delay : {16u, 100u, 199u, 200u}) {
        Game quick{{}};
        Load run(quick, meshes, unknown, {}, 0, by_size);
        run.update(quick, leaving_level, unknown);
        quick.ms += delay - 16;
        run.update(quick, starting_server, low);
        check(quick.kb == (delay < 200 ? map_kb(meshes, false) : 1022u * 1024), "wait 200 ms while leaving");
        run.update(quick, waiting_for_server, low);
        check(quick.kb == 1022u * 1024 && quick.coarse(), "the late budget counts before settling the detail");
    }
    Game skipped{{}};
    Load past_server(skipped, meshes, unknown, {}, 0, by_size);
    past_server.update(skipped, leaving_level, unknown);
    skipped.ms += 200;
    past_server.update(skipped, 7, low);
    check(skipped.kb == map_kb(meshes, false), "the new pool could already be there");
    for (const auto& then : {low, unknown}) {
        Game big{{}};
        Load full(big, meshes, unknown, {}, 0, by_size);
        check(big.kb == map_kb(meshes, false), "all it needs, as far as that is known");
        full.update(big, 14, unknown);
        check(big.kb == map_kb(meshes, false), "still");
        big.ms += 184;   // 200 ms with the next update
        full.update(big, 14, low);
        full.update(big, 5, then);
        check(big.kb == first_size(meshes, low).floor_kb && big.kb < map_kb(meshes, false), "half of what is free");
        full.update(big, 6);
        big.make_pool();
        full.update(big, 8);
        check(big.coarse() && big.pool_kb == big.kb, "and the detail that goes with it");
    }
    Game roomy{{}};
    Load more(roomy, meshes, unknown, {}, 0, by_size);
    more.update(roomy, 14, low);
    more.update(roomy, 5, high);
    check(roomy.kb == all, "all of it once there is room");
    for (const std::uint64_t of : {0ull, 53ull, 700ull, 5000ull})
        for (std::uint64_t free = 0; free <= 7200; free += 450)
            for (const std::uint32_t card : {0u, 2048u * 1024u, by_size}) {
                const auto now = card_with(free, 544);
                const auto by_card_size = by_card_kb(card, of * mb, false, now.left), late = late_floor_kb(by_card_size, of * mb, now);
                check(late >= stock_kb && late <= by_card_size && late <= first_size(of * mb, now).floor_kb, "never more than either");
            }
}

// A load that was asked for and does not come changes nothing of the map that is played on.
void a_load_that_does_not_come() {
    const auto low = card_with(1500, 544), high = card_with(3900, 544);
    // From a map that is short of room to one that is not, and to one of the game's own, and the other way round.
    for (const bool was_coarse : {false, true})
        for (const std::uint64_t meshes : {0ull, 53ull, 700ull, 5000ull})
            for (const auto& now : {low, high, Memory{}}) {
                Game game{{}};
                if (was_coarse) game.lod = lowered_text;
                Load load(game, meshes * mb, now, was_coarse ? Detail{true, "1.5", true} : Detail{});
                for (int i = 0; i < 5; ++i) {
                    for (const unsigned state : {13u, 13u, 21u, 13u}) load.update(game, state, now);
                    load.every_2_seconds(game);
                }
                check(load.said.empty() && game.coarse() == was_coarse, "as detailed as it was");
                check(load.detail.own.has_value() == was_coarse, "with the game's own value kept");
                load.end(false);   // given up
                for (const unsigned state : {13u, 21u, 14u, 5u, 6u, 8u, 13u}) load.update(game, state, now);
                check(load.said.empty() && game.coarse() == was_coarse, "nor by whatever comes after");
            }
}

// The last map's pool cannot always be read from the game. What it was set to is a guess then: the game may have made another
// one, and the other players' room must not come out of memory that is not given back.
void the_last_pool_was_not_seen() {
    constexpr std::uint64_t small = 53 * mb;
    const auto alone = map_kb(small, false), all = with_players_kb(alone, false);
    // The load before took 1200 MB, but the level it loaded names a size of its own: the game's 520 MB.
    Game before{{}};
    Load last(before, small, card_with(2750, 544));
    last.update(before, 6);
    before.pool_kb = stock_kb;
    check(last.size.taken() && last.size.set_kb == all, "what the game took is not what it made");
    // 2750 MB of the card are free now, and 2400 MB of RAM and page file.
    auto now = card_with(2750, 0);
    now.left = 2400 * mb;
    const auto over = [&](std::uint32_t kb) { return now.left + whole(before.pool_kb) * 1024ull - whole(kb) * 1024ull; };
    now.pool_kb = whole(before.pool_kb);
    Game seen{{}};
    const Load by_pool(seen, small, now);
    check(by_pool.size.wanted_kb / 1024 == 872 && over(seen.kb) == kept_free, "seen: as much as leaves 2 GB");
    now.pool_kb = last.size.set_kb;
    now.pool_seen = false;
    Game unseen{{}};
    Load by_guess(unseen, small, now);
    by_guess.update(unseen, 6);
    unseen.make_pool();
    check(unseen.pool_kb == alone && over(unseen.pool_kb) >= kept_free, "not seen: the map's own part, and 2 GB are left");
    now.left = 18 * gb;
    check(first_size(small, now).kb == all, "all of it where there is room without what the last one gives back");

    // Whatever was guessed: the map's own part is what it was, and more is only given with 2 GB over if nothing comes back.
    for (const bool limited : {false, true})
        for (const bool integrated : {false, true})
            for (const std::uint64_t meshes : {0ull, 53ull, 700ull, 1909ull, 5000ull})
                for (const std::uint32_t guess_mb : {0u, 520u, 1200u, 2200u, 3584u})
                    for (std::uint64_t free = 0; free <= 7200; free += 450)
                        for (std::uint64_t left = 0; left < 9 * gb; left += 611 * mb) {
                            auto memory = card_with(free, guess_mb);
                            memory.left = left;
                            memory.limited = limited;
                            memory.integrated = integrated;
                            if (integrated) memory.budget = memory.usage + free * mb / 2;
                            const auto as_seen = first_size(meshes * mb, memory);
                            memory.pool_seen = false;
                            const auto [floor, kb] = first_size(meshes * mb, memory);
                            check(floor == as_seen.floor_kb, "the map's own part does not change");
                            check(kb >= floor && kb <= as_seen.kb, "never more than with a pool that was seen");
                            check(meshes || kb == floor, "meshes not known: as ever");
                            check_overlap(kb, free * mb, left);
                            check(kb <= floor || whole(kb) * 1024ull + kept_free <= left,
                                  "more than that only with room for it beside whatever is there");
                        }
}

// The last map's pool was seen as the load was asked for, and cannot be read while that map goes. What is left is looked at
// all the same: the other players' room does not stay because it fitted before.
void the_last_pool_is_not_seen_any_more() {
    constexpr std::uint64_t small = 53 * mb;
    const auto alone = map_kb(small, false), all = with_players_kb(alone, false);
    const auto left_with = [](std::uint64_t left, bool seen) {
        auto now = card_with(2750, 0);
        now.pool_kb = whole(stock_kb);
        now.left = left * mb;
        now.pool_seen = seen;
        return now;
    };
    const auto over = [&](std::uint32_t kb) { return 2400 * mb + whole(stock_kb) * 1024ull - whole(kb) * 1024ull; };

    // 3400 MB of RAM and page file as it is asked for, 2400 at the last look.
    Game seen{{}};
    Load good(seen, small, left_with(3400, true));
    check(seen.kb == all, "room for all of it as it is asked for");
    good.update(seen, 5, left_with(2400, true));
    check(seen.kb / 1024 == 872 && over(seen.kb) == kept_free, "less at the last look");
    Game lost{{}};
    Load blind(lost, small, left_with(3400, true));
    blind.update(lost, 14, left_with(3400, true));
    check(lost.kb == all, "still room for all of it");
    blind.update(lost, 5, left_with(2400, false));
    for (const unsigned state : {6u, 7u}) blind.update(lost, state);
    lost.make_pool();
    check(lost.pool_kb == alone && over(lost.pool_kb) >= kept_free, "taken back without seeing the pool too");
    // Not seen at one look, and seen again at the next.
    Game again{{}};
    Load back(again, small, left_with(3400, true));
    back.update(again, 14, left_with(2400, false));
    check(again.kb == alone, "the map's own part");
    back.update(again, 14, left_with(2400, true));
    check(again.kb / 1024 == 872, "and as much as fits once it is seen");
    // Nothing known of the card either.
    check(next_size(alone, all, small, Memory{0, 0, 0, 18 * gb}) == alone, "no budget: the map's own part");
    check(next_size(alone, all, small, Memory{}) == stock_kb, "no commit left either: the game's minimum");
    // Room enough without what that pool gives back.
    check(next_size(alone, all, small, left_with(3400, false)) == all, "kept where it fits anyhow");

    // Whatever was set before, and whatever that pool was thought to take.
    for (const std::uint64_t meshes : {0ull, 53ull, 700ull, 1909ull, 5000ull})
        for (const std::uint32_t guess_mb : {0u, 520u, 1200u, 3584u})
            for (std::uint64_t free = 0; free <= 7200; free += 450)
                for (std::uint64_t left = 0; left < 9 * gb; left += 611 * mb)
                    for (const std::uint32_t floor_mb : {521u, 900u, 1800u})
                        for (const std::uint32_t set_mb : {521u, 1200u, 2400u, 3584u}) {
                            auto now = card_with(free, guess_mb);
                            now.left = left;
                            now.pool_seen = false;
                            const auto kb = next_size(floor_mb * 1024, set_mb * 1024, meshes * mb, now);
                            check_overlap(kb, free * mb, left);
                            check(kb <= floor_mb * 1024 || whole(kb) * 1024ull + kept_free <= left,
                                  "nor more than fits if nothing comes back");
                        }
}

// San Van has the extra 600 MB. The GPU still holds the whole heap as the custom map makes its own.
void two_maps_share_the_card() {
    Game game{{}};
    Load first(game, own_map, card_with(3500, 544));
    first.update(game, starting_server, card_with(3500, 0));
    first.update(game, waiting_for_server);
    game.make_pool();
    first.update(game, starting_level_load);
    check(game.pool_kb == stock_kb + players_kb, "San Van got the other players' room");

    auto next = card_with(7200 - 5156, 0);
    next.pool_kb = whole(game.pool_kb);
    next.usage += next.pool_kb * 1024ull;
    Load second(game, 700 * mb, next);
    check_overlap(game.kb, next.unused(), next.left);
    second.update(game, leaving_level, next);
    next.pool_kb = 0;   // the game has given it up but the driver still counts it
    second.update(game, starting_server, next);
    second.update(game, waiting_for_server);
    game.make_pool();
    second.update(game, starting_level_load);
    check_overlap(game.pool_kb, next.unused(), next.left);
    check(game.pool_kb * 1024ull + spare == next.unused() && game.coarse(), "all that fits and the detail to match");
}

void a_crowd_changes_maps() {
    // Prague to Rhodes, 2027-01-01. The old trace had no non-local budget. Supply one with
    // room to page, then exercise exhausted and unavailable budgets separately.
    constexpr std::uint64_t meshes = 334402592;
    const Memory before{7570780160, 10562310144, 7570780160, 17734352896, 1882779, false, false, true, false, 0, 0, 1};
    const Memory live{7608467456, 9675886592, 7608467456, 19032776704, 1882779, false, false, true, false, 0, 0, 1};
    const Memory gone{7608467456, 9675866112, 7608467456, 19442221056, 0, false, false, true, false, 9 * gb, 10 * gb, 1};
    const auto target = with_players_kb(map_kb(meshes, false), false);
    Game game{{}};
    Load second(game, meshes, before, {}, 0, 0, 37);
    second.update(game, starting_server, live);
    check(game.kb == stock_kb, "the previous pool still belongs to the game");
    second.update(game, starting_server, gone);
    check(game.kb == target && game.kb > 1598 * 1024, "room for the map and the returning players");
    // The game skipped Waiting for server in this trace.
    second.update(game, 7);
    game.make_pool();
    second.update(game, starting_level_load);
    check(game.pool_kb == target && !game.coarse(), "the level took the size while it could still change");

    for (const auto players : {0u, 15u, 16u, 37u}) {
        Game another{{}};
        Load run(another, own_map, before, {}, 0, 0, players);
        run.update(another, waiting_for_server, gone);
        check(another.kb == stock_kb + (players >= 16 ? players_kb : 0u), "only busy travel on a built-in map");
    }
    Game manual{{}};
    Load chosen(manual, meshes, before, {}, 800 * 1024, 0, 37);
    chosen.update(manual, starting_server, gone);
    check(manual.kb == 800 * 1024, "a player setting wins over the travel allowance");

    for (int i = 0; i < 9; ++i) {
        auto low = gone;
        switch (i) {
            case 0: low.shared_free = 0; break;
            case 1: low.left = 3 * gb; break;
            case 2: low.ram_free = 4 * gb; break;
            case 3: low.pool_seen = false; break;
            case 4: low.reported = low.budget = 0; break;
            case 5: low.integrated = true; break;
            case 6: low.limited = true; break;
            case 7: low.free_pages_only = true; break;
            case 8: low.usage = UINT64_MAX; break;
        }
        Game changing{{}};
        Load run(changing, meshes, before, {}, 0, 0, 30);
        run.update(changing, waiting_for_server, gone);
        check(changing.kb == target, "the first reading permits the allowance");
        run.update(changing, waiting_for_server, low);
        check(changing.kb == stock_kb && changing.coarse(), "the allowance is withdrawn on a bad last reading");
    }
    for (int i = 0; i < 4; ++i) {
        auto prior = before;
        if (i == 0) prior.pool_seen = false;
        if (i == 1) prior.pool_kb = 0;
        if (i == 2) prior.integrated = true;
        if (i == 3) prior.reported = 0;
        Sizing sizing{meshes};
        const auto first = sizing.first(prior, 0, 37);
        check(sizing.next(first, gone, Step::measure) == stock_kb, "cannot rely on an unconfirmed last pool");
    }
    auto small = gone;
    small.budget = small.reported = small.usage = 4 * gb;
    Sizing smaller{meshes};
    const auto start = smaller.first(before, 0, 37);
    check(smaller.next(start, small, Step::measure) == 1024 * 1024, "respect a smaller video budget");
    for (unsigned old_mb : {800u, 1600u, 2200u}) {
        auto prior = before;
        prior.pool_kb = whole(old_mb * 1024);
        for (unsigned available = 0; available < 11000; available += 31) {
            auto now = gone;
            now.shared_free = available * mb;
            Sizing sizing{904699584};
            const auto first = sizing.first(prior, 0, 37);
            const auto kb = sizing.next(first, now, Step::measure);
            check(kb >= stock_kb && kb <= std::min(old_mb, 1600u) * 1024, "previous and absolute caps");
            if (kb > stock_kb)
                check(now.shared_free >= now.usage - now.budget + kept_free + 2 * (kb * 1024ull + spare),
                      "the entire pool fits twice after the overage and reserve");
        }
    }
}

// Two consecutive server changes. Both times the card was over budget when the game chose
// the pool. The second map was much bigger, so the size of the first pool was the limit.
void two_busy_map_changes() {
    constexpr std::uint64_t budget = 7608467456;
    const Memory before{budget, 10426351616, budget, 16542441472, 1617959, false, false, true, false, 0, 0, 1};
    const Memory first{budget, 7828320256, budget, 20165570560, 0, false, false, true, false, 10125 * mb, 15106 * mb, 1};
    Sizing vannes{285022864};
    const auto initial = vannes.first(before, 0, 47);
    const auto loaded = vannes.next(initial, first, Step::settle);
    check(initial == stock_kb && loaded == 1564873, "Vannes got the map's share and the room for skaters");

    auto exhausted = before;
    exhausted.pool_kb = whole(stock_kb);
    Sizing minimum{285022864};
    const auto previous = minimum.first(exhausted, 0, 47);
    check(minimum.next(previous, first, Step::settle) == stock_kb, "a stock pool cannot back an increase");

    const Memory leaving{budget, 10538934272, budget, 15692406784, whole(loaded), false, false, true, false, 0, 0, 1};
    const Memory second{budget, 9681260544, budget, 18214264832, 0, false, false, true, false, 9385 * mb, 15090 * mb, 1};
    Sizing larger{1932799804};
    const auto start = larger.first(leaving, 0, 34);
    check(start == stock_kb && larger.next(start, second, Step::settle) == loaded,
          "The larger map kept the previous size without growing again");
}


// The new GPU may be visible immediately, or DXGI may still be returning the old
// card. The latter gives no confirmed render ID, even if the old budget is readable.
void travel_stays_on_one_adapter() {
    const Memory live{7200 * mb, 9200 * mb, 7200 * mb, 18 * gb, whole(1528 * 1024), false, false, true, false, 0, 0, 1};
    auto empty = live;
    empty.pool_kb = 0;
    empty.ram_free = empty.shared_free = 10 * gb;
    for (const auto adapter : {0ull, 1ull, 0x100000001ull}) {
        Sizing sizing{1909 * mb};
        const auto first = sizing.first(live, 0, 37);
        check(first == stock_kb && sizing.travel.limit_kb == 1528 * 1024, "the old GPU qualified");
        auto next = live;
        next.render_id = adapter;
        const auto held = sizing.next(first, next, Step::measure);
        auto gone = empty;
        gone.render_id = adapter ? adapter : 2;
        const auto result = sizing.next(held, gone, Step::settle);
        check(result == (adapter == 1 ? 1528 * 1024 : stock_kb), "a different GPU inherited the old allowance");
        check(sizing.next(result, empty, Step::recheck) == result, "losing identity is final for this load");
    }
    Sizing late{1909 * mb};
    const auto start = late.first(live, 0, 37);
    const auto raised = late.next(start, empty, Step::settle);
    empty.render_id = 0;
    check(raised > stock_kb && late.next(raised, empty, Step::recheck) == stock_kb && !late.travel.limit_kb,
          "an allowance already applied must also be revoked");
}

void the_last_budget_before_the_new_pool() {
    const auto before = card_with(1350, 1600);
    auto low_commit = card_with(1350, 0);
    low_commit.left = 1024 * mb;
    for (const auto& last : {card_with(1200, 0), low_commit}) {
        Game game{{}};
        Load run(game, 53 * mb, before);
        run.update(game, starting_server, before);
        check(game.kb == map_kb(53 * mb, false) + players_kb, "all of it at Starting server");
        run.update(game, waiting_for_server, last);
        check_overlap(game.kb, last.unused(), last.left);
        check(game.kb < 601 * 1024 && !game.coarse(), "a late drop leaves enough for the map");
        const auto settled = game.kb;
        for (int i = 0; i < 3; ++i) run.update(game, waiting_for_server, last);
        check(game.kb == settled && !game.coarse(), "the same memory, the same size");
        run.update(game, waiting_for_server, card_with(400, 0));
        check(game.kb == stock_kb && game.coarse(), "still checked while waiting for the server");
        run.update(game, waiting_for_server, card_with(3900, 0));
        // Only the last heap was in the way of the map's own part, or RAM and page file were short besides.
        const auto end = last.left < gb + mb ? stock_kb : map_kb(53 * mb, false);
        check(game.kb == end, "its own part comes back in the one case, and nothing in the other");
        run.update(game, 7, card_with(400, 0));
        check(game.kb == end, "nothing is measured once the new pool can be there");

        Game manual{{}};
        Load chosen(manual, 53 * mb, before, {}, 1600 * 1024);
        chosen.update(manual, starting_server, before);
        chosen.update(manual, waiting_for_server, last);
        check(manual.kb == 1600 * 1024, "the launcher size is left alone");
    }
}

// The game has given up the heap. It may still count against the card and the page file.
void when_the_heap_is_gone() {
    const auto before = card_with(1500, 1600), plenty = card_with(3900, 0);
    auto low = plenty;
    low.left = 1024 * mb;
    for (const auto meshes : {own_map, 53 * mb}) {
        const auto alone = map_kb(meshes, false);
        for (const auto& tight : {card_with(900, 0), low}) {
            Game game{{}};
            Load run(game, meshes, before);
            check(game.kb == alone + players_kb, "room for everyone at first");
            run.update(game, starting_server, tight);
            check(game.kb == alone, "take back the extra room after the heap clears");
            run.update(game, starting_server, plenty);
            check(game.kb == alone, "do not grow the pool after the heap clears");
            auto unreadable = before;
            unreadable.pool_seen = false;
            unreadable.usage = plenty.usage;
            run.update(game, starting_server, unreadable);
            check(game.kb == alone, "a failed read cannot undo the reduction");
            run.update(game, waiting_for_server, before);
            check(game.kb == alone, "the old heap stays released through settlement");
            Load another(game, meshes, tight);
            const auto initial = game.kb;
            another.update(game, waiting_for_server, unreadable);
            check(game.kb == initial, "a heap already empty at the request stays empty");
        }
    }
}

// The size is settled at the first update in Waiting for server, and the pool is made only after the last.
void memory_that_goes_while_waiting_for_the_server() {
    constexpr std::uint64_t small = 53 * mb;
    const auto start = [&](Game& game, std::uint64_t meshes) {
        Load run(game, meshes, card_with(3900, 544));
        run.update(game, starting_server, card_with(3900, 0));
        run.update(game, waiting_for_server);
        return run;
    };
    const auto commit = [](std::uint64_t left) {
        auto now = card_with(3900, 0);
        now.left = left * mb;
        return now;
    };
    // San Van: 1120 MB, which takes 1144.
    const struct { Memory now; std::uint32_t kb; } drops[] = {
        {card_with(750, 0), stock_kb}, {commit(800), stock_kb}, {commit(3000), 928 * 1024}, {card_with(2050, 0), 1025 * 1024}};
    for (const auto& [now, kb] : drops)
        for (const int stable : {0, 1, 5}) {
            Game game{{}};
            auto run = start(game, own_map);
            for (int i = 0; i < stable; ++i) run.update(game, waiting_for_server);
            check(game.kb == stock_kb + players_kb, "all of it for as long as it fits");
            run.update(game, waiting_for_server, now);
            check(game.kb == kb && !game.coarse(), "less as soon as it does not");
            check_overlap(game.kb, now.unused(), now.left);
            run.update(game, waiting_for_server, card_with(3900, 0));
            check(game.kb == kb, "and the other players' room does not come back");
            run.update(game, 7);
            game.make_pool();
            run.update(game, starting_level_load);
            check(game.pool_kb == kb, "the pool is made of that");
        }
    // Nothing is measured any more once the pool can be there.
    Game late{{}};
    auto past = start(late, own_map);
    past.update(late, 7, card_with(400, 0));
    check(late.kb == stock_kb + players_kb, "not resized in Waiting for level");

    // A drop that takes of the map's own part, and tries to set it that fail.
    for (int failing = 0; failing <= 3; ++failing) {
        Game game{{}};
        auto run = start(game, 700 * mb);
        check(!game.coarse(), "in full detail");
        for (int i = 0; i < failing; ++i) game.fails.push_back(static_cast<int>(game.tried.size()) + i);
        run.update(game, waiting_for_server, card_with(1000, 0));
        for (int i = 0; i < failing; ++i) {
            check(!run.size.taken() && game.coarse(), "not taken: coarser all the same");
            run.update(game, waiting_for_server);
        }
        check(run.size.taken() && game.kb == 872 * 1024 && game.coarse(), "taken in the end");
    }
    // A size that is taken late, while there is still time: the detail is back at once.
    Game retried{{2, 3}};
    Load soon(retried, 700 * mb, card_with(1500, 544));
    soon.update(retried, starting_server, card_with(1500, 544));
    check(retried.tried.size() == 1, "nothing new to set");
    soon.update(retried, starting_server, card_with(3900, 544));
    retried.graphics_quality();
    soon.update(retried, waiting_for_server);
    check(!soon.size.taken() && retried.coarse(), "the game does not have it");
    soon.update(retried, waiting_for_server);
    check(soon.size.taken() && !retried.coarse(), "now it does");

    // The driver stops answering: that is no drop. RAM and page file still count.
    for (const std::uint64_t meshes : {own_map, small}) {
        Game game{{}};
        auto run = start(game, meshes);
        const auto settled = game.kb;
        const Memory gone{0, 0, 0, 18 * gb, 0};
        run.update(game, waiting_for_server, gone);
        check(game.kb == settled, "kept without an answer");
        auto low = gone;
        low.left = 3000 * mb;
        run.update(game, waiting_for_server, low);
        check(game.kb == 928 * 1024, "with 2 GB over");
        low.left = 700 * mb;
        run.update(game, waiting_for_server, low);
        check_overlap(game.kb, ~0ull, low.left);
    }
    // Whoever chose a size keeps it.
    Game manual{{}};
    Load chosen(manual, own_map, card_with(3900, 544), {}, 1600 * 1024);
    for (const unsigned state : {5u, 6u, 6u, 6u}) chosen.update(manual, state, card_with(300, 0));
    check(manual.kb == 1600 * 1024 && chosen.asked == 0, "the launcher's and the environment's size are left alone");
}

// A read can fail before we ever see the last pool reach zero, including while the size is being settled.
void the_last_pool_becomes_unreadable() {
    for (const bool empty : {true, false}) {
        const auto after = [empty](std::uint64_t free) {
            auto now = card_with(free, empty ? 0 : 544);   // 544 is only a guess if the read failed
            now.pool_seen = empty;
            return now;
        };
        const auto check_drop = [&](std::uint64_t meshes, unsigned drop, unsigned recovery, std::uint32_t read_back) {
            Game game{{}};
            Load run(game, meshes, card_with(4500, 544));
            run.update(game, leaving_level);
            if (drop == waiting_for_server) run.update(game, waiting_for_server);
            check(game.kb == with_players_kb(map_kb(meshes, false), false), "all the room for players before the drop");
            run.update(game, drop, after(700));
            const auto reduced = meshes == own_map ? stock_kb : 572u * 1024;
            check(game.kb == reduced, "only what still fits");
            run.update(game, recovery, after(1700));
            check(game.kb == reduced, "a failed read cannot undo a cut as memory comes back");
            if (recovery == starting_server || drop == waiting_for_server) {
                run.update(game, waiting_for_server, after(4500));
                check(game.kb == reduced, "the reduction holds even when all the memory comes back");
            }
            run.update(game, waiting_for_server, card_with(4500, read_back));
            check(game.kb == reduced, "the first successful read keeps the reduction");
            game.make_pool();
            run.update(game, starting_level_load);
            check(game.pool_kb == reduced && game.coarse() == (meshes != own_map), "the smaller pool and its detail");
        };
        for (const auto meshes : {700 * mb, own_map})
            for (const auto read_back : {0u, 544u}) {
                check_drop(meshes, starting_server, starting_server, read_back);
                check_drop(meshes, starting_server, waiting_for_server, read_back);
                check_drop(meshes, waiting_for_server, waiting_for_server, read_back);
            }
        // Even a permitted increase may use only half the free memory. A guess of 544 MB gives nothing back.
        check(next_size(stock_kb, stock_kb, 700 * mb, after(1700), most_kb) == 850 * 1024, "no credit for an unreadable pool");
        // A late budget also has to lower a size chosen from the card's capacity alone.
        Game late{{}};
        Load fallback(late, 700 * mb, {0, 0, 0, 18 * gb, 544 * 1024}, {}, 0, 2048 * 1024);
        fallback.update(late, starting_server, after(1700));
        check(late.kb == 850 * 1024, "the first budget counts only the memory known to be free");
        // When the old heap alone was in the way, the map can still regain full detail.
        Game tight{{}};
        Load run(tight, 700 * mb, card_with(1500, 1896));
        run.update(tight, waiting_for_server);
        check(tight.kb == 1372 * 1024 && tight.coarse(), "only the old heap limits the map");
        run.update(tight, waiting_for_server, after(3396));
        check(tight.kb == map_kb(700 * mb, false) && !tight.coarse(), "only the map's own part comes back");
    }
}

// Asking the driver again is what takes time, so RAM and page file count at every update without it.
void ram_counts_between_two_tries_of_the_driver() {
    constexpr std::uint64_t meshes = 700 * mb;
    const auto unknown = [](std::uint64_t left, std::uint32_t pool_mb = 544) { return Memory{0, 0, 0, left * mb, pool_mb * 1024}; };
    // A card with 12 GB. No update sees Waiting for server.
    Game game{{}};
    Load run(game, meshes, unknown(5000), {}, 0, 2048 * 1024);
    check(game.kb == map_kb(meshes, false), "what the map needs");
    run.update(game, leaving_level, unknown(5000));
    check(run.asked == 1, "the driver is asked");
    for (int i = 0; i < 10; ++i) run.update(game, starting_server, unknown(800));
    check(run.asked == 1 && game.kb == 672 * 1024, "not again within 200 ms, and it has to fit all the same");
    run.update(game, 7, unknown(800));
    game.make_pool();
    run.update(game, starting_level_load);
    check(game.pool_kb == 672 * 1024 && game.coarse(), "straight on to Waiting for level");

    // How often it is asked: every 200 ms, and as the size is settled.
    Game slow{{}};
    Load often(slow, meshes, unknown(5000), {}, 0, 2048 * 1024);
    for (int i = 0; i < 125; ++i) often.update(slow, starting_server, unknown(5000));   // 2 seconds
    check(often.asked >= 9 && often.asked <= 11, "every 200 ms");
    const int before = often.asked;
    often.update(slow, waiting_for_server);
    check(often.asked == before + 1, "once as it is settled");
    for (int i = 0; i < 12; ++i) often.update(slow, waiting_for_server);
    check(often.asked == before + 1, "and not at every update after that");
    // That the game gives up the old heap in between is seen too.
    Game between{{}};
    Load seen(between, meshes, unknown(5000), {}, 0, 0);
    seen.update(between, leaving_level, unknown(5000));
    seen.update(between, starting_server, unknown(5000, 0));
    check(seen.asked == 1 && seen.sizing.last_pool.released && seen.sizing.last_pool.held_kb == 544 * 1024, "given up, and what it took");
}

// The game gives up the last heap before the first budget comes, or while only that heap is in the way.
void a_size_that_was_short_for_a_reason_that_ended() {
    constexpr std::uint64_t meshes = 700 * mb;
    const auto needs = map_kb(meshes, false), all = with_players_kb(needs, false);
    const Memory unknown{0, 0, 0, 18 * gb, 544 * 1024};
    // The first budget, whatever is known of the last heap by then: an 8 GB card, 4600 MB free.
    for (const bool settled : {false, true})
        for (const int heap : {0, 1, 2}) {
            auto now = card_with(4600, heap == 2 ? 544 : 0);
            now.pool_seen = heap != 1;
            Game game{{}};
            Load run(game, meshes, unknown);
            check(game.kb == stock_kb, "the card's size gives it the game's own");
            auto none = unknown;
            none.pool_kb = now.pool_kb;
            none.pool_seen = now.pool_seen;
            run.update(game, starting_server, none);
            if (settled) run.update(game, waiting_for_server, none);
            check(game.kb == stock_kb && game.coarse() == settled, "nothing to go by yet");
            game.ms += 200;
            run.update(game, waiting_for_server, now);
            check(game.kb == all && !game.coarse(), "as if it had been known as the load was asked for");
            check_overlap(game.kb, now.unused(), now.left);
            run.update(game, waiting_for_server, card_with(1000, 0));
            check(game.kb < needs && game.coarse(), "lowered for want of memory");
            run.update(game, waiting_for_server, now);
            check(game.kb < needs, "that is not the first budget any more");
        }
    // RAM and page file had it lowered before: that stays.
    {
        Game game{{}};
        auto low = unknown;
        low.left = 800 * mb;
        low.pool_kb = 0;
        Load run(game, meshes, unknown, {}, 0, 2048 * 1024);
        run.update(game, starting_server, low);
        check(game.kb == 672 * 1024, "by RAM and page file");
        run.update(game, waiting_for_server, card_with(4600, 0));
        check(game.kb == 672 * 1024 && game.coarse(), "a budget does not undo that");
        Load full(game, meshes, low, {}, 0, 2048 * 1024);
        full.update(game, waiting_for_server, card_with(4600, 0));
        check(game.kb == 672 * 1024, "nor as the load was asked for");
    }

    // From San Van, with the other players' room, to a custom map. The GPU keeps the heap for one update longer.
    const auto last = whole(stock_kb + players_kb);
    const auto with = [&](std::uint64_t free, std::uint32_t pool_kb) {
        auto now = card_with(free, 0);
        now.pool_kb = pool_kb;
        return now;
    };
    auto held = with(4144, 0);
    held.usage += last * 1024ull;   // given up by the game, and still in use
    auto still = held;
    still.pool_kb = last;
    const auto load = [&](Game& game) {
        Load run(game, meshes, {0, 0, 0, 18 * gb, last});
        run.update(game, starting_server, still);
        check(game.kb == 2072 * 1024, "with what that heap gives back");
        run.update(game, starting_server, held);
        check(game.kb == needs, "only the map's own part of it once it is given up");
        return run;
    };
    for (const int updates : {0, 1, 4}) {   // more in which it is still held, before the size is settled and after
        Game game{{}};
        auto run = load(game);
        for (int i = 0; i < updates; ++i) run.update(game, i < 2 ? starting_server : waiting_for_server, held);
        run.update(game, waiting_for_server, with(4144, 0));
        check(game.kb == needs && !game.coarse(), "the other players' room does not come back");
        run.update(game, waiting_for_server, with(4144, 0));
        run.update(game, 7);
        game.make_pool();
        run.update(game, starting_level_load);
        check(game.pool_kb == needs && game.lod == "1.5", "in full detail");
    }
    // From a big custom map, whose heap leaves too little beside it.
    for (const int updates : {1, 4}) {
        Game game{{}};
        Load run(game, meshes, with(1500, whole(1872 * 1024)));
        check(game.kb == 1372 * 1024, "what fits beside that heap");
        for (int i = 0; i < updates; ++i) run.update(game, i < 2 ? starting_server : waiting_for_server, with(1500, 0));
        run.update(game, waiting_for_server, with(1500, 0));
        check(game.kb == 1372 * 1024 && game.coarse(), "no less while the GPU still holds it");
        run.update(game, waiting_for_server, with(3396, 0));
        check(game.kb == needs && !game.coarse(), "the map's own part once it has let go");
    }
    // Something else takes memory meanwhile. It stays lowered when that comes back.
    auto low_commit = held;
    low_commit.left = 1000 * mb;
    for (const auto& pressure : {with(300, 0), low_commit}) {
        Game game{{}};
        auto run = load(game);
        run.update(game, starting_server, pressure);
        const auto lowered = game.kb;
        check(lowered < needs, "lowered");
        run.update(game, starting_server, with(4144, 0));
        run.update(game, waiting_for_server, with(6000, 0));
        check(game.kb == lowered && game.coarse(), "and it stays so");
    }

    // Whatever the readings: a size that grows after the heap was given up keeps every limit without it.
    const std::uint64_t frees[] = {300, 900, 1700, 3000, 4144, 6000}, lefts[] = {900, 2500, 3500, 6000, 18000};
    for (const bool limited : {false, true})
        for (const std::uint64_t of : {0ull, 53ull, 700ull, 1909ull})
            for (const bool budget_at_first : {false, true})
                for (const auto a : frees)
                    for (const auto b : frees)
                        for (const auto c : frees)
                            for (const auto left_b : lefts)
                                for (const auto left_c : lefts) {
                                    Sizing sizing{of * mb};
                                    auto now = with(a, last);
                                    now.limited = limited;
                                    if (!budget_at_first) now.budget = now.usage = now.reported = 0;
                                    auto kb = sizing.first(now, 0);
                                    for (const auto& [free, left] : {std::pair{b, left_b}, std::pair{c, left_c}}) {
                                        now = with(free, 0);
                                        now.limited = limited;
                                        now.left = left * mb;
                                        const bool first_budget = !sizing.by_budget;
                                        const auto next = sizing.next(kb, now, Step::measure);
                                        check_overlap(next, now.unused(), now.left);
                                        check(next <= (limited ? most_shared_kb : most_kb), "within its bounds");
                                        if (next > kb) {
                                            check(next <= half_free_kb(now.budget, now.usage, 0), "half of what is free");
                                            check(whole(next) * 1024ull + kept_free <= now.left, "2 GB over");
                                            check(first_budget || next <= map_kb(of * mb, limited), "only the map's own part");
                                        }
                                        kb = next;
                                    }
                                }
}

// A big map after one of the game's own, by a player's log (2026-12-31, an 8 GB card): 501 MB of meshes, 288 MB free as it was
// asked for and 1202 MB at the last look at the last map's pool. The map got 866 MB of the 1272 it needs, and there was room.
void the_map_keeps_its_part_as_the_heap_goes() {
    constexpr std::uint64_t meshes = 501 * mb;
    const auto with = [](std::uint64_t free, std::uint32_t pool_mb) {
        constexpr std::uint64_t budget = 7256 * mb;
        return Memory{budget, budget - free * mb, budget, 18907 * mb, pool_mb * 1024};
    };
    const auto needs = map_kb(meshes, false);
    check(needs / 1024 == 1271, "what it needs");
    constexpr std::uint32_t part = 873 * 1024;   // half of what is free with the last pool gone
    // For a map needing 820 MB, the difference between 873 and 601 MB decides the level of detail.
    constexpr auto smaller = 200 * mb;
    const auto full_detail = map_kb(smaller, false);
    Game game_with_room{{}};
    Load medium(game_with_room, smaller, with(288, 544));
    medium.update(game_with_room, leaving_level, with(1202, 544));
    check(game_with_room.kb == part && full_detail / 1024 == 820, "room for the map and some players");
    medium.update(game_with_room, starting_server, with(1202, 0));
    medium.update(game_with_room, waiting_for_server);
    check(game_with_room.kb == full_detail && !game_with_room.coarse(), "give up just the extra room for players");
    game_with_room.make_pool();
    medium.update(game_with_room, starting_level_load);
    check(game_with_room.pool_kb == full_detail && !game_with_room.coarse(), "the map still has full detail");

    for (const bool known : {true, false})   // its meshes
        for (const int held : {1, 3, 8}) {   // updates in which the GPU still holds the heap the game has given up
            Game game{{}};
            Load run(game, known ? meshes : 0, with(288, 544));
            check(game.kb == stock_kb, "a full card as it is asked for");
            run.update(game, leaving_level, with(1202, 544));
            check(game.kb == part, "what there is room for as the last map goes");
            for (int i = 0; i < held; ++i) run.update(game, i < 2 ? starting_server : waiting_for_server, with(1202, 0));
            for (const unsigned state : {6u, 6u, 7u}) run.update(game, state);
            game.make_pool();
            run.update(game, starting_level_load);
            check(game.pool_kb == part && game.coarse() == known, "not less for the heap that is about to go");

            // What takes memory meanwhile still counts, and it stays so.
            Game less{{}};
            Load tight(less, known ? meshes : 0, with(288, 544));
            tight.update(less, starting_server, with(1202, 544));
            tight.update(less, starting_server, with(1202, 0));
            tight.update(less, waiting_for_server, with(700, 0));
            check(less.kb == 572 * 1024, "it has to fit beside what is there");
            tight.update(less, waiting_for_server, with(1746, 0));
            check(less.kb == 572 * 1024, "and does not come back");
            // Nor does a look without an answer from the driver take it.
            Game silent{{}};
            Load missed(silent, known ? meshes : 0, with(288, 544));
            missed.update(silent, starting_server, with(1202, 544));
            missed.update(silent, starting_server, Memory{0, 0, 0, 18907 * mb, 0});
            check(silent.kb == part, "kept without a budget");
            missed.update(silent, waiting_for_server, with(1202, 0));
            check(silent.kb == part, "and with the next one");
        }

    // With room for others besides, only that is taken back.
    Game roomy{{}};
    Load all(roomy, meshes, with(2796, 544));
    all.update(roomy, starting_server, with(3727, 544));
    check(roomy.kb == with_players_kb(needs, false), "room for everyone");
    all.update(roomy, starting_server, with(2600, 0));
    check(roomy.kb == 1300 * 1024, "nothing counted on for the others");
    all.update(roomy, waiting_for_server, with(2000, 0));
    check(roomy.kb == needs && !roomy.coarse(), "but the map has all it needs");

    // The last map was one of the game's own with room for others: that pool is in the way for longer than the size is measured.
    Game after{{}};
    Load beside(after, meshes, with(0, 1144));
    beside.update(after, leaving_level, with(602, 1144));
    beside.update(after, waiting_for_server, with(602, 0));
    check(after.kb == stock_kb && after.coarse(), "the game's own size on a full card");
}

// A Mac with 16 GB, of whose RAM Wine gives only the free pages as left. The map gets what it did before those counted, and
// only the other players' room goes by them.
void a_mac_has_more_ram_than_wine_says() {
    const auto mac = [](std::uint64_t free, std::uint64_t left, std::uint32_t pool_mb, bool reported = true) {
        constexpr std::uint64_t budget = 11800 * mb;
        Memory now{0, 0, 0, left * mb, pool_mb * 1024, false, true, true, true};
        if (reported) now.budget = now.reported = budget, now.usage = budget - free * mb;
        return now;
    };
    // The card only has room for the full map later in the load. Wine still reports 1 GB of free pages.
    for (const std::uint32_t pool : {1600u, 0u}) {
        Game late{{}};
        Load run(late, 1909 * mb, mac(1024, 1024, 1600));
        check(late.kb == 896 * 1024, "limited by video memory at first");
        run.update(late, starting_server, mac(4096, 1024, pool));
        run.update(late, waiting_for_server, mac(4096, 1024, 0));
        check(late.kb == most_shared_kb && !late.coarse(), "the map can grow as video memory comes back");
    }
    for (const std::uint64_t meshes : {own_map, 53 * mb, 700 * mb, 1909 * mb}) {
        const auto needs = map_kb(meshes, true);
        for (const std::uint64_t left : {0, 300, 1024, 1400, 1800})
            for (const bool reported : {true, false}) {
                Game game{{}};
                Load run(game, meshes, mac(4000, left, 544, reported), {}, 0, 2048 * 1024);
                check(game.kb == needs, "all the map needs as it is asked for");
                run.update(game, leaving_level, mac(4000, left, 544, reported));
                run.update(game, starting_server, mac(4000, left, 0, reported));
                for (const unsigned state : {6u, 6u, 6u, 7u}) run.update(game, state);
                game.make_pool();
                run.update(game, starting_level_load);
                check(game.pool_kb == needs && !game.coarse(), "and to the end");
            }
        // Room for others only by what Wine gives as left, 2 GB kept.
        const auto roomy = first_size(meshes, mac(4000, 6000, 544));
        check(roomy.kb == with_players_kb(needs, true) && roomy.floor_kb == needs, "all of their room");
        check(next_size(roomy.floor_kb, roomy.kb, meshes, mac(4000, 1800, 0)) == needs, "taken back, and nothing of the map's part");
        // Video memory counts as on any card.
        const auto tight = first_size(meshes, mac(900, 300, 1600));
        check(tight.kb == std::min(needs, 772u * 1024), "what fits beside the last pool");
        // A Steam Deck's RAM is what it says.
        auto deck = mac(4000, 700, 544);
        deck.free_pages_only = false;
        check(first_size(meshes, deck).kb == std::min(needs, 572u * 1024), "it has to fit there");
    }
}

// A card whose memory is the PC's RAM, and nothing known of the map, of the budget, or of either.
void the_shared_memory_limit_without_a_budget() {
    const auto reading = [](std::uint64_t left, bool reported) {
        constexpr std::uint64_t budget = 11800 * mb;
        return Memory{reported ? budget : 0, 0, reported ? budget : 0, left, 0, false, true};
    };
    constexpr std::uint32_t by_size = 2048 * 1024;   // what a card with 11800 MB gets
    for (const std::uint64_t meshes : {0ull, 53ull, 700ull, 5000ull}) {
        const auto kb = by_card_kb(by_size, meshes * mb, true, 18 * gb);
        check(kb <= most_shared_kb && kb == (meshes ? map_kb(meshes * mb, true) : most_shared_kb), "never over its limit");
        Game game{{}};
        Load run(game, meshes * mb, reading(3000 * mb, false), {}, 0, by_size);
        check(game.kb == kb, "as the load is asked for");
        for (const unsigned state : {5u, 5u, 6u, 6u}) run.update(game, state);
        check(game.kb == kb && !game.coarse(), "and without a budget to the end");
        for (const std::uint64_t left : {3000 * mb, 18 * gb}) {
            Game late{{}};
            Load found(late, meshes * mb, reading(left, false), {}, 0, by_size);
            found.update(late, starting_server, reading(left, false));
            found.update(late, waiting_for_server, reading(left, true));
            check(late.kb <= most_shared_kb && late.kb >= kb && !late.coarse(), "nor with one that comes late");
        }
    }
    check(by_card_kb(by_size, 0, false, 18 * gb) == by_size, "any other card is as before");
    Game manual{{}};
    Load chosen(manual, 0, reading(3000 * mb, false), {}, 2000 * 1024, by_size);
    for (const unsigned state : {5u, 6u, 6u}) chosen.update(manual, state);
    check(manual.kb == 2000 * 1024, "a size that was chosen can be over it");
}

void adapter_discovery() {
    // Same low half, different high halves. A partial LUID match must not count.
    constexpr std::uint64_t a = 0x100000007ull, b = 0x200000007ull;
    struct Device {
        std::uint64_t luid{};
        std::uint64_t id() const { return luid; }
    };
    AdapterCache<Device> cache;
    int attempts{};
    const auto lookup = [&](std::uint64_t target, std::uint64_t found, std::uint64_t ms, Step action = Step::measure) {
        return cache.refresh(target, action, ms, [&] { ++attempts; return Device{found}; });
    };
    check(lookup(0, a, 0) && cache.card.id() == a, "before the renderer reports a card, use the fallback");
    check(!lookup(0, b, 1) && attempts == 1, "do not repeatedly enumerate the fallback");
    check(lookup(a, a, 2) && !lookup(a, a, 3) && attempts == 2, "the renderer confirmed the first card");
    check(lookup(b, b, 4) && cache.card.id() == b, "another adapter can be selected immediately");
    check(!lookup(0, a, 5) && !cache.card.id(), "losing the renderer does not restore the fallback");

    Sizing sizing{1909 * mb};
    const auto initial = sizing.first(card_with(6144, 544), 0);
    check(initial == 3344 * 1024 && sizing.last_pool.held_kb, "the first card allowed a larger pool");
    check(lookup(a, a, 10) && !lookup(b, a, 11) && !cache.card.id(), "a mismatched result invalidates the old card");
    const auto stock = sizing.new_card({}, 0);
    check(stock == stock_kb && !sizing.last_pool.held_kb && !sizing.by_budget && !sizing.pressed,
          "no size, heap or pressure carries over while waiting for the correct card");
    check(!lookup(b, b, 210) && !cache.card.id(), "a failed lookup stays pending");
    check(lookup(b, b, 211) && cache.card.id() == b, "a later lookup retries the same renderer");
    const auto waiting = sizing.new_card({0, 0, 0, 18 * gb, 544 * 1024, false, true}, 0);
    auto memory = card_with(4096, 544);
    memory.limited = true;
    check(waiting == stock_kb && sizing.next(waiting, memory, Step::settle) == most_shared_kb,
          "the driver can report a budget after identification");

    attempts = 0;
    for (unsigned i = 0; i < 24; ++i) {
        lookup(a, 0, 300 + 20 * i);
        check(!cache.card.id(), "unavailable adapter cannot fall back to the larger GPU");
    }
    check(attempts == 3, "adapter enumeration retried too often");
    check(!lookup(a, b, 780, Step::settle) && attempts == 4 && !cache.card.id(), "retry immediately at settlement");
    check(lookup(b, b, 781), "a new adapter does not wait for the old retry timer");
    check(!lookup(a, 0, 782) && lookup(a, a, 783, Step::settle), "settlement can resolve the pending adapter");
}

void when_the_rendering_card_changes() {
    const auto before = card_with(6144, 544);
    for (const auto meshes : {0 * mb, 700 * mb, 1909 * mb}) {
        for (const auto pool : {0u, 544u}) {
            Sizing sizing{meshes};
            const auto initial = sizing.first(before, 0);
            check(initial > most_shared_kb, "the first adapter allowed more than the shared limit");
            auto actual = card_with(4096, pool);
            actual.limited = true;
            const auto measured = sizing.next(initial, actual, Step::measure);
            actual.pool_kb = 0;
            check(measured == most_shared_kb && sizing.next(measured, actual, Step::settle) == most_shared_kb,
                  "the rendering card's limit applies even after measuring on another card");
        }
    }
    // Even two cards of the same kind have separate budgets. No reading of the old heap
    // can add to the 1600 MB free on the new adapter, including one that succeeds later.
    for (const bool seen : {true, false}) {
        Sizing sizing{700 * mb};
        sizing.first(before, 0);
        auto actual = card_with(1600, 544);
        actual.pool_seen = seen;
        const auto measured = sizing.new_card(actual, 0);
        check(measured == 800 * 1024 && !sizing.last_pool.held_kb, "the new card gets no credit for the old heap");
        actual.pool_seen = true;
        check(sizing.next(measured, actual, Step::recheck) == measured, "a later read cannot give that credit back");
    }
    Sizing missing{1909 * mb};
    missing.first(before, 0);
    const Memory unknown{0, 0, 0, 18 * gb, 544 * 1024, false, true};
    check(missing.new_card(unknown, 2048 * 1024) == most_shared_kb, "the new card's fallback is capped");
    const auto stock = missing.new_card(unknown, 0);
    check(stock == stock_kb && !missing.by_budget, "no budget or fallback on the new card");
    auto late = card_with(1600, 544);
    late.limited = true;
    check(missing.next(stock, late, Step::settle) == 800 * 1024, "the first budget is the new card's alone");
}

// That the new pool cannot be read at one look does not end the looks at it.
void the_new_pool_is_looked_for() {
    constexpr std::uint64_t meshes = 700 * mb;
    const auto high = card_with(3900, 544);
    const auto all = with_players_kb(map_kb(meshes, false), false);
    // The size was taken, and the level it loads names the game's own 520 MB.
    const auto settled = [&](Game& game) {
        Load run(game, meshes, high);
        run.update(game, 6);
        check(run.size.taken() && game.kb == all && !game.coarse(), "room for its meshes, as far as is known");
        game.pool_kb = stock_kb;
        return run;
    };
    Game readable{{}};
    auto run = settled(readable);
    run.update(readable, 8);
    check(readable.coarse() && run.stage == Stage::none, "seen at the first look");

    Game once{{}};
    run = settled(once);
    once.unreadable = 1;
    run.update(once, 8);
    check(!once.coarse() && run.stage == Stage::making, "not seen: looked at again");
    run.update(once, 8);
    check(once.coarse() && run.stage == Stage::none, "at the next update");

    Game not_yet{{}};
    run = settled(not_yet);
    not_yet.pool_kb = 0;
    run.update(not_yet, 8);
    not_yet.unreadable = 1;
    run.update(not_yet, 8);
    check(run.stage == Stage::making, "neither there nor seen");
    not_yet.pool_kb = stock_kb;
    run.update(not_yet, 9);
    check(not_yet.coarse() && run.stage == Stage::none, "there");

    // Seen only after a while, up to when the map is played.
    Game slow{{}};
    run = settled(slow);
    slow.unreadable = 500;   // 8 seconds
    for (int i = 0; i < 500; ++i) run.update(slow, i < 100 ? 8u : 13u);
    check(run.stage == Stage::making && !slow.coarse() && slow.unreadable == 0, "still looked for");
    run.update(slow, 13);
    check(slow.coarse() && run.stage == Stage::none, "seen in the end");

    // Never: counted as no more than the game's own after 10 seconds, and not looked for any longer.
    Game never{{}};
    run = settled(never);
    never.pool_kb = all;
    never.unreadable = 100'000;
    const auto from = never.ms;
    while (run.stage != Stage::none && never.ms - from < 60'000) run.update(never, 13);
    check(never.ms - from >= PoolLook::look_for_ms && never.ms - from < PoolLook::look_for_ms + 100, "for 10 seconds");
    check(never.coarse(), "nothing says that its meshes fit");
    const auto looks = never.unreadable;
    for (int i = 0; i < 100; ++i) run.update(never, 13);
    check(never.unreadable == looks, "and that is all");

    for (const unsigned active : {level_active, sublevel_active}) {
        Game empty{{}};
        run = settled(empty);
        empty.pool_kb = 0;
        for (int i = 0; i < 700; ++i) run.update(empty, starting_level_load);
        check(run.stage == Stage::making && !empty.coarse(), "a long load can still make a pool");
        const auto start = empty.ms;
        while (empty.ms - start < PoolLook::look_for_ms) run.update(empty, active);
        check(run.stage == Stage::making, "count from the first active look");
        run.update(empty, active);
        check(run.stage == Stage::none && empty.coarse(), "give up on an empty pool once active");
        const auto writes = empty.tried.size();
        run.update(empty, active);
        check(empty.tried.size() == writes, "no more writes at every update");
    }

    // A load that came to nothing.
    Game gone{{}};
    run = settled(gone);
    gone.unreadable = 10;
    run.update(gone, 8);
    for (const unsigned state : {4u, 4u, 1u, 14u, 5u, 24u}) run.update(gone, state);
    check(gone.unreadable == 9, "not looked for on the title screen");

    // On into a sublevel, which is played as well.
    Game sublevel{{}};
    run = settled(sublevel);
    sublevel.unreadable = 8;
    for (const unsigned state : {8u, 10u, 13u, 16u, 17u, 18u, 20u, 21u}) run.update(sublevel, state);
    check(sublevel.unreadable == 0 && run.stage == Stage::making, "looked for all along");
    run.update(sublevel, 21);
    check(sublevel.coarse() && run.stage == Stage::none, "and seen there");

    // The 10 seconds are without a break.
    using Found = PoolLook::Found;
    PoolLook look;
    const auto unseen = [&](std::uint64_t from_ms, std::uint64_t to_ms) {   // 100 looks in that time
        bool all_unreadable = true;
        for (std::uint64_t i = 0; i <= 100; ++i) {
            const auto at = from_ms + (to_ms - from_ms) * i / 100;
            if (look.look(std::nullopt, at, starting_level_load) != Found::unreadable) all_unreadable = false;
        }
        return all_unreadable;
    };
    check(unseen(1000, 10'999), "not yet 10 seconds");
    check(look.look(0u, 11'000, starting_level_load) == Found::not_yet && unseen(12'000, 21'999), "read in between");
    check(look.look(std::nullopt, 22'000, starting_level_load) == Found::given_up, "10 seconds");
    // Nor are they over after a look or two, with a game that stood still.
    PoolLook still;
    check(still.look(std::nullopt, 0, level_active) == Found::unreadable &&
          still.look(std::nullopt, 60'000, level_active) == Found::unreadable, "looked at twice");
    check(still.look(stock_kb, 60'016, level_active) == Found::made, "and there it is");
    PoolLook never_there;
    int looks_made = 1;
    while (never_there.look(std::nullopt, static_cast<std::uint64_t>(looks_made) * 5000, level_active) != Found::given_up &&
           looks_made < 1000) ++looks_made;
    check(looks_made == PoolLook::look_times, "but not for ever");
    check(detail_kb(Found::made, all) == all && detail_kb(Found::given_up, 0) == stock_kb, "what the detail goes by");
}

// Setting the detail can fail as well. What the map needs stays wanted, and the game's own value is kept until the game has
// it back.
void a_change_of_detail_that_fails() {
    using Did = Detail::Did;
    constexpr std::uint64_t meshes = 700 * mb;
    const auto low = card_with(1500, 544), high = card_with(3900, 544);
    const auto times = [](const Load& run, Did did) { return std::count(run.said.begin(), run.said.end(), did); };

    for (int failing = 0; failing <= 3; ++failing) {
        // Lowered for a pool that is too small, whatever was set.
        Game small{{}};
        Load lower(small, meshes, high);
        lower.update(small, 6);
        small.pool_kb = stock_kb;
        small.lod_fails = failing;
        lower.update(small, 8);
        check(small.coarse() == !failing && lower.stage == Stage::none, "at once, or not yet");
        for (int i = 0; i < 4; ++i) {
            check(times(lower, Did::lowered) == (small.coarse() ? 1 : 0), "said once it is so");
            lower.every_2_seconds(small);
        }
        check(small.coarse() && lower.detail.own == "1.5", "lowered in the end, with the game's value kept");
        check(times(lower, Did::failed) == failing && times(lower, Did::lowered) == 1, "tried until it worked");

        // Put back once there is room.
        Game roomy{{}};
        roomy.lod = lowered_text;
        Load restore(roomy, meshes, low, Detail{true, "1.5", true});
        restore.update(roomy, 14, high);
        roomy.lod_fails = failing;
        restore.update(roomy, 6);
        roomy.make_pool();
        for (int i = 0; i < 4; ++i) {
            check(times(restore, Did::restored) == (roomy.coarse() ? 0 : 1), "not said before it is so");
            check(!roomy.coarse() || restore.detail.own == "1.5", "the game's value is kept until then");
            if (i) restore.every_2_seconds(roomy);
            else restore.update(roomy, 8);
        }
        check(roomy.lod == "1.5" && !restore.detail.own, "back in the end");
        check(times(restore, Did::failed) == failing && times(restore, Did::restored) == 1, "tried until it worked");
    }

    // The graphics quality sets another value meanwhile: that is the game's own then.
    Game quality{{}};
    Load run(quality, meshes, low);
    run.update(quality, 6);
    check(quality.coarse(), "lowered");
    quality.lod = "1.25";
    run.every_2_seconds(quality);
    check(quality.coarse() && run.detail.own == "1.25" && times(run, Did::lowered) == 1, "lowered again, and not said again");
    quality.lod_fails = 1;
    run.want(quality, false);
    check(quality.coarse() && run.detail.own == "1.25", "not put back yet");
    quality.lod = "1.4";
    run.every_2_seconds(quality);
    check(quality.lod == "1.4" && !run.detail.own, "nothing to put back any more");
    run.every_2_seconds(quality);
    check(quality.lod == "1.4", "and left alone from then on");

    // One whose own value is 1 is chosen while ours is set: that is the one that stays, not the one before it.
    {
        using namespace dingosdk::mesh_detail;
        check(value_of(lowered_text) == lowered && lowered > value_of("1") && lowered < 1.01F, "as good as 1, and told from it");
        check(value_of("1.25") == 1.25F && value_of("1,25") == 0.0F && value_of("1.25x") == 0.0F && value_of("nan") == 0.0F,
              "only a complete finite number with the named setting's decimal point");
    }
    for (const bool seen : {false, true}) {
        Game weaker{{}};
        Load on(weaker, meshes, low);
        on.update(weaker, 6);
        check(weaker.coarse() && on.detail.own == "1.5", "lowered");
        weaker.lod = "1";
        if (seen) {
            on.every_2_seconds(weaker);
            check(weaker.lod == "1" && !on.detail.own, "as coarse by itself");
        }
        on.want(weaker, false);
        on.every_2_seconds(weaker);
        check(weaker.lod == "1" && !on.detail.own, "nor is the last one's put back for the next map");
    }

    // As low by itself: nothing to do, until the graphics quality raises it.
    Game plain{{}};
    plain.lod = "1";
    Load already(plain, meshes, low);
    already.update(plain, 6);
    check(already.said.empty() && !already.detail.own, "as low already");
    plain.lod = "1.5";
    already.every_2_seconds(plain);
    check(plain.coarse() && already.detail.own == "1.5", "lowered when it is not any more");
    plain.lod = "0.8";
    already.every_2_seconds(plain);
    already.want(plain, false);
    check(plain.lod == "0.8", "coarser than ours: the game's own, and it stays");

    // A try that is said to have failed and did change it, and one that cannot be read.
    std::optional<std::string> value = "1.5";
    bool honest = false;
    Detail detail{true, {}, false};
    const auto apply = [&] {
        return detail.apply([&] { return value; }, [&](const std::string& to) { value = to; return honest; }).did;
    };
    check(apply() == Did::failed && value == lowered_text && detail.own == "1.5", "the game's value is kept all the same");
    check(apply() == Did::lowered && apply() == Did::nothing, "found to be lowered");
    value.reset();
    detail.coarser = false;
    check(apply() == Did::failed && !value && detail.own == "1.5", "not touched while it cannot be read");
    value = lowered_text;
    check(apply() == Did::failed && value == "1.5" && detail.own == "1.5", "put back, but said to have failed");
    check(apply() == Did::restored && value == "1.5" && !detail.own, "found to be back");
    honest = true;
    check(apply() == Did::nothing, "and that is all");
}

// The game's own maps: its own pool for their meshes, and other players' room over it where that fits.
void on_the_games_own_maps() {
    constexpr std::uint64_t plenty = 18 * gb, budget = 7200 * mb;
    const auto with = [](std::uint64_t free, std::uint32_t pool_mb, std::uint64_t left, bool limited = false) {
        return Memory{budget, budget - free * mb, budget, left, pool_mb * 1024, false, limited};
    };
    constexpr auto all = stock_kb + players_kb;
    for (const bool limited : {false, true}) {
        check(map_kb(own_map, limited) == stock_kb, "their meshes need no more than the game gives them");
        const auto roomy = first_size(own_map, with(3000, 544, plenty, limited));
        check(roomy.kb == all && roomy.floor_kb == stock_kb, "all of the other players' room");
    }
    // However much is free: not half of it, as on a custom map whose meshes are not known.
    const Memory big{24 * gb, 2 * gb, 24 * gb, 64 * gb, whole(stock_kb), false, false};
    check(first_size(own_map, big).kb == all && first_size(0, big).kb > all, "no more than that on a big card");
    // Beside a big custom map's pool: what fits, and all of it once there is room, or none again.
    const auto part = first_size(own_map, with(900, 1600, plenty));
    check(part.kb == (900 - 128) * 1024 && part.floor_kb == stock_kb, "a part");
    check(next_size(part.floor_kb, part.kb, own_map, with(1500, 1600, plenty)) == all, "all of it as the last map goes");
    check(next_size(part.floor_kb, part.kb, own_map, with(300, 1600, plenty)) == stock_kb, "or taken back");
    check(first_size(own_map, with(300, 544, plenty)).kb == stock_kb, "a full card: the game's own");
    check(first_size(own_map, with(3000, 544, 1 * gb)).kb == stock_kb, "RAM and page file full: the game's own");
    // Integrated graphics with little RAM free: nothing is taken from the page file for other players.
    check(first_size(own_map, {4 * gb, 4 * gb, 7 * gb, 6 * gb, whole(stock_kb), true, false}).kb == stock_kb, "integrated graphics");
    // No budget reported: the game's own, however big the card, until there is one.
    check(by_card_kb(most_kb, own_map, false, plenty) == stock_kb && by_card_kb(0, own_map, false, plenty) == stock_kb,
          "by the card's size");
    const auto late = late_floor_kb(stock_kb, own_map, with(3000, 544, plenty));
    check(late == stock_kb && next_size(late, stock_kb, own_map, with(3000, 544, plenty)) == all, "a budget that comes late");
    // Their detail stays the game's, whatever pool there is: not taken, not seen, or smaller by the level's own data.
    for (const std::uint32_t kb : {0u, 300u * 1024, stock_kb, all})
        check(!short_of_room(kb, own_map, false) && !short_of_room(kb, own_map, true), "never coarser");
    check(!coarser_as_settled(PoolSize{all, stock_kb, false}, own_map, false), "nor when the game did not take the size");
    for (std::uint64_t free = 0; free < 7200; free += 53)
        for (const std::uint32_t pool_mb : {0u, 544u, 1600u, 3608u}) {
            const auto now = with(free, pool_mb, plenty);
            const auto kb = first_size(own_map, now).kb;
            check(kb >= stock_kb && kb <= all, "within its bounds");
            check(kb == stock_kb || kb * 1024ull + spare <= free * mb, "more than the game's own only where it fits beside the last pool");
        }
}

// When that is measured, by the states a client goes through (client_state.h).
void when_it_is_measured() {
    for (unsigned state = 0; state <= 26; ++state) {
        check(step(Stage::none, state) == Step::nothing, "no load was asked for");
        const auto leaving = step(Stage::leaving, state), making = step(Stage::making, state);
        check((leaving == Step::measure) == (state == 14 || state == 5), "while the last map goes");
        check((leaving == Step::settle) == (state >= 6 && state <= 12), "and settled from then on");
        check(leaving != Step::look && making != Step::measure && making != Step::settle, "one after the other");
        check((making == Step::look) == ((state >= 8 && state <= 13) || (state >= 16 && state <= 21)),
              "the new pool is there once the level's load has started, and in a sublevel");
        check((making == Step::recheck) == (state == 6), "checked again only before the new pool can be there");
        check(measures(leaving, state) == (state == 14 || state == 5 || state == 6) && measures(making, state) == (state == 6),
              "nothing is measured from Waiting for level on");
    }
    // Whole loads: what is done at each update, in order (m: measured, s: settled, l: looked at).
    const auto load = [](std::initializer_list<unsigned> states) {
        std::string done;
        auto stage = Stage::leaving;
        for (const auto state : states) switch (step(stage, state)) {
            case Step::measure: done += 'm'; break;
            case Step::settle: done += 's'; stage = Stage::making; break;
            case Step::recheck: done += 'c'; break;
            case Step::look: done += 'l'; stage = Stage::none; break;
            case Step::nothing: done += '.'; break;
        }
        return done;
    };
    check(load({13, 13, 14, 14, 5, 5, 5, 6, 7, 7, 8, 8, 9, 10, 11, 12, 13, 13}) == "..mmmmms..l.......", "from a map");
    check(load({13, 14, 5, 6, 6, 6, 7, 8}) == ".mmscc.l", "checked again for as long as it waits for the server");
    check(load({13, 5, 7, 8, 9, 13}) == ".msl..", "with states that no update ended in");
    check(load({13, 14, 9, 9, 13}) == ".msl.", "even most of them");
    check(load({4, 5, 6, 7, 8, 13}) == ".ms.l.", "from the title screen");
    check(load({13, 13, 21, 13}) == "....", "a load the game did not take");
}
} // namespace

int main() {
    try {
        whose_memory_it_is();
        what_a_map_gets();
        on_integrated_graphics();
        with_other_players();
        their_room_has_to_fit();
        from_one_map_to_the_next();
        when_the_game_does_not_take_it();
        when_something_else_sets_it();
        a_small_increase_can_restore_detail();
        detail_goes_by_the_pool_there_is();
        detail_whoever_chose_the_size();
        a_load_that_does_not_come();
        the_last_pool_was_not_seen();
        the_last_pool_is_not_seen_any_more();
        two_maps_share_the_card();
        a_crowd_changes_maps();
        two_busy_map_changes();
        travel_stays_on_one_adapter();
        the_last_budget_before_the_new_pool();
        when_the_heap_is_gone();
        memory_that_goes_while_waiting_for_the_server();
        the_last_pool_becomes_unreadable();
        ram_counts_between_two_tries_of_the_driver();
        a_size_that_was_short_for_a_reason_that_ended();
        the_map_keeps_its_part_as_the_heap_goes();
        a_mac_has_more_ram_than_wine_says();
        the_shared_memory_limit_without_a_budget();
        adapter_discovery();
        when_the_rendering_card_changes();
        the_new_pool_is_looked_for();
        a_change_of_detail_that_fails();
        on_the_games_own_maps();
        when_it_is_measured();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "mesh pool policy: %s\n", error.what());
        return 1;
    }
    std::puts("mesh pool policy tests passed");
}
