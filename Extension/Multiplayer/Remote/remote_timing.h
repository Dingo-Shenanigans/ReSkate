#pragma once
#include "Engine/Core/Log/logging.h"
#include "Extension/Multiplayer/Session/monotonic_clock.h"
#include "Extension/Multiplayer/Session/peer_slots.h"
#include <algorithm>
#include <optional>
#include <utility>

namespace dingosdk::multiplayer {
inline constexpr std::uint64_t slow_render_us = 50'000;

// Which slow frames get a line in the log. On a computer where every frame is one they would fill it, so
// there is at most a line a second, and it says what was left out since the last. Times are microseconds.
struct SlowFrameLine {
    bool slow{};             // this frame was
    unsigned skipped{};      // slow ones without a line of their own
    std::uint64_t slowest{}; // of those
};
class SlowFrames {
  public:
    // Every frame, slow or not, so that what was left out is said when no other slow one follows.
    std::optional<SlowFrameLine> frame(std::uint64_t took, std::uint64_t now) noexcept {
        const bool slow = took > slow_render_us;
        if (now < next_) {
            if (slow) {
                ++left_.skipped;
                left_.slowest = std::max(left_.slowest, took);
            }
            return {};
        }
        if (!slow && !left_.skipped) return {};
        auto line = std::exchange(left_, {});
        line.slow = slow;
        next_ = now + 1'000'000;
        return line;
    }

  private:
    std::uint64_t next_{};
    SlowFrameLine left_;
};

// Use the same stable peer slot as the native adapters. Include failed attempts and
// early returns, and do no formatting on the usual fast path.
class RemoteStep {
    const char *step_;
    std::uint64_t start_ = now_us();

  public:
    explicit RemoteStep(const char *step) noexcept : step_(step) {}
    RemoteStep(const RemoteStep &) = delete;
    RemoteStep &operator=(const RemoteStep &) = delete;
    ~RemoteStep() {
        const auto elapsed = now_us() - start_;
        if (elapsed > slow_render_us)
            logging::log(logging::Level::warning, logging::Channel::runtime,
                         "Multiplayer render: player={}, slot={}, {} took {:.2f} ms.", peer_player_id, peer_slot, step_,
                         static_cast<double>(elapsed) / 1000.0);
    }
};
} // namespace dingosdk::multiplayer
