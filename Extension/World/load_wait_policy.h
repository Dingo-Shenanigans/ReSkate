#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

// How long a black screen waits for the world to load, and for how much of it (load_wait_limit.h).
namespace dingosdk::load_wait_limit {
// The game's qualities: 0 none, 1 low, 2 medium, 3 high.
inline constexpr std::uint32_t none = 0, low = 1, high = 3;
// Seconds in front of the black screen until low is enough, and until textures are not waited for.
inline constexpr float low_is_enough = 10.0f, textures_can_wait = 20.0f;
// And until ground at the spot the skater goes to is enough, whatever else is still to come.
inline constexpr float ground_is_enough = 5.0f;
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
// `grounded`: there is ground at the spot the skater goes to (Destination), so they have something to
// stand on while the rest comes in, a section of the map the game still calls missing included.
constexpr std::uint32_t quality_taken(std::uint32_t asked, float waited, bool stalled, bool only_textures,
                                      bool grounded) noexcept {
    if (stalled || (waited >= textures_can_wait && only_textures) || (waited >= ground_is_enough && grounded)) return none;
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

// Where the skater goes behind the black screen, when that is known: what a session marker's return and
// ReSkate's own teleports say as they start (load_wait_limit.h, going_to). The wait begins within a frame
// or two of that, so what was said longer than `fresh_for` before a wait was for a teleport that never
// came, and the wait is another's, whose spot is not known.
class Destination {
public:
    using Point = std::array<float, 3>;
    static constexpr std::uint64_t fresh_for = 2000; // ms
    void say(const Point& at, std::uint64_t now) noexcept {
        said_ = at;
        said_at_ = now;
    }
    // Once a frame; `over`: the black screen is over, and its spot with it.
    std::optional<Point> step(bool waiting, bool over, std::uint64_t now) noexcept {
        if (said_ && now - said_at_ > fresh_for) said_.reset();
        if (waiting && said_) {
            going_ = said_;
            said_.reset();
        } else if (over) {
            going_.reset();
        }
        return going_;
    }

private:
    std::optional<Point> said_, going_;
    std::uint64_t said_at_{};
};
// The ray that looks for ground at a spot: from above the skater's feet to a drop they would survive.
// Short, so that a roof above the spot or a street far below it is not taken for the ground there.
inline constexpr float ground_above = 1.0f, ground_below = 4.0f;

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
