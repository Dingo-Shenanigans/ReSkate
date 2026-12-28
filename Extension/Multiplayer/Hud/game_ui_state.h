#pragma once
#include <cstdint>
#include <optional>

// The game's own menu and HUD visibility (UI/Foundations/State/DelMar_UI_ScreenData), which
// ReSkate's nametags and chat follow: both stay off screen in the main and pause menus and
// while the game hides its UI.
namespace dingosdk::multiplayer {
struct GameUiState {
    bool in_menu{};           // the main menu, the pause menu or another game menu is up
    bool placing{};           // that menu is Quick Drop's or Build Kit's: the world is still the picture under it
    bool ui_hidden{};         // the game's UI is hidden (captures)
    bool nametags_hidden{};   // the game's nametag setting is off
    bool indicators_hidden{}; // the game's player indicator setting is off
    bool available{};         // false until the native screen model was actually resolved
};

// Client thread only (it takes the UI model lock): reads the state at most every 100 ms and
// returns the latest. Before the model is found it reports no menu and nothing hidden.
GameUiState sample_game_ui_state(std::uintptr_t base) noexcept;

// Whether the replay editor is open: the game's replay session holds its lease on the session
// manager (Engine/Game/Build/<build>/replay_activity.h), the same check plugin effects stop on
// (Extension/Rendering/plugin_effects.cpp). Any thread; reads a few pointers, no lock.
bool replay_editor_open(std::uintptr_t base) noexcept;

// Whether a number read as the replay's playhead is a time. The clock it is on runs for as long as the game is open and is not
// set back for a clip, so hours are a time as well as minutes are; a month is more than one game is kept open.
constexpr bool replay_time_plausible(double seconds) noexcept { return seconds >= 0.0 && seconds <= 31.0 * 24 * 60 * 60; }

// Where the replay editor's playhead is, in seconds on the replay's own clock, while the editor is open (Engine/Game/Build/
// <build>/replay_activity.h: a global the game reads the playhead from, a double). Nothing when the editor is not open or the
// read fails. Any thread; a few reads, no lock.
std::optional<double> replay_playhead(std::uintptr_t base) noexcept;
} // namespace dingosdk::multiplayer
