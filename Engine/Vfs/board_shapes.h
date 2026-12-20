#pragma once

// Boards with models of their own, side by side.
//
// A variant of a mod (mod_catalog.h) that brings its own deck, trucks or wheels takes the place of the game's: one of
// them could be in the game, for every board in it, and another one meant merging all the mods again. When that is all
// a mod's variants do, each is made into a shape before the merge: a mod that only adds copies of the game's board
// models under names of their own (board_shape_maker.h). They are all in the game from the start. A board has the shape
// whose item it wears in its grip cutout's slot, and that item goes to other players with the rest of the board, so on
// every PC that has the mod each board has the shape its own player chose. A PC without the mod shows a plain board.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dingosdk::mods {

struct Catalog;
struct DocumentCodec;
struct Mod;

struct BoardShape {
    std::string owner;                // the folder of the mod that has it
    std::string variant;              // which of that mod's variants it is
    std::string id;                   // board_shape_names.h; empty for one that changes nothing: the game's own board
    std::filesystem::path directory;  // the mod made for it, which the merge takes; empty without an id
    bool operator==(const BoardShape&) const = default;
};

// The folder in Mods that the ones made are kept in (a dot folder: no mod list shows it), and what the merge calls one.
inline constexpr std::string_view board_shapes_folder = ".reskate-shapes";
std::string board_shape_mod(std::string_view id);
bool is_board_shape_mod(std::string_view mod) noexcept;

// `variants`, the ones of `owner` that load, as shapes. Each is made once and kept until it, the game or ReSkate
// changes. Empty when one of them does more than bring board models, or two of them add something of their own under one
// name, of which the game has only one. `notes` says what it was, and that mod's variants are then merged in place, one
// at a time. So they are when one cannot be made this time (a file is in use): that one is tried again the next time.
std::vector<BoardShape> make_board_shapes(const std::filesystem::path& data_root, const Mod& owner, const std::vector<Mod>& variants,
                                          std::vector<std::string>& notes) noexcept;
// (With another way to read the game's documents, for the tests' made-up ones: board_shape_maker.h.)
std::vector<BoardShape> make_board_shapes(const std::filesystem::path& data_root, const Mod& owner, const std::vector<Mod>& variants,
                                          std::vector<std::string>& notes, const DocumentCodec& documents) noexcept;
// Read-only counterpart to make_board_shapes: reads cached records only and skips building on a miss.
std::vector<BoardShape> read_board_shapes(const std::filesystem::path& data_root, const Mod& owner, const std::vector<Mod>& variants,
                                          std::vector<std::string>& notes) noexcept;
// The folders of the shapes that are kept of `variants`, all of which the game has together; empty when they are merged in
// place, or when nothing was made of one of them yet. Only looks.
std::vector<std::filesystem::path> kept_board_shapes(const std::filesystem::path& data_root, const Mod& owner,
                                                     const std::vector<Mod>& variants) noexcept;
// Whether the merge left a shape out of `catalog`; `notes` says why. The mods are then to be read and merged again: with
// that shape made anew, as what was in the way may have passed, or `refused` for one that was: its mod's variants are
// merged in place from then on.
bool settle_left_out_shapes(const Catalog& catalog, bool refused, std::vector<std::string>& notes) noexcept;
// Takes away what is kept for variants that are gone or have changed. `variants`: the installed ones.
void tidy_board_shapes(const std::filesystem::path& data_root, const std::vector<Mod>& variants) noexcept;

// What the mods in the game give: told at launch and after every live merge.
void board_shapes_are(const Catalog& catalog) noexcept;
// Whether there is a shape at all. Asked for every script the game compiles, from any thread.
bool board_shapes_in_game() noexcept;
// The variant of `mod` that the player's board has; nothing when its variants are not shapes.
std::optional<std::string> board_shape_in_play(std::string_view mod) noexcept;
// Gives the player's board another one of `mod`'s, at once. False when its variants are not shapes.
bool choose_board_shape(std::string_view mod, std::string_view variant) noexcept;
// The key of the item the player's board has to wear, empty for the board as the player put it together; and a number
// that goes up whenever that may be another one.
std::string board_shape_to_wear() noexcept;
std::uint32_t board_shapes_revision() noexcept;

// The boards that have a variant of `mod`, or the one in play when none is named: those with the shape of this number
// (0 is the game's own board), every board (it is merged in place of the game's), or none (another one is).
struct BoardsWith {
    enum class Which { none, every, shape };
    Which which{};
    std::uint64_t shape{};
    bool operator==(const BoardsWith&) const = default;
};
BoardsWith boards_with(std::string_view mod, std::string_view variant = {}) noexcept;
// Which shape a board in the level has, by its entity's address: told with the item in its slot (board_shape_names.h),
// asked as the board is drawn, from any thread.
void board_wears(std::uintptr_t board, std::string_view item) noexcept;
std::uint64_t worn_board_shape(std::uintptr_t board) noexcept;

} // namespace dingosdk::mods
