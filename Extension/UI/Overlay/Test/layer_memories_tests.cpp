#include "Extension/UI/Overlay/layer_memories.h"

#include <array>
#include <cstdio>
#include <latch>
#include <mutex>
#include <thread>
#include <vector>

// Each world shader layer's memory (layer_memories.h): a draw inside the game's list thrown away with its recording leaves
// its memories' history untrusted, so their next draw starts afresh (cleared: all 0, read as no history); a layer is not
// drawn again while a draw of it waits to be submitted; a layer turned off, or the last one with the shader resting, has
// its textures let go of.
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
        // Two draws of one layer, A then B, with B's batch submitted before A's: A wrote 101, and the next draw read 0 from
        // B's clear as history (the review). B is not drawn while A waits, so they cannot reach the GPU out of order.
        Memories memories;
        auto& m = made(memories, 5, 1, 2);
        draw(m);                             // A, inside a game's list, writes texture 1
        memories.recorded(0, {5, 0, 0, 0});
        expect(memories.waiting(5), "A waits to be submitted");
        // (B would be drawn here: world_shader.cpp's ready_layers leaves the layer out while it waits.)
        memories.submitted(0);               // A's batch goes
        expect(!memories.waiting(5), "submitted, A waits no more: B can be drawn");
        expect(!m.fresh && m.read() == 1, "and B reads what A wrote");
        draw(m);                             // B writes texture 2
        memories.recorded(1, {5, 0, 0, 0});
        memories.thrown(1);                  // and is thrown away
        expect(!memories.waiting(5) && m.fresh, "thrown away, B waits no more, and the memory starts afresh");
        auto& other = made(memories, 6, 3, 4);
        draw(other);
        expect(!memories.waiting(6) && !memories.waiting(0), "a layer with no draw waiting, and no layer, never wait");
        memories.thrown(3); // (a slot with nothing in it)
        expect(!other.fresh, "nor is it touched by a slot that has nothing of it");
    }
    {
        // A's batch paused inside the DirectX call (made without the lock, on its own thread): B, taking the lock meanwhile,
        // still finds the layer waiting; once the call has returned, it does not (the review of #506: A was marked submitted
        // before the lock was let go, and B could reach the queue first, reading 0 for A's 101).
        Memories memories;
        std::mutex mutex;
        auto& m = made(memories, 9, 101, 2);
        draw(m); // A writes texture 101
        memories.recorded(0, {9, 0, 0, 0});
        std::latch in_call{1}, go_on{1};
        std::thread a([&] {
            std::unique_lock lock(mutex);
            memories.submit(lock, std::array<std::uint64_t, 4>{1, 0, 0, 0}, [&] {
                in_call.count_down(); // just before DirectX takes the batch
                go_on.wait();
            });
        });
        in_call.wait();
        bool blocked = false;
        {
            std::lock_guard lock(mutex); // B's ready_layers, between A's unlock and its call returning
            blocked = memories.waiting(9);
        }
        go_on.count_down();
        a.join();
        bool after = true;
        {
            std::lock_guard lock(mutex);
            after = memories.waiting(9);
        }
        expect(blocked, "while A's submission call has not returned, B is still left out");
        expect(!after && !m.fresh && m.read() == 101, "once it has, B can be drawn, and reads A's 101");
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
