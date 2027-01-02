#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

// What the pool for a map's meshes (client_tick.cpp, mesh_pool) goes by that can be told without the card at
// hand: whether a card's memory is really the PC's RAM, how much of it a map gets, and when that is measured.
namespace dingosdk::mesh_pool_policy {
// In KiB: the game's own pool, the most the engine holds (client_tick.cpp says why), and the most for a map where the
// card's memory is the PC's RAM and there is little of it.
inline constexpr std::uint32_t stock_kb = 532960, most_kb = 3584u * 1024u, most_shared_kb = 1280u * 1024u;

// What the game's own maps count as having for meshes, in bytes, wherever `mesh_bytes` stands below: they fit the game's own
// pool, so they need nothing over it (map_kb gives stock_kb), and what they get more is all room for other players. Not 0,
// which is a custom map whose meshes are not known.
inline constexpr std::uint64_t own_map = 1;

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
// with 16 GB loads the big maps with that in 5 to 6 seconds (pull request 402). Give it that much where it fits.
// With the game's own 520 MB such a map stayed on its loading screen (pull request 395).
constexpr std::uint32_t map_kb(std::uint64_t mesh_bytes, bool limited) noexcept {
    const auto extra = limited ? mesh_bytes / 2 / 1024 : mesh_bytes * 3 / 2 / 1024;
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(stock_kb + extra, stock_kb, limited ? most_shared_kb : most_kb));
}

// And with room for the other players' skaters. They come out of the same pool, and with too little of it the game's models
// never finish loading: a skater made meanwhile gets no body, and most often only their board shows.
// The same busy server twice, on a map with 53 MB of meshes (a player's logs, 2026-12-30): with the 600 MB the map got,
// 20 of 64 skaters had a body, 14 at once at most; with 1200 MB 50 of 51 had, and 33 at once. What it takes between
// those two was not measured, nor for more players than that. Outside a session too: the pool is only made as a map loads,
// and hosting on the map being played, or joining a server that is on it, does not load it again.
// The game's own maps get it too: with the game's 520 MB on one of them (Isle of Grom, by a log),
// the pool was full after some 14 skaters, and 25 never got a body. How many have one there with this room was not measured.
// A map loads without it. The initial size only includes what fits locally (first_size, then TravelRoom). A
// limited card has it within most_shared_kb: a map with 53 MB of meshes gets up to 1147 MB there, where it got 547, and one
// that is at that limit already no more. On a Mac there is seldom room for it by what is counted here: of its RAM Wine may
// give only the free pages as left, 1 to 1.8 GB on one with 16 GB (client_tick.cpp, budget_of). What the map itself needs
// does not go by that there (Memory::left_for_map).
inline constexpr std::uint32_t players_kb = 600u * 1024u;
constexpr std::uint32_t with_players_kb(std::uint32_t map_kb, bool limited) noexcept {
    return std::min(map_kb + players_kb, limited ? most_shared_kb : most_kb);
}

// Half of what is free, once the pool in use has been given back: the other half is for the map's textures and whatever
// else loads with it. In bytes, what the card lets the game use (`budget`) and what of it is in use (`usage`), with the
// pool in use (`pool_kb`) in it. Never under the game's own size nor over the engine's limit.
constexpr std::uint32_t half_free_kb(std::uint64_t budget, std::uint64_t usage, std::uint32_t pool_kb) noexcept {
    const auto pool = std::uint64_t{pool_kb} * 1024;
    const auto used = usage > pool ? usage - pool : 0;
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>((budget > used ? budget - used : 0) / 2 / 1024, stock_kb, most_kb));
}

// What stays free for the rest of the game, in bytes, where the pool comes out of the PC's RAM. (From one map to the next
// the game itself took up to 1.8 GB more, by its own log's memory lines.)
inline constexpr std::uint64_t kept_free = 2ull << 30;

