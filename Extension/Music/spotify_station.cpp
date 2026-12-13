#include "spotify_station.h"
#include "spotify_station_policy.h"
#include "app_audio_capture.h"
#include "music_inject.h"
#include "external_player.h"
#include "spotify_cover.h"
#include "spotify_web.h"
#include "spotify_device.h"
#include "external_audio.h"
#include "youtube_music.h"
#include "spotify_rows.h"
#include "Extension/Skater/trick_feed.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include <set>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>

namespace dingosdk::spotify_station {
namespace {
constexpr std::uint32_t no_channel = ~0u;
std::atomic<std::uint32_t> station_channel{no_channel}; // the music channel bound to one of them
std::atomic<int> station_index{-1};                     // and which
std::atomic<std::uint64_t> binds_seen{};
std::atomic<std::size_t> station_count{};
std::atomic<std::uint64_t> last_said{~0ull};
std::atomic<bool> skip{};
// The channel last bound to a playlist that is no station, and when.
std::atomic<std::uint32_t> plain_channel{no_channel};
std::atomic<std::uint64_t> plain_at{};
void left_at_store() noexcept;
// The music player's queue, as last seen choosing a song while a station is on, how it was
// flagged when the player asked for the next song, and when this last asked it itself.
std::atomic<std::uintptr_t> player_queue{}, player_queue_table{}; // (the table a queue begins with: by it the queue is known to be there still)
std::atomic<std::uint8_t> asked_flag{1};
// The same of the player's own channel without a station (game_next), and how a press of the
// player's flagged it.
std::atomic<std::uintptr_t> plain_queue{}, plain_queue_table{};
std::atomic<std::uint8_t> plain_asked_flag{1};
std::atomic<std::uint64_t> self_asked{};
constexpr std::size_t queue_asked = 0xf1, queue_start = 0xf2;

// The stations, and the artist and title of the one that is on (see the header). The game may
// still be reading a text it was given earlier, so none of them is ever freed: a song's worth
// of bytes for each song heard.
constexpr std::size_t artist_at = 0x18, title_at = 0x20;
std::mutex mutex;
std::vector<Station> stations;
std::array<unsigned char, 16> picked_row{};
std::atomic<bool> row_picked{};
std::uintptr_t metadata_table{};
// The songs whose artist and title read as Spotify's now, with what they read before: the
// station's own, and any other song of the game's begun while it is on (a speaker's in the
// world, one grabbed from it), whose sound is Spotify's as well. `current_*`: what they read.
struct Shown {
    std::uintptr_t metadata{}, artist{}, title{};
};
std::vector<Shown> shown;
// Those that are to read so again after they were put back for the catalog to be read (the
// station's own is not among them: it is shown again as a matter of course).
std::vector<std::uintptr_t> again;
// What each of the game's music channels last began (its metadata asset).
std::array<std::uintptr_t, 16> channel_song{};
std::uintptr_t current_artist{}, current_title{};
// The texts the game's songs are made to read: each kept once, for as long as the game runs
// (the game holds their addresses). A set's strings stay where they are as it grows.
//
// They were copied anew on every call of show(), which is every frame while the station's own
// song cannot be made to read (its asset gone after a change of map, or 64 songs shown
// already): memory that only ever grew, by two copies a frame (reported 2026-10-13).
std::set<std::string, std::less<>> kept;

bool poke(std::uintptr_t address, std::uintptr_t value) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool there(std::uintptr_t metadata) noexcept {
    std::uintptr_t table{};
    return metadata && memory::peek(metadata, table) && table == metadata_table;
}
std::uintptr_t keep(const std::string& text) {
    return reinterpret_cast<std::uintptr_t>(kept.insert(text).first->c_str());
}
// (With the mutex held.)
void restore_locked() noexcept {
    for (const auto& entry : shown)
        if (there(entry.metadata)) {
            poke(entry.metadata + artist_at, entry.artist);
            poke(entry.metadata + title_at, entry.title);
        }
    shown.clear();
}
// (With the mutex held.) A song reads as Spotify's from now on.
void show_locked(std::uintptr_t metadata) noexcept {
    if (!current_artist || !current_title || !there(metadata)) return;
    if (std::none_of(shown.begin(), shown.end(), [&](const Shown& entry) { return entry.metadata == metadata; })) {
        Shown entry{metadata};
        if (shown.size() >= 64 || !memory::peek(metadata + artist_at, entry.artist) || !memory::peek(metadata + title_at, entry.title)) return;
        shown.push_back(entry);
    }
    const bool done = poke(metadata + artist_at, current_artist) && poke(metadata + title_at, current_title);
    // (Each song made to read as Spotify's, into the log while the speakers are worked out.)
    if (static int said{}; said++ < 60) {
        try {
            logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: a song of the game's {} as Spotify's ({} in all).", done ? "now reads" : "could not be made to read", shown.size());
        } catch (...) {}
    }
}
bool is_shown_locked(std::uintptr_t metadata) noexcept {
    return std::any_of(shown.begin(), shown.end(), [&](const Shown& entry) { return entry.metadata == metadata; });
}
void show(int index, const std::string& artist, const std::string& title) {
    tricks::feed::song_playing(artist, title); // (what the game shows as playing: no trick, trick_feed.h)
    std::lock_guard lock(mutex);
    if (index < 0 || static_cast<std::size_t>(index) >= stations.size() || artist.empty() || title.empty()) return;
    current_artist = keep(artist);
    current_title = keep(title);
    show_locked(stations[static_cast<std::size_t>(index)].metadata);
    for (const auto metadata : again) show_locked(metadata);
    again.clear();
    for (const auto metadata : channel_song)
        if (metadata) show_locked(metadata);
    for (const auto& entry : std::vector<Shown>(shown)) show_locked(entry.metadata);
}
// Whether more of the sound the game takes from an application (app_audio_capture.h) has come
// since this last looked (`seen`: how much had come then), and its end is not silence. (Not that
// buffer's own level: it is of the last sound that came, however long ago.)
// Only what came since is looked at, and only what was captured from the application: the last
// frames in the buffer, looked at whenever one more had come, were mostly what had come before,
// and what the game's own device left there was taken for the app's (the review, 2026-12-12).
bool app_sound_comes(std::uint64_t& seen) noexcept {
    static std::array<float, 2 * 2048> last{};
    // (Another's sound, or the capture has written none since the buffer became its own again:
    // the app's is counted from after it. The last block of the one before, written after the
    // buffer was given over, was taken for the app's first: the second review of 2026-12-12.)
    const auto began = app_audio::source_began();
    if (app_audio::source() != app_audio::Source::capture || began == app_audio::not_begun) {
        seen = app_audio::look(seen, nullptr, 0).end;
        return false;
    }
    seen = std::max(seen, began);
    const auto look = app_audio::look(seen, last.data(), 2048);
    seen = look.end;
    return policy::sound_comes(last.data(), look.frames);
}
// Which of YouTube Music's playlists a station's is ("~yt:<number>").
std::size_t youtube_list(const std::string& playlist) {
    try {
        return std::stoul(playlist.substr(std::strlen(youtube_music::station_prefix)));
    } catch (...) {
        return ~std::size_t{};
    }
}
} // namespace

bool spotify_used() noexcept {
    try {
        // (A device given up on because Spotify will not play the account on it is no longer in
        // use, and the player still uses Spotify here, through its own app, as the device's last
        // words say to: without this, one not signed in besides had no Spotify tile left the next
        // time the catalog was read.)
        return spotify_device::in_use() || spotify_device::through_app() || spotify_web::state().signed_in;
    } catch (...) {
        return false;
    }
}
bool is_station(std::string_view id) noexcept { return id == playlist_id || id.starts_with(playlist_prefix); }

void set_stations(std::vector<Station> next, std::uintptr_t table) {
    std::lock_guard lock(mutex);
    restore_locked();
    stations = std::move(next);
    metadata_table = table;
    station_count.store(stations.size(), std::memory_order_release);
}
bool has_stations() noexcept { return station_count.load(std::memory_order_acquire) != 0; }
int station_of(const unsigned char* members, std::uint32_t count, unsigned char* carrier, bool& add) noexcept {
    std::lock_guard lock(mutex);
    add = false;
    int best{-1};
    std::uint32_t best_rows{};
    for (std::size_t i = 0; i < stations.size(); ++i) {
        const auto& station = stations[i];
        // Every member is one of its rows or its carrier, and the more of its rows the better.
        std::uint32_t rows{};
        bool mine{true}, carried{};
        for (std::uint32_t member = 0; member < count && mine; ++member) {
            const auto* bytes = members + std::size_t{member} * 16;
            const bool row = std::any_of(station.rows.begin(), station.rows.end(), [&](const auto& candidate) { return std::memcmp(candidate.data(), bytes, 16) == 0; });
            const bool is_carrier = std::memcmp(station.carrier.data(), bytes, 16) == 0;
            rows += row;
            carried = carried || is_carrier;
            mine = row || is_carrier;
        }
        if (!mine || !rows || rows <= best_rows) continue;
        best = static_cast<int>(i);
        best_rows = rows;
        add = !carried;
        std::memcpy(carrier, station.carrier.data(), 16);
    }
    return best;
}
void song_begun(std::uint32_t channel, std::uintptr_t metadata) noexcept {
    std::lock_guard lock(mutex);
    if (channel < channel_song.size()) channel_song[channel] = metadata;
    if (music_inject::spatial_active() && (channel == station_channel.load(std::memory_order_relaxed) || channel == plain_channel.load(std::memory_order_relaxed)))
        music_inject::station_song_begins();
}
void song_started(std::uintptr_t metadata) noexcept {
    if (!active()) return;
    std::lock_guard lock(mutex);
    show_locked(metadata);
}
int row_of(int station, const unsigned char* song) noexcept {
    std::lock_guard lock(mutex);
    if (station < 0 || static_cast<std::size_t>(station) >= stations.size()) return -1;
    const auto& rows = stations[static_cast<std::size_t>(station)].rows;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (std::memcmp(rows[i].data(), song, 16) == 0) return static_cast<int>(i);
    return -1;
}
void row_started(const unsigned char* row) noexcept {
    std::lock_guard lock(mutex);
    std::memcpy(picked_row.data(), row, 16);
    row_picked.store(true, std::memory_order_release);
}

void bound(std::uint32_t channel, bool music_channel, std::uint32_t playlist, std::uint32_t members, int station) noexcept {
    binds_seen.fetch_add(1, std::memory_order_relaxed);
    // (Each change of a channel's playlist to a station, into the log.)
    if (const auto signature = (std::uint64_t{channel} << 40) ^ (std::uint64_t{playlist} << 8) ^ members ^ (static_cast<std::uint64_t>(station + 1) << 52);
        last_said.exchange(signature, std::memory_order_relaxed) != signature && station >= 0) {
        try {
            logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: the game bound channel {} to playlist {}, station {}{}.",
                channel, playlist, station, music_channel ? "" : " (not yet a music channel)");
        } catch (...) {}
    }
    const auto before = station_channel.load(std::memory_order_relaxed);
    if (station < 0) {
        // A queue is made anew when its channel is bound again (see song_chosen).
        plain_channel.store(channel, std::memory_order_relaxed);
        plain_queue.store(0, std::memory_order_relaxed);
        plain_at.store(GetTickCount64(), std::memory_order_relaxed);
    }
    if (station >= 0 || before == channel) player_queue.store(0, std::memory_order_relaxed);
    if (station >= 0) {
        station_index.store(station, std::memory_order_relaxed);
        station_channel.store(channel, std::memory_order_relaxed);
    } else if (before == channel) {
        station_channel.store(no_channel, std::memory_order_relaxed);
        station_index.store(-1, std::memory_order_relaxed);
        left_at_store();
    }
}

