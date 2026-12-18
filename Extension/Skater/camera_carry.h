#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

// The game's own camera, for a plugin that has just moved what it follows (reskate.camera.cut and
// reskate.camera.carry; Engine/Game/Build/20260929/camera_cut.h says what was found in the game). The
// game's camera eases after the skater: moved a long way in one tick, the skater is followed across
// the gap for a second or so, and what is on screen meanwhile is neither place. A cut has it start
// again from where it means to be.
namespace dingosdk::camera_carry {
// Client thread. The game's camera, at its next update, is where it means to be with none of its
// easing. Only a camera of the game's own class shown, with a manager updating it (not Freecam's or a
// plugin's; one of the game's own cameras is not told from another). Asked of the camera's own thread
// (on_update), and let go of when the camera shown has not updated within a second. Empty, or why not.
std::string cut(std::uintptr_t image_base) noexcept;
// Client thread. The game's camera turned by `rotation` ({x, y, z, w}), as what it follows was just moved and turned by
// it: the yaw it keeps outside its matrix (camera_cut.h) is turned by as much as the rotation turns the way it looks,
// and a cut has it land where it then means to be about the moved skater (its place is the game's own to work out about
// what it follows).
// Carried out at the camera's next update (on_update), or, while a plugin's warp of the skater waits for its
// physics step, at the first update after that step: a cut before the skater has moved is used up where it was.
// Its pitch and its place are its own to work out again. One not carried out within a second (no update of the camera
// shown: a level loading) is let go of; a second asked before the first was carried out turns the camera by both, the
// first first. With hold_ms, at most that long after, until the heading the
// game's follow eases toward (worked out from what it follows, which catches up with the turn slowly) has made the whole
// turn, each update the camera is put where that heading would be with the rest of the turn added: it looks the new way
// at once, and neither swings back nor eases round again. A turn under about 3 degrees is not held. Empty, or why not
// (and then nothing is asked of the camera).
// `owner`: whose it is (owner_of the plugin's name; 0 none), for stop.
std::string carry(std::uintptr_t image_base, const std::array<float, 4>& rotation, std::uint32_t hold_ms = 0, std::uint64_t owner = 0) noexcept;
// A plugin's name as a carry's owner (never 0).
inline std::uint64_t owner_of(std::string_view plugin) noexcept { return static_cast<std::uint64_t>(std::hash<std::string_view>{}(plugin)) | 1u; }
// The thread that updates the game's camera, at the start of each update (camera_observer's hook), before any
// part of the camera works: a cut asked and a carry waiting are carried out here. `updating`: the manager whose update
// this is (0 when not known): only the update of the camera shown acts. A few relaxed loads while none is asked or held.
void on_update(std::uintptr_t image_base, std::uintptr_t updating) noexcept;
// Client thread. A carry waiting or held, and its cuts after, let go of when it is `owner`'s (the plugin that asked for
// it is gone): the game's own easing from now. Another's is left as it is.
void stop(std::uint64_t owner) noexcept;
}
