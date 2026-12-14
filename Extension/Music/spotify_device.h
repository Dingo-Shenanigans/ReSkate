#pragma once
#include "external_player.h"
#include <string>

// The game as a device in the player's Spotify app ("ReSkate"), by way of ReSkateSpotify.exe
// (SpotifyHelper/, built on librespot), which is started beside ReSkate.dll. Spotify plays to
// it as it would to a speaker: its sound comes to the game as it is (app_audio_capture.h's
// buffer is filled with it, in the place of what is captured from the Spotify app), with the
// song's name and cover, and the game's play, pause and next go to it.
//
// Who the account is comes from the Spotify app: the player picks "ReSkate" among its devices
// once, on the same network, and it is kept. Until an account is on it, the Spotify station
// goes on working through the Spotify app on this computer (external_player.h).
namespace dingosdk::spotify_device {
// What the device is called in Spotify's list of devices.
inline constexpr char name[] = "ReSkate";
// Starts the helper, once; nothing when it is not beside the DLL.
void start() noexcept;
// Whether a Spotify account is on the device: it is then what the station plays and shows. (Not
// one given up on for this run, off(): the Spotify app on this computer is the player then.)
bool connected() noexcept;
// Whether it has an account or one kept to sign in with: the player uses Spotify here.
bool in_use() noexcept;
// What it is playing, as external_player gives it.
external_player::Track now();
std::uint64_t revision() noexcept;
void send(external_player::Command command) noexcept;
// Has it play here, taking over from wherever Spotify is playing.
void activate() noexcept;
// The player has gone on some other way while no account was on the device (they paused, or
// picked something that is played elsewhere): a device whose connection to Spotify dropped while
// a song was playing takes the playing back once it is on again (SpotifyHelper/src/lib.rs), and
// is told here not to.
void let_go() noexcept;
// The plain Spotify station: whatever Spotify was playing goes on here; when it was playing
// nothing, the player's Liked Songs are played, in no order.
void start_radio() noexcept;
// A playlist ("spotify:playlist:..."), at one of its tracks when given; or these tracks, at one.
void load(const std::string& context, const std::string& track = {}) noexcept;
void load_tracks(const std::string& tracks_spaced, unsigned index) noexcept;
// The library asked for the whole program to be ended (music_inject.cpp stops that): the device
// is stopped for this run, and an account it will not take is forgotten.
void library_gave_up() noexcept;
// Why the device is not what the game plays Spotify on, when it would be: `none` when it is, or
// has no account yet. Three of them stop the device for this run: Spotify will not give this
// account the keys to its songs (keys_refused, spotify_device_policy.h; restarting does not
// change that), the account is not Premium (it was forgotten), or the library stopped on a fault
// of its own or ended by itself (back at the next start). With the last, refused_before, the
// device is on, with the account on it: Spotify refused that account's keys in an earlier run
// (kept from it, with the account, when the count was sure of it: spotify_device_policy.h's
// Kept), so the game does not play to it, and Spotify goes through its own app until a song plays
// on the device, which makes it the player again (the player tries that by picking "ReSkate" in
// Spotify). Another account coming on the device is not held off.
enum class Off { none, keys_refused, not_premium, fault, refused_before };
Off off() noexcept;
// What the player had asked of their music (external_player::selection) at the moment the device
// was given up on over refused keys in this run. What the game then starts for them in Spotify's
// app is for that, and not for what they have asked since: a pause made between the giving up
// and its being noticed was played over (the review of 2026-12-12).
std::uint64_t refused_for() noexcept;
// Whether the player had stopped their music by then (external_player::paused_by_player): a
// pause that reached the device between the last refusal's error and its being counted is
// already in the selection above, and nothing is to be started over it all the same.
bool refused_paused() noexcept;
// Whether the player's Spotify is one that goes through its own app on this computer because
// Spotify would not play the account on the device (its keys refused, or not Premium), in this
// run or as kept from an earlier one: they use Spotify here all the same.
bool through_app() noexcept;
// For the console.
std::string status();
}
