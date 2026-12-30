#pragma once
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>

// The game's own sound muted on this PC while a plugin asks (reskate.audio.game_mute): the game
// process's audio sessions on every playback device, as the Windows volume mixer has them.
//
// Windows keeps a session's mute for the next start, and a game that ends or crashes is not asked to
// put it back. So before it mutes anything ReSkate writes down which sessions it muted (by the session
// identifier Windows keeps the mute under, the same in every run), in a note in the player's own data
// folder; the next start unmutes exactly those. A session the player had muted themselves is never in
// it, and one on a device that was unplugged stays in it until it is back. Under Wine the sessions
// are left alone.
namespace dingosdk::game_mute {
// Where the note is kept, and the sound an earlier run left muted put back. Once, at startup.
void start(const std::filesystem::path& note) noexcept;
// Any thread; the sessions are changed on a thread of its own, which also catches a sound the game
// starts while muted. Empty when done, else why not: under Wine, or the note cannot be written (a
// game that crashed would stay muted).
std::string set(bool muted) noexcept;
// Whether the game runs under Wine, where it is never muted.
bool under_wine() noexcept;

// The note: one session identifier a line, as UTF-8. Nothing for a note that is not there.
inline std::optional<std::set<std::wstring>> read_note(const std::filesystem::path& note) {
    std::error_code error;
    if (!std::filesystem::exists(note, error)) return std::nullopt;
    std::set<std::wstring> ids;
    std::ifstream in(note, std::ios::binary);
    std::string line;
    while (ids.size() < 256 && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.size() > 1024) continue;
        try {
            ids.insert(std::filesystem::path(std::u8string(line.begin(), line.end())).wstring());
        } catch (...) {
        }
    }
    return ids;
}
// Whole or not at all, beside it and then moved into place; the note goes when `ids` is empty.
inline bool write_note(const std::filesystem::path& note, const std::set<std::wstring>& ids) noexcept try {
    std::error_code error;
    if (ids.empty()) {
        std::filesystem::remove(note, error);
        return !error;
    }
    std::filesystem::create_directories(note.parent_path(), error);
    auto temporary = note;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        for (const auto& id : ids) {
            const auto text = std::filesystem::path(id).u8string();
            out.write(reinterpret_cast<const char*>(text.data()), static_cast<std::streamsize>(text.size()));
            out.put('\n');
        }
        if (!out.flush()) {
            out.close();
            std::filesystem::remove(temporary, error);
            return false;
        }
    }
    std::filesystem::rename(temporary, note, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
} catch (...) {
    return false;
}

// Which plugins ask for the mute: the game's sound is muted while any one of them does.
class Askers {
public:
    // `plugin` asks for the mute, or lets it go; whether the game is to be muted now.
    bool ask(std::string_view plugin, bool muted) {
        if (muted) askers_.emplace(plugin);
        else if (const auto found = askers_.find(plugin); found != askers_.end()) askers_.erase(found);
        return !askers_.empty();
    }
    bool asks(std::string_view plugin) const { return askers_.contains(plugin); }

private:
    std::set<std::string, std::less<>> askers_;
};
}
