#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <Windows.h>
#endif

// Lightweight directory change watcher for the Mods folder so the home screen does not rescan disk
// every few seconds while idle. Watches both the Mods tree (when present) and its parent directory
// so creating, deleting, renaming, or replacing Mods is caught without getting stuck on the old dir.
namespace dingosdk::launcher_gui {

struct DirIdentity {
    std::uint64_t volume{};
    std::uint64_t file_id_high{};
    std::uint64_t file_id_low{};
    bool valid{};

    bool operator==(const DirIdentity& other) const noexcept = default;
};

enum class WatchPollStatus {
    none,
    relevant_change,
    ignored_change,
    failed
};

enum class WatchEvent {
    none,
    content_changed,
    root_changed
};

// Returns false for generated/staging dot-folders and auxiliary dot-files directly under Mods/
// (.reskate, .reskate_plugin_data, .reskate-install, .reskate-pending, etc.) that scan_mods() ignores,
// while preserving .reskate-excluded.json, mods.json, and all mod folders (including dot-files inside
// a mod folder such as Team-Mod/.reskate-studio-patch).
template <typename CharT>
bool is_relevant_mods_change(std::basic_string_view<CharT> relative_path) noexcept {
    while (!relative_path.empty() && (relative_path.front() == CharT('\\') || relative_path.front() == CharT('/')))
        relative_path.remove_prefix(1);
    if (relative_path.empty()) return true;

    std::size_t sep = relative_path.size();
    for (std::size_t i = 0; i < relative_path.size(); ++i) {
        if (relative_path[i] == CharT('\\') || relative_path[i] == CharT('/')) {
            sep = i;
            break;
        }
    }
    const auto top = relative_path.substr(0, sep);
    if (top.empty()) return true;
    if (top.front() != CharT('.')) return true;
    if (sep != relative_path.size()) return false;

    constexpr std::string_view exclusions = ".reskate-excluded.json";
    if (top.size() != exclusions.size()) return false;
    for (std::size_t i = 0; i < exclusions.size(); ++i) {
        const auto ch = top[i];
        const char lower = (ch >= CharT('A') && ch <= CharT('Z'))
            ? static_cast<char>(ch - CharT('A') + CharT('a'))
            : (ch <= CharT(0x7F) ? static_cast<char>(ch) : '\0');
        if (lower != exclusions[i]) return false;
    }
    return true;
}

template <typename Backend>
class BasicModsWatch {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    BasicModsWatch() = default;
    explicit BasicModsWatch(Backend backend) : backend_(std::move(backend)) {}
    ~BasicModsWatch() { reset(); }
    BasicModsWatch(const BasicModsWatch&) = delete;
    BasicModsWatch& operator=(const BasicModsWatch&) = delete;

    // Configures the target Mods folder. Returns true if the target changed (callers should refresh
    // their summary so pre-existing files aren't missed).
    bool configure(const std::filesystem::path& mods_folder, TimePoint now = Clock::now()) {
        if (mods_folder == mods_folder_) return false;
        const bool was_active = active();
        mods_folder_ = mods_folder;
        next_retry_ = {};
        next_identity_check_ = {};
        consecutive_failures_ = 0;
        pending_recovery_notify_ = false;
        reopen(now);
        return !mods_folder_.empty() || was_active;
    }

