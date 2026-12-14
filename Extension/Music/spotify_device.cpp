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
#include <fstream>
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
// The library asked for the program to be ended and was stopped instead (library_gave_up).
std::atomic<bool> gave_up{};
// Spotify refused this account's keys in an earlier run (through_app_file), and no song has played
// on the device since: it is not the player until one does (spotify_device.h's Off::refused_before).
// Which account that was, kept with it (under the mutex): another one is not held off.
std::atomic<bool> refused_before{};
std::string refused_account;
// It ended without being asked to (not over refused keys, and not library_gave_up).
std::atomic<bool> ended_itself{};
// The player's selection (external_player::selection) when the device was given up on over
// refused keys.
std::atomic<std::uint64_t> refused_selection{};
// And whether they had stopped their music by then (external_player::paused_by_player).
std::atomic<bool> refused_paused_value{};
// The player's Spotify goes through its own app, as kept from an earlier run or found in this one
// (through_app_file is there).
std::atomic<bool> app_kept{};
// Frames of sound the device has given since the song it is on began (its TRACK).
std::atomic<std::uint64_t> sounded{};
// Spotify refuses this account the keys to its songs (spotify_device_policy.h). Counted under the mutex.
std::atomic<bool> keys_refused{};
policy::Refusals refusals;
// Counts what the game asks of the device for the player (play, pause, a playlist...): the
// radio's own late asks are let go when something was asked since it started.
std::atomic<std::uint64_t> asked_for_player{};

std::filesystem::path folder() { return redirected_local_app_data().parent_path() / L"spotify-device"; }
// Kept in the device's folder from one run to the next: Spotify would not play this account on
// the device, why, and for refused keys which account (spotify_device_policy.h's Kept). While it
// is there the player's Spotify is one that goes through its own app (through_app), and the
// account whose keys were refused is not played to by the game (refused_before): tried at every
// start, the device took Spotify over from the app, skipped through a few of the player's songs
// and gave up, each time. It goes when a song plays on the device (song_plays), which the player
// can try by picking "ReSkate" in Spotify, and when another account comes on the device.
//
// The refusal is kept only when the count was sure of it (policy::Refusals::sure), and holds
// off only the account it was counted for: as first written it was kept for any count and named
// no account, so a count that was fooled lasted past the run it was made in, and the next
// account on the device was held off with it (the review, 2026-12-12).
constexpr wchar_t through_app_file[] = L"through-app.txt";

