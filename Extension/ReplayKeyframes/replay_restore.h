#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Putting a copy of the replay editor's camera keyframes back (replay_editor.h put_keys), apart from the game: which of the
// editor's sessions it goes into, each of its keys made and written there, each session written into rebuilt, and what a
// call that fails partway leaves for the next call with the same copy to finish. Nothing is taken back on a failure (no
// removal of a key of the game's is known): a session the copy began is let in again, while every key it has is at one
// of the copy's times, and the next call writes only what the last one left unwritten, and only while it is still as that
// call left it. A key that went back is never written again, and one the player has changed, made or deleted since is
// theirs: either way an edit made between two calls stays as it is, a key deleted stays deleted. That retry history lasts
// as long as the editor session it was made in: the next time the editor opens, its sessions are new and the copy goes
// back whole.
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
// A session calls with a copy have written into: whether it is done (every key of the copy's that could go back did, none
// waits outside the trim, and it was rebuilt: nothing more goes into it), whether it was written into and not rebuilt since,
// and what was left of each of the copy's keys there, by its place in the copy.
struct BegunSession {
    bool done{};
    bool needs_rebuild{};
    std::map<std::size_t, LeftKey> keys;
};
using Begun = std::map<int, BegunSession>;
// What calls with a copy left for the next (kept with the copy): the editor session they were made in (each time the
// editor opens is a new one, counted from 1; 0 none yet), and the sessions they wrote into there, done or not.
struct RestoreHistory {
    std::uint64_t editor{};
    Begun begun;
};
// Whether a call has left part of the copy for another to finish (a session it began and is not done with).
inline bool unfinished(const RestoreHistory& history) {
    for (const auto& [session, begun] : history.begun)
        if (!begun.done) return true;
    return false;
}
// The game, as a restore sees it.
struct RestoreGame {
    // Whether a key can go back at this time now: on the footage the replay still has, within what the editor shows, and
    // kept there by the game's add.
    std::function<bool(double time)> placeable;
    // Whether a time that is not placeable is only outside the editor's trim: its key can go back once the trim is widened.
    std::function<bool(double time)> trimmed_away;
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
// Whether a key at the time `at` in the session of the copy's key i is that key: that close to it, and no nearer to another
// of the copy's keys there (two on neighbouring frames are closer together than same_key_time).
bool is_copy_key(const std::vector<RestoreKey>& keys, std::size_t i, double at) noexcept;
// The copy's `keys` put back, in the editor session `editor`, into each session with no keys of its own (`present`:
// every session the editor has now, with the times of its keys; one not there is passed over), and into each one an
// earlier call with this copy began in this same editor session and is not done with (`history`, kept with the copy)
// while every key it has is at the time of one of the copy's. A session is in the history from just before this copy's
// first key is written into it until the editor session ends: done once a call ends with nothing in it failed, and not
// written into again. In a session it began, a call writes only the keys an earlier call left open, each only while the
// key at its time is still as that call left it (the same stamp; a key put there, changed or deleted by the player since
// is theirs, and left as it is, even with the session emptied), and rebuilds it if it was written into since it last
// was. One the copy began that has a key of the player's own at another time now is left alone, as is any other session
// with keys. The history is of one editor session: in another, it is forgotten (the editor makes its sessions anew each
// time it opens).
RestoreResult restore(const std::vector<RestoreKey>& keys, const std::map<int, std::vector<double>>& present, std::uint64_t editor,
                      RestoreHistory& history, const RestoreGame& game);

// The replay a copy of the keys was taken from (replay_editor copy_keys): its footage on the replay's clock, and its
// chunks' clock ranges. A key's value holds the replay's own targets, so a copy goes back only into the replay it came
// from: another replay open when it is put back (the editor opened on other footage) has another start or other chunks,
// and the copy is refused with `another_replay` (the review, 2026-12-08). The game goes on recording while the editor is
// closed, so on the next visit the same replay has more footage (its last chunk longer, or chunks after it: seen in the
// game, 142 s to 234 s between two visits); that is still the replay the copy came from, its keys on footage it still has.
struct ReplayIdentity {
    double from{}, to{};
    std::vector<std::pair<double, double>> chunks; // each chunk's clock from and to, in the replay's order
};
// Whether `now` is the replay `copied` was taken from, with or without more footage recorded since: the same start, and
// the copy's chunks are the first of now's, each with the same start and end, except the copy's last, which now's may go
// on past; each time within half a frame (the replay's clock is in whole frames of 1/60 s). Footage cut short, another
// start or other chunks is another replay. A copy taken of no footage (from and to both 0) fits no replay.
bool same_replay(const ReplayIdentity& copied, const ReplayIdentity& now) noexcept;
inline constexpr std::string_view another_replay = "this copy is of another replay";
} // namespace dingosdk::replay_keyframes