// The map is about to change, and the game's songs with it.
//
// A song is in the game's registry under its artist and title, and is taken out of it by them
// when its bundle is unloaded. One that reads as Spotify's is looked for under Spotify's
// words and not found, so its own entry stays, pointing at an asset that is freed; the game
// then reads that asset as it registers the song again for the new map (Skate.exe+0x3dd1db0
// from 0x43e260, on joining a session with a station on, 2026-10-13). So every song is given
// its own words back first, and none is remembered: their assets are not the next map's.
void before_level_transition() noexcept {
    try {
        std::lock_guard lock(mutex);
        restore_locked();
        again.clear();
        channel_song.fill(0);
        for (auto& station : stations) station.metadata = 0;
    } catch (...) {}
}
void restore_presentation() noexcept {
    std::lock_guard lock(mutex);
    // (While a station is on they are only put back for a moment, for the catalog to be read.)
    if (active())
        for (const auto& entry : shown)
            if (again.size() < 64 && std::find(again.begin(), again.end(), entry.metadata) == again.end()) again.push_back(entry.metadata);
    restore_locked();
}
void song_chosen(std::uintptr_t queue, bool asked) noexcept {
    // (A queue is the game's for as long as its channel stays on a playlist: a new one is made
    // when the channel is bound again, and the old one's memory goes to something else. Written
    // into after that, it took the game down, 2026-10-12.)
    if (std::uintptr_t table{}; memory::peek(queue, table)) {
        player_queue_table.store(table, std::memory_order_relaxed);
        player_queue.store(queue, std::memory_order_relaxed);
    }
    if (!asked) return;
    // (Its own asking is answered within a frame or two; a press of the player's is not it.)
    if (const auto mine = self_asked.exchange(0, std::memory_order_relaxed); mine && GetTickCount64() - mine < 3000) return;
    if (std::uint8_t start{}; memory::peek(queue + queue_start, start)) asked_flag.store(start, std::memory_order_relaxed);
    skip.store(true, std::memory_order_relaxed);
}
void refresh_now_playing() noexcept {
    const auto queue = player_queue.load(std::memory_order_relaxed);
    if (!queue || !active()) return;
    if (std::uintptr_t table{}; !memory::peek(queue, table) || table != player_queue_table.load(std::memory_order_relaxed)) {
        player_queue.store(0, std::memory_order_relaxed);
        return;
    }
    std::uint8_t asked{};
    if (!memory::peek(queue + queue_asked, asked) || asked) return; // (it is choosing one as it is)
    self_asked.store(GetTickCount64(), std::memory_order_relaxed);
    __try {
        *reinterpret_cast<std::uint8_t*>(queue + queue_start) = asked_flag.load(std::memory_order_relaxed);
        *reinterpret_cast<std::uint8_t*>(queue + queue_asked) = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        self_asked.store(0, std::memory_order_relaxed);
    }
}
void plain_song_chosen(std::uintptr_t queue, std::uint32_t channel, bool asked) noexcept {
    if (channel != plain_channel.load(std::memory_order_relaxed)) return;
    if (std::uintptr_t table{}; memory::peek(queue, table)) {
        plain_queue_table.store(table, std::memory_order_relaxed);
        plain_queue.store(queue, std::memory_order_relaxed);
    }
    if (std::uint8_t start{}; asked && memory::peek(queue + queue_start, start)) plain_asked_flag.store(start, std::memory_order_relaxed);
}
std::uint32_t plain() noexcept { return plain_channel.load(std::memory_order_relaxed); }
std::optional<GameSong> game_song() noexcept {
    if (active()) return std::nullopt; // a station's songs read as Spotify's
    const auto channel = plain_channel.load(std::memory_order_relaxed);
    std::uintptr_t metadata{};
    {
        std::lock_guard lock(mutex);
        if (channel >= channel_song.size()) return std::nullopt;
        metadata = channel_song[channel];
    }
    std::uintptr_t artist{}, title{};
    char artist_text[128]{}, title_text[128]{};
    if (!metadata || !memory::peek(metadata + artist_at, artist) || !memory::peek(metadata + title_at, title) ||
        memory::peek_cstring(title, title_text, sizeof(title_text)) <= 0)
        return std::nullopt;
    if (memory::peek_cstring(artist, artist_text, sizeof(artist_text)) < 0) artist_text[0] = 0;
    try {
        return GameSong{artist_text, title_text};
    } catch (...) {
        return std::nullopt;
    }
}
bool game_next() noexcept {
    if (active()) return false;
    const auto queue = plain_queue.load(std::memory_order_relaxed);
    if (!queue) return false;
    if (std::uintptr_t table{}; !memory::peek(queue, table) || table != plain_queue_table.load(std::memory_order_relaxed)) {
        plain_queue.store(0, std::memory_order_relaxed);
        return false;
    }
    std::uint8_t asked{};
    if (!memory::peek(queue + queue_asked, asked) || asked) return false; // it is choosing one as it is
    __try {
        *reinterpret_cast<std::uint8_t*>(queue + queue_start) = plain_asked_flag.load(std::memory_order_relaxed);
        *reinterpret_cast<std::uint8_t*>(queue + queue_asked) = 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        plain_queue.store(0, std::memory_order_relaxed);
        return false;
    }
}
bool active() noexcept { return station_channel.load(std::memory_order_relaxed) != no_channel; }
std::atomic<bool> screen_open{};
// The game's device was given up on, and the first try at starting the player's music again in
// Spotify's app is yet to be made (tick, which says it; taking_over).
std::atomic<bool> take_over_to_come{};
bool taking_over() noexcept { return take_over_to_come.load(std::memory_order_relaxed); }
void set_music_screen(bool open) noexcept { screen_open.store(open, std::memory_order_relaxed); }
bool music_screen() noexcept { return screen_open.load(std::memory_order_relaxed); }
std::atomic<std::uint64_t> left_at{}, grabbed_at{};
void next_pressed() noexcept {
    if (active()) skip.store(true, std::memory_order_relaxed);
}
void grabbed() noexcept { grabbed_at.store(GetTickCount64(), std::memory_order_relaxed); }
namespace {
void left_at_store() noexcept { left_at.store(GetTickCount64(), std::memory_order_relaxed); }
}
bool recent() noexcept { return active() || GetTickCount64() - left_at.load(std::memory_order_relaxed) < 15000; }
std::uint32_t channel() noexcept { return station_channel.load(std::memory_order_relaxed); }
int current() noexcept { return active() ? station_index.load(std::memory_order_relaxed) : -1; }

