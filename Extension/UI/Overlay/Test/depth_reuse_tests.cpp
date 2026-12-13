#include "Extension/UI/Overlay/depth_reuse.h"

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
