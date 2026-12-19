#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// The sun as the game draws it (reskate.world.sun): where it stands, how bright it is and its colour, changed while the
// world is played, the game's shadows with it. Nothing of the level or of the player's profile is written: the values are
// changed only where the renderer reads them, and the level's own are put back when the plugin lets go.
namespace dingosdk::sun {
struct Change {
    std::optional<std::array<float, 3>> toward; // the direction to the sun, of length 1
    std::optional<float> intensity;
    std::optional<std::array<float, 3>> color;
    bool operator==(const Change&) const = default;
};
struct Now {
    std::array<float, 3> toward{};
    float intensity{};
    std::array<float, 3> color{};
    bool changed{}; // by a plugin
};
// Client thread. The owner's change, held until it is replaced or let go of (none); what is not in it is the level's own.
// One plugin's at a time. Empty, or why not.
std::string set(std::string_view owner, std::optional<Change> change) noexcept;
// Client thread. The level's own sun as last worked out, whether a change is on or not. None until some frames after the
// first time it is asked for (or a change is).
std::optional<Now> level() noexcept;
// Client thread, ReSkate's own tick: the game's working out of its light hooked, once set or level is first called (there
// and not in the call, so putting it in is not counted in a plugin's handler's time).
void tick(std::uintptr_t image_base) noexcept;

// The two angles the game keeps a direction as, in degrees, and back.
struct Angles {
    float height{}, heading{};
};
inline constexpr float degree = 0.017453292519943295f;
inline Angles angles_of(const std::array<float, 3>& toward) noexcept {
    const float flat = std::hypot(toward[0], toward[2]);
    return {std::atan2(toward[1], flat) / degree, flat > 1e-6f ? std::atan2(toward[0], toward[2]) / degree : 0.0f};
}
inline std::array<float, 3> toward_of(const Angles& a) noexcept {
    const float flat = std::cos(a.height * degree);
    return {std::sin(a.heading * degree) * flat, std::sin(a.height * degree), std::cos(a.heading * degree) * flat};
}
}
