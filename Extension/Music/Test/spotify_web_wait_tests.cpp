#include "Extension/Music/spotify_web_wait.h"
#include <cstdio>

using dingosdk::spotify_web::PlayHold;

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

    if (failures) return 1;
    std::printf("spotify_web_wait: all checks passed\n");
    return 0;
}
