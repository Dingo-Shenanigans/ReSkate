#pragma once
#include <algorithm>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

// When Spotify will not give the game's device the keys to its songs (spotify_device.cpp).
//
// Spotify gives the key to each song's sound only to accounts it still lets play on devices
// like this one (librespot's issue 1649: since late 2025, newer accounts get none). Without it,
// librespot logs "error audio key 0 1" for each song, cannot play it, and skips to the next one.
// Spotify's app then shows "Playing on ReSkate" stuck at 0:00, with the songs skipping by
// themselves, and the game has no song to show. Code 1 is a refusal; code 2 is Spotify asking
// for fewer requests, which goes away by itself, and is not counted.
namespace dingosdk::spotify_device::policy {
// Songs in a row whose key was refused, with none played between them, before the device is
// given up on. (One song can be refused for a reason of its own; several in a row cannot.)
inline constexpr int refused_in_a_row = 3;

// The code in a line of librespot's log saying Spotify did not give a song's key ("ERROR: error
// audio key 0 1": 1; the code is hex), or -1 for any other line.
constexpr int key_error(std::string_view line) noexcept {
    constexpr std::string_view said = "error audio key 0 ";
    const auto at = line.find(said);
    if (at == std::string_view::npos) return -1;
    const auto code = line.substr(at + said.size());
    if (code.empty() || code.size() > 2) return -1;
    int value = 0;
    for (const char c : code) {
        if (c >= '0' && c <= '9') value = value * 16 + (c - '0');
        else if (c >= 'a' && c <= 'f') value = value * 16 + (c - 'a' + 10);
        else return -1;
    }
    return value;
}

// Whether a line of librespot's log ("ERROR: error audio key 0 1") is a song's key refused.
constexpr bool key_refused(std::string_view line) noexcept { return key_error(line) == 1; }

// Whether a line the game asks of the device (SpotifyHelper/src/lib.rs) asks it for music: to
// play, to go to another song, to bring over what Spotify plays elsewhere, or something to
// play. A device asked for one of those may be giving sound a moment later, whatever it last
// said of itself (external_player_policy.h's OwnStop). Not a pause, nor being made the one
// playing with nothing in it, nor being told that the player has gone on or to end.
constexpr bool asks_for_music(std::string_view line) noexcept {
    const auto word = line.substr(0, line.find(' '));
    return word == "play" || word == "next" || word == "prev" || word == "transfer" || word == "load" || word == "tracks" || word == "shuffle";
}

// The game asking the device for the same pick again within this many seconds is that pick, not
// another (the game asks twice for one pick at times).
inline constexpr double same_pick_seconds = 2.0;

// Key errors kept waiting for their song at the most (each is paired as its load says so; past
// this, one was lost, and none waiting is counted until they are all answered for or gone).
inline constexpr std::size_t most_unpaired_keys = 8;

// How long a key error waits for its song's NO_KEY, in seconds. librespot hands the answer to the
// song's load as it logs the error, and the load says so at once (milliseconds); one not said by
// then never will be (the load was let go of while it waited: the player skipped on), and it is let
// go of, so it does not keep the ones after it from being counted. (A load that did say so later,
// held up past this, could be taken for a newer song's refusal and the count fooled: so giving up
// only stops the device for the run, and keeps its pairing. spotify_device.cpp, the review 2026-12-08.
// And so a count is `sure`, and what it comes to kept for the next start, only when no error was
// let go of this way while it was made: the review, 2026-12-12.)
inline constexpr double key_answer_seconds = 5.0;

// What is kept from one run to the next of an account Spotify would not play on the device
// (spotify_device.cpp's through-app.txt, one line): why, and for refused keys which account,
// as Spotify names it. The player's Spotify goes through its own app at the next start for
// either; refused keys also hold the game off the device then, for that account alone, until a
// song plays on it. The player sees that on the setup page and in the music screen, plays in
// Spotify's app with "This computer" as its device, and tries the device again by picking
// "ReSkate" in Spotify's device list and playing a song: one that plays lets go of what is kept,
// and so does another account coming on the device. (Deleting the file does the same.)
struct Kept {
    enum class Why { none, keys_refused, not_premium } why{Why::none};
    std::string account;
};
inline constexpr std::string_view kept_keys_refused = "keys-refused", kept_not_premium = "not-premium";
// The line kept. Refused keys with no account to name are not kept at all (empty).
inline std::string kept_line(Kept::Why why, std::string_view account) {
    if (why == Kept::Why::not_premium) return std::string(kept_not_premium);
    if (why != Kept::Why::keys_refused || account.empty()) return {};
    return std::string(kept_keys_refused) + " " + std::string(account);
}
// What a line kept says. A refusal with no account after it holds nothing off (`none`): the
// account it was counted for is not known, and the one on the device now may be another.
inline Kept kept_of(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.remove_suffix(1);
    if (line == kept_not_premium) return {Kept::Why::not_premium, {}};
    if (line.size() > kept_keys_refused.size() + 1 && line.starts_with(kept_keys_refused) && line[kept_keys_refused.size()] == ' ')
        return {Kept::Why::keys_refused, std::string(line.substr(kept_keys_refused.size() + 1))};
    return {};
}
// Whether what is kept holds the game off the device for the account that is on it now.
inline bool kept_holds_off(const Kept& kept, std::string_view account) {
    return kept.why == Kept::Why::keys_refused && !kept.account.empty() && kept.account == account;
}

// Counts the songs refused since a song last played, on the Spotify session that is on the device
// now. Each song once for each pick: the device asks again for a song the game picked when its key
// was not given (SpotifyHelper/src/lib.rs's `retry`, twice at the most), and one song refused on the
// first try and on both retries is one refused song, not three (the review, 2026-12-07). Three
// different songs refused in a row still give up, and so does the same song picked again by the
// player and refused each time.
//
// Which song a refusal belongs to: librespot logs "error audio key 0 1" with no song in it, and
// can be loading two songs at once (the one asked for, and the next one ahead of time), so the
// song last logged as loading is not always the one refused (the review, 2026-12-07). The device
// says `NO_KEY <uri> answered` from the thread that was loading that song when Spotify answered
// its ask for the key with an error (`unanswered` when no answer came: not counted), and the
// error's line comes before it (SpotifyHelper/src/lib.rs's `Log`). The code is not in that
// answer (librespot logs it where the song is not known), and two songs' NO_KEY can come in the
// other order from their errors. So a NO_KEY is counted only when every error waiting for its song
// has the same code, when which one is its own does not matter: all refusals (code 1), counted;
// all Spotify asking for fewer requests (code 2), not. Once which is whose is not known, none of
// those waiting is counted, nor any that come before they are all answered for (or gone): a
// pairing is not let go of on a guess (the review, 2026-12-08). That is so when the codes waiting
// are mixed, and when a song plays or the session changes with answers still on their way: the
// count starts again, and a late answer could be from before it or after (the review, 2026-12-08).
struct Refusals {
    struct Waiting {
        double at;                     // when its error was logged, in seconds
        bool refused;                  // code 1
    };
    int in_a_row{};
    std::deque<Waiting> keys;          // key errors waiting for their song's NO_KEY, oldest first
    bool keys_unsure{};                // which of those is whose is not known: none of them counted
    // Each refusal counted since the count began had its own error with it: no error was let go
    // of unanswered meanwhile (whose answer, coming late, is taken for a newer one's), and none
    // waited with an error of another kind. A count that is not sure still gives the device up
    // for the run; it is not kept for the next (spotify_device.cpp).
    bool sure{true};
    // An error was let go of with no answer to it in this session (it waited too long, or more
    // waited than are kept). Its answer can still come, however much later, and be taken for a
    // newer song's error: until the session changes no count is sure, whatever played since
    // and however empty `keys` is. (A song playing made the count sure again with that answer
    // still on its way, and a count of three with one such answer in it was kept for the next
    // start: the second review of 2026-12-12.)
    bool stray{};
    std::vector<std::string> songs;    // the songs refused since one last played, in this pick
    std::string pick;                  // the game's last pick (its line to the device)
    double pick_at{-1e9};              // when, in seconds
    // The game picked something to play (`line`, its ask of the device, at `seconds`): a song
    // refused before is counted again if it is refused for this pick. The same line within
    // same_pick_seconds of the last is the same pick.
    void picked(std::string_view line, double seconds) {
        if (line == pick && seconds - pick_at < same_pick_seconds) return;
        pick = std::string(line);
        pick_at = seconds;
        songs.clear();
    }
    // A key was refused: whether that makes enough in a row to give up.
    constexpr bool refused() noexcept { return ++in_a_row == refused_in_a_row; }
    // `song`'s key was refused (empty: not known, counted): whether that makes enough songs in a
    // row to give up. A song already refused in this pick, since one played, is not counted again.
    bool refused(std::string_view song) {
        if (!song.empty()) {
            if (std::find(songs.begin(), songs.end(), song) != songs.end()) return false;
            songs.emplace_back(song);
        }
        return refused();
    }
    // A song played: the account can play here. The count starts again; answers still on their way
    // are waited for, and not counted (each could be from before or after).
    void played() noexcept {
        in_a_row = 0;
        songs.clear();
        if (!keys.empty()) keys_unsure = true;
        // (Those still waiting may yet go unanswered, and one let go of may yet be answered.)
        sure = keys.empty() && !stray;
    }
    // The session changed (an account came on, or went): what the last one was refused is not
    // counted against the next, which may be another account. (Nor is an answer the last one
    // left unanswered waited for in this one: errors still waiting are, and make it unsure
    // again if they are let go of.)
    void session_changed() noexcept {
        stray = false;
        played();
    }
    // The errors waited for longer than key_answer_seconds at `seconds` are let go of.
    void expire(double seconds) {
        while (!keys.empty() && seconds - keys.front().at > key_answer_seconds) {
            keys.pop_front();
            sure = false;
            stray = true;
        }
        if (keys.empty()) keys_unsure = false;
    }
    // A line the device told the game at `seconds` (SpotifyHelper/src/lib.rs: its first part, the
    // second and the third, or empty): whether it makes enough refusals in a row to give up.
    bool heard(std::string_view kind, std::string_view text, std::string_view more = {}, double seconds = 0.0) {
        if (kind == "LOG") {
            if (const int code = key_error(text); code >= 0) {
                expire(seconds);
                if (keys.size() >= most_unpaired_keys) {
                    keys.pop_front();
                    keys_unsure = true;
                    sure = false;
                    stray = true;
                }
                keys.push_back({seconds, code == 1});
            }
            return false;
        }
        if (kind == "NO_KEY") {
            if (more != "answered") return false; // no answer came (its error is not one of those waiting)
            expire(seconds);
            if (keys.empty()) return false;       // no error said for it
            const auto refusal = [](const Waiting& w) { return w.refused; };
            const bool all = std::all_of(keys.begin(), keys.end(), refusal);
            const bool none = std::none_of(keys.begin(), keys.end(), refusal);
            const bool count = all && !keys_unsure;
            if (!all && !none) {
                keys_unsure = true;
                sure = false;
            }
            // Its own, or one just like it (all alike), or not known (none counted): the newest, as an
            // answer comes at once, and an old one left waiting is one whose song never said so.
            keys.pop_back();
            if (keys.empty()) keys_unsure = false;
            return count && refused(text);
        }
        // (PLAYED is the game's own word, said when a second of a song's sound has come from the
        // device: spotify_device.cpp. It used to be the device's TRACK, which says a song was
        // loaded: one whose key did not come can load all the same, to give no sound, and the
        // count started again for it.)
        if (kind == "PLAYED") played();
        else if (kind == "CONNECTED" || kind == "DISCONNECTED") session_changed();
        return false;
    }
};
} // namespace dingosdk::spotify_device::policy
