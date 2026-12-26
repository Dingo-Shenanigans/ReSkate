#include "replay_restore.h"
#include <algorithm>
#include <cmath>
#include <format>

namespace dingosdk::replay_keyframes {
bool is_copy_key(const std::vector<RestoreKey>& keys, std::size_t i, double at) noexcept {
    const double gap = std::abs(keys[i].time - at);
    return gap < same_key_time && std::none_of(keys.begin(), keys.end(), [&](const RestoreKey& other) {
        return other.session == keys[i].session && std::abs(other.time - at) < gap;
    });
}

RestoreResult restore(const std::vector<RestoreKey>& keys, const std::map<int, std::vector<double>>& present, std::uint64_t editor,
                      RestoreHistory& history, const RestoreGame& game) {
    RestoreResult result;
    // What earlier calls left is of the editor session they were made in: in another, the editor's sessions are new, and it
    // is forgotten.
    if (history.editor != editor) {
        history.begun.clear();
        history.editor = editor;
    }
    auto& begun = history.begun;
    // The copy's keys by session, each session's in the copy's order.
    std::map<int, std::vector<std::size_t>> sessions;
    for (std::size_t i = 0; i < keys.size(); ++i) sessions[keys[i].session].push_back(i);
    std::size_t tried = 0, failed = 0, rebuilds_failed = 0, left = 0, finished = 0, already = 0, trimmed = 0, gone = 0;
    for (const auto& [session, own] : sessions) {
        const auto found = present.find(session);
        if (found == present.end()) {
            ++gone; // the editor does not have it: the game is asked for nothing in it
            continue;
        }
        const auto& now = found->second;
        const auto entry = begun.find(session);
        const bool began = entry != begun.end();
        if (began && entry->second.done) {
            ++already; // went back in this editor session: nothing more goes in (a key the player deleted since stays deleted)
            continue;
        }
        if (!began) {
            // One this copy did not begin: only with no keys at all, put back whole.
            if (!now.empty()) continue;
        } else {
            // One it began in this editor session and is not done with: while each key it has is at one of the copy's times,
            // emptied by the player or not (what they deleted stays deleted: below).
            const bool all_ours = std::all_of(now.begin(), now.end(), [&](double at) {
                return std::any_of(own.begin(), own.end(), [&](std::size_t i) { return std::abs(keys[i].time - at) < same_key_time; });
            });
            if (!all_ours) {
                ++left; // the player has keyed it since: left alone
                continue;
            }
        }
        std::map<std::size_t, LeftKey> was = began ? entry->second.keys : std::map<std::size_t, LeftKey>{};
        // What an earlier call left open is written only while its time is as that call left it: a key changed, made or
        // deleted there since is the player's, never written (as is one that went back). All of them looked at before
        // anything is written: the game's add of a key changes its neighbours' bytes too (seen in game, 2026-12-03).
        if (began)
            for (const auto i : own) {
                auto& key = was[i];
                if (key.was == LeftKey::Was::open && game.stamp(i) != key.stamp) {
                    key.was = LeftKey::Was::changed;
                    ++result.changed;
                }
            }
        bool wrote = false, session_failed = false, session_trimmed = false, needs_rebuild = began && entry->second.needs_rebuild;
        std::size_t back = 0;
        for (const auto i : own) {
            auto& key = was[i];
            if (key.was == LeftKey::Was::put) {
                if (game.stamp(i)) ++back; // (counted while it is there: one deleted since is not back)
                continue;
            }
            if (key.was == LeftKey::Was::changed) continue;
            if (!game.placeable(keys[i].time)) {
                if (game.trimmed_away(keys[i].time)) {
                    ++trimmed;
                    session_trimmed = true;
                }
                continue;
            }
            // In the history before its first key is written: a write that fails may still have made the key.
            if (!wrote) {
                wrote = needs_rebuild = true;
                begun[session] = {false, needs_rebuild, was};
            }
            ++tried;
            if (game.put(i)) {
                key.was = LeftKey::Was::put;
                key.stamp.reset();
                ++back;
            } else {
                ++failed;
                session_failed = true;
            }
            begun[session].keys[i] = key;
        }
        if (!wrote && !began) continue; // nothing of it can go back now: nothing written, nothing to build
        // Not again when nothing was written since it was last rebuilt (a call made while the trim still leaves keys out).
        if (needs_rebuild) {
            needs_rebuild = !game.rebuild(session);
            if (needs_rebuild) {
                ++rebuilds_failed;
                session_failed = true;
            }
        }
        result.put += back;
        if (!session_failed && !session_trimmed) {
            begun[session] = {true, false, std::move(was)}; // done: kept, so that nothing goes into it again this editor session
            ++finished;
            continue;
        }
        // Not done: what it leaves open as it leaves it (after its rebuild), for the next call to tell the player's changes by.
        for (auto& [i, key] : was)
            if (key.was == LeftKey::Was::open) key.stamp = game.stamp(i);
        begun[session] = {false, needs_rebuild, std::move(was)};
    }
    const std::string changed = result.changed ? std::format(", {} changed in the editor since and left as they are", result.changed) : std::string();
    if (failed || rebuilds_failed || (trimmed && (result.put || already))) {
        result.unfinished = true;
        std::string what;
        if (failed) what = std::format("{} of its {} key(s) could not be written", failed, tried);
        if (rebuilds_failed) what += std::format("{}{} session(s) could not be rebuilt", what.empty() ? "" : " and ", rebuilds_failed);
        if (trimmed) what += std::format("{}{} key(s) are outside the replay editor's trim", what.empty() ? "" : " and ", trimmed);
        result.why = std::format("{} ({} went back{}; calling put_keys again with this copy finishes it)", what, result.put, changed);
    } else if (!result.put && !finished) {
        result.why = left      ? "the sessions it began putting back have keys of their own now"
                     : trimmed ? "its keys are outside the replay editor's trim"
                     : already ? "it went back in this editor session already"
                     : gone    ? "the replay editor does not have its keys' sessions now"
                               : "none of its keys are on footage the replay still has, in sessions with no keys";
    }
    return result;
}

bool same_replay(const ReplayIdentity& copied, const ReplayIdentity& now) noexcept {
    constexpr double within = 1.0 / 120.0;
    const auto same = [](double a, double b) { return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= within; };
    if (!(copied.to > copied.from) || !same(copied.from, now.from) || now.to + within < copied.to || copied.chunks.empty() ||
        copied.chunks.size() > now.chunks.size())
        return false;
    for (std::size_t i = 0; i < copied.chunks.size(); ++i) {
        const bool last = i + 1 == copied.chunks.size();
        if (!same(copied.chunks[i].first, now.chunks[i].first)) return false;
        if (last ? now.chunks[i].second + within < copied.chunks[i].second : !same(copied.chunks[i].second, now.chunks[i].second)) return false;
    }
    return true;
}
} // namespace dingosdk::replay_keyframes