void say(logging::Level level, const std::string& text) noexcept {
    try {
        logging::log(level, logging::Channel::music, "Spotify device: {}", text);
    } catch (...) {}
}
void ask(const std::string& line) noexcept {
#if DINGOSDK_SPOTIFY_DEVICE
    if (!running.load(std::memory_order_relaxed)) return;
    // (Said before it is asked: the device may act on it at once. external_player.h.)
    if (policy::asks_for_music(line)) external_player::device_asked();
    reskate_spotify_ask(line.c_str());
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

void forget_through_app() noexcept {
    try {
        std::error_code ignored;
        if (app_kept.exchange(false)) std::filesystem::remove(folder() / through_app_file, ignored);
    } catch (...) {}
}
void keep_through_app(policy::Kept::Why why, std::string_view of_account) noexcept {
    try {
        app_kept.store(true);
        std::error_code ignored;
        std::filesystem::create_directories(folder(), ignored);
        std::ofstream out(folder() / through_app_file, std::ios::binary | std::ios::trunc);
        out << policy::kept_line(why, of_account) << "\n";
        out.flush();
        if (!out.good()) say(logging::Level::warning, "that could not be kept for the next time the game is started: the device is tried then as if for the first time.");
    } catch (...) {}
}

// A second of a song's sound has come from the device: the song plays, so Spotify gives this
// account its keys here. The refusals in a row start again (spotify_device_policy.h), and an
// account kept as one Spotify would not play on the device is one it does: the device is the
// player again, from now and at the next start. (On the device's sound thread, once for a song.)
// It says nothing of whether the player has stopped their music: the song may be one they have
// just asked to stop, the pause not having reached the device yet. That is gone by what the
// device says and gives after it has stopped (external_player.h, as `told` and `sound` say it);
// this second ended their stop, and a pause asked just before it was played over at the
// game's next (the sixth review of 2026-12-13).
void song_plays() noexcept {
    try {
        {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            std::lock_guard lock(mutex);
            refusals.heard("PLAYED", {}, {}, seconds);
        }
        const bool was_refused = refused_before.exchange(false);
        forget_through_app();
        if (was_refused) {
            say(logging::Level::info, "a song played on it: Spotify gives this account its keys here after all, and the device is the player again.");
            changes.fetch_add(1, std::memory_order_relaxed);
        }
    } catch (...) {}
}

// Spotify refused the keys to song after song: none of them can play here, and librespot would
// go on skipping through the player's songs. The device is stopped for this run, so Spotify is
// played through its own app on this computer, as it is for an account with no device. The account
// is kept (the device's pairing, credentials.json): the count can be fooled (a late answer from
// Spotify taken for a refusal, spotify_device_policy.h), and the player gets the device back
// without pairing it again. At the next start the device is on, with the account on it, and the
// game does not play to it (through_app_file): it is the player again from the first song that
// plays on it, which the player tries by picking "ReSkate" in Spotify's app, and an account
// Spotify does refuse is refused again then, a few songs in. (It used to be tried by itself at
// every start, as the review of 2026-12-08 asked: for an account Spotify does refuse that was a
// silent start and a few of the player's songs skipped, each time.) That is kept for the next
// start only when the count was `sure` (each refusal counted had its own error with it), and for
// this account: after a count that may have been fooled, the device is tried again at the next
// start, as it used to be.
void give_up_refused_keys(bool sure) noexcept {
    // (What the player had asked of their music when it was given up on: read before it is seen
    // to be, by those who then start it elsewhere for them. refused_for. The selection first,
    // and then whether they had stopped it: external_player.cpp's picked.)
    if (!keys_refused.load()) {
        refused_selection.store(external_player::selection(), std::memory_order_relaxed);
        refused_paused_value.store(external_player::paused_by_player(), std::memory_order_relaxed);
    }
    if (keys_refused.exchange(true)) return;
    try {
        std::string of_account;
        {
            std::lock_guard lock(mutex);
            of_account = user_name;
        }
        const bool kept = sure && !of_account.empty();
        if (kept) keep_through_app(policy::Kept::Why::keys_refused, of_account);
        {
            std::lock_guard lock(mutex);
            gave_up_why = std::string("Spotify refuses this account the songs' keys on devices like this one (librespot issue 1649); "
                                      "Spotify is played through its own app on this computer, in this run") +
                          (kept ? " and from the next start too, until a song plays on the device (to try that, restart the game and pick \"ReSkate\" in Spotify's device list)"
                                : "; the device is tried again the next time the game is started");
        }
        say(logging::Level::warning, std::string("Spotify refused the keys to several songs in a row (\"error audio key 0 1\"), so none of them could play here. "
                                                 "The device is off for this run: play Spotify in its own app on this computer, and the game takes its sound from there. "
                                                 "The account is kept. ") +
                                         (kept ? "From the next start Spotify goes through its own app as well, until a song plays on the device: "
                                                 "to try that, restart the game, pick \"ReSkate\" in Spotify's device list and play a song."
                                               : "Which song each refusal was for was not certain this time, so nothing is kept of it: the device is tried again the next time the game is started."));
    } catch (...) {}
    changes.fetch_add(1, std::memory_order_relaxed); // (it is no longer the player: connected())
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
            bool another{};
            {
                std::lock_guard lock(mutex);
                user_name = parts.size() > 1 ? parts[1] : std::string();
                // (Another account than the one Spotify refused in an earlier run: not held off.)
                another = refused_before.load() && !policy::kept_holds_off({policy::Kept::Why::keys_refused, refused_account}, user_name);
            }
            if (another && refused_before.exchange(false)) {
                forget_through_app();
                say(logging::Level::info, "the account on it is not the one Spotify refused the keys of in an earlier run: the device is the player.");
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
            // (Not asked to end, over refused keys, nor stopped as it asked for the game to be
            // ended, library_gave_up: it ended by itself, and is off for this run. Said so, off():
            // the setup page took a device that was not running for one not built in.)
            if (!keys_refused.load() && !gave_up.load() && !ended_itself.exchange(true)) {
                std::lock_guard lock(mutex);
                gave_up_why = "it stopped by itself; it is back the next time the game is started";
            }
            changes.fetch_add(1, std::memory_order_relaxed);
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
            sounded.store(0, std::memory_order_relaxed); // (this song's sound is counted from here: sound)
            changes.fetch_add(1, std::memory_order_relaxed);
            if (parts.size() > 4 && !parts[4].empty()) std::thread(fetch_cover, parts[4], of).detach();
        } else if (parts[0] == "STATE" && parts.size() >= 2) {
            const bool plays = parts[1] == "playing";
            external_player::device_said(plays); // (whether their music has stopped, or plays again)
            std::lock_guard lock(mutex);
            track.playing = plays;
            if (parts.size() > 2) place(parts[2]);
            changes.fetch_add(1, std::memory_order_relaxed);
        } else if (parts[0] == "AT" && parts.size() >= 2) {
            std::lock_guard lock(mutex);
            place(parts[1]);
        }
        // (Songs whose key Spotify refused, counted for the session on the device now: a song that
        // plays (song_plays), or another session, starts the count again. spotify_device_policy.h.)
        bool give_up{}, sure{};
        {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            std::lock_guard lock(mutex);
            give_up = refusals.heard(parts[0], parts.size() > 1 ? std::string_view(parts[1]) : std::string_view(),
                                     parts.size() > 2 ? std::string_view(parts[2]) : std::string_view(), seconds);
            sure = refusals.sure;
        }
        if (give_up) give_up_refused_keys(sure);
    } catch (...) {}
}

