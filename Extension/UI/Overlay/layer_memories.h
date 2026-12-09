#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>

// Each world shader layer's memory (world_shader.cpp, `memory`): two textures the picture's size, by the layer's id, one
// written by its next draw and the other read (last frame's), the two swapped as each draw is recorded. Kept apart from the
// D3D12 code so it can be tested without a GPU (Test/layer_memories_tests.cpp).
//
// A draw recorded inside the game's own command list (draw_inside) is swapped as it is recorded too, but the game can throw
// that recording away (reset the list without submitting it): then the texture now read next was never written by it, and a
// new memory's clear went with it. Each slot of those draws keeps which layers' memories it swapped, until its batch is
// submitted; one thrown away makes those memories new again (cleared before their next draw: nothing kept, all 0, which a
// shader reads as no history). And a layer whose memory has such a draw waiting is not drawn again until it is submitted or
// thrown away (waiting): the two could reach the GPU in either order, and with the second's clear run first, the first's
// write landed after it and was read as history (the review, 2026-12-08).
//
// `Texture` is the texture's handle (ComPtr in world_shader.cpp), `Layers` the layers at most, `Slots` the draws inside the
// game's lists at most (inside_slots.h).
namespace dingosdk::world_shader::detail {
template <class Texture, std::size_t Layers, std::size_t Slots> struct LayerMemories {
    struct Memory {
        std::array<Texture, 2> memory{};
        std::size_t next{}; // memory[next] is written by the next draw, the other read
        std::uint64_t width{};
        std::uint32_t height{};
        bool fresh{};              // new, or its history not to be trusted: cleared (to 0) by its next draw
        std::uint64_t failed_at{}; // (GetTickCount64) it could not be made at this size: tried again 10 s on
        const Texture& read() const { return memory[next ^ 1]; }
        const Texture& written() const { return memory[next]; }
        void drawn() { next ^= 1; }
    };
    std::map<std::uint64_t, Memory> by_layer;
    using Ids = std::array<std::uint64_t, Layers>; // layers' ids, 0 for none
    std::array<Ids, Slots> in_slot{};             // each draw inside a game's list: the memories it swapped, until submitted

    // A draw inside a game's list recorded in `slot`, swapping these layers' memories.
    void recorded(std::size_t slot, const Ids& layers) {
        if (slot < Slots) in_slot[slot] = layers;
    }
    // That draw's batch went to the queue: it runs, and its memories are as their swap says.
    void submitted(std::size_t slot) {
        if (slot < Slots) in_slot[slot] = {};
    }
    // The batch holding these draws (`batch`: each slot's recording, 0 none) goes to the queue: `call`, the DirectX
    // submission, is made with `lock` released, and the memories those draws swapped wait until it has returned (not for the
    // GPU). Let go of before the call, another thread could take the lock, see them waiting no more and put a later draw of
    // the same layer on the queue first (the review of #506). `lock` is held again when this returns.
    template <class Lock, class Call> void submit(Lock& lock, const std::array<std::uint64_t, Slots>& batch, Call&& call) {
        lock.unlock();
        call();
        lock.lock();
        for (std::size_t k = 0; k < Slots; ++k)
            if (batch[k]) submitted(k);
    }
    // That draw thrown away with its recording: its memories' history is not what their swap says.
    void thrown(std::size_t slot) {
        if (slot >= Slots) return;
        for (const auto id : in_slot[slot])
            if (const auto found = id ? by_layer.find(id) : by_layer.end(); found != by_layer.end()) found->second.fresh = true;
        in_slot[slot] = {};
    }
    // Whether layer `id`'s memory has a draw inside a game's list not yet submitted: then it is not drawn again until it is.
    bool waiting(std::uint64_t id) const {
        if (id == 0) return false;
        for (const auto& ids : in_slot)
            for (const auto one : ids)
                if (one == id) return true;
        return false;
    }
    // Only the memories `keep(id)` says, the others' textures given to `retire` (to be let go once the GPU is done with them).
    template <class Keep, class Retire> void keep_only(Keep&& keep, Retire&& retire) {
        for (auto it = by_layer.begin(); it != by_layer.end();) {
            if (keep(it->first)) {
                ++it;
                continue;
            }
            for (auto& texture : it->second.memory) retire(texture);
            it = by_layer.erase(it);
        }
    }
    // All of them (the world shader rests: none drawn, or the last one turned off).
    template <class Retire> void release_all(Retire&& retire) {
        keep_only([](std::uint64_t) { return false; }, retire);
        in_slot = {};
    }
};
} // namespace dingosdk::world_shader::detail
