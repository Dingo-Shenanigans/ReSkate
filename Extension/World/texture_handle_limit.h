#pragma once
#include <cstdint>

// The game can stream 20480 textures at once and hangs when a map and its mods need more
// (Engine/Game/Build/<build>/texture_streaming.h). This raises the limit to 65532, the most a
// texture's 16-bit handle can hold once the game's checks stop reading bit 15 as "no handle", by
// moving the manager's tables into a longer allocation before the game makes the manager. At the
// limit a new texture goes without a slot instead of the game freezing. Such a texture has nothing
// to draw with, so a level load that loses one is given up before its level is drawn: the player is
// told why and goes back to the menu. The player is also told when the limit, raised or not, is close.
namespace dingosdk::texture_handle_limit {
// Checks every instruction this build is known by and changes them; once, before the game has
// made its texture streaming manager. False when the build differs or the manager is already
// there: the game keeps its own limit.
bool install(std::uintptr_t base) noexcept;

struct Use {
    bool known{};          // the manager is there
    std::uint32_t limit{}; // 20480, or 65532 when raised
    std::uint32_t taken{}; // slots the manager has handed out at its two ends
    bool soft_full{};      // at the limit a texture goes without a slot instead of the game freezing
    std::uint64_t skipped{}; // textures that went without a slot since the game started
    std::uint32_t held_back{}; // slots the table counts as full without (kept for going back to the menu)
};
Use use() noexcept;
// Client thread, every tick: a notice when the textures loaded come close to the limit, and a load
// that a texture went without a slot for given up.
void tick(std::uintptr_t client) noexcept;
// True from a load being given up until the menu it goes back to is up: a request for that load is
// over (the client passes Lost connection within one update, so it may never be seen there).
bool giving_up_load() noexcept;

// When to give a load up. A texture that goes without a slot never gets a GPU texture: a load that
// loses one either never finishes or crashes the game as its level is first drawn
// (texture_streaming.h, full_check). So the load is given up as soon as it loses one, before its
// level can be drawn; once for each load. If the client is not back at the menu (the title screen in
// Startup, or the menu's level up) `stuck_ms` after that, leaving did not work, and the player is told.
struct LoadWatch {
    static constexpr std::uint64_t stuck_ms = 15000;
    static constexpr unsigned active = 13, startup = 4; // Level active (a map, or the menu's own level); the title screen
    static constexpr bool at_menu(unsigned state) noexcept { return state == active || state == startup; }
    // The client's states that belong to loading a level (Engine/Game/World/client_state.h):
    // Starting server (5) to Waiting for objects (12), and Connecting (15) to Waiting for sublevel
    // objects (20).
    static constexpr bool loading(unsigned state) noexcept { return (state >= 5 && state <= 12) || (state >= 15 && state <= 20); }
    enum class Step { nothing, give_up, stuck };

    // One look: the time (ms), the client's state and how many textures have gone without a slot
    // since the game started.
    Step step(std::uint64_t now, unsigned client_state, std::uint64_t skipped) noexcept {
        const bool load = loading(client_state);
        if (load && !in_load) { // a load begins: what went without a slot before it is not its
            skipped_before = skipped;
            given_up = false;
        }
        in_load = load;
        state = client_state;
        if (leaving) {
            if (at_menu(client_state)) leaving = false;
            else if (now >= given_up_at + stuck_ms) {
                leaving = false;
                return Step::stuck;
            }
        }
        if (!load || given_up || skipped <= skipped_before) return Step::nothing;
        given_up = leaving = true;
        given_up_at = now;
        return Step::give_up;
    }
    // Textures this load has lost (0 outside a load).
    std::uint64_t lost(std::uint64_t skipped) const noexcept { return in_load && skipped > skipped_before ? skipped - skipped_before : 0; }

    unsigned state{~0u};
    std::uint64_t given_up_at{}, skipped_before{};
    bool in_load{}, given_up{}, leaving{};
};
}