// The sound, on the device's own thread. It is taken as fast as the game hears it and no faster
// (a fraction of a second is kept ahead): this returning when there is room for more is what
// keeps Spotify at the speed of the game.
void sound(const float* samples, std::uint32_t frames) {
    // (Given up on over refused keys: the game's sound is the Spotify app's from then on, which
    // another thread writes, and what the device still has to say as it ends is let go by.)
    if (keys_refused.load(std::memory_order_relaxed)) return;
    // (It gives sound: music the player had stopped, and that has stopped since, plays again.)
    external_player::device_sound();
    // (A second of the song's sound, counted as it comes whether or not the game is listening: the
    // song plays. That a song was loaded does not say so: one whose key did not come can load, and
    // gives no sound.)
    if (const auto before = sounded.fetch_add(frames, std::memory_order_relaxed); before < device_rate && before + frames >= device_rate) song_plays();
    // (Not the player yet, refused_before: the game's sound is the Spotify app's, and this song's
    // first second is let go by, as fast as it comes, to find out whether it plays.)
    if (refused_before.load(std::memory_order_relaxed)) return;
    // (For half a second at the most: when the game is not listening at all, the sound is let go
    // by, so the device can still be told to pause.)
    for (int waited = 0; app_audio::ahead_frames() > device_rate * 15 / 100; ++waited) {
        if (waited >= 125) return;
        Sleep(4);
    }
    // (Let go by when the buffer is not the device's to write: the game gives it over a moment
    // after the device becomes the player, music_inject.cpp, and what is captured from the
    // Spotify app is written until then.)
    app_audio::push(app_audio::Source::device, samples, frames);
}
} // namespace

