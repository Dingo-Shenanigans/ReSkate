// What each plugin costs, a second at a time: measured by its VM, shown by the profiler, exported as CSV.
#pragma once
#include <cstddef>
#include <filesystem>
#include <format>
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

inline std::string csv(const Plugins& plugins) { // a row a second of each plugin
    std::string text = "plugin,seconds ago,ms a tick,longest ms,memory MB,clips and sounds MB\n";
    for (const auto& plugin : plugins) {
        std::string id;
        for (const char c : plugin.id) id.append(c == '"' ? 2 : 1, c);
        auto ago = plugin.seconds.size();
        for (const auto& second : plugin.seconds)
            text += std::format("\"{}\",{},{:.3f},{:.3f},{:.2f},{:.2f}\n", id, --ago, second.ms, second.longest_ms, second.memory_mb,
                                second.assets_mb);
    }
    return text;
}
struct Export { // the last CSV export
    std::filesystem::path path; // empty when none was started, or it could not be
    bool writing{}, failed{};
};
// Writes the latest to a new file in `folder` on a thread of its own: the profiler asks on the thread that presents frames.
// One at a time: while one is being written, that one is the answer.
Export start_export(const std::filesystem::path& folder);
Export last_export();
}
