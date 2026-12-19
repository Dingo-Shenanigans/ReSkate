#pragma once

#include <Windows.h>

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

    void configure(const std::filesystem::path& mods_folder) {
        if (mods_folder == mods_folder_ && handle_ != INVALID_HANDLE_VALUE) return;
        mods_folder_ = mods_folder;
        reopen();
    }

    // Non-blocking check. Returns true when a change occurred (or the Mods folder appeared/vanished).
    bool poll() {
        if (mods_folder_.empty()) return false;
        if (handle_ == INVALID_HANDLE_VALUE) {
            reopen();
            return false;
        }
        bool changed = false;
        for (int drained = 0; drained < 32; ++drained) {
            if (WaitForSingleObject(handle_, 0) != WAIT_OBJECT_0) break;
            changed = true;
            if (!FindNextChangeNotification(handle_)) {
                reopen();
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
                return;
            }
        }
        const auto parent = mods_folder_.parent_path();
        if (!parent.empty() && std::filesystem::is_directory(parent, error) && !error) {
            handle_ = FindFirstChangeNotificationW(parent.c_str(), FALSE, FILE_NOTIFY_CHANGE_DIR_NAME);
            if (handle_ != INVALID_HANDLE_VALUE) watching_parent_ = true;
        }
    }

    std::filesystem::path mods_folder_;
    HANDLE handle_{INVALID_HANDLE_VALUE};
    bool watching_parent_{};
};

} // namespace dingosdk::launcher_gui
