#pragma once

#include "Engine/Vfs/mod_list.h"
#include "Launcher/mod_manager.h"
#include "Launcher/thunderstore.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dingosdk::launcher_gui {

inline std::string ascii_fold_name(std::string_view text) {
    std::string out(text);
    for (auto& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return out;
}

// Everything in a mod's folder, as Explorer would count it, checking `cancelled`
// as it walks so a newer scan, uninstall, or launcher exit never waits on a huge tree.
template <class Cancelled>
inline std::uint64_t measure_folder_size(const std::filesystem::path& directory, Cancelled&& cancelled) noexcept {
    std::uint64_t total{};
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(
             directory, std::filesystem::directory_options::skip_permission_denied, error), end;
         it != end && !error; it.increment(error)) {
        if (cancelled()) return total;
        std::error_code ignored;
        if (it->is_regular_file(ignored) && !ignored) {
            const auto size = it->file_size(ignored);
            if (!ignored) total += size;
        }
    }
    return total;
}

// Removes cached sizes and selection marks for folders no longer present in `list` in O(N) time
// without copying folder names.
inline void prune_for_list(const mods::ModList& list,
                           std::map<std::string, std::uint64_t, std::less<>>& sizes,
                           std::set<std::string, std::less<>>& marked) {
    std::unordered_set<std::string_view> present;
    present.reserve(list.entries.size());
    for (const auto& entry : list.entries) present.insert(entry.mod.name);
    std::erase_if(sizes, [&](const auto& pair) { return !present.contains(pair.first); });
    std::erase_if(marked, [&](const std::string& name) { return !present.contains(name); });
}

// Asynchronous two-phase Mods folder scanner:
//   Phase 1 reads the mod list, skipped folders, conflict choices, and items left out, publishing
//           immediately so Mod Manager opens without blocking the UI thread.
//   Phase 2 measures recursive folder sizes in the background, aborting promptly if superseded,
//           excluded before a disk mutation, or shutting down.
class ModsScan {
public:
    struct ListSnapshot {
        std::uint64_t generation{};
        std::uint64_t disk_epoch{};
        std::filesystem::path root;
        mods::ModList list;
        std::vector<launcher_mods::SkippedFolder> skipped;
        std::set<std::pair<std::string, std::string>> conflict_choices;
        std::map<std::string, std::size_t, std::less<>> items_off;
    };

    struct SizesSnapshot {
        std::uint64_t generation{};
        std::filesystem::path root;
        std::map<std::string, std::uint64_t, std::less<>> sizes;
    };

    struct Ready {
        std::optional<ListSnapshot> list;
        std::optional<SizesSnapshot> sizes;
    };

    // RAII guard held across disk mutations (install, uninstall, skipped-folder moves).
    // While at least one Exclusion is held, the worker is guaranteed idle and cannot start a new scan.
    class Exclusion {
    public:
        Exclusion() = default;
        Exclusion(const Exclusion&) = delete;
        Exclusion& operator=(const Exclusion&) = delete;
        Exclusion(Exclusion&& other) noexcept : scan_(std::exchange(other.scan_, nullptr)) {}
        Exclusion& operator=(Exclusion&& other) noexcept {
            if (this != &other) {
                release();
                scan_ = std::exchange(other.scan_, nullptr);
            }
            return *this;
        }
        ~Exclusion() { release(); }

        void release() noexcept {
            if (auto* scan = std::exchange(scan_, nullptr)) scan->release_exclusion();
        }

        explicit operator bool() const noexcept { return scan_ != nullptr; }

    private:
        friend class ModsScan;
        explicit Exclusion(ModsScan* scan) noexcept : scan_(scan) {}
        ModsScan* scan_{};
    };

    using ListReader = std::function<ListSnapshot(const std::filesystem::path&, const std::function<bool()>&)>;
    using SizeReader = std::function<std::uint64_t(const std::filesystem::path&, const std::function<bool()>&)>;
    using FolderList = std::vector<std::pair<std::string, std::filesystem::path>>;

    ModsScan() = default;
    explicit ModsScan(ListReader list_reader, SizeReader size_reader = {})
        : list_reader_(std::move(list_reader)), size_reader_(std::move(size_reader)) {}

