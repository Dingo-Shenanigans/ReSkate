#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <emmintrin.h>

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

// SSE2 min-reduction matching FUN_143f319c0's `dst[i] = (dst[i] <= src[i]) ? dst[i] : src[i]`
// semantics (including NaNs) across `layers` priority arrays of `stride` floats.
inline void priority_merge_chunk(float* dst, const float* base_src, std::size_t stride, std::uint32_t layers,
    std::uint32_t start, std::uint32_t end) noexcept {
    if (!layers || start >= end) return;
    if (layers == 4) {
        const float* const s0 = base_src;
        const float* const s1 = base_src + stride;
        const float* const s2 = base_src + stride * 2;
        const float* const s3 = base_src + stride * 3;
        std::uint32_t i = start;
        for (; i + 4 <= end; i += 4) {
            __m128 d = _mm_loadu_ps(dst + i);
            d = _mm_min_ps(d, _mm_loadu_ps(s0 + i));
            d = _mm_min_ps(d, _mm_loadu_ps(s1 + i));
            d = _mm_min_ps(d, _mm_loadu_ps(s2 + i));
            d = _mm_min_ps(d, _mm_loadu_ps(s3 + i));
            _mm_storeu_ps(dst + i, d);
        }
        for (; i < end; ++i) {
            float d = dst[i];
            if (!(d <= s0[i])) d = s0[i];
            if (!(d <= s1[i])) d = s1[i];
            if (!(d <= s2[i])) d = s2[i];
            if (!(d <= s3[i])) d = s3[i];
            dst[i] = d;
        }
        return;
    }
    for (std::uint32_t layer = 0; layer < layers; ++layer) {
        const float* const src = base_src + std::size_t{layer} * stride;
        std::uint32_t i = start;
        for (; i + 4 <= end; i += 4) {
            __m128 d = _mm_loadu_ps(dst + i);
            d = _mm_min_ps(d, _mm_loadu_ps(src + i));
            _mm_storeu_ps(dst + i, d);
        }
        for (; i < end; ++i) {
            if (!(dst[i] <= src[i])) dst[i] = src[i];
        }
    }
}

// When to give a load up. A texture that goes without a slot never gets a GPU texture: a load that
// loses one either never finishes or crashes the game as its level is first drawn
// (texture_streaming.h, full_check). So the load is given up as soon as it loses one, before its
// level can be drawn; once for each load. If the client is not back at the menu (the title screen in
// Startup, or the menu's level up) `stuck_ms` after that, the player is told. It may still come: a slow
// PC can take longer than that to unload a map, and one that is short of memory much longer.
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

// Going back to the menu once a load is given up. The world that held the given-up map goes on
// loading it for a second or two after the client leaves, and the menu's load ends that world: when
// the menu came while the map was still loading, the game crashed or the menu's load waited for good
// (texture_handle_limit.cpp, give_up). So the menu is asked for only once the map is quiet: for
// `settle_ms` no texture lost and no final answer given to the request list, and no batch of textures
// in flight. Until then the title screen's own timer is held (`holding`), so the game does not load
// the menu by itself either. A map still not quiet `settle_max_ms` after the client came to the title
// screen is not going to be: the menu is never loaded over it, and the player is told to close the game.
// (Not after leaving: how long the client takes to unload the map and get there says nothing about that,
// and on a slow PC it can be longer.) A menu asked for and not up `menu_up_max_ms` later may not be
// coming, and the player is told (`slow`, once); on a slow PC it can still be loading, so it is not given
// up on.
struct MenuWait {
    static constexpr std::uint64_t settle_ms = 1000, settle_max_ms = 30000, menu_up_max_ms = 35000;
    enum class Step { wait, menu, slow, stuck };

    // Leaving: the time, and how many textures have gone without a slot and final answers have been
    // given since the game started.
    void leave(std::uint64_t now, std::uint64_t lost_so_far, std::uint32_t answers_so_far) noexcept {
        *this = {};
        left = true;
        left_at = since = now;
        lost = lost_so_far;
        answers = answers_so_far;
    }
    // One look: the time, the same two counts, the texture manager's batches in flight (~0u when it
    // could not be read), whether the client is at the title screen and whether the menu's level is up.
    Step step(std::uint64_t now, std::uint64_t lost_so_far, std::uint32_t answers_so_far, std::uint32_t in_flight, bool title_screen,
        bool menu_up) noexcept {
        if (!left || over) return Step::wait;
        if (lost_so_far != lost || answers_so_far != answers) lost = lost_so_far, answers = answers_so_far, since = now;
        batches = in_flight;
        if (!asked) {
            if (!title_screen) return Step::wait;
            if (!title_at) title_at = now;
            if (settled(now)) {
                asked = true;
                asked_at = now;
                return Step::menu;
            }
            if (now < *title_at + settle_max_ms) return Step::wait;
            over = true;
            return Step::stuck;
        }
        if (menu_up) over = true;
        else if (!told_slow && now >= asked_at + menu_up_max_ms) {
            told_slow = true;
            return Step::slow;
        }
        return Step::wait;
    }
    bool settled(std::uint64_t now) const noexcept { return now >= since + settle_ms && batches == 0; }
    // The title screen's timer is held from leaving until the menu is asked for, and for good when it
    // never is.
    bool holding() const noexcept { return left && !asked; }

    std::uint64_t left_at{}, asked_at{}, since{}, lost{};
    std::optional<std::uint64_t> title_at; // when the client came to the title screen
    std::uint32_t answers{}, batches{~0u};
    bool left{}, asked{}, told_slow{}, over{};
};
}
