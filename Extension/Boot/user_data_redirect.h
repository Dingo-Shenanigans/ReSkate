#pragma once

#include <filesystem>
#include <string>

namespace dingosdk {

// Skate.exe keeps its settings (the EASaveLoad ProfileSettings container),
// device keys and caches under <Local AppData>\Skate. Under ReSkate those
// lookups resolve to <Local AppData>\ReSkate\Game instead (or the Game folder of
// a separate user-data root, Engine/Core/Platform/user_data_paths.h), so ReSkate
// never reads or writes the live game's files. Other modules are left alone.
std::filesystem::path redirected_local_app_data();
bool start_user_data_redirect(std::string& error) noexcept;
// True only after both game folder lookups were redirected successfully.
bool user_data_redirect_ready() noexcept;

void set_splitscreen_profile_redirect(bool active) noexcept;
bool is_splitscreen_profile_redirect() noexcept;

// Thread-local RAII bypass so internal ReSkate reads of singleplayer skate.™/skate.T
// (which route CreateFileW through ucrtbase.dll rather than ReSkate.dll) are never
// redirected to splitscreen.T while splitscreen profile redirection is active.
struct ScopedSplitscreenRedirectBypass {
    ScopedSplitscreenRedirectBypass() noexcept;
    ~ScopedSplitscreenRedirectBypass() noexcept;
    ScopedSplitscreenRedirectBypass(const ScopedSplitscreenRedirectBypass&) = delete;
    ScopedSplitscreenRedirectBypass& operator=(const ScopedSplitscreenRedirectBypass&) = delete;
};

void ensure_splitscreen_profile_container() noexcept;
bool copy_container_directory(const std::filesystem::path& src, const std::filesystem::path& dst) noexcept;
std::filesystem::path singleplayer_profile_container_path() noexcept;
std::filesystem::path splitscreen_profile_container_path() noexcept;

} // namespace dingosdk
