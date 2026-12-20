#pragma once
#include <array>
#include <atomic>
#include <cstdint>

// Menu presses that fall between two frames when multiple instances share the GPU.
// A sampling thread counts rising button edges (PressLatchSource) and each reader thread
// reports unseen edges as held for one read (or reads within hold_ms of it).
namespace dingosdk::splitscreen {

inline constexpr std::size_t kPressLatchButtons = 18; // XInput's 16 buttons, then LT and RT
inline constexpr std::uint64_t kPressLatchHoldMs = 5;
inline constexpr std::uint64_t kPressLatchIdleMs = 750;

struct PressLatchSource {
    std::array<std::atomic<std::uint32_t>, kPressLatchButtons> presses{};
    std::uint32_t previous{};

    void sample(std::uint32_t buttons) noexcept {
        const std::uint32_t rising = buttons & ~previous;
        previous = buttons;
        for (std::size_t i = 0; i < kPressLatchButtons; ++i) {
            if (rising & (1u << i)) presses[i].fetch_add(1, std::memory_order_relaxed);
        }
    }

    void reset() noexcept { previous = 0; }
};

struct PressLatchReader {
    std::array<std::uint32_t, kPressLatchButtons> seen{};
    std::array<std::uint64_t, kPressLatchButtons> shown_at{};
    std::uint64_t last_read{};
    bool primed{};

    [[nodiscard]] std::uint32_t apply(std::uint32_t buttons, const PressLatchSource& source, std::uint64_t now_ms,
                                      std::uint64_t hold_ms = kPressLatchHoldMs) noexcept {
        std::uint32_t result = buttons;
        if (primed && now_ms - last_read > kPressLatchIdleMs) primed = false;
        last_read = now_ms;
        for (std::size_t i = 0; i < kPressLatchButtons; ++i) {
            const auto count = source.presses[i].load(std::memory_order_relaxed);
            if (!primed) { seen[i] = count; shown_at[i] = 0; continue; }
            if (count != seen[i]) {
                seen[i] = count;
                shown_at[i] = now_ms ? now_ms : 1;
            }
            if (shown_at[i]) {
                if (now_ms - shown_at[i] < hold_ms) result |= 1u << i;
                else shown_at[i] = 0;
            }
        }
        primed = true;
        return result;
    }
};

} // namespace dingosdk::splitscreen
