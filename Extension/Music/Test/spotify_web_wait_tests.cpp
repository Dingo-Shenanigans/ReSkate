#include "Extension/Music/spotify_web_wait.h"
#include "Extension/Music/external_player_policy.h"
#include "Extension/Music/spotify_station_policy.h"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using dingosdk::spotify_web::Device;
using dingosdk::spotify_web::DevicePick;
using dingosdk::spotify_web::PlayHold;
using dingosdk::spotify_web::device_to_start;
using dingosdk::spotify_web::line_up;
using dingosdk::spotify_web::Play;
using dingosdk::spotify_web::play_command;
using dingosdk::spotify_web::play_of;
using dingosdk::spotify_web::send_start;
using dingosdk::spotify_web::Sent;
using dingosdk::spotify_web::Wanted;
namespace station = dingosdk::spotify_station::policy;
namespace player = dingosdk::external_player::policy;

namespace {
// Spotify's thread as spotify_web.cpp's run() takes its line: what is held and is due first
// (unless a pick or let-go waits in line), then each command in turn. `sent` is every play that
// reached Spotify ("play <playlist>").
struct Line {
    std::deque<std::string> commands;
    PlayHold hold;
    std::vector<std::string> sent;
    // (For a start the game asked for by itself, as run_play and start_playlist have them: the
    // player's selection now, and whether the game has their music paused. Null: neither.)
    const std::uint64_t* selection{};
    const bool* game_paused{};
    // What happens while the players are listed for a start (start_playlist's GET), once, and
    // while the token is renewed for the request after it (token(), which the list can have
    // taken past its renewal), once; and how many starts got as far as each.
    std::function<void()> during_lookup, during_renewal;
    int lookups{}, renewals{};
    // Spotify answers the next list of players with a wait until then (a 429), once; and the
    // wait it has asked for that way.
    std::optional<std::uint64_t> lookup_refused_until;
    std::uint64_t refused_until{};

    void ask(std::string command) { line_up(commands, std::move(command)); }
    Wanted wanted(const Play& play) const { return dingosdk::spotify_web::wanted(play, selection ? *selection : 0, game_paused && *game_paused); }
    bool game_is_paused() const { return game_paused && *game_paused; }
    // (wait_until: the wait there is, the one asked here with it.)
    std::uint64_t quiet(std::uint64_t quiet_until) const { return std::max(quiet_until, refused_until); }
    void send(const std::string& command, std::uint64_t now, std::uint64_t quiet_until) {
        const auto play = play_of(command);
        switch (wanted(play)) { // (run_play)
        case Wanted::no: return;
        case Wanted::later: return hold.keep(command, now);
        case Wanted::yes: break;
        }
        ++lookups;
        if (during_lookup) std::exchange(during_lookup, {})();
        if (lookup_refused_until) { // (start_playlist's Start::wait)
            refused_until = *std::exchange(lookup_refused_until, std::nullopt);
            hold.again(command, now, quiet(quiet_until));
            return;
        }
        // (start_playlist: the token, then the look, then the request with that token.)
        const auto did = send_start(
            [&] {
                ++renewals;
                if (during_renewal) std::exchange(during_renewal, {})();
                return std::string("token");
            },
            [&] { return wanted(play); }, [&](const std::string&) { sent.push_back(play_command(play.playlist, play.track)); });
        if (did == Sent::later) hold.keep(command, now);
    }
    void take(std::uint64_t now, std::uint64_t quiet_until) {
        const auto newer = [&] { return std::any_of(commands.begin(), commands.end(), [](const std::string& waiting) { return waiting.starts_with("play ") || waiting == "unpick"; }); };
        for (;;) {
            // (due_now: one of the game's own is due only while it is wanted.)
            if (auto due = hold.due(now, quiet(quiet_until), hold.held_wanted(selection ? *selection : 0, game_is_paused())); !due.empty() && !newer()) send(due, now, quiet_until);
            if (commands.empty()) return;
            auto command = std::move(commands.front());
            commands.pop_front();
            if (command == "unpick" || command == "logout") {
                hold.clear();
            } else if (command.starts_with("play ")) {
                if (auto play = hold.picked(std::move(command), now, quiet(quiet_until)); !play.empty()) send(play, now, quiet_until);
            }
        }
    }
};

// The player's picks as spotify_web.cpp makes them (play, forget_pick, play_again_here, logout),
// with their selection counted as external_player.cpp counts it, and the station's tries when
// the game's device is given up on (spotify_station.cpp: `stopped`, then `try_again`, decided by
// spotify_station_policy.h's take_over). `loaded`: what was given to the device; `line.sent`:
// every start that reached Spotify's app; `pressed`: how often the station asked the app to
// play what it has. `app`: every pause and play asked of the app, in order, by all that ask:
// the player, the station's tries, and the game as its own music pauses and plays again
// (music_inject.cpp: game_pauses, game_plays).
struct Game {
    Line line;
    DevicePick device_pick;
    std::uint64_t selection{};
    // (`paused`: external_player's paused_by_player, the last they asked being for it to stop.)
    bool device{true}, game_paused{}, signed_in{true}, paused{}, stopped_paused{};
    std::vector<std::string> loaded, app;
    std::uint64_t stopped_for{}, paused_for{};
    int tries{}, pressed{};
    bool trying{};