    // Non-blocking check returning whether content changed, the Mods root itself appeared/disappeared/
    // was replaced/recovered coverage, or nothing relevant happened.
    WatchEvent poll_event(TimePoint now = Clock::now()) {
        if (mods_folder_.empty()) return WatchEvent::none;
        WatchEvent result = WatchEvent::none;
        const auto merge = [&](WatchEvent ev) {
            if (ev == WatchEvent::root_changed) result = WatchEvent::root_changed;
            else if (ev == WatchEvent::content_changed && result == WatchEvent::none) result = WatchEvent::content_changed;
        };

        // 1. Poll the companion parent watch first so creating, deleting, renaming, or replacing Mods
        //    is noticed promptly instead of continuing to watch an old renamed directory.
        if (backend_.parent_valid(parent_handle_)) {
            const auto pstatus = backend_.poll_parent(parent_handle_);
            if (pstatus == WatchPollStatus::failed) {
                backend_.close_parent(parent_handle_);
                next_retry_ = now + failure_backoff();
                if (verify_or_reconcile_mods(now)) merge(WatchEvent::root_changed);
                if (!backend_.mods_valid(mods_handle_)) return result;
            } else if (pstatus == WatchPollStatus::relevant_change) {
                if (verify_or_reconcile_mods(now)) merge(WatchEvent::root_changed);
            } else if (!backend_.mods_valid(mods_handle_) && active()) {
                // Parent-only watch polled cleanly after recovery.
                consecutive_failures_ = 0;
                if (pending_recovery_notify_) {
                    pending_recovery_notify_ = false;
                    merge(WatchEvent::content_changed);
                }
            }
        }

        // 2. Poll the recursive Mods watch (if open).
        if (backend_.mods_valid(mods_handle_)) {
            const auto mstatus = backend_.poll_mods(mods_handle_);
            if (mstatus == WatchPollStatus::failed) {
                const auto prior_id = watched_id_;
                backend_.close_mods(mods_handle_);
                watched_id_ = {};
                const bool still_exists = backend_.is_directory(mods_folder_);
                mods_exists_without_watch_ = still_exists;
                next_retry_ = now + failure_backoff();
                if (!still_exists) return WatchEvent::root_changed;
                const auto current_id = backend_.directory_identity(mods_folder_);
                if (prior_id.valid && current_id.valid && current_id != prior_id) return WatchEvent::root_changed;
                return result;
            }
            consecutive_failures_ = 0;
            if (pending_recovery_notify_) {
                pending_recovery_notify_ = false;
                merge(WatchEvent::content_changed);
            }
            if (mstatus == WatchPollStatus::relevant_change) {
                merge(WatchEvent::content_changed);
            }
            // When the companion parent watch could not be opened alongside mods_handle_, verify the
            // watched directory's identity periodically so rename/delete/replace still recovers.
            if (!backend_.parent_valid(parent_handle_) &&
                (next_identity_check_ == TimePoint{} || now >= next_identity_check_)) {
                next_identity_check_ = now + retry_interval_;
                if (verify_or_reconcile_mods(now)) merge(WatchEvent::root_changed);
            }
        }

        // 3. Retry when coverage is incomplete (no watch, recursive watch failed while Mods exists,
        //    or companion parent watch missing).
        const bool needs_retry = !active() || (backend_.mods_valid(mods_handle_) && !backend_.parent_valid(parent_handle_));
        if (needs_retry && (next_retry_ == TimePoint{} || now >= next_retry_)) {
            const bool was_watching_mods = backend_.mods_valid(mods_handle_);
            const bool was_active = active();
            if (was_watching_mods && !backend_.parent_valid(parent_handle_)) {
                const auto parent = mods_folder_.parent_path();
                if (!parent.empty() && backend_.is_directory(parent)) {
                    parent_handle_ = backend_.open_parent(parent);
                }
                if (verify_or_reconcile_mods(now)) merge(WatchEvent::root_changed);
                next_retry_ = backend_.parent_valid(parent_handle_) ? TimePoint{} : (now + retry_interval_);
            } else {
                const bool after_poll_failure = consecutive_failures_ > 0;
                reopen(now);
                const bool gained = (!was_active && active()) || (!was_watching_mods && backend_.mods_valid(mods_handle_));
                if (gained) {
                    if (after_poll_failure) {
                        // Wait for one clean poll before emitting the catch-up change so a handle
                        // whose wait immediately fails does not turn retries into repeated scans.
                        pending_recovery_notify_ = true;
                    } else {
                        merge(WatchEvent::root_changed);
                    }
                }
                if (!active()) next_retry_ = now + (after_poll_failure ? failure_backoff() : retry_interval_);
            }
        }

        return result;
    }

    // Convenience wrapper matching the original boolean poll API.
    bool poll(TimePoint now = Clock::now()) { return poll_event(now) != WatchEvent::none; }

    // True only when the watcher has complete coverage for the current state of mods_folder_:
    // either the recursive Mods watch is active, or Mods did not exist when checked after arming
    // the parent watch. A failed recursive watch on an existing Mods folder returns false so both
    // retry and bounded fallback stay enabled.
    bool active() const noexcept {
        if (backend_.mods_valid(mods_handle_)) return true;
        return backend_.parent_valid(parent_handle_) && !mods_exists_without_watch_;
    }

    bool watching_mods() const noexcept { return backend_.mods_valid(mods_handle_); }
    bool watching_parent() const noexcept { return backend_.parent_valid(parent_handle_); }

    void set_retry_interval_for_test(std::chrono::milliseconds interval) noexcept { retry_interval_ = interval; }
    Backend& backend_for_test() noexcept { return backend_; }
    const Backend& backend_for_test() const noexcept { return backend_; }

