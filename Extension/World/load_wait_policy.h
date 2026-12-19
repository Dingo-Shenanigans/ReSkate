#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// How long a black screen waits for the world to load, and for how much of it (load_wait_limit.h).
namespace dingosdk::load_wait_limit {
// The game's qualities: 0 none, 1 low, 2 medium, 3 high.
inline constexpr std::uint32_t none = 0, low = 1, high = 3;
// Seconds in front of the black screen until low is enough, and until the map's sections alone are.
inline constexpr float low_is_enough = 10.0f, sections_are_enough = 20.0f;

// A frame longer than this is a stall of the game itself, with little loaded meanwhile.
inline constexpr float longest_frame = 1.0f;
constexpr float frame_time(float seconds) noexcept { return seconds > 0.0f ? (std::min)(seconds, longest_frame) : 0.0f; }

// The quality a wait that asks for `asked` takes after `waited` seconds. `stalled`: loading stands
// still (StallClock), so low is enough at once. `sections`: how far the map's sections round the
// skater are. Until they are in there may be no ground there, and the wait goes on for low, up to the
// game's own limit.
constexpr std::uint32_t quality_taken(std::uint32_t asked, float waited, bool stalled, std::uint32_t sections) noexcept {
    if (waited >= sections_are_enough && sections >= high) return none;
    if (stalled || waited >= low_is_enough) return (std::min)(asked, low);
    return asked;
}

// The seconds one black screen has waited. A teleport can wait twice, before the skater is moved and
// before the picture comes back, so a wait that follows another within `gap` goes on from its count.
class WaitClock {
public:
    static constexpr float gap = 2.0f;
    // Once a frame; the count so far.
    float step(bool waiting, float seconds) noexcept {
        const auto frame = frame_time(seconds);
        if (waiting) {
            idle_ = 0.0f;
            waited_ += frame;
        } else if (waited_ > 0.0f && (idle_ += frame) >= gap) {
            waited_ = idle_ = 0.0f;
        }
        return waited_;
    }

private:
    float waited_{}, idle_{};
};

// Whether loading stands still: the shares loaded, 0 to 1, stay where they are for `still_for`
// seconds. A share also falls when more is asked for, so a move either way is loading.
class StallClock {
public:
    static constexpr float still_for = 3.0f, moved = 0.02f;
    // Once a frame while the world is at low or better; reset() otherwise.
    bool step(float meshes, float textures, float seconds) noexcept {
        // Written so that a share that is no number counts as a move.
        if (!begun_ || !(std::abs(meshes - meshes_) <= moved && std::abs(textures - textures_) <= moved)) {
            begun_ = true;
            meshes_ = meshes;
            textures_ = textures;
            still_ = 0.0f;
        } else {
            still_ += frame_time(seconds);
        }
        return still_ >= still_for;
    }
    void reset() noexcept { *this = {}; }

private:
    bool begun_{};
    float meshes_{}, textures_{}, still_{};
};
}
