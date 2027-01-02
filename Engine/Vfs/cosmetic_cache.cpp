#include "cosmetic_cache.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Core/Platform/path_text.h"

#include <Windows.h>
#include <ShlObj.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

namespace dingosdk::cosmetic_cache {
namespace {
namespace fs = std::filesystem;

std::string ascii_lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::uint64_t fnv1a64(std::span<const std::byte> data, std::uint64_t seed = 14695981039346656037ULL) noexcept {
    std::uint64_t h = seed;
    for (const auto b : data) {
        h ^= static_cast<std::uint8_t>(b);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string sanitize_key(std::string_view item_lower) {
    std::string hint;
    hint.reserve(std::min<std::size_t>(item_lower.size(), 48));
    for (char c : item_lower) {
        if (hint.size() >= 48) break;
        const unsigned char u = static_cast<unsigned char>(c);
        if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '_' || u == '-')
            hint.push_back(c);
        else
            hint.push_back('_');
    }
    if (hint.empty()) hint = "item";
    const auto h1 = fnv1a64({reinterpret_cast<const std::byte*>(item_lower.data()), item_lower.size()});
    const auto h2 = fnv1a64({reinterpret_cast<const std::byte*>(item_lower.data()), item_lower.size()},
                            0x9e3779b97f4a7c15ULL);
    char suffix[34]{};
    std::snprintf(suffix, sizeof(suffix), "_%016llx%016llx",
                  static_cast<unsigned long long>(h1), static_cast<unsigned long long>(h2));
    return hint + suffix;
}

std::uint64_t unix_now() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now).count());
}

bool read_file_text(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto end = in.tellg();
    if (end <= 0 || end > 16 * 1024 * 1024) return false;
    out.resize(static_cast<std::size_t>(end));
    in.seekg(0);
    return static_cast<bool>(in.read(out.data(), end));
}

bool write_file_text(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = path.wstring() + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) return false;
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(path, ec);
        ec.clear();
        fs::rename(tmp, path, ec);
    }
    return !ec;
}

bool write_file_bytes(const fs::path& path, std::span<const std::byte> data) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!data.empty())
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.flush();
    return static_cast<bool>(out);
}

std::uint64_t directory_bytes(const fs::path& dir) noexcept {
    std::error_code ec;
    std::uint64_t total = 0;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            const auto sz = it->file_size(ec);
            if (!ec) total += sz;
        }
    }
    return total;
}

std::atomic<std::uint64_t> g_tmp_seq{0};

std::mutex g_settings_mutex;
bool g_settings_cached{};
Settings g_cached_settings;
std::uint64_t g_settings_cached_at{};
} // namespace

fs::path cache_root() {
    PWSTR local_app_data = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) && local_app_data) {
        base = local_app_data;
        CoTaskMemFree(local_app_data);
    } else {
        wchar_t buf[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0) base = buf;
    }
    return base / "ReSkate" / "cosmetic-cache";
}

fs::path settings_path() { return cache_root() / "settings.json"; }
fs::path items_root() { return cache_root() / "items"; }

Settings load_settings() {
    Settings s;
    std::string raw;
    if (!read_file_text(settings_path(), raw)) return s;
    try {
        const auto j = Json::parse(raw);
        if (!j.is_object()) return s;
        if (j.contains("enabled") && j.at("enabled").is_boolean()) s.enabled = j.at("enabled").get<bool>();
        if (j.contains("friends_only") && j.at("friends_only").is_boolean())
            s.friends_only = j.at("friends_only").get<bool>();
        if (j.contains("show_download_bar") && j.at("show_download_bar").is_boolean())
            s.show_download_bar = j.at("show_download_bar").get<bool>();
        if (j.contains("allow_nsfw") && j.at("allow_nsfw").is_boolean())
            s.allow_nsfw = j.at("allow_nsfw").get<bool>();
        if (j.contains("allow_unlisted") && j.at("allow_unlisted").is_boolean())
            s.allow_unlisted = j.at("allow_unlisted").get<bool>();
        if (j.contains("max_cache_mb") && j.at("max_cache_mb").is_number()) {
            const auto mb = j.at("max_cache_mb").get<std::uint64_t>();
            s.max_cache_mb = static_cast<std::uint32_t>(std::min<std::uint64_t>(mb, 65536));
        }
        if (j.contains("max_item_mb") && j.at("max_item_mb").is_number()) {
            const auto v = j.at("max_item_mb").get<std::uint64_t>();
            s.max_item_mb = static_cast<std::uint32_t>(std::min<std::uint64_t>(v, max_item_mb_hard_limit));
        }
        if (j.contains("max_distance_m") && j.at("max_distance_m").is_number()) {
            const auto v = j.at("max_distance_m").get<std::uint64_t>();
            s.max_distance_m = static_cast<std::uint32_t>(std::min<std::uint64_t>(v, 2000ULL));
        }
    } catch (...) {}
    return s;
}

