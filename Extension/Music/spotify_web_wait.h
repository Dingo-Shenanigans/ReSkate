#pragma once
#include "Engine/Core/Json/json.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <deque>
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
// A start as it waits in line for Spotify's thread: "play <playlist> [<track>] [for=<selection>]".
// One the game asks for by itself (the playlist above, started again) carries the selection of
// the player's it is good for, so that what it is good for goes with it wherever it waits: in
// line, held through a wait of Spotify's or of the sign-in's, and through the look for the
// player to start it on. (It was kept beside the line, and looked at once, before that look:
// the review of 2026-12-12 found a pause made during it played over.)
struct Play {
    std::string playlist, track;
    std::optional<std::uint64_t> wanted_for;
};
inline std::string play_command(const std::string& playlist, const std::string& track, std::optional<std::uint64_t> wanted_for = std::nullopt) {
    auto command = "play " + playlist;
    if (!track.empty()) command += " " + track;
    if (wanted_for) command += " for=" + std::to_string(*wanted_for);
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
    if (!words.empty() && words.back().starts_with("for=")) {
        const auto number = words.back().substr(4);
        std::uint64_t selection{};
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), selection);
        if (error == std::errc() && end == number.data() + number.size() && !number.empty()) play.wanted_for = selection;
        words.pop_back();
    }
    if (!words.empty()) play.playlist = words[0];
    if (words.size() > 1) play.track = words[1];
    return play;
}
// Whether a start is still wanted, asked before anything is done for it and again just before
// Spotify is told to play. One of the game's own is let go for good when the player has asked
// something else of their music since (`selection` is no longer the one it is good for: `no`).
// While the game has their music paused (`game_paused`: music_inject.cpp pauses Spotify when the
// game stops asking for the song's sound) it is not made, but is still the one meant: `later`,
// kept for when the game plays again (PausedStart). A pick of the player's own is always
// wanted: a newer one takes its place in line (line_up), and leaving lets go of it.
enum class Wanted { yes, later, no };
inline Wanted wanted(const Play& play, std::uint64_t selection, bool game_paused) {
    if (!play.wanted_for) return Wanted::yes;
    if (*play.wanted_for != selection) return Wanted::no;
    return game_paused ? Wanted::later : Wanted::yes;
}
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
// A start of the game's own whose turn came while the game had the music paused: kept, and
// given back to be started once the game plays again. It was dropped, and with the station's
// first try used up on it nothing named the playlist again: after the pause the app was only
// asked to play what it had (the third review of 2026-12-12). Kept for two minutes at the most;
// a pause, a pick or a sign-out of the player's meanwhile lets go of it when it is given back
// (it is asked again whether it is wanted), and so does `clear`.
class PausedStart {
public:
    static constexpr std::uint64_t most_kept_ms = 120'000, look_every_ms = 250;

    // Kept from `now`; one given back and kept again (the game paused once more before it
    // was sent) is kept from when it first was.
    void keep(std::string play, std::uint64_t now) {
        at_ = !given_.empty() && play == given_ ? given_at_ : now;
        given_.clear();
        kept_ = std::move(play);
    }
    // Given back (and no longer kept) once the game plays again; empty while it is paused, and
    // let go of when kept too long.
    std::string due(bool game_paused, std::uint64_t now) {
        if (kept_.empty()) return {};
        if (now - at_ > most_kept_ms) {
            kept_.clear();
            return {};
        }
        if (game_paused) return {};
        given_ = kept_;
        given_at_ = at_;
        return std::exchange(kept_, {});
    }
    // When to look again: in a moment, there being nothing that says when the game plays again.
    std::optional<std::uint64_t> wake_at(std::uint64_t now) const { return kept_.empty() ? std::nullopt : std::optional(now + look_every_ms); }
    bool keeping() const { return !kept_.empty(); }
    void clear() {
        kept_.clear();
        given_.clear();
    }

private:
    std::string kept_, given_;
    std::uint64_t at_{}, given_at_{};
};

class PlayHold {
public:
    static constexpr std::uint64_t most_held_ms = 120'000;

    // A play picked at `now`: given back to be started now, or held (and empty given back) while
    // the wait lasts. Either way, one held before is let go: this pick is the newer. (One whose
    // wait is longer than a pick is held for is not held either: `holding()` says which.)
    std::string picked(std::string play, std::uint64_t now, std::uint64_t quiet_until) {
        given_.clear();
        return hold(std::move(play), now, quiet_until, now);
    }
    // The play last given back by `due`, asked for again because Spotify answered it with another
    // wait: held from when the player picked it, not from now, so the two minutes still count from
    // the pick. (Any other play is held as one picked now.)
    std::string again(std::string play, std::uint64_t now, std::uint64_t quiet_until) {
        const auto at = !given_.empty() && play == given_ ? given_at_ : now;
        given_.clear();
        return hold(std::move(play), now, quiet_until, at);
    }
    // The play held, given back once the wait is over (and no longer held); otherwise empty. One
    // held too long is let go.
    std::string due(std::uint64_t now, std::uint64_t quiet_until) {
        if (held_.empty()) return {};
        if (now - picked_at_ > most_held_ms) {
            held_.clear();
            return {};
        }
        if (now < quiet_until) return {};
        given_ = held_;
        given_at_ = picked_at_;
        return std::exchange(held_, {});
    }
    // When to look again for a held play: the end of the wait, or when it has been held too long,
    // whichever is first. None when nothing is held.
    std::optional<std::uint64_t> wake_at(std::uint64_t quiet_until) const {
        if (held_.empty()) return std::nullopt;
        const auto expires = picked_at_ + most_held_ms + 1;
        return quiet_until < expires ? quiet_until : expires;
    }
    bool holding() const { return !held_.empty(); }
    // Let go of what is held (the player played something else, or signed out).
    void clear() {
        held_.clear();
        given_.clear();
    }

private:
    // Held while the wait lasts, if it ends within two minutes of the pick (at `at`).
    std::string hold(std::string play, std::uint64_t now, std::uint64_t quiet_until, std::uint64_t at) {
        held_.clear();
        if (now < quiet_until) {
            if (quiet_until - at <= most_held_ms) {
                held_ = std::move(play);
                picked_at_ = at;
            }
            return {};
        }
        return play;
    }
    std::string held_, given_;
    std::uint64_t picked_at_{}, given_at_{};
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
