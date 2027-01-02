#include "live_cosmetics.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Text/ascii.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/Build/20260929/live_cosmetics.h"
#include "Engine/Resource/binary_bundle.h"
#include "Engine/Resource/bundle_ref_table.h"
#include "Engine/Resource/cas_codec.h"
#include "Engine/Resource/ebx_document.h"
#include "Engine/Resource/ebx_fixup_repair.h"
#include "Engine/Resource/ebx_writer.h"
#include "Engine/Resource/texture.h"
#include "Engine/Resource/toc.h"
#include "Engine/Vfs/content_cache.h"
#include "Engine/Vfs/content_catalogs.h"
#include "Engine/Vfs/cosmetic_cache.h"
#include "Engine/Vfs/game_bundles.h"
#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Vfs/mod_merge_internal.h"
#include "Engine/Vfs/mod_store_copies.h"
#include "Engine/Vfs/native_db.h"
#include "Extension/Assets/live_mods.h"
#include "Extension/Assets/mod_layers.h"
#include "Extension/Assets/mod_store.h"
#include "Extension/Customization/item_origins.h"
#include "Extension/Customization/preset_lookup_guard.h"
#include "Extension/Multiplayer/Remote/cosmetics.h"
#include "Extension/Skater/outfit_overlay.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dingosdk::live_cosmetics {
namespace {
namespace fs = std::filesystem;
namespace fb = frostbite;
namespace native = addr::live_cosmetics;

using LoadCollectionBundle = void (*)(void* loader, const char* bundle_name, const void* collections,
                                      std::uint16_t compartment, int handle, std::uint8_t flag);
using ResolveAsset = void* (*)(std::uint16_t compartment, const char* name, void* type_tag, int flags);

// Matches Frostbite's 24-byte eastl::string layout read by 0x550500:
// byte +0xf bit 0x80 set -> pointer at +0x0; bit 0x80 clear -> inline chars at +0x0.
struct NativeString {
    std::uint64_t data{};
    std::uint64_t size{};
    std::uint64_t capacity_flags{};
};
static_assert(sizeof(NativeString) == 0x18);

std::uintptr_t installed_base{};
std::atomic<LoadCollectionBundle> original_load{};
std::atomic<bool> hooked{};

std::mutex state_mutex;
struct CapturedLoader {
    void* loader{};
    std::uint16_t compartment{};
    std::string bundle_name;
    std::vector<std::string> collections;
    int last_handle{};
    std::uint8_t flag{1};
} captured;

std::uint32_t next_superbundle_id = 1;
fs::path active_items_toc_path;
std::vector<std::string> loaded_mods;
std::vector<std::string> loaded_items;
std::unordered_set<std::string> cached_loaded_items;
std::string last_result;
std::deque<std::string> pinned_strings; // bundle names must stay alive for the process
std::vector<std::array<std::uint64_t, 4>> mounted_handles; // keep streamer compartments alive
std::atomic<std::uint64_t> revision{0};

std::mutex item_index_mutex;
bool item_index_started{};
bool item_index_ready{};
std::atomic<bool> item_index_rebuilding{false};
std::atomic<std::uint64_t> item_index_generation{0};
std::unordered_map<std::string, std::string> item_to_folder; // key/leaf/full -> actual Mods subfolder name
std::unordered_map<std::string, std::string> item_to_ebx;    // key/leaf/full -> lowercase EBX asset path

std::atomic<std::uint64_t> g_transient_bytes{0};
std::mutex transient_cas_mutex;

void record_transient_file(const fs::path& patch_root, const fs::path& file_path) {
    if (patch_root.empty() || file_path.empty()) return;
    std::error_code ec;
    const auto rel = fs::relative(file_path, patch_root, ec);
    if (ec || rel.empty()) return;
    const auto rel_utf8 = path_utf8(rel);
    const auto manifest = patch_root / ".live_cosmetics_transient";
    std::ofstream out(manifest, std::ios::binary | std::ios::app);
    if (out) out << rel_utf8 << '\n';
}

struct TransientSliceKey {
    std::uint64_t hash{};
    std::size_t size{};
    bool operator==(const TransientSliceKey&) const = default;
};
struct TransientSliceKeyHash {
    std::size_t operator()(const TransientSliceKey& k) const noexcept {
        return static_cast<std::size_t>(k.hash ^ (static_cast<std::uint64_t>(k.size) * 0x9e3779b97f4a7c15ULL));
    }
};
struct TransientCasEntry {
    int idx{};
    fs::path path;
    std::uint64_t size{};
};
struct TransientDirState {
    std::vector<TransientCasEntry> owned;
    std::unordered_map<TransientSliceKey, std::pair<std::uint16_t, std::uint32_t>, TransientSliceKeyHash> dedup;
};
std::unordered_map<std::wstring, TransientDirState> g_transient_dirs;

std::uint64_t fnv1a64_bytes(std::span<const std::byte> data) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (const auto b : data) {
        h ^= static_cast<std::uint8_t>(b);
        h *= 1099511628211ULL;
    }
    return h;
}

struct CachedBlobEntry {
    std::string key;
    std::string mod_folder;
    std::vector<std::byte> blob;
};
std::mutex blob_cache_mutex;
std::deque<CachedBlobEntry> blob_cache;
std::size_t blob_cache_bytes{};

std::string read_item_key_from_ebx(const fb::ebx::Document& doc) {
    const auto* root = doc.root();
    if (!root || !root->object) return {};
    const auto* field = root->object->find("Key");
    if (!field) return {};
    const auto* key = std::get_if<std::string>(&field->value.data);
    return (key && !key->empty()) ? *key : std::string{};
}

std::mutex fallback_mutex;
std::vector<void*> fallback_tables;

struct PendingLoad {
    std::string label;
    fs::path dir; // empty -> Mods/<label>
    bool is_cached{};
    int retry_count{};
    std::uint64_t retry_after_ms{};
};
std::mutex queue_mutex;
std::vector<PendingLoad> pending_loads;
std::vector<std::string> pending_wears;

struct PendingMount {
    std::string mod_folder;
    fs::path explicit_dir;
    bool is_cached{};
    int retry_count{};
    std::string sb_name;
    void* streamer_mgr{};
    std::array<std::uint64_t, 4> handle_out{};
    void* cosmetics_mgr{};
    std::vector<std::string> collection_names;
    std::vector<std::string> bundle_ref_names;
    std::uint64_t start_tick_ms{};
    std::uint64_t last_kick_ms{};
};
std::vector<PendingMount> pending_mounts;

template <std::size_t N>
bool matches(std::uintptr_t address, const std::array<unsigned char, N>& prefix) noexcept {
    std::array<unsigned char, N> actual{};
    return memory::read_bytes(address, actual.data(), actual.size()) && actual == prefix;
}

std::string read_native_string(std::uintptr_t at) noexcept {
    std::uint8_t flag{};
    if (!memory::peek(at + 0xf, flag)) return {};
    std::uintptr_t src = at;
    if ((flag & 0x80u) != 0 && !memory::peek(at, src)) return {};
    char buf[256]{};
    return memory::peek_cstring(src, buf, sizeof(buf) - 1) > 0 ? std::string(buf) : std::string{};
}

void __fastcall load_collection_hook(void* loader, const char* bundle_name, const void* collections,
                                     std::uint16_t compartment, int handle, std::uint8_t flag) {
    const auto orig = original_load.load(std::memory_order_acquire);
    try {
        std::string bname;
        if (bundle_name) {
            char buf[256]{};
            if (memory::peek_cstring(reinterpret_cast<std::uintptr_t>(bundle_name), buf, sizeof(buf) - 1) > 0)
                bname = buf;
        }
        std::vector<std::string> cols;
        if (collections) {
            std::uintptr_t begin{}, end{};
            if (memory::peek(reinterpret_cast<std::uintptr_t>(collections), begin) &&
                memory::peek(reinterpret_cast<std::uintptr_t>(collections) + 8, end) &&
                begin && end >= begin && (end - begin) % sizeof(NativeString) == 0 &&
                (end - begin) / sizeof(NativeString) <= 256) {
                for (auto p = begin; p < end; p += sizeof(NativeString)) {
                    auto s = read_native_string(p);
                    if (!s.empty()) cols.push_back(std::move(s));
                }
            }
        }
        bool changed = false;
        bool reloaded = false;
        {
            std::lock_guard lock(state_mutex);
            if (captured.loader != nullptr) {
                reloaded = true;
                mounted_handles.clear();
                loaded_mods.clear();
                loaded_items.clear();
                cached_loaded_items.clear();
                pending_mounts.clear();
            }
            changed = captured.loader != loader || captured.compartment != compartment || captured.bundle_name != bname;
            captured.loader = loader;
            captured.compartment = compartment;
            captured.bundle_name = bname;
            captured.collections = cols;
            captured.last_handle = handle;
            captured.flag = flag;
        }
        if (reloaded) {
            {
                std::lock_guard lock(fallback_mutex);
                fallback_tables.clear();
            }
            {
                std::lock_guard lock(queue_mutex);
                pending_loads.clear();
            }
            {
                std::lock_guard lock(blob_cache_mutex);
                blob_cache.clear();
                blob_cache_bytes = 0;
            }
            logging::log(logging::Level::info, logging::Channel::customization,
                         "Live cosmetics: cleared live state on level reload.");
        }
        if (changed) {
            logging::log(logging::Level::info, logging::Channel::customization,
                         "Live cosmetics: observed collection bundle '{}' (compartment {}, handle {}, {} collection(s), flag {}).",
                         bname, compartment, handle, cols.size(), flag);
        }
    } catch (...) {}
    if (orig) orig(loader, bundle_name, collections, compartment, handle, flag);
}

bool read_file_bytes(const fs::path& path, std::vector<std::byte>& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto end = in.tellg();
    if (end <= 0) return false;
    out.resize(static_cast<std::size_t>(end));
    in.seekg(0);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), end));
}

bool write_file_bytes(const fs::path& path, std::span<const std::byte> bytes) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

std::unordered_map<std::string, std::vector<std::byte>>& base_items_bundles() {
    static std::unordered_map<std::string, std::vector<std::byte>> cache;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        const auto data_root = mods::engine_data_root();
        if (!data_root.empty()) {
            const std::array<fs::path, 2> candidates = {
                data_root / "Data" / "Win32" / "items.toc",
                data_root / "Patch" / "Win32" / "items.toc",
            };
            for (const auto& path : candidates) {
                std::vector<std::byte> raw;
                if (!read_file_bytes(path, raw)) continue;
                try {
                    const auto doc = fb::read_toc(raw);
                    for (const auto& b : doc.bundles) cache[ascii_lower(b.name)] = b.region;
                } catch (...) {}
            }
        }
        if (cache.empty()) {
            logging::log(logging::Level::warning, logging::Channel::customization,
                         "Live cosmetics: base items.toc is empty or missing under '{}'.", path_utf8(data_root));
        }
    }
    return cache;
}

std::uintptr_t read_cosmetics_manager(std::uint32_t& total_out) noexcept {
    total_out = 0;
    std::uintptr_t mgr{};
    if (!installed_base || !memory::peek(installed_base + addr::engine::cosmetics_manager, mgr) || !mgr) return 0;
    std::uintptr_t vt{};
    std::uint8_t ready{};
    if (!memory::peek(mgr, vt) || vt != installed_base + addr::engine::cosmetics_manager_vtable ||
        !memory::peek(mgr + native::cosmetics_manager_ready_offset, ready) || ready != 1)
        return 0;
    memory::peek(mgr + native::cosmetics_manager_total_offset, total_out);
    return mgr;
}

std::unordered_set<std::string> snapshot_catalog_names() {
    std::unordered_set<std::string> names;
    std::uint32_t total{};
    const auto mgr = read_cosmetics_manager(total);
    if (!mgr || !total) return names;
    std::uintptr_t buckets{};
    std::uint32_t size{};
    if (!memory::peek(mgr + native::cosmetics_manager_buckets_offset, buckets) || !buckets ||
        !memory::peek(mgr + native::cosmetics_manager_bucket_count_offset, size) || !size || size > 262144)
        return names;
    for (std::uint32_t b = 0; b < size; ++b) {
        std::uintptr_t node{};
        if (!memory::peek(buckets + b * 8ULL, node)) continue;
        for (std::uint32_t steps = 0; node && steps < 64; ++steps) {
            std::uintptr_t asset{};
            std::uint32_t node_hash{};
            if (memory::peek(node + native::catalog_node_hash_offset, node_hash) &&
                memory::peek(node + native::catalog_node_asset_offset, asset)) {
                asset &= ~std::uintptr_t{4};
                if (asset) {
                    std::uintptr_t key_ptr{};
                    std::uint32_t asset_hash{};
                    bool got_key = false;
                    if (memory::peek(asset + native::catalog_asset_key_offset, key_ptr) && key_ptr &&
                        memory::peek(asset + native::catalog_asset_hash_offset, asset_hash)) {
                        char kbuf[256]{};
                        if (memory::peek_cstring(key_ptr, kbuf, sizeof(kbuf) - 1) > 0) {
                            const std::string_view key_sv(kbuf);
                            if (asset_hash == node_hash &&
                                multiplayer::cosmetic_asset_hash(key_sv) == asset_hash) {
                                names.emplace(key_sv);
                                got_key = true;
                            }
                        }
                    }
                    std::uintptr_t name_ptr{};
                    if (!got_key && memory::peek(asset + native::catalog_asset_name_offset, name_ptr) && name_ptr) {
                        char buf[256]{};
                        if (memory::peek_cstring(name_ptr, buf, sizeof(buf) - 1) > 0)
                            names.emplace(buf);
                    }
                }
            }
            std::uintptr_t next{};
            if (!memory::peek(node + native::catalog_node_next_offset, next)) break;
            node = next;
        }
    }
    return names;
}