Settings cached_settings() {
    const auto now = unix_now();
    {
        std::lock_guard lock(g_settings_mutex);
        if (g_settings_cached && now == g_settings_cached_at) return g_cached_settings;
    }
    const auto loaded = load_settings();
    std::lock_guard lock(g_settings_mutex);
    g_cached_settings = loaded;
    g_settings_cached_at = now;
    g_settings_cached = true;
    return loaded;
}

bool save_settings(const Settings& settings) {
    Json j = Json::object();
    j["enabled"] = settings.enabled;
    j["friends_only"] = settings.friends_only;
    j["show_download_bar"] = settings.show_download_bar;
    j["allow_nsfw"] = settings.allow_nsfw;
    j["allow_unlisted"] = settings.allow_unlisted;
    j["max_cache_mb"] = settings.max_cache_mb;
    j["max_item_mb"] = settings.max_item_mb;
    j["max_distance_m"] = settings.max_distance_m;
    const bool ok = write_file_text(settings_path(), j.dump(2));
    if (ok) {
        std::lock_guard lock(g_settings_mutex);
        g_cached_settings = settings;
        g_settings_cached_at = unix_now();
        g_settings_cached = true;
    }
    return ok;
}

std::vector<std::byte> pack_item_blob(std::span<const std::byte> toc_bytes,
                                      std::span<const std::byte> cas_bytes) {
    const std::size_t raw_sz = toc_bytes.size() + cas_bytes.size();
    std::vector<std::byte> raw(raw_sz);
    if (!toc_bytes.empty()) std::memcpy(raw.data(), toc_bytes.data(), toc_bytes.size());
    if (!cas_bytes.empty()) std::memcpy(raw.data() + toc_bytes.size(), cas_bytes.data(), cas_bytes.size());

    const std::uint32_t toc_sz = static_cast<std::uint32_t>(toc_bytes.size());
    const std::uint32_t cas_sz = static_cast<std::uint32_t>(cas_bytes.size());
    const std::size_t bound = ZSTD_compressBound(raw_sz);
    std::vector<std::byte> out(16 + bound);
    const std::size_t comp_sz = ZSTD_compress(out.data() + 16, bound, raw.data(), raw_sz, 3);
    if (!ZSTD_isError(comp_sz) && comp_sz < raw_sz) {
        const char magic[4] = {'R', 'C', 'O', 'S'};
        const std::uint32_t ver = 9;
        std::memcpy(out.data(), magic, 4);
        std::memcpy(out.data() + 4, &ver, 4);
        std::memcpy(out.data() + 8, &toc_sz, 4);
        std::memcpy(out.data() + 12, &cas_sz, 4);
        out.resize(16 + comp_sz);
        return out;
    }

    std::vector<std::byte> v1(16 + raw_sz);
    const char magic[4] = {'R', 'C', 'O', 'S'};
    const std::uint32_t ver = 10;
    std::memcpy(v1.data(), magic, 4);
    std::memcpy(v1.data() + 4, &ver, 4);
    std::memcpy(v1.data() + 8, &toc_sz, 4);
    std::memcpy(v1.data() + 12, &cas_sz, 4);
    if (raw_sz > 0) std::memcpy(v1.data() + 16, raw.data(), raw_sz);
    return v1;
}

