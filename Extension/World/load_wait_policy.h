#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// How long a black screen waits for the world to load, and for how much of it (load_wait_limit.h).
namespace dingosdk::load_wait_limit {
// The game's qualities: 0 none, 1 low, 2 medium, 3 high.
inline constexpr std::uint32_t none = 0, low = 1, high = 3;
// Seconds in front of the black screen until low is enough, and until textures are not waited for.
inline constexpr float low_is_enough = 10.0f, textures_can_wait = 20.0f;
// The longest limit, in seconds, of a wait that is shortened. The game gives more to what it knows to
// be slow, such as the load of a map that asks for 180 s; those keep all of it. A wait with no limit
// (0 or less) is shortened too: nothing else would end it.
inline constexpr float longest_limit = 60.0f;
constexpr bool shortened(float limit) noexcept { return limit <= longest_limit; }

// A frame longer than this is a stall of the game itself, with little loaded meanwhile.
inline constexpr float longest_frame = 1.0f;
constexpr float frame_time(float seconds) noexcept { return seconds > 0.0f ? (std::min)(seconds, longest_frame) : 0.0f; }

// The quality a wait that asks for `asked` takes after `waited` seconds. `stalled`: the world is there
// at low, or as good as that, and loading stands still (StallClock), so waiting on brings nothing and
// the wait ends, whatever the game answers. `only_textures`: the map's sections round the skater
// are in and nothing but textures is short of low (meshes: meshes_there). Until then there may be no
// ground or nothing to see there, and the wait goes on for low, up to the game's own limit.
constexpr std::uint32_t quality_taken(std::uint32_t asked, float waited, bool stalled, bool only_textures) noexcept {
    if (stalled || (waited >= textures_can_wait && only_textures)) return none;
    if (waited >= low_is_enough) return (std::min)(asked, low);
    return asked;
}

// Whether the meshes are there to be seen: at low or better, or as good as all of them loaded. The game
// can answer none with every one of them in: a wait ran its whole minute with "MeshStreaming (none, 100%
// loaded)" and nothing else but textures behind (a player's log, 2026-12-21). `share` is the share
// loaded, 0 to 1; one that is no number is not all of them.
inline constexpr float all_meshes = 0.995f;
constexpr bool meshes_there(std::uint32_t quality, float share) noexcept { return quality >= low || share >= all_meshes; }
// The same for the textures, which that wait had as "none, 90% loaded": over 75% is what the game calls high.
inline constexpr float most_textures = 0.75f;
constexpr bool textures_there(std::uint32_t quality, float share) noexcept { return quality >= low || share > most_textures; }

// The share of the textures loaded, 0 to 1. The game's counts can go below zero for a moment and read
// as about 4 billion then, so they are added as floats: as whole numbers the sum would wrap round.
constexpr float texture_share(std::uint32_t wanted, std::uint32_t loaded, std::uint32_t waiting) noexcept {
    const float there = static_cast<float>(loaded), all = there + static_cast<float>(waiting);
    return wanted && all > 0.0f ? there / all : 1.0f;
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
    // Once a frame while the world is at low or as good as that; reset() otherwise.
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
