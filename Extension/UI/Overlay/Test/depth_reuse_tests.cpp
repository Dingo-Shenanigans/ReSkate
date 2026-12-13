#include "Extension/UI/Overlay/depth_reuse.h"
#include "Extension/UI/Overlay/scene_stencil_choice.h"

#include <cstdio>
#include <initializer_list>

// The world's depth not copied from a batch that reused its memory after finishing it (depth_reuse.h). Every path that notes
// the depth's state calls ReuseNote::moved: the depth already known, and one just found and taken as the world's; the review
// of #510 found the second did not, so a reuse after it was missed, on the same list and on a later one.
namespace {
using dingosdk::world_shader::detail::BatchReuse;
using dingosdk::world_shader::detail::ReuseNote;
namespace d = dingosdk::world_shader::detail;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
constexpr std::uint32_t readable = d::state_pixel_shader_resource; // (finished: read by a pixel shader)
constexpr std::uint32_t written = d::state_depth_write;
bool reused(std::initializer_list<ReuseNote> lists) {
    BatchReuse batch;
    for (const auto& n : lists) batch.add(n);
    return batch.reused;
}
} // namespace

int main() {
    {
        int a{}, b{};
        using Note = d::SceneNote<int*>;
        Note read, write, split, barrier, before, after;
        read.select(&a);
        read.moved(readable);
        write.select(&a);
        write.moved(written);
        split.select(&a);
        split.unsafe = true;
        barrier.alias_any();
        before = barrier;
        before.select(&a);
        before.moved(readable);
        after = read;
        after.alias_any();
        const auto copy = [](int* selected, std::initializer_list<Note> lists) {
            d::SceneBatch batch;
            for (const auto& note : lists) batch.add(note, selected);
            return batch.readable();
        };
        expect(!copy(&a, {read, barrier}), "unnamed reuse recorded without a selection blocks a later submission");
        barrier = {};
        barrier.select(&b);
        barrier.alias_any();
        expect(!copy(&a, {read, barrier}), "unnamed reuse under B still follows A's finish");
        expect(copy(&a, {barrier, read}), "reuse before the finish is harmless");
        barrier = {};
        barrier.select(&a);
        barrier.alias_any();
        expect(!copy(&a, {read, barrier}), "reuse under the current selection blocks the copy");
        expect(copy(&a, {before}) && !copy(&a, {after}), "same-list barrier order matters");
        expect(!copy(&a, {read, write}), "a queued write to reselected A is still the final state");
        expect(copy(&a, {write, read}), "a later finish makes A readable again");
        expect(!copy(&a, {read, split}), "a queued split on reselected A is unsafe");
        expect(!copy(&b, {read}), "an old read from A cannot authorise B");
        Note other;
        other.select(&b);
        other.moved(readable);
        expect(copy(&b, {other, write, split}), "writes and splits on A do not change B");
        write.select(&b);
        expect(!copy(&b, {other, write}), "skip an ambiguous list spanning two selections");
    }
    {
        using Decision = d::SceneDecision;
        d::SceneStencilChoice<int*> choice;
        int a{}, b{};
        std::uint64_t frame{};
        // A and B represent distinct 960x540 textures at the same output size.
        const auto step = [&](int* selected, int* candidate, bool copied = false, unsigned width = 1920) {
            return choice.choose(selected, candidate, ++frame, copied, width, 1080);
        };
        for (int i = 1; i < 120; ++i)
            expect(step(nullptr, &a) == Decision::keep, "confirm a new texture for 120 frames");
        expect(step(nullptr, &a) == Decision::take, "take the confirmed texture");
        const auto confirmed = choice;
        for (int i = 0; i < 30; ++i)
            expect(step(&a, nullptr, true) == Decision::keep, "a copy counts even after the world finishes");
        for (int i = 1; i < 120; ++i)
            expect(step(&a, &b, true) == Decision::keep, "do not fast-switch away from a working A");
        expect(step(&a, &b, true) == Decision::take, "only a full run can supersede a working texture");
        choice = confirmed;
        for (int i = 1; i <= 24; ++i)
            expect(step(&a, i % 12 ? nullptr : &b) == (i == 24 ? Decision::drop : Decision::keep),
                   "intermittent B cannot extend A's life or win on miss 24");
        for (int i = 0; i < 3; ++i)
            expect(step(nullptr, &a) == Decision::keep, "native resolution expires the fast path");
        choice = confirmed;
        for (int i = 1; i <= 24; ++i)
            expect(step(&a, nullptr) == (i == 24 ? Decision::drop : Decision::keep), "drop after 24 empty frames");
        for (int i = 0; i < 3; ++i)
            expect(step(nullptr, &b) == Decision::keep, "a stray depth cannot take over at native resolution");
        choice = confirmed;
        for (int i = 1; i <= 120; ++i) {
            const auto wanted = i == 24 ? Decision::drop : i == 120 ? Decision::take : Decision::keep;
            expect(step(i <= 24 ? &a : nullptr, &b) == wanted, "replacement keeps its progress through the drop");
        }
        choice = confirmed;
        choice.rest();
        for (int i = 0; i < 3; ++i)
            expect(step(nullptr, &b) == Decision::keep, "same size after a rest is insufficient");
        expect(step(nullptr, &a) == Decision::keep, "one frame after a rest");
        ++frame;
        expect(step(nullptr, &a) == Decision::keep && step(nullptr, &a) == Decision::keep,
               "a gap restarts confirmation");
        expect(step(nullptr, &a) == Decision::take, "three consecutive frames reacquire the same texture");
        choice.rest();
        for (int i = 0; i < 3; ++i)
            expect(step(nullptr, &a, false, 2560) == Decision::keep, "changed output requires full confirmation");
    }
    {
        // A depth just found, finished and then its memory reused on the same list: not copied.
        ReuseNote list;
        list.moved(readable); // (on_barrier's new-buffer path)
        list.aliased();
        expect(reused({list}), "a new depth reused after it finished, on the same list, is not copied");
    }
    {
        // Finished on one list, its memory reused on a later list of the batch: not copied.
        ReuseNote first, later;
        first.moved(readable);
        later.aliased();
        expect(reused({first, later}), "a new depth reused on a later list of the batch is not copied");
    }
    {
        // The same with the depth already known (the path that was right): not copied either way.
        ReuseNote list, first, later;
        list.moved(written);
        list.moved(readable);
        list.aliased();
        first.moved(readable);
        later.aliased();
        expect(reused({list}) && reused({first, later}), "a known depth reused after it finished is not copied");
    }
    {
        // Its memory made active (an aliasing barrier) before it is drawn and finished: copied. A placed resource is made
        // active so every frame, and taking that for a reuse would stop every copy.
        ReuseNote list;
        list.aliased();
        list.moved(written);
        list.moved(readable);
        expect(!reused({list}), "an aliasing barrier before the finish is no reason");
        ReuseNote earlier, finishing;
        earlier.aliased();
        finishing.moved(readable);
        expect(!reused({earlier, finishing}), "nor on an earlier list than the finish");
    }
    {
        // Moved but not to a readable state (still being written), then aliased: not taken as finished.
        ReuseNote list;
        list.moved(written);
        list.moved(written | readable); // (written and read at once: not finished)
        list.aliased();
        expect(!list.finished_here && !reused({list}), "a depth not finished is not taken as reused after finishing");
        expect(!d::depth_readable(d::state_unordered_access | readable), "nor one open to compute writes");
    }
    if (failures) {
        std::printf("%d failed\n", failures);
        return 1;
    }
    std::printf("depth reuse: all passed\n");
    return 0;
}
