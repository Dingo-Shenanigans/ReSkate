#pragma once

// Puts the shape the player chose (Engine/Vfs/board_shapes.h) on the player's own board: the shape's item in the place
// of the grip cutout, in the recipe the board wears. Other players get that recipe as they get any other. The player's
// saved board is never changed, and the game has its own back while its menus are up.

namespace dingosdk::board_shape_worn {
void tick() noexcept;   // on the game's client thread
} // namespace dingosdk::board_shape_worn