    void reset() noexcept {
        backend_.close_mods(mods_handle_);
        backend_.close_parent(parent_handle_);
        watched_id_ = {};
        mods_exists_without_watch_ = false;
    }

private:
    bool verify_or_reconcile_mods(TimePoint now) {
        const bool exists = backend_.is_directory(mods_folder_);
        if (backend_.mods_valid(mods_handle_)) {
            if (!exists) {
                reopen(now);
                return true;
            }
            const auto current_id = backend_.directory_identity(mods_folder_);
            if (!watched_id_.valid || !current_id.valid || current_id != watched_id_) {
                reopen(now);
                return true;
            }
            return false;
        }

        if (exists) {
            reopen(now);
            return true;
        }
        if (mods_exists_without_watch_) {
            mods_exists_without_watch_ = false;
            return true;
        }
        return false;
    }

    void reopen(TimePoint now) {
        reset();
        if (mods_folder_.empty()) return;

        // Open the non-recursive parent watch BEFORE checking whether Mods exists, closing the
        // TOCTOU gap where Mods is created between the existence check and watch registration.
        const auto parent = mods_folder_.parent_path();
        if (!parent.empty() && backend_.is_directory(parent)) {
            parent_handle_ = backend_.open_parent(parent);
        }

        if (backend_.is_directory(mods_folder_)) {
            DirIdentity opened_id{};
            mods_handle_ = backend_.open_mods(mods_folder_, opened_id);
            if (backend_.mods_valid(mods_handle_)) {
                watched_id_ = opened_id;
                mods_exists_without_watch_ = false;
                next_identity_check_ = now + retry_interval_;
                const auto current_id = backend_.directory_identity(mods_folder_);
                if (watched_id_.valid && current_id.valid && current_id != watched_id_) {
                    backend_.close_mods(mods_handle_);
                    watched_id_ = {};
                    mods_handle_ = backend_.open_mods(mods_folder_, opened_id);
                    if (backend_.mods_valid(mods_handle_)) {
                        watched_id_ = opened_id;
                    } else {
                        mods_exists_without_watch_ = true;
                    }
                }
                next_retry_ = (!backend_.mods_valid(mods_handle_) || !backend_.parent_valid(parent_handle_))
                    ? (now + retry_interval_)
                    : TimePoint{};
                return;
            }
            mods_exists_without_watch_ = true;
            next_retry_ = now + retry_interval_;
            return;
        }

        mods_exists_without_watch_ = false;
        next_retry_ = backend_.parent_valid(parent_handle_) ? TimePoint{} : (now + retry_interval_);
    }

    std::chrono::milliseconds failure_backoff() noexcept {
        const std::size_t shift = consecutive_failures_ < 4 ? consecutive_failures_ : 4;
        ++consecutive_failures_;
        const auto scaled = retry_interval_ * (std::chrono::milliseconds::rep{1} << shift);
        constexpr auto cap = std::chrono::milliseconds(30000);
        return scaled < cap ? scaled : cap;
    }

    Backend backend_{};
    std::filesystem::path mods_folder_;
    typename Backend::ModsHandle mods_handle_{};
    typename Backend::ParentHandle parent_handle_{};
    DirIdentity watched_id_{};
    bool mods_exists_without_watch_{};
    std::size_t consecutive_failures_{};
    bool pending_recovery_notify_{};
    TimePoint next_retry_{};
    TimePoint next_identity_check_{};
    std::chrono::milliseconds retry_interval_{std::chrono::seconds(2)};
};

#ifdef _WIN32

class Win32ModsWatchBackend {
public:
    struct AsyncModsWatch {
        HANDLE dir{INVALID_HANDLE_VALUE};
        HANDLE event{};
        OVERLAPPED overlapped{};
        bool pending{};
        std::array<DWORD, 4096> buffer{};
    };

    using ModsHandle = std::unique_ptr<AsyncModsWatch>;
    using ParentHandle = HANDLE;

    bool is_directory(const std::filesystem::path& path) const noexcept {
        std::error_code error;
        return std::filesystem::is_directory(path, error) && !error;
    }

    DirIdentity directory_identity(const std::filesystem::path& path) const noexcept {
        HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return {};
        const auto id = identity_from_handle(handle);
        CloseHandle(handle);
        return id;
    }

    ModsHandle open_mods(const std::filesystem::path& mods_dir, DirIdentity& out_id) const noexcept {
        out_id = {};
        auto watch = std::make_unique<AsyncModsWatch>();
        watch->dir = CreateFileW(mods_dir.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (watch->dir == INVALID_HANDLE_VALUE) return {};

        out_id = identity_from_handle(watch->dir);
        watch->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!watch->event) {
            CloseHandle(watch->dir);
            watch->dir = INVALID_HANDLE_VALUE;
            return {};
        }
        if (!arm_read(*watch)) {
            close_mods(watch);
            out_id = {};
            return {};
        }
        return watch;
    }

