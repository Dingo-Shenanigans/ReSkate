#pragma once
#include <cstdint>
#include <string>
#include <vector>

// The player's Spotify account, through Spotify's Web API: their playlists, for the music
// screen's Spotify row (spotify_station.h), and starting one of them in their Spotify app.
//
// Spotify gives this to an application registered with it, by its client id. ReSkate has
// none of its own built in: the id is a setting ("music spotify client <id>" in the console), of an
// application whose redirect address is http://127.0.0.1:47824/callback. The player signs in
// once in their browser ("music spotify login"); what is kept is the token that renews the sign-in,
// encrypted for their Windows account, in <Local AppData>\ReSkate\spotify.json. Starting a
// playlist needs Spotify Premium (Spotify's rule) and the Spotify app open.
namespace dingosdk::spotify_web {
inline constexpr unsigned short callback_port = 47824;
// The id Liked Songs goes by here (Spotify does not count it among the playlists).
inline constexpr char liked_songs[] = "liked";
struct Track {
    std::string artist, title, uri;
};
struct Playlist {
    std::string id, name;
    std::string artwork;       // served by the artwork server (music_artwork.h), or empty
    std::vector<Track> tracks; // as many as the music screen has room for (spotify_web.cpp)
};
// A song of what Spotify has lined up, with where its album's picture is (Spotify's address).
struct Queued {
    std::string artist, title, uri, cover;
};
struct State {
    bool has_client{}, signed_in{}, busy{};
    std::string user, problem;
    std::size_t playlists{};
};
// Reads what was kept and, when the player had signed in, fetches their playlists. Once, on a
// thread of its own, which does everything below.
void start() noexcept;
void set_client(const std::string& id);
std::string client();
void login();  // opens the browser
void logout(); // forgets the sign-in
void refresh(); // fetches the playlists again
// The playlists as last fetched. Any thread.
std::vector<Playlist> playlists();
// Starts a playlist in the player's Spotify app, at one of its tracks when `track` (its
// Spotify address) is given.
void play(const std::string& playlist, const std::string& track = {});
// The playlist last started on the game's own device (spotify_device.h), when that was within
// `within_ms` and the player is signed in: started again, at the same track, in the Spotify app on
// this computer. For when the device is given up on over the songs it was asked for (Spotify
// refusing their keys): `play` goes to the app from then on.
// Only the playlist the player still means: picked in the selection of theirs that is `selection`
// still (external_player::selection), and let go, even once it is in line for Spotify, held
// through a wait or having its player looked for, when they ask something else of their music
// before Spotify is told to play it, and not started while the game has their music paused.
// `none`: there is none to start (the app can be asked to play what it has). `cancelled`: the
// player has asked something else of their music since `selection`: nothing is to be started.
enum class Again { started, none, cancelled };
Again play_again_here(std::uint64_t within_ms, std::uint64_t selection);
// Whether a playlist started that way for `selection` is on its way: from the moment it is
// asked for here, while it waits in line for Spotify's thread, is being started (the look for
// the player to start it on, the token's renewal, the request), or is held for later, having
// met the game's music paused or a wait Spotify asked for; until it is started, let go,
// replaced, too late (two minutes from when it was asked for, as that time passes: Spotify's
// thread need not have come to it) or failed. The app is not asked to play what it has
// meanwhile, by the station's tries or by the game as its music plays again
// (music_inject.cpp): that would be another song than the one about to start. One asked for
// before the player asked something else of their music is not on its way for the selection
// they have now: it is let go when its turn comes. Any thread.
bool start_kept(std::uint64_t selection) noexcept;
// Lets go of a playlist picked while Spotify asked for a wait (a 429), held to be started when the
// wait is over, and of the one kept to be started again in Spotify's app: the player has played
// something else since (another station), or left. Any thread.
void forget_pick() noexcept;
// What Spotify has lined up, as last fetched: the song that is playing, then those after it
// (Spotify tells of twenty or so). Empty when the player has not signed in. `want_queue` has
// it fetched again, no more often than every few seconds unless `now`; any thread.
std::vector<Queued> queue();
void want_queue(bool now = false);
State state();
}
