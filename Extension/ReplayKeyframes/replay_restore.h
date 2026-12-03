#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Putting a copy of the replay editor's camera keyframes back (replay_editor.h put_keys), apart from the game: which of the
// editor's sessions it goes into, each of its keys made and written there, each session written into rebuilt, and what a
// call that fails partway leaves for the next call with the same copy to finish. Nothing is taken back on a failure (no
// removal of a key of the game's is known): a session the copy began is let in again, while every key it has is at one
// of the copy's times, and the next call writes only what the last one left unwritten, and only while it is still as that
// call left it. A key that went back is never written again, and one the player has changed, made or deleted since is
// theirs: either way an edit made between two calls stays as it is.
namespace dingosdk::replay_keyframes {
struct RestoreKey {
    int session{};
    double time{}; // on the replay's clock
};
// What a call left of one of the copy's keys in a session it began and did not finish, for the next call to go by.
struct LeftKey {
    enum class Was : std::uint8_t {
        open,    // not written yet (its write failed, or it could not go back then): `stamp` is the key left at its time
        put,     // it went back
        changed, // the player changed what was left at its time since: theirs, never written
    } was{Was::open};
    std::optional<std::uint64_t> stamp; // open: the session's key at its time as the call left it (none: no key there)
};
// The sessions calls with a copy began and did not finish (kept with the copy), each with what was left of the copy's keys
// there, by their place in the copy.
using Begun = std::map<int, std::map<std::size_t, LeftKey>>;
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
    // The session's key at the copy's key i's time as it is now: none when it has none there, else a stamp of it (its time
    // and its value) that stays the same while the player changes nothing of it. The game's add of a key changes something
    // of the others in its session too: a call looks at every stamp it goes by before it makes or writes anything there.
    std::function<std::optional<std::uint64_t>(std::size_t i)> stamp;
};
struct RestoreResult {
    std::size_t put{};     // the copy's keys back in the sessions this call wrote into or finished (by it or an earlier call)
    std::size_t changed{}; // of those it began, the ones left as the player has them now (changed since the last call)
    std::string why;       // empty: done; else why it is not
    bool unfinished{};     // part of it went back, and calling again with the same copy finishes it
};
// Two keys of a session this close are at the same time (the replay's frames are 1/60 s or more apart).
inline constexpr double same_key_time = 1.0 / 40.0;
// The copy's `keys` put back into each session with no keys of its own (`present`: the times of the keys each session has
// now; one with none need not be there), and into each one an earlier call with this copy began and did not finish
// (`begun`, kept with the copy) while every key it has is at the time of one of the copy's. A session is in `begun` from
// just before this copy's first key is written into it until a call ends with nothing in it failed. In a session it began,
// a call writes only the keys an earlier call left open, each only while the key at its time is still as that call left
// it (the same stamp; a key put there or changed by the player since is theirs, and left as it is), and rebuilds it. One
// the copy began that has a key of the player's own at another time now is left alone, as is any other session with keys;
// one with no keys at all is put back whole, as at first (the editor's sessions are new and empty on each visit).
RestoreResult restore(const std::vector<RestoreKey>& keys, const std::map<int, std::vector<double>>& present, Begun& begun, const RestoreGame& game);
} // namespace dingosdk::replay_keyframes
