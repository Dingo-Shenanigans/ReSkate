#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

// The command allocators of our own lists (world_shader.cpp), in rings: the shader's draw takes the next of its ring once
// a frame, and the copies (the world's depth with its body pass, snapshot_depth; a stencil finished separately,
// snapshot_stencil) take the next of a ring of their own. One shared ring went round four to six times a frame
// with an upscaler (the scene's stencil two or three times, the depth once or twice, the shader once): with the GPU two
// frames behind, the shader found the next one still in use and the frame went without it, every plugin's layer blinking
// out for a frame on 10 to 25% of frames at some camera angles (2026-12-09). Copies left without one leave the last copy
// standing (the last frame's depth, the last stencil). Kept apart from the D3D12 code so it can be tested without a GPU
// (Test/allocator_rings_tests.cpp).
namespace dingosdk::world_shader::detail {
// The shader's draw: one a frame, so it copes with fifteen frames queued on the GPU.
constexpr std::size_t shader_allocators = 16;
// The draws inside the game's own lists (draw_inside), in slots of their own (inside_slots.h).
constexpr std::size_t inside_draws = 4;
// The copies: up to five a frame with an upscaler, so 32 cope with five frames queued (sixteen ran out from three).
constexpr std::size_t copy_allocators = 32;

// vkd3d-proton calls Reset during CreateCommandList, before we know the list's
// address. We do know which allocator we gave it, and on which thread.
class CreatingList {
public:
    explicit CreatingList(const void* allocator) noexcept : previous(current) { current = allocator; }
    ~CreatingList() { current = previous; }
    CreatingList(const CreatingList&) = delete;
    CreatingList& operator=(const CreatingList&) = delete;

    static bool owns(const void* allocator) noexcept { return current && current == allocator; }

private:
    static inline thread_local const void* current{};
    const void* previous;
};

template <std::size_t N> struct AllocatorRing {
    // Each allocator's fence: the value its last list's batch signals (0 never used).
    std::array<std::uint64_t, N> fence{};

    // The next allocator, and whether it is free: the GPU is past its last list's fence (`completed`, the fence's value
    // reached). It is taken (take) only once its Reset succeeded.
    std::size_t peek() const { return next; }
    bool next_free(std::uint64_t completed) const { return completed >= fence[next]; }
    // The next one taken: which it is, and the ring moves on.
    std::size_t take() {
        const std::size_t at = next;
        next = (next + 1) % N;
        return at;
    }
    // The one taken last: what the draw just submitted was recorded with.
    std::size_t last() const { return (next + N - 1) % N; }
    // Its list's batch went to the queue, and signals `value` when the GPU is done with it.
    void fenced(std::size_t at, std::uint64_t value) { fence[at] = value; }
    void clear() {
        fence = {};
        next = 0;
    }

private:
    std::size_t next{};
};

// Where each list's views are in our descriptor heap, views_each a list: the shader's allocators' first, then the draws
// inside the game's lists, then the copies' allocators. A copy and a shader draw can hold the same allocator number at
// once, each in its own ring; their views stay apart so neither overwrites the other's while the GPU reads them.
constexpr std::size_t shader_views_part(std::size_t at) { return at; }
constexpr std::size_t inside_views_part(std::size_t slot) { return shader_allocators + slot; }
constexpr std::size_t copy_views_part(std::size_t at) { return shader_allocators + inside_draws + at; }
constexpr std::size_t views_parts = shader_allocators + inside_draws + copy_allocators;
static_assert(inside_views_part(0) == shader_views_part(shader_allocators - 1) + 1 && copy_views_part(0) == inside_views_part(inside_draws - 1) + 1 &&
              copy_views_part(copy_allocators - 1) + 1 == views_parts);
} // namespace dingosdk::world_shader::detail
