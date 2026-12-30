#pragma once
#include "Engine/Core/Log/logging.h"
#include "Extension/Multiplayer/Session/monotonic_clock.h"
#include "Extension/Multiplayer/Session/peer_slots.h"

namespace dingosdk::multiplayer {
inline constexpr std::uint64_t slow_render_us = 50'000;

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
