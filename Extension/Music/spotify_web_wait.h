#pragma once
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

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
// Whether Spotify's answer to renewing the sign-in (its status and what it said) says the sign-in
// itself is no longer good: "invalid_grant", for one the player withdrew or whose token Spotify
// has taken back. Any other refusal (the application's id not known to it, an ask it could not
// read, trouble of its own) leaves the sign-in as good as it was, and it is kept: every 400 and
// 401 used to forget it, and the player had to sign in again.
inline bool sign_in_withdrawn(unsigned long status, std::string_view body) {
    return (status == 400 || status == 401) && body.find("\"invalid_grant\"") != std::string_view::npos;
}
// What Spotify called a refusal, for the log: the "error" of its answer (`{"error":"invalid_client",
// ...}`), or "no reason given". Letters, digits and underscores only, and no more than 40 of them.
inline std::string refusal_of(std::string_view body) {
    constexpr std::string_view key = "\"error\"";
    std::string said;
    if (auto at = body.find(key); at != std::string_view::npos) {
        at = body.find('"', body.find(':', at + key.size()));
        for (++at; at != 0 && at < body.size() && said.size() < 40; ++at) {
            const char c = body[at];
            if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '_') break;
            said.push_back(c);
        }
    }
    return said.empty() ? std::string("no reason given") : said;
}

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
