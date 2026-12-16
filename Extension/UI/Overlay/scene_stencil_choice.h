#pragma once

#include <cstdint>

namespace dingosdk::world_shader::detail {
enum class SceneDecision { keep, drop, take };
inline constexpr unsigned stencil_grace_frames = 24;

// Finishing the depth plane identifies the scene but says nothing about the age of
// its stencil. Only a submitted stencil copy refreshes the mask the shaders see.
enum class StencilSource { none, world, scene };
struct StencilCopy {
    StencilSource source{};
    std::uint64_t frame{};

    StencilSource at(std::uint64_t now) const {
        return now >= frame && now - frame < stencil_grace_frames ? source : StencilSource::none;
    }
    bool use_world(std::uint64_t now) const {
        return at(now) != StencilSource::scene;
    }
    bool scene_this_frame(std::uint64_t now) const {
        return source == StencilSource::scene && frame == now;
    }
};

// Compare resource identities without owning the textures. A recycled address or
// another 960x540 depth must not inherit a confirmed scene's short warm-up.
template <class Texture>
struct SceneStencilChoice {
    void rest() {
        pending = {};
        run = 0;
    }

    SceneDecision choose(const Texture& selected, const Texture& candidate, std::uint64_t frame,
                         bool copied, std::uint32_t width, std::uint32_t height) {
        if (width != output_width || height != output_height) {
            rest();
            confirmed = {};
            misses = 0;
            output_width = width;
            output_height = height;
        }
        // Keep watching this texture even if only its depth finished. StencilCopy
        // independently lets the world supply the mask until its stencil returns.
        if (selected && candidate == selected) {
            rest();
            misses = 0;
            return SceneDecision::keep;
        }
        const bool returning = !selected && candidate && candidate == confirmed;
        if (candidate) {
            if (candidate == pending && frame == last + 1) {
                ++run;
            } else {
                pending = candidate;
                run = 1;
            }
            last = frame;
            // A different texture always needs a full run, even at the same resolution.
            if (run >= (returning ? 3u : 120u)) {
                confirmed = candidate;
                misses = 0;
                rest();
                return SceneDecision::take;
            }
        } else {
            rest();
        }
        // Seeing the confirmed texture ends its absence immediately. The
        // three-frame run only controls selection, never the age of the mask.
        if (returning || (selected && copied)) {
            misses = 0;
        } else if ((selected || confirmed) && ++misses >= stencil_grace_frames) {
            misses = 0;
            confirmed = {};
            // A replacement keeps its progress but cannot win on the drop frame.
            if (selected) return SceneDecision::drop;
        }
        return SceneDecision::keep;
    }

private:
    Texture confirmed{}, pending{};
    std::uint64_t last{};
    std::uint32_t output_width{}, output_height{};
    unsigned run{}, misses{};
};
} // namespace dingosdk::world_shader::detail
