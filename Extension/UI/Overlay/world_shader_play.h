#pragma once

#include <cstdint>
#include <optional>

namespace dingosdk::world_shader::detail {
struct CameraTick {
    bool ready, world_playing;
};
constexpr CameraTick camera_tick(std::uint32_t state, bool context_ready, bool has_skater) {
    const bool level = state == 13 || state == 21;
    return {level && has_skater, level && context_ready};
}
struct PlayInput {
    bool playing, menu;
};
// `replay`: the replay editor is open. `placing`: the menu is the placement tool's. The world is the picture under both.
constexpr PlayInput play_input(bool game, bool level, bool menu, bool replay, bool placing) {
    return {game && (level || replay), menu && !replay && !placing};
}

struct PlayClock {
    bool update(std::uint64_t now, bool playing, bool menu) {
        if (!playing || menu) {
            constexpr auto interruption_ms = 2500u;
            if (!stopped) stopped = now;
            // A brief interruption can end directly in a menu over the live level.
            // Start its grace period here, once. A load cancels the menu shortcut.
            if (menu && !menu_seen && playing && on && now - *stopped < interruption_ms) {
                stopped = now;
                paused = true;
            }
            if (menu) menu_seen = true;
            if (!playing) paused = false;
            // A level load can block ticks until play returns. Check the elapsed
            // time on that first tick even if the last one was still in grace.
            started.reset();
            // Weather changes can briefly report the level unavailable while it is still drawn.
            if (on && now - *stopped < (menu ? 250u : interruption_ms)) return true;
            on = false;
            return false;
        }
        stopped.reset();
        menu_seen = false;
        // A menu over a live level can resume at once, however long it was open.
        // Short interruptions (including a load in a menu) also resume within
        // five seconds of the last tick in play, as they do for a teleport.
        if (!started) {
            started = now;
            on = paused || (last_allowed && now - *last_allowed < 5000);
        }
        paused = false;
        if (now - *started >= 2000) on = true;
        if (on) last_allowed = now;
        return on;
    }
    std::optional<std::uint64_t> stopped;

private:
    std::optional<std::uint64_t> started, last_allowed;
    bool on{}, paused{}, menu_seen{};
};
} // namespace dingosdk::world_shader::detail
