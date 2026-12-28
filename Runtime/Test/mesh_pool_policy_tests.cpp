// Whose memory is really the PC's RAM, and what a custom map's meshes get there (mesh_pool_policy.h), with the numbers
// Linux's driver and DXVK give for a Steam Deck and for cards of their own memory.
#include "Runtime/mesh_pool_policy.h"
#include <cstdio>
#include <stdexcept>

namespace {
using namespace dingosdk::mesh_pool_policy;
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
} // namespace

int main() {
    try {
        whose_memory_it_is();
        what_a_map_gets();
        on_integrated_graphics();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "mesh pool policy: %s\n", error.what());
        return 1;
    }
    std::puts("mesh pool policy tests passed");
}