bool decode_item_blob(std::span<const std::byte> blob,
                      std::vector<std::byte>& out_toc,
                      std::vector<std::byte>& out_cas,
                      std::string& error) {
    if (blob.size() < 16 || std::memcmp(blob.data(), "RCOS", 4) != 0) {
        error = "invalid cosmetic blob header";
        return false;
    }
    std::uint32_t ver{}, toc_sz{}, cas_sz{};
    std::memcpy(&ver, blob.data() + 4, 4);
    std::memcpy(&toc_sz, blob.data() + 8, 4);
    std::memcpy(&cas_sz, blob.data() + 12, 4);
    if ((ver != 9 && ver != 10) || toc_sz == 0 || toc_sz > 16U * 1024U * 1024U || cas_sz == 0 ||
        cas_sz > 512U * 1024U * 1024U) {
        error = "corrupt cosmetic blob sizes";
        return false;
    }
    const std::uint64_t total_raw = static_cast<std::uint64_t>(toc_sz) + cas_sz;
    if (total_raw > 512ULL * 1024ULL * 1024ULL) {
        error = "corrupt cosmetic blob sizes";
        return false;
    }
    if (ver == 10) {
        if (16ULL + total_raw != blob.size()) {
            error = "corrupt cosmetic blob sizes";
            return false;
        }
        out_toc.assign(blob.begin() + 16, blob.begin() + 16 + toc_sz);
        out_cas.assign(blob.begin() + 16 + toc_sz, blob.end());
        return true;
    }
    std::vector<std::byte> raw;
    try {
        raw.resize(static_cast<std::size_t>(total_raw));
    } catch (const std::bad_alloc&) {
        error = "out of memory decompressing cosmetic blob";
        return false;
    }
    const std::size_t decomp = ZSTD_decompress(raw.data(), raw.size(), blob.data() + 16, blob.size() - 16);
    if (ZSTD_isError(decomp) || decomp != total_raw) {
        error = "failed to decompress cosmetic blob";
        return false;
    }
    out_toc.assign(raw.begin(), raw.begin() + toc_sz);
    out_cas.assign(raw.begin() + toc_sz, raw.end());
    return true;
}

std::uint64_t blob_content_hash(std::span<const std::byte> data) noexcept {
    return fnv1a64(data);
}

bool save_item_blob(const std::string& item_lower,
                    std::span<const std::byte> blob,
                    fs::path& out_path,
                    std::string& error,
                    std::string_view mod_folder) {
    const std::string canonical = ascii_lower(item_lower);
    const std::string key = sanitize_key(canonical);
    std::error_code ec;
    const fs::path root = items_root();
    fs::create_directories(root, ec);
    fs::remove_all(root / key, ec);

    const auto seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    const fs::path tmp = root / (key + "_" + std::to_string(seq) + ".rcos.tmp");
    if (!write_file_bytes(tmp, blob)) {
        fs::remove(tmp, ec);
        error = "failed to write cached cosmetic blob";
        return false;
    }

    const fs::path final_path = root / (key + ".rcos");
    fs::rename(tmp, final_path, ec);
    if (ec) {
        fs::remove(final_path, ec);
        ec.clear();
        fs::rename(tmp, final_path, ec);
        if (ec) {
            fs::remove(tmp, ec);
            error = "failed to finalize cached cosmetic blob";
            return false;
        }
    }
    const fs::path mod_path = root / (key + ".mod");
    if (!mod_folder.empty()) {
        write_file_text(mod_path, std::string(mod_folder));
    } else {
        fs::remove(mod_path, ec);
    }
    Json meta = Json::object();
    meta["item"] = canonical;
    meta["mod"] = std::string(mod_folder);
    meta["hash"] = blob_content_hash(blob);
    if (!write_file_text(root / (key + ".meta"), meta.dump())) {
        fs::remove(final_path, ec);
        fs::remove(mod_path, ec);
        error = "failed to write cached cosmetic metadata";
        return false;
    }
    out_path = final_path;
    return true;
}

std::string find_cached_item_mod(const std::string& item_lower) {
    if (item_lower.empty()) return {};
    const std::string canonical = ascii_lower(item_lower);
    const std::string key = sanitize_key(canonical);
    std::string meta_raw;
    if (read_file_text(items_root() / (key + ".meta"), meta_raw)) {
        try {
            const auto j = Json::parse(meta_raw);
            if (!j.is_object() || j.value("item", std::string{}) != canonical) return {};
            if (j.contains("mod") && j.at("mod").is_string()) return j.at("mod").get<std::string>();
        } catch (...) {
            return {};
        }
    }
    std::string raw;
    if (!read_file_text(items_root() / (key + ".mod"), raw)) return {};
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n' || raw.back() == ' ' || raw.back() == '\t'))
        raw.pop_back();
    return raw;
}