    void close_mods(ModsHandle& watch) const noexcept {
        if (!watch) return;
        if (watch->dir != INVALID_HANDLE_VALUE) {
            if (watch->pending) {
                CancelIoEx(watch->dir, &watch->overlapped);
                DWORD ignored = 0;
                GetOverlappedResult(watch->dir, &watch->overlapped, &ignored, TRUE);
                watch->pending = false;
            }
            CloseHandle(watch->dir);
            watch->dir = INVALID_HANDLE_VALUE;
        }
        if (watch->event) {
            CloseHandle(watch->event);
            watch->event = nullptr;
        }
        watch.reset();
    }

    bool mods_valid(const ModsHandle& watch) const noexcept {
        return watch && watch->dir != INVALID_HANDLE_VALUE && watch->event != nullptr && watch->pending;
    }

    WatchPollStatus poll_mods(ModsHandle& watch) const noexcept {
        if (!mods_valid(watch)) return WatchPollStatus::failed;
        bool saw_relevant = false;
        bool saw_ignored = false;
        for (int drained = 0; drained < 32; ++drained) {
            const DWORD wait = WaitForSingleObject(watch->event, 0);
            if (wait == WAIT_TIMEOUT) break;
            if (wait != WAIT_OBJECT_0) return WatchPollStatus::failed;

            DWORD bytes = 0;
            const BOOL ok = GetOverlappedResult(watch->dir, &watch->overlapped, &bytes, FALSE);
            watch->pending = false;
            if (!ok) {
                if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) {
                    saw_relevant = true;
                } else {
                    return WatchPollStatus::failed;
                }
            } else if (bytes == 0) {
                // Zero-byte completion signals a notification buffer overflow.
                saw_relevant = true;
            } else {
                const auto* base = reinterpret_cast<const std::uint8_t*>(watch->buffer.data());
                std::size_t offset = 0;
                while (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= bytes) {
                    const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(base + offset);
                    const std::size_t name_bytes = info->FileNameLength;
                    if (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) + name_bytes > bytes) {
                        saw_relevant = true;
                        break;
                    }
                    const std::wstring_view name(info->FileName, name_bytes / sizeof(wchar_t));
                    if (is_relevant_mods_change(name)) saw_relevant = true;
                    else saw_ignored = true;
                    if (info->NextEntryOffset == 0) break;
                    if (info->NextEntryOffset > bytes - offset) {
                        saw_relevant = true;
                        break;
                    }
                    offset += info->NextEntryOffset;
                }
            }

            if (!arm_read(*watch)) return WatchPollStatus::failed;
        }

        if (saw_relevant) return WatchPollStatus::relevant_change;
        if (saw_ignored) return WatchPollStatus::ignored_change;
        return WatchPollStatus::none;
    }

    ParentHandle open_parent(const std::filesystem::path& parent_dir) const noexcept {
        HANDLE handle = FindFirstChangeNotificationW(parent_dir.c_str(), FALSE, FILE_NOTIFY_CHANGE_DIR_NAME);
        return handle == INVALID_HANDLE_VALUE ? nullptr : handle;
    }

    void close_parent(ParentHandle& handle) const noexcept {
        if (handle && handle != INVALID_HANDLE_VALUE) {
            FindCloseChangeNotification(handle);
        }
        handle = nullptr;
    }

    bool parent_valid(const ParentHandle& handle) const noexcept {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }

    WatchPollStatus poll_parent(ParentHandle& handle) const noexcept {
        if (!parent_valid(handle)) return WatchPollStatus::failed;
        bool changed = false;
        for (int drained = 0; drained < 32; ++drained) {
            const DWORD wait = WaitForSingleObject(handle, 0);
            if (wait == WAIT_TIMEOUT) break;
            if (wait != WAIT_OBJECT_0) return WatchPollStatus::failed;
            changed = true;
            if (!FindNextChangeNotification(handle)) return WatchPollStatus::failed;
        }
        return changed ? WatchPollStatus::relevant_change : WatchPollStatus::none;
    }

private:
    static DirIdentity identity_from_handle(HANDLE handle) noexcept {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info)) return {};
        return DirIdentity{
            info.dwVolumeSerialNumber,
            info.nFileIndexHigh,
            info.nFileIndexLow,
            true
        };
    }

    static bool arm_read(AsyncModsWatch& watch) noexcept {
        ResetEvent(watch.event);
        watch.overlapped = {};
        watch.overlapped.hEvent = watch.event;
        const BOOL ok = ReadDirectoryChangesW(
            watch.dir, watch.buffer.data(), static_cast<DWORD>(watch.buffer.size() * sizeof(DWORD)), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE,
            nullptr, &watch.overlapped, nullptr);
        watch.pending = (ok != FALSE);
        return watch.pending;
    }
};

using ModsWatch = BasicModsWatch<Win32ModsWatchBackend>;

#endif // _WIN32

} // namespace dingosdk::launcher_gui
