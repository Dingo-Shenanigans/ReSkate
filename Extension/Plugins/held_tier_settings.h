#pragma once
#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dingosdk::plugins {

struct TierSettingOps {
    std::function<std::string(std::string_view key)> read;
    std::function<bool(std::string_view key, std::string_view value)> apply;
    std::function<bool(std::string_view key)> erase;
    std::function<void(bool urgent)> rebuild;
    std::function<bool()> mp_locked;
};

// Tracks live TierManager settings modified by plugins so unloading a plugin or
// entering a locked multiplayer session restores prior values even when the
// native TierManager caches reads until a deferred rebuild runs.
class HeldTierSettings {
public:
    static constexpr std::string_view kPresetKey = "Global Graphics Quality";
    static constexpr std::string_view kSimRateKey = "Target Simulation";
    static constexpr std::size_t kMaxExplicitPerPlugin = 32;

    static constexpr std::array<std::string_view, 14> kCascadedQualityKeys{{
        "Ambient Occlusion",
        "Antialiasing",
        "Depth of Field",
        "Effects Quality",
        "GI Grid",
        "GIBS",
        "Lighting",
        "Mesh Quality",
        "Motion Blur",
        "Post Process",
        "Scalablearchitecture",
        "Shadows",
        "Texture Filtering",
        "Texture Quality",
    }};

    explicit HeldTierSettings(TierSettingOps ops) : ops_(std::move(ops)) {}

    static bool is_locked_key(std::string_view key) noexcept {
        return key == kSimRateKey;
    }

    bool set(std::string_view plugin, std::string_view key, std::string_view value, std::string& error) {
        error.clear();
        const auto at = find(key);
        if (at != held_.end() && at->plugin != plugin) {
            error = at->plugin + " holds " + at->key;
            return false;
        }
        if (ops_.mp_locked && ops_.mp_locked() && is_locked_key(key)) {
            error = std::string(key) + " changes how the game plays, so it cannot be changed during a multiplayer session";
            return false;
        }
        const bool is_preset = (key == kPresetKey);
        if (is_preset) {
            for (const auto child_key : kCascadedQualityKeys) {
                const auto child = find(child_key);
                if (child != held_.end() && child->plugin != plugin) {
                    error = child->plugin + " holds " + child->key;
                    return false;
                }
            }
        }
        if ((at == held_.end() || at->cascaded) && explicit_count(plugin) >= kMaxExplicitPerPlugin) {
            error = "a plugin holds at most 32 tier settings";
            return false;
        }

        const std::string before = ops_.read(key);
        std::vector<Held> preset_snapshots;
        if (is_preset) {
            preset_snapshots.reserve(kCascadedQualityKeys.size());
            for (const auto child_key : kCascadedQualityKeys) {
                if (find(child_key) == held_.end()) {
                    preset_snapshots.push_back({
                        std::string(plugin),
                        std::string(child_key),
                        ops_.read(child_key),
                        {},
                        true,
                    });
                }
            }
        }

        if (!ops_.apply(key, value)) return false;

        // Store the validated target value directly instead of re-reading cached
        // Setting::current.key, which lags behind activeUserSettings until rebuild.
        if (at != held_.end()) {
            at->ours = std::string(value);
            at->cascaded = false;
        } else {
            held_.push_back({std::string(plugin), std::string(key), before, std::string(value), false});
        }
        for (auto& snap : preset_snapshots) {
            if (find(snap.key) == held_.end()) held_.push_back(std::move(snap));
        }
        return true;
    }

    void release(std::string_view plugin) {
        bool restored = false;
        // Restore Global Graphics Quality first so it does not re-cascade over
        // the individual settings restored immediately after it.
        for (auto it = held_.begin(); it != held_.end();) {
            if (it->plugin == plugin && it->key == kPresetKey) {
                restored = put_back(*it) || restored;
                it = held_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = held_.end(); it != held_.begin();) {
            --it;
            if (it->plugin == plugin) {
                restored = put_back(*it) || restored;
                it = held_.erase(it);
            }
        }
        if (restored && ops_.rebuild) ops_.rebuild(false);
    }

    void restore_locked() {
        bool restored = false;
        for (auto it = held_.begin(); it != held_.end();) {
            if (is_locked_key(it->key)) {
                restored = put_back(*it) || restored;
                it = held_.erase(it);
            } else {
                ++it;
            }
        }
        if (restored && ops_.rebuild) ops_.rebuild(true);
    }

private:
    struct Held {
        std::string plugin, key, found, ours;
        bool cascaded{};
    };

    std::vector<Held>::iterator find(std::string_view key) {
        return std::find_if(held_.begin(), held_.end(), [&](const Held& h) { return h.key == key; });
    }

    std::size_t explicit_count(std::string_view plugin) const {
        return static_cast<std::size_t>(std::count_if(held_.begin(), held_.end(),
            [&](const Held& h) { return h.plugin == plugin && !h.cascaded; }));
    }

    bool put_back(const Held& h) const {
        const std::string current = ops_.read(h.key);
        if (h.cascaded) {
            if (current == h.found) return false;
            if (!h.found.empty() && ops_.apply(h.key, h.found)) return true;
            return ops_.erase(h.key);
        }
        // Allow restore both after the deferred rebuild (current == ours) and
        // before it has flushed (current == found), while respecting user edits.
        if (current != h.ours && current != h.found) return false;
        if (!h.found.empty() && ops_.apply(h.key, h.found)) return true;
        return ops_.erase(h.key);
    }

    TierSettingOps ops_;
    std::vector<Held> held_;
};

} // namespace dingosdk::plugins
