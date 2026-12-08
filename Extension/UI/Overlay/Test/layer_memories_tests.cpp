#include "Extension/UI/Overlay/layer_memories.h"

#include <cstdio>
#include <vector>

// Each world shader layer's memory (layer_memories.h): a draw inside the game's list thrown away with its recording leaves
// its memories' history untrusted, so their next draw starts afresh (cleared: all 0, read as no history); a layer turned
// off, or the last one with the shader resting, has its textures let go of.
namespace {
using Memories = dingosdk::world_shader::detail::LayerMemories<int, 4, 4>; // (a texture by a number here)
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
// A layer's memory as world_shader.cpp makes it (prepare_memory): two textures, new.
Memories::Memory& made(Memories& memories, std::uint64_t id, int first, int second) {
    auto& m = memories.by_layer[id];
    m.memory = {first, second};
    m.fresh = true;
    return m;
}
// A draw of it (memory_begin, memory_end): a new one cleared first, then written, then swapped.
int draw(Memories::Memory& m) {
    m.fresh = false;
    const int written = m.written();
    m.drawn();
    return written;
}
} // namespace

int main() {
    {
        // A draw inside the game's list, thrown away with its recording: the next frame starts with valid history (cleared).
        Memories memories;
        auto& m = made(memories, 7, 10, 11);
        expect(draw(m) == 10, "the first draw writes the first texture");
        memories.submitted(0); // (that one ran)
        const int written = draw(m); // the second, inside a game's list
        memories.recorded(1, {7, 0, 0, 0});
        expect(written == 11 && m.read() == 11, "as recorded, the next draw would read what this one was to write");
        memories.thrown(1);
        expect(m.fresh, "thrown away, the memory is new again: its next draw clears it, and reads nothing kept");
        expect(memories.in_slot[1] == Memories::Ids{}, "and the slot holds nothing of it any more");
    }
    {
        // Submitted, the swap stands: a later Reset of that list throws nothing of it away.
        Memories memories;
        auto& m = made(memories, 3, 1, 2);
        draw(m);
        memories.recorded(0, {3, 0, 0, 0});
        memories.submitted(0);
        memories.thrown(0);
        expect(!m.fresh && m.read() == 1, "a submitted draw's history is kept");
    }
    {
        // Drawn again while its draw inside a game's list is not yet submitted: that history is not to be trusted either.
        Memories memories;
        auto& m = made(memories, 5, 1, 2);
        draw(m);
        memories.recorded(2, {0, 5, 0, 0});
        memories.before_draw(5);
        expect(m.fresh, "the next draw starts afresh");
        auto& other = made(memories, 6, 3, 4);
        draw(other);
        memories.before_draw(6);
        expect(!other.fresh, "a memory with no draw waiting is not touched");
        memories.thrown(3); // (a slot with nothing in it)
        memories.before_draw(99); // (and a layer with no memory)
        expect(!other.fresh, "nor by a slot or a layer that has nothing of it");
    }
    {
        // The only layer with a memory turned off: its two textures are let go of (to the GPU's retiring list).
        Memories memories;
        made(memories, 1, 10, 11);
        made(memories, 2, 20, 21);
        std::vector<int> retired;
        memories.keep_only([](std::uint64_t id) { return id == 2; }, [&](int texture) { retired.push_back(texture); });
        expect(retired == std::vector<int>{10, 11}, "the layer turned off gives up both its textures");
        expect(memories.by_layer.size() == 1 && memories.by_layer.count(2) == 1, "the other layer keeps its memory");
        // Then the last one goes, and the shader rests: nothing draws, and all are let go of.
        memories.recorded(0, {2, 0, 0, 0});
        retired.clear();
        memories.release_all([&](int texture) { retired.push_back(texture); });
        expect(retired == std::vector<int>{20, 21} && memories.by_layer.empty(), "resting, every texture is let go of");
        expect(memories.in_slot[0] == Memories::Ids{}, "and no slot holds a memory that is gone");
    }
    if (failures) {
        std::printf("%d failed\n", failures);
        return 1;
    }
    std::printf("layer memories: all passed\n");
    return 0;
}
