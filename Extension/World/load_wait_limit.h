#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>

// The game waits for the world around the skater, sometimes for a model that
// never arrives. A teleport stayed black for 51 s until the player quit while
// multiplayer kept ticking at 60 Hz (2026-12-30). The map's menu timer no longer
// reported what was waiting by then.
//
// A wait of up to 60 s ends once the whole map has been there at low quality, with
// loading at a stand still, for 3 s, wherever the skater is going. Markers and the
// replay editor ask for high, and textures can stop short of that for good.
//
// Otherwise, after 5 s, a teleport with ground can continue if both model and texture
// progress have stalled for 3 s. After 30 s the screen can clear with ground,
// or, where the destination is unknown, once the map is ready apart from
// streaming. A failed ground check keeps the game's own wait until the map is there
// at low. Missing detail can appear later. Only the two waits holding the picture
// are affected, and each for its own teleport: ground under a marker says nothing of
// an earlier picture that is still to come back.
namespace dingosdk::load_wait_limit {
// Checks this build's code and hooks the waits' update; once. False when the build differs (the
// game's own limits stay).
bool install(std::uintptr_t base) noexcept;
// Whether a wait of the game's holds the picture now, whatever its limit. Any thread.
bool holds_picture() noexcept;
// A teleport to `spot` has just started: its black screen may end once there is ground there. Any thread.
void going_to(const std::array<float, 3>& spot) noexcept;
// What holds the screen now, and what of the world is not all there, for the log. Client thread.
std::string holding();
// A black screen that has been up for a while (load_wait_policy.h, cover_after): the share of the models the game has
// loaded of those it wants now, 0 to 1, or no number when that is not known. The share falls when more is asked for.
// Nothing while no screen is held. Any thread.
struct Cover { float models{}; };
std::optional<Cover> covered() noexcept;
}
