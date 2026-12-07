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

    // A playlist's songs are asked for 50 to a page (Spotify's most), at /items or at /tracks.
    check(pages::page_size == 50, "pages of 50");
    check(pages::first_page_of("abc", false) == "/v1/playlists/abc/items?limit=50", "the first page at /items, 50 to a page");
    check(pages::first_page_of("abc", true) == "/v1/playlists/abc/tracks?limit=50", "the first page at /tracks, 50 to a page");

    // A playlist of 101 songs comes in three pages (50, 50, 1), following each page's "next".
    struct Page {
        unsigned long status{};
        std::vector<dingosdk::spotify_web::Track> tracks;
        std::string next;
    };
    // (Spotify's answer for songs `from` to `to`, read as spotify_web.cpp reads it.)
    const auto answer = [](int from, int to, int total) {
        std::string items;
        for (int i = from; i < to; ++i)
            items += (items.empty() ? "" : ",") + std::string(R"({"item":{"name":"Song )") + std::to_string(i) + R"(","uri":"spotify:track:s)" + std::to_string(i) + R"(","artists":[{"name":"Band"}]}})";
        const auto next = to < total ? "\"https://api.spotify.com/v1/playlists/abc/items?offset=" + std::to_string(to) + "&limit=50\"" : std::string("null");
        const auto json = Json::parse("{\"items\":[" + items + "],\"total\":" + std::to_string(total) + ",\"next\":" + next + "}");
        return Page{200, pages::tracks_in(json), pages::next_of(json)};
    };
    struct Room {
        std::size_t songs{}, most{1000000};
        void count(const std::vector<dingosdk::spotify_web::Track>& tracks) { songs += tracks.size(); }
        bool full() const { return songs >= most; }
    };
    std::vector<std::string> asked;
    const auto spotify = [&](unsigned long second_page_status) {
        return [&asked, &answer, second_page_status](const std::string& path) {
            asked.push_back(path);
            if (path == "/v1/playlists/abc/items?offset=50&limit=50") return second_page_status == 200 ? answer(50, 100, 101) : Page{second_page_status, {}, {}};
            if (path == "/v1/playlists/abc/items?offset=100&limit=50") return answer(100, 101, 101);
            return Page{404, {}, {}};
        };
    };
    {
        std::vector<dingosdk::spotify_web::Track> tracks;
        Room room;
        const auto first = answer(0, 50, 101);
        check(first.tracks.size() == 50 && first.next == "/v1/playlists/abc/items?offset=50&limit=50", "101 songs: the first page has 50, and says where the next is");
        const auto filled = pages::fill(tracks, first, room, spotify(200));
        check(filled == pages::Filled::all, "101 songs: all of them had");
        check(tracks.size() == 101 && tracks.front().title == "Song 0" && tracks[50].title == "Song 50" && tracks.back().title == "Song 100", "101 songs: all 101, in order, over three pages");
        check(asked.size() == 2 && asked[0] == "/v1/playlists/abc/items?offset=50&limit=50" && asked[1] == "/v1/playlists/abc/items?offset=100&limit=50", "101 songs: the second and third pages asked for, 50 to a page, and nothing more");
        check(room.songs == 101, "101 songs: all counted against the music screen's room");
    }
    {
        // A page after the first refused: the songs before it, and `failed` (the playlist then keeps
        // what it had: spotify_web.cpp).
        asked.clear();
        std::vector<dingosdk::spotify_web::Track> tracks;
        Room room;
        const auto filled = pages::fill(tracks, answer(0, 50, 101), room, spotify(400));
        check(filled == pages::Filled::failed && tracks.size() == 50 && asked.size() == 1, "a later page refused: failed, with the first page's 50, and no page asked for after it");
    }
    {
        // No room after the first page: `part`, and no more pages asked for.
        asked.clear();
        std::vector<dingosdk::spotify_web::Track> tracks;
        Room room{0, 50};
        const auto filled = pages::fill(tracks, answer(0, 50, 101), room, spotify(200));
        check(filled == pages::Filled::part && tracks.size() == 50 && asked.empty(), "the music screen full: part, and no more pages asked for");
    }
    {
        // A playlist of one page: nothing more asked for.
        asked.clear();
        std::vector<dingosdk::spotify_web::Track> tracks;
        Room room;
        const auto filled = pages::fill(tracks, answer(0, 7, 7), room, spotify(200));
        check(filled == pages::Filled::all && tracks.size() == 7 && asked.empty(), "a playlist of one page: all of it, nothing more asked for");
    }

    if (failures) return 1;
    std::printf("spotify_web_pages: all checks passed\n");
    return 0;
}
