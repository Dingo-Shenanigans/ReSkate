#pragma once

#include <algorithm>
#include <cstdint>

// What the pool for a custom map's meshes (client_tick.cpp, mesh_pool) goes by that can be told without the card at
// hand: whether a card's memory is really the PC's RAM, and how much of it a map gets.
namespace dingosdk::mesh_pool_policy {
// In KiB: the game's own pool, the most the engine holds (client_tick.cpp says why), and the most for a map where the
// card's memory is the PC's RAM and there is little of it.
inline constexpr std::uint32_t stock_kb = 532960, most_kb = 3584u * 1024u, most_shared_kb = 1280u * 1024u;

// A card as DXGI describes it: whose it is, and its own and its shared memory in bytes.
struct CardFacts { std::uint32_t vendor{}, device{}; std::uint64_t own{}, shared{}; };

// Under Linux, whether a card is the GPU inside an AMD processor (a Steam Deck's, another handheld's, a laptop's). Its
// memory is the PC's RAM, but it does not look so: Mesa's driver shows two thirds of what it may use as the card's own and
// one third as shared (radv_physical_device_init_mem_types), and DXVK hands both on, so that a Deck looks like a card with
// 6 GB. D3D12's own sign of it, UMA, is no help: by their sources, vkd3d-proton says no for this driver. So it is told by
// that split, and a Deck by its number too.
constexpr bool linux_shares_ram(const CardFacts& card) noexcept {
    constexpr std::uint32_t amd = 0x1002, deck = 0x163f, deck_oled = 0x1435;
    if (card.vendor != amd) return false;
    if (card.device == deck || card.device == deck_oled) return true;
    // (DXVK takes 32 MB off a size that is a multiple of 4 GB.)
    constexpr std::uint64_t slack = 64ull << 20;
    const auto twice = card.shared * 2;
    return card.shared && (card.own > twice ? card.own - twice : twice - card.own) <= slack;
}

// Whether such a PC is short of RAM: with more than 16 GB there is room for what a card with memory of its own gets.
constexpr bool little_ram(std::uint64_t ram) noexcept { return ram <= 16ull << 30; }

// What a custom map needs, from what its meshes take at every level of detail: the game's own pool and half as much again
// as they take. `limited`: the card's memory is the PC's RAM, so half of what they take, and most_shared_kb at most. A Mac
// with 16 GB loads the big maps with that in 5 to 6 seconds (pull request 402). Not less, however little RAM is free: with
// the game's own 520 MB such a map stayed on its loading screen (pull request 395).
constexpr std::uint32_t map_kb(std::uint64_t mesh_bytes, bool limited) noexcept {
    const auto extra = limited ? mesh_bytes / 2 / 1024 : mesh_bytes * 3 / 2 / 1024;
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(stock_kb + extra, stock_kb, limited ? most_shared_kb : most_kb));
}

// What stays free for the rest of the game, in bytes, where the pool comes out of the PC's RAM. (From one map to the next
// the game itself took up to 1.8 GB more, by its own log's memory lines.)
inline constexpr std::uint64_t kept_free = 2ull << 30;

// Integrated graphics under Windows: the least a custom map gets there, however little RAM is free. Its pool goes by the
// free RAM (client_tick.cpp, budget_of), and with less than 2.5 GB of that every map was left with the game's own 520 MB,
// which a big one does not load with. But RAM that is full makes room, into the page file, as it does for the rest of the
// game. So a map gets what it does on a limited card, as long as
// - that is at most half of what Windows still lets the GPU use (`free_kb`), as on any card, and
// - RAM and page file together (`left`, in bytes) keep kept_free over: it is with both full that the game ends
//   (E_OUTOFMEMORY), and those are the PCs that a pool of 1.3 to 2.2 GB ended it on (budget_of).
// `pool_kb`: the pool in use, which the load gives back. The game's own size when the map's meshes are not known.
constexpr std::uint32_t integrated_kb(std::uint64_t mesh_bytes, std::uint32_t pool_kb, std::uint32_t free_kb, std::uint64_t left) noexcept {
    const auto have = std::uint64_t{pool_kb} * 1024 + left;
    const auto room = have > kept_free ? (have - kept_free) / 1024 : 0;
    return static_cast<std::uint32_t>(std::max<std::uint64_t>(stock_kb, std::min<std::uint64_t>({map_kb(mesh_bytes, true), free_kb, room})));
}
} // namespace dingosdk::mesh_pool_policy
