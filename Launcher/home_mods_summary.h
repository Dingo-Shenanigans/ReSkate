#pragma once

#include "Engine/Vfs/mod_list.h"
#include "Launcher/mods_watch.h"
#include "Launcher/thunderstore.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <utility>

// Home-screen mod summary cache and refresh controller.
//
// Keeps the home screen's enabled-mod count, MOD MANAGER tile status, and PLAY update prompt fresh
// without polling disk every few seconds:
// - Runs a summary scan on the first home-screen frame, after Mod Manager closes, after installs or
//   removals settle, when the Mods root changes, or when ModsWatch reports relevant filesystem changes.
// - Coalesces bursts with a bounded maximum wait so continuous unrelated writes can neither postpone
//   a real change indefinitely nor exceed the sustained scan rate limit.
// - Holds ordinary rescans while installs or removals are underway and refreshes once they settle.
// - Recomputes available updates in memory from the cached clean mod list when a successful
//   Thunderstore listing arrives, without rescanning disk or probing mods_root() while Mod Manager is open.
// - Never accepts a failed/malformed mods.json recovery list as a confirmed enabled count; retains the
//   last good summary when available and retries with bounded backoff.
namespace dingosdk::launcher_gui {

struct HomeModsSummaryInput {
    double time{};
    std::filesystem::path game_dir;
    bool mods_open{};
    bool mods_busy{};
    std::uint64_t store_generation{};
};

struct HomeModsSummaryView {
    std::size_t enabled{};
    std::size_t installed{};
    std::size_t pending{};
    std::string detail;
    std::string mark;
    bool mark_bad{};
};

template <typename Watch>
class BasicHomeModsSummary {
public:
    using Clock = typename Watch::Clock;
    using TimePoint = typename Watch::TimePoint;

    BasicHomeModsSummary() = default;
    template <typename... Args>
    explicit BasicHomeModsSummary(std::in_place_t, Args&&... args) : watch_(std::forward<Args>(args)...) {}

