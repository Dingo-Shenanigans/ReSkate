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

// Count at most one second of unchanged streaming per update. A long frame by itself is
// not evidence that the streaming providers are stuck.
inline constexpr float longest_frame = 1.0f;
constexpr float frame_time(float seconds) noexcept { return seconds > 0.0f ? (std::min)(seconds, longest_frame) : 0.0f; }

// The share of the textures loaded, 0 to 1. The game's counts can go below zero for a moment and read
// as about 4 billion then, so they are added as floats: as whole numbers the sum would wrap round.
constexpr float texture_share(std::uint32_t wanted, std::uint32_t loaded, std::uint32_t waiting) noexcept {
    const float there = static_cast<float>(loaded), all = there + static_cast<float>(waiting);
    return wanted && all > 0.0f ? there / all : 1.0f;
}

// Whether the models and textures are there to be seen: at low or better, or as good as all of the models and
// most of the textures loaded. The game can answer none with every model in: a wait ran its whole minute with
// "MeshStreaming (none, 100% loaded)" and the textures at "none, 90% loaded" (a player's log, 2026-12-21).
// A share that is no number is neither.
inline constexpr float all_meshes = 0.995f, most_textures = 0.75f;
constexpr bool meshes_there(std::uint32_t quality, float share) noexcept { return quality >= low || share >= all_meshes; }
constexpr bool textures_there(std::uint32_t quality, float share) noexcept { return quality >= low || share > most_textures; }

// Waits up to 60 s and waits with no limit may end once the map has been there at low, and loading has stood
// still, for StallClock::still_for (Fallback::loaded_at_low). A longer limit is the game allowing for a slow load,
// whose pauses say little.
inline constexpr float longest_limit = 60.0f;
constexpr bool shortened(float limit) noexcept { return limit <= longest_limit; }

// A return to a marker or a teleport can tell us where the skater is going a
// frame or two before its wait begins. Keep only the latest request, and use it once.
class Destination {
public:
    using Point = std::array<float, 3>;
    static constexpr std::uint64_t fresh_for = 2000; // ms
    void say(const Point& at, std::uint64_t now) noexcept {
        said_ = at;
        said_at_ = now;
        ++sequence_;
    }
    // Which request is the latest. Read it before looking at the waits: those found
    // then cannot be for a request that comes after, even in the same clock tick.
    std::uint64_t latest() const noexcept { return sequence_; }
    // A request may arrive while the preceding picture is still up. Only a newly
    // started wait can claim it, and only if it was the latest, `request`, before that
    // wait was found. A later one is left for the wait that starts with it.
    std::optional<Point> take(std::uint32_t begun, std::uint64_t request, std::uint64_t now) noexcept {
        if (!begun || request != sequence_) return std::nullopt;
        const auto spot = said_;
        said_.reset();
        return now <= said_at_ + fresh_for ? spot : std::nullopt;
    }

private:
    std::optional<Point> said_;
    std::uint64_t said_at_{}, sequence_{};
};

// The teleport and the picture coming back share one wall-clock deadline, even
// when simulation time is paused. Only a move followed by its picture can share
// time. A new move, replacement wait or new destination starts another trip.
// A picture that was up before the move is not this trip's, and the move's own is
// still to come (load_wait_screen.h).
// The time between the two is counted in frames of a second at most: moving the
// skater can freeze the game for longer than the gap, and it is the same trip.
class WaitClock {
public:
    static constexpr std::uint32_t move = 1, picture = 2; // bits in holders order
    static constexpr std::uint64_t gap_ms = 2000;
    static constexpr std::uint64_t longest_step_ms = 1000;
    // Longer than a freeze: the map went, and the wait that follows is another's.
    static constexpr std::uint64_t gone_ms = 10'000;

    bool step(std::uint32_t active, std::uint32_t begun, std::uint64_t now,
              const std::optional<Destination::Point>& spot = std::nullopt) noexcept {
        const auto frame = (std::min)(now - stepped_, longest_step_ms);
        const bool gone = now - last_ >= gone_ms, next_stage = second_stage(active, begun, now);
        stepped_ = now;
        if (!active) {
            if (tracking() && ((idle_ += frame) >= gap_ms || gone)) *this = {};
            return false;
        }
        const bool fresh = !tracking() || spot || (begun && !next_stage);
        if (fresh) {
            *this = {};
            start_ = now;
            spot_ = spot;
        }
        seen_ |= begun;
        last_ = stepped_ = now;
        idle_ = 0;
        return fresh;
    }
    // Whether the wait that begins is the picture of the move this trip began with.
    bool second_stage(std::uint32_t active, std::uint32_t begun, std::uint64_t now) const noexcept {
        return seen_ == move && begun == picture && (active != begun || now - last_ < gone_ms);
    }
    bool tracking() const noexcept { return seen_ != 0; }
    const std::optional<Destination::Point>& spot() const noexcept { return spot_; }
    float elapsed(std::uint64_t now) const noexcept {
        return tracking() ? static_cast<float>(now - start_) / 1000.0f : 0.0f;
    }
    // A long frame can cross several thresholds. Print just the current state.
    bool report_due() noexcept {
        const auto ms = last_ - start_;
        if (ms < next_report_) return false;
        next_report_ = (ms / 10'000 + 1) * 10'000;
        return true;
    }

private:
    std::optional<Destination::Point> spot_;
    std::uint32_t seen_{}; // the waits that began on this trip
    std::uint64_t start_{}, last_{}, next_report_{5000};
    std::uint64_t stepped_{}, idle_{}; // the last step, waiting or not, and the time since one that was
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
// A trip has two: one for the shares alone, and one that runs only while the map is there
// at low. The shares can stand still while the map's sections are still to come, and the
// last of them asks for more a moment after it is in.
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

// `still`: the shares have stood still for their time. `settled`: they have since the map was there at low, that is
// since its sections were in and nothing but models and textures was short of high, those there at low or as good as
// that (meshes_there, textures_there). Nothing more is on its way then, ground included, and the wait ends whatever
// the destination. Textures often stop short of the high that a marker or the replay editor asks for.
// While anything of that is missing, a failed ground check is never overridden. Without a known destination the
// map must have its sections, at least a tenth of the models and every provider except models and textures at
// low. Otherwise a slow load could end over a void.
enum class Fallback { none_needed, loaded_at_low, grounded_teleport, screen_limit };
inline constexpr float teleport_after = 5.0f, screen_limit = 30.0f, some_meshes = 0.1f;
constexpr bool map_loaded(std::uint32_t sections, float meshes) noexcept {
    return sections == high && meshes >= some_meshes && meshes <= 1.0f;
}
constexpr Fallback fallback(float elapsed, Ground ground, bool still, bool ready, bool settled = false) noexcept {
    if (settled) return Fallback::loaded_at_low;
    if (ground == Ground::missing) return Fallback::none_needed;
    if (elapsed >= screen_limit && (ground == Ground::there || ready)) return Fallback::screen_limit;
    if (elapsed >= teleport_after && ground == Ground::there && still) return Fallback::grounded_teleport;
    return Fallback::none_needed;
}

// Whether a black screen has been up long enough for ReSkate's loading screen to go over it (load_wait_limit.h, covered).
// A teleport that is done in a moment shows none.
inline constexpr float cover_after = 2.0f;
constexpr bool wants_cover(float waited) noexcept { return waited >= cover_after; }
}
