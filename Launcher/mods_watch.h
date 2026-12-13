#pragma once

#include <Windows.h>

#include <chrono>
#include <filesystem>

// Lightweight Win32 change watcher for the Mods folder so the home screen does not rescan disk
// every few seconds while idle. Watches the parent folder when Mods does not exist yet.
namespace dingosdk::launcher_gui {

class ModsWatch {
public:
    ModsWatch() = default;
    ~ModsWatch() { reset(); }
    ModsWatch(const ModsWatch&) = delete;
    ModsWatch& operator=(const ModsWatch&) = delete;

    // Configures the target Mods folder. Returns true if the target changed or watching transitioned
    // from inactive to active (callers should refresh their summary so pre-existing files aren't missed).
    bool configure(const std::filesystem::path& mods_folder) {
        if (mods_folder == mods_folder_) return false;
        const bool was_active = active();
        mods_folder_ = mods_folder;
        next_retry_ = {};
        reopen();
        return !mods_folder_.empty() || was_active;
    }

    // Non-blocking check. Returns true when a change occurred in the watched tree, or when an
    // inactive watcher successfully attaches after the folder/parent appears.
    bool poll() {
        if (mods_folder_.empty()) return false;
        if (handle_ == INVALID_HANDLE_VALUE) {
            const auto now = std::chrono::steady_clock::now();
            if (next_retry_ != std::chrono::steady_clock::time_point{} && now < next_retry_) return false;
            reopen();
            if (handle_ != INVALID_HANDLE_VALUE) return true;
            next_retry_ = now + retry_interval_;
            return false;
        }
        bool changed = false;
        for (int drained = 0; drained < 32; ++drained) {
            if (WaitForSingleObject(handle_, 0) != WAIT_OBJECT_0) break;
            changed = true;
            if (!FindNextChangeNotification(handle_)) {
                reopen();
                if (handle_ == INVALID_HANDLE_VALUE)
                    next_retry_ = std::chrono::steady_clock::now() + retry_interval_;
                return true;
            }
        }
        if (changed && watching_parent_) {
            std::error_code error;
            if (std::filesystem::is_directory(mods_folder_, error) && !error) reopen();
        }
        return changed;
    }

    bool active() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }
    bool watching_mods() const noexcept { return handle_ != INVALID_HANDLE_VALUE && !watching_parent_; }

    void set_retry_interval_for_test(std::chrono::milliseconds interval) noexcept { retry_interval_ = interval; }

    void reset() noexcept {
        if (handle_ != INVALID_HANDLE_VALUE) {
            FindCloseChangeNotification(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
        watching_parent_ = false;
    }

private:
    void reopen() {
        reset();
        if (mods_folder_.empty()) return;
        std::error_code error;
        if (std::filesystem::is_directory(mods_folder_, error) && !error) {
            handle_ = FindFirstChangeNotificationW(mods_folder_.c_str(), TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (handle_ != INVALID_HANDLE_VALUE) {
                watching_parent_ = false;
                next_retry_ = {};
                return;
            }
        }
        error.clear();
        const auto parent = mods_folder_.parent_path();
        if (!parent.empty() && std::filesystem::is_directory(parent, error) && !error) {
            handle_ = FindFirstChangeNotificationW(parent.c_str(), FALSE, FILE_NOTIFY_CHANGE_DIR_NAME);
            if (handle_ != INVALID_HANDLE_VALUE) {
                watching_parent_ = true;
                next_retry_ = {};
            }
        }
    }

    std::filesystem::path mods_folder_;
    HANDLE handle_{INVALID_HANDLE_VALUE};
    bool watching_parent_{};
    std::chrono::steady_clock::time_point next_retry_{};
    std::chrono::milliseconds retry_interval_{std::chrono::seconds(2)};
};

} // namespace dingosdk::launcher_gui
