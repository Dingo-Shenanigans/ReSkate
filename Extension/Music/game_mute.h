#pragma once
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <string_view>

// The game's own sound muted on this PC while a plugin asks (reskate.audio.game_mute): the game
// process's audio sessions on every playback device, as the Windows volume mixer has them. Windows
// keeps a session's mute for the next start, so `marker` is kept while muted: a game that ended
// muted has its sound put back by the next one. Under Wine the sessions are left alone.
namespace dingosdk::game_mute {
// Any thread; done on a thread of its own, which also catches a sound the game starts while muted.
// Call with false at startup too, to put back what an earlier run left muted.
void set(bool muted, const std::filesystem::path& marker) noexcept;
// Whether the game runs under Wine, where it is never muted.
bool under_wine() noexcept;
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
