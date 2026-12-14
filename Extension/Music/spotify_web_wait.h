#pragma once
#include "Engine/Core/Json/json.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// A playlist the player picks while Spotify has asked to be left alone (a 429's Retry-After,
// spotify_web.cpp) is held until the wait is over, and then started once: the last one picked,
// as a newer pick takes the place of the one held. (Before, it was started at once, and Spotify
// answered with another 429.) Here so that it can be tried without Spotify
// (Test/spotify_web_wait_tests.cpp). Times are milliseconds on one clock (GetTickCount64);
// `quiet_until` is when the wait ends, as it is now: a later 429 moves it on.
//
// A pick is held for two minutes at the most: by then the player has likely moved on (another
// station, a song changed in Spotify), so one whose wait ends later is let go rather than started
// over whatever plays then. The game lets go of it too when the player plays something else
// (spotify_web::forget_pick).
namespace dingosdk::spotify_web {
// The "error" of Spotify's answer to renewing the sign-in, read as what it is: JSON, an object,
// whose "error" is text (`{"error":"invalid_grant","error_description":"..."}`). Empty for any
// other answer. (It was looked for anywhere in what Spotify said: an answer that only spoke of
// "invalid_grant", in its description or in one cut short, forgot the sign-in, and one that
// wrote it another way did not. The review, 2026-12-12.)
inline std::string refusal_in(std::string_view body) {
    try {
        const auto json = Json::parse(body);
        if (json.is_object() && json.contains("error") && json.at("error").is_string()) return json.at("error").string();
    } catch (...) {}
    return {};
}
// Whether Spotify's answer to renewing the sign-in (its status and what it said) says the sign-in
// itself is no longer good: "invalid_grant", for one the player withdrew or whose token Spotify
// has taken back. Any other refusal (the application's id not known to it, an ask it could not
// read, trouble of its own) leaves the sign-in as good as it was, and it is kept: every 400 and
// 401 used to forget it, and the player had to sign in again.
inline bool sign_in_withdrawn(unsigned long status, std::string_view body) {
    return (status == 400 || status == 401) && refusal_in(body) == "invalid_grant";
}
// What Spotify called a refusal, for the log: that "error", or "no reason given". Its letters,
// digits and underscores only, up to the first thing that is none of them, and no more than 40.
inline std::string refusal_of(std::string_view body) {
    std::string said;
    for (const char c : refusal_in(body)) {
        if (said.size() >= 40 || (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '_')) break;
        said.push_back(c);
    }
    return said.empty() ? std::string("no reason given") : said;
}
// How long the sign-in is not asked to be renewed again after Spotify did not renew it, in
// milliseconds: what Spotify asked for when it said (a 429's or a 503's Retry-After, in seconds;
// 0 when it named none), no less than a second and no more than an hour; a minute after any
// other answer of Spotify's that is not its giving the tokens. Not at all (0) when Spotify was
// not reached: that is the connection's doing, and is tried again as soon as something asks.
inline constexpr std::uint64_t renew_again_ms = 60'000, renew_again_most_ms = 3'600'000;
inline std::uint64_t renewal_wait_ms(unsigned long status, unsigned long retry_after_s) {
    if (status == 0) return 0;
    if ((status == 429 || status == 503) && retry_after_s) return std::clamp<std::uint64_t>(std::uint64_t{retry_after_s} * 1000, 1000, renew_again_most_ms);
    return renew_again_ms;
}

// One of the account's players, as Spotify lists them (GET /v1/me/player/devices).
struct Device {
    std::string id, name, type; // (`type`: "Computer", "Smartphone", "Speaker"...)
    bool restricted{};          // Spotify takes no commands for it from an application like this
};
// Which of them a playlist is started on, by its id; empty for none. `here`: what this computer
// is called (Spotify's app is named after the computer it is on); `own`: the name of the game's
// own device, which is never the one (this is asked when it is not the player, and Spotify can
// list it for a while after it has stopped).
//
// When none of the account's players is the active one (Spotify's 404 to a start with no device
// named, as when its app was opened and has played nothing yet): this computer's first, then
// the last computer listed, then the first player listed.
//
// `only_here`, when the game's device was on and has stopped (spotify_device.h's off()): Spotify
// may hold it, or another, to be the active one, and what plays on another device is not heard in
// the game, so the start names its device whatever is active. Only the Spotify app on this
// computer will do then: named as this computer, a computer, with an id, and one Spotify takes
// commands for. With none such nothing is started anywhere: it used to fall back as above, to a
// phone or another computer of the player's, which then began to play (the review, 2026-12-12).
inline std::string device_to_start(const std::vector<Device>& devices, const std::vector<std::string>& here, std::string_view own, bool only_here) {
    const auto same = [](std::string_view a, std::string_view b) {
        return !a.empty() && a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
    };
    const auto is_here = [&](const Device& device) {
        return std::any_of(here.begin(), here.end(), [&](const std::string& name) { return same(name, device.name); });
    };
    std::string found;
    for (const auto& device : devices) {
        if (device.name == own) continue;
        if (only_here) {
            if (is_here(device) && device.type == "Computer" && !device.id.empty() && !device.restricted) return device.id;
            continue;
        }
        if (is_here(device)) return device.id;
        if (found.empty() || device.type == "Computer") found = device.id;
    }
    return found;
}

// The playlist the game last asked its own device for (spotify_web::play), with the player's
// selection it was picked in (external_player::selection): when the device is given up on over
// refused keys, that playlist is started again in Spotify's app (spotify_station.cpp). Only the
// one the player still means: let go of by a later pick wherever it is played, by leaving the
// station and by signing out (`forget`), and not given when the player has asked anything else of
// their music since it was picked (`selection` has moved on: a pause, a skip). It was kept
// through all of those, and a playlist picked after it was started over (the review, 2026-12-12).
class DevicePick {
public:
    struct Pick {
        std::string playlist, track;
    };
    void picked(std::string playlist, std::string track, std::uint64_t now, std::uint64_t selection) {
        pick_ = {std::move(playlist), std::move(track)};
        at_ = now;
        selection_ = selection;
    }
    void forget() { pick_ = {}; }
    // Given once, to be started again: when it was picked no longer ago than `within_ms`, in the
    // selection that is `selection` still. (None when the player has asked something else of
    // their music since they picked it, a skip say: it is no longer where they are in it. That
    // is not the same as the player having let their music go, which is the caller's to tell:
    // spotify_station_policy.h's take_over.)
    std::optional<Pick> again(std::uint64_t now, std::uint64_t within_ms, std::uint64_t selection) {
        if (pick_.playlist.empty() || now - at_ > within_ms || selection_ != selection) return std::nullopt;
        return std::exchange(pick_, {});
    }

private:
    Pick pick_;
    std::uint64_t at_{}, selection_{};
};
// A start as it waits in line for Spotify's thread:
// "play <playlist> [<track>] [for=<selection>] [at=<time>]".
// One the game asks for by itself (the playlist above, started again) carries the selection of
// the player's it is good for, so that what it is good for goes with it wherever it waits: in
// line, held through a wait of Spotify's or of the sign-in's, and through the look for the
// player to start it on. (It was kept beside the line, and looked at once, before that look:
// the review of 2026-12-12 found a pause made during it played over.)
// Any start carries the time it was asked for (`at`, as GetTickCount64 has it), from which the
// two minutes it may take are counted, wherever it spends them: start_within_ms, below. (They
// were counted from when Spotify's thread came to it, or from the answer that made it wait,
// and not looked at after the wait: the fifth review of 2026-12-13.)
struct Play {
    std::string playlist, track;
    std::optional<std::uint64_t> wanted_for{}, at{};
};
inline std::string play_command(const std::string& playlist, const std::string& track, std::optional<std::uint64_t> wanted_for = std::nullopt,
    std::optional<std::uint64_t> at = std::nullopt) {
    auto command = "play " + playlist;
    if (!track.empty()) command += " " + track;
    if (wanted_for) command += " for=" + std::to_string(*wanted_for);
    if (at) command += " at=" + std::to_string(*at);
    return command;
}
inline Play play_of(std::string_view command) {
    Play play;
    if (!command.starts_with("play ")) return play;
    command.remove_prefix(5);
    std::vector<std::string_view> words;
    while (!command.empty()) {
        const auto space = command.find(' ');
        if (space != 0) words.push_back(command.substr(0, space));
        command.remove_prefix(space == std::string_view::npos ? command.size() : space + 1);
    }
    // (The two at the end, in the order play_command writes them.)
    const auto number_of = [&](std::string_view key, std::optional<std::uint64_t>& into) {
        if (words.empty() || !words.back().starts_with(key)) return;
        const auto number = words.back().substr(key.size());
        std::uint64_t value{};
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (error == std::errc() && end == number.data() + number.size() && !number.empty()) into = value;
        words.pop_back();
    };
    number_of("at=", play.at);
    number_of("for=", play.wanted_for);
    if (!words.empty()) play.playlist = words[0];
    if (words.size() > 1) play.track = words[1];
    return play;
}
// Whether a start is still wanted, asked before anything is done for it and again just before
// Spotify is told to play. One of the game's own is let go for good when the player has asked
// something else of their music since (`selection` is no longer the one it is good for: `no`).
// While the game has their music paused (`game_paused`: music_inject.cpp pauses Spotify when the
// game stops asking for the song's sound) it is not made, but is still the one meant: `later`,
// kept for when the game plays again (PlayHold's keep). A pick of the player's own is always
// wanted: a newer one takes its place in line (line_up), and leaving lets go of it.
enum class Wanted { yes, later, no };
inline Wanted wanted(const Play& play, std::uint64_t selection, bool game_paused) {
    if (!play.wanted_for) return Wanted::yes;
    if (*play.wanted_for != selection) return Wanted::no;
    return game_paused ? Wanted::later : Wanted::yes;
}
// How long after it was asked for a start is still made: a playlist that begins to play long
// after the pick or the device's stop it answers is a surprise. Counted from the asking
// (Play's `at`), through the line, a wait of Spotify's or of the sign-in's, a pause of the
// game's music, the look for the player to start it on and the token's renewal: asked where
// it is held (PlayHold), and once more with `wanted` just before Spotify is told to play.
// A start with no time on it is never too late here (PlayHold counts for it from when it
// first waited).
inline constexpr std::uint64_t start_within_ms = 120'000;
inline bool too_late(std::optional<std::uint64_t> at, std::uint64_t now) { return at && now > *at && now - *at > start_within_ms; }
inline bool too_late(const Play& play, std::uint64_t now) { return too_late(play.at, now); }
// A start of the game's own, as it is counted while on its way (OwnStarts): the selection it
// is good for, and the time it was asked at, when it says one.
struct OwnStart {
    std::uint64_t selection{};
    std::optional<std::uint64_t> at{};
    friend bool operator==(const OwnStart&, const OwnStart&) = default;
};
// That of a command when it is a start of the game's own; none for any other.
inline std::optional<OwnStart> own_start(std::string_view command) {
    if (!command.starts_with("play ")) return std::nullopt;
    const auto play = play_of(command);
    return play.wanted_for ? std::optional(OwnStart{*play.wanted_for, play.at}) : std::nullopt;
}
// Whether a start of the game's own is on its way for a selection of the player's: from when
// it is put in line for Spotify's thread, through that thread taking it, the look for the
// player to start it on, the token's renewal and whatever it is held for, to the request that
// starts it, or to its being let go, replaced, too late or failed. Until then it is what is to
// play, and nothing else is asked of the app: neither by the game as its own music plays again
// (music_inject.cpp) nor by the station's next try (spotify_station.cpp). Only the held part
// of that way was known of: a start still in line, or with its look for the player still out,
// was played ahead of (the fifth review of 2026-12-13).
// For that selection alone: one asked for before the player asked something else of their
// music is not what is to play, and is let go once Spotify's thread comes to it.
// Each part is said as it changes and none is counted twice, so one start ending does not hide
// another that has come since. `taken` is said before the line it was taken from is said
// again, and `held` before `done`: a start is then on its way at every moment between.
//
// Not one asked for too long ago (too_late), wherever it is on that way: Spotify's thread
// lets go of it once it comes to it, and nothing is to play for it. Each is counted with the
// time it was asked at, so that those who ask know it as that time passes, without Spotify's
// thread having to come to it first, which a sign-in in the browser can keep it from for
// minutes. (Counted by its selection alone, one past its two minutes held back the game's
// play, and the station's next try, until the thread was free to let go of it: the sixth
// review of 2026-12-13.) But for the request that starts it: the last look at its time is
// `sends`, and from a yes there to `sent` it is on its way whatever the time. That look and
// `any` take the time (`clock`) with the lock held, so the two agree: a start `any` found too
// late is found so by `sends` after it, and is not sent after something else was played in
// its place.
// Any thread.
class OwnStarts {
public:
    // The line as it is now: said under its lock, each time it changes.
    void lined(const std::deque<std::string>& commands) {
        std::vector<OwnStart> starts;
        for (const auto& waiting : commands)
            if (const auto start = own_start(waiting)) starts.push_back(*start);
        std::lock_guard lock(mutex_);
        in_line_ = std::move(starts);
    }
    // A command taken to be done, from the line or from what was held; and done with, however
    // it ended.
    void taken(std::string_view command) {
        const auto start = own_start(command);
        if (!start) return;
        std::lock_guard lock(mutex_);
        doing_.push_back(*start);
    }
    void done(std::string_view command) {
        const auto start = own_start(command);
        if (!start) return;
        std::lock_guard lock(mutex_);
        if (const auto found = std::find(doing_.begin(), doing_.end(), *start); found != doing_.end()) doing_.erase(found);
    }
    // What is held now, when it is one of the game's own (PlayHold's games_for), and since
    // when it has waited (PlayHold's since: the time it was asked at, when it says one).
    void held(std::optional<std::uint64_t> selection, std::uint64_t since) {
        std::lock_guard lock(mutex_);
        held_ = selection ? std::optional(OwnStart{*selection, since}) : std::nullopt;
    }
    // The last look at a start's time, just before Spotify is told to play: whether it is
    // still in time. When it is, and is one of the game's own, it is being sent from here
    // until `sent` is said (once the request is over, however it went).
    template <class Clock> bool sends(const Play& play, Clock&& clock) {
        std::lock_guard lock(mutex_);
        if (too_late(play, clock())) return false;
        if (play.wanted_for) sending_ = *play.wanted_for;
        return true;
    }
    void sent() {
        std::lock_guard lock(mutex_);
        sending_.reset();
    }
    template <class Clock> bool any(std::uint64_t selection, Clock&& clock) const {
        std::lock_guard lock(mutex_);
        if (sending_ == selection) return true;
        const std::uint64_t now = clock();
        const auto on_its_way = [&](const OwnStart& start) { return start.selection == selection && !too_late(start.at, now); };
        return std::any_of(in_line_.begin(), in_line_.end(), on_its_way) || std::any_of(doing_.begin(), doing_.end(), on_its_way) || (held_ && on_its_way(*held_));
    }

private:
    mutable std::mutex mutex_;
    std::vector<OwnStart> in_line_, doing_;
    std::optional<OwnStart> held_;
    // (Spotify's thread sends one at a time.)
    std::optional<std::uint64_t> sending_;
};
// The last of a start, in the order that matters. The token it is sent with is had first
// (`token`: a renewal takes a moment, in which the player may ask something else). Then it is
// asked once more whether the start is still wanted (`still_wanted`), and only then is it sent
// (`send`), with that token and no other look for one. The look came before the token was had,
// when the list of players had taken it past its renewal: a pause or a sign-out made during the
// renewal was played over (the third review of 2026-12-12).
enum class Sent {
    sent,
    no_token,  // none to be had (not signed in, or the sign-in is not being renewed for now)
    later,     // the game has the music paused: kept for when it plays again
    cancelled, // the player has asked something else since
};
template <class Token, class StillWanted, class Send> Sent send_start(Token&& token, StillWanted&& still_wanted, Send&& send) {
    const auto bearer = token();
    if (bearer.empty()) return Sent::no_token;
    switch (still_wanted()) {
    case Wanted::no: return Sent::cancelled;
    case Wanted::later: return Sent::later;
    case Wanted::yes: break;
    }
    send(bearer);
    return Sent::sent;
}
// A start held: a playlist the player picked while Spotify's wait lasts (the top of this file),
// and one of the game's own (wanted) through that wait and through a pause of the game's music.
// One at a time, with the one time it has waited since: a newer pick takes its place whatever
// it waits on, it is given back only once nothing it waits on is left, and going from one wait
// to the other does not begin its two minutes again. (There were two of these, one for each
// wait. A pick that had to wait for Spotify was thrown away along with an older start of the
// game's kept through its pause; a start kept through the pause was made inside Spotify's wait
// once the game played again; and one passed from one to the other was held for two minutes by
// each. The fourth review of 2026-12-12.)
class PlayHold {
public:
    static constexpr std::uint64_t most_held_ms = start_within_ms;
    // How often one of the game's own is looked at while it is held: nothing says when the game
    // plays again, or that the player has asked something else of their music.
    static constexpr std::uint64_t look_every_ms = 250;

