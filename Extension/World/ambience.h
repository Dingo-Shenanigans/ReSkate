#pragma once
#include <cstdint>
#include <string>

// The game's own background sounds (the city's and the parks' beds, water, weather, what is placed in the world to be heard)
// kept quiet for a while (reskate.audio.ambience). Nothing of the player's sound settings is read or written: the one mix
// group all of them are under is turned down, over a moment, and given back as it was.
namespace dingosdk::ambience {
// Client thread. Quiet, or the game's own again; why it cannot be, or nothing. What is to be turned down is looked for in
// the mixer's next update, so that it was not found is told from the next ask on; it is looked for again as long as quiet
// is asked for, and the answer goes with it.
std::string set_quiet(bool quiet) noexcept;
// Client thread, ReSkate's own tick: the game's sound mixer hooked, once quiet is first asked for (there and not in the
// call, so putting it in is not counted in a plugin's handler's time).
void tick(std::uintptr_t image_base) noexcept;

inline constexpr float quiet_db = -100.0f;   // turned down by this much nothing of it is heard
inline constexpr float fade_db_a_second = 160.0f;
// The level a fade has come to from `level`, `elapsed_ms` later.
constexpr float faded(float level, bool quiet, std::uint64_t elapsed_ms) noexcept {
    const float step = fade_db_a_second * 0.001f * static_cast<float>(elapsed_ms < 100 ? elapsed_ms : 100);
    if (quiet) return level - step < quiet_db ? quiet_db : level - step;
    return level + step > 0.0f ? 0.0f : level + step;
}
}
