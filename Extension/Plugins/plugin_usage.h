// What each plugin costs, a second at a time: measured by its VM and shown by the profiler.
#pragma once
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace dingosdk::plugin_usage {
inline constexpr std::size_t kept_seconds = 120;

struct Second { // one second of ticks
    float ms{};         // its average time a tick
    float longest_ms{}; // its longest tick
    float memory_mb{};  // its heap at the end
    float assets_mb{};  // the clips and sounds it holds, outside its heap
};
struct Plugin {
    std::string id;              // a lobby host's server copy ends "@server"
    std::string state, reason;   // as `plugin list` has them
    std::vector<Second> seconds; // the last kept_seconds, oldest first; none unless it is running
    float budget_ms{}, memory_limit_mb{}; // over either, it is stopped
    float load_ms{};             // its entry and load handlers, not in its ticks
};
using Plugins = std::vector<Plugin>;

namespace detail {
inline std::mutex mutex;
inline std::shared_ptr<const Plugins> latest = std::make_shared<Plugins>();
}
inline void publish(Plugins value) { // client thread, once a second while the profiler shows
    auto shared = std::make_shared<const Plugins>(std::move(value));
    std::lock_guard lock(detail::mutex);
    detail::latest = std::move(shared);
}
inline std::shared_ptr<const Plugins> latest() {
    std::lock_guard lock(detail::mutex);
    return detail::latest;
}

struct Totals { // all of them together over the last second
    float ms{}, memory_mb{};
    int stopped{};
    const Plugin* busiest{}; // one of `plugins`; none when nothing is running
};
inline Totals totals(const Plugins& plugins) {
    Totals sum;
    for (const auto& plugin : plugins) {
        sum.stopped += plugin.state == "stopped";
        if (plugin.seconds.empty()) continue;
        const auto& last = plugin.seconds.back();
        sum.ms += last.ms;
        sum.memory_mb += last.memory_mb;
        if (!sum.busiest || last.ms > sum.busiest->seconds.back().ms) sum.busiest = &plugin;
    }
    return sum;
}
}
