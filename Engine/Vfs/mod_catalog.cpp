#include "mod_catalog.h"
#include "Engine/Core/Platform/game_instance.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "board_shapes.h"
#include "builtin_packs.h"

#include "mod_merge.h"
#include "mod_conflicts.h"
#include "variant_additions_native.h"
#include "native_db.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Game/Build/supported_build.h"
#include "Engine/Core/Text/ascii.h"

#include <Windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <array>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>

namespace dingosdk::mods {
namespace {
namespace fs = std::filesystem;

constexpr char levels_name[] = "reskate-levels.json";

std::string join(const std::vector<std::string>& parts, const char* separator) {
    std::string text;
    for (const auto& part : parts) { if (!text.empty()) text += separator; text += part; }
    return text;
}

// Identifies this ReSkate.dll build, so a new one retries mods an older one left out.
// The game build a layout.toc belongs to: its pipelineCodeChangelists. A mod's
// layout is a copy of the game's from the build it was made for, so a mod made
// for an earlier build carries that build's number. Empty when unreadable.
std::string layout_changelist(const fs::path& path) noexcept {
    try {
        std::ifstream file(long_path(path), std::ios::binary);
        const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
        if (bytes.size() <= native_db::envelope_size) return {};
        const auto root = native_db::read(std::span(bytes).subspan(native_db::envelope_size), "layout.toc",
                                          nullptr, {.unique_fields = false});
        // It sits in the install manifest; search rather than pin the path.
        const auto find = [](const auto& self, const native_db::Node& node) -> const native_db::Node* {
            if (const auto* found = node.field("pipelineCodeChangelists")) return found;
            for (const auto& child : node.children)
                if (const auto* found = self(self, child)) return found;
            return nullptr;
        };
        const auto* field = find(find, root);
        if (!field) return {};
        if (field->children.empty()) return field->text;
        std::string joined;
        for (const auto& child : field->children) joined += (joined.empty() ? "" : ",") + child.text;
        return joined;
    } catch (...) {
        return {};
    }
}

std::string sdk_identity() {
    // ReSkate.dll beside the running executable, not whichever module holds
    // this code: Skate.exe and ReSkateLauncher.exe both sit beside it, and
    // both merge, so both have to arrive at the same answer or each would
    // call the other's exclusions stale and merge everything again. Not the
    // data root, which -dataPath can move away from the dll. An empty answer
    // (no dll) simply retries, as it always did.
    std::array<wchar_t, 32768> host{};
    const auto length = GetModuleFileNameW(nullptr, host.data(), static_cast<DWORD>(host.size()));
    if (!length || length >= host.size()) return {};
    std::error_code error;
    const auto file = fs::path(std::wstring(host.data(), length)).parent_path() / L"ReSkate.dll";
    const auto size = fs::file_size(file, error);
    if (error) return {};
    const auto written = fs::last_write_time(file, error).time_since_epoch().count();
    return error ? std::string{} : std::to_string(size) + "-" + std::to_string(written);
}

/// Whether a mod's layout (layout.toc and its Win32 superbundle lists) names one of these bundles: it
// brings what a variant displaces (mod_list.h Variants).
bool lists_bundle(const fs::path& mod, const std::vector<std::string>& bundles) {
    if (bundles.empty()) return false;
    std::error_code error;
    std::vector<fs::path> lists{mod / L"layout.toc"};
    for (fs::directory_iterator at(mod / L"Win32", error), end; !error && at != end; at.increment(error))
        if (at->is_regular_file(error) && at->path().extension() == L".toc") lists.push_back(at->path());
    for (const auto& list : lists) {
        std::ifstream file(long_path(list), std::ios::binary);
        if (!file) continue;
        const auto bytes = ascii_lower(std::string{std::istreambuf_iterator<char>(file), {}});
        for (const auto& bundle : bundles)
            if (bytes.find(bundle) != std::string::npos) return true;
    }
    return false;
}
// The choices of variant are kept beside ReSkate's other files for the user, so that they are there
// before the profile is: the mods are put together as the game starts.
// {"pack": "wide", "music": "mix", "#order": ["pack", "music"], "#last": "music"}
fs::path variants_file() {
    // Empty (no choices kept) when the user-data folder cannot be used, as without LocalAppData.
    try { return user_data::root() / L"variants.json"; } catch (...) { return {}; }
}
// The items left out of each mod (items_left_out), beside the choices of variant for the same reason.
fs::path items_left_out_file() {
    const auto variants = variants_file();
    return variants.empty() ? fs::path{} : variants.parent_path() / L"items-left-out.json";
}
// An item's key as a choice keeps it: what the game's item Key holds, in small letters.
bool item_key_text(std::string_view key) {
    return !key.empty() && key.size() <= 256 &&
           std::all_of(key.begin(), key.end(), [](char c) { return c > ' ' && c < 0x7f && !(c >= 'A' && c <= 'Z'); });
}
std::mutex items_left_out_mutex;
ItemsLeftOut read_items_left_out() {
    ItemsLeftOut out;
    const auto path = items_left_out_file();
    std::error_code error;
    if (path.empty() || !fs::is_regular_file(path, error)) return out;
    std::ifstream file(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    const auto root = Json::parse(text, {8u << 20, 4, 1u << 20});
    if (!root.is_object()) return out;
    for (const auto& [mod, keys] : root.items()) {
        if (!keys.is_array()) continue;
        std::set<std::string> chosen;
        for (const auto& key : keys)
            if (key.is_string())
                if (auto text_ = ascii_lower(key.string()); item_key_text(text_)) chosen.insert(std::move(text_));
        if (!chosen.empty()) out[ascii_lower(mod)] = std::move(chosen);
    }
    return out;
}
// A variant's name is its folder's: letters, digits, '_' and '-', in small letters.
bool variant_name(std::string_view name) {
    return !name.empty() && name.size() <= maximum_mod_name &&
           std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; });
}
// The variants a mod holds (mod_list.h), by name, its "order" first and then the others by name.
std::vector<std::pair<std::string, fs::path>> variants_inside(const Mod& mod) {
    std::vector<std::pair<std::string, fs::path>> found;
    if (!mod.variants) return found;
    std::error_code error;
    for (fs::directory_iterator at(mod.directory / mod.variants->folder, error), end; !error && at != end; at.increment(error)) {
        if (!at->is_directory(error) || !fs::is_regular_file(at->path() / L"layout.toc", error)) continue;
        auto name = ascii_lower(path_utf8(at->path().filename()));
        if (variant_name(name)) found.emplace_back(std::move(name), at->path());
    }
    const auto& order = mod.variants->order;
    const auto place = [&](const std::string& name) { return static_cast<std::size_t>(std::find(order.begin(), order.end(), name) - order.begin()); };
    std::sort(found.begin(), found.end(), [&](const auto& a, const auto& b) {
        return place(a.first) != place(b.first) ? place(a.first) < place(b.first) : a.first < b.first;
    });
    return found;
}
// The choices made in this run, and what the last live apply gave the game (none since launch: the
// launch's catalogue says).
using VariantMap = std::map<std::string, std::string, std::less<>>;
struct VariantChoices {
    VariantMap variants;
    // A mod may become a shape pack only on the next merge. Keep one place per mod, newest last.
    std::vector<std::string> order;
    void remember(const std::string& owner) {
        std::erase(order, owner);
        order.push_back(owner);
    }
};
constexpr std::string_view last_choice = "#last";   // (no mod's folder has a # in its name)
constexpr std::string_view choice_order = "#order";
struct VariantsApplied {
    VariantMap in_play;
    std::vector<std::string> set_aside;
    std::vector<ModSource> sources;
};
std::mutex variants_mutex;
std::optional<VariantChoices> chosen_variants;
std::optional<VariantsApplied> applied_variants;
std::atomic<std::uint64_t> applied_revision{};
VariantChoices read_choices() {
    VariantChoices out;
    const auto path = variants_file();
    std::error_code error;
    if (path.empty() || !fs::is_regular_file(path, error)) return out;
    std::ifstream file(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    // Allow the same number of choices as before, plus their folder names in #order.
    const auto root = Json::parse(text, {128 * 1024, 4, 2048});
    if (!root.is_object()) return out;
    for (const auto& [mod, variant] : root.items())
        if (!mod.starts_with('#') && variant.is_string() && variant_name(ascii_lower(variant.string())))
            out.variants[ascii_lower(mod)] = ascii_lower(variant.string());
    const auto remember = [&](const Json& name) {
        if (!name.is_string()) return;
        const auto owner = ascii_lower(name.string());
        if (out.variants.contains(owner)) out.remember(owner);
    };
    if (root.contains(choice_order) && root.at(choice_order).is_array())
        for (const auto& name : root.at(choice_order)) remember(name);
    // Older files have only #last. Also honour a choice made since by an older build.
    if (root.contains(last_choice)) remember(root.at(last_choice));
    return out;
}
// Reads them once. `variants_mutex` is held.
VariantChoices& choices_held() {
    if (!chosen_variants) {
        try {
            chosen_variants = read_choices();
        } catch (...) {
            chosen_variants.emplace(); // an unreadable file chooses nothing
        }
    }
    return *chosen_variants;
}

} // namespace

std::string variant_of(std::string_view mod) {
    const auto mark = mod.rfind('#');
    if (mark == std::string_view::npos) return {};
    auto name = ascii_lower(mod.substr(mark + 1));
    return variant_name(name) ? name : std::string{};
}
std::string variant_owner(std::string_view mod) {
    const auto mark = mod.rfind('#');
    return mark == std::string_view::npos ? std::string{} : std::string(mod.substr(0, mark));
}
std::vector<std::string> installed_variants(const Mod& mod) {
    std::vector<std::string> found;
    try {
        for (auto& variant : variants_inside(mod)) found.push_back(std::move(variant.first));
    } catch (...) {}
    return found;
}
std::filesystem::path variant_folder(const Mod& mod, std::string_view variant) {
    try {
        const auto wanted = ascii_lower(variant);
        for (auto& one : variants_inside(mod))
            if (one.first == wanted) return std::move(one.second);
    } catch (...) {}
    return {};
}
std::string chosen_variant(std::string_view mod) noexcept {
    try {
        std::lock_guard lock(variants_mutex);
        const auto& chosen = choices_held().variants;
        const auto found = chosen.find(ascii_lower(mod));
        return found == chosen.end() ? std::string{} : found->second;
    } catch (...) {
        return {};
    }
}
std::string last_chosen_from(std::span<const BoardShape> shapes) noexcept {
    try {
        std::lock_guard lock(variants_mutex);
        const auto& order = choices_held().order;
        for (auto it = order.rbegin(); it != order.rend(); ++it)
            if (shapes.empty() || std::ranges::any_of(shapes, [&](const BoardShape& shape) { return ascii_lower(shape.owner) == *it; }))
                return *it;
    } catch (...) {}
    return {};
}
bool save_variant(std::string_view mod, std::string_view variant) noexcept {
    try {
        const auto name = ascii_lower(variant);
        if (mod.empty() || !variant_name(name)) return false;
        const auto path = variants_file();
        if (path.empty()) return false;
        std::lock_guard lock(variants_mutex);
        auto choices = choices_held(); // the file's other choices are kept
        choices.remember(ascii_lower(mod));
        choices.variants[choices.order.back()] = name;
        auto root = Json::object();
        for (const auto& [owner, chosen] : choices.variants) root[owner] = chosen;
        root[choice_order] = Json(choices.order);
        root[last_choice] = choices.order.back();
        std::error_code error;
        fs::create_directories(path.parent_path(), error);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << root.dump(2) << '\n';
        if (!file) return false;
        chosen_variants = std::move(choices);
        return true;
    } catch (...) {
        return false;
    }
}
ItemsLeftOut items_left_out() noexcept {
    try {
        std::lock_guard lock(items_left_out_mutex);
        return read_items_left_out();
    } catch (...) {
        return {};   // an unreadable file leaves nothing out
    }
}
std::set<std::string> items_left_out(std::string_view mod) noexcept {
    try {
        auto all = items_left_out();
        const auto found = all.find(ascii_lower(mod));
        return found == all.end() ? std::set<std::string>{} : std::move(found->second);
    } catch (...) {
        return {};
    }
}
bool save_items_left_out(std::string_view mod, const std::set<std::string>& keys) noexcept {
    try {
        if (mod.empty()) return false;
        const auto path = items_left_out_file();
        if (path.empty()) return false;
        std::lock_guard lock(items_left_out_mutex);
        ItemsLeftOut all;
        try {
            all = read_items_left_out();
        } catch (...) {}   // an unreadable file is written again with this choice alone
        std::set<std::string> chosen;
        for (const auto& key : keys)
            if (auto text = ascii_lower(key); item_key_text(text)) chosen.insert(std::move(text));
        if (chosen.empty()) all.erase(ascii_lower(mod));
        else all[ascii_lower(mod)] = std::move(chosen);
        auto root = Json::object();
        for (const auto& [owner, left] : all) {
            auto list = Json::array();
            for (const auto& key : left) list.push_back(key);
            root[owner] = std::move(list);
        }
        std::error_code error;
        fs::create_directories(path.parent_path(), error);
        // Whole or not at all: the game reads it as it starts, whatever the launcher is doing.
        auto fresh = path;
        fresh += L".new";
        {
            std::ofstream file(fresh, std::ios::binary | std::ios::trunc);
            file << root.dump(1) << '\n';
            file.flush();
            if (!file) return false;
        }
        fs::rename(fresh, path, error);
        if (error) {
            fs::remove(fresh, error);
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}
std::string variant_in_play(std::string_view mod) noexcept {
    try {
        if (auto shape = board_shape_in_play(mod)) return *std::move(shape);
        const auto look = [&](const VariantMap& in_play) {
            for (const auto& [owner, variant] : in_play)
                if (ascii_lower(owner) == ascii_lower(mod)) return variant;
            return std::string{};
        };
        {
            std::lock_guard lock(variants_mutex);
            if (applied_variants) return look(applied_variants->in_play);
        }
        return look(catalog().variants_in_play);
    } catch (...) {
        return {};
    }
}
std::vector<std::string> set_aside_for_variants() {
    {
        std::lock_guard lock(variants_mutex);
        if (applied_variants) return applied_variants->set_aside;
    }
    return catalog().set_aside;
}
void variants_applied(const Catalog& catalog) noexcept {
    try {
        std::lock_guard lock(variants_mutex);
        std::vector<ModSource> sources;
        for (const auto& mod : catalog.mods) sources.push_back({mod.name, mod.directory});
        applied_variants = VariantsApplied{catalog.variants_in_play, catalog.set_aside, std::move(sources)};
        applied_revision.fetch_add(1, std::memory_order_release);
        board_shapes_are(catalog);
    } catch (...) {}
}

std::vector<ModSource> active_mod_sources() {
    {
        std::lock_guard lock(variants_mutex);
        if (applied_variants) return applied_variants->sources;
    }
    std::vector<ModSource> result;
    for (const auto& mod : catalog().mods) result.push_back({mod.name, mod.directory});
    return result;
}
std::uint64_t active_sources_revision() noexcept { return applied_revision.load(std::memory_order_acquire); }

std::filesystem::path engine_data_root() noexcept {
    try {
        std::array<wchar_t, 32768> module_path{};
        const auto length = GetModuleFileNameW(nullptr, module_path.data(),
            static_cast<DWORD>(module_path.size()));
        if (!length || length >= module_path.size()) return {};
        const auto game = fs::path(std::wstring(module_path.data(), length)).parent_path();

        int count{};
        const auto arguments = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!arguments) return game;
        std::wstring value;
        for (int index = 1; index < count; ++index) {
            const std::wstring argument(arguments[index]);
            const auto equals = argument.find(L'=');
            const auto name = argument.substr(0, equals);
            if (_wcsicmp(name.c_str(), L"-dataPath")) continue;
            if (equals != std::wstring::npos) value = argument.substr(equals + 1);
            else if (index + 1 < count) value = arguments[index + 1];
            break;
        }
        LocalFree(arguments);
        if (value.empty()) return game;
        std::error_code error;
        auto root = fs::weakly_canonical(game / value, error);
        return error ? game / value : root;
    } catch (...) {
        return {};
    }
}

static Mod shape_mod(const Mod& owner, const BoardShape& shape) {
    Mod part;
    part.name = board_shape_mod(shape.id);
    part.title = owner.title + " (" + shape.variant + ")";
    part.author = owner.author;
    part.version = owner.version;
    part.tool = "ReSkate";
    part.directory = shape.directory;
    part.provides_layout = true;
    part.studio_marker = owner.studio_marker;
    part.skate_sha256 = owner.skate_sha256;
    part.items_off = owner.items_off;
    return part;
}

// A shape's generated name has no owner in it. Remove the choices of absent packs,
// including the plain board, but keep each generated mod until its last owner goes.
static void reconcile_board_shapes(Catalog& catalog) {
    if (catalog.board_shapes.empty()) return;
    std::map<std::string, Mod*> active;
    for (auto& mod : catalog.mods) active.emplace(mod.name, &mod);
    std::set<std::string> lost;
    const auto removed = std::erase_if(catalog.board_shapes, [&](const BoardShape& shape) {
        if (active.contains(shape.owner)) return false;
        catalog.variants_in_play.erase(shape.owner);
        if (!shape.id.empty()) lost.insert(board_shape_mod(shape.id));
        return true;
    });
    if (!removed) return;
    catalog.variant_last_chosen = last_chosen_from(catalog.board_shapes);
    for (const auto& shape : catalog.board_shapes) {
        if (shape.id.empty()) continue;
        const auto name = board_shape_mod(shape.id);
        // The surviving pack has its own copy, build stamp and list of items to leave out.
        if (lost.erase(name) && active.contains(name)) *active.at(name) = shape_mod(*active.at(shape.owner), shape);
    }
    for (const auto& name : lost) {
        if (!active.contains(name)) continue;
        catalog.notes.push_back("Variants: " + name + " is set aside because all its packs were left out");
        catalog.set_aside.push_back(name);
    }
    std::erase_if(catalog.mods, [&](const Mod& mod) { return lost.contains(mod.name); });
}

void reconcile_variant_additions(Catalog& catalog) {
    for (bool changed = true; changed;) {
        changed = false;
        std::set<std::string> present, left_out;
        for (const auto& mod : catalog.mods) present.insert(mod.name);
        for (const auto& mod : catalog.excluded) left_out.insert(ascii_lower(mod.name));
        for (std::size_t i = catalog.mods.size(); i-- > 0;) {
            const auto& mod = catalog.mods[i];
            // A variant goes with the mod that holds it when that mod is left out (a conflict, a
            // failed merge, another game build). A variant's files are often only half of what it
            // needs: a shaped-deck pack's variant carries the deck meshes and the mod the assets that
            // own them. A variant that stayed in loaded meshes with no owner, and the game crashed as
            // the skater spawned (Skate.exe+0x3f59860, 2026-11-19). (A mod set aside because its own
            // files bring what its variants replace is not left out: its variant loads in its place.)
            const auto owner = variant_owner(mod.name);
            const bool owner_out = !owner.empty() && left_out.contains(ascii_lower(owner));
            const bool orphan = owner_out || std::ranges::any_of(mod.variant_projection, [&](const auto& projection) {
                const auto target = mod.variant_targets.find(projection.first);
                return target == mod.variant_targets.end() || !present.contains(target->second);
            });
            if (!orphan) continue;
            catalog.notes.push_back("Variants: " + mod.name + (owner_out
                ? " is set aside because " + owner + " is left out"
                : std::string(" is set aside because its verified variant no longer loads")));
            catalog.set_aside.push_back(mod.name);
            catalog.inactive.push_back(std::move(catalog.mods[i]));
            catalog.mods.erase(catalog.mods.begin() + static_cast<std::ptrdiff_t>(i));
            changed = true;
        }
    }
    reconcile_board_shapes(catalog);
    for (auto& mod : catalog.mods) mod.variant_authority.clear();
    for (const auto& donor : catalog.mods) for (const auto& [bundle, keys] : donor.variant_projection) {
        (void)keys;
        const auto& name = donor.variant_targets.at(bundle);
        for (auto& selected : catalog.mods) if (selected.name == name) selected.variant_authority.insert(bundle);
    }
}

static Catalog read_catalog(const std::filesystem::path& data_root, const MergeObserver& observe, bool run_merge) noexcept {
    Catalog result;
    result.data_root = data_root;
    if (data_root.empty()) {
        result.issue = "The engine data root could not be resolved";
        return result;
    }
    // Content ReSkate carries itself (builtin_packs.h), unpacked first: it makes the Mods folder
    // when there is none, so the content loads without any mod installed.
    std::vector<std::string> builtin_notes;
    const auto builtin = unpack_builtin_packs(data_root / mods_folder, builtin_notes);
    auto list = scan_mods(data_root);
    for (auto& note : builtin_notes) list.notes.push_back(std::move(note));
    result.root = std::move(list.root);
    result.present = list.present;
    if (!result.present) return result;
    for (auto& note : list.notes) result.notes.push_back(std::move(note));
    if (!list.issue.empty()) {
        // A typo in mods.json must not silently change which mods load.
        result.issue = std::move(list.issue);
        return result;
    }

    try {
        for (const auto& name : list.missing)
            result.notes.push_back("mods.json names a folder that is not present: " + name);
        // A mod ReSkate retired (builtin_packs.h) is left out.
        std::erase_if(list.entries, [&](const ModEntry& entry) {
            if (!kept_by_reskate(data_root / mods_folder, entry.mod.name)) return false;
            result.notes.push_back(entry.mod.name + " is retired; it is left out");
            return true;
        });
        // After every installed mod, so none of theirs is ever shadowed by it; always on.
        for (const auto& pack : builtin)
            list.entries.push_back({describe_mod(pack.directory, pack.name, result.notes), true});
        // Variants (mod_catalog.h): each variant a mod holds becomes a mod of its own for the run,
        // listed after it as <folder>#<variant>, so that variants are chosen, set aside and switched
        // like mods in folders of their own. It carries its mod's build stamp.
        std::vector<std::string> owners;
        for (std::size_t i = 0; i < list.entries.size(); ++i) {
            auto inside = variants_inside(list.entries[i].mod);
            if (inside.empty()) continue;
            const auto owner = list.entries[i].mod;
            owners.push_back(owner.name);
            const bool enabled = list.entries[i].enabled;
            for (auto& [variant, directory] : inside) {
                ModEntry part;
                part.enabled = enabled;
                part.mod.name = owner.name + "#" + variant;
                part.mod.title = owner.title + " (" + variant + ")";
                part.mod.author = owner.author;
                part.mod.version = owner.version;
                part.mod.directory = std::move(directory);
                part.mod.provides_layout = true;
                part.mod.studio_marker = owner.studio_marker;
                part.mod.skate_sha256 = owner.skate_sha256;
                part.mod.outdated = owner.outdated;
                list.entries.insert(list.entries.begin() + static_cast<std::ptrdiff_t>(++i), std::move(part));
            }
        }
        // Variants that only bring board models are shapes instead (board_shapes.h): every one of them is in the game,
        // beside the others and the game's own, so none has to be chosen here and nothing has to be set aside for it.
        std::set<std::string, std::less<>> shaped;
        std::vector<ModEntry> shape_mods;
        for (const auto& owner : owners) {
            std::optional<Mod> holder;
            std::vector<Mod> parts;
            for (const auto& entry : list.entries) {
                if (!entry.enabled) continue;
                if (entry.mod.name == owner) holder = entry.mod;
                else if (variant_owner(entry.mod.name) == owner) parts.push_back(entry.mod);
            }
            // (What was made for another build of the game is left out below, and mods that add to a variant's own
            // bundles need that variant in place.)
            const auto build = layout_changelist(data_root / L"Data" / L"layout.toc");
            if (!holder || parts.empty() || !holder->outdated.empty() || !holder->variant_additions.accept.empty() ||
                std::ranges::any_of(parts, [&](const Mod& part) { return layout_changelist(part.directory / L"layout.toc") != build; }))
                continue;
            const auto shapes = splitscreen_paths::is_guest_process()
                                    ? read_board_shapes(data_root, *holder, parts, result.notes)
                                    : make_board_shapes(data_root, *holder, parts, result.notes);
            if (shapes.empty()) continue;
            shaped.insert(owner);
            for (auto& entry : list.entries) {
                if (!entry.enabled || variant_owner(entry.mod.name) != owner) continue;
                entry.enabled = false;
                result.set_aside.push_back(entry.mod.name);
            }
            const auto wanted = chosen_variant(owner);
            const auto chosen = std::ranges::find(shapes, wanted, &BoardShape::variant);
            result.variants_in_play.insert_or_assign(owner, chosen == shapes.end() ? shapes.front().variant : chosen->variant);
            for (const auto& shape : shapes) {
                result.board_shapes.push_back(shape);
                const auto name = board_shape_mod(shape.id);
                if (shape.id.empty() || std::ranges::any_of(shape_mods, [&](const ModEntry& entry) { return entry.mod.name == name; })) continue;
                shape_mods.push_back({shape_mod(*holder, shape), true});
            }
            result.notes.push_back("Variants: " + owner + "'s are board shapes, all of them in the game; the player's board has " +
                                   result.variants_in_play.at(owner));
        }
        if (run_merge) {
            std::vector<Mod> installed;
            for (const auto& entry : list.entries)
                if (!variant_owner(entry.mod.name).empty()) installed.push_back(entry.mod);
            tidy_board_shapes(data_root, installed);
        }
        // One variant of each loads, and what would fight it is set aside: the mod's other variants,
        // and every other mod whose layout lists a bundle its variants displace (the mod's own layout
        // too). Those are left out whole: with a variant in place of their own, such a mod would have
        // the rest of its changes on game data they were not made for. mods.json is not changed, and
        // their archives are placed like a disabled mod's, so another variant can be chosen while the
        // game runs. A choice that is not installed falls back to the first of the "order", then to
        // any variant there is.
        std::optional<std::vector<ModEntry>> compatibility_candidates;
        if (std::ranges::any_of(list.entries, [](const auto& e) { return !e.mod.variant_additions.accept.empty(); }) &&
            std::ranges::any_of(list.entries, [](const auto& e) { return !e.mod.variant_additions.contribute.empty(); }))
            compatibility_candidates = list.entries;
        std::map<std::string, std::string, std::less<>> addition_targets;
        for (const auto& owner : owners) {
            if (shaped.contains(owner)) continue;
            const auto held = std::find_if(list.entries.begin(), list.entries.end(), [&](const auto& entry) { return entry.mod.name == owner; });
            if (held == list.entries.end() || !held->enabled) continue;
            const auto declared = *held->mod.variants;
            std::optional<Mod> owner_mod;
            if (!held->mod.variant_additions.accept.empty()) owner_mod = held->mod;
            const auto of_owner = [&](const ModEntry& entry) { return variant_owner(entry.mod.name) == owner; };
            const auto enabled_variant = [&](const std::string& name) {
                return std::find_if(list.entries.begin(), list.entries.end(), [&](const auto& entry) {
                    return entry.enabled && of_owner(entry) && (name.empty() || variant_of(entry.mod.name) == name);
                });
            };
            auto first = list.entries.end();
            for (const auto& name : {chosen_variant(owner), declared.order.empty() ? std::string() : declared.order.front(), std::string()})
                if (first == list.entries.end()) first = enabled_variant(name);
            if (first == list.entries.end()) continue;
            std::rotate(list.entries.begin(), first, first + 1);
            result.notes.push_back("Variants: " + list.entries.front().mod.name + " loads first, so it is the one of " + owner + "'s in the game");
            for (auto entry = list.entries.begin() + 1; entry != list.entries.end(); ++entry) {
                if (!entry->enabled || (!of_owner(*entry) && !lists_bundle(entry->mod.directory, declared.displaces))) continue;
                if (!of_owner(*entry) && owner_mod &&
                    !entry->mod.variant_additions.contribute.empty()) {
                    try {
                        if (addition_targets.contains(entry->mod.name))
                            throw std::runtime_error("cooperation with multiple variant owners is not supported");
                        const auto began = std::chrono::steady_clock::now();
                        const auto projection = detail::admit_variant_additions(data_root, *owner_mod, list.entries.front().mod,
                                                                               entry->mod, *compatibility_candidates);
                        for (const auto& [bundle, keys] : projection) {
                            entry->mod.variant_projection.emplace(bundle, keys);
                            entry->mod.variant_targets.emplace(bundle, list.entries.front().mod.name);
                            list.entries.front().mod.variant_authority.insert(bundle);
                        }
                        addition_targets.emplace(entry->mod.name, list.entries.front().mod.name);
                        result.notes.push_back("Variants: " + entry->mod.name + " contributes verified private additions beside " +
                                               list.entries.front().mod.name + " (admission " +
                                               std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now() - began).count()) + " ms)");
                        continue;
                    } catch (const std::exception& failure) {
                        result.notes.push_back("Variants: private additions from " + entry->mod.name + " refused: " + failure.what());
                    }
                }
                entry->enabled = false;
                result.set_aside.push_back(entry->mod.name);
                result.notes.push_back("Variants: " + entry->mod.name + (of_owner(*entry) ? " is another of " + owner + "'s" : " brings what they replace") +
                                       " and is set aside for this run");
            }
        }
        for (auto& entry : list.entries) {
            const auto target = addition_targets.find(entry.mod.name);
            if (!entry.enabled || target == addition_targets.end()) continue;
            if (std::ranges::none_of(list.entries, [&](const auto& choice) { return choice.enabled && choice.mod.name == target->second; })) {
                entry.enabled = false;
                result.set_aside.push_back(entry.mod.name);
                result.notes.push_back("Variants: " + entry.mod.name + " is set aside because its verified variant no longer loads");
            }
        }
        // They only add to the game's bundles, so they fight nothing: after every other mod.
        for (auto& part : shape_mods) list.entries.push_back(std::move(part));
        for (auto& entry : list.entries) {
            if (!entry.enabled) {
                if (std::find(result.set_aside.begin(), result.set_aside.end(), entry.mod.name) == result.set_aside.end()) {
                    result.notes.push_back("Mod disabled in mods.json: " + entry.mod.name);
                    result.disabled.push_back(entry.mod.name);
                }
                if (entry.mod.provides_layout) result.inactive.push_back(std::move(entry.mod));
                continue;
            }
            if (!has_content(entry.mod))
                result.notes.push_back("Mod " + entry.mod.name + " has nothing to load");
            result.mods.push_back(std::move(entry.mod));
        }
        std::sort(result.disabled.begin(), result.disabled.end(),
            [](const std::string& a, const std::string& b) { return ascii_lower(a) < ascii_lower(b); });
        // Mods built for another Skate.exe (or not stamped with one) never load until they are
        // updated, enabled or not (a disabled mod's layout is merged too). They are checked on every
        // launch, so they never enter the exclusions file.
        for (std::size_t i = result.mods.size(); i-- > 0;) {
            if (result.mods[i].outdated.empty()) continue;
            auto mod = std::move(result.mods[i]);
            result.mods.erase(result.mods.begin() + static_cast<std::ptrdiff_t>(i));
            result.notes.push_back("Leaving out " + mod.name + ": " + mod.outdated);
            mod.problems = {"outdated: " + mod.outdated + "; update it for this game version"};
            result.outdated.push_back(mod);
            result.excluded.push_back(std::move(mod));
        }
        for (std::size_t i = result.inactive.size(); i-- > 0;) {
            if (result.inactive[i].outdated.empty()) continue;
            result.notes.push_back("Disabled mod " + result.inactive[i].name + " is left out of the patch too: " + result.inactive[i].outdated);
            result.outdated.push_back(std::move(result.inactive[i]));
            result.inactive.erase(result.inactive.begin() + static_cast<std::ptrdiff_t>(i));
        }
        // Mods that failed before and are unchanged stay out without a retry.
        auto exclusions = read_exclusions(result.root);
        const auto sdk = sdk_identity();
        std::map<std::string, Exclusion, std::less<>> still_excluded;
        // `remembered`: it stays out on later launches without a retry, until its files or ReSkate change
        // (or, left out for a conflict, the mod it conflicts with: `conflict`, that mod's name and files).
        const auto leave_out = [&](std::size_t index, std::vector<std::string> problems, const std::string& fingerprint, bool remembered = true,
                                   std::pair<std::string, std::string> conflict = {}) {
            auto mod = std::move(result.mods[index]);
            result.mods.erase(result.mods.begin() + static_cast<std::ptrdiff_t>(index));
            // Level bundles decide whether a map loads at all, so their problems lead.
            std::stable_partition(problems.begin(), problems.end(), [](const std::string& problem) {
                return problem.find("levels/game/") != std::string::npos;
            });
            mod.problems = std::move(problems);
            if (remembered) still_excluded[mod.name] = {fingerprint, sdk, mod.problems, conflict.first, conflict.second};
            result.excluded.push_back(std::move(mod));
        };
        for (std::size_t i = result.mods.size(); i-- > 0;) {
            const auto found = list.excluded.find(result.mods[i].name);
            if (found == list.excluded.end()) continue;
            const auto& previous = exclusions.at(result.mods[i].name);
            if (sdk.empty() || previous.sdk != sdk) continue; // a new ReSkate may merge it now
            // One left out because the game was of another build is looked at again below: the
            // game may have been put right since (its files verified), with the mod untouched.
            // Remembered, it stayed out for good with the game fixed (seen 2026-10-13).
            if (!found->second.empty() && found->second.front().starts_with("made for game build ")) continue;
            // Left out for a conflict: only while the mod it lost to still loads above it, as it was.
            if (!previous.conflictWith.empty()) {
                const auto winner = std::find_if(result.mods.begin(), result.mods.begin() + static_cast<std::ptrdiff_t>(i),
                                                 [&](const Mod& mod) { return mod.name == previous.conflictWith; });
                if (winner == result.mods.begin() + static_cast<std::ptrdiff_t>(i) ||
                    mod_fingerprint(winner->directory) != previous.conflictFingerprint)
                    continue;
                result.notes.push_back("Leaving out " + result.mods[i].name + ": it conflicts with " + previous.conflictWith +
                    ", which loads above it, and neither has changed since");
                leave_out(i, found->second, previous.fingerprint, true, {previous.conflictWith, previous.conflictFingerprint});
                continue;
            }
            result.notes.push_back("Leaving out " + result.mods[i].name +
                ": it could not be merged cleanly before and its files have not changed since");
            leave_out(i, found->second, previous.fingerprint);
        }
        // A mod made for another game build ships that build's layout and full
        // copies of shared game bundles (globals, the level root) that point
        // into the old build's archives: merged in, the game waits on the
        // splash screen forever. Leave such mods out, enabled or not (a
        // disabled map's globals are merged too), until they are rebuilt.
        const auto game_build = layout_changelist(data_root / L"Data" / L"layout.toc");
        const auto made_for = [&](const Mod& mod) -> std::string {
            if (game_build.empty() || !mod.provides_layout) return {};
            const auto build = layout_changelist(mod.directory / L"layout.toc");
            return !build.empty() && build != game_build ? build : std::string{};
        };
        for (std::size_t i = result.mods.size(); i-- > 0;) {
            const auto build = made_for(result.mods[i]);
            if (build.empty()) continue;
            result.notes.push_back("Leaving out " + result.mods[i].name + ": it was made for game build " + build +
                                   ", the installed game is " + game_build);
            // (When it is the game that is of another build than ReSkate's, the mod is not what
            // needs seeing to.)
            leave_out(i, {"made for game build " + build + ", not the installed " + game_build +
                          (game_build != supported_build::game_data_changelist
                               ? "; your game files are not the version ReSkate supports: in the launcher, open Settings and press Verify game files"
                               : "; rebuild it with ReSkate Studio for this game build")},
                      mod_fingerprint(result.mods[i].directory), false); // (checked on every launch: the game's build can change under it)
        }
        for (std::size_t i = result.inactive.size(); i-- > 0;) {
            const auto build = made_for(result.inactive[i]);
            if (build.empty()) continue;
            result.notes.push_back("Disabled mod " + result.inactive[i].name + " is left out of the patch too: it was made for game build " +
                                   build + ", the installed game is " + game_build);
            result.inactive.erase(result.inactive.begin() + static_cast<std::ptrdiff_t>(i));
        }
        // The items the player left out of each mod; a variant takes its mod's.
        if (const auto chosen = items_left_out(); !chosen.empty()) {
            const auto apply = [&](Mod& mod) {
                auto owner = variant_owner(mod.name);
                if (is_board_shape_mod(mod.name)) {
                    // A shared shape uses the first pack's copy and its item choices.
                    for (const auto& shape : result.board_shapes)
                        if (mod.name == board_shape_mod(shape.id)) {
                            owner = shape.owner;
                            break;
                        }
                }
                if (const auto found = chosen.find(ascii_lower(owner.empty() ? mod.name : owner)); found != chosen.end())
                    mod.items_off = found->second;
            };
            for (auto& mod : result.mods) apply(mod);
            for (auto& mod : result.inactive) apply(mod);
        }
        // Any Mods folder gets a patch, even an empty one or one of disabled
        // mods only: a mod enabled or dropped in while the game runs needs it
        // mounted from launch.
        reconcile_variant_additions(result);
        if (run_merge) {
            MergeReport merge;
            // Merge, and whenever a mod could not be merged cleanly, merge again
            // without it. Removing one mod cannot break another, but a few rounds
            // are allowed in case two damaged mods hid each other's problems.
            for (int round = 0;; ++round) {
                reconcile_variant_additions(result);
                // The first looks for conflicts before building anything (ConflictChecker).
                merge = merge_mods(result, observe, {.conflicts_first = round == 0});
                if (!merge.issue.empty() || round == 4) break; // a fifth merge only rebuilds without round four's removals
                // (What the check before the merge noted, which the merge's own notes below would not carry.)
                if (merge.stopped_for_conflicts)
                    for (auto& note : merge.notes) result.notes.push_back(std::move(note));
                // Everything this merge found is settled at once, so one more merge is enough: the
                // mods that could not be merged cleanly, and, of two mods that change one asset in
                // ways that cannot both be in the game, the one lower in the load order, whole (so
                // neither loads half its changes). Mods are looked at from the top of the load
                // order down, so one that lost only to a mod that is itself left out stays in.
                // ReSkate's own packs, which load below every mod, are never left out for this.
                const auto ours = [](const std::string& name) {
                    return name.starts_with("reskate-builtin-") || name.find('#') != std::string::npos;
                };
                struct Out {
                    std::vector<std::string> problems;
                    std::string winner;   // left out for a conflict with this mod
                };
                std::map<std::size_t, Out> out;
                std::set<std::string, std::less<>> broken;
                std::vector<std::string> order;
                for (std::size_t i = 0; i < result.mods.size(); ++i) {
                    const auto& name = result.mods[i].name;
                    order.push_back(name);
                    if (const auto found = merge.problems.find(name); found != merge.problems.end() && !found->second.empty()) {
                        out[i].problems = found->second;
                        broken.insert(name);
                    }
                }
                const auto losses = conflict_losses(order, merge.conflicts, broken, ours);
                for (std::size_t i = 0; i < result.mods.size(); ++i) {
                    const auto loss = losses.find(result.mods[i].name);
                    if (loss == losses.end()) continue;
                    auto& entry = out[i];
                    entry.winner = loss->second.winner;
                    for (const auto* row : loss->second.rows) {
                        std::string areas;
                        for (const auto& area : row->areas) areas += (areas.empty() ? "" : ", ") + area;
                        entry.problems.push_back("conflicts with " + row->kept + ": both change " +
                            (areas.empty() ? std::string("the same game files") : areas) + " (" + row->asset +
                            (row->assets > 1 ? " and " + std::to_string(row->assets - 1) + " more" : std::string{}) +
                            "), and " + row->kept + " is higher in the load order");
                    }
                }
                const bool removed = !out.empty();
                if (removed)
                    result.notes.push_back((merge.stopped_for_conflicts ? std::string("The check before merging")
                                                                        : "Merge " + std::to_string(round + 1)) +
                        " left " + std::to_string(out.size()) + " mod(s) out; merging once more without them");
                for (auto at = out.rbegin(); at != out.rend(); ++at) {
                    const auto i = at->first;
                    const auto& [problems, winner] = at->second;
                    if (winner.empty()) {
                        result.notes.push_back("Leaving out " + result.mods[i].name +
                            ": it could not be merged cleanly; merging the other mods again without it");
                        leave_out(i, problems, mod_fingerprint(result.mods[i].directory));
                        continue;
                    }
                    const auto kept = std::ranges::find_if(result.mods, [&](const Mod& mod) { return mod.name == winner; });
                    result.notes.push_back("Leaving out " + result.mods[i].name + ": it conflicts with " + winner +
                        ", which is higher in the load order; merging the other mods again without it");
                    leave_out(i, problems, mod_fingerprint(result.mods[i].directory), true,
                              {winner, kept != result.mods.end() ? mod_fingerprint(kept->directory) : std::string{}});
                }
                // (Conflicts only of ReSkate's own packs leave nothing out: then the merge itself runs.)
                if (!removed && !merge.stopped_for_conflicts) break;
            }
            for (auto& note : merge.notes) result.notes.push_back(std::move(note));
            result.merged = merge.built;
            if (!merge.issue.empty())
                result.issue = "the mods could not be merged into one patch: " + merge.issue;
            else if (merge.reused)
                result.notes.push_back("Kept the merged patch of " + std::to_string(result.mods.size()) +
                    " mod(s) (" + std::to_string(merge.superbundles) + " superbundle(s), " +
                    std::to_string(merge.archives) + " archive(s)); nothing changed since it was built");
            else if (merge.built)
                result.notes.push_back("Merged " + std::to_string(result.mods.size()) +
                    " mod(s) into " + std::to_string(merge.superbundles) + " superbundle(s) and " +
                    std::to_string(merge.archives) + " archive(s)");
        }
        // A mod's variant is the one in the game when it is among the mods that load (what would fight
        // it was set aside above).
        for (const auto& mod : result.mods)
            if (const auto owner = variant_owner(mod.name); !owner.empty() && !result.variants_in_play.contains(owner))
                result.variants_in_play.emplace(owner, variant_of(mod.name));
        std::erase_if(result.board_shapes, [&](const BoardShape& shape) {
            return !shape.id.empty() && std::ranges::none_of(result.mods, [&](const Mod& mod) { return mod.name == board_shape_mod(shape.id); });
        });
        result.variant_last_chosen = last_chosen_from(result.board_shapes);
        if (run_merge) write_exclusions(result.root, still_excluded);
        // One line per mod, so a log shows at a glance what was installed and
        // what built it.
        for (const auto& mod : result.mods) result.notes.push_back(describe(mod));
        for (const auto& mod : result.excluded) {
            if (!mod.outdated.empty()) {
                result.warnings.push_back("Mod " + mod.name + " was not loaded: it is outdated (" + mod.outdated +
                    "). Update it for this game version.");
                continue;
            }
            if (!mod.problems.empty() && mod.problems.front().starts_with("conflicts with ")) {
                const auto& problem = mod.problems.front();
                const auto other = problem.substr(15, problem.find(':') - 15);
                result.warnings.push_back("Mod " + mod.name + " was not loaded: it " + problem + ". Only " + other +
                    " is loaded. To use " + mod.name + " instead, move it above " + other + " in the mod list, or turn one of them off.");
                continue;
            }
            if (!mod.problems.empty() && mod.problems.front().starts_with("made for game build ")) {
                result.warnings.push_back("Mod " + mod.name + " was not loaded: it was " + mod.problems.front() +
                    (mod.levels.empty() ? std::string{} : " (its maps are not listed: " + join(mod.levels, ", ") + ")") + ".");
                continue;
            }
            constexpr std::size_t shown = 3;
            const std::vector<std::string> first(mod.problems.begin(),
                mod.problems.begin() + static_cast<std::ptrdiff_t>(std::min(shown, mod.problems.size())));
            result.warnings.push_back("Mod " + mod.name + " was not loaded because it could not be merged cleanly" +
                (mod.levels.empty() ? std::string{} : " (its maps are not listed: " + join(mod.levels, ", ") + ")") +
                ". " + join(first, " | ") +
                (mod.problems.size() > shown
                     ? " | and " + std::to_string(mod.problems.size() - shown) + " more"
                     : std::string{}) +
                ". Reinstall the whole mod folder, or rebuild it with a current ReSkate Studio.");
        }
    } catch (const std::exception& failure) {
        result.mods.clear();
        result.merged = false;
        result.issue = failure.what();
    } catch (...) {
        result.mods.clear();
        result.merged = false;
        result.issue = "The mod catalogue could not be read";
    }
    return result;
}

