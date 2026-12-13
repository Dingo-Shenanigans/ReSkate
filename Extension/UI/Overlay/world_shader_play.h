#pragma once

#include <cstdint>
#include <optional>

namespace dingosdk::world_shader::detail {
struct CameraTick {
    bool ready, world_playing;
};
constexpr CameraTick camera_tick(std::uint32_t state, bool loading, bool has_skater) {
    const bool level = state == 13 || state == 21;
    return {level && has_skater, level && !loading};
}
struct PlayInput {
    bool playing, menu;
};
constexpr PlayInput play_input(bool game, bool level, bool menu, bool replay) {
    return {game && (level || replay), menu && !replay};
}

struct PlayClock {
    bool update(std::uint64_t now, bool playing, bool menu) {
        if (!playing || menu) {
            if (!stopped) {
                stopped = now;
                paused = playing && menu && on;
            }
            if (!playing) paused = false;
            // Weather changes can briefly report the level unavailable while it is still drawn.
            if (on && now - *stopped < (menu ? 250u : 2500u)) return true;
            started.reset();
            on = false;
            return false;
        }
        stopped.reset();
        // A menu over a live level can resume at once. Short teleports can too.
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
    bool on{}, paused{};
};
} // namespace dingosdk::world_shader::detail