// Integrated graphics under Windows: the least a custom map gets there, however little RAM is free. Its pool goes by the
// free RAM (client_tick.cpp, budget_of), and with less than 2.5 GB of that every map was left with the game's own 520 MB,
// which a big one does not load with. But RAM that is full makes room, into the page file, as it does for the rest of the
// game. So a map gets what its own meshes do on a limited card (no room for other players), as long as
// - that is at most half of what Windows still lets the GPU use (`free_kb`), as on any card, and
// - RAM and page file together (`left`, in bytes) keep kept_free over: it is with both full that the game ends
//   (E_OUTOFMEMORY), and those are the PCs that a pool of 1.3 to 2.2 GB ended it on (budget_of).
// `pool_kb`: the pool in use, which the load gives back. The game's own size when the map's meshes are not known.
constexpr std::uint32_t integrated_kb(std::uint64_t mesh_bytes, std::uint32_t pool_kb, std::uint32_t free_kb, std::uint64_t left) noexcept {
    const auto have = std::uint64_t{pool_kb} * 1024 + left;
    const auto room = have > kept_free ? (have - kept_free) / 1024 : 0;
    return static_cast<std::uint32_t>(std::max<std::uint64_t>(stock_kb, std::min<std::uint64_t>({map_kb(mesh_bytes, true), free_kb, room})));
}

// The pool is sized twice: as its load is asked for, with the map being left still in memory, and again
// while that one goes. This is the second size: `fits_kb`, what the map gets by what is free by then, as far as there is
// room for it beside the last map's pool (`pool_kb`). That one has been given up when the new one is made, but the GPU
// still holds it for some frames, and a card without room for a pool of 2 GB ended the game (E_OUTOFMEMORY from
// CreateHeap, client_tick.cpp). So, in bytes,
// - what the card has left now, the last pool still in it (`free`), holds the new one with `spare` over; and
// - so does what RAM and page file have left (`left`), which Windows counts video memory against as well (a heap of 1 GB
//   took 1 GB of it, measured 2026-12-28), and they keep kept_free over once the last pool is gone and the new one is
//   there, which takes its headroom besides its size.
// The map's own part (floor_kb) has priority over keeping 2 GB for the rest of the game. It still has to
// fit while both heaps are there. The smallest setting is the game's own, even on a full card.
inline constexpr std::uint64_t headroom = 24ull << 20;   // what the engine takes for a pool besides its size
inline constexpr std::uint64_t spare = 128ull << 20;     // (the new pool's headroom is in it)
constexpr std::uint32_t overlap_kb(std::uint64_t available) noexcept {
    const auto room = available > spare ? (available - spare) / 1024 : 0;
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(room, stock_kb, most_kb));
}
constexpr std::uint32_t raised_kb(std::uint32_t floor_kb, std::uint32_t fits_kb, std::uint32_t pool_kb, std::uint64_t free, std::uint64_t left) noexcept {
    const auto after = left + std::uint64_t{pool_kb} * 1024;
    const auto room = after > kept_free + headroom ? (after - kept_free - headroom) / 1024 : 0;
    const auto wanted = std::max(floor_kb, static_cast<std::uint32_t>(std::min<std::uint64_t>(fits_kb, room)));
    return std::min(wanted, overlap_kb(std::min(free, left)));
}

// The memory there is as a pool is sized, in bytes: what the card lets the game use (`budget`, and as Windows gives it
// `reported`: client_tick.cpp, budget_of), what of it is in use, with the pool in use (`pool_kb`) in it, and what RAM and
// page file have left. `integrated`: integrated graphics under Windows; `limited` as in map_kb. `pool_seen`: whether that
// pool is known from the game. If not, `pool_kb` is a guess by the last setting, and the game may have made another one: a
// level can name its own size, and a setting can come too late.
struct Memory {
    std::uint64_t budget{}, usage{}, reported{}, left{};
    std::uint32_t pool_kb{};
    bool integrated{}, limited{}, pool_seen{true};
    bool free_pages_only{};   // `left` is less than there is: a Mac's, by Wine
    std::uint64_t ram_free{}, shared_free{}; // physical RAM and the GPU's non-local budget remaining, in bytes
    std::uint64_t render_id{}; // confirmed rendering adapter on Windows, zero when unknown
    // What RAM and page file have left as far as the map's own part goes by it. A Mac makes room as it is needed, its file
    // cache for one, which Wine does not count (client_tick.cpp, budget_of). By the free pages alone a big map got less than
    // the 1.25 GB it loads with there (map_kb), and with few of them the game's own 520 MB, which it does not load with. So
    // there only the other players' room goes by them. Allow up to the engine limit for the map itself.
    constexpr std::uint64_t left_for_map() const noexcept {
        return free_pages_only ? std::uint64_t{most_kb} * 1024 + spare : left;
    }
    // What the card has left now. (An integrated GPU's budget is limited to the RAM that is free. RAM that is full makes
    // room into the page file: for whether both pools fit, `left` stands for that.)
    constexpr std::uint64_t allowed() const noexcept { return integrated ? reported : budget; }
    constexpr std::uint64_t unused() const noexcept { return allowed() - std::min(allowed(), usage); }
    // The same with nothing given back for a pool that was not seen.
    constexpr Memory sure() const noexcept {
        auto memory = *this;
        if (!pool_seen) memory.pool_kb = 0;
        return memory;
    }
};

