#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

// The detailed world loaded round a world view's camera too (world_views.h).
//
// The game loads the detailed world round the places it knows of: its camera, each player, and where its own teleport
// is about to put the player. Far from all of those only the stand-ins of a district are there, and a view whose camera
// is far from the player showed those. So while a view is among the game's views, its camera is one more such place,
// made and let go as the game's teleport makes and lets go its own (Engine/Game/Build/20260929/world_partition.h): the
// game loads round it as it does round the player, in its own time (a few seconds for a place first looked at), and
// lets it go a few seconds after the view is gone.
namespace dingosdk::world_detail {
// The game's update of its detailed world hooked, once: by world_views::prepare (ReSkate's tick, while a plugin that may
// ask for views is loaded), or else by the first view asked for, or the first place kept.
void start(std::uintptr_t base) noexcept;

// A place kept loaded for its owner (a plugin): the game loads the detailed world round it as round a player, collision
// and all, the way the game's own teleport has the place it is about to put the player loaded before moving them. Asked
// for again within 300 ms (so every tick), or let go a few seconds after it last was; `place` empty, or release(), lets it
// go as such a lapse does. Up to
// `most_kept` places in all, first come; one the game has no room for is asked for again later. Any thread.
inline constexpr std::size_t most_kept = 2;
bool keep(std::string_view owner, std::size_t index, std::optional<std::array<float, 3>> place) noexcept;
void release(std::string_view owner) noexcept;
}
