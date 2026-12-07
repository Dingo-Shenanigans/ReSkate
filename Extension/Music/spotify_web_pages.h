#pragma once
#include "Engine/Core/Json/json.h"
#include "Extension/Music/spotify_web.h"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

// Reading the pages of Spotify's Web API answers for the songs of a playlist or of Liked Songs
// (spotify_web.cpp). Here so that they can be tried on answers of both shapes
// (Test/spotify_web_pages_tests.cpp).
namespace dingosdk::spotify_web::pages {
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