// A failed read may be temporary while leaving the last map. At settlement or later the game may
// already have given up that heap, so treat a failed read as an empty pool for the rest of the load.
struct LastPool {
    bool released{};
    std::uint32_t held_kb{};   // what it took when it was last seen, 0 when it never was
    constexpr Memory observe(Memory now, bool settling_or_later = false) noexcept {
        if (!released && now.pool_seen && now.pool_kb) held_kb = now.pool_kb;
        if (now.pool_seen ? !now.pool_kb : settling_or_later) released = true;
        if (released) {
            now.pool_seen = true;
            now.pool_kb = 0;
        }
        return now;
    }
};

// What a map would get by that: what it needs, with room for other players, at most half of what is free once the
// pool in use has been given back. On integrated graphics at least integrated_kb, by what RAM and page file have left.
// `mesh_bytes` here and below: what the map's meshes take, own_map for one of the game's own, 0 when not
// known; then half of what is free is all there is to go by.
constexpr std::uint32_t custom_kb(std::uint64_t mesh_bytes, const Memory& now) noexcept {
    // (A limited card's limit is also that of a map whose meshes are not known.)
    auto kb = std::min(half_free_kb(now.budget, now.usage, now.pool_kb), now.limited ? most_shared_kb : most_kb);
    if (mesh_bytes) kb = std::min(kb, with_players_kb(map_kb(mesh_bytes, now.limited), now.limited));
    if (!now.integrated) return kb;
    return std::max(kb, integrated_kb(mesh_bytes, now.pool_kb, half_free_kb(now.reported, now.usage, now.pool_kb), now.left));
}

// Whether a size leaves the map itself short of room, which brings the coarser levels of detail in sooner. The other
// players' room does not count: a map without it is still all there. Never one of the game's own maps, also when its level
// names a smaller pool for itself: they are made for what the game gives them.
constexpr bool short_of_room(std::uint32_t kb, std::uint64_t mesh_bytes, bool limited) noexcept {
    return mesh_bytes > own_map && kb < map_kb(mesh_bytes, limited);
}

// With no mesh count the whole pool is for the map. Otherwise anything above its needs is for players.
constexpr std::uint32_t map_part_kb(std::uint32_t kb, std::uint64_t mesh_bytes, bool limited) noexcept {
    return mesh_bytes ? std::min(kb, map_kb(mesh_bytes, limited)) : kb;
}

// On a Mac the map's share can grow as video memory comes back, even when Wine reports very few free pages.
// Keep the usual RAM and page file checks for any room beyond that share.
constexpr std::uint32_t beside_kb(std::uint32_t floor_kb, std::uint64_t mesh_bytes, const Memory& now) noexcept {
    const auto fits = custom_kb(mesh_bytes, now);
    const auto kb = raised_kb(floor_kb, fits, now.pool_kb, now.unused(), now.left);
    if (!now.free_pages_only) return kb;
    const auto own = std::max(floor_kb, map_part_kb(fits, mesh_bytes, now.limited));
    return std::max(kb, std::min(own, overlap_kb(now.unused())));
}