    // A play picked at `now`: given back to be started now, or held (and empty given back) while
    // the wait lasts. Either way, one held before is let go, whatever it waited on: this pick is
    // the newer. (One whose wait is longer than a pick is held for is not held either:
    // `holding()` says which.)
    std::string picked(std::string play, std::uint64_t now, std::uint64_t quiet_until) {
        given_.clear();
        const auto since = since_of(play, now);
        return hold(std::move(play), now, quiet_until, since);
    }
    // The play last given back by `due`, asked for again because Spotify answered it with another
    // wait: held from when it first waited, not from now, so the two minutes still count from
    // then. (Any other play is held as one picked now.)
    std::string again(std::string play, std::uint64_t now, std::uint64_t quiet_until) {
        const auto since = since_of(play, now);
        given_.clear();
        return hold(std::move(play), now, quiet_until, since);
    }
    // One of the game's own whose turn came while the game had the music paused (wanted's
    // `later`): held for when it plays again, whatever Spotify's wait is, and from when it first
    // waited, as `again` counts it. (It was dropped, and with the station's first try used up
    // on it nothing named the playlist again: after the pause the app was only asked to play
    // what it had. The third review of 2026-12-12.)
    void keep(std::string play, std::uint64_t now) {
        const auto since = since_of(play, now);
        given_.clear();
        set(std::move(play), since);
    }
    // Whether the play held is still wanted (wanted, above), for `due`: one of the game's own
    // is not once the player's selection has moved on, and is for later while the game has
    // their music paused. A pick of the player's own always is; so is nothing held.
    Wanted held_wanted(std::uint64_t selection, bool game_paused) const {
        return held_.empty() ? Wanted::yes : wanted(play_of(held_), selection, game_paused);
    }
    // The play held, given back (and no longer held) once nothing it waits on is left: Spotify's
    // wait is over, and it is wanted now (`is`: held_wanted). Otherwise empty. One no longer
    // wanted is let go, and so is one held too long, whatever it waits on.
    std::string due(std::uint64_t now, std::uint64_t quiet_until, Wanted is = Wanted::yes) {
        if (held_.empty()) return {};
        if (is == Wanted::no || (now > since_ && now - since_ > most_held_ms)) {
            held_.clear();
            return {};
        }
        if (now < quiet_until || is == Wanted::later) return {};
        given_ = held_;
        given_since_ = since_;
        return std::exchange(held_, {});
    }
    // When to look again for a held play: the end of the wait, or when it has been held too long,
    // whichever is first; and for one of the game's own in a moment, if that is sooner. None
    // when nothing is held.
    std::optional<std::uint64_t> wake_at(std::uint64_t now, std::uint64_t quiet_until) const {
        if (held_.empty()) return std::nullopt;
        auto at = quiet_until;
        if (games_ && (now >= quiet_until || now + look_every_ms < quiet_until)) at = now + look_every_ms;
        const auto expires = since_ + most_held_ms + 1;
        return at < expires ? at : expires;
    }
    bool holding() const { return !held_.empty(); }
    // Whether what is held is one of the game's own; and the selection it is good for.
    bool games() const { return !held_.empty() && games_; }
    std::optional<std::uint64_t> games_for() const { return held_.empty() ? std::nullopt : play_of(held_).wanted_for; }
    // Since when what is held has waited, from which its two minutes are counted (since_of).
    std::uint64_t since() const { return since_; }
    // Let go of what is held (the player played something else, or signed out).
    void clear() {
        held_.clear();
        given_.clear();
    }

private:
    // Since when a play has waited: since it was asked for, which it says itself (Play's `at`).
    // For one that does not: since it first waited, for the one `due` last gave back.
    std::uint64_t since_of(const std::string& play, std::uint64_t now) const {
        if (const auto at = play_of(play).at) return *at;
        return !given_.empty() && play == given_ ? given_since_ : now;
    }
    void set(std::string play, std::uint64_t since) {
        games_ = play_of(play).wanted_for.has_value();
        held_ = std::move(play);
        since_ = since;
    }
    // Held while the wait lasts, if it ends within two minutes of when the play first waited.
    std::string hold(std::string play, std::uint64_t now, std::uint64_t quiet_until, std::uint64_t since) {
        held_.clear();
        if (now < quiet_until) {
            if (quiet_until <= since || quiet_until - since <= most_held_ms) set(std::move(play), since);
            return {};
        }
        return play;
    }
    std::string held_, given_;
    std::uint64_t since_{}, given_since_{};
    bool games_{};
};

// A command put in line for Spotify's thread ("play <id>", "unpick", "queue", ...). Of a pick and
// a let-go still waiting in line, the last asked for wins: a pick takes the place of an earlier
// pick or let-go (it replaces what is held itself), and a let-go takes the place of an earlier
// pick (it was let go before it was started). So a pick followed by leaving the station while
// Spotify's thread was busy (a refresh, a wait) is never started once it is free; a let-go and
// then a pick starts that pick once. A look at the queue waiting is asked for once.
inline void line_up(std::deque<std::string>& commands, std::string command) {
    const bool pick = command.starts_with("play "), unpick = command == "unpick";
    if (pick || unpick) std::erase_if(commands, [](const std::string& waiting) { return waiting.starts_with("play ") || waiting == "unpick"; });
    else if (command == "queue") std::erase_if(commands, [](const std::string& waiting) { return waiting == "queue"; });
    commands.push_back(std::move(command));
}
} // namespace dingosdk::spotify_web
