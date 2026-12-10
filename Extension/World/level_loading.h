#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace dingosdk {
using BeforeLevelTransition = void (*)(std::uintptr_t image_base, unsigned next) noexcept;
// Install before game entry, after the exact-build and hook-service checks.
// Failure leaves the runtime's coarse activity feed available.
// The callback runs on the client thread before the native transition handler,
// including shutdown (24), which starts releasing the world's asset domains.
bool start_level_loading_logging(std::uintptr_t image_base,
    BeforeLevelTransition before_transition = nullptr) noexcept;
// Call around the native client tick. Samples initial state and long waits;
// the transition hook also captures states entered and left within one tick.
void poll_level_loading(std::uintptr_t client) noexcept;
// The destination the most recent load named, empty when none has yet.
std::string last_level_destination() noexcept;
// The client reached an active level (in game), so its content loaded.
bool level_content_active() noexcept;
// Whether a transition into `next` ends the world the client is in: Leaving level (14), Leaving sublevel (22: a custom map
// is a sublevel of the root level, and the client can go from one to another through 22 alone), Unloading (3) and
// Shutting down (24), the world's ends as WorldObjectLifetime takes them (Extension/World/world_entities_contract.h).
constexpr bool leaves_world(unsigned next) noexcept { return next == 14 || next == 22 || next == 3 || next == 24; }
// How many times the client has left a world (its exact transitions that leaves_world says end one, from the transition
// hook, counted once the callback given to start_level_loading_logging has run for it; 0 until one is seen): a feature
// that holds things of a level (Extension/World/plugin_lights.h) forgets them when this changes.
std::uint64_t level_changes() noexcept;
// Whether the transition hook is in (start_level_loading_logging installed it). Without it level_changes() stays 0 and
// the callback is never called: nothing that lives as long as a level can be told when it ends.
bool level_transitions_followed() noexcept;
// Words to append to a warning about `destination`: which mod a custom level
// came from, what built it and what the mod merge could not use from it.
// Empty for a level no mod registers.
std::string custom_level_hint(std::string_view destination) noexcept;
// The same for a corner notice: one or two short sentences naming the mod and
// whether the merge could use it. Empty for a level no mod registers.
std::string custom_level_notice(std::string_view destination) noexcept;
}
