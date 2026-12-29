#pragma once
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The tables of contents a live merge wrote for the superbundles the game read at launch only (live_mods.h), kept
// until the game can have them: between two levels, which is when it reads the tables of its other superbundles
// again. It was given them while a level was being played, so that level was taken down with other tables than it
// was loaded with. Three of twelve reloads right after a live apply in the logs of 2026-12 never got past
// "Starting server"; the one log that could say why still had bundles streamed in for the last level.
namespace dingosdk::live_mods {
// Client states (Engine/Game/World/client_state.h). "Starting server" goes on only once nothing of the last level
// is left (Engine/Game/Build/20260929/level_loading.h), and the next level's content is asked for later still.
inline constexpr unsigned starting_server = 5, waiting_for_server = 6;

struct PendingTable {
    std::string superbundle;
    std::vector<char> bytes;
    // The client state it has to be in for: "Waiting for server", unless something in it is needed as soon as
    // "Starting server", which chooses the next level's loading screen.
    unsigned before{waiting_for_server};
};

// A live merge always produces both (mod_merge.cpp, launch_superbundles).
using MergedTables = std::array<PendingTable, 2>;
template <class Read> std::optional<MergedTables> read_tables(Read read) {
    MergedTables tables{{{"Win32/globals", {}}, {"Win32/items", {}}}};
    for (auto &table : tables) {
        table.bytes = read(table.superbundle);
        if (table.bytes.empty()) return std::nullopt;
    }
    return tables;
}

class PendingTables {
public:
    // Replace only a whole merge. A loading screen the game has yet to see still needs globals early.
    void keep(MergedTables tables) {
        if (pending) tables.front().before = std::min(tables.front().before, pending->front().before);
        pending = std::move(tables);
    }
    // Reserve the whole merge when the level starts, even if only globals goes in then.
    // A merge published between the two states waits for the next level.
    std::vector<PendingTable> take(unsigned next) {
        std::vector<PendingTable> due;
        if (next != starting_server && next != waiting_for_server) return due;
        if (!current) current.swap(pending); // also handles a load first seen at Waiting for server
        if (!current) return due;
        auto &[globals, items] = *current;
        if (!globals.bytes.empty() && globals.before <= next) {
            due.push_back(std::move(globals));
            globals = {};
        }
        if (next == waiting_for_server) {
            due.push_back(std::move(items));
            current.reset();
        }
        return due;
    }

private:
    std::optional<MergedTables> pending, current;
};
}
