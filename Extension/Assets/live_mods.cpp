#include "live_mods.h"
#include "mod_layers.h"
#include "pending_tables.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Vfs/content_cache.h"
#include "Engine/Vfs/content_catalogs.h"
#include "Engine/Vfs/mod_store_copies.h"
#include "Extension/Assets/mod_store.h"
#include "Extension/Customization/live_cosmetics.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Abi/native_data.h"
#include "Engine/Game/Build/20260929/engine.h"
#include "Engine/Game/World/custom_level_manifest.h"
#include "Engine/Core/Platform/game_instance.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Game/Build/20260929/live_mods.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Vfs/builtin_packs.h"
#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Vfs/mod_scoring.h"
#include "Extension/World/loading_screen.h"
#include "Extension/UI/Overlay/overlay.h"
#include <format>
#include <fstream>
#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <atomic>
#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace dingosdk::live_mods {
namespace {
namespace native = addr::live_mods;
using Register = void (*)(void *registry, const char *name);
using Find = void *(*)(void *registry, const char *name, char prefixed);
using Attach = void *(*)(void *superbundle, unsigned kind, void *chunk, int mode);
using PrepareToc = void (*)(void *data);

std::atomic<bool> merging{};
std::atomic<bool> reload_after{};
std::mutex state_mutex;
std::string last_status;
Progress merge_progress; // under state_mutex, while merging
PendingLevels pending_levels; // under state_mutex
std::optional<std::vector<std::string>> applied; // set by a live apply; the launch's list before one
std::vector<std::string> hotloaded_mods; // hot-loaded mid-session without being in .reskate/Win32/items.toc
// Each level the mods in effect register, and the folder of the mod that does: set by a live apply.
std::optional<std::vector<std::pair<std::string, std::filesystem::path>>> applied_levels;
std::string current_level;
PendingTables pending_tables; // under state_mutex: globals and items, merged and not yet given to the game
// The client's state changes are told of here (before_level_transition). Where the hook that follows them could
// not go in, nothing would ever say when, and the tables go to the game as soon as they are merged.
std::atomic<bool> transitions_followed{};

template <std::size_t N> bool matches(std::uintptr_t address, const std::array<std::uint8_t, N> &prefix) {
    std::array<std::uint8_t, N> actual{};
    return memory::read_bytes(address, actual.data(), N) && actual == prefix;
}
// A Frostbite string: up to 15 bytes inline, else a pointer; bit 0x80 of byte +0xf says which.
std::string engine_string(std::uintptr_t at) {
    std::uint8_t flag{};
    if (!memory::read_bytes(at + 0xf, &flag, 1)) return {};
    std::uintptr_t source = at;
    if ((flag & 0x80) && !memory::read_bytes(at, &source, sizeof(source))) return {};
    char text[256]{};
    if (!memory::read_bytes(source, text, sizeof(text) - 1)) return {};
    return text;
}
void *find_chunk(std::uintptr_t registry, const std::string &name) {
    std::uintptr_t manifest{}, begin{}, end{};
    if (!memory::read_bytes(registry + native::registry_manifest, &manifest, 8) || !manifest ||
        !memory::read_bytes(manifest + native::manifest_chunks, &begin, 8) ||
        !memory::read_bytes(manifest + native::manifest_chunks + 8, &end, 8))
        return nullptr;
    for (auto at = begin; at < end && at < begin + 8 * 1024; at += 8) {
        std::uintptr_t chunk{};
        if (memory::read_bytes(at, &chunk, 8) && chunk && _stricmp(engine_string(chunk + native::chunk_name).c_str(), name.c_str()) == 0)
            return reinterpret_cast<void *>(chunk);
    }
    return nullptr;
}

// Registers every superbundle the merged mods list that the game does not
// know yet, and lists it under its install chunk. Returns the names added.
std::vector<std::string> register_superbundles(const std::vector<std::pair<std::string, std::string>> &wanted,
                                               std::string &problem) {
    std::vector<std::string> added;
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (!matches(base + native::register_superbundle, native::register_superbundle_prefix) ||
        !matches(base + native::find_superbundle, native::find_superbundle_prefix) ||
        !matches(base + native::attach_superbundle, native::attach_superbundle_prefix)) {
        problem = "this game build differs, so new maps need a restart";
        return added;
    }
    const auto objects = layout_objects();
    std::uintptr_t registry{};
    if (!objects.manager || !objects.layers ||
        !memory::read_bytes(reinterpret_cast<std::uintptr_t>(objects.layers) + native::layers_registry, &registry, 8) ||
        !registry) {
        problem = "the game's superbundle registry is not available";
        return added;
    }
    const auto register_one = reinterpret_cast<Register>(base + native::register_superbundle);
    const auto find = reinterpret_cast<Find>(base + native::find_superbundle);
    const auto attach = reinterpret_cast<Attach>(base + native::attach_superbundle);
    // The engine keeps the name pointer; these live for the rest of the process.
    static std::deque<std::string> names;
    auto *lock = reinterpret_cast<CRITICAL_SECTION *>(static_cast<char *>(objects.manager) + native::manager_lock);
    EnterCriticalSection(lock);
    struct Leave { CRITICAL_SECTION *lock; ~Leave() { LeaveCriticalSection(lock); } } leave{lock};
    for (const auto &[name, chunk_name] : wanted) {
        auto *registry_object = reinterpret_cast<void *>(registry);
        if (find(registry_object, name.c_str(), 0)) continue;
        auto *chunk = find_chunk(registry, chunk_name);
        if (!chunk) {
            problem = "install chunk " + chunk_name + " not found for " + name;
            continue;
        }
        names.push_back(name);
        register_one(registry_object, names.back().c_str());
        if (auto *superbundle = find(registry_object, names.back().c_str(), 0)) {
            attach(superbundle, 0, chunk, 1);
            added.push_back(name);
        } else {
            problem = name + " could not be registered";
        }
    }
    return added;
}

std::uint32_t bundle_hash(std::string_view name) {
    std::uint32_t hash = 5381;
    for (auto c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        hash = hash * 33U ^ static_cast<std::uint8_t>(c);
    }
    return hash;
}
// The root level description, from whichever asset domain holds it.
std::uintptr_t find_root_description(std::uintptr_t base) {
    const auto find = game::native_data().find_asset;
    if (!find) return 0;
    for (std::uint16_t domain = 0; domain < 0xbbf; ++domain) {
        std::uintptr_t owner{};
        if (!memory::read_bytes(base + addr::engine::domain_owners + domain * 8ULL, &owner, 8) || !owner) continue;
        if (const auto asset = find(domain, native::root_description)) return asset;
    }
    return 0;
}
// Adds every level to the root's on-demand list that it does not hold yet.
// Maps enabled at launch (or installed then) are there already, from globals.
std::vector<std::string> register_on_demand_levels(const std::vector<std::string> &levels, std::string &problem) {
    std::vector<std::string> added;
    if (levels.empty()) return added;
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto description = find_root_description(base);
    if (!description) {
        problem = "the root level description is not loaded";
        return added;
    }
    const auto field = description + native::description_on_demand;
    std::uintptr_t entries{};
    std::uint32_t count{};
    if (!memory::read_bytes(field, &entries, 8) || !entries || !memory::read_bytes(entries - 4, &count, 4) || count > 4096) {
        problem = "the root level description's on-demand list is unreadable";
        return added;
    }
    std::vector<std::byte> rows(std::size_t{count} * native::on_demand_entry_size);
    if (!memory::read_bytes(entries, rows.data(), rows.size())) {
        problem = "the root level description's on-demand list is unreadable";
        return added;
    }
    const auto holds = [&](const std::string &level) {
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uintptr_t name{};
            std::memcpy(&name, rows.data() + i * native::on_demand_entry_size, 8);
            char text[260]{};
            if (name && memory::read_bytes(name, text, sizeof(text) - 1) && _stricmp(text, level.c_str()) == 0) return true;
        }
        return false;
    };
    static std::deque<std::string> names; // the engine keeps these pointers
    for (const auto &level : levels) {
        if (holds(level)) continue;
        names.push_back(level);
        std::array<std::byte, native::on_demand_entry_size> row{};
        const auto pointer = reinterpret_cast<std::uintptr_t>(names.back().c_str());
        const auto hash = bundle_hash(level);
        std::memcpy(row.data(), &pointer, 8);
        std::memcpy(row.data() + 8, &hash, 4);
        rows.insert(rows.end(), row.begin(), row.end());
        added.push_back(level);
    }
    if (added.empty()) return added;
    // A new array in the engine's layout: 16 header bytes ending in the count,
    // then the entries. The old array stays where it is, owned by globals.
    const auto total = static_cast<std::uint32_t>(rows.size() / native::on_demand_entry_size);
    auto *block = static_cast<std::byte *>(VirtualAlloc(nullptr, 16 + rows.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!block) {
        problem = "no memory for the on-demand list";
        return {};
    }
    std::memcpy(block + 12, &total, 4);
    std::memcpy(block + 16, rows.data(), rows.size());
    const auto replacement = reinterpret_cast<std::uintptr_t>(block + 16);
    SIZE_T written{};
    if (!WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(field), &replacement, 8, &written) || written != 8) {
        problem = "the on-demand list could not be replaced";
        return {};
    }
    return added;
}

