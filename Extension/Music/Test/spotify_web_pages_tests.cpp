#include "Extension/Music/spotify_web_pages.h"
#include <cstdio>

namespace pages = dingosdk::spotify_web::pages;
using dingosdk::Json;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
    };

    // A playlist's page since Spotify's changes of February 2026: the song is the item's "item"
    // (and "track", where it is still there, is only true).
    const auto now = pages::tracks_in(Json::parse(R"({"items":[
        {"added_at":"2026-01-01T00:00:00Z","track":true,"item":{"name":"First","uri":"spotify:track:aaa","artists":[{"name":"Someone"}]}},
        {"item":{"name":"Second","uri":"spotify:track:bbb","artists":[{"name":"Else"},{"name":"Featured"}]}}
    ],"total":2,"next":null})"));
    check(now.size() == 2, "the new shape: both songs read");
    check(now.size() == 2 && now[0].artist == "Someone" && now[0].title == "First" && now[0].uri == "spotify:track:aaa", "the new shape: the song out of \"item\", not the true \"track\"");
    check(now.size() == 2 && now[1].artist == "Else", "the first artist is the one listed");

    // Before the changes, and Liked Songs still: the song is the item's "track".
    const auto before = pages::tracks_in(Json::parse(R"({"items":[
        {"added_at":"2025-01-01T00:00:00Z","track":{"name":"Old","uri":"spotify:track:ccc","artists":[{"name":"Band"}]}}
    ]})"));
    check(before.size() == 1 && before[0].title == "Old" && before[0].artist == "Band", "the old shape (and Liked Songs'): the song out of \"track\"");

    // With both, "item" is had.
    const auto both = pages::tracks_in(Json::parse(R"({"items":[
        {"track":{"name":"T","uri":"spotify:track:ttt","artists":[{"name":"A"}]},"item":{"name":"I","uri":"spotify:track:iii","artists":[{"name":"A"}]}}
    ]})"));
    check(both.size() == 1 && both[0].title == "I", "with both, the song out of \"item\"");

    // What the music screen cannot show is left out, and nothing in it stops the rest being read.
    const auto mixed = pages::tracks_in(Json::parse(R"({"items":[
        {"item":null},
        {"item":{"name":"A file","uri":"spotify:local:x:y:z:1","artists":[{"name":"Me"}]}},
        {"item":{"name":"An episode","uri":"spotify:episode:eee","artists":[]}},
        {"item":{"name":"No artist","uri":"spotify:track:nnn"}},
        {"item":{"name":5,"uri":"spotify:track:num","artists":[{"name":"X"}]}},
        {"item":{"name":"Fine","uri":"spotify:track:fff","artists":[{"name":null},{"name":"Y"}]}},
        7,
        {"item":{"name":"Kept","uri":"spotify:track:kkk","artists":[{"name":"Z"}]}}
    ]})"));
    check(mixed.size() == 1 && mixed[0].title == "Kept", "files, episodes, songs with no artist or odd fields are left out; the song after them is read");
    check(pages::tracks_in(Json::parse(R"({"items":"no"})")).empty() && pages::tracks_in(Json::parse(R"({})")).empty(), "a page with no list of items: no songs");

    // The next page: Spotify gives its whole address; it is asked for by its path.
    check(pages::next_of(Json::parse(R"({"next":"https://api.spotify.com/v1/playlists/abc/items?offset=100&limit=100"})")) == "/v1/playlists/abc/items?offset=100&limit=100", "the next page's path");
    check(pages::next_of(Json::parse(R"({"next":null})")).empty(), "the last page: no next");
    check(pages::next_of(Json::parse(R"({})")).empty(), "no next given: no next");
    check(pages::next_of(Json::parse(R"({"next":"https://example.com/v1/me/tracks"})")).empty(), "a next page elsewhere than Spotify's Web API is not followed");

    if (failures) return 1;
    std::printf("spotify_web_pages: all checks passed\n");
    return 0;
}
