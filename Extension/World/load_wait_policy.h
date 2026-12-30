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
// And until ground at the spot the skater goes to is enough: with loading at a stand still, and with the
// rest still coming in.
inline constexpr float ground_is_enough = 5.0f, ground_while_loading = 10.0f;
// Waits up to 60 s and waits with no limit use the teleport rules. Longer ones (up to 180 s
// for some maps) use the separate limits for textures and stalled streaming below.
inline constexpr float longest_limit = 60.0f;
constexpr bool shortened(float limit) noexcept { return limit <= longest_limit; }

// A longer wait keeps its limit for the map and its meshes unless streaming stalls (stuck). Textures alone do not hold
// the screen that long: with the video memory full, some never come in, and the screen stayed black over a map that was
// there. `only_textures` as in quality_taken.
inline constexpr float long_textures_can_wait = 30.0f;
constexpr std::uint32_t long_quality_taken(std::uint32_t asked, float waited, bool only_textures) noexcept {
    return only_textures && waited >= long_textures_can_wait ? none : asked;
}

// A frame longer than this is a stall of the game itself, with little loaded meanwhile.
inline constexpr float longest_frame = 1.0f;
constexpr float frame_time(float seconds) noexcept { return seconds > 0.0f ? (std::min)(seconds, longest_frame) : 0.0f; }

// The quality a wait that asks for `asked` takes after `waited` seconds. `stalled`: the world is there
// at low, or as good as that, and loading stands still (StallClock), so waiting on brings nothing and
// the wait ends, whatever the game answers. `only_textures`: the map's sections round the skater
// are in and nothing but textures is short of low (meshes: meshes_there). Until then there may be no
// ground or nothing to see there, and the wait goes on for low, up to the game's own limit.
// `grounded`: there is ground at the spot the skater goes to (Destination), so they have something to
// stand on, a section of the map the game still calls missing included. `still`: the shares loaded stand
// still, whatever the game answers. A teleport that is still loading keeps its wait for as long as any
// other waits for more than low, and no longer: a log says how far a stuck one had got when its limit
// ended it, not whether its shares crept on the way there.
constexpr std::uint32_t quality_taken(std::uint32_t asked, float waited, bool stalled, bool only_textures,
                                      bool grounded, bool still) noexcept {
    if (stalled || (waited >= textures_can_wait && only_textures)) return none;
    if (grounded && waited >= (still ? ground_is_enough : ground_while_loading)) return none;
    if (waited >= low_is_enough) return (std::min)(asked, low);
    return asked;
}

// Whether the meshes are there to be seen: at low or better, or as good as all of them loaded. The game
// can answer none with every one of them in: a wait ran its whole minute with "MeshStreaming (none, 100%
// loaded)" and nothing else but textures behind (a player's log, 2026-12-21). `share` is the share
// loaded, 0 to 1; one that is no number is not all of them.
inline constexpr float all_meshes = 0.995f;
constexpr bool meshes_there(std::uint32_t quality, float share) noexcept { return quality >= low || share >= all_meshes; }
// The same for the textures, which that wait had as "none, 90% loaded". Their provider's own rule for high
// is over 75% (load_wait_limit.h; the share it reads is at texture_share_use, load_waits.h). Why it
// answered none at 90% is not known.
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

// Whether other players who have no skater yet wait for theirs (Multiplayer/Session/skater_hold.h). The game holds the
// picture until the models round the skater are loaded, those of the other players' skaters too. Joining a busy server,
// 34 and 50 of them were made from 2 s after the map was in, and the screen stayed black for 54 and 60 s with half to two
// thirds of the models there, over a map with 19 MB of its own (a player's logs, 2026-12-30). So they are made once the
// picture is back. The wait for it begins a moment after the map is in (up to 4 s in those logs), after the local skater is
// there, so they wait from the start. Nobody waits for good: a wait of the game's has an end, and where none begins, or the
// game's loading screen goes without one, there is nothing to wait for.
class SkaterHold {
public:
    // Seconds a wait may take to begin once the map is in, and those between two waits of one black screen.
    static constexpr float begins_within = 6.0f, over_after = 0.5f;
    // A frame longer than this is the load itself, and says nothing of whether a wait is still to begin.
    static constexpr float longest_step = 0.25f;
    // Once a tick. `in_level`: a map is in; `held`: a wait of the game's holds the picture; `menu`: the game has a menu up,
    // its loading screen among them.
    bool step(bool in_level, bool held, bool menu, float seconds) noexcept {
        const auto frame = seconds > 0.0f ? (std::min)(seconds, longest_step) : 0.0f;
        if (!in_level) {
            *this = {};
            return true;
        }
        if (held) {
            stage_ = Stage::held;
            clock_ = 0.0f;
            return true;
        }
        clock_ += frame;
        if (stage_ == Stage::coming) {
            if (clock_ >= begins_within || (menu_ && !menu)) stage_ = Stage::over;
            menu_ = menu;
        } else if (stage_ == Stage::held && clock_ >= over_after) {
            stage_ = Stage::over;
        }
        return stage_ != Stage::over;
    }

private:
    enum class Stage { coming, held, over };
    Stage stage_{};
    float clock_{};
    bool menu_{};
};

