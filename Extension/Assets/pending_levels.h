#pragma once
#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

namespace dingosdk::live_mods {
// A live apply can finish while the client reads the previous apply's manifests. Keep the paths
// and the request to reload together until the client has read the current set successfully.
struct LevelManifests {
    std::vector<std::filesystem::path> paths;
    bool reload{};
};

class PendingLevels {
public:
    using Snapshot = std::shared_ptr<const LevelManifests>;

    void keep(std::vector<std::filesystem::path> paths, bool reload) {
        pending = std::make_shared<LevelManifests>(LevelManifests{std::move(paths), reload || (pending && pending->reload)});
    }
    Snapshot current() const noexcept { return pending; }
    bool finish(const Snapshot& read) noexcept {
        if (!read || read != pending) return false;
        pending.reset();
        return true;
    }

private:
    Snapshot pending;
};
}