    ModsScan(const ModsScan&) = delete;
    ModsScan& operator=(const ModsScan&) = delete;

    ~ModsScan() { stop(); }

    void set_readers(ListReader list_reader, SizeReader size_reader = {}) {
        std::lock_guard lock(mutex_);
        list_reader_ = std::move(list_reader);
        size_reader_ = std::move(size_reader);
    }

    [[nodiscard]] bool has_reader() const noexcept {
        std::lock_guard lock(mutex_);
        return static_cast<bool>(list_reader_);
    }

    // Schedules a full two-phase scan on the background worker, coalescing rapid requests so only
    // the latest runs and discarding any older uncollected snapshots.
    std::uint64_t request(const std::filesystem::path& mods_root, bool measure_sizes = true,
                          std::uint64_t disk_epoch = 0) {
        std::unique_lock lock(mutex_);
        if (stop_.load(std::memory_order_acquire) || !list_reader_) return 0;
        const auto gen = wanted_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        list_ready_.reset();
        sizes_ready_.reset();
        requested_root_ = mods_root;
        requested_sizes_ = measure_sizes;
        requested_sizes_only_ = false;
        requested_disk_epoch_ = disk_epoch;
        requested_dirs_.clear();
        pending_gen_ = gen;
        if (!ensure_worker_locked()) {
            pending_gen_ = 0;
            return 0;
        }
        lock.unlock();
        wake_.notify_one();
        return gen;
    }

    // Schedules only Phase 2 (recursive folder sizes) for an already-read mod list without repeating Phase 1.
    std::uint64_t request_sizes(const std::filesystem::path& mods_root, FolderList dirs) {
        std::unique_lock lock(mutex_);
        if (stop_.load(std::memory_order_acquire)) return 0;
        const auto gen = wanted_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        list_ready_.reset();
        sizes_ready_.reset();
        requested_root_ = mods_root;
        requested_sizes_ = true;
        requested_sizes_only_ = true;
        requested_disk_epoch_ = 0;
        requested_dirs_ = std::move(dirs);
        pending_gen_ = gen;
        if (!ensure_worker_locked()) {
            pending_gen_ = 0;
            return 0;
        }
        lock.unlock();
        wake_.notify_one();
        return gen;
    }