Catalog merged_with_shapes(const std::function<Catalog()>& read) {
    auto catalog = read();
    std::vector<std::string> notes;
    for (const bool refused : {false, true})
        if (settle_left_out_shapes(catalog, refused, notes)) catalog = read();
    catalog.notes.insert(catalog.notes.begin(), notes.begin(), notes.end());
    return catalog;
}

Catalog load_catalog(const std::filesystem::path& data_root, const MergeObserver& observe, bool run_merge) noexcept {
    const auto read = [&] { return read_catalog(data_root, observe, run_merge); };
    return run_merge ? merged_with_shapes(read) : read();
}

const Catalog& catalog(const MergeObserver& observe) noexcept {
    static const Catalog value = [&]() {
        const auto data_root = engine_data_root();
        // Host already owns and mounts Mods\.reskate\ (and a live merge deletes its stamp);
        // guests must reuse it read-only instead of rebuilding while Host holds .cas files open.
        if (splitscreen_paths::is_guest_process()) {
            Catalog skipped;
            skipped.data_root = data_root;
            skipped.root = data_root / L"Mods";
            std::filesystem::path game_dir;
            std::array<wchar_t, 32768> module_path{};
            const auto length = GetModuleFileNameW(nullptr, module_path.data(), static_cast<DWORD>(module_path.size()));
            if (length && length < module_path.size()) {
                game_dir = fs::path(std::wstring(module_path.data(), length)).parent_path();
            }
            if (game_dir.empty() || !game_instance::host_running(game_dir)) {
                skipped.notes.push_back("Splitscreen guest skipped mod patch reuse: host instance is not running.");
                return skipped;
            }
            game_instance::MergeGuard merge_guard(data_root, 10000);
            if (!merge_guard) {
                skipped.notes.push_back("Splitscreen guest skipped mod patch reuse: host mod merge is still in progress.");
                return skipped;
            }
            if (!game_instance::mods_ready(data_root)) {
                skipped.notes.push_back("Splitscreen guest skipped mod patch reuse: host has not published a ready merged patch.");
                return skipped;
            }
            auto loaded = load_catalog(data_root, {}, false);
            if (loaded.present && loaded.issue.empty()) {
                std::error_code error;
                if (fs::is_regular_file(loaded.root / generated_folder / L"layout.toc", error) && !error) {
                    loaded.merged = true;
                    loaded.notes.push_back(
                        "Splitscreen guest reusing host's merged mod patch without rebuilding.");
                }
            }
            return loaded;
        }
        game_instance::MergeGuard merge_guard(data_root);
        auto loaded = load_catalog(data_root, observe);
        if (loaded.merged) {
            game_instance::mark_mods_ready(data_root);
        }
        return loaded;
    }();
    // (Here, so that it is told however the catalogue was come by: without it no board has a deck of its own.)
    static const bool told = [] {
        board_shapes_are(value);
        return true;
    }();
    (void)told;
    return value;
}