    Game() {
        line.selection = &selection;
        line.game_paused = &game_paused;
    }
    void forget_pick() {
        device_pick.forget();
        line.ask("unpick");
    }
    void start_picked(const std::string& playlist, std::uint64_t now, std::optional<std::uint64_t> wanted_for = std::nullopt) {
        if (device) {
            forget_pick();
            device_pick.picked(playlist, {}, now, selection);
            loaded.push_back(playlist);
        } else {
            line.ask(play_command(playlist, {}, wanted_for));
        }
    }
    // (Whether they stopped it is said before the selection is counted, as external_player.cpp
    // has it; `between`: what happens between the two, once.)
    std::function<void()> between;
    void asked(bool stops) {
        paused = stops;
        if (between) std::exchange(between, {})();
        ++selection;
    }
    void play(const std::string& playlist, std::uint64_t now) {
        asked(false);
        device_pick.forget();
        start_picked(playlist, now);
    }
    void pause() {
        asked(true);
        if (!device) app.push_back("pause");
    }
    // Skipped, or asked to play what there is: counted, and music asked for.
    void skip() { asked(false); }
    // The game's own music pauses (it stops asking for the song's sound), and plays again:
    // music_inject.cpp, which pauses the player's music and asks for it to play again when it
    // is still the music it paused, and no playlist of the game's own is about to start: the
    // station's first try is yet to be made (spotify_station::taking_over), or the playlist it
    // asked for is held (spotify_web::start_kept, said by Spotify's thread: the line's hold as
    // it is).
    void game_pauses() {
        paused_for = selection;
        if (!device) app.push_back("pause");
        game_paused = true;
    }
    void game_plays() {
        if (player::resumes(selection, paused_for, (trying && tries == 0) || line.hold.games()) && !device) app.push_back("play");
        game_paused = false;
    }
    void leave() {
        ++selection; // (the station left)
        pause();
        forget_pick();
    }
    // Signed out: counted as the player's at once, and done by Spotify's thread in its turn.
    void logout() {
        ++selection;
        line.ask("logout");
    }
    void logged_out() { // (the thread has come to it)
        device_pick.forget();
        signed_in = false;
    }
    // The device is given up on: the app is the player from here. (What the player had asked
    // of their music then is the device's to say, spotify_device::refused_for, whenever the
    // station comes to notice.)
    void stopped() {
        device = false;
        stopped_for = selection;
        stopped_paused = paused; // (spotify_device::refused_paused)
        tries = 0;
        trying = true;
    }
    // One of the station's tries, `heard`: the app's sound is coming.
    void try_again(std::uint64_t now, bool heard = false) {
        if (!trying) return;
        // (Held while the game has the music paused, and while the playlist of the first try
        // is held to be started, through that pause or a wait of Spotify's:
        // spotify_web::start_kept.)
        const auto did = station::take_over(station::wanted(selection, stopped_for, stopped_paused), game_paused || line.hold.games(), heard, tries, [&] {
            // (play_again_here)
            if (selection != stopped_for) return station::Playlist::cancelled;
            if (!signed_in) return station::Playlist::none;
            const auto pick = device_pick.again(now, 60'000, stopped_for);
            if (!pick) return station::Playlist::none;
            start_picked(pick->playlist, now, stopped_for);
            return station::Playlist::started;
        });
        if (did == station::TakeOver::play) {
            ++pressed;
            app.push_back("play");
        }
        if (did == station::TakeOver::wait) return;
        if (did == station::TakeOver::let_go || did == station::TakeOver::heard || ++tries >= 3) trying = false;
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
        check(hold.holding() && hold.wake_at(0, quiet_until) == quiet_until, "picked during the wait: held, to be looked at when the wait ends");
        check(hold.due(30'000, quiet_until).empty() && hold.due(59'999, quiet_until).empty(), "not started while the wait lasts");
        check(hold.due(60'000, quiet_until) == "play abc", "started when the wait is over");
        check(hold.due(60'001, quiet_until).empty() && hold.due(120'000, quiet_until).empty() && !hold.holding(), "started once only");
        check(!hold.wake_at(120'000, quiet_until), "nothing held: nothing to wake for");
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
        check(hold.wake_at(10'000, longer) == longer, "looked at again at the new end");
        check(hold.due(25'000, longer) == "play abc", "started at the new end");
    }
    {
        // Held for two minutes at the most: a wait moved on past that lets the pick go, rather than
        // starting it over whatever the player plays by then.
        PlayHold hold;
        hold.picked("play abc", 0, 60'000);
        check(hold.wake_at(0, 60'000) == 60'000, "the wait ends first: looked at then");
        check(hold.wake_at(0, 500'000) == PlayHold::most_held_ms + 1, "a wait moved on past two minutes: looked at when the pick is too old");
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
        using dingosdk::spotify_web::wanted;
        check(wanted(Play{"A", {}, std::nullopt}, 9, false) == Wanted::yes && wanted(Play{"A", {}, 7}, 7, false) == Wanted::yes && wanted(Play{"A", {}, 7}, 8, false) == Wanted::no,
            "a start of the game's own is wanted only in the selection it was made for");
        check(wanted(Play{"A", {}, 7}, 7, true) == Wanted::later && wanted(Play{"A", {}, std::nullopt}, 9, true) == Wanted::yes,
            "and is for later while the game has the music paused, which a pick of the player's own is not held by");
        check(wanted(Play{"A", {}, 7}, 8, true) == Wanted::no, "one the player has asked something else since is let go, paused or not");
    }
    {
        // The last of a start: the token, then the look, then the request with that token (the
        // third review, 2026-12-12).
        std::vector<std::string> order;
        const auto run = [&](std::string token, Wanted is) {
            order.clear();
            return send_start(
                [&] {
                    order.push_back("token");
                    return token;
                },
                [&] {
                    order.push_back("look");
                    return is;
                },
                [&](const std::string& bearer) { order.push_back("send " + bearer); });
        };
        check(run("t1", Wanted::yes) == Sent::sent && order == std::vector<std::string>{"token", "look", "send t1"}, "wanted: the token is had before the look, and the request is sent with it");
        check(run("t1", Wanted::no) == Sent::cancelled && order == std::vector<std::string>{"token", "look"}, "no longer wanted after the token came: not sent");
        check(run("t1", Wanted::later) == Sent::later && order == std::vector<std::string>{"token", "look"}, "the game's music paused meanwhile: not sent, and for later");
        check(run({}, Wanted::yes) == Sent::no_token && order == std::vector<std::string>{"token"}, "no token to be had: nothing sent");
    }
    {
        // A start of the game's own held through a pause of the game's music (the third
        // review, 2026-12-12), in the same hold as one that waits for Spotify (the fourth).
        PlayHold kept;
        const auto a = play_command("A", {}, 7), b = play_command("B", {}, 9);
        const auto due = [&](std::uint64_t now, std::uint64_t quiet_until, std::uint64_t selection, bool game_paused) { return kept.due(now, quiet_until, kept.held_wanted(selection, game_paused)); };
        check(due(0, 0, 7, false).empty() && !kept.holding() && !kept.games() && !kept.wake_at(0, 0), "nothing held: nothing given back, and nothing to look for");
        check(kept.held_wanted(7, true) == Wanted::yes, "nothing held: nothing that is not wanted");
        kept.keep(a, 1'000);
        check(kept.holding() && kept.games() && kept.wake_at(1'000, 0) == 1'000 + PlayHold::look_every_ms, "held for the game: one of its own, looked at again in a moment");
        check(kept.held_wanted(7, true) == Wanted::later && kept.held_wanted(7, false) == Wanted::yes && kept.held_wanted(8, true) == Wanted::no, "whether it is wanted is asked of the start that is held");
        check(due(2'000, 0, 7, true).empty() && due(60'000, 0, 7, true).empty() && kept.holding(), "not given back while the game is paused");
        check(due(61'000, 0, 7, false) == a && !kept.holding(), "given back once it plays again");
        check(due(61'001, 0, 7, false).empty(), "once");
        // (Paused again before it was sent: held from when it first was.)
        kept.keep(a, 61'500);
        check(due(1'000 + PlayHold::most_held_ms, 0, 7, true).empty() && kept.holding(), "held again: still held at two minutes from the first time");
        check(due(1'001 + PlayHold::most_held_ms, 0, 7, false).empty() && !kept.holding(), "and let go of past that, though the game plays again");
        kept.keep(b, 500'000);
        check(due(500'000 + PlayHold::most_held_ms, 0, 9, false) == b, "another start is held from its own time");
        kept.keep(a, 1'000);
        kept.clear();
        check(!kept.holding() && due(2'000, 0, 7, false).empty(), "let go of (a sign-out, the station left): not given back");
        // The player asks something else while it is held: let go as it waits, not when its
        // wait is over.
        kept.keep(a, 1'000);
        check(due(2'000, 0, 8, true).empty() && !kept.holding() && !kept.games(), "the player's selection has moved on: let go while the game is still paused");
        // Both waits at once: given back only when neither is left.
        kept.keep(a, 1'000);
        check(due(2'000, 91'000, 7, false).empty() && kept.holding(), "the game plays again inside Spotify's wait: not given back");
        check(kept.wake_at(2'000, 91'000) == 2'000 + PlayHold::look_every_ms && kept.wake_at(90'900, 91'000) == 91'000, "looked at in a moment, and at the end of the wait when that is sooner");
        check(due(91'000, 91'000, 7, true).empty() && kept.holding(), "Spotify's wait over with the game paused: not given back");
        check(due(92'000, 91'000, 7, false) == a, "given back once the wait is over and the game plays");
        // From one wait to the other, the two minutes are counted from the first.
        check(kept.again(a, 92'000, 121'000).empty() && kept.holding(), "answered with a wait that ends two minutes after it first waited: held");
        check(due(121'000, 121'000, 7, false) == a, "and given back then");
        kept.keep(a, 121'000);
        check(due(121'001, 0, 7, false).empty() && !kept.holding(), "held for the game after that: let go a moment later, two minutes being up");
        kept.keep(a, 1'000);
        check(due(50'000, 0, 7, false) == a && kept.again(a, 50'000, 121'001).empty() && !kept.holding(), "a wait that ends later than two minutes after it first waited: not held");
        // And the other way: held for Spotify first, then for the game.
        check(kept.picked(a, 1'000, 91'000).empty() && kept.games(), "one of the game's own held for Spotify's wait: the game's own all the same");
        check(due(91'000, 91'000, 7, true).empty() && due(121'000, 91'000, 7, true).empty() && kept.holding(), "the game paused when the wait ends: held on, up to two minutes");
        check(due(121'001, 91'000, 7, true).empty() && !kept.holding(), "and let go past them");
        // A newer pick takes the place of what is held, whatever it waited on.
        kept.keep(a, 1'000);
        check(kept.picked("play B", 2'000, 92'000).empty() && kept.holding() && !kept.games(), "a pick of the player's own that has to wait: held in place of the game's");
        check(due(3'000, 92'000, 7, false).empty() && due(92'000, 92'000, 7, false) == "play B", "the game's is not given back when the game plays again: the pick is, when its wait is over");
        kept.keep(a, 1'000);
        check(kept.picked("play B", 2'000, 0) == "play B" && !kept.holding(), "a pick started at once lets go of it too");
    }
    {
        // A start as it waits in line carries what it is good for.
        check(play_command("A", {}) == "play A" && play_command("A", "spotify:track:a") == "play A spotify:track:a", "a pick of the player's own: as it was");
        check(play_command("A", {}, 7) == "play A for=7" && play_command("A", "spotify:track:a", 7) == "play A spotify:track:a for=7", "one of the game's own: with its selection");
        const auto own = play_of("play A spotify:track:a");
        check(own.playlist == "A" && own.track == "spotify:track:a" && !own.wanted_for, "read back: the player's own");
        const auto games = play_of("play A spotify:track:a for=18446744073709551615");
        check(games.playlist == "A" && games.track == "spotify:track:a" && games.wanted_for == 18446744073709551615ull, "read back: the game's own, with its track");
        const auto bare = play_of("play A for=0");
        check(bare.playlist == "A" && bare.track.empty() && bare.wanted_for == 0u, "and without one");
        check(play_of("play A").track.empty() && !play_of("play A").wanted_for && play_of("queue").playlist.empty(), "nothing made up");
        PlayHold hold;
        check(hold.picked(play_command("A", {}, 7), 1'000, 30'000).empty() && play_of(hold.due(30'000, 30'000)).wanted_for == 7u, "held through a wait: still with its selection");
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
        check(game.line.commands == std::deque<std::string>{play_command("A", {}, game.stopped_for)}, "the first try puts A in line, with the selection it is good for");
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
        check(busy.line.sent.empty() && busy.pressed == 0 && busy.line.lookups == 0, "paused with A in line: A is let go when its turn comes");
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
        // The second review's table (2026-12-12): the same station, three refusals, no app sound.
        // Paused after the device stopped and before the station noticed: nothing, and no Play.
        Game unnoticed;
        unnoticed.play("A", 1'000);
        unnoticed.stopped();
        unnoticed.pause();
        unnoticed.try_again(6'500);
        unnoticed.try_again(9'500);
        unnoticed.try_again(12'500);
        unnoticed.line.take(13'000, 0);
        check(unnoticed.line.sent.empty() && unnoticed.pressed == 0 && unnoticed.line.lookups == 0, "paused before the stop was noticed: no playlist, and the app is not asked to play");
        // The game's music paused (its sound no longer asked for): nothing while it is, and A once it plays again.
        Game menu;
        menu.play("A", 1'000);
        menu.stopped();
        menu.game_pauses();
        menu.try_again(6'500);
        menu.try_again(9'500);
        menu.try_again(12'500);
        menu.try_again(15'500);
        menu.line.take(16'000, 0);
        check(menu.line.sent.empty() && menu.pressed == 0 && menu.trying && menu.tries == 0, "the game's music paused: nothing is started or pressed, and no try is used up");
        menu.game_plays();
        check(menu.app == std::vector<std::string>{"pause"}, "playing again with the first try still to come: the game does not ask the app to play ahead of it");
        menu.try_again(18'500);
        menu.line.take(18'600, 0);
        check(menu.line.sent == std::vector<std::string>{"play A"} && menu.pressed == 0 && menu.app.size() == 1, "A is started then, once, and nothing else is asked of the app");
        // Paused by the game with A already in line: not started under it.
        Game queued;
        queued.play("A", 1'000);
        queued.stopped();
        queued.try_again(6'500);
        queued.game_pauses();
        queued.line.take(8'000, 0);
        queued.try_again(9'500);
        check(queued.line.sent.empty() && queued.pressed == 0 && queued.line.lookups == 0, "the game's music paused with A in line: A is not started, nor the app asked to play");
        // Paused while the players were listed for A.
        Game listing;
        listing.play("A", 1'000);
        listing.stopped();
        listing.try_again(6'500);
        listing.line.during_lookup = [&] { listing.pause(); };
        listing.line.take(6'600, 0);
        listing.try_again(9'500);
        listing.try_again(12'500);
        check(listing.line.lookups == 1 && listing.line.sent.empty() && listing.pressed == 0, "paused while the players were listed: A is not started after the list comes");
        // And the game's music paused during it.
        Game listing_menu;
        listing_menu.play("A", 1'000);
        listing_menu.stopped();
        listing_menu.try_again(6'500);
        listing_menu.line.during_lookup = [&] { listing_menu.game_pauses(); };
        listing_menu.line.take(6'600, 0);
        check(listing_menu.line.lookups == 1 && listing_menu.line.sent.empty(), "the game's music paused while they were listed: not started either");
        // Signed out, and Spotify's thread done with it before the first try.
        Game out;
        out.play("A", 1'000);
        out.stopped();
        out.logout();
        out.line.take(2'000, 0);
        out.logged_out();
        out.try_again(6'500);
        out.try_again(9'500);
        out.try_again(12'500);
        check(out.line.sent.empty() && out.pressed == 0, "signed out before the first try: nothing started, and the app is not asked to play");
        // Signed out with A in line before it (Spotify's thread busy).
        Game out_behind;
        out_behind.play("A", 1'000);
        out_behind.stopped();
        out_behind.try_again(6'500);
        out_behind.logout();
        check(out_behind.line.commands == std::deque<std::string>{play_command("A", {}, out_behind.stopped_for), "logout"}, "A is in line before the sign-out");
        out_behind.line.take(8'000, 0);
        out_behind.logged_out();
        out_behind.try_again(9'500);
        out_behind.try_again(12'500);
        check(out_behind.line.sent.empty() && out_behind.pressed == 0 && out_behind.line.lookups == 0, "signed out behind A in line: A is not started, and the app is not asked to play");
        // The two that passed before stay: paused after the timer was armed, and with A in line.
        Game armed;
        armed.play("A", 1'000);
        armed.stopped();
        armed.pause();
        armed.try_again(6'500);
        armed.line.take(6'600, 0);
        check(armed.line.sent.empty() && armed.pressed == 0, "paused before the first try: nothing");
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
    {
        // The third review's tables (2026-12-12). Paused just before the device was given up
        // on (between the last refusal's error and its being counted): the pause is in the
        // selection the device stopped with, and nothing is started over it all the same.
        Game before;
        before.play("A", 1'000);
        before.pause();
        before.stopped();
        before.try_again(6'500);
        before.try_again(9'500);
        before.try_again(12'500);
        before.line.take(13'000, 0);
        check(before.line.sent.empty() && before.pressed == 0 && !before.trying, "paused just before the device gave up: no playlist, and the app is not asked to play");
        // Paused, then asked to play again, before it: music is wanted, with no playlist to
        // start again (A was picked before the pause): the app is asked to play.
        Game resumed;
        resumed.play("A", 1'000);
        resumed.pause();
        resumed.skip();
        resumed.stopped();
        resumed.try_again(6'500);
        resumed.line.take(6'600, 0);
        check(resumed.line.sent.empty() && resumed.pressed == 1, "music asked for since the pause, and no playlist to start again: the app is asked to play");
        // Skipped since the pick, with nothing paused: the same.
        Game skipped;
        skipped.play("A", 1'000);
        skipped.skip();
        skipped.stopped();
        skipped.try_again(6'500);
        check(skipped.line.sent.empty() && skipped.pressed == 1, "skipped since the pick: the app is asked to play what it has");
        // A new pick after a pause is music asked for again.
        Game repicked;
        repicked.pause();
        repicked.play("A", 1'000);
        repicked.stopped();
        repicked.try_again(6'500);
        repicked.line.take(6'600, 0);
        check(repicked.line.sent == std::vector<std::string>{"play A"}, "picked after a pause: started again as any");
        // The device is given up on in the middle of the pause being counted: with the older
        // selection, which the pause then leaves behind.
        Game midway;
        midway.play("A", 1'000);
        midway.between = [&] { midway.stopped(); };
        midway.pause();
        midway.try_again(6'500);
        midway.try_again(9'500);
        midway.line.take(10'000, 0);
        check(midway.stopped_paused && midway.line.sent.empty() && midway.pressed == 0, "given up on as the pause was counted: nothing is started");
    }
    {
        // The players were listed, and the token is renewed for the request after it: what the
        // player asks during the renewal counts.
        Game renewing;
        renewing.play("A", 1'000);
        renewing.stopped();
        renewing.try_again(6'500);
        renewing.line.during_renewal = [&] { renewing.pause(); };
        renewing.line.take(6'600, 0);
        renewing.try_again(9'500);
        check(renewing.line.lookups == 1 && renewing.line.renewals == 1 && renewing.line.sent.empty() && renewing.pressed == 0, "paused while the token was renewed: A is not started");
        Game leaving;
        leaving.play("A", 1'000);
        leaving.stopped();
        leaving.try_again(6'500);
        leaving.line.during_renewal = [&] { leaving.logout(); };
        leaving.line.take(6'600, 0);
        leaving.logged_out();
        leaving.try_again(9'500);
        check(leaving.line.renewals == 1 && leaving.line.sent.empty() && leaving.pressed == 0, "signed out while the token was renewed: A is not started");
        Game quiet;
        quiet.play("A", 1'000);
        quiet.stopped();
        quiet.try_again(6'500);
        quiet.line.take(6'600, 0);
        check(quiet.line.renewals == 1 && quiet.line.sent == std::vector<std::string>{"play A"}, "nothing asked during it: A is started");
        // (Paused while the players were listed, as before: the token is had, the start is
        // looked at again after it, and it is not sent.)
        Game listing;
        listing.play("A", 1'000);
        listing.stopped();
        listing.try_again(6'500);
        listing.line.during_lookup = [&] { listing.pause(); };
        listing.line.take(6'600, 0);
        check(listing.line.lookups == 1 && listing.line.renewals == 1 && listing.line.sent.empty(), "paused while they were listed: looked at after the token, and not started");
    }
    {
        // The game's music paused with A already in line, then playing again, with nothing
        // asked meanwhile: A is started then, once. (It was dropped, and the app only asked to
        // play what it had.) The game's own pause and play are asked as music_inject.cpp asks
        // them (game_pauses, game_plays), and `app` has them along with the station's.
        const std::vector<std::string> none, a_once{"play A"}, b_once{"play B"}, one_pause{"pause"}, two_pauses{"pause", "pause"};
        Game queued;
        queued.play("A", 1'000);
        queued.stopped();
        queued.try_again(6'500);
        queued.game_pauses();
        queued.line.take(8'000, 0);
        queued.try_again(9'500);
        queued.try_again(12'500);
        check(queued.line.sent.empty() && queued.pressed == 0 && queued.line.hold.games() && queued.tries == 1, "the game's music paused with A in line: A is held, and nothing is asked of the app");
        queued.game_plays();
        queued.try_again(15'500); // (the station's look comes first: A is still to be started)
        check(queued.pressed == 0 && queued.tries == 1, "playing again, A not yet started: the app is not asked to play another song first");
        queued.line.take(15'600, 0);
        queued.line.take(15'900, 0);
        check(queued.line.sent == a_once, "playing again: A is started, once");
        check(queued.app == one_pause, "and the game asks no play of its own as it plays again: A is what plays");
        queued.try_again(17'000, true);
        check(queued.pressed == 0 && !queued.trying, "and its sound comes: no more tries");
        // Paused by the game while the players were listed, or while the token was renewed.
        for (const bool in_renewal : {false, true}) {
            Game during;
            during.play("A", 1'000);
            during.stopped();
            during.try_again(6'500);
            (in_renewal ? during.line.during_renewal : during.line.during_lookup) = [&] { during.game_pauses(); };
            during.line.take(6'600, 0);
            during.try_again(9'500);
            check(during.line.sent.empty() && during.pressed == 0 && during.line.hold.games(), in_renewal ? "the game's music paused during the renewal: A is held" : "the game's music paused while the players were listed: A is held");
            during.game_plays();
            during.line.take(20'000, 0);
            check(during.line.sent == a_once && during.line.lookups == 2 && during.app == one_pause, "playing again: A is started, once, its players listed anew, with no play asked before it");
        }
        // Held, and then the player pauses, signs out, picks another or leaves: A is let go.
        const auto kept = [](Game& game) {
            game.play("A", 1'000);
            game.stopped();
            game.try_again(6'500);
            game.game_pauses();
            game.line.take(8'000, 0);
        };
        // (Paused by the player: with the game playing again before Spotify's thread has looked
        // at what it holds, and after.)
        for (const bool looked_first : {false, true}) {
            Game paused;
            kept(paused);
            paused.pause();
            if (looked_first) paused.line.take(8'250, 0);
            paused.game_plays();
            paused.line.take(20'000, 0);
            paused.try_again(20'500);
            check(paused.line.sent.empty() && paused.pressed == 0 && !paused.line.hold.holding() && !paused.trying, "held, then paused by the player: A is not started when the game plays again");
            check(paused.app == two_pauses, "nor is the app asked to play by the game: the game's pause, the player's, and no play after them");
        }
        Game out;
        kept(out);
        out.logout();
        out.line.take(9'000, 0);
        out.logged_out();
        out.game_plays();
        out.line.take(20'000, 0);
        out.try_again(20'500);
        check(out.line.sent.empty() && out.pressed == 0 && !out.line.hold.holding() && out.app == one_pause, "held, then signed out: A is let go at once, and nothing is asked of the app");
        Game other;
        kept(other);
        other.play("B", 9'000);
        other.line.take(9'100, 0);
        other.game_plays();
        other.line.take(20'000, 0);
        other.try_again(20'500);
        check(other.line.sent == b_once && other.pressed == 0 && other.app == one_pause, "held, then B picked: B alone is started");
        Game left;
        kept(left);
        left.leave();
        left.line.take(9'000, 0);
        left.game_plays();
        left.line.take(20'000, 0);
        check(left.line.sent.empty() && !left.line.hold.holding() && left.app == two_pauses, "held, then the station left: A is let go");
        // Held longer than two minutes: let go of, and the game and the tries go on as they would.
        Game old;
        kept(old);
        old.line.take(8'000 + PlayHold::most_held_ms + 1, 0);
        check(!old.line.hold.holding(), "held for over two minutes: let go of while the game is still paused");
        old.game_plays();
        old.line.take(8'000 + PlayHold::most_held_ms + 2, 0);
        check(old.line.sent.empty() && old.app == std::vector<std::string>{"pause", "play"}, "not started when the game plays again, which asks the app to play what it paused");
        old.try_again(8'000 + PlayHold::most_held_ms + 1'000);
        check(old.pressed == 1, "and the station asks the app to play what it has");

        // The fourth review's tables (2026-12-12). A held through the game's pause, then B
        // picked, and Spotify answers B's list of players with a wait of 90 s (a 429): B is
        // started once when that wait is over, whenever the game plays again. (A, given back
        // as the game played again, was let go, and what was held went with it: B.)
        Game alone; // (no A held: the app is the player, and the game pauses its music)
        alone.device = false;
        alone.game_pauses();
        alone.play("B", 9'000);
        alone.line.lookup_refused_until = 99'000;
        alone.line.take(9'100, 0);
        alone.game_plays();
        alone.line.take(10'100, 0);
        check(alone.line.sent.empty() && alone.line.hold.holding(), "B has to wait for Spotify: not started inside the wait");
        alone.line.take(99'000, 0);
        alone.line.take(100'000, 0);
        check(alone.line.sent == b_once, "no A held, the game playing again after a second: B once");
        Game stays;
        kept(stays);
        stays.play("B", 9'000);
        stays.line.lookup_refused_until = 99'000;
        stays.line.take(9'100, 0);
        check(stays.line.hold.holding() && !stays.line.hold.games() && stays.line.lookups == 1, "B picked with A held: B is what is held now, for Spotify's wait");
        stays.line.take(99'000, 0);
        stays.game_plays();
        stays.line.take(100'000, 0);
        check(stays.line.sent == b_once, "A held, the game paused until B is due: B once");
        Game soon;
        kept(soon);
        soon.play("B", 9'000);
        soon.line.lookup_refused_until = 99'000;
        soon.line.take(9'100, 0);
        soon.game_plays();
        soon.line.take(10'100, 0);
        soon.line.take(10'350, 0);
        check(soon.line.sent.empty() && soon.line.hold.holding(), "A held, the game playing again after a second: B is still held");
        soon.line.take(99'000, 0);
        soon.line.take(100'000, 0);
        check(soon.line.sent == b_once && soon.line.lookups == 2 && soon.app == one_pause, "and is started once when its wait is over");

        // A held through the game's pause, and Spotify asks for a wait of 90 s over something
        // else. The game plays again a second later: nothing is asked of Spotify for A until
        // the wait is over, then A once. (Its players were listed, and it was started, inside
        // the wait.)
        Game inside;
        kept(inside);
        inside.game_plays();
        for (const std::uint64_t at : {9'000ull, 9'250ull, 50'000ull, 97'999ull}) inside.line.take(at, 98'000);
        inside.try_again(9'500);
        inside.try_again(12'500);
        check(inside.line.lookups == 0 && inside.line.sent.empty() && inside.line.hold.games(), "the game plays again inside Spotify's wait: no players are listed for A, and it is not started");
        check(inside.pressed == 0 && inside.tries == 1 && inside.app == one_pause, "and the app is not asked to play meanwhile, by the game or by the station");
        inside.line.take(98'000, 98'000);
        inside.line.take(98'250, 98'000);
        check(inside.line.lookups == 1 && inside.line.sent == a_once, "A is started once when the wait is over");
        // Still looked at while it waits: the player pauses, or it has waited too long.
        Game gone;
        kept(gone);
        gone.game_plays();
        gone.line.take(9'000, 98'000);
        gone.pause();
        gone.line.take(50'000, 98'000);
        check(!gone.line.hold.holding(), "paused by the player during Spotify's wait: A is let go then, not at its end");
        gone.line.take(98'000, 98'000);
        check(gone.line.lookups == 0 && gone.line.sent.empty() && gone.app == two_pauses, "and nothing is started when the wait is over");
        Game late;
        kept(late);
        late.game_plays();
        late.line.take(8'000 + PlayHold::most_held_ms, 500'000);
        check(late.line.hold.holding(), "a wait of Spotify's that goes on: A is held for two minutes");
        late.line.take(8'000 + PlayHold::most_held_ms + 1, 500'000);
        late.line.take(500'000, 500'000);
        check(!late.line.hold.holding() && late.line.lookups == 0 && late.line.sent.empty(), "and let go past them, nothing started when the wait ends");

        // A held through the game's pause, the game plays again, and Spotify answers A's list
        // of players with a wait: A is held on, and the station's tries wait with it. (They
        // went on, and asked the app to play twice while A waited.)
        Game waits;
        kept(waits);
        waits.game_plays();
        waits.line.lookup_refused_until = 110'000;
        waits.line.take(20'000, 0);
        check(waits.line.lookups == 1 && waits.line.hold.games() && waits.line.sent.empty(), "A's list of players is answered with a wait: A is held for it");
        waits.try_again(23'000);
        waits.try_again(26'000);
        check(waits.pressed == 0 && waits.tries == 1 && waits.app == one_pause, "the station asks nothing of the app while A waits for Spotify");
        waits.line.take(110'000, 0);
        check(waits.line.sent == a_once && waits.line.lookups == 2, "A is started when the wait is over");
        waits.try_again(113'000, true);
        check(!waits.trying && waits.app == one_pause, "and with its sound coming, nothing was ever asked of the app but the game's pause");

        // The game alone paused the music, and nothing was asked of it meanwhile: it is asked
        // to play again, as it always was. Not when the player asked something else of it.
        Game plain;
        plain.device = false;
        plain.play("A", 1'000);
        plain.line.take(1'100, 0);
        plain.game_pauses();
        plain.game_plays();
        check(plain.app == std::vector<std::string>{"pause", "play"}, "paused by the game alone: asked to play again");
        plain.game_pauses();
        plain.skip();
        plain.game_plays();
        check(plain.app == std::vector<std::string>{"pause", "play", "pause"}, "skipped while the game had it paused: theirs as they left it, and not asked to play");

        // From one wait to the other, two minutes in all, counted from the first: at two
        // minutes A is started, a moment past them it is not, nor after 90 s of each (which
        // made 180 s, each wait counting its own).
        for (const std::uint64_t over : {0ull, 1ull, 60'000ull}) {
            // Spotify's wait first (A is held from 6'600, for 90 s), then the game's pause.
            Game first;
            first.play("A", 1'000);
            first.stopped();
            first.try_again(6'500);
            first.line.take(6'600, 96'600);
            first.game_pauses();
            first.line.take(96'600, 96'600);
            check(first.line.sent.empty() && first.line.hold.games(), "Spotify's wait over with the game paused: A is held on");
            first.game_plays();
            first.line.take(6'600 + PlayHold::most_held_ms + over, 96'600);
            check(first.line.sent == (over ? none : a_once), over ? "Spotify's wait, then the game's pause, past two minutes: A is not started" : "Spotify's wait, then the game's pause, two minutes in all: A is started");
            // The game's pause first (A is held from 8'000), then Spotify's wait.
            Game second;
            kept(second);
            second.game_plays();
            second.line.lookup_refused_until = 8'000 + PlayHold::most_held_ms + over;
            second.line.take(98'000, 0);
            check(second.line.hold.holding() == !over, over ? "the game's pause, then a wait of Spotify's that ends past two minutes: A is not held for it" : "the game's pause, then a wait of Spotify's that ends at two minutes: A is held for it");
            second.line.take(8'000 + PlayHold::most_held_ms + over, 0);
            check(second.line.sent == (over ? none : a_once), over ? "and is not started when that wait ends" : "and is started when it ends");
        }
    }

    if (failures) return 1;
    std::printf("spotify_web_wait: all checks passed\n");
    return 0;
}
