#pragma once
#include <optional>
#include <string>
#include <string_view>

// The game builds every board with a Lua script of its own (SkateboardLoader.lua). It takes the trucks' model from the
// item, but the deck's and the wheels' always from the same two names, so a deck of another shape could only be had by
// putting it in place of the game's, for every board there is.
//
// This gives the script a second name to look for. A board that wears a shape's item (Engine/Vfs/board_shape_names.h)
// gets that shape's own copy of each model and look, where the shape has one, and the game's where it has none. The
// script itself stays as it is, whoever wrote it: it is run as before, and only what it is asked to load is changed.
namespace dingosdk::board_loader_script {
// Whether to read the whole script. No decision yet asks for a bounded prefix of a possible loader.
[[nodiscard]] std::optional<bool> probe(std::string_view prefix, std::string_view name) noexcept;
// Whether a script is the one that builds boards, by its text (a mod may bring its own version of it).
[[nodiscard]] bool recognise(std::string_view text) noexcept;
// The text with shapes: what the script returns, with its loadAsset asking for the board's shape first.
[[nodiscard]] std::string with_shapes(std::string_view text);
}
