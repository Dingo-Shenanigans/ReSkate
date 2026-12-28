#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The sign-ins a plugin keeps (reskate.secrets): each encrypted for the player's Windows account
// (DPAPI, with the plugin's id as its entropy) and kept with the sites it may be sent to, in
// "secrets.json" beside the plugin's storage, where no plugin's file calls reach. A plugin can save
// one, ask whether there is one, have it sent in a sign-in header and forget it; no call reads it
// back. (A site the plugin's author runs sees it, as any site it is sent to does.) Windows only:
// elsewhere nothing is kept.
namespace dingosdk::plugins::secrets {
// Overwrites a sign-in's text, so it is not left in memory that is given back.
inline void wipe(std::string& text) noexcept {
    volatile char* bytes = text.data();
    for (std::size_t i = 0; i < text.size(); ++i) bytes[i] = 0;
    text.clear();
}
struct Secret {
    std::string value;
    std::vector<std::string> hosts; // lower case, the only ones it is ever sent to
    std::string sealed;             // (get) its encrypted form, as it is kept
    Secret() = default;
    Secret(const Secret&) = default;
    Secret(Secret&&) = default;
    Secret& operator=(const Secret&) = default;
    Secret& operator=(Secret&&) = default;
    ~Secret() { wipe(value); }
};
inline constexpr std::size_t most_secrets = 8, most_value = 4096, most_hosts = 4;
// Keeps `secret` as `name`, over one of that name. Empty when done, else why not; never when the
// sign-ins kept already cannot be read (a set or forget then would lose them).
std::string set(const std::filesystem::path& file, std::string_view plugin, std::string_view name, const Secret& secret);
// The secret of that name; nothing when there is none, or it cannot be opened (another Windows
// account or PC).
std::optional<Secret> get(const std::filesystem::path& file, std::string_view plugin, std::string_view name);
// Forgets it (no error when there is none). Empty when done, else why not.
std::string forget(const std::filesystem::path& file, std::string_view name);
}
