#include "Extension/UI/Overlay/inside_slots.h"

#include <cstdio>
#include <memory>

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
        expect(slots.submitting(0, &list_a, slots.recording[0]), "the recording is still its own: submitted");
        expect(slots.fenced(0, slots.recording[0], 7), "and fenced");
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
        expect(slots.submitting(2, &list_a, slots.recording[2]), "submitted");
        const auto reset = slots.resetting(&list_a);
        expect(!reset.any, "a Reset after submitting throws away nothing of ours");
        (void)slots.reset_done(reset, true);
        expect(!slots.free(2, 1000) && slots.pending(), "still held until its fence is known");
        expect(slots.fenced(2, slots.recording[2], 12), "fenced");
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
    {
        // A stale note: list A's recording in slot 0 is thrown away (its note goes with it), slot 0 is reused by list B, and
        // then a note still kept for A's old recording comes to be submitted. It marks nothing of B's.
        Slots slots;
        slots.record(0, &list_a);
        const auto a_recording = slots.recording[0];
        const auto reset = slots.resetting(&list_a);
        const auto freed = slots.reset_done(reset, true);
        expect(Slots::thrown(reset, freed, 0, a_recording), "the discarded recording's note is cleared");
        slots.record(0, &list_b);
        const auto b_recording = slots.recording[0];
        expect(!Slots::thrown(reset, freed, 0, b_recording), "a note of the newer recording is not");
        expect(!slots.holds(0, &list_a, a_recording) && slots.holds(0, &list_b, b_recording), "the slot is B's now");
        expect(!slots.submitting(0, &list_a, a_recording), "the stale note does not mark B's draw as submitted");
        expect(!slots.fenced(0, a_recording, 3), "nor give it A's fence");
        expect(slots.fence[0] == Slots::recorded && slots.unsubmitted() == 1, "B's draw still waits to be submitted");
        expect(slots.submitting(0, &list_b, b_recording) && slots.fenced(0, b_recording, 9), "B's own note submits and fences it");
        expect(!slots.free(0, 8) && slots.free(0, 9), "free once the GPU is past B's fence");
    }
    {
        // A failed Reset keeps the note: it is not thrown away.
        Slots slots;
        slots.record(3, &list_a);
        const auto which = slots.recording[3];
        const auto reset = slots.resetting(&list_a);
        const auto freed = slots.reset_done(reset, false);
        expect(!Slots::thrown(reset, freed, 3, which), "the note stays when the Reset failed");
        expect(slots.submitting(3, &list_a, which), "and its recording can still be submitted");
    }
    {
        // Drawing is off and the frame notes are gone. The recorded slots still identify the actual batch.
        Slots slots;
        slots.record(0, &list_a);
        slots.record(2, &list_a);
        slots.record(1, &list_b);
        const auto a_first = slots.recording[0], a_second = slots.recording[2];
        int unrelated_list{};
        Slots::Batch batch{};
        slots.submitting(&unrelated_list, batch);
        expect(batch == Slots::Batch{} && slots.unsubmitted() == 3, "an unrelated batch leaves recorded slots alone");
        slots.submitting(&list_a, batch);
        expect(batch[0] == a_first && batch[2] == a_second && batch[1] == 0, "the list submits all its recorded draws without frame notes");
        expect(slots.unsubmitted() == 1 && slots.fence[1] == Slots::recorded, "the other list is still waiting for submission");
        const auto reset = slots.resetting(&list_a);
        expect(!reset.any, "a reset after forwarding cannot discard the submitted draws");
        expect(!slots.free(0, 1000) && !slots.free(2, 1000), "both slots wait for the batch fence");
        expect(slots.fenced(0, batch[0], 17) && slots.fenced(2, batch[2], 17), "the submitted draws take the batch fence");
        expect(!slots.free(0, 16) && slots.free(0, 17) && !slots.free(2, 16) && slots.free(2, 17),
            "both slots are reusable after the GPU completes the batch");
    }
    {
        using Texture = std::shared_ptr<int>;
        dingosdk::world_shader::detail::Retiring<Texture> retiring;
        Slots slots;
        // Repeated selection and rest before a single copy reached the queue.
        for (int cycle = 0; cycle < 3; ++cycle) {
            auto world = std::make_shared<int>(1), scene = std::make_shared<int>(2);
            std::weak_ptr<int> held_world = world, held_scene = scene;
            retiring.add(std::move(world), 0, slots.pending());
            retiring.add(std::move(scene), 0, slots.pending());
            expect(held_world.expired() && held_scene.expired(), "unused depths need no fence to release them");
        }
        auto copied = std::make_shared<int>(3);
        std::weak_ptr<int> held = copied;
        retiring.add(std::move(copied), 1, slots.pending());
        retiring.collect(0);
        expect(!held.expired(), "the first copy keeps its depth until the GPU finishes");
        retiring.collect(1);
        expect(held.expired(), "the first completed fence frees the depth");

        slots.record(0, &list_a);
        auto pending = std::make_shared<int>(4);
        held = pending;
        retiring.add(std::move(pending), 0, slots.pending());
        retiring.collect(~std::uint64_t{0});
        expect(!held.expired(), "no completed value releases a pending inside draw");
        Slots::Batch batch{};
        slots.submitting(&list_a, batch);
        retiring.collect(1);
        expect(!held.expired(), "the draw still waits between submission and its signal");
        expect(slots.fenced(0, batch[0], 2) && !slots.pending(), "the submitted draw takes its fence");
        retiring.settle(2);
        retiring.collect(1);
        expect(!held.expired(), "the earlier fence cannot release the inside draw");
        retiring.collect(2);
        expect(held.expired(), "the inside draw releases its depth at its own fence");

        slots.record(1, &list_b);
        auto discarded = std::make_shared<int>(5);
        held = discarded;
        retiring.add(std::move(discarded), 0, slots.pending());
        slots.reset_done(slots.resetting(&list_b), true);
        if (!slots.pending()) retiring.settle(0);
        retiring.collect(0);
        expect(held.expired(), "an abandoned draw can release its depth before the first fence");
    }
    if (failures == 0) std::printf("inside slots: all passed\n");
    return failures == 0 ? 0 : 1;
}