std::vector<std::filesystem::path> level_manifest_paths(const Catalog& catalog) {
    std::vector<std::filesystem::path> paths;
    for (const auto& mod : catalog.mods)
        if (mod.provides_levels) paths.push_back(mod.directory / levels_name);
    return paths;
}

const Mod* mod_registering(const Catalog& catalog, std::string_view destination) noexcept {
    try {
        const auto haystack = ascii_lower(destination);
        for (const auto& mod : catalog.mods)
            for (const auto& level : mod.levels)
                if (!level.empty() && haystack.find(ascii_lower(level)) != std::string::npos) return &mod;
    } catch (...) {}
    return nullptr;
}

std::string describe(const Mod& mod) {
    std::string text = "Mod " + mod.name + ": ";
    if (mod.tool.empty() && mod.version.empty() && mod.built.empty())
        text += "no build info (an older Studio or another tool built it)";
    else
        text += "built by " + (mod.tool.empty() ? std::string("an unnamed tool") : mod.tool) +
            (mod.version.empty() ? "" : " " + mod.version) + (mod.built.empty() ? "" : " on " + mod.built);
    text += mod.provides_layout ? "; ships a layout" : "; ships no layout";
    if (!mod.levels.empty())
        text += "; registers " + std::to_string(mod.levels.size()) + " level(s): " + join(mod.levels, ", ");
    else if (mod.provides_levels)
        text += "; registers no level";
    if (!mod.provides_layout) return text;
    text += mod.problems.empty() ? "; no merge problem recorded"
                                 : "; " + std::to_string(mod.problems.size()) + " merge problem(s), see the warning";
    return text;
}

} // namespace dingosdk::mods
