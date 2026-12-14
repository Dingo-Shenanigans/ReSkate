#include "Extension/UI/Overlay/allocator_rings.h"

#include <cstdio>
#include <set>
#include <thread>
#include <vector>

// Our lists' allocators in rings (allocator_rings.h): the shader's ring is its own, so the copies using all of theirs
// never leave the shader's draw without one, and the copies' ring is large enough not to run out while a few frames
// are queued.
namespace {
using namespace dingosdk::world_shader::detail;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

// Frames as the game's queue runs them with `queued` frames waiting on the GPU: before a frame the GPU has finished every
// frame up to the one `queued` before the last (0: the last one is done). Each frame the copies are made `copies` times
// (with an upscaler the scene's stencil up to three times and the world's depth up to twice), then the shader draws once.
// Each list is fenced with the next value. How many shader draws and copies went without an allocator.
struct Missed {
    int shader = 0, copies = 0;
};
template <std::size_t S, std::size_t C>
Missed run(int queued, int copies, AllocatorRing<S>& shader_ring, AllocatorRing<C>& copy_ring, int frames = 200) {
    Missed missed;
    std::uint64_t value = 0;
    std::vector<std::uint64_t> frame_end;
    for (int f = 0; f < frames; ++f) {
        const int done = f - queued - 1;
        const std::uint64_t completed = done >= 0 ? frame_end[static_cast<std::size_t>(done)] : 0;
        for (int copy = 0; copy < copies; ++copy) {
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
        // The backend calls Reset synchronously, before returning our list.
        int ours{}, game{};
        int resets{}, game_resets{};
        const auto reset = [&](const int* allocator) {
            ++resets;
            if (!CreatingList::owns(allocator)) ++game_resets;
        };
        const auto create = [&](bool succeeds) {
            const CreatingList creating(&ours);
            reset(&ours);
            return succeeds;
        };
        expect(create(true) && resets == 1 && game_resets == 0, "the first Reset goes straight to the backend once");
        reset(&game);
        expect(resets == 2 && game_resets == 1, "game Reset still tracked after creation");
        expect(!create(false) && !CreatingList::owns(&ours), "failed creation also restores Reset tracking");
        {
            const CreatingList creating(&ours);
            expect(!CreatingList::owns(&game), "another allocator on this thread is not ours");
            bool other_thread{};
            std::thread worker([&] { other_thread = CreatingList::owns(&ours); });
            worker.join();
            expect(!other_thread, "the guard is local to the creating thread");
            {
                const CreatingList nested(&game);
                expect(CreatingList::owns(&game), "the nested creation uses its own allocator");
            }
            expect(CreatingList::owns(&ours), "returning from nested creation restores the outer guard");
        }
        expect(!CreatingList::owns(&ours) && !CreatingList::owns(nullptr), "no allocator is guarded after creation");
    }
    {
        // Taken in turn, each free again once the GPU is past its fence.
        AllocatorRing<16> ring;
        expect(ring.next_free(0) && ring.peek() == 0, "a ring never used is free, from its first");
        const auto a = ring.take();
        ring.fenced(a, 5);
        expect(a == 0 && ring.last() == 0 && ring.peek() == 1, "the first taken is 0, and the ring moves on");
        for (int k = 1; k < 16; ++k) ring.fenced(ring.take(), 5 + static_cast<std::uint64_t>(k));
        expect(ring.peek() == 0 && ring.last() == 15, "round again after sixteen");
        expect(!ring.next_free(4), "not free while the GPU is short of its fence");
        expect(ring.next_free(5), "free once the GPU is past it");
        ring.clear();
        expect(ring.peek() == 0 && ring.next_free(0), "cleared: as new");
    }
    {
        // The shader's own ring: with up to fifteen frames queued it always gets its allocator, the copies (five a frame,
        // the most seen) using all of theirs.
        for (int queued = 0; queued <= 15; ++queued) {
            AllocatorRing<shader_allocators> shader_ring;
            AllocatorRing<copy_allocators> copy_ring;
            const auto missed = run(queued, 5, shader_ring, copy_ring);
            if (missed.shader != 0) std::printf("  %d frames queued: the shader missed %d frames\n", queued, missed.shader);
            expect(missed.shader == 0, "the shader never goes without an allocator while the copies have their own ring");
        }
    }
    {
        // The copies' ring: with up to five frames queued not one copy goes without, at five copies a frame; past that,
        // some do (the last copy then stands), never the shader.
        for (int queued = 0; queued <= 5; ++queued) {
            AllocatorRing<shader_allocators> shader_ring;
            AllocatorRing<copy_allocators> copy_ring;
            const auto missed = run(queued, 5, shader_ring, copy_ring);
            if (missed.copies != 0) std::printf("  %d frames queued: %d copies went without\n", queued, missed.copies);
            expect(missed.copies == 0, "no copy goes without an allocator while five frames or fewer are queued");
        }
        AllocatorRing<shader_allocators> shader_ring;
        AllocatorRing<copy_allocators> copy_ring;
        const auto missed = run(6, 5, shader_ring, copy_ring);
        expect(missed.copies > 0 && missed.shader == 0, "six frames queued: copies go without, the shader does not");
    }
    {
        // One ring of sixteen for all of them, as before: with two frames queued the shader went without on many frames.
        AllocatorRing<16> shared;
        const auto missed = run(2, 5, shared, shared);
        std::printf("  one shared ring, two frames queued: the shader missed %d of 200 frames\n", missed.shader);
        expect(missed.shader > 50, "one shared ring: the copies leave the shader none on many frames (the blinking this fixes)");
    }
    {
        // The views: a copy, a shader draw and a draw inside the game's list never share a part of the heap, and none is
        // past it.
        std::set<std::size_t> parts;
        for (std::size_t at = 0; at < shader_allocators; ++at) parts.insert(shader_views_part(at));
        for (std::size_t slot = 0; slot < inside_draws; ++slot) parts.insert(inside_views_part(slot));
        for (std::size_t at = 0; at < copy_allocators; ++at) parts.insert(copy_views_part(at));
        expect(parts.size() == views_parts && *parts.rbegin() == views_parts - 1, "every list its own part, none past the heap's");
    }
    if (failures == 0) std::printf("allocator rings: all passed\n");
    return failures == 0 ? 0 : 1;
}