// The map gets its own part first, up to what fits beside the old heap. Extra room for players
// also needs 2 GB left over and cannot count on a guess of what that heap will give back.
struct FirstSize { std::uint32_t floor_kb{}, kb{}; };
constexpr FirstSize first_size(std::uint64_t mesh_bytes, const Memory& now) noexcept {
    const auto floor = map_part_kb(custom_kb(mesh_bytes, now), mesh_bytes, now.limited);
    const auto kb = beside_kb(floor, mesh_bytes, now.sure());
    return {std::min(floor, kb), kb};
}
// And the size at each look while the last map goes, from the one set now (`current_kb`). A look that does not see that map's
// pool counts as well: what is free may have become less since the other players' room was given. Then nothing is counted on
// from that pool, whether it is still there or already gone. Once the game gives up the heap the GPU may still hold it.
// Give back what no longer fits. The pool only grows on the strength of such a reading up to `regrow_kb`, which Sizing gives
// where the size was short for a reason that has ended, and then every limit holds with nothing counted on from that heap.
constexpr std::uint32_t next_size(std::uint32_t floor_kb, std::uint32_t current_kb, std::uint64_t mesh_bytes, const Memory& now,
                                  std::uint32_t regrow_kb = 0) noexcept {
    // If the driver stops answering, keep at most the map's part and respect the last reduction.
    if (!now.reported) return std::min({floor_kb, current_kb, overlap_kb(now.left_for_map())});
    const auto sure = now.sure();
    auto kb = beside_kb(floor_kb, mesh_bytes, sure);
    if (kb <= current_kb) return kb;
    if (!sure.pool_kb) {
        // An unreadable pool may already be gone. Even an allowed increase has to fit without it.
        kb = std::min(regrow_kb, beside_kb(stock_kb, mesh_bytes, sure));
        if (kb <= current_kb) return current_kb;
    }
    // Ignore small increases to avoid changing the setting every frame, unless the map can now keep full detail.
    constexpr std::uint32_t worth_it = 16 * 1024;
    if (kb - current_kb >= worth_it) return kb;
    const bool restores_detail = short_of_room(current_kb, mesh_bytes, now.limited) && !short_of_room(kb, mesh_bytes, now.limited);
    return restores_detail ? kb : current_kb;
}

// Without a driver budget, use the card's size for the map alone. RAM and page file still have to hold both heaps. A limited
// card's limit is also that of a map whose meshes are not known, as in custom_kb.
constexpr std::uint32_t by_card_kb(std::uint32_t card_kb, std::uint64_t mesh_bytes, bool limited, std::uint64_t left) noexcept {
    const auto kb = std::clamp(card_kb, stock_kb, std::min(overlap_kb(left), limited ? most_shared_kb : most_kb));
    return mesh_bytes ? std::min(kb, map_kb(mesh_bytes, limited)) : kb;
}
// The map's own part from then on. By the card's size (`floor_kb`) it says nothing of what is free, so it is no more than it
// would have been with the budget as the load was asked for. Nor is it raised: with part of the last map gone, half of what
// is free can be more than there is room for beside its pool, and what does fit there comes with next_size.
constexpr std::uint32_t late_floor_kb(std::uint32_t floor_kb, std::uint64_t mesh_bytes, const Memory& now) noexcept {
    return std::min(floor_kb, first_size(mesh_bytes, now.sure()).floor_kb);
}

enum class Step { nothing, measure, settle, recheck, look };

// On a busy Windows server the renderer can keep heaps across a map change. In one trace the
// game was still 2 GB over budget at its last size check. All 26 remote bodies were missing
// with the 520 MB that left them. Windows can page dedicated GPU allocations into system memory.
// Only allow for that after observing the old pool live and then empty. Never count its bytes as
// free. A stock pool cannot grow this way, even on a later map, until local memory
// recovers. Require space for the local deficit and the entire replacement in RAM, commit and the
// non-local budget, leaving 2 GB plus half the remainder for other work.
struct TravelRoom {
    std::uint64_t render_id{};
    std::uint32_t limit_kb{}, local_kb{};
    constexpr void begin(unsigned players, std::uint64_t meshes, const Memory& now) noexcept {
        *this = {};
        // A stock pool has managed about 14 remote skaters. The count includes the local player.
        if (players < 16 || !meshes || !now.render_id || !now.pool_seen || now.pool_kb <= stock_kb + headroom / 1024 ||
            now.integrated || now.limited || now.free_pages_only || !now.reported) return;
        render_id = now.render_id;
        const auto previous = now.pool_kb - static_cast<std::uint32_t>(headroom / 1024);
        // Stay within a size the game actually made. Cap the exception even on large maps.
        limit_kb = std::min({previous, with_players_kb(map_kb(meshes, false), false), 1600u * 1024u});
    }
    constexpr std::uint32_t choose(std::uint32_t local, const Memory& now) noexcept {
        // Only the adapter that made the previous pool can use it as a limit. Once
        // its identity is lost, later readings cannot restore that evidence.
        if (now.render_id != render_id) {
            *this = {};
            return local;
        }
        local_kb = local;
        if (limit_kb <= local || !now.pool_seen || now.pool_kb || !now.reported || !now.budget ||
            now.integrated || now.limited || now.free_pages_only) return local;
        const auto available = std::min({now.ram_free, now.shared_free, now.left});
        const auto excess = now.usage - std::min(now.usage, now.budget);
        if (available <= excess || available - excess <= kept_free) return local;
        const auto backed = overlap_kb((available - excess - kept_free) / 2);
        const auto quarter = static_cast<std::uint32_t>(std::min<std::uint64_t>(most_kb, now.budget / 4 / 1024));
        return std::max(local, std::min({limit_kb, backed, quarter}));
    }
};

