#pragma once

#include <charconv>
#include <cmath>
#include <optional>
#include <string>

// Mesh.GlobalLodScale, which the graphics quality sets (1 to 1.5) and multiplies the distances a mesh changes to a coarser
// level of detail at. It is lowered to about 1 while a custom map's meshes do not fit the pool there is for them, so coarser
// levels take over sooner and less of the map has to be in the pool at once (client_tick.cpp, lod_scale). The game's value
// is put back for the next map that fits.
namespace dingosdk::mesh_detail {
// Not 1 itself, which a graphics quality has as its own: one that was chosen while ours was set could not be told from ours,
// and the next map put back the value of the quality before it.
inline constexpr float lowered = 1.001F;
inline constexpr char lowered_text[] = "1.001";
// Named settings use to_chars, with a decimal point whatever the game's numeric locale.
inline float value_of(const std::string& text) {
    float value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(value) ? value : 0.0F;
}

// Reading and setting it can fail and work the next time (named_settings.cpp). So what the map needs is kept apart from what
// the game has, and the game's value until the game has it back; apply() is called again every now and then.
struct Detail {
    bool coarser{};                    // what the map needs
    std::optional<std::string> own;    // the game's value, while ours is set or may be
    bool ours{};                       // ours is known to be set

    enum class Did { nothing, lowered, restored, failed };
    struct Result { Did did{}; std::string value; };   // the game's value goes with it, for the log

    // `get` gives the setting as it is, if it can be read; `set` says whether the game has the value now.
    template <class Get, class Set> Result apply(Get&& get, Set&& set) {
        if (!coarser && !own) return {};
        const std::optional<std::string> now = get();
        const float value = now ? value_of(*now) : 0.0F;
        if (value <= 0.0F) return {Did::failed, own.value_or(std::string())};
        if (coarser) {
            // The graphics quality's own value when it is not ours: what to put back, also when it was set again since.
            if (value > lowered) {
                const bool before = ours;
                own = now;   // (first: a try that is said to have failed may have changed it)
                ours = set(std::string(lowered_text));
                return {!ours ? Did::failed : before ? Did::nothing : Did::lowered, *own};
            }
            if (value < lowered) {   // as coarse as ours by itself, or coarser
                own.reset();
                ours = false;
            } else if (own && !ours) {
                ours = true;
                return {Did::lowered, *own};
            }
            return {};
        }
        if (value != lowered) {   // the game has a value of its own again, or never had ours
            const bool before = ours;
            own.reset();
            ours = false;
            return {before ? Did::restored : Did::nothing, *now};
        }
        if (!set(*own)) return {Did::failed, *own};
        Result result{Did::restored, *own};
        own.reset();
        ours = false;
        return result;
    }
};
} // namespace dingosdk::mesh_detail
