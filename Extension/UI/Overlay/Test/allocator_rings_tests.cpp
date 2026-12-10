#include "Extension/UI/Overlay/allocator_rings.h"

#include <cstdio>
#include <set>
#include <vector>

// Our lists' allocators in rings (allocator_rings.h): the shader's ring is its own, so the copies using all of theirs
// never leave the shader's draw without one.
namespace {
using Ring = dingosdk::world_shader::detail::AllocatorRing<16>;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

// Frames as the game's queue runs them with the GPU `lag` frames behind: each frame the scene's stencil is copied three
// times and the world's depth twice (the most seen with an upscaler), then the shader draws once. A list is fenced with the
// next value; before a frame the GPU has finished the frames up to `lag` before it. How many frames the shader missed.
struct Missed {
    int shader = 0, copies = 0;
};
Missed run(int lag, Ring& shader_ring, Ring& copy_ring, int frames = 200) {
    Missed missed;
    std::uint64_t value = 0;
    std::vector<std::uint64_t> frame_end;
    for (int f = 0; f < frames; ++f) {
        const std::uint64_t completed = f - lag >= 0 ? frame_end[static_cast<std::size_t>(f - lag)] : 0;
        for (int copy = 0; copy < 5; ++copy) {
            if (!copy_ring.next_free(completed)) {
                ++missed.copies;
                continue;
            }
            copy_ring.fenced(copy_ring.take(), ++value);
        }
        if (shader_ring.next_free(completed)) shader_ring.fenced(shader_ring.take(), ++value);
        else ++missed.shader;
        frame_end.push_back(value);
    }
    return missed;
}
} // namespace

int main() {
    {
        // Taken in turn, each free again once the GPU is past its fence.
        Ring ring;
        expect(ring.next_free(0), "a ring never used is free");
        const auto a = ring.take();
        ring.fenced(a, 5);
        expect(a == 0 && ring.last() == 0 && ring.next == 1, "the first taken is 0, and the ring moves on");
        for (int k = 1; k < 16; ++k) ring.fenced(ring.take(), 5 + static_cast<std::uint64_t>(k));
        expect(ring.next == 0 && ring.last() == 15, "round again after sixteen");
        expect(!ring.next_free(4), "not free while the GPU is short of its fence");
        expect(ring.next_free(5), "free once the GPU is past it");
        ring.clear();
        expect(ring.next == 0 && ring.next_free(0), "cleared: as new");
    }
    {
        // Two rings: with the GPU up to sixteen frames behind the shader always gets its allocator, the copies using all of
        // theirs (from five frames behind, sixteen copies' worth, some go without, leaving the last copy standing).
        for (int lag = 1; lag <= 16; ++lag) {
            Ring shader_ring, copy_ring;
            const auto missed = run(lag, shader_ring, copy_ring);
            if (missed.shader != 0) std::printf("  lag %d: the shader missed %d frames\n", lag, missed.shader);
            expect(missed.shader == 0, "the shader never goes without an allocator while the copies have their own ring");
        }
        Ring shader_ring, copy_ring;
        expect(run(5, shader_ring, copy_ring).copies > 0, "five frames behind, copies go without: their ring is used up, not the shader's");
    }
    {
        // One ring for all of them, as before: the GPU three frames behind and the shader went without on about every other frame.
        Ring shared;
        const auto missed = run(3, shared, shared);
        std::printf("  one shared ring, three frames behind: the shader missed %d of 200 frames\n", missed.shader);
        expect(missed.shader > 50, "one shared ring: the copies leave the shader none on many frames (the blinking this fixes)");
    }
    {
        // The views: a copy, a shader draw and a draw inside the game's list never share a part of the heap.
        std::set<std::size_t> parts;
        for (std::size_t at = 0; at < 16; ++at) parts.insert(dingosdk::world_shader::detail::shader_views_part(at));
        for (std::size_t slot = 0; slot < 4; ++slot) parts.insert(dingosdk::world_shader::detail::inside_views_part(16, slot));
        for (std::size_t at = 0; at < 16; ++at) parts.insert(dingosdk::world_shader::detail::copy_views_part(16, 4, at));
        expect(parts.size() == 36 && *parts.rbegin() == 35, "36 parts, each its own, none past the heap's");
    }
    if (failures == 0) std::printf("allocator rings: all passed\n");
    return failures == 0 ? 0 : 1;
}
