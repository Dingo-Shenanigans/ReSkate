#pragma once

// How one of a mod's variants becomes a shape a board can have beside the others (board_shapes.h).

#include <cstddef>
#include <filesystem>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace dingosdk::frostbite::ebx {
struct Document;
}

namespace dingosdk::mods {

struct BoardShapeMade {
    std::string id;                  // board_shape_names.h; empty when the variant ships no game data: the game's own board
    std::vector<std::string> notes;  // for the log
    // What the variant adds that the game has not got. That keeps its name (an item's is in players' saved outfits), and
    // the game has one of each: by its name, a hash of it, for the shapes to be in the game together.
    std::map<std::string, std::string> added;
};

// The variant does something a shape cannot hold. Anything else that goes wrong may work the next time: a file was in
// use for a moment.
struct NoShape : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// How the game's documents are read and written. (The tests have made-up ones in a form of their own.)
struct DocumentCodec {
    frostbite::ebx::Document (*read)(std::span<const std::byte> bytes);
    std::vector<std::byte> (*write)(const frostbite::ebx::Document& document);
};
[[nodiscard]] const DocumentCodec& game_documents() noexcept;

// Writes into `target`, a folder with nothing in it, a mod that has the board models of the variant in `source` under
// names of their own, and the item a board wears to have them. Nothing of the game's is changed in it. Throws NoShape,
// saying why, when the variant does something this cannot copy.
[[nodiscard]] BoardShapeMade make_board_shape(const std::filesystem::path& data_root, const std::filesystem::path& source,
                                              const std::filesystem::path& target,
                                              const DocumentCodec& documents = game_documents());

[[nodiscard]] std::string hex_digits(std::span<const std::byte> bytes);

} // namespace dingosdk::mods
