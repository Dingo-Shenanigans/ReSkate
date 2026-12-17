#pragma once
#include <filesystem>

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
}