// A TOC a live merge rewrote, or nothing when the game cannot be given it. The engine keeps TOC data in native
// byte order; this copy is converted the same way.
std::vector<char> read_toc(const std::filesystem::path &file, std::string &problem) {
    std::ifstream in(file, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() <= native::toc_header + 4) {
        problem = path_utf8(file.filename()) + " could not be read";
        return {};
    }
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (!matches(base + native::find_superbundle, native::find_superbundle_prefix) ||
        !matches(base + native::prepare_toc, native::prepare_toc_prefix)) {
        problem = "this game build differs";
        return {};
    }
    reinterpret_cast<PrepareToc>(base + native::prepare_toc)(bytes.data() + native::toc_header);
    return bytes;
}

} // namespace

// Hands the game the TOC a live merge rewrote (read_toc) for a superbundle it mounted at
// launch: globals (loading-screen widgets of maps added since) and items (the
// cosmetics bundle the ownables system reloads at every level load, with its
// item collections and bundle ref table). Bundles are looked up in the TOC data
// when they load, so the top layer's entry is pointed at a copy of the new
// file; the old copy stays allocated for anything still holding it. The merge
// always writes these TOCs, so the top layer is the merged patch's.
bool refresh_toc(const std::string &superbundle, const std::vector<char> &bytes, std::string &problem) {
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto objects = layout_objects();
    std::uintptr_t registry{};
    if (!objects.manager || !objects.layers ||
        !memory::read_bytes(reinterpret_cast<std::uintptr_t>(objects.layers) + native::layers_registry, &registry, 8) || !registry) {
        problem = "the game's superbundle registry is not available";
        return false;
    }
    auto *lock = reinterpret_cast<CRITICAL_SECTION *>(static_cast<char *>(objects.manager) + native::manager_lock);
    EnterCriticalSection(lock);
    struct Leave { CRITICAL_SECTION *lock; ~Leave() { LeaveCriticalSection(lock); } } leave{lock};
    const auto find = reinterpret_cast<Find>(base + native::find_superbundle);
    const auto sb = reinterpret_cast<std::uintptr_t>(find(reinterpret_cast<void *>(registry), superbundle.c_str(), 0));
    std::uintptr_t mounts{}, mounts_end{};
    if (!sb || !memory::read_bytes(sb + native::superbundle_mounts, &mounts, 8) ||
        !memory::read_bytes(sb + native::superbundle_mounts + 8, &mounts_end, 8) || mounts == mounts_end) {
        problem = superbundle + " is not mounted";
        return false;
    }
    std::uint32_t wanted_format{};
    std::memcpy(&wanted_format, bytes.data() + native::toc_header, 4);
    std::size_t swapped{};
    std::string seen;
    for (auto at = mounts; at < mounts_end && at < mounts + 8 * 16; at += 8) {
        std::uintptr_t mount{}, entry{}, entries_end{}, toc{}, data{}, owned{};
        std::uint32_t format{};
        if (!memory::read_bytes(at, &mount, 8) || !mount || !memory::read_bytes(mount + native::mount_tocs, &entry, 8) ||
            !memory::read_bytes(mount + native::mount_tocs + 8, &entries_end, 8) || entry >= entries_end ||
            !memory::read_bytes(entry + native::toc_entry_file, &toc, 8) || !toc ||
            !memory::read_bytes(entry + native::toc_entry_data, &data, 8) ||
            !memory::read_bytes(toc + native::toc_file_bytes, &owned, 8) || data != owned + native::toc_header ||
            !memory::read_bytes(data, &format, 4) || format != wanted_format) {
            seen += std::format(" [format {:#x}]", format);
            continue; // the top layer's TOC is the merged patch's, in its format
        }
        auto *copy = static_cast<char *>(VirtualAlloc(nullptr, bytes.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!copy) break;
        std::memcpy(copy, bytes.data(), bytes.size());
        const auto start = reinterpret_cast<std::uintptr_t>(copy);
        const auto start_data = start + native::toc_header;
        const std::uint64_t size = bytes.size();
        const auto write = [](std::uintptr_t to, const void *value) {
            SIZE_T written{};
            return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(to), value, 8, &written) && written == 8;
        };
        if (write(toc + native::toc_file_bytes, &start) && write(toc + native::toc_file_size, &size) &&
            write(toc + native::toc_file_size + 8, &size) && write(entry + native::toc_entry_data, &start_data) &&
            write(entry + native::toc_entry_data + 8, &start_data))
            ++swapped;
    }
    if (!swapped) problem = "no mounted copy of " + superbundle + " is the merged patch's (" + std::format("{:#x}", wanted_format) + "):" + seen;
    return swapped != 0;
}
// Gives the game one of them, and says what went wrong, if anything did.
std::string hand_over(const PendingTable &table) {
    const auto name = table.superbundle.substr(table.superbundle.rfind('/') + 1);
    std::string problem;
    if (!refresh_toc(table.superbundle, table.bytes, problem)) return name + " was not refreshed: " + problem;
    logging::log(logging::Level::info, logging::Channel::assets, "Live mods: the game now reads the merged {} TOC", name);
    if (name == "items") live_cosmetics::note_items_toc_reset();
    return {};
}
bool refresh_toc(const std::string &superbundle, const std::filesystem::path &file, std::string &problem) {
    const auto bytes = read_toc(file, problem);
    if (bytes.empty()) return false;
    return refresh_toc(superbundle, bytes, problem);
}