// Appends `bytes` at a 16-byte aligned offset to a session-owned transient
// `cas_<N>.cas` archive (never touching `cas_01.cas` or any hard-linked mod
// archive), deduplicating identical payloads within the session.
bool append_cas_bytes(std::span<const std::byte> bytes, const fs::path& dst_dir,
                      std::uint16_t& out_archive_idx, std::uint32_t& out_base_offset, std::string& error) {
    std::lock_guard lock(transient_cas_mutex);
    std::error_code ec;
    fs::create_directories(dst_dir, ec);
    const fs::path patch_root = dingosdk::merged_root();
    auto& state = g_transient_dirs[dst_dir.wstring()];
    const TransientSliceKey slice_key{fnv1a64_bytes(bytes), bytes.size()};
    if (const auto it = state.dedup.find(slice_key); it != state.dedup.end()) {
        out_archive_idx = it->second.first;
        out_base_offset = it->second.second;
        return true;
    }

    TransientCasEntry* target = nullptr;
    for (auto& owned : state.owned) {
        const auto cur_size = fs::file_size(owned.path, ec);
        if (ec) continue;
        owned.size = cur_size;
        const auto aligned = (cur_size + 15ULL) & ~15ULL;
        if (aligned + bytes.size() <= 0xFFFFFFFFULL) {
            target = &owned;
            break;
        }
    }

    if (!target) {
        for (int idx = 99; idx >= 2; --idx) {
            const auto candidate = dst_dir / std::format("cas_{:02d}.cas", idx);
            if (fs::exists(candidate, ec) || ec) continue;
            std::ofstream create_out(candidate, std::ios::binary | std::ios::trunc);
            if (!create_out) continue;
            create_out.close();
            record_transient_file(patch_root, candidate);
            state.owned.push_back({idx, candidate, 0});
            target = &state.owned.back();
            break;
        }
    }

    if (!target) {
        error = "no private transient cas archive slot available in " + path_utf8(dst_dir);
        return false;
    }

    std::ofstream out(target->path, std::ios::binary | std::ios::in | std::ios::out | std::ios::ate);
    if (!out) {
        error = "cannot open transient archive " + path_utf8(target->path);
        return false;
    }
    const auto cur_size = static_cast<std::uint64_t>(out.tellp());
    const auto aligned = (cur_size + 15ULL) & ~15ULL;
    const auto pad = aligned - cur_size;
    if (aligned + bytes.size() > 0xFFFFFFFFULL) {
        error = "transient cas archive would exceed 4 GB";
        return false;
    }
    if (pad > 0) {
        std::array<char, 16> zeros{};
        out.write(zeros.data(), static_cast<std::streamsize>(pad));
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out) {
        error = "write failed on " + path_utf8(target->path);
        return false;
    }
    const auto written = pad + bytes.size();
    target->size = aligned + bytes.size();
    g_transient_bytes.fetch_add(written, std::memory_order_relaxed);
    out_archive_idx = static_cast<std::uint16_t>(target->idx);
    out_base_offset = static_cast<std::uint32_t>(aligned);
    state.dedup.emplace(slice_key, std::pair{out_archive_idx, out_base_offset});
    return true;
}

bool append_cas_archive(const fs::path& src, const fs::path& dst_dir,
                        std::uint16_t& out_archive_idx, std::uint32_t& out_base_offset, std::string& error) {
    std::vector<std::byte> src_bytes;
    if (!read_file_bytes(src, src_bytes)) {
        error = "cannot read " + path_utf8(src);
        return false;
    }
    return append_cas_bytes(src_bytes, dst_dir, out_archive_idx, out_base_offset, error);
}

bool patch_ebx_file_guid(std::vector<std::byte>& bytes, std::uint32_t sb_id, std::uint32_t salt) {
    if (bytes.size() < 12) return false;
    const auto read_u32_le = [&](std::size_t off) -> std::uint32_t {
        std::uint32_t v{};
        std::memcpy(&v, bytes.data() + off, 4);
        return v;
    };
    if (read_u32_le(0) != 0x46464952u) return false; // "RIFF"
    const std::size_t riff_end = static_cast<std::size_t>(read_u32_le(4)) + 8;
    if (riff_end > bytes.size()) return false;
    const std::uint32_t form = read_u32_le(8);
    if (form != 0x00584245u && form != 0x53584245u) return false; // "EBX\0" or "EBXS"
    std::size_t pos = 12;
    while (pos + 8 <= riff_end) {
        const std::uint32_t tag = read_u32_le(pos);
        const std::size_t size = read_u32_le(pos + 4);
        const std::size_t payload = pos + 8;
        if (payload + size > riff_end) break;
        if (tag == 0x58494645u && size >= 16) { // "EFIX"
            const std::uint32_t mask0 = sb_id ^ 0xA55A5AA5u;
            const std::uint32_t mask1 = salt ^ 0x5AA5A55Au;
            for (std::size_t i = 0; i < 4; ++i) {
                bytes[payload + i] ^= static_cast<std::byte>((mask0 >> (i * 8)) & 0xFFu);
                bytes[payload + 4 + i] ^= static_cast<std::byte>((mask1 >> (i * 8)) & 0xFFu);
                bytes[payload + 8 + i] ^= static_cast<std::byte>(((mask0 ^ mask1) >> (i * 8)) & 0xFFu);
                bytes[payload + 12 + i] ^= static_cast<std::byte>(((sb_id + salt + 1u) >> (i * 8)) & 0xFFu);
            }
            return true;
        }
        pos = payload + size + (size & 1u);
    }
    return false;
}

fb::Sha1 compute_sha1(std::span<const std::byte> data) noexcept {
    std::uint32_t h0 = 0x67452301u;
    std::uint32_t h1 = 0xEFCDAB89u;
    std::uint32_t h2 = 0x98BADCFEu;
    std::uint32_t h3 = 0x10325476u;
    std::uint32_t h4 = 0xC3D2E1F0u;

    const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8ULL;
    std::vector<std::uint8_t> msg(data.size());
    if (!data.empty()) std::memcpy(msg.data(), data.data(), data.size());
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) msg.push_back(0u);
    for (int shift = 56; shift >= 0; shift -= 8)
        msg.push_back(static_cast<std::uint8_t>((bit_len >> shift) & 0xFFu));

    const auto rotl = [](std::uint32_t v, int n) noexcept { return (v << n) | (v >> (32 - n)); };
    for (std::size_t off = 0; off < msg.size(); off += 64u) {
        std::uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            const std::size_t p = off + static_cast<std::size_t>(i) * 4u;
            w[i] = (static_cast<std::uint32_t>(msg[p]) << 24) |
                   (static_cast<std::uint32_t>(msg[p + 1]) << 16) |
                   (static_cast<std::uint32_t>(msg[p + 2]) << 8) |
                   static_cast<std::uint32_t>(msg[p + 3]);
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

        std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f{}, k{};
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const std::uint32_t temp = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = temp;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    fb::Sha1 out{};
    const std::array<std::uint32_t, 5> h{h0, h1, h2, h3, h4};
    for (std::size_t i = 0; i < 5; ++i) {
        out.bytes[i * 4 + 0] = static_cast<std::byte>((h[i] >> 24) & 0xFFu);
        out.bytes[i * 4 + 1] = static_cast<std::byte>((h[i] >> 16) & 0xFFu);
        out.bytes[i * 4 + 2] = static_cast<std::byte>((h[i] >> 8) & 0xFFu);
        out.bytes[i * 4 + 3] = static_cast<std::byte>(h[i] & 0xFFu);
    }
    return out;
}

