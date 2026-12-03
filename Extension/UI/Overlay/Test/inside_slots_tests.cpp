#include "Extension/UI/Overlay/inside_slots.h"

#include <cstdio>

// The slots of a world shader's draws inside the game's command lists (inside_slots.h): held until the GPU is done or
// the game throws the recording away, and a failed Reset of the list throws nothing away.
namespace {
using Slots = dingosdk::world_shader::detail::InsideSlots<4>;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
int list_a = 0, list_b = 0; // (two of the game's lists, by address)
} // namespace

int main() {
    {
        // A Reset that fails keeps the recording: still in use, still waiting to be submitted, and it can be.
        Slots slots;
        slots.record(0, &list_a);
        const auto reset = slots.resetting(&list_a);
        expect(reset.any, "the Reset is seen to throw away a recording not yet submitted");
        const auto freed = slots.reset_done(reset, false);
        expect(!freed[0], "a failed Reset frees nothing");
        expect(!slots.free(0, 1000) && slots.pending() && slots.unsubmitted() == 1, "the slot stays held, waiting to be submitted");
        slots.submitting(0);
        slots.fenced(0, 7);
        expect(!slots.free(0, 6) && slots.free(0, 7), "submitted after all, it is free once the GPU is past its fence");
    }
    {
        // A Reset that succeeds throws the unsubmitted recording away: its slot is free, nothing waits for it.
        Slots slots;
        slots.record(1, &list_a);
        const auto freed = slots.reset_done(slots.resetting(&list_a), true);
        expect(freed[1], "a successful Reset frees the slot");
        expect(slots.free(1, 0) && !slots.pending() && slots.unsubmitted() == 0, "free, and nothing waits for it");
    }
    {
        // Submitted work is not the game's to throw away: a Reset after submitting leaves it fenced.
        Slots slots;
        slots.record(2, &list_a);
        slots.submitting(2);
        const auto reset = slots.resetting(&list_a);
        expect(!reset.any, "a Reset after submitting throws away nothing of ours");
        (void)slots.reset_done(reset, true);
        expect(!slots.free(2, 1000) && slots.pending(), "still held until its fence is known");
        slots.fenced(2, 12);
        expect(!slots.free(2, 11) && slots.free(2, 12), "and until the GPU is past it");
    }
    {
        // Only the list reset, and only the recordings that Reset saw.
        Slots slots;
        slots.record(0, &list_a);
        slots.record(1, &list_b);
        const auto reset = slots.resetting(&list_a);
        slots.record(0, &list_a); // (recorded again before the Reset's end: not what it threw away)
        const auto freed = slots.reset_done(reset, true);
        expect(!freed[0] && !freed[1], "a newer recording, and another list's, are kept");
        expect(slots.unsubmitted() == 2, "both still wait to be submitted");
    }
    if (failures == 0) std::printf("inside slots: all passed\n");
    return failures == 0 ? 0 : 1;
}
