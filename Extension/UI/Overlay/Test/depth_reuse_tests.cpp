#include "Extension/UI/Overlay/depth_reuse.h"
#include "Extension/UI/Overlay/scene_stencil_choice.h"

#include <cstdio>
#include <initializer_list>
#include <memory>
#include <vector>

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
        // Record before selecting a scene. A and B both have stencils, C is a colour texture.
        unsigned a = 1, b = 1, c = 0;
        using Note = d::DepthNote<unsigned*>;
        const auto plane = [](unsigned* texture) { return *texture; };
        const auto alias = [&](Note& list, unsigned* before, unsigned* after) { list.aliased(before, after, plane); };
        const auto move = [&](Note& list, unsigned* texture, std::uint32_t state, unsigned subresource = 1, bool split = false) {
            list.transition(texture, plane(texture), subresource, state, split);
        };
        const auto copy = [](unsigned* selected, std::initializer_list<Note> lists) {
            d::DepthBatch batch;
            for (const auto& note : lists) batch.add(note, selected);
            return batch.stencil_ready();
        };

        Note read, other;
        move(read, &a, readable);
        move(other, &b, readable);
        const auto check_alias = [&](unsigned* from, unsigned* to) {
            Note barrier;
            alias(barrier, from, to);
            expect(!copy(&a, {read, barrier}), "reuse recorded before selection still blocks a copy after A finishes");
            expect(copy(&a, {barrier, read}), "reuse before A's finish is harmless");
            Note before = barrier;
            move(before, &a, readable);
            Note after = read;
            alias(after, from, to);
            expect(copy(&a, {before}) && !copy(&a, {after}), "same-list alias order matters");
            Note with_b = other;
            alias(with_b, from, to);
            expect(!copy(&a, {read, with_b}), "a list recording B can still alias A");
        };
        check_alias(nullptr, nullptr);
        check_alias(&b, nullptr);
        check_alias(nullptr, &b);
        check_alias(&a, &c);
        check_alias(&c, &a);
        check_alias(&a, &b);
        check_alias(&b, &a);
        Note unrelated;
        alias(unrelated, &b, &c);
        expect(copy(&a, {read, unrelated}), "named B to C does not reach A");
        expect(!copy(&b, {other, unrelated}), "the same barrier reaches B when B is selected");
        Note both = read;
        move(both, &b, readable);
        alias(both, &c, &b);
        expect(copy(&a, {both}) && !copy(&b, {both}), "one list keeps both textures' histories separate");

        // A was forgotten. Its stencil can be written while its replacement is still being confirmed.
        Note write, split;
        move(write, &a, written);
        move(split, &a, written, Note::all_subresources, true);
        expect(!copy(&a, {read, write}), "a queued write during the selection gap is the final state");
        expect(copy(&a, {write, read}), "a later finish makes A readable again");
        expect(!copy(&a, {read, split}) && !copy(&a, {split, read}), "a split during the gap makes this batch unsafe");
        expect(!copy(&b, {read}), "an old read from A cannot authorise B");
        expect(copy(&b, {other, write, split}), "writes and splits on A do not change B");
        Note mixed = read;
        move(mixed, &b, written);
        expect(copy(&a, {mixed}), "an unrelated write on the same list leaves A readable");
        move(mixed, &a, written, Note::all_subresources);
        expect(!copy(&a, {mixed}), "a whole-resource write includes A's stencil");
        move(mixed, &a, readable, 0);
        expect(!copy(&a, {mixed}), "finishing depth alone does not make the stencil readable");
        move(mixed, &a, readable, Note::all_subresources);
        expect(copy(&a, {mixed}), "a whole-resource finish includes the stencil");
        mixed.incomplete = true;
        expect(!copy(&a, {mixed}), "incomplete barrier history cannot authorise a copy");
    }
    {
        // A list can be recorded with A as the world and submitted after B replaces it.
        unsigned a = 1, b = 3;
        using Note = d::DepthNote<unsigned*>;
        const auto batch = [](unsigned* selected, std::initializer_list<Note> lists) {
            d::DepthBatch result;
            for (const auto& list : lists) result.add(list, selected);
            return result;
        };
        Note old, current, depth, stencil, mip;
        old.transition(&a, a, Note::all_subresources, readable, false, 10);
        current.transition(&b, b, Note::all_subresources, written, false, 20);
        depth.transition(&b, b, 0, readable, false, 21);
        stencil.transition(&b, b, b, readable, false, 22);
        mip.transition(&b, b, 1, readable, false, 23);
        const auto blocked = batch(&b, {current, old});
        expect(!blocked.depth_ready() && !blocked.stencil_ready(), "a delayed read on A cannot override either write on B");
        const auto only_depth = batch(&b, {current, depth, old, mip});
        expect(only_depth.depth_ready() && !only_depth.stencil_ready(), "a lower depth mip cannot make B's stencil readable");
        expect(only_depth.view_frame == 21, "the view belongs to B's depth finish");
        const auto only_stencil = batch(&b, {stencil});
        expect(only_stencil.stencil_ready() && !only_stencil.depth_ready(), "B's stencil can finish in its own batch");
        const auto together = batch(&b, {depth, stencil, old});
        expect(together.depth_ready() && together.stencil_ready() && together.view_frame == 21,
               "the separate planes can also finish together without changing the depth's view");
        const auto reversed = batch(&b, {stencil, depth});
        expect(reversed.stencil_ready() && reversed.depth_ready(), "the stencil may finish first");
        Note reused_b, split, no_stencil;
        reused_b.aliased(&b, &a, [](unsigned* texture) { return *texture; });
        split.transition(&b, b, 0, readable, true);
        no_stencil.transition(&b, 0, Note::all_subresources, readable, false);
        const auto aliased = batch(&b, {depth, stencil, reused_b});
        expect(!aliased.depth_ready() && !aliased.stencil_ready(), "an alias after the world finishes blocks both planes");
        const auto before = batch(&b, {reused_b, depth, stencil});
        expect(before.depth_ready() && before.stencil_ready(), "an alias before the world finishes is harmless");
        const auto unsafe = batch(&b, {stencil, split});
        expect(!unsafe.depth_ready() && !unsafe.stencil_ready(), "a pending split cannot permit a world copy");
        const auto plain = batch(&b, {no_stencil});
        expect(plain.depth_ready() && !plain.stencil_ready(), "depth formats without a stencil can still supply depth");
        d::StencilCopy mask{d::StencilSource::world, 1};
        for (unsigned frame = 2; frame <= 601; ++frame) {
            const auto world = batch(&b, {depth});
            if (world.stencil_ready()) mask = {d::StencilSource::world, frame};
            expect(mask.at(frame) == (frame < 25 ? d::StencilSource::world : d::StencilSource::none),
                   "a depth-only world cannot keep an old fallback mask alive");
        }
    }
    {
        // Only Reset starts a known recording. Frame bookkeeping can be thrown
        // away independently while these closed lists wait or run again.
        using Recording = d::DepthRecording<unsigned*>;
        using Note = d::DepthNote<unsigned*>;
        unsigned a = 1, colour = 0;
        d::DepthTracking tracking{1, 0};
        const auto record = [&](Recording& list, unsigned state) {
            list.reset(true, tracking);
            list.history(tracking)->transition(&a, a, Note::all_subresources, state, false);
        };
        const auto submit = [&](std::initializer_list<Recording*> lists, bool ready, const char* what) {
            d::DepthBatch batch;
            for (auto* list : lists) batch.add(list->at_submission(tracking), &a);
            expect(batch.depth_ready() == ready && batch.stencil_ready() == ready, what);
        };
        Recording read, write, alias, empty, unknown;
        record(read, readable);
        record(write, written);
        submit({&read, &write}, false, "a trailing write blocks both copies");
        record(read, readable);
        submit({&read, &write}, false, "a second execution still includes the original closed write");
        write.reset(false, tracking);
        submit({&read, &write}, false, "a failed Reset leaves the write intact");
        write.reset(true, tracking);
        submit({&read, &write}, true, "a successful Reset can replace the write with an empty list");
        read.reset(true, tracking);
        submit({&read}, false, "a discarded read cannot authorise its empty replacement");

        record(write, written);
        alias.reset(true, tracking);
        alias.history(tracking)->aliased(&a, &colour, [](unsigned* texture) { return *texture; });
        // Rest with both lists held. A different list is recorded entirely during
        // the rest. More than 4096 other lists cannot evict either recording.
        Recording during;
        record(during, written);
        std::vector<Recording> others(4097);
        for (auto& list : others) list.reset(true, tracking);
        record(read, readable);
        submit({&read, &write}, false, "a held write survives a rest and frame note eviction");
        submit({&read, &during}, false, "a write recorded during the rest blocks a later read");
        submit({&read, &alias}, false, "a held named alias still reaches a finish before it");
        submit({&alias, &read}, true, "a repeated alias before the finish is harmless");
        submit({&read, &alias}, false, "replaying the alias after the finish still blocks the copy");
        empty.reset(true, tracking);
        submit({&read, &empty}, true, "a fully observed empty list preserves the finish");
        submit({&read, &unknown}, false, "a list whose Reset was never observed could contain a write");
        submit({&unknown, &read}, false, "an unknown list makes either order ambiguous");
        submit({&read}, true, "missing history only blocks the affected batch");
        // E was closed and submitted before the last shader went off. The
        // game keeps executing it beside a fresh finish without resetting E.
        Recording open;
        open.reset(true, tracking);
        ++tracking.interval;
        for (int frame = 0; frame < 600; ++frame) {
            record(read, readable);
            submit({&empty, &read}, true, "an already submitted empty list before the finish survives a toggle");
            submit({&read, &empty}, true, "an already submitted empty list after the finish survives a toggle");
        }
        submit({&read, &write}, false, "a submitted write still blocks a finish after a toggle");
        submit({&write, &read}, true, "a submitted write before the finish is still known");
        submit({&read, &alias}, false, "a submitted alias still blocks a finish after a toggle");
        submit({&alias, &read}, true, "a submitted alias before the finish is still known");
        submit({&open, &read}, false, "a recording open across the gap could contain an unseen write");
        submit({&read, &open}, false, "submitting an unknown recording cannot make it known");
        empty.reset(false, tracking);
        submit({&read, &empty}, true, "failed Reset keeps the submitted recording");
        empty.reset(true, {}); // Reset while tracking was off
        submit({&read, &empty}, false, "a replacement recorded while off cannot inherit a closed history");
        empty.reset(true, tracking);
        submit({&read, &empty}, true, "an observed Reset restores copying");
        write.reset(true, tracking);
        ++tracking.interval;
        record(read, readable);
        submit({&read, &write}, false, "an open replacement loses the old submission on Reset");
        submit({&read, &empty}, true, "a closed list survives a second toggle");
        ++tracking.generation; // device release or failed lookup
        record(read, readable);
        submit({&read, &empty}, false, "losing tracking invalidates even a submitted list");
        empty.reset(false, tracking);
        submit({&read, &empty}, false, "a failed Reset cannot repair missing history");
        empty.reset(true, tracking);
        submit({&read, &empty}, true, "a fully observed recording restores copying");
    }
    {
        // The swapchain is rebuilt on the same device. The game reuses its
        // closed lists alongside a fresh finish for the replacement depth.
        using Id = std::uint64_t;
        using Recording = d::DepthRecording<Id>;
        d::DepthTracker tracker;
        tracker.attach_device(1);
        tracker.set_wanted(true);
        Recording empty, write, alias, read, open;
        Id original = 2, replacement = 3, colour = 4;
        const auto finish = [&](Id texture) {
            const auto stamp = tracker.snapshot();
            read.reset(true, stamp);
            read.history(stamp)->transition(texture, 1, ~0u, readable, false);
        };
        const auto submit = [&](Id texture, Recording& other, bool ready, const char* what, bool other_first = false) {
            const auto stamp = tracker.snapshot();
            d::DepthBatch batch;
            batch.add((other_first ? other : read).at_submission(stamp), texture);
            batch.add((other_first ? read : other).at_submission(stamp), texture);
            expect(batch.depth_ready() == ready && batch.stencil_ready() == ready, what);
        };
        const auto before = tracker.snapshot();
        empty.reset(true, before);
        write.reset(true, before);
        write.history(before)->transition(original, 1, ~0u, written, false);
        alias.reset(true, before);
        alias.history(before)->aliased(&original, &colour, [](Id*) { return true; }, [](Id* id) { return *id; });
        finish(original);
        submit(original, empty, true, "the original depth can be copied");
        submit(original, write, false, "the original trailing write is observed");
        submit(original, alias, false, "the original trailing alias is observed");

        tracker.attach_device(1);
        expect(tracker.snapshot() == before, "a same-device resize keeps the tracking interval");
        for (int frame = 0; frame < 600; ++frame) {
            finish(replacement);
            submit(replacement, empty, true, "the reused empty list allows both copies after resize");
        }
        submit(replacement, write, true, "a known write to a different texture leaves the replacement readable");
        submit(replacement, alias, true, "a known alias of a different texture leaves the replacement readable");
        finish(original);
        submit(original, write, false, "a trailing write to a surviving texture still blocks copying");
        submit(original, alias, false, "a trailing alias of a surviving texture still blocks copying");
        submit(original, empty, true, "the surviving texture can still be copied without the write or alias");

        // First execution between release and install, with no presentation
        // queue. Only the three closed recordings can survive a later toggle.
        int queue{}, other_queue{};
        Recording during;
        const auto recording = tracker.snapshot();
        for (auto* list : {&during, &write, &alias, &open}) list->reset(true, recording);
        write.history(recording)->transition(replacement, 1, ~0u, written, false);
        alias.history(recording)->aliased(&replacement, &colour, [](Id*) { return true; }, [](Id* id) { return *id; });
        using Path = d::SubmissionPath;
        expect(d::submission_path(nullptr, &queue, false) == Path::observe, "track submissions during resize without drawing");
        expect(d::submission_path(nullptr, &queue, true) == Path::observe, "a missing queue always prevents drawing");
        expect(d::submission_path(&queue, &other_queue, false) == Path::bypass, "an unrelated queue is skipped");
        expect(d::submission_path(&queue, &queue, true) == Path::draw, "drawing resumes on the installed queue");
        const auto detached = tracker.snapshot();
        for (auto* list : {&during, &write, &alias})
            expect(list->at_submission(detached) != nullptr, "first submission while the queue is detached is observed");
        d::DepthSubmissions submissions;
        submissions.begin();
        tracker.attach_device(1);
        // The first submission after reinstall can overlap one begun during resize.
        submissions.begin();
        expect(!submissions.finish(), "a fresh finish cannot authorize a copy over a pending resize submission");
        expect(!submissions.finish(), "both overlapping batches skip copies");
        submissions.begin();
        expect(submissions.finish(), "the next isolated submission is ordered");
        tracker.set_wanted(false);
        tracker.set_wanted(true);
        for (int frame = 0; frame < 600; ++frame) {
            finish(replacement);
            submit(replacement, during, true, "the resize list can follow the finish after a toggle");
            submit(replacement, during, true, "the resize list can precede the finish after a toggle", true);
        }
        for (auto* hazard : {&write, &alias}) {
            submit(replacement, *hazard, false, "a trailing write or alias first submitted during resize blocks both copies");
            submit(replacement, *hazard, true, "the same known hazard before a fresh finish is harmless", true);
        }
        submit(replacement, open, false, "a recording left open during resize cannot survive a toggle");
        tracker.set_wanted(false);
        tracker.attach_device(1);
        tracker.set_wanted(true);
        finish(replacement);
        submit(replacement, open, false, "a resize cannot repair an open recording across a gap");
        submit(replacement, empty, true, "the previously submitted list survives both resize and toggle");

        tracker.invalidate(); // device removed or private-data lookup failed
        tracker.attach_device(1);
        finish(replacement);
        submit(replacement, empty, false, "reattaching the same device cannot undo lost history");
        submit(replacement, during, false, "lost history invalidates a first submission during resize too");
        empty.reset(true, tracker.snapshot());
        submit(replacement, empty, true, "Reset restores the recording after a tracking failure");
        for (Id device : {2u, 0u, 0u}) {
            tracker.attach_device(device);
            finish(replacement);
            submit(replacement, empty, false, "a different or unidentified device invalidates even a closed list");
            empty.reset(false, tracker.snapshot());
            submit(replacement, empty, false, "failed Reset leaves the list unknown");
            empty.reset(true, tracker.snapshot());
            submit(replacement, empty, true, "successful Reset restores copying on the new device");
        }
    }
    {
        // The last shader goes off after a finish. The tap misses a write or
        // alias. The shader can come back between taking the snapshot and
        // consulting the recording, with no gap as a control.
        using Recording = d::DepthRecording<unsigned*>;
        using Note = d::DepthNote<unsigned*>;
        unsigned a = 1, colour = 0;
        for (bool alias : {false, true}) {
            d::DepthTracker tracker;
            tracker.set_wanted(true);
            for (bool gap : {false, true}) {
                Recording list;
                const auto start = tracker.snapshot();
                list.reset(true, start);
                list.history(start)->transition(&a, a, Note::all_subresources, readable, false);
                if (gap) tracker.set_wanted(false);
                if (tracker.wanted()) {
                    auto* note = list.history(tracker.snapshot());
                    if (alias) note->aliased(&a, &colour, [](unsigned* texture) { return *texture; });
                    else note->transition(&a, a, Note::all_subresources, written, false);
                }
                const auto first = tracker.snapshot();
                tracker.set_wanted(true);
                expect((first.generation == 0) == gap, "the tap and submission stop together");
                expect((start != tracker.snapshot()) == gap, "only a toggle starts a different interval");
                for (const auto stamp : {first, tracker.snapshot()}) {
                    d::DepthBatch batch;
                    batch.add(list.at_submission(stamp), &a);
                    expect(batch.incomplete == gap && !batch.depth_ready() && !batch.stencil_ready(),
                           "neither execution can trust a finish followed by a write or alias, even if missed");
                }
            }
        }
    }
    {
        using Recording = d::DepthRecording<unsigned*>;
        unsigned a = 1;
        for (bool inside_waiting : {false, true}) {
            d::DepthTracker tracker;
            expect(tracker.follow_submission(false, inside_waiting) == inside_waiting, "pending draws still submit with the tap off");
            tracker.set_wanted(true);
            Recording empty, open, read;
            const auto menu = tracker.snapshot();
            empty.reset(true, menu);
            open.reset(true, menu);
            tracker.set_wanted(true);
            int queue{};
            expect(tracker.follow_submission(false, inside_waiting), "follow menu submissions while the tap is on");
            expect(d::submission_path(&queue, &queue, false) == d::SubmissionPath::observe, "observe menu lists without drawing");
            expect(empty.at_submission(tracker.snapshot()) != nullptr, "the first menu submission is observed");
            tracker.set_wanted(false);
            tracker.set_wanted(true);
            const auto play = tracker.snapshot();
            for (int frame = 0; frame < 600; ++frame) {
                read.reset(true, play);
                read.history(play)->transition(&a, a, d::DepthNote<unsigned*>::all_subresources, readable, false);
                for (bool before : {false, true}) {
                    d::DepthBatch batch;
                    batch.add((before ? empty : read).at_submission(play), &a);
                    batch.add((before ? read : empty).at_submission(play), &a);
                    expect(batch.depth_ready() && batch.stencil_ready(), "a list first submitted in the menu survives a toggle");
                    batch.add(open.at_submission(play), &a);
                    expect(!batch.depth_ready() && !batch.stencil_ready(), "a list left open in the menu remains unknown");
                }
            }
            tracker.invalidate();
            expect(!empty.at_submission(tracker.snapshot()), "losing tracking also invalidates a menu submission");
        }
    }
    {
        using Id = std::uint64_t;
        d::DepthRecording<Id> list;
        d::SceneStencilChoice<Id> choice;
        const d::DepthTracking tracking{1, 1};
        list.reset(true, tracking);
        auto texture = std::make_shared<Id>(1);
        std::weak_ptr<Id> held = texture;
        auto* note = list.history(tracking);
        note->transition(*texture, 1, ~0u, readable, false);
        for (unsigned frame = 1; frame <= 120; ++frame)
            choice.choose(0, *texture, frame, false, 1920, 1080);
        choice.rest();
        texture.reset();
        expect(held.expired(), "a confirmed scene and a pooled list do not keep a texture alive");
        const auto* history = list.at_submission(tracking);
        expect(history && history->find(1) && !history->find(2), "a new texture cannot inherit an old read");
        for (unsigned frame = 121; frame <= 123; ++frame)
            expect(choice.choose(0, 2, frame, false, 1920, 1080) == d::SceneDecision::keep,
                   "a replacement after rest needs full confirmation");

        const auto layout = [](Id*) { return true; };
        const auto identity = [](Id* resource) { return *resource; };
        Id a = 1, b = 2;
        list.reset(true, tracking);
        note = list.history(tracking);
        note->aliased(&a, &b, layout, identity);
        expect(note->find(a) && note->find(b), "both alias endpoints use the same identities as transitions");
        b = 0;
        note->aliased(&a, &b, layout, identity);
        expect(note->incomplete, "an unknown alias identity makes the recording incomplete");
        list.reset(true, tracking);
        note = list.history(tracking);
        note->transition(a, 1, ~0u, readable, false);
        note->transition(0, 1, ~0u, written, false);
        d::DepthBatch batch;
        batch.add(list.at_submission(tracking), a);
        expect(batch.incomplete && !batch.depth_ready() && !batch.stencil_ready(),
               "a failed identity lookup cannot hide a later write");
    }
    {
        d::DepthSubmissions queue;
        queue.begin();
        expect(queue.finish(), "an isolated submission can be copied");
        queue.begin(); // a read
        queue.begin(); // a write or alias on another thread
        expect(!queue.finish(), "the first return cannot establish the queue order");
        queue.begin();
        expect(!queue.finish(), "another submission during the overlap is also ambiguous");
        expect(!queue.finish(), "the last return cannot establish the queue order either");
        queue.begin();
        expect(queue.finish(), "the next isolated finish can be copied again");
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
        // Misses can fall on either side of a rest. A returning A is
        // present from its first appearance, even while it is reconfirmed.
        for (int missing : {21, 22, 23, 24}) {
            for (int before_rest : {0, 10, missing}) {
                for (auto* candidate : {&a, &b}) {
                    choice = confirmed;
                    const d::StencilCopy mask{d::StencilSource::scene, frame};
                    for (int i = 0; i < before_rest; ++i)
                        expect(step(&a, nullptr) == (i == 23 ? Decision::drop : Decision::keep), "drop A only on miss 24");
                    choice.rest();
                    for (int i = before_rest; i < missing; ++i)
                        expect(step(nullptr, nullptr) == Decision::keep, "no scene during the rest of the gap");
                    const int required = candidate == &a && missing < 24 ? 3 : 120;
                    for (int i = 1; i <= required; ++i)
                        expect(step(nullptr, candidate) == (i == required ? Decision::take : Decision::keep),
                               "only the same scene returning before 24 genuine misses takes three frames");
                    expect(mask.use_world(frame), "reconfirming a texture cannot refresh its old stencil copy");
                }
            }
        }
        choice = confirmed;
        for (int i = 0; i < 30; ++i) {
            choice.rest();
            expect(step(nullptr, &a) == Decision::keep && step(nullptr, &a) == Decision::keep,
                   "each short rest restarts the three-frame confirmation");
        }
        expect(step(nullptr, &a) == Decision::take, "repeated rests with A present never accumulate misses");
        choice = confirmed;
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
        using Source = d::StencilSource;
        d::SceneStencilChoice<int*> choice;
        int a{};
        for (unsigned frame = 1; frame <= 120; ++frame) choice.choose(nullptr, &a, frame, false, 1920, 1080);
        d::StencilCopy mask{Source::scene, 120};
        for (unsigned frame = 121; frame <= 720; ++frame) {
            // A's depth finishes first every frame, but its stencil never becomes readable.
            d::DepthNote<int*> depth_only;
            depth_only.transition(&a, 1, 0, readable, false);
            d::DepthBatch batch;
            batch.add(depth_only, &a);
            expect(!batch.stencil_ready(), "a depth-only finish cannot refresh the mask");
            expect(choice.choose(&a, &a, frame, mask.scene_this_frame(frame), 1920, 1080) == d::SceneDecision::keep,
                   "keep watching A for a stencil even while using the world's mask");
            expect(mask.at(frame) == (frame < 144 ? Source::scene : Source::none), "a mask expires on miss 24");
            expect(mask.use_world(frame) == (frame >= 144), "the world can supply a replacement after 24 misses");
        }
        mask = {Source::world, 720};
        expect(mask.at(721) == Source::world && mask.use_world(721) && !mask.scene_this_frame(720),
               "a world copy supplies a mask without refreshing the scene");
        mask = {Source::scene, 722};
        expect(mask.scene_this_frame(722) && !mask.use_world(722), "a successful scene copy takes over immediately");
        expect(mask.at(745) == Source::scene, "keep the scene through 23 misses");
        mask = {Source::scene, 745};
        expect(mask.at(746) == Source::scene && !mask.use_world(768) && mask.use_world(769),
               "a copy just before expiry starts a fresh grace period");
        expect(d::StencilCopy{}.at(0) == Source::none, "no stale mask after a reset");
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
    {
        // With the scene's size known, its depth made anew is told in a few frames, textures that take turns too.
        using Decision = d::SceneDecision;
        int a{}, b{};
        for (const bool turns : {false, true}) {
            d::SceneStencilChoice<int*> choice;
            std::uint64_t frame{};
            for (unsigned i = 1; i <= d::known_size_frames; ++i) {
                const auto got = choice.choose(nullptr, turns && i % 2 ? &b : &a, ++frame, false, 2560, 1440, true);
                expect(got == (i == d::known_size_frames ? Decision::take : Decision::keep), "a depth of the known size is taken after a short run");
            }
            for (int i = 0; i < 119; ++i)
                expect(choice.choose(&a, &b, ++frame, true, 2560, 1440, true) == Decision::keep, "but not in place of one that works");
        }
        d::SceneStencilChoice<int*> choice;
        for (std::uint64_t frame = 1; frame < 120; ++frame)
            expect(choice.choose(nullptr, &a, frame, false, 2560, 1440, false) == Decision::keep, "of no known size: the full run");
    }
    {
        // The size the scene is drawn at, with an upscaler, while its depth is told, lost and told again.
        using Size = d::SceneSize::Size;
        const Size world{2560, 1440}, scene{1280, 720}, other{1600, 900}, none{};
        d::SceneSize size;
        for (int i = 0; i < 119; ++i) size.present(world, none, scene);
        expect(!size.now(), "not known before the scene's depth is first told");
        size.present(world, scene, scene);
        expect(size.now() == scene, "known once it is");
        for (int i = 0; i < 2000; ++i) size.present(world, none, i % 10 ? scene : none);
        expect(size.now() == scene, "kept as long as depths of its size are still finished, however long the telling takes");
        for (unsigned i = 0; i + 1 < d::stencil_grace_frames; ++i) size.present(world, none, none);
        expect(size.now() == scene, "and over a short gap");
        size.present(world, none, none);
        expect(!size.now(), "not for longer (the upscaler off)");
        size.present(world, scene, scene);
        for (unsigned i = 0; i < d::stencil_grace_frames; ++i) size.present(world, none, other);
        expect(!size.now(), "nor with another size finished in its place (another quality)");
        size.present(world, scene, scene);
        size.present(world, other, other);
        expect(size.now() == other, "another told takes its place at once");
        size.present({1920, 1080}, none, other);
        expect(!size.now(), "a world of another size starts from nothing");
    }
    if (failures) {
        std::printf("%d failed\n", failures);
        return 1;
    }
    std::printf("depth reuse: all passed\n");
    return 0;
}
