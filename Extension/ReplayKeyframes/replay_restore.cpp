#include "replay_restore.h"
#include <algorithm>
#include <cmath>
#include <format>

namespace dingosdk::replay_keyframes {
RestoreResult restore(const std::vector<RestoreKey>& keys, const std::map<int, std::vector<double>>& present, std::set<int>& begun,
                      const RestoreGame& game) {
    RestoreResult result;
    // The copy's keys by session, each session's in the copy's order.
    std::map<int, std::vector<std::size_t>> sessions;
    for (std::size_t i = 0; i < keys.size(); ++i) sessions[keys[i].session].push_back(i);
    static const std::vector<double> none;
    std::size_t tried = 0, failed = 0, rebuilds_failed = 0, left = 0;
    for (const auto& [session, own] : sessions) {
        const auto found = present.find(session);
        const auto& now = found != present.end() ? found->second : none;
        const bool began = begun.contains(session);
        if (!now.empty()) {
            // A session with keys only when this copy began it, and only while each key it has is one of the copy's.
            const bool all_ours = std::all_of(now.begin(), now.end(), [&](double at) {
                return std::any_of(own.begin(), own.end(), [&](std::size_t i) { return std::abs(keys[i].time - at) < same_key_time; });
            });
            if (!began || !all_ours) {
                if (began) ++left; // the player has keyed it since: left alone
                continue;
            }
        }
        bool wrote = false, session_failed = false;
        for (const auto i : own) {
            if (!game.placeable(keys[i].time)) continue;
            // In `begun` before its first key is written: a write that fails may still have made the key.
            if (!wrote) {
                begun.insert(session);
                wrote = true;
            }
            ++tried;
            if (game.put(i)) {
                ++result.put;
            } else {
                ++failed;
                session_failed = true;
            }
        }
        if (!wrote && !began) continue; // nothing of it can go back now: nothing written, nothing to build
        if (!game.rebuild(session)) {
            ++rebuilds_failed;
            session_failed = true;
        }
        if (wrote && !session_failed) begun.erase(session);
    }
    if (failed || rebuilds_failed) {
        result.unfinished = true;
        std::string what;
        if (failed) what = std::format("{} of its {} key(s) could not be written", failed, tried);
        if (rebuilds_failed) what += std::format("{}{} session(s) could not be rebuilt", what.empty() ? "" : " and ", rebuilds_failed);
        result.why = std::format("{} ({} went back; calling put_keys again with this copy finishes it)", what, result.put);
    } else if (!result.put) {
        result.why = left ? "the sessions it began putting back have keys of their own now"
                          : "none of its keys are on footage the replay still has, in sessions with no keys";
    }
    return result;
}
} // namespace dingosdk::replay_keyframes
