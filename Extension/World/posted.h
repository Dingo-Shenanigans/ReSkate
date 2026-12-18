#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace dingosdk {
// What one thread leaves for others, plain data (doorways.cpp, world_holes.cpp): three copies; the one thread that
// writes fills the one after the newest and then names it; a reader copies the newest, again when two more were named
// while it read (the one it read may have been filled anew under it).
template<class T> struct Posted {
    static_assert(std::is_trivially_copyable_v<T>, "copied while it may be written: plain bytes only");
    T slots[3]{};
    std::atomic<std::uint64_t> newest{0};
    // False when nothing was posted yet, or the writer kept filling the copy being read. `number`: which post was read
    // (counted from 1), as `newest` names it.
    bool read(T& out, std::uint64_t* number = nullptr) const noexcept {
        for (int tries = 0; tries < 4; ++tries) {
            const auto g = newest.load(std::memory_order_acquire);
            if (!g) return false;
            std::memcpy(&out, &slots[g % 3], sizeof(T));
            std::atomic_thread_fence(std::memory_order_acquire);
            if (newest.load(std::memory_order_relaxed) - g < 2) {
                if (number) *number = g;
                return true;
            }
        }
        return false;
    }
    void post(const T& value) noexcept {
        const auto g = newest.load(std::memory_order_relaxed) + 1;
        // (The slot's writes kept after the last post's: a reader that took that one never sees this one torn.)
        std::atomic_thread_fence(std::memory_order_release);
        std::memcpy(&slots[g % 3], &value, sizeof(T));
        newest.store(g, std::memory_order_release);
    }
};
} // namespace dingosdk