void tick() noexcept {
    static int was{-1};
    static std::uint64_t said{}, entered{}, picked_at{}, tube_start_at{};
    static std::size_t tube_start{};
    static policy::Picked picked_was{};
    const int now = active() ? station_index.load(std::memory_order_relaxed) : -1;
    // What the row picked last does (spotify_station_policy.h), as the picked row is handled
    // below: with no menu up Spotify is left as it is; the row of the song Spotify is on is left
    // to play; a row with a track starts Spotify at it; any other starts nothing.
    const auto pick_of_row = [&]() -> policy::Picked {
        if (!music_screen()) return policy::Picked::started;
        std::array<unsigned char, 16> row{};
        bool has_track{};
        {
            std::lock_guard lock(mutex);
            row = picked_row;
            for (const auto& station : stations)
                for (std::size_t i = 0; i < station.rows.size() && i < station.tracks.size() && !has_track; ++i)
                    has_track = station.rows[i] == picked_row && !station.tracks[i].empty();
        }
        try {
            if (const auto playing = external_player::now(); playing.available && now >= 0 && spotify_rows::id_of(row.data()) == playing.artist + " - " + playing.title)
                return policy::Picked::current;
        } catch (...) {}
        return has_track ? policy::Picked::started : policy::Picked::none;
    };
    if (now != was) {
        const bool first = was < 0;
        was = now;
        external_player::selected(); // (a station gone to, or left: the player's music is another now)
        // Entered, or gone from one to another: the outside player is watched and started, on
        // the playlist when the station has one. Left: it is paused, and the watcher stays (it
        // costs a look a second) so the next entry is at once.
        if (now >= 0) {
            external_player::start();
            std::string playlist;
            {
                std::lock_guard lock(mutex);
                if (static_cast<std::size_t>(now) < stations.size()) playlist = stations[static_cast<std::size_t>(now)].playlist;
            }
            // The External Audio station (external_audio.h) is another application's sound and
            // session; the others are Spotify's. What was playing is paused as one gives way to
            // the other.
            // (And a YouTube Music station, youtube_music.h, is a playlist of the player's own.)
            const bool others = playlist == external_audio::station, tube = playlist.starts_with(youtube_music::station_prefix);
            if (others != external_audio::on() || tube != youtube_music::on()) {
                external_player::send(external_player::Command::pause);
                if (others || tube) spotify_web::forget_pick(); // (a Spotify pick held through a wait is not started over it)
                external_audio::set_on(others);
                youtube_music::set_on(tube);
            }
            external_player::use_app(others ? external_audio::app() : std::string());
            // (A station gone to is music asked for, whatever of the above was paused to make
            // way for it: external_player.h's paused_by_player.)
            external_player::picked();
            if (tube) {
                tube_start = youtube_list(playlist);
                tube_start_at = GetTickCount64();
            } else if (others) external_player::send(external_player::Command::play);
            // (On the game's own device, Spotify is had to play there, wherever it was playing.)
            // (A row picked since the last tick, and handled below, counts as picked just now.
            // What the row does decides: spotify_station_policy.h.)
            else switch (policy::on_entry(!playlist.empty(), row_picked.load(std::memory_order_acquire) ? pick_of_row() : policy::lately(picked_was, GetTickCount64() - picked_at),
                         spotify_device::connected(), first)) {
            case policy::OnEntry::start_playlist:
                if (spotify_device::connected()) spotify_device::activate();
                spotify_web::play(playlist);
                break;
            case policy::OnEntry::start_radio: spotify_device::start_radio(); break;
            case policy::OnEntry::play: external_player::send(external_player::Command::play); break;
            case policy::OnEntry::leave: // (a row of it was just picked, which started Spotify at its track)
            case policy::OnEntry::nothing: break;
            }
            entered = GetTickCount64();
            try {
                logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: station {} is on{}.", now,
                    playlist.empty() ? std::string() : " (Spotify playlist " + playlist + ")");
            } catch (...) {}
        } else {
            external_player::send(external_player::Command::pause);
            spotify_web::forget_pick(); // (nor once the station is left)
        }
    }
    // A row the player picked: Spotify is started at its track, and the game is had to go on
    // to the station's own song (the row's is a copy of some song of the game's, which would
    // otherwise play out under its own name).
    if (row_picked.exchange(false, std::memory_order_acquire)) {
        picked_was = pick_of_row();
        // (The row is looked for in the station that is on first, then in the others: the game
        // may ask for it a moment before it binds the playlist.)
        std::string playlist, track;
        int found{-1};
        {
            std::lock_guard lock(mutex);
            const auto look = [&](const Station& station) {
                for (std::size_t i = 0; i < station.rows.size() && i < station.tracks.size(); ++i)
                    if (station.rows[i] == picked_row && !station.tracks[i].empty()) {
                        playlist = station.playlist;
                        track = station.tracks[i];
                        return true;
                    }
                return false;
            };
            if (now >= 0 && static_cast<std::size_t>(now) < stations.size() && look(stations[static_cast<std::size_t>(now)])) found = now;
            else
                for (std::size_t i = 0; i < stations.size() && found < 0; ++i)
                    if (look(stations[i])) found = static_cast<int>(i);
        }
        // A playlist added since the game began has no playlist of the game's behind its tile
        // (the game makes those as it starts), so the game binds the channel to none: the row
        // picked says which station is meant, and it is taken to be on, on the channel the game
        // has just bound. Whatever song of the game's plays there is the one whose sound is
        // replaced. (Seen 2026-10-12: a playlist added from the setup page played the game's
        // own songs.)
        if (found >= 0 && found != now && music_screen() && GetTickCount64() - plain_at.load(std::memory_order_relaxed) < 4000) {
            if (const auto channel = plain_channel.load(std::memory_order_relaxed); channel != no_channel) {
                station_index.store(found, std::memory_order_relaxed);
                station_channel.store(channel, std::memory_order_relaxed);
                try {
                    logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: station {} is taken to be on, on channel {} (its tile has no playlist of the game's behind it yet).", found, channel);
                } catch (...) {}
            }
        }
        // The song Spotify is playing now is asked for when the player grabs the music of a
        // speaker in the world: its song reads as Spotify's, and the game finds the row of that
        // name. Spotify is playing it already, and is left to.
        bool current{};
        try {
            std::array<unsigned char, 16> row{};
            {
                std::lock_guard lock(mutex);
                row = picked_row;
            }
            if (const auto playing = external_player::now(); playing.available && now >= 0) current = spotify_rows::id_of(row.data()) == playing.artist + " - " + playing.title;
        } catch (...) {}
        // A row is picked in the music screen, which is a menu of the game's. A song asked for
        // with no menu up is the world's doing (the player grabbed a speaker's music, whose song
        // reads as one Spotify played): Spotify is left where it is.
        if (!music_screen()) track = "asked for with no menu up: Spotify is left as it is";
        else if (current) track = "the song Spotify is playing: left to play";
        else if (playlist.starts_with(youtube_music::station_prefix) && track.starts_with(youtube_music::track_prefix))
            youtube_music::play(youtube_list(playlist), track.substr(std::strlen(youtube_music::track_prefix)));
        else if (!playlist.empty() && !track.empty()) spotify_web::play(playlist, track);
        picked_at = GetTickCount64(); // (with a track or not: the game's next that follows is not Spotify's)
        try {
            logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: a row was picked{}.", track.empty() ? std::string(" (not one with a track)") : " (" + track + ")");
        } catch (...) {}
    }
    // A YouTube Music station that has come on starts its playlist a moment after, unless a row
    // of it was picked meanwhile (which is how it usually comes on, and is what is played).
    if (tube_start_at && GetTickCount64() - tube_start_at > 400) {
        if (now >= 0 && youtube_music::on() && GetTickCount64() - picked_at > 1500) youtube_music::play(tube_start);
        tube_start_at = 0;
    }
    // The game's own device was given up on (Spotify refused the keys to the songs asked of it,
    // spotify_device.h) while a station of Spotify's is on: the music stopped there, and the player
    // had to go and start it in Spotify's app themselves. Now the playlist the game last asked the
    // device for, when that was just before, is started again in the app on this computer (for a
    // player who is signed in); otherwise the app is asked to play what it has, which is what the
    // device was on. A moment after the device stops, for Spotify to see that it has gone, and
    // again while none of the app's sound comes (spotify_station_policy.h).
    static bool refused_was{};
    static std::uint64_t take_over_at{};
    static int take_overs{};
    static std::uint64_t take_over_seen{}, take_over_for{};
    static bool take_over_paused{};
    if (const bool refused = spotify_device::off() == spotify_device::Off::keys_refused; refused != refused_was) {
        refused_was = refused;
        take_overs = 0;
        take_over_seen = app_audio::look(0, nullptr, 0).end;
        take_over_at = refused ? GetTickCount64() + policy::take_over_after_ms : 0;
        // (All of it is for the player's music as they had left it when the device stopped, and
        // is let go when they ask anything else of it before a try: external_player::selection.
        // A pause between two tries was played over, and a playlist picked meanwhile was started
        // over by the one picked before it. As they had left it when the device stopped, which
        // the device says, and not when that is noticed here: a pause made between the two was
        // played over as well. Nor for music they had stopped by then: a pause that came just
        // before the last refusal was counted is in that selection, and was played over by the
        // app being asked to play. The reviews of 2026-12-12.)
        take_over_for = spotify_device::refused_for();
        take_over_paused = spotify_device::refused_paused();
    }
    if (take_over_at && GetTickCount64() >= take_over_at) {
        take_over_at = 0;
        if (now >= 0 && !external_audio::on() && !youtube_music::on()) {
            try {
                // (Whether the app's sound comes is the game's own to know: what Windows says the
                // app is doing can still be what the device was doing.)
                // (Held while the game has the music paused, and while the playlist asked for on
                // the first try is on its way: in line, being started, or held through that
                // pause or a wait Spotify asked for. spotify_web.h's start_kept.)
                const auto did = policy::take_over(policy::wanted(external_player::selection(), take_over_for, take_over_paused), external_player::game_paused() || spotify_web::start_kept(take_over_for), app_sound_comes(take_over_seen), take_overs, [] {
                    switch (spotify_web::play_again_here(policy::picked_for_device_ms, take_over_for)) {
                    case spotify_web::Again::started: return policy::Playlist::started;
                    case spotify_web::Again::cancelled: return policy::Playlist::cancelled;
                    case spotify_web::Again::none: break;
                    }
                    return policy::Playlist::none;
                });
                // (The game's own doing, which is not to count as the player's: the tries after it go on.)
                if (did == policy::TakeOver::play) external_player::send(external_player::Command::play, false);
                // (Not a try, while the game has the music paused: looked at again, as often.)
                if (did == policy::TakeOver::wait) take_over_at = GetTickCount64() + policy::take_over_again_ms;
                else if ((did == policy::TakeOver::playlist || did == policy::TakeOver::play) && ++take_overs < policy::most_take_overs) take_over_at = GetTickCount64() + policy::take_over_again_ms;
                logging::log(did == policy::TakeOver::wait ? logging::Level::debug : logging::Level::info, logging::Channel::music, "Spotify station: the game's Spotify device has stopped (refused keys); {}.",
                    did == policy::TakeOver::let_go ? "the player had stopped their music, or has asked something else of it since, so nothing more is started for them"
                    : did == policy::TakeOver::wait ? "the game has the music paused, or the playlist is on its way, so nothing more is asked for now"
                    : did == policy::TakeOver::heard ? "the Spotify app's sound is coming"
                    : did == policy::TakeOver::playlist ? "Spotify is asked to start the playlist last picked in its app on this computer" : "the Spotify app is asked to play");
            } catch (...) {}
        }
    }
    // (Said for music_inject.cpp: while the first of those tries is still to come, what it
    // starts is what is to play.)
    take_over_to_come.store(take_over_at != 0 && take_overs == 0, std::memory_order_relaxed);
    if (now < 0) {
        skip.store(false, std::memory_order_relaxed);
        player_queue.store(0, std::memory_order_relaxed);
        restore_presentation();
        {
            std::lock_guard lock(mutex);
            again.clear();
        }
        return;
    }
    // The game's "next" is Spotify's (once for a press: the game may ask more than once).
    static std::uint64_t skipped{};
    if (const auto tick_now = GetTickCount64(); skip.exchange(false, std::memory_order_relaxed) && tick_now - skipped > 1200 &&
        tick_now - entered > 2000 && tick_now - picked_at > 2500 && tick_now - grabbed_at.load(std::memory_order_relaxed) > 2500) { // (the game asks the same way for a station's first song)
        skipped = tick_now;
        // (The game asks the same way when its music is taken off pause, which is not a next:
        // Spotify is paused then, by music_inject, and is only played again.)
        bool playing{true};
        try {
            if (const auto track = external_player::now(); track.available) playing = track.playing;
        } catch (...) {}
        if (playing) external_player::send(external_player::Command::next);
        try {
            logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: the game asked for its next song; {}.", playing ? "Spotify's next" : "Spotify is paused, so it is left where it is");
        } catch (...) {}
    }
    try {
        const auto track = external_player::now();
        if (!track.available) return;
        // Its cover is made ready for the music screen as Windows comes to have it.
        // (Asked at every look: it is made once for each revision, and one asked for while another
        // is being made is asked for again, rather than left out for the whole song.)
        if (!track.artwork.empty()) spotify_cover::want(track.artwork, track.artwork_revision);
        bool unshown{};
        {
            std::lock_guard lock(mutex);
            unshown = static_cast<std::size_t>(now) >= stations.size() || !is_shown_locked(stations[static_cast<std::size_t>(now)].metadata);
        }
        const auto revision = external_player::revision();
        if (unshown || revision != said) show(now, track.artist, track.title);
        if (revision != said) {
            said = revision;
            logging::log(logging::Level::debug, logging::Channel::music, "Spotify station: {} {}: {} - {}{}.", track.spotify ? "Spotify" : track.app,
                track.playing ? "is playing" : "is paused on", track.artist, track.title, track.artwork.empty() ? "" : " (with a cover)");
        }
    } catch (...) {}
}

std::string status() {
    const auto channel = station_channel.load(std::memory_order_relaxed);
    const auto track = external_player::now();
    return std::format("Spotify station: {} station(s); {}; {} playlist binding(s) seen. Outside player: {}.", station_count.load(std::memory_order_relaxed),
        channel == no_channel ? std::string("none selected") : std::format("station {} selected on channel {}", station_index.load(std::memory_order_relaxed), channel),
        binds_seen.load(std::memory_order_relaxed),
        !track.available ? std::string("none seen (it is watched once a station has been selected)")
                         : (track.spotify ? std::string("Spotify") : track.app) + (track.playing ? " playing " : " paused on ") + track.artist + " - " + track.title);
}
} // namespace dingosdk::spotify_station
