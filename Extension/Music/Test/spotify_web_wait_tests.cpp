#include "Extension/Music/spotify_web_wait.h"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

using dingosdk::spotify_web::PlayHold;
using dingosdk::spotify_web::line_up;

namespace {
// Spotify's thread as spotify_web.cpp's run() takes its line: what was held and is due first
// (unless a pick or let-go waits in line), then each command in turn. `sent` is every play started.
struct Line {
    std::deque<std::string> commands;
    PlayHold hold;
    std::vector<std::string> sent;

    void ask(std::string command) { line_up(commands, std::move(command)); }
    void take(std::uint64_t now, std::uint64_t quiet_until) {
        for (;;) {
            if (auto due = hold.due(now, quiet_until); !due.empty()) {
                const bool newer = std::any_of(commands.begin(), commands.end(), [](const std::string& waiting) { return waiting.starts_with("play ") || waiting == "unpick"; });
                if (!newer) sent.push_back(std::move(due));
            }
            if (commands.empty()) return;
            auto command = std::move(commands.front());
            commands.pop_front();
            if (command == "unpick") hold.clear();
            else if (command.starts_with("play ")) {
                if (auto play = hold.picked(std::move(command), now, quiet_until); !play.empty()) sent.push_back(std::move(play));
            }
        }
    }
};
} // namespace

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    {
        // Picked with 60 s of Spotify's wait left: not started then, but once the wait is over.
        PlayHold hold;
        const std::uint64_t quiet_until = 60'000;
        check(hold.picked("play abc", 0, quiet_until).empty(), "picked during the wait: not started now");
        check(hold.holding() && hold.wake_at(quiet_until) == quiet_until, "picked during the wait: held, to be looked at when the wait ends");
        check(hold.due(30'000, quiet_until).empty() && hold.due(59'999, quiet_until).empty(), "not started while the wait lasts");
        check(hold.due(60'000, quiet_until) == "play abc", "started when the wait is over");
        check(hold.due(60'001, quiet_until).empty() && hold.due(120'000, quiet_until).empty() && !hold.holding(), "started once only");
        check(!hold.wake_at(quiet_until), "nothing held: nothing to wake for");
    }
    {
        // Picked again during the wait: the last pick is the one started, once.
        PlayHold hold;
        hold.picked("play first", 1'000, 60'000);
        check(hold.picked("play second", 2'000, 60'000).empty(), "a second pick during the wait: held too");
        check(hold.due(60'000, 60'000) == "play second", "the last pick is the one started");
        check(hold.due(60'000, 60'000).empty(), "and the first is not started after it");
    }
    {
        // Picked after the wait: started at once, and one held before it is let go.
        PlayHold hold;
        check(hold.picked("play now", 5'000, 0) == "play now", "no wait: started at once");
        check(!hold.holding(), "no wait: nothing held");
        hold.picked("play old", 1'000, 3'000);
        check(hold.picked("play new", 4'000, 3'000) == "play new", "picked once the wait is over: started at once");
        check(hold.due(4'000, 3'000).empty(), "the older one held is not started as well");
    }
    {
        // Spotify asks for a longer wait meanwhile (another 429): the pick waits for its end.
        PlayHold hold;
        hold.picked("play abc", 0, 10'000);
        const std::uint64_t longer = 25'000;
        check(hold.due(10'000, longer).empty(), "the wait moved on: not started at its old end");
        check(hold.wake_at(longer) == longer, "looked at again at the new end");
        check(hold.due(25'000, longer) == "play abc", "started at the new end");
    }
    {
        // Held for two minutes at the most: a wait moved on past that lets the pick go, rather than
        // starting it over whatever the player plays by then.
        PlayHold hold;
        hold.picked("play abc", 0, 60'000);
        check(hold.wake_at(60'000) == 60'000, "the wait ends first: looked at then");
        check(hold.wake_at(500'000) == PlayHold::most_held_ms + 1, "a wait moved on past two minutes: looked at when the pick is too old");
        check(hold.due(PlayHold::most_held_ms, 500'000).empty() && hold.holding(), "still held at two minutes, while the wait lasts");
        check(hold.due(PlayHold::most_held_ms + 1, 500'000).empty() && !hold.holding(), "let go once held longer than two minutes");
        check(hold.due(500'000, 500'000).empty(), "and not started when the long wait ends");
    }
    {
        // Picked during a wait longer than a pick is held for: not held at all (the player is told
        // to pick it again: spotify_web.cpp).
        PlayHold hold;
        check(hold.picked("play abc", 0, PlayHold::most_held_ms + 1).empty() && !hold.holding(), "a wait of over two minutes: not started, and not held");
        check(hold.picked("play abc", 0, PlayHold::most_held_ms).empty() && hold.holding(), "a wait of two minutes exactly: held");
        check(hold.due(PlayHold::most_held_ms, PlayHold::most_held_ms) == "play abc", "and started when it ends");
    }
    {
        // The held pick, started when the wait ended, was answered with another wait: it is held
        // again, still counted from when the player picked it.
        PlayHold hold;
        hold.picked("play abc", 0, 90'000);
        check(hold.due(90'000, 90'000) == "play abc", "started when the first wait ends");
        check(hold.again("play abc", 90'000, 110'000).empty() && hold.holding(), "another wait, ending within two minutes of the pick: held again");
        check(hold.due(110'000, 110'000) == "play abc", "and started when that one ends");
        check(hold.again("play abc", 110'000, 190'000).empty() && !hold.holding(), "a wait ending past two minutes from the pick: not held again");
    }
    {
        // A play started at once, answered with a wait, is held from now (it was picked now).
        PlayHold hold;
        check(hold.picked("play new", 500'000, 0) == "play new", "no wait: started at once");
        check(hold.again("play new", 500'000, 560'000).empty() && hold.holding(), "answered with a wait: held from now");
        check(hold.due(560'000, 560'000) == "play new", "and started when it ends");
        // (A pick of the same playlist long after one that was started is not counted from the old one.)
        hold.picked("play abc", 0, 10'000);
        check(hold.due(10'000, 10'000) == "play abc", "a held pick started");
        check(hold.picked("play abc", 900'000, 0) == "play abc", "the same playlist picked again much later: started at once");
        check(hold.again("play abc", 900'000, 960'000).empty() && hold.holding(), "and if answered with a wait, held from that pick, not the old one");
    }
    {
        // Signed out: nothing held is started.
        PlayHold hold;
        hold.picked("play abc", 0, 10'000);
        hold.clear();
        check(!hold.holding() && hold.due(10'000, 10'000).empty(), "signed out: what was held is let go");
    }
    {
        // play A, then unpick (the station left), both still in line while Spotify's thread is busy
        // (a refresh during the wait): nothing is sent, then or when the wait is over.
        Line line;
        line.ask("play A");
        line.ask("unpick");
        check(line.commands.size() == 1 && line.commands.front() == "unpick", "play A then unpick: only the let-go is left in line");
        line.take(10'000, 60'000);
        line.take(60'000, 60'000);
        check(line.sent.empty() && !line.hold.holding(), "play A then unpick: nothing sent");
    }
    {
        // play A taken and held through the wait, then unpick: nothing is sent when it ends.
        Line line;
        line.ask("play A");
        line.take(10'000, 60'000);
        check(line.hold.holding(), "play A during the wait: held");
        line.ask("unpick");
        line.take(20'000, 60'000);
        line.take(60'000, 60'000);
        check(line.sent.empty(), "play A held, then unpick: nothing sent when the wait ends");
    }
    {
        // unpick, then play B, both in line during the wait: B is sent once, when the wait is over.
        Line line;
        line.ask("unpick");
        line.ask("play B");
        check(line.commands.size() == 1 && line.commands.front() == "play B", "unpick then play B: only the pick is left in line");
        line.take(10'000, 60'000);
        check(line.sent.empty(), "unpick then play B: not sent while the wait lasts");
        line.take(60'000, 60'000);
        line.take(70'000, 60'000);
        check(line.sent == std::vector<std::string>{"play B"}, "unpick then play B: B sent once, when the wait is over");
    }
    {
        // unpick, then play B, with no wait: B is sent once, at once; and an A held before it is not.
        Line line;
        line.ask("play A");
        line.take(0, 30'000);
        line.ask("unpick");
        line.ask("play B");
        line.take(40'000, 30'000);
        line.take(50'000, 30'000);
        check(line.sent == std::vector<std::string>{"play B"}, "A held, unpick then play B after the wait: only B sent, once");
    }
    {
        // A look at the queue is lined up once, and picks keep only the last.
        std::deque<std::string> commands;
        line_up(commands, "queue");
        line_up(commands, "play A");
        line_up(commands, "queue");
        line_up(commands, "play B");
        check(commands == std::deque<std::string>{"queue", "play B"}, "one look at the queue and the last pick");
    }

    {
        // Renewing the sign-in: only "invalid_grant" says the sign-in itself is no longer good.
        using dingosdk::spotify_web::refusal_of;
        using dingosdk::spotify_web::sign_in_withdrawn;
        check(sign_in_withdrawn(400, R"({"error":"invalid_grant","error_description":"Refresh token revoked"})"), "a revoked token: withdrawn");
        check(sign_in_withdrawn(400, "{\n  \"error\": \"invalid_grant\"\n}"), "the same, spaced out: withdrawn");
        check(!sign_in_withdrawn(400, R"({"error":"invalid_client","error_description":"Invalid client"})"), "an application Spotify does not know: kept");
        check(!sign_in_withdrawn(401, R"({"error":"invalid_client"})"), "the same as a 401: kept");
        check(!sign_in_withdrawn(400, ""), "a 400 with nothing said: kept");
        check(!sign_in_withdrawn(400, "<html>Bad Request</html>"), "a 400 that is not Spotify's own answer: kept");
        check(!sign_in_withdrawn(503, R"({"error":"invalid_grant"})"), "not a refusal: kept");
        check(!sign_in_withdrawn(0, ""), "Spotify not reached: kept");
        check(refusal_of(R"({"error":"invalid_client","error_description":"Invalid client"})") == "invalid_client", "the refusal's name");
        check(refusal_of("{\n  \"error\" : \"invalid_request\"\n}") == "invalid_request", "the same, spaced out");
        check(refusal_of("") == "no reason given", "nothing said");
        check(refusal_of("<html>Bad Request</html>") == "no reason given", "not Spotify's own answer");
        check(refusal_of(R"({"error":)") == "no reason given", "an answer cut short");
        check(refusal_of(R"({"error":{"status":400,"message":"x"}})") == "status", "an error that is an object: its first name, harmless in a log");
        check(refusal_of(R"({"error":"<script>alert(1)</script>"})") == "no reason given", "nothing but its letters is taken");
    }

    if (failures) return 1;
    std::printf("spotify_web_wait: all checks passed\n");
    return 0;
}
