#include "Extension/Music/spotify_web_wait.h"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

using dingosdk::spotify_web::Device;
using dingosdk::spotify_web::DevicePick;
using dingosdk::spotify_web::PlayHold;
using dingosdk::spotify_web::device_to_start;
using dingosdk::spotify_web::line_up;
using dingosdk::spotify_web::still_wanted;

namespace {
// Spotify's thread as spotify_web.cpp's run() takes its line: what was held and is due first
// (unless a pick or let-go waits in line), then each command in turn. `sent` is every play started.
struct Line {
    std::deque<std::string> commands;
    PlayHold hold;
    std::vector<std::string> sent;
    // (For a start the game asked for by itself, as run_play has them: the selection it is good
    // for, and the player's selection now. Null: every start is the player's own.)
    std::optional<std::uint64_t>* started_for{};
    const std::uint64_t* selection{};

    void ask(std::string command) { line_up(commands, std::move(command)); }
    void send(std::string play) {
        if (started_for && !still_wanted(*started_for, *selection)) {
            hold.clear();
            started_for->reset();
            return;
        }
        sent.push_back(std::move(play));
    }
    void take(std::uint64_t now, std::uint64_t quiet_until) {
        for (;;) {
            if (auto due = hold.due(now, quiet_until); !due.empty()) {
                const bool newer = std::any_of(commands.begin(), commands.end(), [](const std::string& waiting) { return waiting.starts_with("play ") || waiting == "unpick"; });
                if (!newer) send(std::move(due));
            }
            if (commands.empty()) return;
            auto command = std::move(commands.front());
            commands.pop_front();
            if (command == "unpick") hold.clear();
            else if (command.starts_with("play ")) {
                if (auto play = hold.picked(std::move(command), now, quiet_until); !play.empty()) send(std::move(play));
            }
        }
    }
};

// The player's picks as spotify_web.cpp makes them (play, forget_pick, play_again_here), with
// their selection counted as external_player.cpp counts it, and the station's tries when the
// game's device is given up on (spotify_station.cpp: `stopped`, then `try_again`). `loaded`:
// what was given to the device; `line.sent`: every start that reached Spotify's app; `pressed`:
// how often the app was asked to play what it has.
struct Game {
    Line line;
    DevicePick device_pick;
    std::optional<std::uint64_t> started_for;
    std::uint64_t selection{};
    bool device{true};
    std::vector<std::string> loaded;
    std::uint64_t stopped_for{};
    int tries{}, pressed{};
    bool trying{};