// The local size of one load from look to look, before the separate TravelRoom allowance.
// Once the game has given up the last heap, or it cannot be read, nothing is counted on from it for the other players' room.
// Keep the map's measured part of the current size while it fits. The GPU can still hold the old heap for a few frames.
// With 1202 MB free and 544 MB in the last pool, sizing the map again from half the free memory would cut 873 MB to 601.
// From then on the size does not grow, but for two cases:
// - No budget had been reported yet. The size by the card's then says nothing of what is free, and the first budget decides
//   as it would have as the load was asked for.
// - Only the last heap, still held by the GPU, kept the map from the room it needs. When that has let go, the map gets its
//   own part, and the other players' room does not come back.
// Either way the reading that lets it grow shows memory that is free by then: half of it, room beside whatever is still
// there, and 2 GB of RAM and page file over where that can be measured. A size that was lowered for any other
// reason stays lowered (`pressed`): what took that memory can take it again before the pool is made.
struct Sizing {
    std::uint64_t mesh_bytes{};
    std::uint32_t floor_kb{};   // the map's own part, while it fits beside the old heap
    bool by_budget{};           // whether a budget has been reported for this load
    bool pressed{};
    bool limited{};
    LastPool last_pool{};
    TravelRoom travel{};

    // As the load is asked for. `card_kb`: the size by the card's, for when no budget is reported.
    constexpr std::uint32_t first(Memory now, std::uint32_t card_kb, unsigned players = 0) noexcept {
        travel.begin(players, mesh_bytes, now);
        now = last_pool.observe(now);
        limited = now.limited;
        by_budget = now.reported != 0;
        if (by_budget) {
            pressed = !fits_without_last(now);
            const auto size = first_size(mesh_bytes, now);
            floor_kb = size.floor_kb;
            return size.kb;
        }
        const auto by_card = [&](std::uint64_t left) { return by_card_kb(card_kb, mesh_bytes, now.limited, left); };
        pressed = by_card(now.left_for_map() + held()) < by_card(~std::uint64_t{});
        return floor_kb = by_card(now.left_for_map());
    }
    // The renderer can identify a different card after the load was requested. Neither the old
    // budget nor any bytes the outgoing heap might give back belong to the new measurement.
    constexpr std::uint32_t new_card(Memory now, std::uint32_t card_kb) noexcept {
        *this = Sizing{mesh_bytes};
        last_pool.released = true;
        return first(now, card_kb);
    }
    // At each look from then on, including the last measurement as the size settles.
    constexpr std::uint32_t next(std::uint32_t current_kb, Memory now, Step action) noexcept {
        if (!travel.limit_kb) return local_size(current_kb, now, action);
        // A temporary allowance must never become the local floor on the next reading.
        const auto base = travel.local_kb ? travel.local_kb : current_kb;
        return travel.choose(local_size(base, now, action), now);
    }

private:
    constexpr std::uint32_t local_size(std::uint32_t current_kb, Memory now, Step action) noexcept {
        now = last_pool.observe(now, action == Step::settle || action == Step::recheck);
        if (limited != now.limited) return new_card(now, 0);
        const auto needs = map_kb(mesh_bytes, now.limited);
        const auto own_kb = map_part_kb(current_kb, mesh_bytes, now.limited);
        if (!now.reported) {
            // (RAM and page file are all there is to go by.)
            if (overlap_kb(now.left_for_map() + held()) < own_kb) pressed = true;
            if (action != Step::recheck) return next_size(own_kb, current_kb, mesh_bytes, now);
            // An answer that is missing now does not take back what the last one allowed. The room for other players still has
            // to leave 2 GB.
            const auto sure = now.sure();
            return std::max(raised_kb(own_kb, current_kb, sure.pool_kb, sure.left, sure.left),
                            std::min(own_kb, overlap_kb(now.left_for_map())));
        }
        // Only a size backed by a previous budget can be kept. A guess by the card's size gives way to the first budget.
        const bool have_pool = now.pool_seen && now.pool_kb;
        const bool keep = by_budget && !have_pool;
        std::uint32_t regrow_kb{};
        if (!by_budget) {
            by_budget = true;
            floor_kb = late_floor_kb(floor_kb, mesh_bytes, now);
            if (!pressed) regrow_kb = most_kb;
        }
        // Only a confirmed live pool lets us reconsider earlier memory pressure.
        pressed = (!have_pool && pressed) || !fits_without_last(now);
        if (!pressed) regrow_kb = std::max(regrow_kb, needs);
        return next_size(keep ? std::max(floor_kb, own_kb) : floor_kb, current_kb, mesh_bytes, now, regrow_kb);
    }