std::string load_mod_from_dir(const std::string& mod_folder, const fs::path& explicit_dir, bool is_cached, int retry_count = 0) {
    if (!hooked.load(std::memory_order_acquire) || !original_load.load(std::memory_order_acquire))
        return "error: collection loader hook is not active.";
    CapturedLoader snap;
    {
        std::lock_guard lock(state_mutex);
        snap = captured;
        if (std::ranges::any_of(loaded_mods, [&](const std::string& m) { return _stricmp(m.c_str(), mod_folder.c_str()) == 0; }))
            return "error: " + mod_folder + " was already live-loaded in this session.";
        if (std::ranges::any_of(pending_mounts, [&](const PendingMount& pm) { return _stricmp(pm.mod_folder.c_str(), mod_folder.c_str()) == 0; }))
            return "error: " + mod_folder + " is already mounting.";
    }
    if (!snap.loader)
        return "error: no level collection load observed yet (load into a map first).";
    std::uint32_t before_total{};
    if (!read_cosmetics_manager(before_total))
        return "error: cosmetics_manager is not ready.";
    const auto active = live_mods::applied_mods();
    if (!live_mods::is_hotloaded(mod_folder) &&
        std::ranges::any_of(active, [&](const std::string& m) { return _stricmp(m.c_str(), mod_folder.c_str()) == 0; }))
        return "error: " + mod_folder + " is already enabled in the active merge.";

    const auto patch_root = dingosdk::merged_root();
    if (patch_root.empty() || !fs::is_directory(patch_root))
        return "error: merged mod patch folder is not mounted.";
    const auto mod_dir = explicit_dir.empty() ? (patch_root.parent_path() / mod_folder) : explicit_dir;
    std::error_code ec;
    const bool is_rcos_file = is_cached && fs::is_regular_file(mod_dir, ec);

    if (!is_cached) {
        const auto scan = mods::scan_mods(mods::engine_data_root());
        std::vector<mods::Mod> check_mods;
        for (const auto& entry : scan.entries) {
            if (_stricmp(entry.mod.name.c_str(), mod_folder.c_str()) == 0) {
                check_mods.push_back(entry.mod);
                break;
            }
        }
        if (check_mods.empty()) {
            mods::Mod m;
            m.name = mod_folder;
            m.directory = mod_dir;
            m.provides_layout = fs::is_regular_file(mod_dir / "Win32" / "items.toc", ec);
            check_mods.push_back(std::move(m));
        }
        mods::Catalog check_cat;
        check_cat.data_root = mods::engine_data_root();
        check_cat.mods = std::move(check_mods);
        std::optional<content_cache::Catalogs> store;
        const auto copies = mods::check_store_copies(check_cat, [&store](const std::string& key) {
            if (!store) store = content_cache::read_catalogs(content_cache::directory());
            return store->reserved(key);
        });
        const bool no_items = std::none_of(check_cat.mods.begin(), check_cat.mods.end(),
                                           [](const mods::Mod& m) { return m.provides_layout; });
        if (!copies.mods.empty() || (!copies.read && !no_items)) {
            return "error: " + mod_folder + " could not be loaded (" + std::string(mods::store_copies_problem) + ").";
        }
    }

    std::vector<std::byte> mod_toc_bytes;
    std::vector<std::byte> rcos_cas_bytes;
    if (is_rcos_file) {
        std::vector<std::byte> rcos_bytes;
        if (!read_file_bytes(mod_dir, rcos_bytes))
            return "error: failed to read " + path_utf8(mod_dir);
        std::string err;
        if (!cosmetic_cache::decode_item_blob(rcos_bytes, mod_toc_bytes, rcos_cas_bytes, err))
            return "error: failed to decode " + path_utf8(mod_dir) + ": " + err;
    } else {
        const auto mod_toc_path = mod_dir / "Win32" / "items.toc";
        if (!fs::is_regular_file(mod_toc_path))
            return "error: " + path_utf8(mod_toc_path) + " not found.";
        if (!read_file_bytes(mod_toc_path, mod_toc_bytes))
            return "error: failed to read " + path_utf8(mod_toc_path);
    }

    fb::TocDocument mod_toc;
    try {
        mod_toc = fb::read_toc(mod_toc_bytes);
    } catch (const std::exception& e) {
        return std::string("error: invalid items.toc: ") + e.what();
    }

    const auto& base_bundles = base_items_bundles();
    std::vector<fb::TocBundle> changed_bundles;
    for (const auto& b : mod_toc.bundles) {
        const auto it = base_bundles.find(ascii_lower(b.name));
        if (it == base_bundles.end() || it->second != b.region)
            changed_bundles.push_back(b);
    }
    if (changed_bundles.empty())
        return "error: no new or modified bundles found in " + mod_folder + ".";

    // Map mod patch archive index -> {target_archive_idx, base_offset}
    const auto mod_cas_dir = mod_dir / "Win32" / "configurations" / "layout" / "initialinstallpackage";
    const auto patch_cas_dir = patch_root / "Win32" / "configurations" / "layout" / "initialinstallpackage";
    struct MappedCas {
        std::uint16_t target_archive{};
        std::uint32_t base_offset{};
        std::vector<std::byte> raw_bytes;
    };
    std::map<std::uint16_t, MappedCas> mapped_archives;
    if (is_rcos_file) {
        MappedCas mapped;
        std::string err;
        if (!append_cas_bytes(rcos_cas_bytes, patch_cas_dir, mapped.target_archive, mapped.base_offset, err))
            return "error: " + err;
        mapped.raw_bytes = std::move(rcos_cas_bytes);
        mapped_archives.emplace(std::uint16_t{1}, std::move(mapped));
    } else if (fs::is_directory(mod_cas_dir, ec)) {
        for (const auto& entry : fs::directory_iterator(mod_cas_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const auto fname = ascii_lower(path_utf8(entry.path().filename()));
            if (!fname.starts_with("cas_") || !fname.ends_with(".cas")) continue;
            const auto mid = fname.substr(4, fname.size() - 8);
            if (mid.empty() || !std::all_of(mid.begin(), mid.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                continue;
            const auto src_idx = static_cast<std::uint16_t>(std::stoi(mid));
            MappedCas mapped;
            if (!read_file_bytes(entry.path(), mapped.raw_bytes))
                return "error: failed to read " + path_utf8(entry.path());
            std::string err;
            if (!append_cas_archive(entry.path(), patch_cas_dir, mapped.target_archive, mapped.base_offset, err))
                return "error: " + err;
            mapped_archives.emplace(src_idx, std::move(mapped));
        }
    }

    struct BundleLoadSpec {
        std::string name;
        std::vector<std::string> collection_names;
        std::vector<std::string> bundle_ref_names;
    };
    const std::uint32_t sb_id = next_superbundle_id++;
    const std::string sb_name = "Win32/live_cosmetic_" + std::to_string(sb_id);
    const auto game_root = mods::engine_data_root();
    std::unordered_map<std::string, std::string> item_bundle_renames;
    std::uint32_t item_unique_idx = 0;
    for (const auto& b : changed_bundles) {
        const auto lower = ascii_lower(b.name);
        if (lower.ends_with("_bundlereftable")) {
            std::string_view suffix = "_bundlereftable";
            if (lower.ends_with("_cas_main_bundlereftable"))
                suffix = "_cas_main_bundlereftable";
            else if (const auto pos = lower.rfind("_cas_"); pos != std::string::npos)
                suffix = std::string_view(lower).substr(pos);
            const auto isolated = "win32/live_cosmetic_" + std::to_string(sb_id) + "/item_" +
                                  std::to_string(item_unique_idx++) + std::string(suffix);
            item_bundle_renames.emplace(lower, isolated);
        }
    }
    std::unordered_set<std::string> present_item_ebxs;
    if (!item_bundle_renames.empty()) {
        for (const auto& b : changed_bundles) {
            if (!item_bundle_renames.contains(ascii_lower(b.name))) continue;
            try {
                const auto bregion = fb::read_bundle_region(b.region);
                fb::BinaryBundle bmanifest;
                std::size_t bebx_off = 0;
                bool has_bmanifest = false;
                if (!bregion.inlineManifest.empty()) {
                    bmanifest = fb::read_binary_bundle(bregion.inlineManifest);
                    has_bmanifest = true;
                } else if (!bregion.files.empty() && bregion.files[0].location.patch) {
                    const auto it = mapped_archives.find(bregion.files[0].location.archive);
                    if (it != mapped_archives.end()) {
                        const auto& raw = it->second.raw_bytes;
                        if (static_cast<std::uint64_t>(bregion.files[0].offset) + bregion.files[0].size <= raw.size()) {
                            const std::span<const std::byte> slice(
                                raw.data() + bregion.files[0].offset, bregion.files[0].size);
                            try {
                                bmanifest = fb::read_binary_bundle(slice);
                            } catch (...) {
                                bmanifest = fb::read_binary_bundle(fb::decode_cas(slice, {game_root}));
                            }
                            bebx_off = 1;
                            has_bmanifest = true;
                        }
                    }
                }
                if (!has_bmanifest) continue;
                for (std::size_t ei = 0; ei < bmanifest.ebx.size(); ++ei) {
                    const std::size_t fidx = bebx_off + ei;
                    if (fidx >= bregion.files.size() || !bregion.files[fidx].location.patch) continue;
                    const auto elower = ascii_lower(bmanifest.ebx[ei].name);
                    present_item_ebxs.insert(elower);
                    const auto sl = elower.rfind('/');
                    if (sl != std::string::npos && sl + 1 < elower.size())
                        present_item_ebxs.insert(elower.substr(sl + 1));
                }
            } catch (...) {}
        }
    }
    std::size_t decode_error_count = 0;
    std::size_t total_collections = 0;
    std::size_t total_bundle_refs = 0;
    std::uint32_t col_unique_idx = 0;
    std::uint32_t ref_unique_idx = 0;
    std::uint32_t guid_salt = 1;
    std::size_t mvdb_unique_idx = 0;
    std::size_t sbd_unique_idx = 0;
    std::vector<BundleLoadSpec> specs;
    for (auto& b : changed_bundles) {
        fb::BundleRegion region = fb::read_bundle_region(b.region);
        BundleLoadSpec spec;
        spec.name = b.name;
        std::unordered_set<std::size_t> already_remapped;

        const auto read_raw_cas_slice = [&](const fb::BundleFileInfo& info, std::span<const std::byte>& out) -> bool {
            if (!info.location.patch) return false;
            const auto it = mapped_archives.find(info.location.archive);
            if (it == mapped_archives.end()) return false;
            const auto& raw = it->second.raw_bytes;
            if (static_cast<std::uint64_t>(info.offset) + info.size > raw.size()) return false;
            out = std::span<const std::byte>(raw.data() + info.offset, info.size);
            return true;
        };

        const auto read_cas_payload = [&](const fb::BundleFileInfo& info, std::vector<std::byte>& out) -> bool {
            std::span<const std::byte> raw_slice;
            if (!read_raw_cas_slice(info, raw_slice)) return false;
            try {
                out = fb::decode_cas(raw_slice, {game_root});
                return true;
            } catch (const std::exception& e) {
                if (decode_error_count < 3) {
                    ++decode_error_count;
                    logging::log(logging::Level::warning, logging::Channel::customization,
                                 "Live cosmetics: decode_cas failed for bundle '{}': {}", b.name, e.what());
                }
                return false;
            }
        };

        try {
            fb::BinaryBundle manifest;
            std::size_t ebx_file_offset = 0;
            bool has_manifest = false;
            if (!region.inlineManifest.empty()) {
                manifest = fb::read_binary_bundle(region.inlineManifest);
                has_manifest = true;
            } else if (!region.files.empty()) {
                std::span<const std::byte> raw_slice;
                if (read_raw_cas_slice(region.files[0], raw_slice)) {
                    try {
                        manifest = fb::read_binary_bundle(raw_slice);
                    } catch (const std::exception&) {
                        manifest = fb::read_binary_bundle(fb::decode_cas(raw_slice, {game_root}));
                    }
                    ebx_file_offset = 1;
                    has_manifest = true;
                }
            }
            if (has_manifest) {
                bool manifest_dirty = false;
                const auto write_patched_ebx = [&](std::size_t i, const std::string& new_name,
                                                   std::vector<std::byte>& ebytes) -> bool {
                    const auto file_idx = ebx_file_offset + i;
                    const auto encoded = fb::encode_cas(ebytes, {game_root, fb::CasCompression::raw});
                    std::uint16_t new_arch{};
                    std::uint32_t new_off{};
                    std::string err;
                    if (!append_cas_bytes(encoded, patch_cas_dir, new_arch, new_off, err)) {
                        logging::log(logging::Level::warning, logging::Channel::customization,
                                     "Live cosmetics: failed to append patched EBX '{}': {}", new_name, err);
                        return false;
                    }
                    region.files[file_idx].location.patch = true;
                    region.files[file_idx].location.archive = new_arch;
                    region.files[file_idx].offset = new_off;
                    region.files[file_idx].size = static_cast<std::uint32_t>(encoded.size());
                    already_remapped.insert(file_idx);
                    manifest.ebx[i].name = new_name;
                    manifest.ebx[i].sha1 = compute_sha1(ebytes);
                    manifest.ebx[i].originalSize = ebytes.size();
                    manifest_dirty = true;
                    return true;
                };

                const auto target_lower = ascii_lower(mod_folder);
                const auto target_slash = target_lower.rfind('/');
                const auto target_leaf =
                    (target_slash != std::string::npos && target_slash + 1 < target_lower.size())
                        ? target_lower.substr(target_slash + 1)
                        : target_lower;
                std::optional<fb::Guid> target_item_guid;
                std::vector<std::size_t> col_indices;
                std::unordered_map<std::size_t, std::vector<std::byte>> decoded_ebxs;
                std::size_t repaired_assets = 0;
                std::size_t repaired_refs = 0;
                std::size_t cloned_mvdbs = 0;
                for (std::size_t i = 0; i < manifest.ebx.size(); ++i) {
                    const auto& ebx = manifest.ebx[i];
                    const auto file_idx = ebx_file_offset + i;
                    if (file_idx >= region.files.size()) continue;
                    const auto elower = ascii_lower(ebx.name);
                    const bool is_path_match = (elower == target_lower || elower.ends_with("/" + target_leaf));
                    std::vector<std::byte> ebytes;
                    if (read_cas_payload(region.files[file_idx], ebytes)) {
                        if (auto fixed = fb::ebx::repair_type_fixups(ebytes)) {
                            ebytes = std::move(fixed->bytes);
                            if (write_patched_ebx(i, manifest.ebx[i].name, ebytes)) {
                                ++repaired_assets;
                                repaired_refs += fixed->removed;
                            }
                        } else if (manifest.ebx[i].originalSize != ebytes.size()) {
                            manifest.ebx[i].originalSize = ebytes.size();
                            manifest_dirty = true;
                        }
                        try {
                            const auto doc = fb::ebx::read_document(ebytes);
                            const auto root_lower = ascii_lower(doc.rootType);
                            const auto doc_key_lower = ascii_lower(read_item_key_from_ebx(doc));
                            if (is_cached && !target_item_guid && root_lower != "delmaritemcollectionasset" &&
                                ((!doc_key_lower.empty() && doc_key_lower == target_lower) ||
                                 (is_path_match && elower.starts_with("items/")))) {
                                try {
                                    target_item_guid = fb::ebx::read_file_guid(ebytes);
                                } catch (...) {}
                            }
                            if (root_lower == "delmaritemcollectionasset") {
                                decoded_ebxs.emplace(i, std::move(ebytes));
                                col_indices.push_back(i);
                            } else if (root_lower == "meshvariationdatabase") {
                                if (patch_ebx_file_guid(ebytes, sb_id, guid_salt++)) {
                                    const auto new_mvdb_name = "live_cosmetic_" + std::to_string(sb_id) +
                                                               "/mvdb_" + std::to_string(mvdb_unique_idx++);
                                    if (write_patched_ebx(i, new_mvdb_name, ebytes))
                                        ++cloned_mvdbs;
                                }
                            }
                        } catch (const std::exception& e) {
                            if (is_cached && !target_item_guid && is_path_match && elower.starts_with("items/")) {
                                try {
                                    target_item_guid = fb::ebx::read_file_guid(ebytes);
                                } catch (...) {}
                            }
                            if (decode_error_count < 3) {
                                ++decode_error_count;
                                logging::log(logging::Level::warning, logging::Channel::customization,
                                             "Live cosmetics: read_document failed for '{}': {}", ebx.name, e.what());
                            }
                        }
                    }
                }
                if (repaired_assets > 0) {
                    logging::log(logging::Level::info, logging::Channel::customization,
                                 "Live cosmetics: repaired {} colliding type-reference fixup(s) across {} EBX asset(s) in '{}'.",
                                 repaired_refs, repaired_assets, b.name);
                }

                constexpr std::uint32_t kShaderBlockDepotResourceType = 0x73312045u;
                std::vector<std::size_t> res_ref_indices;
                const std::size_t res_file_offset = ebx_file_offset + manifest.ebx.size();
                std::size_t cloned_sbds = 0;
                for (std::size_t ri = 0; ri < manifest.resources.size(); ++ri) {
                    const auto res_file_idx = res_file_offset + ri;
                    if (res_file_idx >= region.files.size()) break;
                    if (!region.files[res_file_idx].location.patch) continue;
                    if (manifest.resources[ri].resourceType == kShaderBlockDepotResourceType) {
                        manifest.resources[ri].resourceId ^=
                            (0x5B5B000000000000ULL | (static_cast<std::uint64_t>(sb_id) << 16) |
                             static_cast<std::uint64_t>(sbd_unique_idx + 1));
                        manifest.resources[ri].name =
                            "live_cosmetic_" + std::to_string(sb_id) + "/sbd_" + std::to_string(sbd_unique_idx++);
                        manifest_dirty = true;
                        ++cloned_sbds;
                    }
                }
                if (cloned_mvdbs > 0 || cloned_sbds > 0) {
                    logging::log(logging::Level::info, logging::Channel::customization,
                                 "Live cosmetics: isolated {} MeshVariationDatabase(s) and {} ShaderBlockDepot(s) in '{}'.",
                                 cloned_mvdbs, cloned_sbds, b.name);
                }
                if (!col_indices.empty()) {
                    for (std::size_t ri = 0; ri < manifest.resources.size(); ++ri) {
                        const auto res_file_idx = res_file_offset + ri;
                        if (res_file_idx >= region.files.size()) break;
                        if (!region.files[res_file_idx].location.patch) continue;
                        if (ascii_lower(manifest.resources[ri].name).ends_with("bundlereftable"))
                            res_ref_indices.push_back(ri);
                    }
                }

                if (!col_indices.empty()) {
                    if (is_cached && !target_item_guid) {
                        logging::log(logging::Level::warning, logging::Channel::customization,
                                     "Live cosmetics: target GUID missing for streamed item '{}'; refusing unfiltered collection.",
                                     target_leaf);
                    } else {
                        for (const auto i : col_indices) {
                            auto it = decoded_ebxs.find(i);
                            if (it == decoded_ebxs.end()) continue;
                            auto& ebytes = it->second;
                            if (is_cached) {
                                try {
                                    auto doc = fb::ebx::read_document(ebytes);
                                    const auto* root = doc.root();
                                    if (!root || !root->object) continue;
                                    bool kept_any = false;
                                    for (auto& field : root->object->fields) {
                                        auto* arr = std::get_if<fb::ebx::Value::Array>(&field.value.data);
                                        if (!arr || arr->empty() ||
                                            !std::holds_alternative<fb::ebx::PointerReference>((*arr)[0].data))
                                            continue;
                                        fb::ebx::Value::Array filtered;
                                        for (auto& elem : *arr) {
                                            const auto* ref = std::get_if<fb::ebx::PointerReference>(&elem.data);
                                            if (!ref || ref->index < 0) continue;
                                            const auto idx = static_cast<std::size_t>(ref->index);
                                            const bool matches_external =
                                                ref->kind == fb::ebx::PointerKind::external &&
                                                idx < doc.imports.size() &&
                                                doc.imports[idx].fileGuid == *target_item_guid;
                                            const bool matches_internal =
                                                ref->kind == fb::ebx::PointerKind::internal &&
                                                idx < doc.instances.size() &&
                                                doc.instances[idx].instanceGuid == *target_item_guid;
                                            if (matches_external || matches_internal) {
                                                filtered.push_back(std::move(elem));
                                            }
                                        }
                                        *arr = std::move(filtered);
                                        if (!arr->empty()) kept_any = true;
                                    }
                                    if (!kept_any) continue;
                                    ebytes = fb::ebx::write_document(doc);
                                } catch (const std::exception& e) {
                                    logging::log(logging::Level::warning, logging::Channel::customization,
                                                 "Live cosmetics: failed to filter collection for '{}': {}",
                                                 target_leaf, e.what());
                                    continue;
                                }
                            }
                            if (!patch_ebx_file_guid(ebytes, sb_id, guid_salt++)) continue;
                            const auto new_name = "live_cosmetic_" + std::to_string(sb_id) + "/col_" + std::to_string(col_unique_idx++);
                            if (write_patched_ebx(i, new_name, ebytes))
                                spec.collection_names.push_back(new_name);
                        }
                    }
                    if (is_cached && spec.collection_names.empty()) {
                        logging::log(logging::Level::warning, logging::Channel::customization,
                                     "Live cosmetics: filtered out all {} collection(s) for '{}' (target_guid={}).",
                                     col_indices.size(), target_leaf, target_item_guid ? "found" : "missing");
                    }

                    std::optional<vfs::GameData> base_game_data;
                    std::optional<fb::TocDocument> base_items_toc;
                    for (const auto ri : res_ref_indices) {
                        const auto orig_res_name = manifest.resources[ri].name;
                        const auto orig_res_lower = ascii_lower(orig_res_name);
                        const std::uint64_t old_res_id = manifest.resources[ri].resourceId;
                        const std::uint64_t new_res_id =
                            old_res_id ^ (0x5A5A000000000000ULL | (static_cast<std::uint64_t>(sb_id) << 16) |
                                          static_cast<std::uint64_t>(ri + 1));
                        const auto new_ref_name = "live_cosmetic_" + std::to_string(sb_id) + "/ref_" + std::to_string(ref_unique_idx++);

                        std::optional<std::size_t> matched_ei;
                        for (std::size_t ei = 0; ei < manifest.ebx.size(); ++ei) {
                            if (ascii_lower(manifest.ebx[ei].name) == orig_res_lower) {
                                matched_ei = ei;
                                break;
                            }
                        }
                        if (!matched_ei) continue;
                        const auto ei = *matched_ei;
                        const auto ebx_file_idx = ebx_file_offset + ei;
                        if (ebx_file_idx >= region.files.size()) continue;

                        std::vector<std::byte> ref_ebytes;
                        if (region.files[ebx_file_idx].location.patch) {
                            if (!read_cas_payload(region.files[ebx_file_idx], ref_ebytes)) continue;
                        } else {
                            try {
                                if (!base_game_data) {
                                    base_game_data.emplace(game_root);
                                    base_items_toc.emplace(base_game_data->read_toc("Win32/items.toc"));
                                }
                                auto stock_bundle = base_game_data->read_bundle(*base_items_toc, ascii_lower(b.name));
                                if (!stock_bundle) continue;
                                std::size_t stock_ei{};
                                if (!stock_bundle->find(fb::AssetKind::ebx, orig_res_lower, &stock_ei)) continue;
                                const auto* stock_payload = stock_bundle->payload(fb::AssetKind::ebx, stock_ei);
                                if (!stock_payload) continue;
                                ref_ebytes = base_game_data->read(*stock_payload);
                            } catch (const std::exception& e) {
                                logging::log(logging::Level::warning, logging::Channel::customization,
                                             "Live cosmetics: failed to read stock '{}' from Data/: {}", orig_res_name, e.what());
                                continue;
                            }
                        }

                        try {
                            const auto doc = fb::ebx::read_document(ref_ebytes);
                            if (!patch_ebx_file_guid(ref_ebytes, sb_id, guid_salt++)) continue;
                            bool patched_res_ref = false;
                            for (const auto off : doc.resourceRefOffsets) {
                                const std::size_t pos = doc.dataStart + static_cast<std::size_t>(off);
                                if (pos + sizeof(std::uint64_t) > ref_ebytes.size()) continue;
                                std::uint64_t cur{};
                                std::memcpy(&cur, ref_ebytes.data() + pos, sizeof(cur));
                                if (cur == old_res_id) {
                                    std::memcpy(ref_ebytes.data() + pos, &new_res_id, sizeof(new_res_id));
                                    patched_res_ref = true;
                                }
                            }
                            if (!patched_res_ref) {
                                logging::log(logging::Level::warning, logging::Channel::customization,
                                             "Live cosmetics: BundleRefTable '{}' had no matching resourceId {:#x}.",
                                             orig_res_name, old_res_id);
                                continue;
                            }
                            const auto res_file_idx = res_file_offset + ri;
                            std::vector<std::byte> res_bytes;
                            if (read_cas_payload(region.files[res_file_idx], res_bytes)) {
                                const auto rewritten = fb::bundle_ref::rewrite_bundles(
                                    {res_bytes, manifest.resources[ri].resourceMeta},
                                    item_bundle_renames,
                                    present_item_ebxs.empty() ? nullptr : &present_item_ebxs);
                                if (is_cached && !present_item_ebxs.empty() && rewritten.rewritten_bundles == 0) {
                                    logging::log(logging::Level::warning, logging::Channel::customization,
                                                 "Live cosmetics: BundleRefTable '{}' matched 0 presets for '{}'; skipping.",
                                                 orig_res_name, target_leaf);
                                    continue;
                                }
                                if (rewritten.rewritten_bundles > 0) {
                                    const auto encoded_res =
                                        fb::encode_cas(rewritten.resource, {game_root, fb::CasCompression::raw});
                                    std::uint16_t res_arch{};
                                    std::uint32_t res_off{};
                                    std::string err;
                                    if (!append_cas_bytes(encoded_res, patch_cas_dir, res_arch, res_off, err)) {
                                        logging::log(logging::Level::warning, logging::Channel::customization,
                                                     "Live cosmetics: failed to append rewritten BundleRefTable RES '{}': {}",
                                                     new_ref_name, err);
                                        continue;
                                    }
                                    region.files[res_file_idx].location.patch = true;
                                    region.files[res_file_idx].location.archive = res_arch;
                                    region.files[res_file_idx].offset = res_off;
                                    region.files[res_file_idx].size = static_cast<std::uint32_t>(encoded_res.size());
                                    already_remapped.insert(res_file_idx);
                                    manifest.resources[ri].resourceMeta = rewritten.resourceMeta;
                                    manifest.resources[ri].originalSize = rewritten.resource.size();
                                    manifest.resources[ri].sha1 = compute_sha1(rewritten.resource);
                                    logging::log(logging::Level::info, logging::Channel::customization,
                                                 "Live cosmetics: isolated {} item bundle(s) in BundleRefTable '{}' -> '{}'.",
                                                 rewritten.rewritten_bundles, orig_res_name, new_ref_name);
                                }
                            }
                            manifest.resources[ri].resourceId = new_res_id;
                            manifest.resources[ri].name = new_ref_name;
                            manifest_dirty = true;
                            if (write_patched_ebx(ei, new_ref_name, ref_ebytes))
                                spec.bundle_ref_names.push_back(new_ref_name);
                        } catch (const std::exception& e) {
                            logging::log(logging::Level::warning, logging::Channel::customization,
                                         "Live cosmetics: failed to clone BundleRefTable '{}': {}", orig_res_name, e.what());
                        }
                    }
                }

                if (manifest_dirty) {
                    const auto new_manifest = fb::write_binary_bundle(manifest);
                    if (!region.inlineManifest.empty()) {
                        region.inlineManifest = new_manifest;
                    } else {
                        std::uint16_t new_arch{};
                        std::uint32_t new_off{};
                        std::string err;
                        if (!append_cas_bytes(new_manifest, patch_cas_dir, new_arch, new_off, err))
                            return "error: failed to append patched manifest: " + err;
                        region.files[0].location.patch = true;
                        region.files[0].location.archive = new_arch;
                        region.files[0].offset = new_off;
                        region.files[0].size = static_cast<std::uint32_t>(new_manifest.size());
                        already_remapped.insert(0);
                    }
                }
            }
        } catch (const std::exception& e) {
            logging::log(logging::Level::warning, logging::Channel::customization,
                         "Live cosmetics: failed to scan bundle '{}': {}", b.name, e.what());
        }

        total_collections += spec.collection_names.size();
        total_bundle_refs += spec.bundle_ref_names.size();

        for (std::size_t fi = 0; fi < region.files.size(); ++fi) {
            if (already_remapped.contains(fi)) continue;
            auto& file = region.files[fi];
            if (!file.location.patch) continue;
            const auto it = mapped_archives.find(file.location.archive);
            if (it == mapped_archives.end())
                return "error: bundle " + b.name + " references unmapped patch archive " + std::to_string(file.location.archive);
            file.location.archive = it->second.target_archive;
            file.offset += it->second.base_offset;
        }
        b.region = fb::write_bundle_region(region.files, region.inlineManifest);
        specs.push_back(std::move(spec));
    }
    logging::log(logging::Level::info, logging::Channel::customization,
                 "Live cosmetics: scanned {} changed bundle(s) -> {} collection(s), {} BundleRefTable(s).",
                 changed_bundles.size(), total_collections, total_bundle_refs);

    std::size_t renamed_idx = 0;
    for (std::size_t i = 0; i < changed_bundles.size(); ++i) {
        const bool is_catalog_bundle = !specs[i].collection_names.empty() || !specs[i].bundle_ref_names.empty();
        if (is_catalog_bundle && base_bundles.contains(ascii_lower(changed_bundles[i].name))) {
            changed_bundles[i].name = "win32/live_cosmetic_" + std::to_string(sb_id) + "/shared_" + std::to_string(renamed_idx++);
            specs[i].name = changed_bundles[i].name;
        } else if (const auto it = item_bundle_renames.find(ascii_lower(changed_bundles[i].name));
                   it != item_bundle_renames.end()) {
            changed_bundles[i].name = it->second;
            specs[i].name = it->second;
        }
        auto lower_name = ascii_lower(specs[i].name);
        if (lower_name.starts_with("win32/"))
            specs[i].name = specs[i].name.substr(6);
    }

    fs::path base_items_toc_path;
    {
        std::lock_guard lock(state_mutex);
        base_items_toc_path =
            !active_items_toc_path.empty() ? active_items_toc_path : (patch_root / "Win32" / "items.toc");
    }
    std::vector<std::byte> current_items_bytes;
    if (!read_file_bytes(base_items_toc_path, current_items_bytes))
        return "error: failed to read " + path_utf8(base_items_toc_path);

    fb::TocDocument merged_toc;
    try {
        merged_toc = fb::read_toc(current_items_bytes);
    } catch (const std::exception& e) {
        return std::string("error: invalid base items.toc: ") + e.what();
    }

    std::unordered_map<std::string, std::size_t> bundle_idx;
    bundle_idx.reserve(merged_toc.bundles.size() + changed_bundles.size());
    for (std::size_t i = 0; i < merged_toc.bundles.size(); ++i)
        bundle_idx[ascii_lower(merged_toc.bundles[i].name)] = i;
    for (const auto& cb : changed_bundles) {
        const auto key = ascii_lower(cb.name);
        if (const auto it = bundle_idx.find(key); it != bundle_idx.end()) {
            merged_toc.bundles[it->second] = cb;
        } else {
            bundle_idx[key] = merged_toc.bundles.size();
            merged_toc.bundles.push_back(cb);
        }
    }

    auto guid_less = [](const fb::Guid& a, const fb::Guid& b) {
        return std::memcmp(a.bytes.data(), b.bytes.data(), a.bytes.size()) < 0;
    };
    std::map<fb::Guid, std::size_t, decltype(guid_less)> chunk_idx(guid_less);
    for (std::size_t i = 0; i < merged_toc.chunks.size(); ++i)
        chunk_idx[merged_toc.chunks[i].guid] = i;
    for (auto c : mod_toc.chunks) {
        if (c.location.patch) {
            const auto it = mapped_archives.find(c.location.archive);
            if (it == mapped_archives.end())
                return "error: chunk references unmapped patch archive " + std::to_string(c.location.archive);
            c.location.archive = it->second.target_archive;
            c.offset += it->second.base_offset;
        }
        if (const auto it = chunk_idx.find(c.guid); it != chunk_idx.end()) {
            merged_toc.chunks[it->second] = c;
        } else {
            chunk_idx[c.guid] = merged_toc.chunks.size();
            merged_toc.chunks.push_back(c);
        }
    }

    const auto toc_bytes = fb::write_patch_toc(merged_toc.bundles, merged_toc.chunks);
    const auto toc_out_path = patch_root / "Win32" / ("items_live_" + std::to_string(sb_id) + ".toc");
    if (!write_file_bytes(toc_out_path, toc_bytes))
        return "error: failed to write " + path_utf8(toc_out_path);
    record_transient_file(patch_root, toc_out_path);
    g_transient_bytes.fetch_add(toc_bytes.size(), std::memory_order_relaxed);

    std::string reg_problem;
    if (!live_mods::refresh_toc("Win32/items", toc_out_path, reg_problem))
        return "error: Win32/items TOC refresh failed: " + reg_problem;
    {
        std::lock_guard lock(state_mutex);
        active_items_toc_path = toc_out_path;
    }
    {
        std::error_code ec_toc;
        const auto win32_dir = patch_root / "Win32";
        for (const auto& entry : fs::directory_iterator(win32_dir, ec_toc)) {
            if (!entry.is_regular_file(ec_toc)) continue;
            const auto name = ascii_lower(path_utf8(entry.path().filename()));
            if (name.starts_with("items_live_") && name.ends_with(".toc") && entry.path() != toc_out_path)
                fs::remove(entry.path(), ec_toc);
        }
    }

    std::uintptr_t table_ptr{};
    std::uint32_t slot_off{};
    void* streamer_mgr{};
    if (!memory::peek(installed_base + native::bundle_streamer_table, table_ptr) || !table_ptr ||
        !memory::peek(installed_base + native::bundle_streamer_offset, slot_off) ||
        !memory::peek(table_ptr + slot_off, streamer_mgr) || !streamer_mgr)
        return "error: dynamic bundle streamer is not ready.";

    void* cosmetics_mgr{};
    memory::peek(reinterpret_cast<std::uintptr_t>(snap.loader) + native::loader_cosmetics_manager_offset, cosmetics_mgr);
    if (!cosmetics_mgr)
        return "error: cosmetics_manager pointer on loader is null.";

    using InitRequestFn = void* (*)(void* req, const char* bundle_name, std::uint16_t flags, std::uint8_t mode);
    using RequestMountFn = void* (*)(void* mgr, void* handle_out, const void* req);
    using DestroyStringFn = void (*)(void* str_at_48);
    const auto init_req = reinterpret_cast<InitRequestFn>(installed_base + native::init_bundle_request);
    const auto req_mount = reinterpret_cast<RequestMountFn>(installed_base + native::request_bundle_mount);
    const auto destroy_str = reinterpret_cast<DestroyStringFn>(installed_base + native::destroy_request_string);

    std::size_t queued_bundles = 0;
    for (const auto& spec : specs) {
        if (spec.collection_names.empty()) continue;
        std::string* pinned_bname{};
        {
            std::lock_guard lock(state_mutex);
            pinned_strings.push_back(spec.name);
            pinned_bname = &pinned_strings.back();
        }

        alignas(16) std::array<std::byte, native::bundle_request_size> req_buf{};
        init_req(req_buf.data(), pinned_bname->c_str(), 0xFFFFu, 0);
        const std::uint32_t alloc_fresh_comp = 2;
        std::memcpy(req_buf.data() + native::bundle_request_comp_mode_offset, &alloc_fresh_comp, sizeof(alloc_fresh_comp));
        const std::uint8_t high_prio = 0xFEu;
        std::memcpy(req_buf.data() + native::bundle_request_prio_offset, &high_prio, sizeof(high_prio));

        PendingMount pm;
        pm.mod_folder = mod_folder;
        pm.explicit_dir = explicit_dir;
        pm.is_cached = is_cached;
        pm.retry_count = retry_count;
        pm.sb_name = sb_name;
        pm.streamer_mgr = streamer_mgr;
        pm.cosmetics_mgr = cosmetics_mgr;
        pm.collection_names = spec.collection_names;
        pm.bundle_ref_names = spec.bundle_ref_names;
        pm.start_tick_ms = GetTickCount64();
        pm.last_kick_ms = pm.start_tick_ms;

        req_mount(streamer_mgr, pm.handle_out.data(), req_buf.data());
        destroy_str(req_buf.data() + native::bundle_request_str_offset);

        if (pm.handle_out[0] == 0) {
            logging::log(logging::Level::warning, logging::Channel::customization,
                         "Live cosmetics: streamer rejected mount '{}' (null handle).", spec.name);
            if (is_cached && retry_count < 1 && !explicit_dir.empty()) {
                std::lock_guard qlock(queue_mutex);
                pending_loads.push_back({mod_folder, explicit_dir, true, retry_count + 1, GetTickCount64() + 2000});
            }
            continue;
        }

        logging::log(logging::Level::info, logging::Channel::customization,
                     "Live cosmetics: requested streamer mount '{}' ({} collection(s), {} ref table(s)).",
                     spec.name, spec.collection_names.size(), spec.bundle_ref_names.size());
        {
            std::lock_guard lock(state_mutex);
            pending_mounts.push_back(std::move(pm));
        }
        ++queued_bundles;
    }
    if (queued_bundles == 0)
        return "error: no collection bundles found to mount in " + mod_folder + ".";

    return std::format("Queued streamer mount for '{}' ({}, {} bundle(s)); waiting for streaming...",
                       mod_folder, sb_name, queued_bundles);
}

void poll_pending_mounts() {
    std::vector<PendingMount> active;
    {
        std::lock_guard lock(state_mutex);
        if (pending_mounts.empty()) return;
        active.swap(pending_mounts);
    }

    const auto resolve = reinterpret_cast<ResolveAsset>(installed_base + native::resolve_asset);
    auto* const type_tag = reinterpret_cast<void*>(installed_base + native::asset_type_tag);
    using RegisterNamedFn = void (*)(void*, void**, std::uint8_t);
    using IsMountedFn = std::uint64_t (*)(const void* handle);
    using GetCompartmentFn = std::uint16_t (*)(void* mgr, const void* handle);
    using ReleaseHandleFn = int (*)(void* handle, int force);
    using KickBundleMgrFn = void (*)(void* bundle_mgr);
    const auto register_named_fn = reinterpret_cast<RegisterNamedFn>(installed_base + native::register_named);
    const auto is_mounted_fn = reinterpret_cast<IsMountedFn>(installed_base + native::is_bundle_mounted);
    const auto get_comp_fn = reinterpret_cast<GetCompartmentFn>(installed_base + native::get_bundle_compartment);
    const auto release_handle_fn = reinterpret_cast<ReleaseHandleFn>(installed_base + native::release_bundle_handle);
    const auto kick_bundle_mgr_fn = reinterpret_cast<KickBundleMgrFn>(installed_base + native::kick_bundle_manager);
    const std::uint64_t now_ms = GetTickCount64();

    std::vector<PendingMount> still_waiting;
    for (auto& pm : active) {
        const std::uint64_t elapsed_ms = now_ms >= pm.start_tick_ms ? (now_ms - pm.start_tick_ms) : 0;
        const bool ready = (is_mounted_fn(pm.handle_out.data()) & 0xFFu) != 0;
        std::int32_t cur_state = -1;
        std::uint16_t cur_ncomp = 0xbbf;
        if (!ready && pm.handle_out[0] != 0) {
            memory::peek(pm.handle_out[0] + native::bundle_handle_state_offset, cur_state);
            memory::peek(pm.handle_out[0] + native::bundle_handle_ncomp_offset, cur_ncomp);
        }
        const std::uint64_t timeout_ms = (cur_state == 1 && cur_ncomp != 0xbbf) ? 60000ULL : 10000ULL;
        const bool timed_out = (elapsed_ms >= timeout_ms);
        if (!ready && !timed_out) {
            if (cur_state == 1 && cur_ncomp != 0xbbf && pm.streamer_mgr != nullptr &&
                now_ms >= pm.last_kick_ms + 500) {
                void* bundle_mgr{};
                if (memory::peek(reinterpret_cast<std::uintptr_t>(pm.streamer_mgr) + native::streamer_bundle_manager_offset, bundle_mgr) &&
                    bundle_mgr != nullptr) {
                    kick_bundle_mgr_fn(bundle_mgr);
                }
                pm.last_kick_ms = now_ms;
            }
            still_waiting.push_back(std::move(pm));
            continue;
        }

        const std::uint16_t comp = ready ? get_comp_fn(pm.streamer_mgr, pm.handle_out.data()) : 0xbbf;
        struct FbArray {
            std::uint32_t pad[3]{};
            std::uint32_t count{};
            void* items[256]{};
        };
        FbArray arr{};
        std::size_t ref_ok = 0;

        std::uint32_t before_total{};
        read_cosmetics_manager(before_total);
        const auto before_names = snapshot_catalog_names();

        if (comp != 0xbbf) {
            std::vector<void*> resolved_cols;
            for (const auto& cname : pm.collection_names) {
                if (void* asset = resolve(comp, cname.c_str(), type_tag, 0))
                    resolved_cols.push_back(asset);
            }
            for (std::size_t off = 0; off < resolved_cols.size(); off += 256) {
                FbArray batch{};
                batch.count = static_cast<std::uint32_t>(
                    std::min<std::size_t>(256, resolved_cols.size() - off));
                for (std::uint32_t j = 0; j < batch.count; ++j)
                    batch.items[j] = resolved_cols[off + j];
                void* arr_ptr = batch.items;
                register_named_fn(pm.cosmetics_mgr, &arr_ptr, 1);
            }
            arr.count = static_cast<std::uint32_t>(resolved_cols.size());
            for (const auto& rname : pm.bundle_ref_names) {
                if (void* asset = resolve(comp, rname.c_str(), type_tag, 0)) {
                    std::lock_guard lock(fallback_mutex);
                    if (std::ranges::find(fallback_tables, asset) == fallback_tables.end())
                        fallback_tables.push_back(asset);
                    ++ref_ok;
                    logging::log(logging::Level::info, logging::Channel::customization,
                                 "Live cosmetics: BundleRefTable '{}' -> {} (comp {}).", rname, asset, comp);
                } else {
                    logging::log(logging::Level::warning, logging::Channel::customization,
                                 "Live cosmetics: BundleRefTable '{}' did not resolve in comp {}.", rname, comp);
                }
            }
            std::lock_guard lock(state_mutex);
            mounted_handles.push_back(pm.handle_out);
        }

        std::uint32_t after_total{};
        read_cosmetics_manager(after_total);
        const auto after_names = snapshot_catalog_names();
        std::vector<std::string> added_items;
        for (const auto& n : after_names)
            if (!before_names.contains(n)) added_items.push_back(n);
        std::ranges::sort(added_items);

        std::string preview;
        for (std::size_t i = 0; i < added_items.size() && i < 6; ++i)
            preview += (preview.empty() ? "" : ", ") + added_items[i];
        if (added_items.size() > 6) preview += ", ...";

        std::string timeout_diag;
        if (timed_out && !ready) {
            std::uint8_t node_flags = 0;
            std::uint8_t streamer_active = 0;
            std::int32_t streamer_pending = -1;
            if (pm.handle_out[0] != 0) {
                memory::peek(pm.handle_out[0] + native::bundle_handle_flags_offset, node_flags);
            }
            if (pm.streamer_mgr != nullptr) {
                const auto sm = reinterpret_cast<std::uintptr_t>(pm.streamer_mgr);
                memory::peek(sm + native::streamer_active_offset, streamer_active);
                memory::peek(sm + native::streamer_pending_offset, streamer_pending);
            }
            timeout_diag = std::format(", timeout (state={}, flags={:#x}, ncomp={}, sact={}, spend={})",
                                       cur_state, node_flags, cur_ncomp, streamer_active, streamer_pending);
            if (pm.handle_out[0] != 0) {
                release_handle_fn(pm.handle_out.data(), 0);
            }
            if (pm.is_cached && pm.retry_count < 1 && !pm.explicit_dir.empty()) {
                std::lock_guard qlock(queue_mutex);
                pending_loads.push_back(
                    {pm.mod_folder, pm.explicit_dir, true, pm.retry_count + 1, GetTickCount64() + 2000});
            }
        }

        const auto msg = std::format(
            "Live-loaded '{}' ({}, {} ms, comp={}, resolved {}/{} col(s), {}/{} ref(s){}): catalog {} -> {} (+{} item(s){}).",
            pm.mod_folder, pm.sb_name, elapsed_ms, comp, arr.count, pm.collection_names.size(),
            ref_ok, pm.bundle_ref_names.size(), timeout_diag,
            before_total, after_total, added_items.size(),
            preview.empty() ? "" : ": " + preview);

        {
            std::lock_guard lock(state_mutex);
            if (comp != 0xbbf && arr.count > 0) {
                loaded_mods.push_back(pm.mod_folder);
                if (pm.is_cached) {
                    const auto add_cached_key = [&](std::string_view name) {
                        const auto lower = ascii_lower(name);
                        if (lower.empty()) return;
                        cached_loaded_items.insert(lower);
                        const auto sl = lower.rfind('/');
                        if (sl != std::string::npos && sl + 1 < lower.size())
                            cached_loaded_items.insert(lower.substr(sl + 1));
                    };
                    add_cached_key(pm.mod_folder);
                    for (const auto& item : added_items) add_cached_key(item);
                }
                for (const auto& item : added_items) loaded_items.push_back(item);
                revision.fetch_add(1, std::memory_order_release);
            }
            last_result = msg;
        }
        if (comp != 0xbbf && arr.count > 0 && !pm.is_cached) {
            item_origins::register_live_items(pm.mod_folder, added_items);
            live_mods::note_hotloaded(pm.mod_folder);
            mod_store::rescan();
            {
                std::lock_guard lock(item_index_mutex);
                item_index_started = false;
            }
            warm_item_packages();
        } else if (!pm.is_cached) {
            mod_store::rescan();
        }
        logging::log(arr.count > 0 ? logging::Level::info : logging::Level::warning,
                     logging::Channel::customization, "Live cosmetics: {}", msg);
    }

    if (!still_waiting.empty()) {
        std::lock_guard lock(state_mutex);
        for (auto& pm : still_waiting)
            pending_mounts.push_back(std::move(pm));
    }
}
} // namespace

bool install(std::uintptr_t base) noexcept {
    try {
        if (!base || !matches(base + native::load_collection_bundle, native::load_collection_bundle_prefix))
            return false;
        installed_base = base;
        auto* const target = reinterpret_cast<void*>(base + native::load_collection_bundle);
        void* previous{};
        if (hook_prepare(target, reinterpret_cast<void*>(&load_collection_hook), &previous) != HookOk)
            return false;
        original_load.store(reinterpret_cast<LoadCollectionBundle>(previous), std::memory_order_release);
        if (hook_enable(target) != HookOk) {
            hook_remove(target);
            original_load.store(nullptr, std::memory_order_release);
            return false;
        }
        hooked.store(true, std::memory_order_release);
        try {
            const auto patch_root = dingosdk::merged_root();
            if (!patch_root.empty()) {
                std::error_code ec_toc;
                for (const auto& entry : fs::directory_iterator(patch_root / "Win32", ec_toc)) {
                    if (!entry.is_regular_file(ec_toc)) continue;
                    const auto name = ascii_lower(path_utf8(entry.path().filename()));
                    if (name.starts_with("items_live_") && name.ends_with(".toc"))
                        fs::remove(entry.path(), ec_toc);
                }
            }
        } catch (...) {}
        return true;
    } catch (...) {
        return false;
    }
}

bool ready() noexcept {
    if (!hooked.load(std::memory_order_acquire) || !original_load.load(std::memory_order_acquire))
        return false;
    {
        std::lock_guard lock(state_mutex);
        if (!captured.loader) return false;
    }
    std::uint32_t total{};
    return read_cosmetics_manager(total) != 0;
}

void note_items_toc_reset() noexcept {
    {
        std::lock_guard lock(state_mutex);
        active_items_toc_path.clear();
    }
    {
        std::lock_guard lock(blob_cache_mutex);
        blob_cache.clear();
        blob_cache_bytes = 0;
    }
    {
        std::lock_guard lock(item_index_mutex);
        item_index_started = false;
        item_index_ready = false;
    }
}

void request_load_mod(std::string mod_folder) {
    if (mod_folder.empty()) return;
    std::lock_guard lock(queue_mutex);
    pending_loads.push_back({std::move(mod_folder), {}, false});
}

void request_wear_item(std::string item_name) {
    if (item_name.empty()) return;
    std::lock_guard lock(queue_mutex);
    pending_wears.push_back(std::move(item_name));
}

void tick() noexcept {
    static bool warmed = false;
    if (!warmed && ready()) {
        warmed = true;
        warm_item_packages();
    }
    try {
        poll_pending_mounts();
    } catch (...) {}
    std::vector<PendingLoad> loads;
    std::vector<std::string> wears;
    const std::uint64_t now_ms = GetTickCount64();
    {
        std::lock_guard lock(queue_mutex);
        if (pending_loads.empty() && pending_wears.empty()) return;
        for (auto it = pending_loads.begin(); it != pending_loads.end();) {
            if (it->retry_after_ms == 0 || now_ms >= it->retry_after_ms) {
                loads.push_back(std::move(*it));
                it = pending_loads.erase(it);
            } else {
                ++it;
            }
        }
        wears.swap(pending_wears);
    }
    for (const auto& item : loads) {
        std::string result;
        try {
            result = load_mod_from_dir(item.label, item.dir, item.is_cached, item.retry_count);
        } catch (const std::exception& e) {
            result = std::string("error: ") + e.what();
        } catch (...) {
            result = "error: unexpected error loading '" + item.label + "'.";
        }
        {
            std::lock_guard lock(state_mutex);
            last_result = result;
        }
        const bool is_err = result.starts_with("error:");
        logging::log(is_err ? logging::Level::warning : logging::Level::info,
                     logging::Channel::customization, "Live cosmetics: {}", result);
    }
    for (const auto& item : wears) {
        try {
            const auto err = outfit_overlay::set_layers("livecosmetic", {item});
            logging::log(err.empty() ? logging::Level::info : logging::Level::warning,
                         logging::Channel::customization,
                         "Live cosmetics: wear '{}' -> {}", item, err.empty() ? "queued" : err);
        } catch (...) {}
    }
}

std::string status() {
    CapturedLoader snap;
    std::size_t mod_count{}, item_count{};
    std::string last;
    {
        std::lock_guard lock(state_mutex);
        snap = captured;
        mod_count = loaded_mods.size();
        item_count = loaded_items.size();
        last = last_result;
    }
    std::uint32_t total{};
    const auto mgr = read_cosmetics_manager(total);
    std::size_t tables{};
    {
        std::lock_guard lock(fallback_mutex);
        tables = fallback_tables.size();
    }
    return std::format(
        "hook={} loader={} compartment={} last_bundle='{}' catalog={} (mgr={}) live_mods={} live_items={} ref_tables={}{}",
        hooked.load() ? "on" : "off", snap.loader, snap.compartment, snap.bundle_name,
        total, reinterpret_cast<void*>(mgr), mod_count, item_count, tables,
        last.empty() ? "" : " last='" + last + "'");
}

std::vector<void*> fallback_bundle_ref_tables() {
    std::lock_guard lock(fallback_mutex);
    return fallback_tables;
}

std::uint64_t catalog_revision() noexcept { return revision.load(std::memory_order_acquire); }

bool item_index_is_ready() noexcept {
    try {
        std::lock_guard lock(item_index_mutex);
        return item_index_ready;
    } catch (...) {
        return false;
    }
}

void warm_item_packages() noexcept {
    std::uint64_t gen{};
    {
        std::lock_guard lock(item_index_mutex);
        if (item_index_started) return;
        item_index_started = true;
        item_index_rebuilding.store(true, std::memory_order_release);
        gen = item_index_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    std::thread([gen]() {
        struct Guard {
            std::uint64_t gen;
            ~Guard() {
                if (item_index_generation.load(std::memory_order_acquire) == gen)
                    item_index_rebuilding.store(false, std::memory_order_release);
            }
        } guard{gen};
        try {
            const auto patch_root = dingosdk::merged_root();
            if (patch_root.empty() || !fs::is_directory(patch_root)) {
                std::lock_guard lock(item_index_mutex);
                if (item_index_generation.load(std::memory_order_acquire) == gen) item_index_ready = true;
                return;
            }
            const auto mods_root = patch_root.parent_path();
            const auto game_root = mods::engine_data_root();
            const auto applied = live_mods::applied_mods();
            std::unordered_map<std::string, std::string> folder_map;
            std::unordered_map<std::string, std::string> ebx_map;
            std::error_code ec;
            for (const auto& folder : applied) {
                const auto toc_path = mods_root / folder / "Win32" / "items.toc";
                if (!fs::is_regular_file(toc_path, ec)) continue;
                std::vector<std::byte> toc_bytes;
                if (!read_file_bytes(toc_path, toc_bytes)) continue;
                fb::TocDocument toc;
                try {
                    toc = fb::read_toc(toc_bytes);
                } catch (...) {
                    continue;
                }
                const auto cas_dir = mods_root / folder / "Win32" / "configurations" / "layout" / "initialinstallpackage";
                std::unordered_map<std::uint16_t, std::vector<std::byte>> cas_cache;
                auto get_cas = [&](std::uint16_t arch) -> const std::vector<std::byte>* {
                    auto it = cas_cache.find(arch);
                    if (it == cas_cache.end()) {
                        std::vector<std::byte> raw;
                        const auto padded = cas_dir / std::format("cas_{:02d}.cas", arch);
                        const auto plain = cas_dir / ("cas_" + std::to_string(arch) + ".cas");
                        if (read_file_bytes(padded, raw) || read_file_bytes(plain, raw))
                            it = cas_cache.emplace(arch, std::move(raw)).first;
                    }
                    return it != cas_cache.end() ? &it->second : nullptr;
                };
                for (const auto& b : toc.bundles) {
                    try {
                        const auto region = fb::read_bundle_region(b.region);
                        if (std::none_of(region.files.begin(), region.files.end(),
                                         [](const fb::BundleFileInfo& f) { return f.location.patch; }))
                            continue;
                        fb::BinaryBundle manifest;
                        std::size_t ebx_off = 0;
                        bool has_manifest = false;
                        if (!region.inlineManifest.empty()) {
                            manifest = fb::read_binary_bundle(region.inlineManifest);
                            has_manifest = true;
                        } else if (!region.files.empty() && region.files[0].location.patch) {
                            const auto& f = region.files[0];
                            if (const auto* cas = get_cas(f.location.archive);
                                cas && static_cast<std::uint64_t>(f.offset) + f.size <= cas->size()) {
                                const std::span<const std::byte> slice(cas->data() + f.offset, f.size);
                                try {
                                    manifest = fb::read_binary_bundle(slice);
                                } catch (...) {
                                    manifest = fb::read_binary_bundle(fb::decode_cas(slice, {game_root}));
                                }
                                ebx_off = 1;
                                has_manifest = true;
                            }
                        }
                        if (!has_manifest) continue;
                        for (std::size_t ei = 0; ei < manifest.ebx.size(); ++ei) {
                            const auto fidx = ebx_off + ei;
                            if (fidx >= region.files.size() || !region.files[fidx].location.patch) continue;
                            const auto lower = ascii_lower(manifest.ebx[ei].name);
                            const auto slash = lower.rfind('/');
                            const auto leaf = (slash != std::string::npos && slash + 1 < lower.size())
                                                  ? lower.substr(slash + 1)
                                                  : lower;
                            if (!lower.starts_with("items/") && !leaf.starts_with("own_")) continue;
                            folder_map.try_emplace(lower, folder);
                            ebx_map.try_emplace(lower, lower);
                            if (leaf != lower) {
                                folder_map.try_emplace(leaf, folder);
                                ebx_map.try_emplace(leaf, lower);
                            }
                            const auto& ef = region.files[fidx];
                            if (const auto* cas = get_cas(ef.location.archive);
                                cas && static_cast<std::uint64_t>(ef.offset) + ef.size <= cas->size()) {
                                try {
                                    const std::span<const std::byte> slice(cas->data() + ef.offset, ef.size);
                                    const auto decoded = fb::decode_cas(slice, {game_root});
                                    const auto doc = fb::ebx::read_document(decoded);
                                    const auto key = read_item_key_from_ebx(doc);
                                    if (!key.empty()) {
                                        const auto key_lower = ascii_lower(key);
                                        folder_map.try_emplace(key_lower, folder);
                                        ebx_map.try_emplace(key_lower, lower);
                                    }
                                } catch (...) {}
                            }
                        }
                    } catch (...) {}
                }
            }
            if (item_index_generation.load(std::memory_order_acquire) != gen) return;
            const auto indexed_count = folder_map.size();
            {
                std::lock_guard lock(item_index_mutex);
                if (item_index_generation.load(std::memory_order_acquire) != gen) return;
                item_to_folder = std::move(folder_map);
                item_to_ebx = std::move(ebx_map);
                item_index_ready = true;
            }
            {
                std::lock_guard lock(blob_cache_mutex);
                blob_cache.clear();
                blob_cache_bytes = 0;
            }
            logging::log(logging::Level::info, logging::Channel::customization,
                         "Live cosmetics: indexed {} item asset key(s) across {} enabled mod(s).",
                         indexed_count, applied.size());
        } catch (...) {
            std::lock_guard lock(item_index_mutex);
            if (item_index_generation.load(std::memory_order_acquire) == gen)
                item_index_ready = true;
        }
    }).detach();
}

void request_load_cached_item(std::string item_lower, fs::path file_path) {
    if (item_lower.empty() || file_path.empty()) return;
    std::lock_guard lock(queue_mutex);
    pending_loads.push_back({std::move(item_lower), std::move(file_path), true});
}

std::uint64_t transient_bytes() noexcept { return g_transient_bytes.load(std::memory_order_relaxed); }

namespace {
std::mutex policy_mutex;
bool policy_enabled{};
bool policy_friends_only{};
std::vector<std::uint64_t> policy_friend_ids;
std::vector<std::uint64_t> policy_ignored_ids;
std::atomic<std::uint64_t> policy_rev{1};
} // namespace

void update_streamed_cosmetics_policy(bool enabled, bool friends_only,
                                      std::vector<std::uint64_t> friend_ids,
                                      std::vector<std::uint64_t> ignored_ids) {
    std::ranges::sort(friend_ids);
    std::ranges::sort(ignored_ids);
    std::lock_guard lock(policy_mutex);
    if (policy_enabled == enabled && policy_friends_only == friends_only &&
        policy_friend_ids == friend_ids && policy_ignored_ids == ignored_ids)
        return;
    policy_enabled = enabled;
    policy_friends_only = friends_only;
    policy_friend_ids = std::move(friend_ids);
    policy_ignored_ids = std::move(ignored_ids);
    policy_rev.fetch_add(1, std::memory_order_release);
}

bool streamed_cosmetics_allowed_for(std::uint64_t player) noexcept {
    try {
        std::lock_guard lock(policy_mutex);
        if (!policy_enabled) return false;
        if (std::ranges::binary_search(policy_ignored_ids, player)) return false;
        if (policy_friends_only && !std::ranges::binary_search(policy_friend_ids, player)) return false;
        return true;
    } catch (...) {
        return false;
    }
}

std::uint64_t streamed_cosmetics_policy_revision() noexcept {
    return policy_rev.load(std::memory_order_acquire);
}

bool is_catalog_item_installed(std::string_view item_name) {
    if (item_name.empty()) return false;
    if (is_streamed_item(item_name)) return true;
    static std::mutex cache_mutex;
    static std::unordered_set<std::string> installed_lower;
    static std::uint32_t cached_total{};
    static std::uint64_t cached_rev{~0ULL};
    static bool cached_valid{};

    std::uint32_t total{};
    const auto mgr = read_cosmetics_manager(total);
    if (!mgr || !total) return false;
    const auto rev = catalog_revision();

    std::lock_guard lock(cache_mutex);
    if (!cached_valid || total != cached_total || rev != cached_rev) {
        installed_lower.clear();
        for (const auto& n : snapshot_catalog_names()) {
            auto nl = ascii_lower(n);
            const auto slash = nl.rfind('/');
            if (slash != std::string::npos && slash + 1 < nl.size())
                installed_lower.insert(nl.substr(slash + 1));
            installed_lower.insert(std::move(nl));
        }
        cached_total = total;
        cached_rev = rev;
        cached_valid = true;
    }
    return installed_lower.contains(ascii_lower(item_name));
}

bool extract_item_blob(const std::string& item_name,
                       std::vector<std::byte>& out_blob,
                       std::string& error,
                       std::string* out_mod_folder) {
    if (item_index_rebuilding.load(std::memory_order_acquire) || !item_index_is_ready()) {
        error = "busy: rebuilding cosmetic item index";
        return false;
    }
    const auto lower = ascii_lower(item_name);
    {
        std::lock_guard lock(blob_cache_mutex);
        for (auto it = blob_cache.begin(); it != blob_cache.end(); ++it) {
            if (it->key == lower) {
                out_blob = it->blob;
                if (out_mod_folder) *out_mod_folder = it->mod_folder;
                auto entry = std::move(*it);
                blob_cache.erase(it);
                blob_cache.push_back(std::move(entry));
                return true;
            }
        }
    }
    const auto item_leaf = [&]() -> std::string {
        const auto slash = lower.rfind('/');
        return slash != std::string::npos ? lower.substr(slash + 1) : lower;
    }();
    std::string mod_folder;
    std::string target_ebx;
    {
        std::lock_guard lock(item_index_mutex);
        auto it = item_to_folder.find(lower);
        if (it == item_to_folder.end() && item_leaf != lower) it = item_to_folder.find(item_leaf);
        if (it == item_to_folder.end()) {
            error = "item '" + item_name + "' not found in enabled mod index";
            return false;
        }
        mod_folder = it->second;
        auto eit = item_to_ebx.find(lower);
        if (eit == item_to_ebx.end() && item_leaf != lower) eit = item_to_ebx.find(item_leaf);
        if (eit != item_to_ebx.end()) target_ebx = eit->second;
    }

    const auto patch_root = dingosdk::merged_root();
    if (patch_root.empty()) {
        error = "merged mod patch folder is not available";
        return false;
    }
    const auto mod_dir = patch_root.parent_path() / mod_folder;
    const auto mod_toc_path = mod_dir / "Win32" / "items.toc";
    std::vector<std::byte> mod_toc_bytes;
    if (!read_file_bytes(mod_toc_path, mod_toc_bytes)) {
        error = "failed to read " + path_utf8(mod_toc_path);
        return false;
    }

    fb::TocDocument mod_toc;
    try {
        mod_toc = fb::read_toc(mod_toc_bytes);
    } catch (const std::exception& e) {
        error = std::string("invalid items.toc: ") + e.what();
        return false;
    }

    const auto& base_bundles = base_items_bundles();
    std::vector<fb::TocBundle> changed_bundles;
    for (const auto& b : mod_toc.bundles) {
        const auto it = base_bundles.find(ascii_lower(b.name));
        if (it == base_bundles.end() || it->second != b.region)
            changed_bundles.push_back(b);
    }
    if (changed_bundles.empty()) {
        error = "no changed bundles in " + mod_folder;
        return false;
    }
    std::ranges::sort(changed_bundles, {}, [](const fb::TocBundle& b) { return ascii_lower(b.name); });

    const auto mod_cas_dir = mod_dir / "Win32" / "configurations" / "layout" / "initialinstallpackage";
    std::map<std::uint16_t, fs::path> src_cas_paths;
    std::map<std::uint16_t, std::vector<std::byte>> src_cas;
    std::error_code ec;
    if (fs::is_directory(mod_cas_dir, ec)) {
        for (const auto& entry : fs::directory_iterator(mod_cas_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const auto fname = ascii_lower(path_utf8(entry.path().filename()));
            if (!fname.starts_with("cas_") || !fname.ends_with(".cas")) continue;
            const auto mid = fname.substr(4, fname.size() - 8);
            if (mid.empty() || !std::all_of(mid.begin(), mid.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                continue;
            const auto idx = static_cast<std::uint16_t>(std::stoi(mid));
            src_cas_paths.emplace(idx, entry.path());
        }
    }
    auto get_src_cas = [&](std::uint16_t idx) -> const std::vector<std::byte>* {
        if (const auto it = src_cas.find(idx); it != src_cas.end()) return &it->second;
        const auto pit = src_cas_paths.find(idx);
        if (pit == src_cas_paths.end()) return nullptr;
        std::vector<std::byte> raw;
        if (!read_file_bytes(pit->second, raw)) {
            src_cas_paths.erase(pit);
            return nullptr;
        }
        auto [inserted, _] = src_cas.emplace(idx, std::move(raw));
        return &inserted->second;
    };

    // Narrow down to ONLY sharedbundle + the specific item bundle(s) referenced by this item's presets.
    const auto game_root = mods::engine_data_root();
    auto read_region_manifest = [&](const fb::BundleRegion& region, fb::BinaryBundle& manifest_out,
                                    std::size_t& ebx_off_out) -> bool {
        ebx_off_out = 0;
        if (!region.inlineManifest.empty()) {
            manifest_out = fb::read_binary_bundle(region.inlineManifest);
            return true;
        }
        if (!region.files.empty() && region.files[0].location.patch) {
            const auto* cas = get_src_cas(region.files[0].location.archive);
            if (cas &&
                static_cast<std::uint64_t>(region.files[0].offset) + region.files[0].size <= cas->size()) {
                const std::span<const std::byte> slice(
                    cas->data() + region.files[0].offset, region.files[0].size);
                try {
                    manifest_out = fb::read_binary_bundle(slice);
                } catch (...) {
                    manifest_out = fb::read_binary_bundle(fb::decode_cas(slice, {game_root}));
                }
                ebx_off_out = 1;
                return true;
            }
        }
        return false;
    };
    auto read_region_cas = [&](const fb::BundleFileInfo& f, std::vector<std::byte>& decoded) -> bool {
        if (!f.location.patch) return false;
        const auto* cas = get_src_cas(f.location.archive);
        if (!cas || static_cast<std::uint64_t>(f.offset) + f.size > cas->size()) return false;
        try {
            decoded = fb::decode_cas(std::span<const std::byte>(cas->data() + f.offset, f.size), {game_root});
            return true;
        } catch (...) {
            return false;
        }
    };

    std::unordered_set<std::string> wanted_bundles;
    std::unordered_set<std::string> preset_names;
    for (const auto& b : changed_bundles) {
        try {
            const auto region = fb::read_bundle_region(b.region);
            fb::BinaryBundle manifest;
            std::size_t ebx_off = 0;
            if (!read_region_manifest(region, manifest, ebx_off)) continue;
            for (std::size_t ei = 0; ei < manifest.ebx.size(); ++ei) {
                const auto elower = ascii_lower(manifest.ebx[ei].name);
                if (!((!target_ebx.empty() && elower == target_ebx) || elower == lower ||
                      elower.ends_with("/" + item_leaf)))
                    continue;
                const auto fidx = ebx_off + ei;
                std::vector<std::byte> ebytes;
                if (fidx < region.files.size() && read_region_cas(region.files[fidx], ebytes)) {
                    std::string tok;
                    auto is_tok_char = [](unsigned char u) {
                        return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
                               (u >= '0' && u <= '9') || u == '_' || u == '-' || u == '/';
                    };
                    auto flush = [&]() {
                        if (tok.size() >= 6 &&
                            (tok.find('_') != std::string::npos || tok.find('-') != std::string::npos)) {
                            preset_names.insert(tok);
                            const auto sl = tok.rfind('/');
                            if (sl != std::string::npos && sl + 1 < tok.size())
                                preset_names.insert(tok.substr(sl + 1));
                        }
                        tok.clear();
                    };
                    for (std::byte ch : ebytes) {
                        const unsigned char u = static_cast<unsigned char>(ch);
                        if (is_tok_char(u))
                            tok.push_back(static_cast<char>(std::tolower(u)));
                        else
                            flush();
                    }
                    flush();
                }
            }
        } catch (...) {}
    }
    if (!preset_names.empty()) {
        for (const auto& b : changed_bundles) {
            const auto bname = ascii_lower(b.name);
            if (bname.find("sharedbundle") == std::string::npos) continue;
            try {
                const auto region = fb::read_bundle_region(b.region);
                fb::BinaryBundle manifest;
                std::size_t ebx_off = 0;
                if (!read_region_manifest(region, manifest, ebx_off)) continue;
                const std::size_t res_off = ebx_off + manifest.ebx.size();
                for (std::size_t ri = 0; ri < manifest.resources.size(); ++ri) {
                    if (!ascii_lower(manifest.resources[ri].name).ends_with("bundlereftable")) continue;
                    const auto fidx = res_off + ri;
                    std::vector<std::byte> rbytes;
                    if (fidx < region.files.size() && read_region_cas(region.files[fidx], rbytes)) {
                        for (const auto& wb : fb::bundle_ref::bundles_for_presets(
                                 {rbytes, manifest.resources[ri].resourceMeta}, preset_names))
                            wanted_bundles.insert(wb);
                    }
                }
            } catch (...) {}
        }
    }

    if (!wanted_bundles.empty()) {
        std::erase_if(changed_bundles, [&](const fb::TocBundle& b) {
            const auto bname = ascii_lower(b.name);
            return bname.find("sharedbundle") == std::string::npos && !wanted_bundles.contains(bname);
        });
    }

    // Collect chunk GUIDs referenced by the kept item bundles only (exclude sharedbundle UI icon chunks
    // when we narrowed to specific item bundles), including MeshSet LOD chunks, TextureAsset chunks,
    // and any chunk GUIDs embedded in EBX/resource payloads.
    std::unordered_map<std::uint32_t, std::vector<std::pair<std::size_t, bool>>> chunk_first4;
    std::vector<std::uint8_t> chunk_head2(65536, 0);
    for (std::size_t ci = 0; ci < mod_toc.chunks.size(); ++ci) {
        const auto& g = mod_toc.chunks[ci].guid.bytes;
        const bool non_zero = std::any_of(g.begin(), g.end(), [](std::byte v) { return v != std::byte{0}; });
        if (!non_zero) continue;
        std::uint32_t fwd_head{};
        std::memcpy(&fwd_head, g.data(), sizeof(fwd_head));
        chunk_first4[fwd_head].emplace_back(ci, false);
        chunk_head2[fwd_head & 0xFFFFu] = 1;
        std::array<std::byte, 16> rev = g;
        std::ranges::reverse(rev);
        std::uint32_t rev_head{};
        std::memcpy(&rev_head, rev.data(), sizeof(rev_head));
        if (rev_head != fwd_head || rev != g) {
            chunk_first4[rev_head].emplace_back(ci, true);
            chunk_head2[rev_head & 0xFFFFu] = 1;
        }
    }

    std::set<std::array<std::byte, 16>> referenced_chunks;
    auto scan_for_chunk_guids = [&](std::span<const std::byte> buf) {
        if (buf.size() < 16 || chunk_first4.empty()) return;
        for (std::size_t off = 0; off + 16 <= buf.size(); ++off) {
            std::uint32_t head{};
            std::memcpy(&head, buf.data() + off, sizeof(head));
            if (!chunk_head2[head & 0xFFFFu]) continue;
            const auto it = chunk_first4.find(head);
            if (it == chunk_first4.end()) continue;
            for (const auto& [ci, is_rev] : it->second) {
                const auto& g = mod_toc.chunks[ci].guid.bytes;
                bool match = true;
                if (!is_rev) {
                    match = std::memcmp(buf.data() + off, g.data(), 16) == 0;
                } else {
                    for (std::size_t k = 0; k < 16; ++k) {
                        if (buf[off + k] != g[15 - k]) {
                            match = false;
                            break;
                        }
                    }
                }
                if (match) referenced_chunks.insert(g);
            }
        }
    };

    struct KeptBundleMeta {
        bool is_shared{};
        bool strip_bundle{};
        fb::BundleRegion region;
        fb::BinaryBundle manifest;
        std::size_t ebx_off{};
        bool has_manifest{};
        std::vector<std::optional<std::array<std::byte, 16>>> ebx_guids;
    };
    std::vector<KeptBundleMeta> kept_metas;
    kept_metas.reserve(changed_bundles.size());

    std::map<std::array<std::byte, 16>, std::vector<std::byte>> ebx_by_guid;
    std::set<std::array<std::byte, 16>> visited_guids;
    std::deque<std::array<std::byte, 16>> bfs_queue;

    for (const auto& b : changed_bundles) {
        KeptBundleMeta meta;
        meta.is_shared = (ascii_lower(b.name).find("sharedbundle") != std::string::npos);
        try {
            meta.region = fb::read_bundle_region(b.region);
            meta.has_manifest = read_region_manifest(meta.region, meta.manifest, meta.ebx_off);
            if (meta.has_manifest) {
                meta.ebx_guids.resize(meta.manifest.ebx.size());
                for (std::size_t ei = 0; ei < meta.manifest.ebx.size(); ++ei) {
                    const std::size_t fidx = meta.ebx_off + ei;
                    std::vector<std::byte> ebytes;
                    if (fidx < meta.region.files.size() && read_region_cas(meta.region.files[fidx], ebytes)) {
                        try {
                            const auto guid = fb::ebx::read_file_guid(ebytes);
                            meta.ebx_guids[ei] = guid.bytes;
                            const auto elower = ascii_lower(meta.manifest.ebx[ei].name);
                            const auto sl = elower.rfind('/');
                            const auto eleaf =
                                (sl != std::string::npos && sl + 1 < elower.size()) ? elower.substr(sl + 1) : elower;
                            if (!meta.is_shared || wanted_bundles.empty()) {
                                const bool is_seed =
                                    preset_names.contains(elower) || preset_names.contains(eleaf) ||
                                    (!target_ebx.empty() && elower == target_ebx) || elower == lower ||
                                    eleaf == item_leaf;
                                if (is_seed && visited_guids.insert(guid.bytes).second)
                                    bfs_queue.push_back(guid.bytes);
                            }
                            ebx_by_guid.emplace(guid.bytes, std::move(ebytes));
                        } catch (...) {}
                    }
                }
            }
        } catch (...) {}
        kept_metas.push_back(std::move(meta));
    }

    std::unordered_set<std::uint64_t> needed_resource_ids;
    auto drain_bfs = [&]() {
        while (!bfs_queue.empty()) {
            const auto cur_guid = bfs_queue.front();
            bfs_queue.pop_front();
            const auto ebit = ebx_by_guid.find(cur_guid);
            if (ebit == ebx_by_guid.end()) continue;
            const auto& ebytes = ebit->second;
            scan_for_chunk_guids(ebytes);
            try {
                const auto doc = fb::ebx::read_document(ebytes);
                for (const auto& imp : doc.imports) {
                    if (ebx_by_guid.contains(imp.fileGuid.bytes) && visited_guids.insert(imp.fileGuid.bytes).second)
                        bfs_queue.push_back(imp.fileGuid.bytes);
                }
                for (const auto off : doc.resourceRefOffsets) {
                    const std::size_t pos = doc.dataStart + static_cast<std::size_t>(off);
                    if (pos + sizeof(std::uint64_t) > ebytes.size()) continue;
                    std::uint64_t rid{};
                    std::memcpy(&rid, ebytes.data() + pos, sizeof(rid));
                    needed_resource_ids.insert(rid);
                }
            } catch (...) {}
        }
    };
    drain_bfs();
    std::unordered_set<std::uint32_t> visited_variation_hashes;
    for (const auto& vguid : visited_guids) {
        const auto ebit = ebx_by_guid.find(vguid);
        if (ebit == ebx_by_guid.end()) continue;
        try {
            const auto doc = fb::ebx::read_document(ebit->second);
            if (ascii_lower(doc.rootType) != "objectvariation") continue;
            if (const auto* root = doc.root(); root && root->object) {
                if (const auto* nh = root->object->find("NameHash")) {
                    if (const auto* u = std::get_if<std::uint64_t>(&nh->value.data)) {
                        visited_variation_hashes.insert(static_cast<std::uint32_t>(*u));
                    } else if (const auto* s = std::get_if<std::int64_t>(&nh->value.data)) {
                        visited_variation_hashes.insert(static_cast<std::uint32_t>(*s));
                    }
                }
            }
        } catch (...) {}
    }
    std::map<std::array<std::byte, 16>, std::vector<std::byte>> rewritten_ebx_by_guid;
    if (!visited_guids.empty()) {
        for (auto& [guid, ebytes] : ebx_by_guid) {
            if (visited_guids.contains(guid)) continue;
            try {
                auto doc = fb::ebx::read_document(ebytes);
                if (ascii_lower(doc.rootType) != "meshvariationdatabase") continue;
                bool imports_visited = false;
                for (const auto& imp : doc.imports) {
                    if (visited_guids.contains(imp.fileGuid.bytes)) {
                        imports_visited = true;
                        break;
                    }
                }
                if (!imports_visited) continue;

                // Filter shared MeshVariationDatabase entries to only this item's reachable meshes
                // (and matching ObjectVariation hashes when present) and compact doc.imports so
                // unused meshes/textures in the same pack aren't pulled in.
                if (auto* root = const_cast<fb::ebx::InstanceRecord*>(doc.root()); root && root->object) {
                    fb::ebx::Value::Array* entries_arr = nullptr;
                    for (auto& field : root->object->fields) {
                        if (field.name == "Entries") {
                            entries_arr = std::get_if<fb::ebx::Value::Array>(&field.value.data);
                            break;
                        }
                    }
                    if (entries_arr && !entries_arr->empty()) {
                        std::vector<std::size_t> mesh_indices;
                        std::vector<std::size_t> var_indices;
                        for (std::size_t ei = 0; ei < entries_arr->size(); ++ei) {
                            const auto* obj = std::get_if<std::shared_ptr<fb::ebx::Object>>(&(*entries_arr)[ei].data);
                            if (!obj || !*obj) continue;
                            const auto* mesh_field = (*obj)->find("Mesh");
                            const auto* ptr =
                                mesh_field ? std::get_if<fb::ebx::PointerReference>(&mesh_field->value.data) : nullptr;
                            const bool mesh_match =
                                (!ptr || ptr->kind == fb::ebx::PointerKind::null) ||
                                (ptr->kind == fb::ebx::PointerKind::external && ptr->index >= 0 &&
                                 static_cast<std::size_t>(ptr->index) < doc.imports.size() &&
                                 visited_guids.contains(doc.imports[static_cast<std::size_t>(ptr->index)].fileGuid.bytes));
                            if (!mesh_match) continue;
                            mesh_indices.push_back(ei);
                            std::uint32_t var_hash = 0;
                            if (const auto* vf = (*obj)->find("VariationAssetNameHash")) {
                                if (const auto* u = std::get_if<std::uint64_t>(&vf->value.data))
                                    var_hash = static_cast<std::uint32_t>(*u);
                                else if (const auto* s = std::get_if<std::int64_t>(&vf->value.data))
                                    var_hash = static_cast<std::uint32_t>(*s);
                            }
                            if (var_hash == 0 || visited_variation_hashes.contains(var_hash))
                                var_indices.push_back(ei);
                        }
                        const auto& chosen = !var_indices.empty() ? var_indices : mesh_indices;
                        fb::ebx::Value::Array filtered_entries;
                        filtered_entries.reserve(chosen.size());
                        for (const auto ei : chosen)
                            filtered_entries.push_back(std::move((*entries_arr)[ei]));
                        if (!filtered_entries.empty() && filtered_entries.size() < entries_arr->size()) {
                            *entries_arr = std::move(filtered_entries);
                            std::set<std::size_t> visited_inst;
                            std::vector<std::size_t> used_import_indices;
                            std::unordered_map<std::size_t, std::size_t> import_remap;
                            auto collect_and_remap = [&](auto& self, fb::ebx::Value& val, unsigned depth) -> void {
                                if (depth > 64) return;
                                if (auto* ref = std::get_if<fb::ebx::PointerReference>(&val.data)) {
                                    if (ref->kind == fb::ebx::PointerKind::external && ref->index >= 0 &&
                                        static_cast<std::size_t>(ref->index) < doc.imports.size()) {
                                        const auto old_idx = static_cast<std::size_t>(ref->index);
                                        auto [it, inserted] = import_remap.emplace(old_idx, used_import_indices.size());
                                        if (inserted) used_import_indices.push_back(old_idx);
                                        ref->index = static_cast<std::int32_t>(it->second);
                                    } else if (ref->kind == fb::ebx::PointerKind::internal && ref->index >= 0 &&
                                               static_cast<std::size_t>(ref->index) < doc.instances.size()) {
                                        const auto inst_idx = static_cast<std::size_t>(ref->index);
                                        if (visited_inst.insert(inst_idx).second && doc.instances[inst_idx].object) {
                                            for (auto& f : doc.instances[inst_idx].object->fields)
                                                self(self, f.value, depth + 1);
                                        }
                                    }
                                } else if (auto* obj = std::get_if<std::shared_ptr<fb::ebx::Object>>(&val.data)) {
                                    if (*obj) {
                                        for (auto& f : (*obj)->fields) self(self, f.value, depth + 1);
                                    }
                                } else if (auto* arr = std::get_if<fb::ebx::Value::Array>(&val.data)) {
                                    for (auto& elem : *arr) self(self, elem, depth + 1);
                                }
                            };
                            visited_inst.insert(static_cast<std::size_t>(root - doc.instances.data()));
                            for (auto& f : root->object->fields)
                                collect_and_remap(collect_and_remap, f.value, 0);
                            std::vector<fb::ebx::ImportReference> new_imports;
                            new_imports.reserve(used_import_indices.size());
                            for (const auto old_idx : used_import_indices)
                                new_imports.push_back(doc.imports[old_idx]);
                            doc.imports = std::move(new_imports);
                            auto filtered_bytes = fb::ebx::write_document(doc);
                            ebytes = filtered_bytes;
                            rewritten_ebx_by_guid[guid] = std::move(filtered_bytes);
                        }
                    }
                }

                if (visited_guids.insert(guid).second) bfs_queue.push_back(guid);
            } catch (...) {}
        }
        if (!bfs_queue.empty()) drain_bfs();
    }

    const bool pruned = !visited_guids.empty();
    if (pruned) {
        constexpr std::uint32_t kMeshSetResourceType = 0x49b156d4;
        for (auto& meta : kept_metas) {
            if (meta.is_shared || !meta.has_manifest) continue;
            for (std::size_t ei = 0; ei < meta.manifest.ebx.size(); ++ei) {
                const std::size_t fidx = meta.ebx_off + ei;
                if (fidx >= meta.region.files.size() || !meta.region.files[fidx].location.patch) continue;
                const bool in_visited =
                    ei < meta.ebx_guids.size() && meta.ebx_guids[ei] && visited_guids.contains(*meta.ebx_guids[ei]);
                if (in_visited) continue;
                const auto elower = ascii_lower(meta.manifest.ebx[ei].name);
                if (elower.ends_with("_ap") || elower.ends_with("_dmpreset") ||
                    elower.find("/items/") != std::string::npos) {
                    meta.strip_bundle = true;
                    break;
                }
            }
            if (!meta.strip_bundle) {
                const std::size_t res_off = meta.ebx_off + meta.manifest.ebx.size();
                for (std::size_t ri = 0; ri < meta.manifest.resources.size(); ++ri) {
                    const std::size_t fidx = res_off + ri;
                    if (fidx >= meta.region.files.size() || !meta.region.files[fidx].location.patch) continue;
                    const auto rtype = meta.manifest.resources[ri].resourceType;
                    if ((rtype == fb::texture_resource_type || rtype == kMeshSetResourceType) &&
                        !needed_resource_ids.contains(meta.manifest.resources[ri].resourceId)) {
                        meta.strip_bundle = true;
                        break;
                    }
                }
            }
        }
    }
    auto scan_bundle_full = [&](const KeptBundleMeta& meta) {
        if (!meta.has_manifest) return;
        for (const auto& c : meta.manifest.chunks) referenced_chunks.insert(c.guid.bytes);
        for (std::size_t ei = 0; ei < meta.manifest.ebx.size(); ++ei) {
            const std::size_t fidx = meta.ebx_off + ei;
            std::vector<std::byte> ebytes;
            if (fidx < meta.region.files.size() && read_region_cas(meta.region.files[fidx], ebytes))
                scan_for_chunk_guids(ebytes);
        }
        const std::size_t res_off = meta.ebx_off + meta.manifest.ebx.size();
        for (std::size_t ri = 0; ri < meta.manifest.resources.size(); ++ri) {
            const std::size_t fidx = res_off + ri;
            std::vector<std::byte> rbytes;
            if (fidx < meta.region.files.size() && read_region_cas(meta.region.files[fidx], rbytes)) {
                scan_for_chunk_guids(rbytes);
                if (meta.manifest.resources[ri].resourceType == fb::texture_resource_type) {
                    try {
                        const auto tex = fb::read_texture_header(rbytes, meta.manifest.resources[ri].resourceMeta);
                        const bool non_zero = std::any_of(tex.chunk.bytes.begin(), tex.chunk.bytes.end(),
                                                          [](std::byte v) { return v != std::byte{0}; });
                        if (non_zero) referenced_chunks.insert(tex.chunk.bytes);
                    } catch (...) {}
                }
            }
        }
    };

    for (const auto& meta : kept_metas) {
        if (!meta.has_manifest) continue;
        if (!pruned) {
            if (!wanted_bundles.empty() && meta.is_shared) continue;
            scan_bundle_full(meta);
        } else if (!meta.is_shared && !meta.strip_bundle) {
            scan_bundle_full(meta);
        } else {
            const std::size_t res_off = meta.ebx_off + meta.manifest.ebx.size();
            for (std::size_t ri = 0; ri < meta.manifest.resources.size(); ++ri) {
                if (!needed_resource_ids.contains(meta.manifest.resources[ri].resourceId)) continue;
                const std::size_t fidx = res_off + ri;
                std::vector<std::byte> rbytes;
                if (fidx < meta.region.files.size() && read_region_cas(meta.region.files[fidx], rbytes)) {
                    scan_for_chunk_guids(rbytes);
                    if (meta.manifest.resources[ri].resourceType == fb::texture_resource_type) {
                        try {
                            const auto tex = fb::read_texture_header(rbytes, meta.manifest.resources[ri].resourceMeta);
                            const bool non_zero = std::any_of(tex.chunk.bytes.begin(), tex.chunk.bytes.end(),
                                                              [](std::byte v) { return v != std::byte{0}; });
                            if (non_zero) referenced_chunks.insert(tex.chunk.bytes);
                        } catch (...) {}
                    }
                }
            }
        }
    }

    if (pruned && referenced_chunks.empty()) {
        for (const auto& meta : kept_metas) {
            if (!wanted_bundles.empty() && meta.is_shared) continue;
            scan_bundle_full(meta);
        }
    }

    // Repack kept bundles (stripped to only this item's reachable assets) + referenced chunks into cas_01.cas.
    std::vector<std::byte> out_cas;
    auto append_slice = [&](std::span<const std::byte> slice, std::uint32_t& out_off) {
        const auto aligned = (out_cas.size() + 15ULL) & ~15ULL;
        out_cas.resize(aligned, std::byte{0});
        out_off = static_cast<std::uint32_t>(aligned);
        out_cas.insert(out_cas.end(), slice.begin(), slice.end());
    };
    auto copy_patch_file = [&](fb::BundleFileInfo& f) -> bool {
        if (!f.location.patch) return true;
        const auto* cas = get_src_cas(f.location.archive);
        if (!cas || static_cast<std::uint64_t>(f.offset) + f.size > cas->size()) {
            error = "missing CAS slice in " + mod_folder;
            return false;
        }
        const std::span<const std::byte> slice(cas->data() + f.offset, f.size);
        std::uint32_t new_off{};
        append_slice(slice, new_off);
        f.location.archive = 1;
        f.offset = new_off;
        return true;
    };

    for (std::size_t bi = 0; bi < changed_bundles.size(); ++bi) {
        auto& b = changed_bundles[bi];
        auto& meta = kept_metas[bi];
        if (meta.is_shared || !meta.has_manifest || !pruned || !meta.strip_bundle) {
            auto region = fb::read_bundle_region(b.region);
            for (auto& f : region.files) {
                if (!copy_patch_file(f)) return false;
            }
            b.region = fb::write_bundle_region(region.files, region.inlineManifest);
            continue;
        }

        fb::BinaryBundle new_manifest;
        std::vector<fb::BundleFileInfo> new_files;
        if (meta.ebx_off == 1 && !meta.region.files.empty())
            new_files.push_back(meta.region.files[0]); // reserved for rebuilt manifest (keeps installChunk)

        for (std::size_t ei = 0; ei < meta.manifest.ebx.size(); ++ei) {
            const std::size_t fidx = meta.ebx_off + ei;
            if (fidx >= meta.region.files.size()) continue;
            auto f = meta.region.files[fidx];
            const bool keep = !f.location.patch ||
                              (ei < meta.ebx_guids.size() && meta.ebx_guids[ei] &&
                               visited_guids.contains(*meta.ebx_guids[ei]));
            if (keep) {
                if (f.location.patch && ei < meta.ebx_guids.size() && meta.ebx_guids[ei]) {
                    if (const auto rw_it = rewritten_ebx_by_guid.find(*meta.ebx_guids[ei]);
                        rw_it != rewritten_ebx_by_guid.end()) {
                        const auto encoded = fb::encode_cas(rw_it->second, {game_root, fb::CasCompression::raw});
                        std::uint32_t new_off{};
                        append_slice(encoded, new_off);
                        f.location.archive = 1;
                        f.offset = new_off;
                        f.size = static_cast<std::uint32_t>(encoded.size());
                        meta.manifest.ebx[ei].sha1 = compute_sha1(rw_it->second);
                        meta.manifest.ebx[ei].originalSize = rw_it->second.size();
                        new_manifest.ebx.push_back(std::move(meta.manifest.ebx[ei]));
                        new_files.push_back(f);
                        continue;
                    }
                }
                if (!copy_patch_file(f)) return false;
                new_manifest.ebx.push_back(std::move(meta.manifest.ebx[ei]));
                new_files.push_back(f);
            }
        }

        constexpr std::uint32_t kMeshSetResourceType = 0x49b156d4;
        const std::size_t res_off = meta.ebx_off + meta.manifest.ebx.size();
        for (std::size_t ri = 0; ri < meta.manifest.resources.size(); ++ri) {
            const std::size_t fidx = res_off + ri;
            if (fidx >= meta.region.files.size()) continue;
            auto f = meta.region.files[fidx];
            const auto rtype = meta.manifest.resources[ri].resourceType;
            const bool is_chunk_bearing = (rtype == fb::texture_resource_type || rtype == kMeshSetResourceType);
            const bool keep = !f.location.patch || !is_chunk_bearing ||
                              needed_resource_ids.contains(meta.manifest.resources[ri].resourceId);
            if (keep) {
                if (!copy_patch_file(f)) return false;
                new_manifest.resources.push_back(std::move(meta.manifest.resources[ri]));
                new_files.push_back(f);
            }
        }

        const std::size_t chk_off = res_off + meta.manifest.resources.size();
        std::vector<mods::detail::ChunkRecord> kept_chunk_records;
        for (std::size_t ci = 0; ci < meta.manifest.chunks.size(); ++ci) {
            const std::size_t fidx = chk_off + ci;
            if (fidx >= meta.region.files.size()) continue;
            auto f = meta.region.files[fidx];
            const bool keep = !f.location.patch || referenced_chunks.contains(meta.manifest.chunks[ci].guid.bytes);
            if (keep) {
                if (!copy_patch_file(f)) return false;
                kept_chunk_records.push_back(
                    mods::detail::ChunkRecord{meta.manifest.chunks[ci].guid, 0, ci, mods::detail::ChunkRecord::none});
                new_manifest.chunks.push_back(std::move(meta.manifest.chunks[ci]));
                new_files.push_back(f);
            }
        }

        if (!meta.manifest.chunkMetadata.empty() && !new_manifest.chunks.empty()) {
            if (new_manifest.chunks.size() == meta.manifest.chunks.size()) {
                new_manifest.chunkMetadata = std::move(meta.manifest.chunkMetadata);
            } else {
                try {
                    const std::array<std::vector<std::byte>, 1> lists{meta.manifest.chunkMetadata};
                    new_manifest.chunkMetadata = mods::detail::merge_chunk_metadata(lists, kept_chunk_records);
                } catch (...) {
                    new_manifest.chunkMetadata = std::move(meta.manifest.chunkMetadata);
                }
            }
        }

        const auto new_manifest_bytes = fb::write_binary_bundle(new_manifest);
        if (meta.ebx_off == 0) {
            b.region = fb::write_bundle_region(new_files, new_manifest_bytes);
        } else {
            std::uint32_t m_off{};
            append_slice(new_manifest_bytes, m_off);
            new_files[0].location.patch = true;
            new_files[0].location.archive = 1;
            new_files[0].offset = m_off;
            new_files[0].size = static_cast<std::uint32_t>(new_manifest_bytes.size());
            b.region = fb::write_bundle_region(new_files, {});
        }
    }

    std::vector<fb::TocChunk> out_chunks;
    for (const auto& c : mod_toc.chunks) {
        if (referenced_chunks.empty() || referenced_chunks.contains(c.guid.bytes))
            out_chunks.push_back(c);
    }
    std::ranges::sort(out_chunks, [](const fb::TocChunk& a, const fb::TocChunk& b) {
        return std::memcmp(a.guid.bytes.data(), b.guid.bytes.data(), a.guid.bytes.size()) < 0;
    });
    for (auto& c : out_chunks) {
        if (!c.location.patch) continue;
        const auto* cas = get_src_cas(c.location.archive);
        if (!cas || static_cast<std::uint64_t>(c.offset) + c.size > cas->size()) {
            error = "missing chunk CAS slice in " + mod_folder;
            return false;
        }
        const std::span<const std::byte> slice(cas->data() + c.offset, c.size);
        std::uint32_t new_off{};
        append_slice(slice, new_off);
        c.location.archive = 1;
        c.offset = new_off;
    }

    const auto out_toc = fb::write_patch_toc(changed_bundles, out_chunks);
    out_blob = cosmetic_cache::pack_item_blob(out_toc, out_cas);
    if (out_mod_folder) *out_mod_folder = mod_folder;
    {
        constexpr std::size_t kMaxBlobCacheEntries = 8;
        constexpr std::size_t kMaxBlobCacheBytes = 128ULL * 1024ULL * 1024ULL;
        if (out_blob.size() <= kMaxBlobCacheBytes) {
            std::lock_guard lock(blob_cache_mutex);
            while (!blob_cache.empty() &&
                   (blob_cache.size() >= kMaxBlobCacheEntries ||
                    blob_cache_bytes + out_blob.size() > kMaxBlobCacheBytes)) {
                blob_cache_bytes -= blob_cache.front().blob.size();
                blob_cache.pop_front();
            }
            blob_cache_bytes += out_blob.size();
            blob_cache.push_back(CachedBlobEntry{lower, mod_folder, out_blob});
        }
    }
    logging::log(logging::Level::info, logging::Channel::customization,
                 "Live cosmetics: extracted single item '{}' -> {} KB ({} bundle(s), {} chunk(s), pruned={}).",
                 item_name, out_blob.size() / 1024, changed_bundles.size(), out_chunks.size(),
                 pruned ? "yes" : "no");
    return true;
}

bool validate_decoded_item(std::span<const std::byte> toc_bytes,
                           std::span<const std::byte> cas_bytes,
                           std::string& error) {
    const std::size_t cas_sz = cas_bytes.size();
    const auto game_root = mods::engine_data_root();
    const auto catalogs = content_cache::read_catalogs(content_cache::directory());
    try {
        const auto toc = fb::read_toc(toc_bytes);
        if (toc.bundles.empty() || toc.bundles.size() > 32 || toc.chunks.size() > 4096) {
            error = "cosmetic blob bundle/chunk count out of bounds";
            return false;
        }
        for (const auto& b : toc.bundles) {
            if (b.name.find("..") != std::string::npos || b.name.find('\\') != std::string::npos ||
                b.name.find('\0') != std::string::npos) {
                error = "cosmetic bundle has invalid path";
                return false;
            }
            const auto region = fb::read_bundle_region(b.region);
            for (const auto& f : region.files) {
                if (!f.location.patch) continue;
                if (f.location.archive != 1 ||
                    static_cast<std::uint64_t>(f.offset) + f.size > cas_sz) {
                    error = "cosmetic bundle references out-of-bounds CAS slice";
                    return false;
                }
            }
            fb::BinaryBundle manifest;
            std::size_t ebx_off = 0;
            bool has_manifest = false;
            if (!region.inlineManifest.empty()) {
                manifest = fb::read_binary_bundle(region.inlineManifest);
                has_manifest = true;
            } else if (!region.files.empty() && region.files[0].location.patch) {
                const auto& f = region.files[0];
                const std::span<const std::byte> slice(cas_bytes.data() + f.offset, f.size);
                try {
                    manifest = fb::read_binary_bundle(slice);
                } catch (...) {
                    manifest = fb::read_binary_bundle(fb::decode_cas(slice, {game_root}));
                }
                ebx_off = 1;
                has_manifest = true;
            }
            if (has_manifest) {
                for (std::size_t ei = 0; ei < manifest.ebx.size(); ++ei) {
                    const auto fidx = ebx_off + ei;
                    if (fidx >= region.files.size() || !region.files[fidx].location.patch) continue;
                    const auto& ef = region.files[fidx];
                    try {
                        const std::span<const std::byte> slice(cas_bytes.data() + ef.offset, ef.size);
                        const auto decoded = fb::decode_cas(slice, {game_root});
                        const auto doc = fb::ebx::read_document(decoded);
                        const auto key = read_item_key_from_ebx(doc);
                        if (!key.empty() && catalogs.reserved(ascii_lower(key))) {
                            error = "cosmetic blob contains reserved store item";
                            return false;
                        }
                    } catch (...) {}
                }
            }
        }
        for (const auto& c : toc.chunks) {
            if (!c.location.patch) continue;
            if (c.location.archive != 1 ||
                static_cast<std::uint64_t>(c.offset) + c.size > cas_sz) {
                error = "cosmetic chunk references out-of-bounds CAS slice";
                return false;
            }
        }
    } catch (const std::exception& e) {
        error = std::string("invalid cosmetic TOC: ") + e.what();
        return false;
    } catch (...) {
        error = "invalid cosmetic TOC";
        return false;
    }
    return true;
}

bool is_streamed_item(std::string_view item_name) noexcept {
    try {
        const auto lower = ascii_lower(item_name);
        if (lower.empty()) return false;
        const auto sl = lower.rfind('/');
        const auto leaf = (sl != std::string::npos && sl + 1 < lower.size()) ? lower.substr(sl + 1) : std::string{};
        std::lock_guard lock(state_mutex);
        return cached_loaded_items.contains(lower) || (!leaf.empty() && cached_loaded_items.contains(leaf));
    } catch (...) {
        return false;
    }
}
} // namespace dingosdk::live_cosmetics
