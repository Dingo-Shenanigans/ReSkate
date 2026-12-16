#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

// The slots of a world shader's draws inside the game's own command lists (world_shader.cpp, draw_inside): each draw's
// views and its part of the upload buffer, kept for it from its recording until the GPU can no longer use it. That is
// once its list has been submitted and the GPU is past that batch's fence, or once the game has reset the list without
// submitting it. A Reset frees the slot only if it succeeded: a failed Reset leaves the recording as it was, and it may
// still be submitted. Kept apart from the D3D12 code so it can be tested without a GPU (Test/inside_slots_tests.cpp).
namespace dingosdk::world_shader::detail {
template <std::size_t N> struct InsideSlots {
    // A slot's fence: 0 free, `recorded` from its recording until its batch goes to the queue, `submitted` from then until
    // that batch's fence is known, then that fence's value.
    static constexpr std::uint64_t recorded = ~std::uint64_t{0}, submitted = ~std::uint64_t{0} - 1;
    std::array<std::uint64_t, N> fence{};
    std::array<const void*, N> list{};        // the game's list each was recorded into
    std::array<std::uint64_t, N> recording{}; // which recording that was (a Reset frees only the recordings it saw)
    std::uint64_t recordings{};

    // Free for a new draw: never used, or its list has run past its fence (`completed`, the fence's value reached).
    bool free(std::size_t k, std::uint64_t completed) const { return fence[k] == 0 || (fence[k] < submitted && completed >= fence[k]); }
    void record(std::size_t k, const void* into) {
        fence[k] = recorded;
        list[k] = into;
        recording[k] = ++recordings;
    }
    // Whether slot k still holds recording `which` into `of` (what a list's note says was drawn in it): once that recording
    // was thrown away, the slot may hold another's.
    bool holds(std::size_t k, const void* of, std::uint64_t which) const { return k < N && which != 0 && list[k] == of && recording[k] == which; }
    // The note's recording's batch is going to the queue: from now a Reset of its list is the game's own after submitting,
    // not its throwing the recording away. Only if the slot still holds that recording (a stale note marks nothing).
    bool submitting(std::size_t k, const void* of, std::uint64_t which) {
        if (!holds(k, of, which) || fence[k] != recorded) return false;
        fence[k] = submitted;
        return true;
    }
    // The queue receives command lists even when rendering is off and the frame notes are gone.
    // Use the recorded lists to mark everything this batch actually submits.
    using Batch = std::array<std::uint64_t, N>;
    void submitting(const void* of, Batch& batch) {
        if (!of) return;
        for (std::size_t k = 0; k < N; ++k)
            if (submitting(k, of, recording[k])) batch[k] = recording[k];
    }
    // That batch's fence is known (0 without a fence: then nothing waits for it); again only for that very recording.
    bool fenced(std::size_t k, std::uint64_t which, std::uint64_t value) {
        if (k >= N || which == 0 || recording[k] != which || fence[k] != submitted) return false;
        fence[k] = value;
        return true;
    }
    // Any recorded or submitted without its fence yet: what is replaced meanwhile waits for it.
    bool pending() const {
        for (std::size_t k = 0; k < N; ++k)
            if (fence[k] == recorded || fence[k] == submitted) return true;
        return false;
    }
    unsigned unsubmitted() const {
        unsigned n = 0;
        for (std::size_t k = 0; k < N; ++k) n += fence[k] == recorded ? 1u : 0u;
        return n;
    }
    // Before the game's Reset of `of`: the recordings into it not yet submitted, which that Reset would throw away.
    struct Reset {
        std::array<std::uint64_t, N> recordings{}; // 0: none in that slot
        bool any{};
    };
    Reset resetting(const void* of) const {
        Reset reset;
        for (std::size_t k = 0; k < N; ++k)
            if (fence[k] == recorded && list[k] == of) reset.recordings[k] = recording[k], reset.any = true;
        return reset;
    }
    // A list's note of a draw in slot `k` of recording `which` is of a recording this Reset threw away (`freed`, as
    // reset_done gave): the note goes with it. A note of a newer recording, or with the Reset failed, stays.
    static bool thrown(const Reset& reset, const std::array<bool, N>& freed, std::size_t k, std::uint64_t which) {
        return k < N && freed[k] && which != 0 && reset.recordings[k] == which;
    }
    // After it: only if it succeeded, those very recordings are gone and their slots free. Which slots were freed.
    std::array<bool, N> reset_done(const Reset& reset, bool succeeded) {
        std::array<bool, N> freed{};
        if (!succeeded) return freed;
        for (std::size_t k = 0; k < N; ++k) {
            if (!reset.recordings[k] || fence[k] != recorded || recording[k] != reset.recordings[k]) continue;
            fence[k] = 0;
            list[k] = nullptr;
            freed[k] = true;
        }
        return freed;
    }
};

// A depth can be selected and dropped before the first copy, when there
// is no fence yet. Only a pending inside draw can still need it then.
template <class Resource> class Retiring {
public:
    void add(Resource resource, std::uint64_t last, bool pending) {
        if (resource && (pending || last)) held.emplace_back(pending ? waiting : last, std::move(resource));
    }
    // All inside draws have now been fenced or discarded.
    void settle(std::uint64_t last) {
        for (auto& entry : held)
            if (entry.first == waiting) entry.first = last;
    }
    void collect(std::uint64_t completed) {
        std::erase_if(held, [completed](const auto& entry) { return entry.first != waiting && entry.first <= completed; });
    }
    void clear() { held.clear(); }

private:
    static constexpr std::uint64_t waiting = ~std::uint64_t{0};
    std::vector<std::pair<std::uint64_t, Resource>> held;
};
} // namespace dingosdk::world_shader::detail