    constexpr std::uint64_t held() const noexcept { return std::uint64_t{last_pool.held_kb} * 1024; }
    // Whether the map would have the room it needs without the last heap. This only tells why a size is short. The GPU may
    // have let go of that heap already, so no size is given by it.
    constexpr bool fits_without_last(Memory now) const noexcept {
        now.usage -= std::min(now.usage, held());
        now.left += held();
        now.pool_kb = 0;
        return beside_kb(stock_kb, mesh_bytes, now) >= map_kb(mesh_bytes, now.limited);
    }
};

// What there is to do about the pool of a load that was asked for, by the client's state (client_state.h) after each of
// its updates: measure again while the last map goes (Leaving level, Starting server), have the size settled from Waiting
// for server on, since the new pool is made soon after, check that it still fits for as long as the client is there, and look
// at the one that was made, once the level's own load has started. The new pool is made in Waiting for level, so from there on
// the size is not measured any more. Nothing while the last map is still played, which is where most loads are asked for.
enum class Stage { none, leaving, making };
inline constexpr unsigned starting_server = 5, waiting_for_server = 6, starting_level_load = 8, level_active = 13, leaving_level = 14,
    starting_sublevel_server = 16, sublevel_active = 21;
// A level or its sublevel being loaded or played.
constexpr bool in_level(unsigned state) noexcept {
    return (state >= starting_level_load && state <= level_active) || (state >= starting_sublevel_server && state <= sublevel_active);
}
constexpr Step step(Stage stage, unsigned state) noexcept {
    if (stage == Stage::leaving && (state == leaving_level || state == starting_server)) return Step::measure;
    if (stage == Stage::leaving && state >= waiting_for_server && state < level_active) return Step::settle;
    if (stage == Stage::making && state == waiting_for_server) return Step::recheck;
    if (stage == Stage::making && in_level(state)) return Step::look;
    return Step::nothing;
}
// Whether the memory is looked at for that. By Waiting for level the game may already have made the new pool.
constexpr bool measures(Step action, unsigned state) noexcept {
    return action == Step::measure || action == Step::recheck || (action == Step::settle && state == waiting_for_server);
}
// Whether the driver is asked for its budget as the memory is looked at. A missing one takes a new DXGI factory to ask for
// again, so not at every look, but always as the size is settled at Waiting for server. What RAM and page file have left, and
// whether the last pool is still there, cost next to nothing and count at every look: the client can go on to Waiting for
// level without another one.
struct BudgetRetry {
    bool missing{};
    std::uint64_t next_ms{};
    constexpr bool due(Step action, std::uint64_t now_ms) const noexcept {
        return action == Step::settle || !missing || now_ms >= next_ms;
    }
    constexpr void checked(bool reported, std::uint64_t now_ms) noexcept {
        missing = !reported;
        next_ms = now_ms + 200;
    }
};
// Until the renderer names its adapter, use the best hardware card DXGI knows about.
// Once named, only that adapter can supply a budget. A lookup can still return the
// previous card during a switch. Forget it and retry on the same schedule as a missing
// budget, immediately for another adapter or the final measurement.
template <class Card> struct AdapterCache {
    Card card{};
    std::uint64_t target{}; // renderer LUID, zero before the renderer reports one
    BudgetRetry retry{};
    bool tried{};

    template <class Find>
    bool refresh(std::uint64_t render, Step action, std::uint64_t now_ms, Find&& find) {
        if (!render && target) {
            card = {};
            retry.missing = true;
            return false;
        }
        if (tried && render == target && (!retry.missing || !retry.due(action, now_ms))) return false;
        tried = true;
        target = render;
        card = find();
        if (render && card.id() != render) {
            card = {};
            retry.checked(false, now_ms);
            return false;
        }
        retry = {};
        return true;
    }
};
// The stage once the load has ended. One that did not come has no pool to be measured or looked at: the next one made is
// another map's. One that came without an update in which its size was settled is looked at all the same.
constexpr Stage ended(Stage stage, bool came) noexcept {
    if (!came) return Stage::none;
    return stage == Stage::leaving ? Stage::making : stage;
}
// Whether the size is set again at this update, whatever became of the last try: from when it is settled until the new pool
// is there, which takes the setting as it is by then, some 30 ms later. Setting it reads it first, so this also undoes what
// the graphics quality script set in between.
constexpr bool set_again(Stage stage, unsigned state) noexcept {
    return stage == Stage::making && ((state >= waiting_for_server && state < starting_level_load) || in_level(state));
}