std::optional<fs::path> find_cached_item(const std::string& item_lower, std::uint64_t expected_hash) {
    if (item_lower.empty()) return std::nullopt;
    std::error_code ec;
    const std::string canonical = ascii_lower(item_lower);
    const std::string key = sanitize_key(canonical);
    const fs::path legacy_dir = items_root() / key;
    if (fs::is_directory(legacy_dir, ec)) fs::remove_all(legacy_dir, ec);

    const fs::path file = items_root() / (key + ".rcos");
    const fs::path meta_path = items_root() / (key + ".meta");
    if (!fs::is_regular_file(file, ec)) return std::nullopt;

    std::string meta_raw;
    bool meta_ok = false;
    std::uint64_t stored_hash = 0;
    if (read_file_text(meta_path, meta_raw)) {
        try {
            const auto j = Json::parse(meta_raw);
            if (j.is_object() && j.value("item", std::string{}) == canonical) {
                stored_hash = j.value("hash", std::uint64_t{0});
                meta_ok = true;
            }
        } catch (...) {}
    }
    if (!meta_ok || (expected_hash != 0 && stored_hash != expected_hash)) {
        fs::remove(file, ec);
        fs::remove(meta_path, ec);
        fs::remove(items_root() / (key + ".mod"), ec);
        return std::nullopt;
    }

    std::array<std::byte, 8> hdr{};
    {
        std::ifstream in(file, std::ios::binary);
        if (!in || !in.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()))) {
            fs::remove(file, ec);
            fs::remove(meta_path, ec);
            fs::remove(items_root() / (key + ".mod"), ec);
            return std::nullopt;
        }
    }
    std::uint32_t ver{};
    std::memcpy(&ver, hdr.data() + 4, 4);
    if (std::memcmp(hdr.data(), "RCOS", 4) != 0 || (ver != 9 && ver != 10)) {
        fs::remove(file, ec);
        fs::remove(meta_path, ec);
        fs::remove(items_root() / (key + ".mod"), ec);
        return std::nullopt;
    }
    fs::last_write_time(file, fs::file_time_type::clock::now(), ec);
    return file;
}

CacheStats cache_stats() {
    CacheStats stats;
    std::error_code ec;
    const auto root = items_root();
    if (!fs::is_directory(root, ec)) return stats;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".rcos") {
            ++stats.pack_count;
            const auto sz = entry.file_size(ec);
            if (!ec) stats.bytes += sz;
        } else if (entry.is_directory(ec)) {
            ++stats.pack_count;
            stats.bytes += directory_bytes(entry.path());
        }
    }
    return stats;
}

std::size_t evict_to_cap(std::uint64_t max_bytes, const fs::path& protect_path) {
    if (max_bytes == 0) return 0;
    std::error_code ec;
    const auto root = items_root();
    if (!fs::is_directory(root, ec)) return 0;

    struct CachedFile {
        fs::path path;
        std::uint64_t size{};
        fs::file_time_type mtime{};
    };
    std::vector<CachedFile> files;
    std::uint64_t total = 0;
    std::size_t removed = 0;

    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (entry.is_directory(ec)) {
            fs::remove_all(entry.path(), ec);
            if (!ec) ++removed;
            continue;
        }
        if (entry.is_regular_file(ec) && entry.path().extension() == ".rcos") {
            const auto sz = entry.file_size(ec);
            const auto mt = entry.last_write_time(ec);
            if (!ec) {
                total += sz;
                files.push_back({entry.path(), sz, mt});
            }
        }
    }
    if (total <= max_bytes) return removed;

    std::ranges::sort(files, {}, &CachedFile::mtime);
    for (const auto& f : files) {
        if (total <= max_bytes) break;
        if (!protect_path.empty() && f.path == protect_path) continue;
        fs::remove(f.path, ec);
        if (!ec) {
            fs::path mod_path = f.path;
            mod_path.replace_extension(".mod");
            fs::remove(mod_path, ec);
            fs::path meta_path = f.path;
            meta_path.replace_extension(".meta");
            fs::remove(meta_path, ec);
            total = total >= f.size ? (total - f.size) : 0;
            ++removed;
        }
    }
    return removed;
}

std::size_t clear_cache(std::uint64_t* freed_bytes) {
    if (freed_bytes) *freed_bytes = 0;
    std::error_code ec;
    std::size_t removed = 0;
    const auto root = items_root();
    if (!fs::is_directory(root, ec)) return 0;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".rcos") {
            const auto sz = entry.file_size(ec);
            fs::remove(entry.path(), ec);
            if (!ec) {
                ++removed;
                if (freed_bytes) *freed_bytes += sz;
            }
        } else if (entry.is_regular_file(ec) &&
                   (entry.path().extension() == ".mod" || entry.path().extension() == ".meta")) {
            fs::remove(entry.path(), ec);
        } else if (entry.is_directory(ec)) {
            const auto sz = directory_bytes(entry.path());
            fs::remove_all(entry.path(), ec);
            if (!ec) {
                ++removed;
                if (freed_bytes) *freed_bytes += sz;
            }
        }
    }
    return removed;
}

} // namespace dingosdk::cosmetic_cache