    template <typename ResolveRootFn, typename ScanModsFn, typename CountUpdatesFn>
    void step(const HomeModsSummaryInput& input, TimePoint watch_now,
              ResolveRootFn&& resolve_root_fn, ScanModsFn&& scan_mods_fn, CountUpdatesFn&& count_updates_fn) {
        // Record accepted Thunderstore listing replacements independently of whether the home screen
        // is currently visible, so Mod Manager staying open never loops on a stale comparison.
        if (input.store_generation != seen_store_generation_) {
            seen_store_generation_ = input.store_generation;
            store_dirty_ = true;
        }

        const bool closed_mods = was_open_ && !input.mods_open;
        const bool finished_busy = was_busy_ && !input.mods_busy;
        was_open_ = input.mods_open;
        was_busy_ = input.mods_busy;

        if (closed_mods || finished_busy) {
            mark_disk_dirty(input.time, /*immediate=*/true);
            root_dirty_ = true;
            if (issue_retry_active_) {
                issue_retry_count_ = 0;
                next_issue_retry_at_ = -1e9;
            }
        }

        // While Mod Manager is open, avoid probing mods_root() or running home-screen summary scans;
        // closing Mod Manager immediately refreshes the root and summary above.
        if (input.mods_open) return;

        // Avoid calling mods_root() (which stats ModData/ on disk) every frame while idle.
        const bool root_due = mods_root_dir_.empty() || mods_root_game_dir_ != input.game_dir ||
                              root_dirty_ || (input.time - mods_root_checked_ >= root_check_interval_);
        if (root_due) {
            mods_root_game_dir_ = input.game_dir;
            mods_root_dir_ = resolve_root_fn(input.game_dir);
            mods_root_checked_ = input.time;
            root_dirty_ = false;
        }

        if (watch_.configure(mods_root_dir_, watch_now)) {
            mark_disk_dirty(input.time, /*immediate=*/true);
            issue_retry_count_ = 0;
            next_issue_retry_at_ = -1e9;
        }

        const auto event = watch_.poll_event(watch_now);
        if (event != WatchEvent::none) {
            mark_disk_dirty(input.time, event == WatchEvent::root_changed);
            if (issue_retry_active_ && event == WatchEvent::root_changed) {
                issue_retry_count_ = 0;
                next_issue_retry_at_ = -1e9;
            }
        }

        // Hold ordinary home-screen rescans while installs/removals are underway so staging activity
        // does not repeatedly scan the Mods tree; finished_busy triggers one immediate scan once done.
        if (!input.mods_busy) {
            const bool initial_due = !summary_ready_;
            // Keep a slow 30 s safety scan even when the directory watch reports active: under
            // Wine/Proton/macOS (where inotify may be absent or omit pre-existing subdirectories)
            // and on network shares, ReadDirectoryChangesW can stay open without delivering edits.
            const bool watch_fallback = !issue_retry_active_ && (input.time - last_scan_at_ >= fallback_interval_);
            const bool issue_retry_due = issue_retry_active_ && (input.time >= next_issue_retry_at_);
            bool dirty_due = false;
            if (disk_dirty_) {
                if (disk_immediate_) {
                    dirty_due = true;
                } else {
                    const bool quiet = (input.time - last_dirty_at_) >= debounce_quiet_;
                    const bool max_wait = (input.time - first_dirty_at_) >= debounce_max_wait_;
                    const bool rate_ok = (last_watch_scan_at_ <= -1e8) ||
                                         ((input.time - last_watch_scan_at_) >= min_watch_scan_interval_);
                    dirty_due = (quiet || max_wait) && rate_ok;
                }
            }

            if (initial_due || watch_fallback || issue_retry_due || dirty_due) {
                const bool rate_counted = !initial_due && !disk_immediate_;
                const auto list = scan_mods_fn(mods_root_dir_.parent_path());
                last_scan_at_ = input.time;
                if (rate_counted) last_watch_scan_at_ = input.time;
                disk_dirty_ = false;
                disk_immediate_ = false;
                summary_ready_ = true;

                if (!list.issue.empty()) {
                    // Preserve the last good summary when available, while surfacing CHECK MODS so
                    // stale counts are visibly flagged while retries are outstanding. When there is
                    // no previous good summary yet, never present scan_mods()'s recovery list as
                    // confirmed enabled mods.
                    if (!has_good_summary_) {
                        cached_enabled_installed_.clear();
                        cached_installed_ = 0;
                        cached_enabled_ = 0;
                        cached_dropped_count_ = 0;
                        cached_first_dropped_.clear();
                        view_.enabled = 0;
                        view_.installed = 0;
                        view_.pending = 0;
                        view_.detail = "Could not read Mods or mods.json";
                        store_dirty_ = false;
                    }
                    view_.mark_bad = true;
                    view_.mark = "CHECK MODS";
                    constexpr std::array<double, 5> backoffs{1.0, 2.0, 5.0, 10.0, 30.0};
                    const double delay = backoffs[std::min(issue_retry_count_, backoffs.size() - 1)];
                    ++issue_retry_count_;
                    issue_retry_active_ = true;
                    next_issue_retry_at_ = input.time + delay;
                } else {
                    issue_retry_active_ = false;
                    issue_retry_count_ = 0;
                    next_issue_retry_at_ = -1e9;
                    has_good_summary_ = true;

                    cached_enabled_installed_.clear();
                    cached_installed_ = list.entries.size();
                    cached_enabled_ = 0;
                    cached_dropped_count_ = 0;
                    cached_first_dropped_.clear();
                    for (const auto& entry : list.entries) {
                        if (!entry.enabled) continue;
                        ++cached_enabled_;
                        cached_enabled_installed_[entry.mod.name] = entry.mod.version;
                        // A mod the game threw out of the merge is named here, so nobody has
                        // to wonder which one stopped working. (One left out for a conflict is
                        // no fault of its own: the mod manager shows it with the mod it lost to.)
                        const auto excluded = list.excluded.find(entry.mod.name);
                        const bool conflict = excluded != list.excluded.end() && !excluded->second.empty() &&
                                              excluded->second.front().starts_with("conflicts with ");
                        if ((excluded != list.excluded.end() && !conflict) || !entry.mod.outdated.empty()) {
                            if (cached_dropped_count_ == 0) cached_first_dropped_ = entry.mod.title;
                            ++cached_dropped_count_;
                        }
                    }
                    recompute_view(count_updates_fn);
                    store_dirty_ = false;
                }
            }
        }

        // Pure in-memory update recomputation when only the Thunderstore listing changed.
        if (store_dirty_ && has_good_summary_) {
            recompute_view(count_updates_fn);
            store_dirty_ = false;
        }
    }

