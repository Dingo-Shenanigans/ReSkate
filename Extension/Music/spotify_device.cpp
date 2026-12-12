#include "spotify_device.h"
#include "spotify_device_policy.h"
#include "app_audio_capture.h"
#include "local_music_ui.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Vfs/https_download.h"
#include "Extension/Boot/user_data_redirect.h"
#include "Engine/Core/Platform/wide_text.h"
#include <Windows.h>
#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#if DINGOSDK_SPOTIFY_DEVICE
// SpotifyHelper/src/lib.rs, linked into the DLL (cmake/Runtime.cmake).
extern "C" {
int reskate_spotify_start(const char* name, const char* cache, void (*sound)(const float* samples, std::uint32_t frames), void (*told)(const char* line));
void reskate_spotify_ask(const char* line);
}
#endif

namespace dingosdk::spotify_device {
namespace {
constexpr unsigned device_rate = 44100;
std::atomic<bool> started{}, running{}, ready{}, account{};
std::atomic<std::uint64_t> changes{1};
std::mutex mutex; // the track
external_player::Track track;
std::string user_name, gave_up_why;
std::atomic<bool> not_premium{};
// Spotify refuses this account the keys to its songs (spotify_device_policy.h). Counted under the mutex.
std::atomic<bool> keys_refused{};
policy::Refusals refusals;
// Counts what the game asks of the device for the player (play, pause, a playlist...): the
// radio's own late asks are let go when something was asked since it started.
std::atomic<std::uint64_t> asked_for_player{};

void say(logging::Level level, const std::string& text) noexcept {
    try {
        logging::log(level, logging::Channel::music, "Spotify device: {}", text);
    } catch (...) {}
}
void ask(const std::string& line) noexcept {
#if DINGOSDK_SPOTIFY_DEVICE
    if (running.load(std::memory_order_relaxed)) reskate_spotify_ask(line.c_str());
#else
    (void)line;
#endif
}
// The player picked something to play: asked of the device, and the refusals counted for this pick
// (a song refused for an earlier pick counts again if this one is refused too).
void pick(const std::string& line) noexcept {
    try {
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        std::lock_guard lock(mutex);
        refusals.picked(line, seconds);
    } catch (...) {}
    ask(line);
}

// Spotify refused the keys to song after song: none of them can play here, and librespot would
// go on skipping through the player's songs. The device is stopped for this run, so Spotify is
// played through its own app on this computer, as it is for an account with no device. The account
// is kept (the device's pairing, credentials.json): the count can be fooled (a late answer from
// Spotify taken for a refusal, spotify_device_policy.h), and the device is tried again at the next
// start without the player having to pick it in Spotify's app again (the review, 2026-12-08). An
// account Spotify does refuse is refused again then, a few songs in, and given up on for that run.
void give_up_refused_keys() noexcept {
    if (keys_refused.exchange(true)) return;
    try {
        {
            std::lock_guard lock(mutex);
            gave_up_why = "Spotify refuses this account the songs' keys on devices like this one (librespot issue 1649); "
                          "Spotify is played through its own app on this computer for this run, and the device is tried again the next time the game is started";
        }
        say(logging::Level::warning, "Spotify refused the keys to several songs in a row (\"error audio key 0 1\"), so none of them could play here. "
                                     "The device is off for this run: play Spotify in its own app on this computer, and the game takes its sound from there. "
                                     "The account is kept, and the device is tried again the next time the game is started.");
    } catch (...) {}
    ask("quit");
}

// A song's cover, fetched from where Spotify keeps it, for the music screen.
void fetch_cover(std::string address, std::uint64_t of) {
    try {
        if (!address.starts_with("https://")) return;
        const auto image = https::get_text(utf8_to_wide(address), 4 * 1024 * 1024, 10, L"ReSkate");
        if (!image) return;
        std::lock_guard lock(mutex);
        if (track.revision != of) return; // (the song has changed since)
        track.artwork.assign(image->begin(), image->end());
        ++track.artwork_revision;
        changes.fetch_add(1, std::memory_order_relaxed);
    } catch (...) {}
}

// A count of milliseconds as the device writes it, or -1.
std::int64_t milliseconds(const std::string& text) {
    std::int64_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && value >= 0 ? value : -1;
}
// Where the device says the song is, as of now. (With the mutex held.)
void place(const std::string& text) {
    track.position_ms = milliseconds(text);
    track.position_at = std::chrono::steady_clock::now();
}

// A line the device told the game (SpotifyHelper/src/lib.rs), on a thread of the device's.
void told(const char* text) {
    try {
        std::vector<std::string> parts;
        std::stringstream stream{std::string(text)};
        for (std::string part; std::getline(stream, part, '\t');) parts.push_back(part);
        if (parts.empty()) return;
        if (parts[0] == "LOG") {
            // (So many lines of each kind for a run. What went wrong is counted by itself: with
            // one count for both, the rest used it up in a long run, and what went wrong after
            // that was not in the log a player sent.)
            static std::atomic<int> logged{}, logged_wrong{};
            constexpr int most_logged = 300, most_wrong = 1000;
            // (What it says went wrong is for everyone's log: a player whose Spotify stays silent
            // has it to send. The rest is for working on it.)
            const bool wrong = parts.size() > 1 && (parts[1].starts_with("ERROR") || parts[1].starts_with("WARN"));
            if (parts.size() > 1) {
                const int before = (wrong ? logged_wrong : logged).fetch_add(1, std::memory_order_relaxed), most = wrong ? most_wrong : most_logged;
                if (before < most) say(wrong ? logging::Level::warning : logging::Level::debug, "(librespot) " + parts[1]);
                else if (before == most) say(wrong ? logging::Level::warning : logging::Level::debug, wrong ? "(no more of what librespot says went wrong is logged for this run.)" : "(no more of librespot's other lines are logged for this run.)");
            }
            // (What it says just before it gives up on an account that is not Premium.)
            if (parts.size() > 1 && parts[1].find("does not support") != std::string::npos && parts[1].find("accounts") != std::string::npos) not_premium.store(true);
        } else if (parts[0] == "READY") {
            ready.store(true);
            say(logging::Level::info, "\"ReSkate\" is among Spotify's devices on this network.");
        } else if (parts[0] == "CONNECTED") {
            {
                std::lock_guard lock(mutex);
                user_name = parts.size() > 1 ? parts[1] : std::string();
            }
            if (!account.exchange(true)) {
                say(logging::Level::info, "a Spotify account is on it.");
                profile_runtime::request_music_catalog_refresh(); // (its tiles are in the music screen from now)
            }
            changes.fetch_add(1, std::memory_order_relaxed);
        } else if (parts[0] == "DISCONNECTED") {
            if (account.exchange(false)) say(logging::Level::info, "no Spotify account is on it.");
            changes.fetch_add(1, std::memory_order_relaxed);
        } else if (parts[0] == "ENDED") {
            running.store(false);
            account.store(false);
            say(logging::Level::warning, "it has stopped.");
        } else if (parts[0] == "TRACK" && parts.size() >= 4) {
            std::uint64_t of{};
            {
                std::lock_guard lock(mutex);
                track.available = true;
                track.spotify = true;
                track.app = "ReSkate device";
                track.can_next = track.can_previous = track.can_pause = track.can_play = true;
                track.artist = parts[2];
                track.title = parts[3];
                track.album.clear();
                track.artwork.clear();
                // (How long it is comes with it; where it is, with the STATE that follows.)
                track.duration_ms = parts.size() > 5 ? milliseconds(parts[5]) : -1;
                track.position_ms = -1;
                of = ++track.revision;
            }
            changes.fetch_add(1, std::memory_order_relaxed);
            if (parts.size() > 4 && !parts[4].empty()) std::thread(fetch_cover, parts[4], of).detach();
        } else if (parts[0] == "STATE" && parts.size() >= 2) {
            std::lock_guard lock(mutex);
            track.playing = parts[1] == "playing";
            if (parts.size() > 2) place(parts[2]);
            changes.fetch_add(1, std::memory_order_relaxed);
        } else if (parts[0] == "AT" && parts.size() >= 2) {
            std::lock_guard lock(mutex);
            place(parts[1]);
        }
        // (Songs whose key Spotify refused, counted for the session on the device now: a song that
        // loads, or another session, starts the count again. spotify_device_policy.h.)
        bool give_up{};
        {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            std::lock_guard lock(mutex);
            give_up = refusals.heard(parts[0], parts.size() > 1 ? std::string_view(parts[1]) : std::string_view(),
                                     parts.size() > 2 ? std::string_view(parts[2]) : std::string_view(), seconds);
        }
        if (give_up) give_up_refused_keys();
    } catch (...) {}
}

// The sound, on the device's own thread. It is taken as fast as the game hears it and no faster
// (a fraction of a second is kept ahead): this returning when there is room for more is what
// keeps Spotify at the speed of the game.
void sound(const float* samples, std::uint32_t frames) {
    // (For half a second at the most: when the game is not listening at all, the sound is let go
    // by, so the device can still be told to pause.)
    for (int waited = 0; app_audio::ahead_frames() > device_rate * 15 / 100; ++waited) {
        if (waited >= 125) return;
        Sleep(4);
    }
    app_audio::push(samples, frames);
}
} // namespace

void start() noexcept {
    if (started.exchange(true)) return;
#if DINGOSDK_SPOTIFY_DEVICE
    try {
        const auto cache = redirected_local_app_data().parent_path() / L"spotify-device";
        std::error_code ignored;
        std::filesystem::create_directories(cache, ignored);
        running.store(true);
        if (!reskate_spotify_start("ReSkate", wide_to_utf8(cache.wstring()).c_str(), &sound, &told)) {
            running.store(false);
            say(logging::Level::warning, "it could not be started.");
        }
    } catch (...) {
        running.store(false);
    }
#else
    say(logging::Level::info, "not built into this ReSkate.dll (it needs Rust's cargo when ReSkate is built): Spotify is played through its own app.");
#endif
}
void library_gave_up() noexcept {
    running.store(false);
    account.store(false);
    try {
        const bool premium = !not_premium.load();
        {
            std::lock_guard lock(mutex);
            gave_up_why = premium ? "it stopped on a fault of its own; it is back the next time the game is started"
                                  : "that Spotify account is not Premium, which Spotify asks for to play to a device; the account was forgotten";
        }
        if (!premium) {
            // (Kept, it would be tried again, and refused again, at every start.)
            std::error_code ignored;
            std::filesystem::remove(redirected_local_app_data().parent_path() / L"spotify-device" / L"credentials.json", ignored);
        }
        say(logging::Level::warning, premium ? "the library asked for the game to be ended; it was stopped instead, and the device is off for this run."
                                             : "that Spotify account is not Premium: the device is off, and the account was forgotten. The game goes on.");
    } catch (...) {}
}
bool in_use() noexcept {
    if (!running.load(std::memory_order_relaxed) || not_premium.load(std::memory_order_relaxed) || keys_refused.load(std::memory_order_relaxed)) return false;
    if (account.load(std::memory_order_relaxed)) return true;
    try {
        std::error_code ignored;
        return std::filesystem::exists(redirected_local_app_data().parent_path() / L"spotify-device" / L"credentials.json", ignored);
    } catch (...) {
        return false;
    }
}
bool connected() noexcept { return running.load(std::memory_order_relaxed) && account.load(std::memory_order_relaxed); }
external_player::Track now() {
    std::lock_guard lock(mutex);
    return track;
}
std::uint64_t revision() noexcept { return changes.load(std::memory_order_relaxed); }
void send(external_player::Command command) noexcept {
    asked_for_player.fetch_add(1, std::memory_order_relaxed);
    switch (command) {
    case external_player::Command::play: ask("play"); break;
    case external_player::Command::pause: ask("pause"); break;
    case external_player::Command::next: ask("next"); break;
    case external_player::Command::previous: ask("prev"); break;
    case external_player::Command::toggle: {
        bool playing{};
        {
            std::lock_guard lock(mutex);
            playing = track.playing;
        }
        ask(playing ? "pause" : "play");
        break;
    }
    }
}
void activate() noexcept { ask("activate"); }
void start_radio() noexcept {
    try {
        const auto asked = asked_for_player.load(std::memory_order_relaxed);
        std::thread([asked] {
            // (Something asked since, such as a pause as the station is left: the radio's late
            // asks are let go.)
            const auto still = [asked] { return asked_for_player.load(std::memory_order_relaxed) == asked; };
            std::uint64_t before{};
            {
                std::lock_guard lock(mutex);
                before = track.revision;
            }
            // (What Spotify is playing elsewhere is brought over: "activate" alone makes the device
            // the one playing, with nothing in it. When it already is, the transfer is let go by
            // and "play" goes on with what it has.)
            ask("transfer");
            ask("play");
            // (A moment for it to come over: up to 5 s. A song that came over paused is played;
            // with nothing to come over, there is nothing playing after it.)
            std::string user;
            bool playing{}, came{};
            for (int waited = 0; waited < 50 && !playing && !came; ++waited) {
                Sleep(100);
                std::lock_guard lock(mutex);
                playing = track.playing;
                came = track.revision != before;
            }
            for (int waited = 0; waited < 15 && came && !playing; ++waited) {
                Sleep(100);
                std::lock_guard lock(mutex);
                playing = track.playing;
            }
            if (came && !playing && still()) ask("play");
            {
                std::lock_guard lock(mutex);
                user = user_name;
            }
            if (!playing && !came && !user.empty() && still()) {
                say(logging::Level::info, "nothing was playing to go on with: Liked Songs, in no order.");
                ask("shuffle spotify:user:" + user + ":collection");
            }
        }).detach();
    } catch (...) {}
}
void load(const std::string& context, const std::string& track_uri) noexcept {
    asked_for_player.fetch_add(1, std::memory_order_relaxed);
    pick("load " + context + (track_uri.empty() ? std::string() : " " + track_uri));
}
void load_tracks(const std::string& tracks_spaced, unsigned index) noexcept {
    asked_for_player.fetch_add(1, std::memory_order_relaxed);
    pick("tracks " + std::to_string(index) + " " + tracks_spaced);
}
std::string status() {
    std::lock_guard lock(mutex);
    if (!gave_up_why.empty()) return "Spotify device: off (" + gave_up_why + ").";
    return std::format("Spotify device: {}{}.", !running.load() ? "not running (Spotify is played through its own app)" : !ready.load() ? "starting" : account.load() ? "a Spotify account is on it" :
        "in Spotify's list of devices; pick \"ReSkate\" there once to use it", account.load() && !user_name.empty() ? " (" + user_name + ")" : std::string());
}
} // namespace dingosdk::spotify_device
