#include "Extension/UI/Overlay/depth_candidates.h"

#include <array>
#include <cstdint>
#include <cstdio>

// Which depth of the world's size takes over once the world's own is gone (depth_candidates.h).
namespace {
using dingosdk::world_shader::detail::DepthCandidates;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

// The world's gone after frame 0: the frame one of those seen takes over in, and which, or 0 when none does in 400.
struct Taken {
    std::uint64_t frame{};
    const void* texture{};
};
template <class Frame> Taken run(Frame&& frame_of) {
    DepthCandidates candidates;
    for (std::uint64_t frame = 1; frame <= 400; ++frame)
        for (const void* texture : frame_of(frame))
            if (texture && candidates.seen(texture, frame, static_cast<unsigned>(frame - 1))) return {frame, texture};
    return {};
}
}

int main() {
    const int x[8]{};
    const void *const a = &x[0], *const b = &x[1], *const c = &x[2];
    {
        const auto t = run([&](std::uint64_t) { return std::array{a}; });
        expect(t.frame == 3 && t.texture == a, "one alone takes over in its third frame");
    }
    {
        const auto t = run([&](std::uint64_t) { return std::array{a, b}; });
        expect(t.frame == 3 && t.texture == a, "two in each frame: the first of them, as soon as one alone would");
    }
    {
        const auto t = run([&](std::uint64_t) { return std::array{a, b, a, c}; });
        expect(t.frame == 3 && t.texture == a, "one seen twice in a frame is counted once");
    }
    {
        const auto t = run([&](std::uint64_t f) { return std::array{f % 2 ? a : b}; });
        expect(t.frame == 5 && t.texture == a, "two that take turns: one of them, in its third frame");
    }
    {
        const auto t = run([&](std::uint64_t f) { return std::array{f % 4 == 1 ? a : nullptr, b}; });
        expect(t.texture == b, "one seen now and then does not stand in the way of the one in every frame");
    }
    {
        const auto t = run([&](std::uint64_t f) { return std::array{f % 4 == 1 ? a : nullptr}; });
        expect(t.frame == 0, "one seen now and then alone never takes over");
    }
    {
        DepthCandidates candidates;
        bool taken = false;
        for (std::uint64_t frame = 1; frame <= 400; ++frame) taken = candidates.seen(a, frame, frame % 2 ? 1u : 0u) || taken;
        expect(!taken, "while the world's own is still seen none takes its place");
        expect(!candidates.seen(a, 401, 2), "nor does one seen beside it all the while for a gap of two presents");
        expect(candidates.seen(a, 402, 8), "only once it is gone for longer");
        candidates.clear();
        expect(!candidates.seen(a, 403, 300), "forgotten: counted from the start");
    }
    {
        // (Made anew: the new one may be seen once or twice before the old one is missed.)
        DepthCandidates candidates;
        (void)candidates.seen(a, 1, 0);
        (void)candidates.seen(a, 2, 0);
        expect(!candidates.seen(a, 3, 1) && candidates.seen(a, 4, 2), "one made in its place takes over as soon as it is missed");
    }
    {
        // (More than there is room for, new ones all the time, and one that stays.)
        DepthCandidates candidates;
        const void* taken = nullptr;
        for (std::uint64_t frame = 1; frame <= 10 && !taken; ++frame) {
            if (candidates.seen(a, frame, 5)) taken = a;
            for (int i = 0; i < 4; ++i) (void)candidates.seen(reinterpret_cast<const void*>(std::uintptr_t{0x1000} + frame * 64 + static_cast<unsigned>(i)), frame, 5);
        }
        expect(taken == a, "the one that stays is not pushed out by ones seen once");
    }
    expect(!DepthCandidates{}.seen(nullptr, 1, 300), "nothing is no depth");
    if (failures == 0) std::printf("depth candidates: all passed\n");
    return failures == 0 ? 0 : 1;
}
