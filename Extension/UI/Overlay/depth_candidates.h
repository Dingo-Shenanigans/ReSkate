#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dingosdk::world_shader::detail {
// The depths of the world's own size seen while another is the world's: which of them takes its place once it is gone. Each
// is counted by itself: without an upscaler the game finishes two or more of that size in a frame, and with one remembered
// alone they kept putting each other's count back, so that none took over for the 300 presents a smaller one waits.
// Textures are told by their address alone, never read.
class DepthCandidates {
public:
    static constexpr unsigned enough = 3;       // seen in this many frames
    static constexpr std::uint64_t gap = 2;     // each no further from the one before (two that take turns are each in every other)
    static constexpr unsigned missed_least = 2; // and the world's own not seen for this many presents

    // One finished in `frame`, with the world's not seen for `missed` presents. True when it is to be the world's.
    bool seen(const void* texture, std::uint64_t frame, unsigned missed) {
        if (!texture) return false;
        One* one = nullptr;
        for (auto& each : all_)
            if (each.texture == texture) one = &each;
        if (!one) {
            // (The one not seen for longest makes room.)
            one = &all_[0];
            for (auto& each : all_)
                if (!each.texture || (one->texture && each.frame < one->frame)) one = &each;
            *one = {texture, frame, 1};
        } else if (one->frame != frame) {
            one->run = frame > one->frame && frame - one->frame <= gap ? one->run + 1 : 1;
            one->frame = frame;
        }
        return missed >= missed_least && one->run >= enough;
    }
    void clear() { all_ = {}; }

private:
    struct One {
        const void* texture{};
        std::uint64_t frame{};
        unsigned run{};
    };
    std::array<One, 6> all_{};
};
}