    const HomeModsSummaryView& view() const noexcept { return view_; }
    const std::filesystem::path& mods_root_dir() const noexcept { return mods_root_dir_; }
    bool has_good_summary() const noexcept { return has_good_summary_; }
    bool issue_retry_active() const noexcept { return issue_retry_active_; }
    Watch& watch() noexcept { return watch_; }
    const Watch& watch() const noexcept { return watch_; }

private:
    void mark_disk_dirty(double now, bool immediate) noexcept {
        if (!disk_dirty_) {
            disk_dirty_ = true;
            first_dirty_at_ = now;
        }
        last_dirty_at_ = now;
        if (immediate) disk_immediate_ = true;
    }

    template <typename CountUpdatesFn>
    void recompute_view(CountUpdatesFn&& count_updates_fn) {
        const std::size_t pending = count_updates_fn(cached_enabled_installed_);
        view_.pending = pending;
        view_.enabled = cached_enabled_;
        view_.installed = cached_installed_;
        view_.mark_bad = issue_retry_active_ || cached_dropped_count_ > 0;
        view_.mark = issue_retry_active_ ? std::string("CHECK MODS")
                   : cached_dropped_count_ > 0 ? std::string("NOT LOADED")
                   : pending == 1 ? std::string("1 UPDATE")
                   : pending ? std::format("{} UPDATES", pending)
                   : std::string();
        view_.detail = cached_dropped_count_ == 1 ? cached_first_dropped_ + " did not load"
                     : cached_dropped_count_ > 1 ? std::format("{} mods did not load", cached_dropped_count_)
                     : cached_installed_ ? std::format("{} of {} enabled", cached_enabled_, cached_installed_)
                     : std::string("Browse and install from Thunderstore");
    }

    static constexpr double root_check_interval_ = 5.0;
    static constexpr double fallback_interval_ = 30.0;
    static constexpr double debounce_quiet_ = 0.35;
    static constexpr double debounce_max_wait_ = 1.5;
    static constexpr double min_watch_scan_interval_ = 5.0;

    Watch watch_{};
    std::filesystem::path mods_root_game_dir_;
    std::filesystem::path mods_root_dir_;
    double mods_root_checked_{-1e9};
    bool root_dirty_{true};

    bool summary_ready_{};
    bool has_good_summary_{};
    bool disk_dirty_{true};
    bool disk_immediate_{true};
    bool store_dirty_{};
    bool was_open_{};
    bool was_busy_{};
    std::uint64_t seen_store_generation_{};

    double first_dirty_at_{-1e9};
    double last_dirty_at_{-1e9};
    double last_scan_at_{-1e9};
    double last_watch_scan_at_{-1e9};

    bool issue_retry_active_{};
    std::size_t issue_retry_count_{};
    double next_issue_retry_at_{-1e9};

    thunderstore::Installed cached_enabled_installed_;
    std::size_t cached_installed_{};
    std::size_t cached_enabled_{};
    std::size_t cached_dropped_count_{};
    std::string cached_first_dropped_;
    HomeModsSummaryView view_{};
};

#ifdef _WIN32
using HomeModsSummary = BasicHomeModsSummary<ModsWatch>;
#endif

} // namespace dingosdk::launcher_gui
