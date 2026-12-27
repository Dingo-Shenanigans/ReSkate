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
    check(!linux_shares_ram({amd, 0x15bf, 512 * mb, 7950 * mb}), "as Windows shows one: known by its size (budget_of)");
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
} // namespace

int main() {
    try {
        whose_memory_it_is();
        what_a_map_gets();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "mesh pool policy: %s\n", error.what());
        return 1;
    }
    std::puts("mesh pool policy tests passed");
}
