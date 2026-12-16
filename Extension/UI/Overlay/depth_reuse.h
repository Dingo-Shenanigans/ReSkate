#pragma once
#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <functional>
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
// One plane's state and reuse on a single list.
struct ReuseNote {
    bool finished_here{}; // the depth finished on this list
    bool aliased_after{}; // an aliasing barrier that can reach it came on this list after that
    bool aliasing{};      // one came anywhere on this list (for a finish on an earlier list of the batch)
    bool known{};
    std::uint32_t state{};
    void moved(std::uint32_t next) {
        known = true;
        state = next;
        if (depth_readable(next)) finished_here = true;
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
    bool known{};
    std::uint32_t state{};
    void add(const ReuseNote& n) {
        if ((finished && n.aliasing) || n.aliased_after) reused = true;
        if (n.finished_here) finished = true;
        if (n.known) {
            known = true;
            state = n.state;
        }
    }
    bool readable() const { return known && !reused && depth_readable(state); }
};

// A list can be recorded before either depth is selected. Resolve both planes by
// texture at submission. The handle keeps a recycled address from matching.
template <class Texture>
struct DepthNote {
    struct Entry {
        Texture texture;
        ReuseNote depth{}, stencil{};
        std::uint64_t view_frame{};
        bool split{};

        void aliased() {
            depth.aliased();
            stencil.aliased();
        }
    };
    std::vector<Entry> entries;
    bool unnamed{}, incomplete{};

    // Either endpoint can be selected at submission. An unnamed endpoint reaches
    // earlier lists as well as every plane already finished on this list.
    template <class Resource, class Layout, class Identity = std::identity>
    void aliased(Resource* before, Resource* after, Layout layout, Identity identity = {}) {
        if (!before || !after) {
            unnamed = true;
            for (auto& entry : entries) entry.aliased();
            return;
        }
        for (auto* endpoint : {before, after}) {
            if (!layout(endpoint)) continue;
            const auto texture = identity(endpoint);
            if (!texture) incomplete = true;
            else if (auto* entry = record(texture)) entry->aliased();
        }
    }

    void transition(const Texture& texture, std::uint32_t stencil_plane, std::uint32_t subresource,
                    std::uint32_t next, bool split, std::uint64_t view_frame = 0) {
        const bool depth = subresource == all_subresources || subresource == 0;
        const bool stencil = stencil_plane && (subresource == all_subresources || subresource == stencil_plane);
        if (!depth && !stencil && !split) return;
        if (!texture) {
            incomplete = true;
            return;
        }
        auto* entry = record(texture);
        if (!entry) return;
        if (split) entry->split = true;
        if (depth) {
            entry->depth.moved(next);
            entry->view_frame = view_frame;
        }
        if (stencil) entry->stencil.moved(next);
    }
    static constexpr std::uint32_t all_subresources = ~std::uint32_t{0};

    const Entry* find(const Texture& texture) const {
        for (const auto& entry : entries)
            if (entry.texture == texture) return &entry;
        return nullptr;
    }

private:
    Entry* record(const Texture& texture) noexcept {
        for (auto& entry : entries)
            if (entry.texture == texture) return &entry;
        try {
            entries.push_back({texture});
            return &entries.back();
        } catch (...) {
            incomplete = true;
            return nullptr;
        }
    }
};

// Losing the device or missing a private-data lookup invalidates all recordings.
// Turning the last shader off ends just the current interval of barrier tracking.
struct DepthTracking {
    std::uint64_t generation{}, interval{};
    bool operator==(const DepthTracking&) const = default;
};

// The depth tap and submission must see the same switch. Odd intervals are
// on, even ones off. A toggle can never pair an old interval with a new "on".
class DepthTracker {
public:
    bool wanted() const noexcept { return (interval.load() & 1) != 0; }
    void set_wanted(bool enable) noexcept {
        // place() serializes writers under the shader settings lock.
        if (enable != wanted()) ++interval;
    }
    // Only install() changes the device, under the renderer lock. The Reset
    // and barrier hooks keep running while the overlay rebuilds its buffers.
    void attach_device(std::uint64_t id) noexcept {
        if (!id || device_id != id) invalidate();
        device_id = id;
    }
    void invalidate() noexcept { ++generation; }
    DepthTracking snapshot() const noexcept {
        const auto current = interval.load();
        if (!(current & 1)) return {};
        return {generation.load(), current};
    }

    bool follow_submission(bool drawing, bool inside_waiting) const noexcept {
        return drawing || inside_waiting || wanted();
    }

private:
    std::uint64_t device_id{};
    std::atomic<std::uint64_t> generation{1}, interval{};
};

// A list submitted while fully observed was already closed. Its barriers can't
// change until a successful Reset, which we follow even with all shaders off.
template <class Texture>
struct DepthRecording {
    void reset(bool succeeded, DepthTracking stamp) {
        if (!succeeded) return;
        note.entries.clear();
        note.unnamed = note.incomplete = false;
        observed = stamp;
        submitted = false;
    }
    DepthNote<Texture>* history(DepthTracking stamp) {
        return observed.generation && observed == stamp ? &note : nullptr;
    }
    const DepthNote<Texture>* at_submission(DepthTracking stamp) {
        if (!observed.generation || observed.generation != stamp.generation) return nullptr;
        // A first submission after a gap can't vouch for an open recording.
        if (!submitted && observed.interval != stamp.interval) return nullptr;
        submitted = true;
        return &note;
    }

private:
    DepthNote<Texture> note;
    DepthTracking observed{};
    bool submitted{};
};

struct DepthBatch {
    BatchReuse depth, stencil;
    std::uint64_t view_frame{};
    bool unsafe{}, incomplete{};

    // A missing recording can contain a write or reuse on either plane. Skip
    // this batch's copies without suppressing a later fully observed batch.
    template <class Texture>
    void add(const DepthNote<Texture>* note, const Texture& selected) {
        if (note) add(*note, selected);
        else if (selected) incomplete = true;
    }

    template <class Texture>
    void add(const DepthNote<Texture>& note, const Texture& selected) {
        if (!selected) return;
        if (note.incomplete) incomplete = true;
        if (note.unnamed) {
            if (depth.finished) depth.reused = true;
            if (stencil.finished) stencil.reused = true;
        }
        if (const auto* entry = note.find(selected)) {
            depth.add(entry->depth);
            stencil.add(entry->stencil);
            if (entry->depth.known) view_frame = entry->view_frame;
            if (entry->split) unsafe = true;
        }
    }
    bool depth_ready() const { return !incomplete && !unsafe && depth.readable(); }
    bool stencil_ready() const { return !incomplete && !unsafe && stencil.readable(); }
};

// While the overlay rebuilds there is no presentation queue to match yet.
// Track closed lists and overlapping submissions through that gap, but
// only draw or copy on the installed presentation queue.
enum class SubmissionPath { bypass, observe, draw };
constexpr SubmissionPath submission_path(const void* installed, const void* queue, bool drawing) noexcept {
    if (!installed) return SubmissionPath::observe;
    if (queue != installed) return SubmissionPath::bypass;
    return drawing ? SubmissionPath::draw : SubmissionPath::observe;
}

// ExecuteCommandLists runs without the renderer lock. If calls overlap, their
// return order cannot tell us which barriers reached the queue last.
struct DepthSubmissions {
    void begin() {
        if (++pending > 1) overlap = true;
    }
    bool finish() {
        const bool ordered = !overlap;
        if (--pending == 0) overlap = false;
        return ordered;
    }

private:
    unsigned pending{};
    bool overlap{};
};
} // namespace dingosdk::world_shader::detail
