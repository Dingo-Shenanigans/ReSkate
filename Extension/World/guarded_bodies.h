#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

// Guarded bodies: still bodies of ReSkate's own (owned_bodies' guarded collision copies) whose contacts with moving
// bodies are switched off in the game's contact pass everywhere except inside a keep region held for them
// (world_holes::Hole::keep_body). A slot each: owned_bodies writes them on the client thread; the contact pass reads them
// on a physics thread. A slot is a world and a body index; the world 0 is no body.
namespace dingosdk::guarded_bodies {
inline constexpr std::size_t most = 8;
inline std::array<std::atomic<std::uintptr_t>, most> worlds{}, states{};
inline std::array<std::atomic<std::uint32_t>, most> bodies{};
// How many slots hold a body: the contact pass looks at nothing while there are none.
inline std::atomic<std::uint32_t> held{0};

inline void recount() noexcept {
    std::uint32_t n = 0;
    for (const auto& w : worlds) n += w.load(std::memory_order_relaxed) ? 1u : 0u;
    held.store(n, std::memory_order_release);
}
// Client thread. A body is guarded from the moment it is set (its index and its world's state first, then its world).
// The state (the world's +0x28, which the contact pass reads too) tells a body of the same index in a world loaded
// anew at the same address apart: that one is not guarded.
inline void set(std::size_t slot, std::uintptr_t world, std::uintptr_t state, std::uint32_t body) noexcept {
    if (slot >= most) return;
    worlds[slot].store(0, std::memory_order_release);
    bodies[slot].store(body, std::memory_order_relaxed);
    states[slot].store(state, std::memory_order_relaxed);
    worlds[slot].store(world, std::memory_order_release);
    recount();
}
inline void clear(std::size_t slot) noexcept {
    if (slot >= most) return;
    worlds[slot].store(0, std::memory_order_release);
    recount();
}
// Any thread: whether that body of that world is guarded.
inline bool guarded(std::uintptr_t world, std::uintptr_t state, std::uint32_t body) noexcept {
    if (!world) return false;
    for (std::size_t i = 0; i < most; ++i)
        if (worlds[i].load(std::memory_order_acquire) == world && bodies[i].load(std::memory_order_relaxed) == body &&
            states[i].load(std::memory_order_relaxed) == state) return true;
    return false;
}
} // namespace dingosdk::guarded_bodies