namespace {
// True when everything a mod changes only matters once one of its maps is
// loaded: its TOCs are level superbundles (the root included, which every load
// re-reads) and globals, where maps register themselves. Such a mod needs no
// reload of the level being played; a player sees it by loading the map.
bool scan_maps_only(const std::filesystem::path &directory) {
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator at(directory, error), end; !error && at != end; at.increment(error)) {
        if (!at->is_regular_file(error) || _wcsicmp(at->path().extension().c_str(), L".toc") != 0) continue;
        auto relative = mods::ascii_path(std::filesystem::relative(at->path(), directory, error));
        std::ranges::transform(relative, relative.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (relative == "layout.toc" || relative == "win32/globals.toc" || relative.starts_with("win32/levels/")) continue;
        return false;
    }
    return !error;
}
// Cached per folder: the overlay asks every time it redraws its apply button.
bool maps_only(const std::filesystem::path &directory) {
    static std::mutex cache_mutex;
    static std::map<std::wstring, bool> cache;
    std::lock_guard lock(cache_mutex);
    const auto key = directory.wstring();
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    return cache[key] = scan_maps_only(directory);
}
bool scan_cosmetics_only(const std::filesystem::path &directory) {
    std::error_code error;
    for (const auto *marker : {L"reskate-levels.json", L"reskate-plugin.json", L"reskate-objects.json", L"reskate-music.json"})
        if (std::filesystem::exists(directory / marker, error)) return false;
    if (std::filesystem::is_directory(directory / L"parks", error)) return false;
    bool has_items_toc = false;
    for (std::filesystem::recursive_directory_iterator at(directory, error), end; !error && at != end; at.increment(error)) {
        if (!at->is_regular_file(error) || _wcsicmp(at->path().extension().c_str(), L".toc") != 0) continue;
        auto relative = mods::ascii_path(std::filesystem::relative(at->path(), directory, error));
        std::ranges::transform(relative, relative.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (relative == "win32/items.toc") {
            has_items_toc = true;
            continue;
        }
        if (relative == "layout.toc") continue;
        return false;
    }
    return !error && has_items_toc;
}
bool cosmetics_only(const std::filesystem::path &directory) {
    static std::mutex cache_mutex;
    static std::map<std::wstring, bool> cache;
    std::lock_guard lock(cache_mutex);
    const auto key = directory.wstring();
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    return cache[key] = scan_cosmetics_only(directory);
}
// Whether the mods switched on or off since the last apply change anything the
// level being played shows (cosmetics, settings), rather than only maps.
bool changes_current_level(const mods::Catalog &catalog, const std::vector<std::string> &before) {
    const auto named = [](const std::vector<std::string> &names, const std::string &name) {
        return std::ranges::any_of(names, [&](const std::string &other) { return _stricmp(other.c_str(), name.c_str()) == 0; });
    };
    std::vector<std::string> now;
    for (const auto &mod : catalog.mods) now.push_back(mod.name);
    const auto directory = [&](const std::string &name) -> std::optional<std::filesystem::path> {
        for (const auto *list : {&catalog.mods, &catalog.inactive})
            for (const auto &mod : *list)
                if (_stricmp(mod.name.c_str(), name.c_str()) == 0) return mod.directory;
        return std::nullopt;
    };
    const auto changed = [&](const std::string &name) {
        const auto folder = directory(name);
        return !folder || !maps_only(*folder); // a folder since removed: assume the worst
    };
    for (const auto &name : now)
        if (!named(before, name) && changed(name)) return true;
    for (const auto &name : before)
        if (!named(now, name) && changed(name)) return true;
    return false;
}

void set_status(std::string text, logging::Level level = logging::Level::info) {
    logging::log(level, logging::Channel::assets, "Live mods: {}", text);
    std::lock_guard lock(state_mutex);
    last_status = std::move(text);
}

std::filesystem::path executable_directory() {
    std::array<wchar_t, 32768> module_path{};
    const auto length = GetModuleFileNameW(nullptr, module_path.data(), static_cast<DWORD>(module_path.size()));
    if (!length || length >= module_path.size()) return {};
    return std::filesystem::path(std::wstring(module_path.data(), length)).parent_path();
}

// The mods as they are on disk now, merged. As at launch (mods::load_catalog): a mod that cannot be merged
// cleanly is left out and the others merged again without it, so applying mods now never loads one a restart
// would not.
mods::Catalog merge_installed(const std::vector<std::string> &before, mods::MergeReport &report, std::string &left_out) {
    auto catalog = mods::load_catalog(mods::engine_data_root(), {}, false);
    report = {};
    left_out.clear();
    for (int round = 0; catalog.issue.empty(); ++round) {
        mods::reconcile_variant_additions(catalog);
        // The mods in the game now were checked against the store when they went in.
        report = mods::merge_mods(catalog, [](const mods::MergeProgress &now) {
            std::lock_guard lock(state_mutex);
            merge_progress = {now.done, now.total, now.step};
        }, {.live = true, .checked = before});
        if (!report.issue.empty()) break;
        bool removed = false;
        for (std::size_t i = catalog.mods.size(); i-- > 0;) {
            const auto found = report.problems.find(catalog.mods[i].name);
            if (found == report.problems.end() || found->second.empty()) continue;
            // (A board shape's name is a number: its title says whose it is.)
            const auto name = mods::is_board_shape_mod(catalog.mods[i].name) ? catalog.mods[i].title : catalog.mods[i].name;
            if (round == 3) {
                report.issue = name + " still could not be merged cleanly; restart the game to load the others";
                break;
            }
            logging::log(logging::Level::warning, logging::Channel::assets,
                         "Live mods: leaving out {}: it could not be merged cleanly ({} problem(s), first: {})",
                         name, found->second.size(), found->second.front());
            left_out += (left_out.empty() ? "" : ", ") + name;
            auto mod = std::move(catalog.mods[i]);
            catalog.mods.erase(catalog.mods.begin() + static_cast<std::ptrdiff_t>(i));
            mod.problems = found->second;
            catalog.excluded.push_back(std::move(mod));
            removed = true;
        }
        if (!report.issue.empty() || !removed) break;
    }
    return catalog;
}

void apply_now(mods::VariantChoice requested) {
    if (splitscreen_paths::is_guest_process()) {
        merging = false;
        return;
    }
    const auto data_root = mods::engine_data_root();
    game_instance::MergeGuard merge_guard(data_root);
    const auto game_dir = executable_directory();
    if (!game_dir.empty() && game_instance::any_guest_running(game_dir)) {
        set_status("mods cannot be applied while splitscreen guests are running", logging::Level::warning);
        merging = false;
        return;
    }
    const auto started = GetTickCount64();
    const auto before = applied_mods();
    mods::MergeReport report;
    std::string left_out;
    auto catalog = mods::merged_with_shapes([&] { return merge_installed(before, report, left_out); });
    catalog.requested_variant = std::move(requested);
    if (!catalog.issue.empty()) {
        set_status("mods.json could not be read: " + catalog.issue, logging::Level::warning);
        merging = false;
        return;
    }
    if (!report.issue.empty()) {
        set_status("could not apply: " + report.issue, logging::Level::warning);
        merging = false;
        return;
    }
    // A mod switched on now can change how tricks score from the next level load on. The game reads its level tables
    // from this merge then, whether or not the two below can be read.
    if (const auto scoring = mods::check_scoring(catalog); scoring.fingerprint) {
        const bool already = mods::scoring_state().fingerprint != 0;
        mods::publish_scoring(scoring);
        std::string names;
        for (const auto &mod : scoring.mods) names += (names.empty() ? "" : ", ") + mod;
        logging::log(logging::Level::warning, logging::Channel::assets,
                     "Live mods: {} change(s) how tricks score or the skater handles (fingerprint {:016x}); in multiplayer you are kept out of "
                     "throwdowns and coop challenges until the game restarts without it.",
                     names, scoring.fingerprint);
        if (!already)
            overlay::notify(overlay::NoticeLevel::warning, names + " changes scoring or physics",
                            "In multiplayer you are kept out of throwdowns and coop challenges until you restart without it.");
    }
    // Read both before publishing anything else from this merge. A failed read leaves the last pair intact.
    const auto patch = mods::engine_data_root() / L"Mods" / L".reskate";
    std::string toc_problem;
    auto tables = read_tables([&](const std::string &name) { return read_toc(patch / (name + ".toc"), toc_problem); });
    if (!tables) {
        set_status("could not apply: " + toc_problem, logging::Level::warning);
        merging = false;
        return;
    }
    if (!left_out.empty())
        overlay::notify(overlay::NoticeLevel::warning, "Left out " + left_out,
                        "It could not be merged cleanly. The other mods were applied without it.");
    std::string problem;
    const auto added = register_superbundles(report.superbundle_chunks, problem);
    for (const auto &name : added)
        logging::log(logging::Level::info, logging::Channel::assets, "Live mods: registered {}", name);
    // Maps the root has no on-demand entry for (installed since launch) get one.
    std::vector<std::string> levels;
    for (const auto &path : mods::level_manifest_paths(catalog)) {
        const auto manifest = read_custom_level_manifest(path);
        for (const auto &level : manifest.levels) levels.push_back(level.asset);
    }
    for (const auto &level : register_on_demand_levels(levels, problem))
        logging::log(logging::Level::info, logging::Channel::assets, "Live mods: added {} to the root level's on-demand list", level);
    for (const auto &name : report.removed_tocs)
        logging::log(logging::Level::info, logging::Channel::assets, "Live mods: removed {}", name);
    // Loading screens: mods installed since launch had no row in the
    // configuration, nor their widget in the globals TOC the game read then.
    static std::optional<std::vector<loading_screen::LiveScreen>> known; // in the last live merge's globals; the launch's before one
    bool new_screen{};
    std::vector<loading_screen::LiveScreen> screens;
    for (const auto &screen : report.load_screens) {
        // A mod's copy of the configuration keeps the game's own rows; only its maps' rows are its.
        if (std::ranges::none_of(levels, [&](const std::string &level) { return _stricmp(level.c_str(), screen.level.c_str()) == 0; }))
            continue;
        if (!placed_at_launch(screen.mod)) logging::log(logging::Level::info, logging::Channel::assets,
                                                        "Live mods: {} adds a loading screen for {}", screen.mod, screen.level);
        screens.push_back({screen.level, screen.bundle, screen.widget});
        new_screen |= known ? std::ranges::find(*known, screens.back()) == known->end() : !placed_at_launch(screen.mod);
    }
    known = screens;
    loading_screen::set_live_screens(std::move(screens));
    // Without the transition hook, hand over the complete pair here as before.
    const bool defer = transitions_followed.load();
    if (new_screen) tables->front().before = starting_server;
    if (!defer) {
        for (const auto &table : *tables) {
            toc_problem = hand_over(table);
            if (problem.empty()) problem = std::move(toc_problem);
        }
    }
    // Only maps added or taken away: nothing in the level being played changed,
    // so it is not reloaded even when asked; the maps are there to load.
    const bool reload = reload_after.exchange(false);
    bool needed = reload && changes_current_level(catalog, before);
    {
        std::lock_guard lock(state_mutex);
        if (defer) pending_tables.keep(std::move(*tables));
        mods::variants_applied(catalog);
        needed = pending_levels.keep(mods::level_manifest_paths(catalog), needed);
        applied.emplace();
        for (const auto &mod : catalog.mods) applied->push_back(mod.name);
        hotloaded_mods.clear();
        applied_levels.emplace();
        for (const auto &mod : catalog.mods)
            for (const auto &level : mod.levels) applied_levels->emplace_back(level, mod.directory);
    }
    if (!left_out.empty()) problem += (problem.empty() ? "left out " : "; left out ") + left_out + ", which could not be merged cleanly";
    // Where the time went, step by step, as the launch's merge logs it.
    for (const auto &note : report.notes)
        if (note.starts_with("Merge times:")) logging::log(logging::Level::info, logging::Channel::assets, "Live mods: {}", note);
    // And which variant of each mod is in the game now, as the launch's merge says it: a variant chosen
    // while the game ran left no trace of whether it went in (2026-11-11). And why a mod's are not all in.
    for (const auto &note : catalog.notes)
        if (note.starts_with("Variants:") || note.starts_with("Board shapes:"))
            logging::log(logging::Level::info, logging::Channel::assets, "Live mods: {}", note);
    const auto elapsed = static_cast<double>(GetTickCount64() - started) / 1000.0;
    set_status("applied " + std::to_string(catalog.mods.size()) + " mod(s) in " + std::to_string(elapsed).substr(0, 4) + "s; " +
                   (needed ? "reloading the level"
                    : reload ? "only maps changed, so the level was not reloaded"
                             : "the next level load uses them") +
                   (problem.empty() ? "" : " (" + problem + ")"),
               problem.empty() ? logging::Level::info : logging::Level::warning);
    merging = false;
}
// The worker thread: anything a mod's files make the merge throw is a status, not the end of the game.
void run(mods::VariantChoice requested) {
    try {
        apply_now(std::move(requested));
    } catch (const std::exception &failure) {
        set_status(std::string("could not apply: ") + failure.what(), logging::Level::warning);
        merging = false;
    } catch (...) {
        set_status("could not apply the mods", logging::Level::warning);
        merging = false;
    }
}
std::string start_apply(bool reload_level, mods::VariantChoice requested) {
    if (splitscreen_paths::is_guest_process())
        return "Splitscreen guests cannot apply mods; apply mods on Player 1.";
    const auto game_dir = executable_directory();
    if (!game_dir.empty() && game_instance::any_guest_running(game_dir))
        return "Mods cannot be applied while splitscreen guests are running.";
    if (!layout_objects().manager) return "No merged mod patch was mounted at launch; restart the game to load mods.";
    if (!merging.load() && live_cosmetics::ready() && requested.owner.empty() && !mod_store::has_pending_updates()) {
        const auto list = mods::scan_mods(mods::engine_data_root());
        if (list.issue.empty()) {
            const auto before = applied_mods();
            const auto named = [](const std::vector<std::string> &names, const std::string &name) {
                return std::ranges::any_of(names, [&](const std::string &other) {
                    return _stricmp(other.c_str(), name.c_str()) == 0;
                });
            };
            const auto in_before = [&](const std::string &name) {
                return std::ranges::any_of(before, [&](const std::string &other) {
                    const auto owner = mods::variant_owner(other);
                    return _stricmp((owner.empty() ? other : owner).c_str(), name.c_str()) == 0;
                });
            };
            std::vector<std::string> now_names;
            for (const auto &entry : list.entries)
                if (entry.enabled) now_names.push_back(entry.mod.name);
            std::vector<std::string> removed_mods;
            for (const auto &name : before) {
                const auto owner = mods::variant_owner(name);
                if (named(now_names, owner.empty() ? name : owner)) continue;
                if (name.starts_with("reskate-builtin-") || mods::kept_by_reskate(list.root, name)) continue;
                removed_mods.push_back(name);
            }
            if (removed_mods.empty()) {
                std::vector<std::string> added_cosmetics;
                std::vector<mods::Mod> added_mods;
                bool all_hotloadable = true;
                for (const auto &entry : list.entries) {
                    if (!entry.enabled || mods::plugin_only(entry.mod) || in_before(entry.mod.name)) continue;
                    if (entry.mod.variants.has_value() || !entry.mod.outdated.empty() ||
                        !cosmetics_only(entry.mod.directory) || !entry.mod.resident.empty()) {
                        all_hotloadable = false;
                        break;
                    }
                    added_cosmetics.push_back(entry.mod.name);
                    added_mods.push_back(entry.mod);
                }
                if (all_hotloadable && !added_cosmetics.empty()) {
                    mods::Catalog check_cat;
                    check_cat.data_root = mods::engine_data_root();
                    check_cat.mods = std::move(added_mods);
                    std::optional<content_cache::Catalogs> store;
                    const auto copies = mods::check_store_copies(check_cat, [&store](const std::string& key) {
                        if (!store) store = content_cache::read_catalogs(content_cache::directory());
                        return store->reserved(key);
                    });
                    const bool no_items = std::none_of(check_cat.mods.begin(), check_cat.mods.end(),
                                                       [](const mods::Mod& m) { return m.provides_layout; });
                    if (copies.mods.empty() && (copies.read || no_items)) {
                        for (const auto &mod_name : added_cosmetics)
                            live_cosmetics::request_load_mod(mod_name);
                        auto msg = "hot-loading " + std::to_string(added_cosmetics.size()) +
                                   " cosmetic mod(s) live (no merge or level reload needed)";
                        set_status(msg);
                        return msg;
                    }
                }
            } else {
                bool any_added = false;
                for (const auto &entry : list.entries) {
                    if (entry.enabled && !mods::plugin_only(entry.mod) && !in_before(entry.mod.name)) {
                        any_added = true;
                        break;
                    }
                }
                std::vector<std::string> hotloaded_snap;
                {
                    std::lock_guard lock(state_mutex);
                    hotloaded_snap = hotloaded_mods;
                }
                const bool all_removed_hotloaded = !any_added && std::ranges::all_of(removed_mods, [&](const std::string &r) {
                    return named(hotloaded_snap, r);
                });
                const bool other_hotloaded_active = std::ranges::any_of(hotloaded_snap, [&](const std::string &h) {
                    return !named(removed_mods, h) && named(now_names, h);
                });
                if (all_removed_hotloaded && !other_hotloaded_active) {
                    std::string toc_problem;
                    const auto base_items = dingosdk::merged_root() / L"Win32" / L"items.toc";
                    if (std::filesystem::is_regular_file(base_items) && refresh_toc("Win32/items", base_items, toc_problem)) {
                        live_cosmetics::note_items_toc_reset();
                        {
                            std::lock_guard lock(state_mutex);
                            if (!applied) {
                                applied.emplace();
                                for (const auto &mod : mods::catalog().mods) applied->push_back(mod.name);
                            }
                            std::erase_if(*applied, [&](const std::string &m) { return named(removed_mods, m); });
                            std::erase_if(hotloaded_mods, [&](const std::string &m) { return named(removed_mods, m); });
                            if (reload_level) {
                                auto paths = pending_levels.current() ? pending_levels.current()->paths
                                                                      : mods::level_manifest_paths(mods::catalog());
                                pending_levels.keep(std::move(paths), true);
                            }
                        }
                        auto msg = reload_level
                            ? "reloading level to unload hot-loaded cosmetic mod(s) (no merge needed)"
                            : "the next level load drops the hot-loaded cosmetic mod(s) (no merge needed)";
                        set_status(msg);
                        return msg;
                    }
                }
            }
        }
    }
    if (merging.exchange(true)) return "Mods are already being applied.";
    {
        std::lock_guard lock(state_mutex);
        merge_progress = {};
    }
    reload_after = reload_level;
    try {
        std::thread(run, std::move(requested)).detach();
    } catch (const std::system_error &) {
        merging = false;
        return "Could not start the mod merge.";
    }
    return {};
}
} // namespace

std::string apply_variant(std::string_view owner, std::string_view variant) {
    return start_apply(true, {std::string(owner), std::string(variant)});
}
std::string apply(bool reload_level) {
    if (auto problem = start_apply(reload_level, {}); !problem.empty()) return problem;
    return reload_level ? "Applying mods; the level reloads when they are ready, unless only maps changed."
                        : "Applying mods; they take effect at the next level load.";
}
void before_level_transition(unsigned next) noexcept {
    try {
        transitions_followed = true;
        std::vector<PendingTable> due;
        {
            std::lock_guard lock(state_mutex);
            due = pending_tables.take(next);
        }
        for (const auto &table : due)
            if (auto problem = hand_over(table); !problem.empty())
                set_status(std::move(problem) + "; restart the game to use what changed", logging::Level::warning);
    } catch (...) {}
}
void set_current_level(std::string level) {
    std::lock_guard lock(state_mutex);
    if (current_level != level) current_level = std::move(level);
}
ApplyEffect preview(const mods::ModList &list) {
    std::string level;
    {
        std::lock_guard lock(state_mutex);
        level = current_level;
    }
    const auto before = applied_mods();
    const auto named = [](const std::vector<std::string> &names, const std::string &name) {
        return std::ranges::any_of(names, [&](const std::string &other) { return _stricmp(other.c_str(), name.c_str()) == 0; });
    };
    std::vector<std::string> now;
    for (const auto &entry : list.entries)
        if (entry.enabled) now.push_back(entry.mod.name);
    const auto entry_of = [&](const std::string &name) -> const mods::ModEntry * {
        for (const auto &entry : list.entries)
            if (_stricmp(entry.mod.name.c_str(), name.c_str()) == 0) return &entry;
        return nullptr;
    };
    bool reload{};
    bool any_removed{};
    for (const auto &name : before) {
        // A variant stands for the mod that holds it (mod_catalog.h).
        if (const auto owner = mods::variant_owner(name); named(now, owner.empty() ? name : owner)) continue;
        const auto *entry = entry_of(name);
        // Content ReSkate keeps itself (builtin_packs.h) is in no mod list, and stays.
        if (!entry && (name.starts_with("reskate-builtin-") || mods::kept_by_reskate(list.root, name))) continue;
        any_removed = true;
        // A folder deleted since: what it held is unknown, so assume the worst.
        if (!entry) {
            reload = true;
            continue;
        }
        if (!level.empty() && std::ranges::any_of(entry->mod.levels, [&](const std::string &asset) {
                return _stricmp(asset.c_str(), level.c_str()) == 0;
            }))
            return ApplyEffect::leave_level;
        reload |= !maps_only(entry->mod.directory);
    }
    const auto in_before = [&](const std::string &name) {
        return std::ranges::any_of(before, [&](const std::string &other) {
            const auto owner = mods::variant_owner(other);
            return _stricmp((owner.empty() ? other : owner).c_str(), name.c_str()) == 0;
        });
    };
    bool all_hotload_cosmetics = !any_removed && live_cosmetics::ready() && !mod_store::has_pending_updates();
    for (const auto &name : now)
        if (!in_before(name))
            if (const auto *entry = entry_of(name)) {
                const bool hotload_ok = cosmetics_only(entry->mod.directory) && entry->mod.resident.empty() &&
                                        !entry->mod.variants.has_value() && entry->mod.outdated.empty();
                all_hotload_cosmetics &= hotload_ok;
                reload |= !maps_only(entry->mod.directory);
            } else {
                all_hotload_cosmetics = false;
            }
    if (all_hotload_cosmetics) return ApplyEffect::hotload_cosmetics;
    return reload ? ApplyEffect::reload_level : ApplyEffect::maps_only;
}
bool busy() noexcept { return merging.load(); }
Progress progress() {
    std::lock_guard lock(state_mutex);
    return merge_progress;
}
bool only_maps(const std::filesystem::path& directory) { return scan_maps_only(directory); }
bool only_cosmetics(const std::filesystem::path& directory) { return scan_cosmetics_only(directory); }
void note_hotloaded(const std::string& folder) {
    {
        std::lock_guard lock(state_mutex);
        if (!applied) {
            applied.emplace();
            for (const auto &mod : mods::catalog().mods) applied->push_back(mod.name);
        }
        if (std::ranges::none_of(*applied, [&](const std::string &other) {
                return _stricmp(other.c_str(), folder.c_str()) == 0;
            }))
            applied->push_back(folder);
        if (std::ranges::none_of(hotloaded_mods, [&](const std::string &other) {
                return _stricmp(other.c_str(), folder.c_str()) == 0;
            }))
            hotloaded_mods.push_back(folder);
    }
    logging::log(logging::Level::info, logging::Channel::assets,
                 "Live mods: hot-loaded {} (no merge or level reload needed).", folder);
}
bool is_hotloaded(const std::string& folder) {
    std::lock_guard lock(state_mutex);
    return std::ranges::any_of(hotloaded_mods, [&](const std::string &other) {
        return _stricmp(other.c_str(), folder.c_str()) == 0;
    });
}
std::string status() {
    std::lock_guard lock(state_mutex);
    return last_status;
}
std::vector<std::string> applied_mods() {
    {
        std::lock_guard lock(state_mutex);
        if (applied) return *applied;
    }
    std::vector<std::string> names;
    for (const auto &mod : mods::catalog().mods) names.push_back(mod.name);
    return names;
}
bool placed_at_launch(const std::string &name) {
    const auto &launch = mods::catalog();
    const auto named = [&](const mods::Mod &mod) { return _stricmp(mod.name.c_str(), name.c_str()) == 0; };
    return std::ranges::any_of(launch.mods, named);   // (a mod disabled at launch is in no part of the patch)
}
PendingLevels::Snapshot level_manifests() {
    std::lock_guard lock(state_mutex);
    return pending_levels.current();
}
bool finish_level_manifests(const PendingLevels::Snapshot& read) {
    std::lock_guard lock(state_mutex);
    return pending_levels.finish(read);
}
std::filesystem::path level_mod_directory(std::string_view asset) {
    const auto same = [&](const std::string &level) {
        return level.size() == asset.size() && _strnicmp(level.data(), asset.data(), asset.size()) == 0;
    };
    {
        std::lock_guard lock(state_mutex);
        if (applied_levels) {
            for (const auto &[level, directory] : *applied_levels)
                if (same(level)) return directory;
            return {};
        }
    }
    for (const auto &mod : mods::catalog().mods)
        if (std::ranges::any_of(mod.levels, same)) return mod.directory;
    return {};
}
} // namespace dingosdk::live_mods
