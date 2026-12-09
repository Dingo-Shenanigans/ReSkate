#pragma once
#include <cstdint>

// Whether the world's depth's memory was reused after it was finished in a batch (world_shader.cpp): the depth is copied
// after the batch (snapshot_depth), so from such a batch it is not, and the last copy stands. Each list keeps a note; the
// batch's lists are gone through in order as it is submitted. Kept apart from the D3D12 code so it can be tested without a
// GPU (Test/depth_reuse_tests.cpp).
namespace dingosdk::world_shader::detail {
// The D3D12 resource states it reads (d3d12.h's D3D12_RESOURCE_STATES; world_shader.cpp checks they agree).
inline constexpr std::uint32_t state_unordered_access = 0x8, state_depth_write = 0x10, state_pixel_shader_resource = 0x80;
// A depth readable by a pixel shader and not being written: finished.
constexpr bool depth_readable(std::uint32_t state) {
    return (state & state_pixel_shader_resource) && !(state & (state_depth_write | state_unordered_access));
}
// One list's note.
struct ReuseNote {
    bool finished_here{}; // the depth finished on this list
    bool aliased_after{}; // an aliasing barrier that can reach it came on this list after that
    bool aliasing{};      // one came anywhere on this list (for a finish on an earlier list of the batch)
    // A barrier took the depth plane (subresource 0, or all) to `state`: every path that notes the depth's state comes here,
    // the depth already known and one just found (the review of #510: the second did not, and its reuse was missed).
    void moved(std::uint32_t state) {
        if (depth_readable(state)) finished_here = true;
    }
    // An aliasing barrier that can reach the depth (naming it, or naming no resource).
    void aliased() {
        aliasing = true;
        if (finished_here) aliased_after = true;
    }
};
// A batch's lists, in the order they are submitted.
struct BatchReuse {
    bool finished{}; // the depth finished on a list so far
    bool reused{};   // and its memory reused after that: not copied from this batch
    void add(const ReuseNote& n) {
        if ((finished && n.aliasing) || n.aliased_after) reused = true;
        if (n.finished_here) finished = true;
    }
};
} // namespace dingosdk::world_shader::detail
