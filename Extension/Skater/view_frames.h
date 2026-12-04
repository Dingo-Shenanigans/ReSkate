#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// The renderer's main views by the frame they were set up for (xray_render.cpp, observe_view): every main view the
// renderer sets up gets the next frame number, and the ones that are sound are kept here under it. A depth the world
// shader copies is matched to its own frame's view by that number, not by how recently a view was seen: at 60 frames a
// second a view two frames old was still young enough to pass for a fresh depth's (the review, 2026-12-04). A frame whose
// view was not kept (not sound, or not this client's camera) has none: the shader then falls back. Kept apart from the
// game so it can be tested (Extension/UI/Overlay/Test/picture_camera_tests.cpp).
namespace dingosdk::xray::detail {
template <typename View, std::size_t N> struct ViewFrames {
    struct Entry {
        std::uint64_t frame{}; // 0: empty
        View view{};
    };
    std::array<Entry, N> entries{};

    void keep(std::uint64_t frame, const View& view) {
        if (frame != 0) entries[frame % N] = {frame, view};
    }
    // That very frame's view, if it was kept and not yet replaced by one N frames later.
    std::optional<View> of(std::uint64_t frame) const {
        if (frame == 0) return std::nullopt;
        const auto& entry = entries[frame % N];
        if (entry.frame != frame) return std::nullopt;
        return entry.view;
    }
};
} // namespace dingosdk::xray::detail
