#pragma once
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace dingosdk::launcher_app {
// What the launcher runs on: Windows, or Wine on Linux (Proton) or on macOS.
enum class HostSystem { windows, wine_linux, wine_macos };
// This PC's memory, in bytes: its RAM, how much all programs together can hold (RAM and page file, or swap), and how
// much of that is free now (0: not known).
struct PcMemory {
    std::uint64_t ram{}, room{}, free{};
    HostSystem system{HostSystem::windows};
};
// Advice for a PC that has too little for the game with mods, or too little of it left; empty when there is enough.
// skate. commits about 9 GB with no mods and 11 to 12 GB with many. 2.1.1's out-of-memory exits (3,300 reports) were
// nearly all PCs of 16 GB of RAM or less whose RAM and page file together were within a few GB of full (2026-10-21).
inline std::string memory_advice(const PcMemory& pc) {
    // (The game's 12 GB and Windows' own few.)
    constexpr std::uint64_t gigabyte = 1ull << 30, enough_ram = 12 * gigabyte, enough_room = 18 * gigabyte;
    // (The game's 12 GB, and what changing maps or applying mods while it runs takes on top. A PC with 16 GB of RAM
    // that had 13 GB left before the game began was down to 1 GB in its first map.)
    constexpr std::uint64_t enough_free = 14 * gigabyte;
    const auto rounded = [](std::uint64_t bytes) { return (bytes + gigabyte / 2) / gigabyte; };
    // (A Steam Deck comes with little swap, and there it is the player who makes it bigger. macOS sees to its own.)
    const bool windows = pc.system == HostSystem::windows;
    const std::string_view reserve = windows ? "page file" : "swap",
        more = windows ? " let Windows manage the page file size," : pc.system == HostSystem::wine_linux ? " make the swap file bigger," : "";
    if (pc.ram < enough_ram || pc.room < enough_room)
        return std::format("This PC has {} GB of RAM and room for {} GB with its {}; skate. needs about 12 GB with mods "
                           "and may close when it runs out. Close other apps,{} and use fewer mods.",
                           rounded(pc.ram), rounded(pc.room), reserve, more);
    if (pc.free && pc.free < enough_free)
        return std::format("This PC has {} GB of its memory and {} free; skate. needs about 12 GB with mods, more while maps "
                           "change, and may close when it runs out. Close other apps before you play,{} and use fewer mods.",
                           rounded(pc.free), reserve, more);
    return {};
}
}
