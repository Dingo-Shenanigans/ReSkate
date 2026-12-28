#pragma once

// Whether the mods that load give boards shapes of their own (board_shape_names.h). Set where the mods are put
// together; read for every script the game compiles, from any thread, so it is a flag and not a look at the catalogue.

#include <atomic>

namespace dingosdk::mods {

namespace detail {
inline std::atomic<bool> board_shapes_here{false};
}

inline bool board_shapes_in_game() noexcept { return detail::board_shapes_here.load(std::memory_order_acquire); }
inline void set_board_shapes_in_game(bool any) noexcept { detail::board_shapes_here.store(any, std::memory_order_release); }

} // namespace dingosdk::mods
