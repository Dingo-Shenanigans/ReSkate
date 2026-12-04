#pragma once

#include <cstdint>
#include <limits>

namespace dingosdk::launcher_gui::detail {

// A released texture may already be referenced by draw data for the frame being assembled.
struct TextureRetirement {
    bool pending{};
    std::uint64_t fence{};

    void release() { pending = true; }
    void submitted(std::uint64_t frame_fence) {
        if (pending && !fence) fence = frame_fence;
    }
    bool complete(std::uint64_t completed) const {
        return fence && completed != std::numeric_limits<std::uint64_t>::max() && completed >= fence;
    }
};

}