// Where the skater goes behind the black screen, when that is known: what a session marker's return and
// ReSkate's own teleports say as they start (load_wait_limit.h, going_to). The wait begins within a frame
// or two of that, so what was said longer than `fresh_for` before a wait was for a teleport that never
// came, and the wait is another's, whose spot is not known. A teleport waits at most once with each of
// the managers that hold the screen, so when one of them begins a second wait that is another teleport
// too, even within the moment the black screen's count is kept (WaitClock).
class Destination {
public:
    using Point = std::array<float, 3>;
    static constexpr std::uint64_t fresh_for = 2000; // ms
    void say(const Point& at, std::uint64_t now) noexcept {
        said_ = at;
        said_at_ = now;
    }
    // Once a frame. `begun`: a bit for each manager whose wait began in it; `over`: the black screen is
    // over, and its spot with it.
    std::optional<Point> step(std::uint32_t begun, bool waiting, bool over, std::uint64_t now) noexcept {
        if (said_ && now - said_at_ > fresh_for) said_.reset();
        if (waiting && said_) {
            going_ = said_;
            said_.reset();
            seen_ = begun;
        } else if (over || (begun & seen_)) {
            going_.reset();
            seen_ = 0;
        } else {
            seen_ |= begun;
        }
        return going_;
    }

private:
    std::optional<Point> said_, going_;
    std::uint64_t said_at_{};
    std::uint32_t seen_{}; // the managers that have waited for going_
};

// What is known of the ground at that spot, looked for again every `look_every` ms.
enum class Ground { unknown, missing, there };
class GroundWatch {
public:
    static constexpr std::uint64_t look_every = 250; // ms
    // Once a frame with the spot gone to: whether to look for ground there now, and say so with found().
    // What was known of another spot is forgotten.
    bool due(const std::optional<Destination::Point>& spot, std::uint64_t now) noexcept {
        if (spot != spot_) {
            spot_ = spot;
            ground_ = Ground::unknown;
        } else if (now - looked_at_ < look_every) {
            return false;
        }
        looked_at_ = now;
        return spot.has_value();
    }
    void found(bool there) noexcept { ground_ = there ? Ground::there : Ground::missing; }
    Ground ground() const noexcept { return ground_; }

private:
    std::optional<Destination::Point> spot_;
    Ground ground_{};
    std::uint64_t looked_at_{};
};
// The ray that looks for ground at a spot: from above the skater's feet to a drop they would survive.
// Short, so that a roof above the spot or a street far below it is not taken for the ground there. It is
// the camera's ray, so what counts is what the camera stops at: placed objects too, and a car if one is
// at the spot (rigid_bodies.h), but no skater, board or ragdoll (named_actor_categories, park_editor.h).
inline constexpr float ground_above = 1.0f, ground_below = 4.0f;

// Whether loading stands still: the shares loaded, 0 to 1, stay where they are for `still_for`
// seconds. A share also falls when more is asked for, so a move either way is loading.
class StallClock {
public:
    static constexpr float still_for = 3.0f, moved = 0.02f;
    // Once a frame for as long as its caller watches the shares; reset() to begin again.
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
    // The seconds they have stood still.
    float still() const noexcept { return still_; }

private:
    bool begun_{};
    float meshes_{}, textures_{}, still_{};
};

// Whether loading gets no further, though the world is not there at low: the shares have stood still for `needed`
// seconds, and nothing but the meshes and textures they are of is behind (`only_streaming`: the map's sections round
// the skater are in, so there is ground, and every other part is at low). What is missing then is not on its way, and
// the screen stayed black for the game's whole limit over a map that was there: a join stood at "MeshStreaming (none,
// 50% loaded), TextureStreaming (none, 100% loaded)" from 12 s on until the player gave up (a player's log,
// 2026-12-29). It is given longer than a world that is there at low (StallClock's 3 s), since the loading of a slow PC
// can pause, and longer still where the game itself allows for a slow load (a limit over longest_limit). A teleport to
// a spot with no ground yet waits on.
inline constexpr float stuck_for = 10.0f, long_stuck_for = 20.0f;
// The least share of the meshes (`meshes`, 0 to 1) for that. With hardly any of them in there is next to nothing of the map
// to see, and a slow disk, or a PC short of memory, may just not have got to them yet.
inline constexpr float some_meshes = 0.1f;
constexpr bool stuck(float still, float needed, float meshes, bool only_streaming, Ground ground) noexcept {
    return still >= needed && meshes >= some_meshes && only_streaming && ground != Ground::missing;
}

// Whether a black screen has been up long enough for ReSkate's loading screen to go over it (load_wait_limit.h, covered).
// A teleport that is done in a moment shows none.
inline constexpr float cover_after = 2.0f;
constexpr bool wants_cover(float waited) noexcept { return waited >= cover_after; }
}
