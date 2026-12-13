#pragma once
#include <cstdint>
#include <initializer_list>
#include <vector>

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

// A list can be recorded before its scene is selected. Keep the last stencil state and
// the order of finishes and aliases for each possible scene. Texture holds the resource
// alive until submission so an address cannot be reused for another texture.
template <class Texture>
struct SceneNote {
    struct Plane {
        Texture texture;
        ReuseNote reuse{};
        std::uint32_t state{};
        bool known{}, split{};
    };
    std::vector<Plane> planes;
    bool unnamed{}, incomplete{};

    // Either endpoint can be the scene at submission. An unnamed endpoint reaches
    // earlier lists as well as every plane already finished on this list.
    template <class Resource, class StencilPlane>
    void aliased(Resource* before, Resource* after, StencilPlane stencil_plane) {
        if (!before || !after) {
            unnamed = true;
            for (auto& plane : planes) plane.reuse.aliased();
            return;
        }
        for (auto* endpoint : {before, after}) {
            if (!stencil_plane(endpoint)) continue;
            if (auto* plane = record(endpoint)) plane->reuse.aliased();
        }
    }

    void transition(const Texture& texture, std::uint32_t stencil_plane, std::uint32_t subresource,
                    std::uint32_t next, bool split) {
        const bool stencil = subresource == all_subresources || subresource == stencil_plane;
        if (!stencil_plane || (!stencil && !split)) return;
        auto* plane = record(texture);
        if (!plane) return;
        if (split) plane->split = true;
        if (stencil) {
            plane->known = true;
            plane->state = next;
            plane->reuse.moved(next);
        }
    }
    static constexpr std::uint32_t all_subresources = ~std::uint32_t{0};

private:
    Plane* record(const Texture& texture) noexcept {
        for (auto& plane : planes)
            if (plane.texture == texture) return &plane;
        try {
            planes.push_back({texture});
            return &planes.back();
        } catch (...) {
            // Skip a copy with missing history, but still track the world's depth and colour.
            incomplete = true;
            return nullptr;
        }
    }
};

struct SceneBatch {
    BatchReuse reuse;
    std::uint32_t state{};
    bool known{}, unsafe{};

    template <class Texture>
    void add(const SceneNote<Texture>& note, const Texture& selected) {
        if (!selected) return;
        if (note.incomplete) unsafe = true;
        if (note.unnamed && reuse.finished) reuse.reused = true;
        for (const auto& plane : note.planes) {
            if (plane.texture != selected) continue;
            reuse.add(plane.reuse);
            if (plane.split) unsafe = true;
            if (plane.known) {
                state = plane.state;
                known = true;
            }
            break;
        }
    }
    bool readable() const {
        return reuse.finished && !reuse.reused && !unsafe && known && depth_readable(state);
    }
};
} // namespace dingosdk::world_shader::detail
