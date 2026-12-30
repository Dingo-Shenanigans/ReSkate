#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>

// Going back to a session marker, or leaving the replay editor, could leave the screen black for a
// minute: the game waits there until everything round the skater is loaded at its highest quality,
// for up to 60 s, and where one part never gets that far it waits out all of it
// (Engine/Game/Build/<build>/load_waits.h). Textures are at high when over 75% of the ones asked for
// are loaded, and some stay counted as waiting for good (17 on every map looked at). With a hundred
// others loaded they do not show; where the view the skater leaves has only a few, the share stands
// still below that (7 loaded, 29%) until the skater is moved, which waits for it.
// The waits of a teleport and of the picture coming back now end once the world is there at low quality,
// what ReSkate's own teleports ask for, and loading has stood still for 3 s. They take low after 10 s,
// and after 20 s go on without the textures if the rest is there; what is missing sharpens in view. That
// is every teleport, and the end of a map's load too where the game gives it no more than 60 s; a
// longer limit, 180 s for some maps, has its own rules below. A wait that the world meets in time ends as it
// did. The log names what was behind each time. Meshes count as there once all of them are loaded, and
// textures over 75%, even where the game still answers none for them.
// Where the spot the skater goes to is known, a wait also ends once there is ground at it: after 5 s if
// loading has stood still for 3 s, and after 10 s if it has not. A teleport to a spot 2 m from where the
// skater had just spawned waited out its whole 30 s because the game called a section of the map missing,
// and the skater stood on the ground there right after (a player's log, 2026-12-22). With no ground there
// yet, it goes on as before.
// Loading can also stop for good short of low, with a model that never comes in. With the map's sections there and
// nothing but meshes and textures behind, a wait ends once they have stood still for 10 s with a tenth of the meshes in,
// and one with a longer limit once they have for 20 s. The clock restarts when either loaded share moves more
// than two percentage points from where it started. Slower progress can still count as a stall. On the longer
// waits, textures alone hold the screen for at most 30 s.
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
// loaded of those it wants now, 0 to 1, or no number when that is not known. The share falls when more is asked for,
// as when other players' skaters are made meanwhile. Nothing while no screen is held. Any thread.
struct Cover { float models{}; };
std::optional<Cover> covered() noexcept;
}