    Game() {
        line.started_for = &started_for;
        line.selection = &selection;
    }
    void forget_pick() {
        device_pick.forget();
        started_for.reset();
        line.ask("unpick");
    }
    void start_picked(const std::string& playlist, std::uint64_t now) {
        if (device) {
            forget_pick();
            device_pick.picked(playlist, {}, now, selection);
            loaded.push_back(playlist);
        } else {
            line.ask("play " + playlist);
        }
    }
    void play(const std::string& playlist, std::uint64_t now) {
        ++selection;
        device_pick.forget();
        started_for.reset();
        start_picked(playlist, now);
    }
    void pause() { ++selection; }
    void leave() {
        ++selection; // (the station left)
        pause();
        forget_pick();
    }
    // The device is given up on: the app is the player from here.
    void stopped() {
        device = false;
        stopped_for = selection;
        tries = 0;
        trying = true;
    }
    // One of the station's tries, `heard`: the app's sound is coming.
    void try_again(std::uint64_t now, bool heard = false) {
        if (!trying) return;
        if (selection != stopped_for || heard) {
            trying = false;
            return;
        }
        bool started{};
        if (tries == 0) {
            if (auto pick = device_pick.again(now, 60'000, stopped_for)) {
                started_for = stopped_for;
                start_picked(pick->playlist, now);
                started = true;
            }
        }
        if (!started) ++pressed;
        if (++tries >= 3) trying = false;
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
        // (The review, 2026-12-12: only the answer's own "error" says so.)
        check(!sign_in_withdrawn(400, R"({"error":"invalid_client","error_description":"not \"invalid_grant\": the client"})"), "spoken of in the description of another refusal: kept");
        check(!sign_in_withdrawn(400, R"({"error":"invalid_request","detail":{"error":"invalid_grant"}})"), "inside something else in the answer: kept");
        check(!sign_in_withdrawn(400, R"([{"error":"invalid_grant"}])"), "an answer that is not an object: kept");
        check(!sign_in_withdrawn(400, R"({"error":"invalid_grant","error_descr)"), "an answer cut short: kept, and asked again");
        check(!sign_in_withdrawn(400, R"({"error":["invalid_grant"]})") && !sign_in_withdrawn(400, R"({"error":{"invalid_grant":true}})"), "an error that is not text: kept");
        check(sign_in_withdrawn(400, R"({"error":"invalid_grant"})"), "written with an escape: withdrawn all the same");
        check(sign_in_withdrawn(401, R"({"error_description":"Refresh token revoked","error":"invalid_grant"})"), "after its description, as a 401: withdrawn");
        check(refusal_of(R"({"error":"invalid_client","error_description":"Invalid client"})") == "invalid_client", "the refusal's name");
        check(refusal_of("{\n  \"error\" : \"invalid_request\"\n}") == "invalid_request", "the same, spaced out");
        check(refusal_of("") == "no reason given", "nothing said");
        check(refusal_of("<html>Bad Request</html>") == "no reason given", "not Spotify's own answer");
        check(refusal_of(R"({"error":)") == "no reason given", "an answer cut short");
        check(refusal_of(R"({"error":{"status":400,"message":"x"}})") == "no reason given", "an error that is not text: none");
        check(refusal_of(R"({"error":"<script>alert(1)</script>"})") == "no reason given", "nothing but its letters is taken");
        check(refusal_of(R"({"error_description":"error: \"invalid_grant\"","error":"invalid_client"})") == "invalid_client", "the answer's own error, not one its description speaks of");
        check(refusal_of(R"({"error":"invalid_client and more"})") == "invalid_client", "up to the first thing that is not a letter of it");
        check(refusal_of(R"({"error":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})").size() == 40, "no more than 40 of them");
    }
    {
        // How long the sign-in is not asked to be renewed again (the review, 2026-12-12).
        using dingosdk::spotify_web::renew_again_most_ms;
        using dingosdk::spotify_web::renew_again_ms;
        using dingosdk::spotify_web::renewal_wait_ms;
        check(renewal_wait_ms(429, 30) == 30'000, "a 429: as long as Spotify asked");
        check(renewal_wait_ms(503, 5) == 5'000, "a 503 that names a wait: the same");
        check(renewal_wait_ms(429, 0) == renew_again_ms && renewal_wait_ms(503, 0) == renew_again_ms, "one that names none: a minute");
        check(renewal_wait_ms(429, 86'400) == renew_again_most_ms, "no more than an hour");
        check(renewal_wait_ms(400, 0) == renew_again_ms && renewal_wait_ms(401, 0) == renew_again_ms, "a refusal that is not the sign-in's own: a minute, as before");
        check(renewal_wait_ms(500, 0) == renew_again_ms && renewal_wait_ms(502, 7) == renew_again_ms, "Spotify in trouble: a minute, not at once again");
        check(renewal_wait_ms(200, 0) == renew_again_ms, "an answer with no tokens in it: a minute");
        check(renewal_wait_ms(0, 0) == 0 && renewal_wait_ms(0, 30) == 0, "Spotify not reached: asked again as soon as something asks");
    }
    {
        // Which of the account's players a playlist is started on (the review, 2026-12-12).
        const std::vector<std::string> here{"DESKTOP-ABC", "desktop-abc"};
        const Device phone{"p1", "Pixel", "Smartphone", false}, speaker{"s1", "Kitchen", "Speaker", false}, other_pc{"c2", "LAPTOP-XYZ", "Computer", false},
            this_pc{"c1", "Desktop-ABC", "Computer", false}, game{"g1", "ReSkate", "Computer", false}, other_game{"g2", "ReSkate", "Computer", false};
        const auto only_here = [&](const std::vector<Device>& devices) { return device_to_start(devices, here, "ReSkate", true); };
        const auto any = [&](const std::vector<Device>& devices) { return device_to_start(devices, here, "ReSkate", false); };
        // The game's device has stopped: the Spotify app on this computer, or nothing.
        check(only_here({phone, other_pc, this_pc, game}) == "c1", "this computer's Spotify app, wherever it is listed");
        check(only_here({phone}).empty(), "only a phone: left alone");
        check(only_here({other_pc, speaker}).empty(), "another computer and a speaker: left alone");
        check(only_here({game, other_game, phone}).empty(), "the game's own device (and another computer's game): never");
        check(only_here({{"", "DESKTOP-ABC", "Computer", true}, phone}).empty(), "this computer's, but one Spotify takes no commands for: left alone");
        check(only_here({{"", "DESKTOP-ABC", "Computer", false}}).empty() && only_here({{"x1", "DESKTOP-ABC", "Smartphone", false}}).empty(),
              "one with no id, or a phone that happens to be named as this computer: left alone");
        check(only_here({}).empty() && device_to_start({this_pc}, {}, "ReSkate", true).empty(), "none listed, or this computer's name not known: nothing");
        // No player is the active one (Spotify's 404), as before: this computer's first, then the
        // last computer listed, then the first player.
        check(any({phone, other_pc, this_pc}) == "c1", "this computer's first");
        check(any({phone, other_pc, speaker}) == "c2", "then a computer");
        check(any({phone, speaker}) == "p1", "then the first player listed");
        check(any({game, phone}) == "p1" && any({game}).empty(), "not the game's own device");
        check(any({}).empty(), "none listed: nothing");
    }
    {
        // The playlist kept for the game's device, started again in Spotify's app when the device
        // is given up on: only the one the player still means (the review, 2026-12-12).
        DevicePick kept;
        check(!kept.again(0, 60'000, 0), "nothing picked: nothing to start again");
        kept.picked("A", "spotify:track:a", 1'000, 7);
        check(!kept.again(5'000, 60'000, 8), "the player has asked something else since: not started again");
        check(!kept.again(61'001, 60'000, 7), "picked too long ago: not the one the device stopped over");
        const auto pick = kept.again(5'000, 60'000, 7);
        check(pick && pick->playlist == "A" && pick->track == "spotify:track:a", "the same selection, lately: started again, at its track");
        check(!kept.again(5'000, 60'000, 7), "once");
        kept.picked("A", {}, 1'000, 7);
        kept.forget();
        check(!kept.again(5'000, 60'000, 7), "let go of (the station left, another pick, a sign-out): not started again");
        check(still_wanted(std::nullopt, 9) && still_wanted(7, 7) && !still_wanted(7, 8), "a start of the game's own is wanted only in the selection it was made for");
    }
    {
        // A, the device stops over it, and the player picks B before the first try: only B.
        Game game;
        game.play("A", 1'000);
        game.stopped();
        game.play("B", 5'500);
        game.try_again(6'500);
        game.try_again(9'500);
        game.line.take(9'600, 0);
        check(game.loaded == std::vector<std::string>{"A"} && game.line.sent == std::vector<std::string>{"play B"} && game.pressed == 0, "A refused, then B picked: B alone is started, and nothing pressed after");
    }
    {
        // The same with Spotify's thread busy: A is in line when B is picked.
        Game game;
        game.play("A", 1'000);
        game.stopped();
        game.try_again(6'500);
        check(game.line.commands == std::deque<std::string>{"play A"}, "the first try puts A in line");
        game.play("B", 6'600);
        game.line.take(8'000, 0);
        game.try_again(9'500);
        check(game.line.sent == std::vector<std::string>{"play B"} && game.pressed == 0, "A in line, then B picked: B alone is started");
    }
    {
        // And during a wait of Spotify's: A is held when B is picked.
        Game game;
        game.play("A", 1'000);
        game.stopped();
        game.try_again(6'500);
        game.line.take(6'600, 30'000);
        check(game.line.hold.holding() && game.line.sent.empty(), "A is held through the wait");
        game.play("B", 7'000);
        game.line.take(7'100, 30'000);
        game.try_again(9'500);
        game.line.take(30'000, 30'000);
        game.line.take(40'000, 30'000);
        check(game.line.sent == std::vector<std::string>{"play B"} && game.pressed == 0, "A held, then B picked: B alone is started when the wait is over");
    }
    {
        // A, the device stops over it, the player leaves and comes back: A is not started behind them.
        Game game;
        game.play("A", 1'000);
        game.stopped();
        game.leave();
        game.try_again(6'500);
        game.line.take(6'600, 0);
        check(game.line.sent.empty() && game.pressed == 0, "left before the first try: nothing is started");
        game.play("A", 20'000); // (back on the station: its playlist, in the app)
        game.try_again(21'000);
        game.line.take(21'100, 0);
        check(game.line.sent == std::vector<std::string>{"play A"} && game.pressed == 0, "back on it: started once, as any pick");
    }
    {
        // Left with A in line (Spotify's thread busy), and with A held through a wait.
        Game busy;
        busy.play("A", 1'000);
        busy.stopped();
        busy.try_again(6'500);
        busy.leave();
        busy.line.take(8'000, 0);
        busy.try_again(9'500);
        check(busy.line.sent.empty() && busy.pressed == 0, "A in line, then left: not started");
        Game held;
        held.play("A", 1'000);
        held.stopped();
        held.try_again(6'500);
        held.line.take(6'600, 30'000);
        held.leave();
        held.line.take(7'000, 30'000);
        held.try_again(9'500);
        held.line.take(30'000, 30'000);
        check(held.line.sent.empty() && held.pressed == 0, "A held, then left: not started when the wait is over");
    }
    {
        // Paused between two tries: not played over, whether A was started, in line or held.
        Game game;
        game.play("A", 1'000);
        game.stopped();
        game.try_again(6'500);
        game.line.take(6'600, 0);
        check(game.line.sent == std::vector<std::string>{"play A"}, "the first try starts A in the app");
        game.pause();
        game.try_again(9'500);
        game.try_again(12'500);
        check(game.pressed == 0 && game.line.sent.size() == 1, "paused after it: the app is not asked to play again");
        Game busy;
        busy.play("A", 1'000);
        busy.stopped();
        busy.try_again(6'500);
        busy.pause();
        busy.line.take(8'000, 0);
        busy.try_again(9'500);
        check(busy.line.sent.empty() && busy.pressed == 0 && !busy.started_for, "paused with A in line: A is let go when its turn comes");
        Game held;
        held.play("A", 1'000);
        held.stopped();
        held.try_again(6'500);
        held.line.take(6'600, 30'000);
        held.pause();
        held.try_again(9'500);
        held.line.take(30'000, 30'000);
        held.line.take(40'000, 30'000);
        check(held.line.sent.empty() && held.pressed == 0 && !held.line.hold.holding(), "paused with A held: A is let go when the wait is over");
    }
    {
        // Left alone, it goes as before: A started once, then the app asked to play until its sound comes.
        Game game;
        game.play("A", 1'000);
        game.stopped();
        game.try_again(6'500);
        game.line.take(6'600, 0);
        game.try_again(9'500);
        game.try_again(12'500, true);
        game.try_again(15'500);
        check(game.line.sent == std::vector<std::string>{"play A"} && game.pressed == 1, "nothing asked meanwhile: A once, the app asked to play once, and no more once it is heard");
        // (And a pick of the player's own held through a wait is theirs still, whatever they ask after.)
        Game own;
        own.device = false;
        own.play("A", 1'000);
        own.line.take(1'100, 30'000);
        own.pause();
        own.line.take(30'000, 30'000);
        check(own.line.sent == std::vector<std::string>{"play A"}, "the player's own pick, held: started when the wait is over, as before");
    }

    if (failures) return 1;
    std::printf("spotify_web_wait: all checks passed\n");
    return 0;
}
