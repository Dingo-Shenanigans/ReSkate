#pragma once
#include <cstddef>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

// Putting a copy of the replay editor's camera keyframes back (replay_editor.h put_keys), apart from the game: which of the
// editor's sessions it goes into, each of its keys made and written there, each session written into rebuilt, and what a
// call that fails partway leaves for the next call with the same copy to finish. Nothing is taken back on a failure (no
// removal of a key of the game's is known): a session the copy began is let in again, while every key it has is the
// copy's, and the next call writes each of its keys again and rebuilds it.
namespace dingosdk::replay_keyframes {
struct RestoreKey {
    int session{};
    double time{}; // on the replay's clock
};
// The game, as a restore sees it.
struct RestoreGame {
    // Whether a key can go back at this time now: on the footage the replay still has, within what the editor shows, and
    // kept there by the game's add.
    std::function<bool(double time)> placeable;
    // The copy's key i made in its session (by the game's add, unless the session has a key at its time already) and given
    // its kept value, read back the same. False when any of that failed.
    std::function<bool(std::size_t i)> put;
    // A session's keys built into what the camera plays (the game's own rebuild). False when that failed.
    std::function<bool(int session)> rebuild;
};
struct RestoreResult {
    std::size_t put{}; // the copy's keys written back by this call (a call that finishes a session writes each of its keys)
    std::string why;   // empty: done; else why it is not
    bool unfinished{}; // part of it went back, and calling again with the same copy finishes it
};
// Two keys of a session this close are at the same time (the replay's frames are 1/60 s or more apart).
inline constexpr double same_key_time = 1.0 / 40.0;
// The copy's `keys` put back into each session with no keys of its own (`present`: the times of the keys each session has
// now; one with none need not be there), and into each one an earlier call with this copy began and did not finish
// (`begun`, kept with the copy) while every key it has is at the time of one of the copy's. A session is in `begun` from
// just before this copy's first key is written into it until a call writes all of its keys that can go back and rebuilds
// it. One the copy began that has a key of the player's own now is left alone, as is any other session with keys.
RestoreResult restore(const std::vector<RestoreKey>& keys, const std::map<int, std::vector<double>>& present, std::set<int>& begun,
                      const RestoreGame& game);
} // namespace dingosdk::replay_keyframes
