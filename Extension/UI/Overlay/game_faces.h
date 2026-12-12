#pragma once
#include <cstddef>
#include <string>

// The faces skate.'s own UI writes in, for plugins' texts (style.font "game_label", "game_value" and "game_title":
// plugin_ui.h's game_faces): read from the installed game's data (Engine/Game/Build/20260929/ui_textures.h) once,
// and held in memory for Windows to read as it reads a plugin's own font files (plugin_font.h's memory fonts).
// They are licensed, so nothing of them is written to disk, and nothing of the game's is shipped.
namespace dingosdk::overlay::game_faces {
// The memory key the face is held under (plugin_font.h's memory_scheme), whether it is held yet or not; empty
// for no face.
std::string key(std::size_t face);
// Their reading started on a thread of its own, once: each face is read from the game into memory. The files
// earlier builds kept them in are deleted first.
void prepare() noexcept;
}