// A readable but empty pool is expected during loading. Once the level or sublevel is active, count it
// like a failed read. Require both time and repeated looks so one long stall cannot end the search.
class PoolLook {
public:
    static constexpr std::uint64_t look_for_ms = 10'000;
    static constexpr int look_times = 60;
    enum class Found { not_yet, unreadable, made, given_up };
    // `size_kb`: what was read, 0 while there is no pool.
    constexpr Found look(std::optional<std::uint32_t> size_kb, std::uint64_t now_ms, unsigned state) noexcept {
        if (size_kb && (*size_kb || (state != level_active && state != sublevel_active))) {
            misses_ = 0;
            return *size_kb ? Found::made : Found::not_yet;
        }
        if (!misses_++) since_ms_ = now_ms;
        if (misses_ >= look_times && now_ms - since_ms_ >= look_for_ms) return Found::given_up;
        return size_kb ? Found::not_yet : Found::unreadable;
    }

private:
    std::uint64_t since_ms_{};
    int misses_{};
};
// The size a map's detail goes by then: that of the pool that was made, and of one that was not seen no more than the
// game's own, whatever was set.
constexpr std::uint32_t detail_kb(PoolLook::Found found, std::uint32_t size_kb) noexcept {
    return found == PoolLook::Found::made ? size_kb : stock_kb;
}

// The size wanted for the load, and the last one the game took. They are not always the same: setting it can fail and work
// the next time (named_settings.cpp). What was measured last is wanted whether or not the game took it. It may be less than
// before, and from the last look there was: with the size before it kept instead, that one was set again once the last
// map's pool had gone, more than there was room for while the GPU still holds that pool.
struct PoolSize {
    std::uint32_t wanted_kb{};   // 0 until a load asks
    std::uint32_t set_kb{};      // 0 until the game has taken one
    bool sure{};                 // whether the last try worked: after one that did not, the setting can be anything
    constexpr bool taken() const noexcept { return sure && set_kb == wanted_kb; }
    // Sets the size wanted. `set` is given it, and says whether the game has it now.
    template <class Set> constexpr bool put(Set&& set) {
        sure = set(wanted_kb);
        if (sure) set_kb = wanted_kb;
        return sure;
    }
    // Set a changed size or retry a failed write. At settlement the caller already writes it unconditionally.
    template <class Set> constexpr void measured(std::uint32_t kb, Step action, Set&& set) {
        wanted_kb = kb;
        if (action == Step::measure && !taken()) put(set);
    }
};
// Whether a map gets coarser levels of detail as its size is settled. One that the game has not taken counts as no more than
// its own: the pool may be made before it takes the one that is wanted. By the pool that was made it is decided once more
// (detail_kb), whatever the setting is by then. Not before the size is settled: until the last map goes, that is the one
// being played, with the pool it has, and the load may come to nothing.
constexpr bool coarser_as_settled(const PoolSize& size, std::uint64_t mesh_bytes, bool limited) noexcept {
    return short_of_room(size.taken() ? size.wanted_kb : stock_kb, mesh_bytes, limited);
}
} // namespace dingosdk::mesh_pool_policy
