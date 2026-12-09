#pragma once
#include "Engine/Core/Json/json.h"
#include "Extension/Music/spotify_web.h"
#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Reading the pages of Spotify's Web API answers for the songs of a playlist or of Liked Songs
// (spotify_web.cpp). Here so that they can be tried on answers of both shapes, and on pages
// given in turn (Test/spotify_web_pages_tests.cpp).
namespace dingosdk::spotify_web::pages {
// The most songs Spotify gives in a page: 50, for a playlist's (/items, and /tracks before it) as
// for Liked Songs'.
constexpr int page_size = 50;
// Where a playlist's first page of songs is asked for: at /items, or at /tracks where Spotify
// still has only that.
inline std::string first_page_of(std::string_view playlist, bool old_path) {
    return "/v1/playlists/" + std::string(playlist) + (old_path ? "/tracks" : "/items") + "?limit=" + std::to_string(page_size);
}

// A playlist's songs (or Liked Songs'): its first page's, then those of the pages after it,
// following Spotify's "next", while `room` has room (two hundred pages at the most: ten thousand
// songs, as a hundred pages of a hundred were before pages of fifty). `failed` when
// a page could not be had (`tracks` are then those before it); `part` when there was no room for
// the rest. `next_page(path)` asks for a page, whose `status` is 200 when it was had; `room`
// counts the songs (`count`) and says when the music screen is full (`full`).
enum class Filled { all, part, failed };
template <class Page, class Room, class NextPage>
Filled fill(std::vector<Track>& tracks, Page page, Room& room, NextPage&& next_page) {
    tracks = std::move(page.tracks);
    room.count(tracks);
    for (int pages = 1; !page.next.empty(); ++pages) {
        if (room.full() || pages >= 200) return Filled::part;
        page = next_page(page.next);
        if (page.status != 200) return Filled::failed;
        room.count(page.tracks);
        tracks.insert(tracks.end(), std::make_move_iterator(page.tracks.begin()), std::make_move_iterator(page.tracks.end()));
    }
    return Filled::all;
}

// Where Spotify's next page is, as a path to ask for; empty at the last page.
inline std::string next_of(const Json& json) {
    constexpr std::string_view site = "https://api.spotify.com";
    const auto next = json::text_of(json, "next");
    return next.starts_with(std::string(site) + "/v1/") ? next.substr(site.size()) : std::string();
}

// The songs out of a page of Spotify's answer for a playlist's (or Liked Songs'): those the
// music screen can show. (A playlist's song is its item's "item" since Spotify's changes of
// February 2026, and "track" before them, and still in Liked Songs.)
inline std::vector<Track> tracks_in(const Json& json) {
    std::vector<Track> tracks;
    if (!json.contains("items") || !json.at("items").is_array()) return tracks;
    const auto& items = json.at("items");
    const auto plain = [](const std::string& text) {
        return !text.empty() && text.size() <= 200 && std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x20; });
    };
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items.at(i);
        if (!item.is_object()) continue;
        const Json* song = item.contains("item") && item.at("item").is_object() ? &item.at("item") : item.contains("track") && item.at("track").is_object() ? &item.at("track") : nullptr;
        if (!song) continue;
        Track track{{}, json::text_of(*song, "name"), json::text_of(*song, "uri")};
        if (song->contains("artists") && song->at("artists").is_array() && song->at("artists").size())
            track.artist = json::text_of(song->at("artists").at(std::size_t{0}), "name");
        if (plain(track.artist) && plain(track.title) && track.uri.starts_with("spotify:track:")) tracks.push_back(std::move(track));
    }
    return tracks;
}
} // namespace dingosdk::spotify_web::pages