void start() noexcept {
    if (started.exchange(true)) return;
#if DINGOSDK_SPOTIFY_DEVICE
    try {
        const auto cache = folder();
        std::error_code ignored;
        std::filesystem::create_directories(cache, ignored);
        if (std::ifstream kept_file(cache / through_app_file, std::ios::binary); kept_file) {
            std::string line;
            std::getline(kept_file, line);
            kept_file.close();
            const auto kept = policy::kept_of(line);
            app_kept.store(true);
            if (kept.why == policy::Kept::Why::keys_refused) {
                {
                    std::lock_guard lock(mutex);
                    refused_account = kept.account;
                }
                refused_before.store(true);
                say(logging::Level::info, "Spotify refused an account the keys to its songs on the device in an earlier run, so for that account the game plays Spotify through its own app on this computer. "
                                          "To try the device again, pick \"ReSkate\" in Spotify's device list and play a song: once one plays, the device is the player again.");
            } else if (kept.why == policy::Kept::Why::none) {
                // (Not a line this reads, or a refusal with no account to it: nothing is held to it.)
                forget_through_app();
            }
        }
        running.store(true);
        if (!reskate_spotify_start(name, wide_to_utf8(cache.wstring()).c_str(), &sound, &told)) {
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
    gave_up.store(true);
    try {
        const bool premium = !not_premium.load();
        {
            std::lock_guard lock(mutex);
            // (Not over the refused keys' reason: that is what stopped the device then, and off() says so.)
            if (!keys_refused.load())
                gave_up_why = premium ? "it stopped on a fault of its own; it is back the next time the game is started"
                                      : "that Spotify account is not Premium, which Spotify asks for to play to a device; the account was forgotten";
        }
        if (!premium) {
            // (Kept, it would be tried again, and refused again, at every start.)
            std::error_code ignored;
            std::filesystem::remove(folder() / L"credentials.json", ignored);
            // (Their Spotify is still one played here, through its own app: its tile stays, now and
            // at the next start, with no account kept for the device.)
            keep_through_app(policy::Kept::Why::not_premium, {});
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
        return std::filesystem::exists(folder() / L"credentials.json", ignored);
    } catch (...) {
        return false;
    }
}
// (Not once it is given up on over refused keys: it is asked to end then, and says it has ended
// only when the song it was loading lets go. Until then it was still taken for the player: what
// the player picked went to it, and the Spotify app's sound was not taken.)
// (Nor one whose keys were refused in an earlier run, until a song plays on it: refused_before.)
bool connected() noexcept {
    return running.load(std::memory_order_relaxed) && account.load(std::memory_order_relaxed) && !keys_refused.load(std::memory_order_relaxed) &&
           !refused_before.load(std::memory_order_relaxed);
}
bool through_app() noexcept {
    return keys_refused.load(std::memory_order_relaxed) || not_premium.load(std::memory_order_relaxed) || app_kept.load(std::memory_order_relaxed);
}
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
void let_go() noexcept { ask("let-go"); }
std::uint64_t refused_for() noexcept { return refused_selection.load(std::memory_order_relaxed); }
bool refused_paused() noexcept { return refused_paused_value.load(std::memory_order_relaxed); }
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
Off off() noexcept {
    // (library_gave_up may come after the keys were refused: the refusal is what stopped the
    // device then.)
    if (keys_refused.load(std::memory_order_relaxed)) return Off::keys_refused;
    if (gave_up.load(std::memory_order_relaxed)) return not_premium.load(std::memory_order_relaxed) ? Off::not_premium : Off::fault;
    if (ended_itself.load(std::memory_order_relaxed)) return Off::fault;
    return refused_before.load(std::memory_order_relaxed) ? Off::refused_before : Off::none;
}
std::string status() {
    std::lock_guard lock(mutex);
    if (!gave_up_why.empty()) return "Spotify device: off (" + gave_up_why + ").";
    return std::format("Spotify device: {}{}{}.", !running.load() ? "not running (Spotify is played through its own app)" : !ready.load() ? "starting" : account.load() ? "a Spotify account is on it" :
        "in Spotify's list of devices; pick \"ReSkate\" there once to use it", account.load() && !user_name.empty() ? " (" + user_name + ")" : std::string(),
        refused_before.load() ? "; Spotify refused its keys here in an earlier run, so Spotify is played through its own app until a song plays on the device (pick \"ReSkate\" in Spotify to try)" : "");
}
} // namespace dingosdk::spotify_device
