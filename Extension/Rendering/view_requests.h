#pragma once
#include "Engine/Game/UI/game_view.h"
#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace dingosdk::world_views {
// Client thread. Each plugin renews its zoom and its shift independently.
struct ViewRequest {
    ViewChange change;
    std::uint64_t at{};
    bool expired(std::uint64_t now) const noexcept { return now - at >= 300; }
};
using Requests = std::map<std::string, ViewRequest, std::less<>>;

class ViewRequests {
public:
    template <class Clock, class Prepare>
    void publish(Requests& zooms, Requests& shifts, bool playing, Clock clock, Prepare prepare) {
        const auto expire = [&](std::uint64_t now) {
            const auto stale = [now](const auto& entry) { return entry.second.expired(now); };
            std::erase_if(zooms, stale);
            std::erase_if(shifts, stale);
        };
        expire(clock());
        // Preparing the hook can suspend the game. Never hold the render lock across it.
        const bool ready = playing && (!zooms.empty() || !shifts.empty()) && prepare();
        if (ready) expire(clock());
        std::lock_guard lock(mutex);
        active.clear();
        if (!ready) return;
        active.reserve(zooms.size() + shifts.size());
        for (const auto& entry : zooms) active.push_back(entry.second);
        for (const auto& entry : shifts) active.push_back(entry.second);
    }

    // The game can keep building views while client updates are stalled. Combine only
    // contributions that are still current at this build, then clamp the result.
    template <class Clock>
    ViewChange current(Clock clock) const {
        std::lock_guard lock(mutex);
        const auto now = clock();
        ViewChange result;
        for (const auto& request : active) {
            if (request.expired(now)) continue;
            result.zoom *= request.change.zoom;
            for (std::size_t i = 0; i < 3; ++i) result.shift[i] += request.change.shift[i];
        }
        result.zoom = std::clamp(result.zoom, 0.25f, 2.0f);
        for (auto& v : result.shift) v = std::clamp(v, -2.0f, 2.0f);
        return result;
    }

private:
    mutable std::mutex mutex;
    std::vector<ViewRequest> active;
};

inline ViewRequests& view_requests() {
    static auto* value = new ViewRequests; // the list hook runs until the process exits
    return *value;
}
} // namespace dingosdk::world_views