    [[nodiscard]] std::uint64_t wanted_generation() const noexcept {
        return wanted_gen_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint64_t failed_generation() const noexcept {
        std::lock_guard lock(mutex_);
        return failed_gen_;
    }

    [[nodiscard]] bool busy() const noexcept {
        std::lock_guard lock(mutex_);
        return active_ || pending_gen_ != 0;
    }

    [[nodiscard]] bool busy_or_has_list() const noexcept {
        std::lock_guard lock(mutex_);
        return active_ || pending_gen_ != 0 || list_ready_.has_value();
    }

    // True while Phase 1 for `gen` is still queued, running, or waiting to be collected (and not cancelled).
    [[nodiscard]] bool is_list_alive(std::uint64_t gen) const noexcept {
        if (gen == 0 || is_cancelled(gen)) return false;
        std::lock_guard lock(mutex_);
        if (pending_gen_ == gen && !requested_sizes_only_) return true;
        if (active_ && active_gen_ == gen && active_in_phase1_) return true;
        if (list_ready_ && list_ready_->generation == gen) return true;
        return false;
    }

    // Atomically collects ready Phase 1 and Phase 2 snapshots under one lock.
    // A Phase 2 snapshot whose generation is ahead of `applied_gen` (and whose list has not been
    // collected here) is left queued so it is never prematurely discarded between polls.
    [[nodiscard]] Ready take_ready(std::uint64_t applied_gen) {
        std::lock_guard lock(mutex_);
        Ready out;
        if (list_ready_) {
            out.list = std::move(list_ready_);
            list_ready_.reset();
        }
        const auto effective_applied = out.list ? out.list->generation : applied_gen;
        if (sizes_ready_) {
            if (sizes_ready_->generation == effective_applied) {
                out.sizes = std::move(sizes_ready_);
                sizes_ready_.reset();
            } else if (sizes_ready_->generation < effective_applied) {
                sizes_ready_.reset();
            }
        }
        return out;
    }

    [[nodiscard]] std::optional<ListSnapshot> take_list() {
        std::lock_guard lock(mutex_);
        if (!list_ready_) return std::nullopt;
        auto out = std::move(list_ready_);
        list_ready_.reset();
        return out;
    }

    [[nodiscard]] std::optional<SizesSnapshot> take_sizes() {
        std::lock_guard lock(mutex_);
        if (!sizes_ready_) return std::nullopt;
        auto out = std::move(sizes_ready_);
        sizes_ready_.reset();
        return out;
    }

    // Non-blocking cancel: discards queued/uncollected snapshots and signals any in-flight scan to drop.
    void cancel() noexcept {
        std::lock_guard lock(mutex_);
        pending_gen_ = 0;
        list_ready_.reset();
        sizes_ready_.reset();
        advance_cancelled_to_wanted();
    }

    // Cancels any queued or in-flight scan and waits up to `timeout` for the worker to become idle.
    // Returns a truthy Exclusion guard only when the worker actually became idle; while held, no
    // new scan can start. Returns an empty (falsy) Exclusion on timeout so callers refuse to mutate.
    [[nodiscard]] Exclusion acquire_exclusion(std::chrono::milliseconds timeout = std::chrono::seconds(10)) noexcept {
        std::unique_lock lock(mutex_);
        ++exclusions_;
        pending_gen_ = 0;
        list_ready_.reset();
        sizes_ready_.reset();
        advance_cancelled_to_wanted();
        const bool idle = idle_cv_.wait_for(lock, timeout, [&] { return !active_; });
        if (!idle) {
            --exclusions_;
            const bool should_wake = exclusions_ == 0 && pending_gen_ != 0;
            lock.unlock();
            if (should_wake) wake_.notify_one();
            return Exclusion{};
        }
        return Exclusion{this};
    }

    [[nodiscard]] bool cancel_and_wait(std::chrono::milliseconds timeout = std::chrono::seconds(10)) noexcept {
        auto guard = acquire_exclusion(timeout);
        return static_cast<bool>(guard);
    }

    void stop() noexcept {
        {
            std::lock_guard lock(mutex_);
            stop_.store(true, std::memory_order_release);
            pending_gen_ = 0;
            list_ready_.reset();
            sizes_ready_.reset();
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

private:
    void release_exclusion() noexcept {
        std::unique_lock lock(mutex_);
        if (exclusions_ > 0) --exclusions_;
        const bool should_wake = exclusions_ == 0 && pending_gen_ != 0;
        lock.unlock();
        if (should_wake) wake_.notify_one();
    }

    bool ensure_worker_locked() {
        if (worker_.joinable()) return true;
        try {
            worker_ = std::thread([this] { run(); });
            return true;
        } catch (const std::system_error&) {
            return false;
        }
    }

    void advance_cancelled_to_wanted() noexcept {
        const auto current = wanted_gen_.load(std::memory_order_acquire);
        auto prev = cancelled_gen_.load(std::memory_order_acquire);
        while (prev < current && !cancelled_gen_.compare_exchange_weak(prev, current, std::memory_order_acq_rel)) {}
    }

    [[nodiscard]] bool is_cancelled(std::uint64_t gen) const noexcept {
        return stop_.load(std::memory_order_acquire) ||
               wanted_gen_.load(std::memory_order_acquire) != gen ||
               cancelled_gen_.load(std::memory_order_acquire) >= gen;
    }

    void run() {
        for (;;) {
            std::filesystem::path root;
            std::uint64_t gen{};
            std::uint64_t disk_epoch{};
            bool measure_sizes{};
            bool sizes_only{};
            FolderList dirs;
            ListReader list_reader;
            SizeReader size_reader;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] {
                    return stop_.load(std::memory_order_acquire) || (exclusions_ == 0 && pending_gen_ != 0);
                });
                if (stop_.load(std::memory_order_acquire)) break;
                gen = pending_gen_;
                pending_gen_ = 0;
                root = requested_root_;
                disk_epoch = requested_disk_epoch_;
                measure_sizes = requested_sizes_;
                sizes_only = requested_sizes_only_;
                if (sizes_only) dirs = std::move(requested_dirs_);
                list_reader = list_reader_;
                size_reader = size_reader_;
                active_ = true;
                active_gen_ = gen;
                active_in_phase1_ = !sizes_only;
            }
            const std::function<bool()> check_cancel = [this, gen] { return is_cancelled(gen); };
            try {
                if (!sizes_only && !check_cancel() && list_reader) {
                    auto list_snap = list_reader(root, check_cancel);
                    list_snap.generation = gen;
                    list_snap.disk_epoch = disk_epoch;
                    list_snap.root = root;
                    if (measure_sizes && !check_cancel()) {
                        dirs.reserve(list_snap.list.entries.size());
                        for (const auto& entry : list_snap.list.entries)
                            dirs.emplace_back(entry.mod.name, entry.mod.directory);
                    }
                    std::lock_guard lock(mutex_);
                    active_in_phase1_ = false;
                    if (!is_cancelled(gen)) list_ready_ = std::move(list_snap);
                } else {
                    std::lock_guard lock(mutex_);
                    active_in_phase1_ = false;
                }
                if (measure_sizes && !check_cancel()) {
                    SizesSnapshot sizes_snap;
                    sizes_snap.generation = gen;
                    sizes_snap.root = root;
                    for (const auto& [name, dir] : dirs) {
                        if (check_cancel()) break;
                        sizes_snap.sizes[name] = size_reader
                            ? size_reader(dir, check_cancel)
                            : measure_folder_size(dir, check_cancel);
                    }
                    if (!is_cancelled(gen)) {
                        std::lock_guard lock(mutex_);
                        if (!is_cancelled(gen)) sizes_ready_ = std::move(sizes_snap);
                    }
                }
            } catch (...) {
                std::lock_guard lock(mutex_);
                active_in_phase1_ = false;
                if (!is_cancelled(gen)) failed_gen_ = gen;
            }
            {
                std::lock_guard lock(mutex_);
                active_ = false;
                active_gen_ = 0;
                active_in_phase1_ = false;
            }
            idle_cv_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_cv_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<std::uint64_t> wanted_gen_{0};
    std::atomic<std::uint64_t> cancelled_gen_{0};
    std::filesystem::path requested_root_;
    std::uint64_t requested_disk_epoch_{0};
    bool requested_sizes_{true};
    bool requested_sizes_only_{false};
    FolderList requested_dirs_;
    std::uint64_t pending_gen_{0};
    std::uint64_t failed_gen_{0};
    int exclusions_{0};
    bool active_{false};
    std::uint64_t active_gen_{0};
    bool active_in_phase1_{false};
    ListReader list_reader_;
    SizeReader size_reader_;
    std::optional<ListSnapshot> list_ready_;
    std::optional<SizesSnapshot> sizes_ready_;
};

// A mod that finished installing during an active download batch, kept visible to dependency
// resolution and GET MODS until a post-install ModsScan snapshot covering `disk_epoch` lands.
struct CompletedInstall {
    std::string folder;
    std::string version;
    std::uint64_t disk_epoch{};
};

// Merges `list` with in-batch `completed` installs using case-insensitive folder matching so a
// completed install or update immediately supersedes the pre-batch version.
inline thunderstore::Installed effective_installed_versions(
    const mods::ModList& list,
    const std::vector<CompletedInstall>& completed,
    bool enabled_only = false) {
    thunderstore::Installed installed;
    std::map<std::string, std::string, std::less<>> canonical_by_folded;
    std::set<std::string, std::less<>> disabled_in_list;
    for (const auto& entry : list.entries) {
        const auto folded = ascii_fold_name(entry.mod.name);
        if (!entry.enabled) disabled_in_list.insert(folded);
        if (entry.enabled || !enabled_only) {
            installed[entry.mod.name] = entry.mod.version;
            canonical_by_folded[folded] = entry.mod.name;
        }
    }
    for (const auto& done : completed) {
        if (done.folder.empty()) continue;
        const auto folded = ascii_fold_name(done.folder);
        if (enabled_only && disabled_in_list.contains(folded)) continue;
        if (const auto existing = canonical_by_folded.find(folded); existing != canonical_by_folded.end()) {
            if (existing->second != done.folder) installed.erase(existing->second);
            existing->second = done.folder;
        } else {
            canonical_by_folded.emplace(folded, done.folder);
        }
        installed[done.folder] = done.version;
    }
    return installed;
}

// Like effective_installed_versions, also aliasing case-insensitive matches onto Thunderstore's
// canonical folder spelling (`thunderstore::folder_for`) so browser rows and updates match.
inline thunderstore::Installed effective_installed_for_store(
    const mods::ModList& list,
    const std::vector<CompletedInstall>& completed,
    std::span<const thunderstore::Package> listing,
    bool enabled_only = false) {
    auto installed = effective_installed_versions(list, completed, enabled_only);
    std::map<std::string, std::string, std::less<>> version_of;
    for (const auto& [folder, version] : installed) version_of.emplace(ascii_fold_name(folder), version);
    for (const auto& known : listing) {
        const auto folder = thunderstore::folder_for(known.full_name);
        if (installed.contains(folder)) continue;
        if (const auto found = version_of.find(ascii_fold_name(folder)); found != version_of.end())
            installed.emplace(folder, found->second);
    }
    return installed;
}

struct StoreInstallPlan {
    std::vector<thunderstore::Package> to_queue;
    std::vector<std::pair<std::string, std::vector<std::string>>> brought;
};

// Plans which Thunderstore packages to queue and which new dependencies each requested pack brings
// in, accounting for mods already on disk, mods completed earlier in the current batch, and jobs
// still queued/running.
inline StoreInstallPlan plan_store_install(
    std::span<const thunderstore::Package> requested,
    std::span<const thunderstore::Package> listing,
    const mods::ModList& list,
    const std::vector<CompletedInstall>& completed,
    const std::set<std::string, std::less<>>& active_queued) {
    StoreInstallPlan plan;
    const auto have = effective_installed_versions(list, completed, false);
    std::set<std::string, std::less<>> had;
    std::map<std::string, std::string, std::less<>> version_of;
    for (const auto& [folder, version] : have) {
        const auto folded = ascii_fold_name(folder);
        had.insert(folded);
        version_of.emplace(folded, version);
    }
    std::map<std::string, std::string, std::less<>> completed_version_of;
    for (const auto& done : completed)
        if (!done.folder.empty()) completed_version_of[ascii_fold_name(done.folder)] = done.version;

    auto installed = have;
    for (const auto& known : listing) {
        const auto folder = thunderstore::folder_for(known.full_name);
        if (installed.contains(folder)) continue;
        if (const auto found = version_of.find(ascii_fold_name(folder)); found != version_of.end())
            installed.emplace(folder, found->second);
    }

    std::set<std::string, std::less<>> queued(active_queued.begin(), active_queued.end());
    for (const auto& package : requested) {
        const auto req_folder = thunderstore::folder_for(package.full_name);
        // Do not re-download a package that already finished installing at the same or newer
        // version during this batch before the post-batch disk scan lands.
        if (const auto done_it = completed_version_of.find(ascii_fold_name(req_folder));
            done_it != completed_version_of.end() &&
            !done_it->second.empty() &&
            !package.versions.empty() &&
            thunderstore::compare_versions(done_it->second, package.latest().number) >= 0) {
            continue;
        }
        std::vector<std::string> brings;
        for (auto& needed : thunderstore::with_dependencies(package, listing, installed)) {
            const auto folder = thunderstore::folder_for(needed.full_name);
            if (needed.full_name != package.full_name && !had.contains(ascii_fold_name(folder)))
                brings.push_back(folder);
            if (!queued.insert(needed.full_name).second) continue;
            plan.to_queue.push_back(std::move(needed));
        }
        if (!brings.empty()) plan.brought.emplace_back(req_folder, std::move(brings));
    }
    return plan;
}

// Tracks monotonic disk-change / refresh epochs so:
//   - Local order rewrites cannot run while a Phase 1 replacement list is outstanding.
//   - Profile settlement waits until a post-install Phase 1 snapshot actually lands.
//   - An interrupted or failed subsequent batch never loses an earlier batch's refresh obligation.
//   - Local edits during Phase 2 never cancel folder-size measurement.
struct ModsScanState {
    bool scanned{};
    std::uint64_t disk_epoch{};
    std::uint64_t applied_disk_epoch{};
    std::uint64_t sizes_epoch{};
    std::uint64_t applied_sizes_epoch{};
    std::uint64_t applied_gen{};
    std::uint64_t launched_gen{};
    std::uint64_t launched_epoch{};
    std::uint64_t launched_sizes_gen{};
    std::uint64_t launched_sizes_epoch{};
    bool scan_pending{};
    bool scan_list_pending{};
    std::vector<CompletedInstall> completed_installs;

    [[nodiscard]] bool list_refresh_requested() const noexcept {
        return applied_disk_epoch < disk_epoch;
    }

    [[nodiscard]] bool list_refresh_outstanding() const noexcept {
        return !scanned || applied_disk_epoch < disk_epoch;
    }

    [[nodiscard]] bool sizes_refresh_needed() const noexcept {
        return scanned && applied_disk_epoch >= disk_epoch && sizes_epoch > applied_sizes_epoch;
    }

    [[nodiscard]] bool can_rewrite_order() const noexcept {
        return scanned && applied_disk_epoch >= disk_epoch;
    }

    [[nodiscard]] bool settled_at(std::uint64_t required_epoch) const noexcept {
        return scanned && applied_disk_epoch >= required_epoch && applied_disk_epoch >= disk_epoch;
    }

    // Records that on-disk Mods/ state changed (or an explicit Refresh was requested) and must be
    // reflected in a Phase 1 scan launched after this point.
    std::uint64_t note_disk_change(bool sizes = true) noexcept {
        ++disk_epoch;
        if (sizes) sizes_epoch = disk_epoch;
        scan_list_pending = true;
        scan_pending = true;
        return disk_epoch;
    }

    // Records a mod that finished installing in an active batch so dependency resolution and GET MODS
    // see it until a Phase 1 scan covering this epoch lands.
    std::uint64_t record_completed_install(std::string folder, std::string version) {
        const auto epoch = note_disk_change(true);
        if (folder.empty()) return epoch;
        const auto folded = ascii_fold_name(folder);
        for (auto& existing : completed_installs) {
            if (ascii_fold_name(existing.folder) == folded) {
                existing.folder = std::move(folder);
                existing.version = std::move(version);
                existing.disk_epoch = epoch;
                return epoch;
            }
        }
        completed_installs.push_back({std::move(folder), std::move(version), epoch});
        return epoch;
    }

    // Marks a synchronous Phase 1 list read as applied (used by the synchronous `scan()` fallback).
    std::uint64_t mark_sync_applied(bool want_sizes = true) noexcept {
        ++disk_epoch;
        applied_disk_epoch = disk_epoch;
        if (want_sizes) sizes_epoch = disk_epoch;
        else applied_sizes_epoch = sizes_epoch;
        scanned = true;
        launched_gen = 0;
        launched_epoch = disk_epoch;
        launched_sizes_gen = 0;
        launched_sizes_epoch = 0;
        scan_list_pending = false;
        std::erase_if(completed_installs, [&](const CompletedInstall& item) {
            return applied_disk_epoch >= item.disk_epoch;
        });
        return disk_epoch;
    }

    void on_list_applied(std::uint64_t gen, std::uint64_t snap_epoch) {
        scanned = true;
        applied_gen = gen;
        if (snap_epoch > applied_disk_epoch) applied_disk_epoch = snap_epoch;
        std::erase_if(completed_installs, [&](const CompletedInstall& item) {
            return applied_disk_epoch >= item.disk_epoch;
        });
        scan_list_pending = list_refresh_outstanding();
    }

    void on_sizes_applied() noexcept {
        if (applied_disk_epoch > applied_sizes_epoch) applied_sizes_epoch = applied_disk_epoch;
        if (sizes_epoch > applied_sizes_epoch && applied_disk_epoch >= sizes_epoch)
            applied_sizes_epoch = sizes_epoch;
    }

    void request(ModsScan& scan, const std::filesystem::path& root, bool mutating, bool measure_sizes = true) {
        note_disk_change(measure_sizes);
        if (!mutating) launch_if_needed(scan, root);
    }

    // Only auto-launches Phase 1 when an explicit scan or disk mutation advanced `disk_epoch`
    // beyond `applied_disk_epoch` — never merely because `scanned` is false (e.g. startup or
    // after closing Mod Manager on the home screen).
    bool launch_if_needed(ModsScan& scan, const std::filesystem::path& root) {
        if (!list_refresh_requested()) return false;
        const bool alive = launched_epoch == disk_epoch && scan.is_list_alive(launched_gen);
        const bool failed_same = launched_epoch == disk_epoch && launched_gen != 0 &&
                                 scan.failed_generation() == launched_gen;
        if (alive || failed_same) return false;
        const bool sizes = sizes_epoch > applied_sizes_epoch;
        const auto target_epoch = disk_epoch;
        const auto gen = scan.request(root, sizes, target_epoch);
        if (gen != 0) {
            launched_gen = gen;
            launched_epoch = target_epoch;
            scan_list_pending = true;
            scan_pending = true;
            return true;
        }
        return false;
    }

    // Restarts Phase 2 folder-size measurement without re-running Phase 1 when Phase 1 already
    // landed for the current epoch but Phase 2 was cancelled by a failed/aborted mutation.
    template <class DirsProvider>
    bool launch_sizes_if_needed(ModsScan& scan, const std::filesystem::path& root, DirsProvider&& dirs_provider) {
        if (!sizes_refresh_needed() || scan.busy() || root.empty()) return false;
        const bool failed_same = launched_sizes_epoch == sizes_epoch && launched_sizes_gen != 0 &&
                                 scan.failed_generation() == launched_sizes_gen;
        if (failed_same) return false;
        auto dirs = dirs_provider();
        if (dirs.empty()) {
            applied_sizes_epoch = sizes_epoch;
            return false;
        }
        const auto gen = scan.request_sizes(root, std::move(dirs));
        if (gen != 0) {
            applied_gen = gen;
            launched_sizes_gen = gen;
            launched_sizes_epoch = sizes_epoch;
            scan_pending = true;
            return true;
        }
        return false;
    }

    // Pumps the background scanner: launches any required scan when no disk mutation is running,
    // and atomically collects + applies ready Phase 1 and Phase 2 snapshots.
    template <class ApplyList, class ApplySizes, class DirsProvider>
    void pump(ModsScan& scan, const std::filesystem::path& root, bool mutating, bool hold_list,
              ApplyList&& on_list, ApplySizes&& on_sizes, DirsProvider&& dirs_provider) {
        if (!mutating) launch_if_needed(scan, root);
        const auto wanted = scan.wanted_generation();
        if (!hold_list) {
            auto ready = scan.take_ready(applied_gen);
            if (ready.list && ready.list->root == root && ready.list->generation == wanted) {
                const auto gen = ready.list->generation;
                const auto snap_epoch = ready.list->disk_epoch;
                on_list(std::move(*ready.list));
                on_list_applied(gen, snap_epoch);
            }
            if (ready.sizes && ready.sizes->root == root &&
                ready.sizes->generation == applied_gen &&
                ready.sizes->generation == wanted) {
                on_sizes(std::move(*ready.sizes));
                on_sizes_applied();
            }
        }
        // If an applied snapshot belonged to an older epoch than `disk_epoch`, kick off the newer one now;
        // otherwise if Phase 2 sizes were interrupted after Phase 1 landed, restart Phase 2 only.
        if (!mutating) {
            if (!launch_if_needed(scan, root)) launch_sizes_if_needed(scan, root, dirs_provider);
        }
        scan_list_pending = list_refresh_outstanding();
        scan_pending = list_refresh_requested() || scan.busy();
    }

    template <class ApplyList, class ApplySizes>
    void pump(ModsScan& scan, const std::filesystem::path& root, bool mutating, bool hold_list,
              ApplyList&& on_list, ApplySizes&& on_sizes) {
        pump(scan, root, mutating, hold_list,
             std::forward<ApplyList>(on_list),
             std::forward<ApplySizes>(on_sizes),
             [] { return ModsScan::FolderList{}; });
    }
};

// Runs a disk-mutating operation only while holding a ModsScan::Exclusion so no background scan
// has mod files open during the mutation. Returns false (without running `operation`) if the
// scanner did not become idle within `timeout`.
template <class Operation>
inline bool run_with_scan_exclusion(ModsScan& scan, std::chrono::milliseconds timeout, Operation&& operation) {
    auto exclusion = scan.acquire_exclusion(timeout);
    if (!exclusion) return false;
    operation();
    return true;
}

} // namespace dingosdk::launcher_gui
