#pragma once
#include <algorithm>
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

class PendingTables {
public:
    // Takes the place of an earlier merge's that the game never got: what could not wait in that one still cannot.
    void keep(PendingTable table) {
        const auto earlier = std::ranges::find(tables, table.superbundle, &PendingTable::superbundle);
        if (earlier == tables.end()) {
            tables.push_back(std::move(table));
            return;
        }
        table.before = std::min(table.before, earlier->before);
        *earlier = std::move(table);
    }
    // The ones to give the game now that the client is about to go to the state `next`, each once.
    std::vector<PendingTable> take(unsigned next) {
        std::vector<PendingTable> due;
        if (next != starting_server && next != waiting_for_server) return due;
        for (auto at = tables.begin(); at != tables.end();) {
            if (at->before > next) {
                ++at;
                continue;
            }
            due.push_back(std::move(*at));
            at = tables.erase(at);
        }
        return due;
    }

private:
    std::vector<PendingTable> tables;
};
}
