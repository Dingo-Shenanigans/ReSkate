#pragma once

// What the parts of a board's shape are called (board_shapes.h makes them, and the game's script that builds a board
// asks for them: Extension/Customization/board_loader_script.h). `id` is sixteen hex digits made from the shape's own
// models, so the same models have the same names on every PC, whatever the mod's folder is called there.

#include <cstdint>
#include <string>
#include <string_view>

namespace dingosdk::mods {

// The board recipe's slot the item goes in: the grip cutout's.
inline constexpr std::uint32_t board_shape_slot = 0x976f18c4;
inline constexpr std::string_view board_shape_folder = "characters/customization/reskate/boardshapes/";
inline constexpr std::string_view board_shape_item_prefix = "own_reskateshape_";
inline constexpr std::string_view board_shape_cutout_prefix = "reskate_shape_";
inline constexpr std::string_view board_shape_asset_prefix = "rs_";

// The item a board wears to have the shape. It goes in the grip cutout's slot and looks like the plain cutout.
inline std::string board_shape_item(std::string_view id) { return std::string(board_shape_item_prefix) + std::string(id); }
// The cutout texture that item names, which is how the script that builds the board knows the shape.
inline std::string board_shape_cutout(std::string_view id) { return std::string(board_shape_cutout_prefix) + std::string(id); }
// The shape's own copy of one of the game's assets, by the last part of that asset's name.
inline std::string board_shape_asset(std::string_view id, std::string_view leaf) {
    return std::string(board_shape_asset_prefix) + std::string(id) + "_" + std::string(leaf);
}
// The shape an item stands for, empty when it is another item.
inline std::string_view board_shape_of_item(std::string_view item) {
    constexpr std::size_t digits = 16;
    if (item.size() != board_shape_item_prefix.size() + digits || !item.starts_with(board_shape_item_prefix)) return {};
    const auto id = item.substr(board_shape_item_prefix.size());
    for (const char c : id)
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return {};
    return id;
}

} // namespace dingosdk::mods
