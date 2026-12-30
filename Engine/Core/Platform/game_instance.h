#pragma once
#include <Windows.h>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

// One game at a time in a folder. A second Skate.exe started over the same folder merges the mods
// again into the Mods\.reskate patch the first one has open, and the first then crashed reading
// it (Skate.exe+0x41e0f81 with "Cannot place ...cas_02.cas" and "Save is already in use"; two
// launchers started within the same millisecond in one log; 2026-10-21). A running game's
// ReSkate.dll holds a named mutex for its folder (Runtime/runtime_init.cpp) and the launcher
// will not merge or start a game while it is held (Launcher/gui_launcher.cpp, main.cpp).
// Splitscreen guests hold per-slot mutexes so duplicate slots cannot race on GuestProfile_<slot>
// and the launcher still sees a live instance if the host exits while a guest remains open.
namespace dingosdk::game_instance {
inline constexpr int min_guest_slot = 1;
inline constexpr int max_guest_slot = 3;

inline std::uint64_t folder_hash(const std::filesystem::path& folder) {
    auto text = folder.lexically_normal().wstring();
    while (!text.empty() && (text.back() == L'\\' || text.back() == L'/')) text.pop_back();
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (const auto c : text) {
        hash ^= static_cast<std::uint16_t>(c);
        hash *= 0x100000001b3ull;
    }
    return hash;
}

// The mutex's name for a game folder: the folder's path, ignoring case, hashed.
inline std::wstring mutex_name(const std::filesystem::path& folder) {
    return std::format(L"Local\\ReSkate.Game.{:016x}", folder_hash(folder));
}
inline std::wstring guest_mutex_name(const std::filesystem::path& folder, int slot) {
    return std::format(L"Local\\ReSkate.Game.{:016x}.Guest.{}", folder_hash(folder), slot);
}
inline std::wstring merge_mutex_name(const std::filesystem::path& folder) {
    return std::format(L"Local\\ReSkate.Game.{:016x}.ModMerge", folder_hash(folder));
}
inline std::wstring mods_ready_mutex_name(const std::filesystem::path& folder) {
    return std::format(L"Local\\ReSkate.Game.{:016x}.ModsReady", folder_hash(folder));
}

inline bool mutex_exists(const std::wstring& name) noexcept {
    const auto handle = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
    if (!handle) return false;
    CloseHandle(handle);
    return true;
}

// Whether a host game holds the folder's mutex now.
inline bool host_running(const std::filesystem::path& folder) {
    return mutex_exists(mutex_name(folder));
}
// Whether a splitscreen guest holds the slot mutex for this folder now.
inline bool guest_running(const std::filesystem::path& folder, int slot) {
    if (slot < min_guest_slot || slot > max_guest_slot) return false;
    return mutex_exists(guest_mutex_name(folder, slot));
}
inline bool any_guest_running(const std::filesystem::path& folder) {
    for (int slot = min_guest_slot; slot <= max_guest_slot; ++slot) {
        if (guest_running(folder, slot)) return true;
    }
    return false;
}
// Whether the host or any splitscreen guest holds this folder now.
inline bool running(const std::filesystem::path& folder) {
    return host_running(folder) || any_guest_running(folder);
}

struct Lease {
    HANDLE handle{};
    Lease() = default;
    explicit Lease(HANDLE h) noexcept : handle(h) {}
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    Lease(Lease&& other) noexcept : handle(other.handle) { other.handle = nullptr; }
    Lease& operator=(Lease&& other) noexcept {
        if (this != &other) {
            reset();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }
    ~Lease() { reset(); }
    void reset() noexcept {
        if (handle) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }
    HANDLE release() noexcept {
        HANDLE h = handle;
        handle = nullptr;
        return h;
    }
    explicit operator bool() const noexcept { return handle != nullptr; }
};

inline Lease claim_exclusive(const std::wstring& name) {
    const auto handle = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!handle) return {};
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        return {};
    }
    return Lease(handle);
}

// Takes the folder's host mutex as a moveable RAII lease. Empty when another host or guest holds it.
inline Lease claim_lease(const std::filesystem::path& folder) {
    if (any_guest_running(folder)) return {};
    return claim_exclusive(mutex_name(folder));
}
// Takes the folder's mutex for the rest of this process. False when another host or guest holds it.
inline bool claim(const std::filesystem::path& folder) {
    if (any_guest_running(folder)) return false;
    const auto handle = CreateMutexW(nullptr, FALSE, mutex_name(folder).c_str());
    if (!handle) return true; // (no mutex to be had: nothing is refused for it)
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        return false;
    }
    return true; // (kept open until the process ends)
}

// Takes a splitscreen guest slot mutex as a moveable RAII lease.
inline Lease claim_guest_lease(const std::filesystem::path& folder, int slot) {
    if (slot < min_guest_slot || slot > max_guest_slot) return {};
    return claim_exclusive(guest_mutex_name(folder, slot));
}
// Takes a splitscreen guest slot mutex for the rest of this process. False on invalid or occupied slot.
inline bool claim_guest(const std::filesystem::path& folder, int slot) {
    if (slot < min_guest_slot || slot > max_guest_slot) return false;
    const auto handle = CreateMutexW(nullptr, FALSE, guest_mutex_name(folder, slot).c_str());
    if (!handle) return true;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        return false;
    }
    return true; // (kept open until the process ends)
}

// Published by the host after Mods/.reskate is merged cleanly; OS releases it automatically on host exit.
inline Lease mark_mods_ready_lease(const std::filesystem::path& folder) {
    return claim_exclusive(mods_ready_mutex_name(folder));
}
inline void mark_mods_ready(const std::filesystem::path& folder) {
    static HANDLE held{};
    if (!held) {
        held = mark_mods_ready_lease(folder).release();
    }
}
inline bool mods_ready(const std::filesystem::path& folder) {
    return mutex_exists(mods_ready_mutex_name(folder));
}

// Serializes host mod merges (startup and live) against splitscreen guest mod-patch reuse checks.
class MergeGuard {
public:
    explicit MergeGuard(const std::filesystem::path& folder, DWORD wait_ms = INFINITE) noexcept {
        handle_ = CreateMutexW(nullptr, FALSE, merge_mutex_name(folder).c_str());
        if (!handle_) return;
        const DWORD wait = WaitForSingleObject(handle_, wait_ms);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            locked_ = true;
        } else {
            CloseHandle(handle_);
            handle_ = nullptr;
        }
    }
    MergeGuard(const MergeGuard&) = delete;
    MergeGuard& operator=(const MergeGuard&) = delete;
    ~MergeGuard() {
        if (locked_ && handle_) ReleaseMutex(handle_);
        if (handle_) CloseHandle(handle_);
    }
    explicit operator bool() const noexcept { return locked_; }

private:
    HANDLE handle_{};
    bool locked_{};
};

}
