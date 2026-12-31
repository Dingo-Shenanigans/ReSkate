#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dingosdk::cosmetic_cache {

inline constexpr std::uint32_t max_item_mb_hard_limit = 512;
inline constexpr std::uint64_t max_item_bytes_hard_limit = 512ULL * 1024ULL * 1024ULL;

struct Settings {
    bool enabled{false};              // Opt-in toggle for live cosmetic streaming.
    bool friends_only{false};         // Only stream cosmetics from Steam friends.
    bool show_download_bar{true};     // Show download progress bar under player nametags.
    bool allow_nsfw{false};           // Allow streaming cosmetics marked NSFW on Thunderstore.
    bool allow_unlisted{false};       // Allow streaming local/unlisted cosmetics (not recommended).
    std::uint32_t max_cache_mb{6144}; // LRU cap in MB; 0 = unlimited.
    std::uint32_t max_item_mb{0};     // Max single cosmetic size in MB (0 = 512 MB max).
    std::uint32_t max_distance_m{35}; // Max distance in meters to stream cosmetics (default 35); 0 = unlimited.
};

struct CacheStats {
    std::uint64_t bytes{};
    std::size_t pack_count{};
};

std::filesystem::path cache_root();
std::filesystem::path settings_path();
std::filesystem::path items_root();

Settings load_settings();
Settings cached_settings();
bool save_settings(const Settings& settings);

std::vector<std::byte> pack_item_blob(std::span<const std::byte> toc_bytes,
                                      std::span<const std::byte> cas_bytes);
bool decode_item_blob(std::span<const std::byte> blob,
                      std::vector<std::byte>& out_toc,
                      std::vector<std::byte>& out_cas,
                      std::string& error);
bool save_item_blob(const std::string& item_lower,
                    std::span<const std::byte> blob,
                    std::filesystem::path& out_path,
                    std::string& error,
                    std::string_view mod_folder = {});
std::optional<std::filesystem::path> find_cached_item(const std::string& item_lower,
                                                    std::uint64_t expected_hash = 0);
std::string find_cached_item_mod(const std::string& item_lower);
std::uint64_t blob_content_hash(std::span<const std::byte> data) noexcept;

CacheStats cache_stats();

std::size_t evict_to_cap(std::uint64_t max_bytes, const std::filesystem::path& protect_path = {});
std::size_t clear_cache(std::uint64_t* freed_bytes = nullptr);

} // namespace dingosdk::cosmetic_cache
