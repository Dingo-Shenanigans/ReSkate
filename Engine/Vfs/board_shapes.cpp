#include "board_shapes.h"
#include "board_shape_maker.h"
#include "board_shape_names.h"
#include "mod_catalog.h"
#include "mod_merge_internal.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Core/Text/ascii.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace dingosdk::mods {
namespace {
namespace fs = std::filesystem;

constexpr std::string_view mod_prefix = "reskate-builtin-shape-";
constexpr wchar_t record_name[] = L"shape.txt";
// Goes up when what is written for a shape changes, so that the ones kept are made again.
constexpr int record_version = 3;

// What is known of a variant: a shape (its id), plain (it changes nothing) or refused (and why).
struct Record {
    std::string state, text;
    std::vector<std::string> files;              // of a shape: those the merge reads, each with its size,
    std::map<std::string, std::string> added;    // and BoardShapeMade::added
};
constexpr std::string_view is_shape = "shape", is_plain = "plain", is_refused = "refused";
constexpr std::string_view file_line = "file ", added_line = "adds ";

std::string one_line(std::string_view text) {
    std::string line(text);
    std::ranges::replace_if(line, [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return line;
}
// What a variant was made from: another ReSkate, another game or other files make it anew.
std::string made_from(const fs::path& data_root, const fs::path& source) {
    const auto toc = data_root / L"Data" / L"Win32" / L"items.toc";
    std::error_code error;
    const auto size = fs::file_size(toc, error);
    const auto written = error ? 0 : fs::last_write_time(toc, error).time_since_epoch().count();
    return std::to_string(record_version) + '|' + detail::sdk_stamp() + '|' + mod_fingerprint(source) + '|' +
           (error ? std::string("none") : std::to_string(size) + '|' + std::to_string(written));
}
// Where what is made of a variant is kept. A variant that changes gets another folder: what was made of it before can be
// open in the game, and stays until the next launch (tidy_board_shapes). (Named by a number: the mod's own name and the
// game's folders under it can be too long for a path.)
fs::path kept_in(const fs::path& data_root, std::string_view variant, const std::string& from) {
    const auto number = detail::name_hash(std::string(variant) + '\n' + from);
    return data_root / mods_folder / fs::path(board_shapes_folder) / hex_digits(std::as_bytes(std::span(&number, 1)));
}
std::vector<std::string> files_in(const fs::path& directory) {
    std::vector<std::string> files;
    const auto add = [&](const std::string& name) {
        std::error_code error;   // (one that is not there gives a size nothing has)
        files.push_back(std::to_string(fs::file_size(long_path(directory / name), error)) + ' ' + name);
    };
    add("layout.toc");
    const auto under = detail::scan(directory);
    for (const auto* names : {&under.tocs, &under.archives}) std::ranges::for_each(*names, add);
    return files;
}
std::optional<Record> read_record(const fs::path& directory, const std::string& from) {
    std::ifstream file(long_path(directory / record_name), std::ios::binary);
    std::string line;
    Record record;
    if (!file || !std::getline(file, line) || line != from || !std::getline(file, record.state)) return std::nullopt;
    std::getline(file, record.text);
    if (record.state != is_plain && (record.text.empty() || (record.state != is_shape && record.state != is_refused))) return std::nullopt;
    while (std::getline(file, line)) {
        if (line.starts_with(file_line)) record.files.push_back(line.substr(file_line.size()));
        else if (const auto name = line.find(' ', added_line.size()); line.starts_with(added_line) && name != std::string::npos)
            record.added.emplace(line.substr(name + 1), line.substr(added_line.size(), name - added_line.size()));
    }
    // One of which a file is gone or cut short would be left out of the merge: it is made again instead.
    if (record.state == is_shape && record.files != files_in(directory)) return std::nullopt;
    return record;
}
void write_record(const fs::path& directory, const std::string& from, const Record& record) {
    auto text = from + '\n' + record.state + '\n' + one_line(record.text) + '\n';
    for (const auto& file : record.files) text.append(file_line) += file + '\n';
    for (const auto& [name, hash] : record.added) text.append(added_line) += hash + ' ' + name + '\n';
    detail::write_file(directory / record_name, std::as_bytes(std::span(text)));
}
// Makes the shape of a variant, or finds that it cannot be one (NoShape), and keeps that. What else goes wrong may not the
// next time (a file is in use): it is thrown, and nothing is kept.
Record make(const fs::path& data_root, const Mod& variant, const fs::path& directory, const std::string& from,
            const DocumentCodec& documents, std::vector<std::string>& notes) {
    std::error_code error;
    fs::remove_all(long_path(directory), error);
    if (error) throw std::runtime_error("what was made of " + variant_of(variant.name) + " before is in use");
    Record record;
    try {
        const auto began = std::chrono::steady_clock::now();
        auto made = make_board_shape(data_root, variant.directory, directory, documents);
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        if (!made.id.empty()) notes.push_back("Board shapes: made " + made.id + " of " + variant.name + " in " + std::to_string(took) + " ms");
        for (const auto& note : made.notes) notes.push_back("Board shapes: " + variant.name + ": " + note);
        if (made.id.empty()) record = {std::string(is_plain), {}, {}, {}};
        else record = {std::string(is_shape), std::move(made.id), files_in(directory), std::move(made.added)};
    } catch (const NoShape& why) {
        fs::remove_all(long_path(directory), error);
        record = {std::string(is_refused), one_line(why.what()), {}, {}};
    }
    write_record(directory, from, record);
    return record;
}

// The shapes of a mod's variants, which all have to be ones that can be in the game together, else none and `why` says
// what is against it. `known` gives what is known of a variant; nothing ends it without a word.
template <class Known>
std::vector<BoardShape> together(const fs::path& data_root, const Mod& owner, const std::vector<Mod>& variants, std::string& why, Known&& known) {
    std::vector<BoardShape> shapes;
    // The game's material reader checks an item's owner against the mod that declares its inputs.
    // A generated mod would replace that owner and leave the declaration in the original folder.
    for (const auto& variant : variants)
        if (fs::exists(long_path(variant.directory / L"reskate-materials.json"))) {
            why = variant_of(variant.name) + " declares shader inputs in reskate-materials.json";
            return {};
        }
    std::map<std::string, std::pair<std::string, std::string>> added;   // by name: the first variant that adds it, and its hash
    bool changes{};
    for (const auto& variant : variants) {
        const auto name = variant_of(variant.name);
        const auto from = made_from(data_root, variant.directory);
        const auto directory = kept_in(data_root, variant.name, from);
        const std::optional<Record> record = known(variant, directory, from);
        if (!record) return {};
        if (record->state == is_refused) {
            why = "of " + name + ": " + record->text;
            return {};
        }
        for (const auto& [asset, hash] : record->added)
            if (const auto [first, fresh] = added.try_emplace(asset, name, hash); !fresh && first->second.second != hash) {
                why = first->second.first + " and " + name + " each have another " + asset;
                return {};
            }
        const bool shape = record->state == is_shape;
        changes |= shape;
        shapes.push_back({owner.name, name, shape ? record->text : std::string{}, shape ? directory : fs::path{}});
    }
    if (!changes) shapes.clear();
    return shapes;
}

struct State {
    std::vector<BoardShape> shapes;
    std::map<std::string, std::string, std::less<>> chosen;   // by the lower-case folder of the mod
    std::string last;                                         // the mod the player last chose one of
};
std::mutex state_mutex;
State& state() {
    static auto* value = new State;
    return *value;
}
std::atomic<bool> any{false};
std::atomic<std::uint32_t> revision{0};
// Which board has which shape, for the threads that draw them.
std::shared_mutex worn_mutex;
std::map<std::uintptr_t, std::uint64_t>& worn() {
    static auto* value = new std::map<std::uintptr_t, std::uint64_t>;
    return *value;
}
// A shape's id as a number; 0 for none.
std::uint64_t number_of(std::string_view id) noexcept {
    std::uint64_t value{};
    const auto [end, error] = std::from_chars(id.data(), id.data() + id.size(), value, 16);
    return error == std::errc{} && end == id.data() + id.size() ? value : 0;
}
} // namespace

std::string board_shape_mod(std::string_view id) { return std::string(mod_prefix) + std::string(id); }
bool is_board_shape_mod(std::string_view mod) noexcept { return mod.starts_with(mod_prefix); }

std::vector<BoardShape> make_board_shapes(const fs::path& data_root, const Mod& owner, const std::vector<Mod>& variants,
                                          std::vector<std::string>& notes) noexcept {
    return make_board_shapes(data_root, owner, variants, notes, game_documents());
}
std::vector<BoardShape> make_board_shapes(const fs::path& data_root, const Mod& owner, const std::vector<Mod>& variants,
                                          std::vector<std::string>& notes, const DocumentCodec& documents) noexcept {
    std::vector<BoardShape> shapes;
    try {
        std::string why;
        shapes = together(data_root, owner, variants, why, [&](const Mod& variant, const fs::path& directory, const std::string& from) -> std::optional<Record> {
            if (auto kept = read_record(directory, from)) return kept;
            return make(data_root, variant, directory, from, documents, notes);
        });
        if (!why.empty()) notes.push_back("Board shapes: the variants of " + owner.name + " are merged in place, one at a time, because " + why);
    } catch (const std::exception& failure) {
        try {
            notes.push_back("Board shapes: " + owner.name + "'s could not be made this time, so its variants are merged in place: " + failure.what());
        } catch (...) {}
    } catch (...) {}
    return shapes;
}

std::vector<BoardShape> read_board_shapes(const fs::path& data_root, const Mod& owner, const std::vector<Mod>& variants,
                                          std::vector<std::string>& notes) noexcept {
    std::vector<BoardShape> shapes;
    try {
        std::string why;
        shapes = together(data_root, owner, variants, why, [](const Mod&, const fs::path& directory, const std::string& from) {
            return read_record(directory, from);
        });
        if (!why.empty()) notes.push_back("Board shapes: the variants of " + owner.name + " are merged in place, one at a time, because " + why);
    } catch (...) {}
    return shapes;
}

std::vector<fs::path> kept_board_shapes(const fs::path& data_root, const Mod& owner, const std::vector<Mod>& variants) noexcept {
    std::vector<fs::path> folders;
    try {
        std::string why;
        std::set<std::string> counted;
        for (auto& shape : together(data_root, owner, variants, why, [](const Mod&, const fs::path& directory, const std::string& from) { return read_record(directory, from); }))
            if (!shape.id.empty() && counted.insert(shape.id).second) folders.push_back(std::move(shape.directory));
    } catch (...) {
        folders.clear();
    }
    return folders;
}

bool settle_left_out_shapes(const Catalog& catalog, bool refused, std::vector<std::string>& notes) noexcept {
    bool any_left{};
    try {
        for (const auto& mod : catalog.excluded) {
            if (!is_board_shape_mod(mod.name)) continue;
            const auto why = mod.problems.empty() ? std::string("it could not be merged") : mod.problems.front();
            const auto record = long_path(mod.directory / record_name);
            std::string from;
            {
                std::ifstream file(record, std::ios::binary);
                if (!file || !std::getline(file, from)) continue;
            }
            if (refused) write_record(mod.directory, from, {std::string(is_refused), why, {}, {}});
            else if (std::error_code error; !fs::remove(record, error)) continue;
            any_left = true;
            notes.push_back("Board shapes: the merge left out " + mod.title + (refused ? "" : ", which is made again") + ": " + why);
        }
    } catch (...) {}
    return any_left;
}

void tidy_board_shapes(const fs::path& data_root, const std::vector<Mod>& variants) noexcept {
    try {
        std::set<fs::path> wanted;
        for (const auto& variant : variants) wanted.insert(kept_in(data_root, variant.name, made_from(data_root, variant.directory)).filename());
        std::vector<fs::path> gone;
        std::error_code error;
        for (fs::directory_iterator it(data_root / mods_folder / fs::path(board_shapes_folder), error), end; !error && it != end; it.increment(error))
            if (!wanted.contains(it->path().filename())) gone.push_back(it->path());
        for (const auto& directory : gone) fs::remove_all(long_path(directory), error);
    } catch (...) {}
}

void board_shapes_are(const Catalog& catalog) noexcept {
    try {
        std::lock_guard lock(state_mutex);
        auto& now = state();
        const auto before = std::exchange(now.chosen, {});
        now.shapes.clear();
        for (const auto& each : catalog.board_shapes)
            // (One whose mod did not make it into the merge is not in the game.)
            if (each.id.empty() || std::ranges::any_of(catalog.mods, [&](const Mod& mod) { return mod.name == board_shape_mod(each.id); })) now.shapes.push_back(each);
        const auto& requested = catalog.requested_variant;
        const auto requested_owner = ascii_lower(requested.owner);
        for (const auto& each : now.shapes) {
            const auto owner = ascii_lower(each.owner);
            if (now.chosen.contains(owner)) continue;
            const auto there = [&](const std::string& variant) {
                return std::ranges::any_of(now.shapes, [&](const BoardShape& other) { return ascii_lower(other.owner) == owner && other.variant == variant; });
            };
            if (owner == requested_owner && there(requested.variant)) {
                now.chosen.emplace(owner, requested.variant);
                now.last = owner;
                continue;
            }
            // What the player has on now stays on when other mods are applied: the saved choice can be for the next launch.
            const auto had = before.find(owner);
            const auto saved = catalog.variants_in_play.find(each.owner);
            now.chosen.emplace(owner, had != before.end() && there(had->second)                          ? had->second
                                      : saved != catalog.variants_in_play.end() && there(saved->second) ? saved->second
                                                                                                        : each.variant);
        }
        // At launch, or when the pack we were wearing is gone, use the most recent
        // surviving choice. A choice saved for later must not switch a board still here.
        const bool lost_pack = !now.last.empty() && !now.chosen.contains(now.last);
        if (lost_pack || (before.empty() && now.last.empty())) now.last = catalog.variant_last_chosen;
        if (!now.chosen.contains(now.last)) now.last.clear();
        any.store(std::ranges::any_of(now.shapes, [](const BoardShape& each) { return !each.id.empty(); }), std::memory_order_release);
        revision.fetch_add(1, std::memory_order_release);
    } catch (...) {}
}

bool board_shapes_in_game() noexcept { return any.load(std::memory_order_acquire); }

std::optional<std::string> board_shape_in_play(std::string_view mod) noexcept {
    try {
        std::lock_guard lock(state_mutex);
        const auto& chosen = state().chosen;
        if (const auto held = chosen.find(ascii_lower(mod)); held != chosen.end()) return held->second;
    } catch (...) {}
    return std::nullopt;
}

bool choose_board_shape(std::string_view mod, std::string_view variant) noexcept {
    try {
        std::lock_guard lock(state_mutex);
        auto& now = state();
        const auto owner = ascii_lower(mod);
        if (std::ranges::none_of(now.shapes, [&](const BoardShape& each) { return ascii_lower(each.owner) == owner && each.variant == variant; })) return false;
        now.chosen.insert_or_assign(owner, std::string(variant));
        now.last = owner;
        revision.fetch_add(1, std::memory_order_release);
        return true;
    } catch (...) {
        return false;
    }
}

std::string board_shape_to_wear() noexcept {
    try {
        std::lock_guard lock(state_mutex);
        const auto& now = state();
        // One board, and maybe several mods with shapes: the mod the player chose from last, else the first one that
        // has another board than the game's.
        for (const auto& each : now.shapes) {
            const auto owner = ascii_lower(each.owner);
            if (!now.last.empty() && owner != now.last) continue;
            const auto variant = now.chosen.find(owner);
            if (variant != now.chosen.end() && variant->second == each.variant && !each.id.empty()) return board_shape_item(each.id);
        }
    } catch (...) {}
    return {};
}

std::uint32_t board_shapes_revision() noexcept { return revision.load(std::memory_order_acquire); }

BoardsWith boards_with(std::string_view mod, std::string_view variant) noexcept {
    try {
        {
            std::lock_guard lock(state_mutex);
            const auto& now = state();
            const auto owner = ascii_lower(mod);
            if (const auto chosen = now.chosen.find(owner); chosen != now.chosen.end()) {
                const auto wanted = variant.empty() ? std::string_view(chosen->second) : variant;
                for (const auto& each : now.shapes)
                    if (ascii_lower(each.owner) == owner && each.variant == wanted) return {BoardsWith::Which::shape, number_of(each.id)};
                return {};
            }
        }
        // (No shapes: its variant in play is every board's, and what names none is about every board.)
        if (variant.empty() || variant_in_play(mod) == variant) return {BoardsWith::Which::every, 0};
    } catch (...) {}
    return {};
}

void board_wears(std::uintptr_t board, std::string_view item) noexcept {
    try {
        const auto shape = number_of(board_shape_of_item(item));
        std::unique_lock lock(worn_mutex);
        auto& boards = worn();
        if (!shape) boards.erase(board);
        else {
            // (A board that goes is told as well (board_shape_worn.cpp). Should one be missed now and then, they do not pile up.)
            if (boards.size() >= 1024) boards.clear();
            boards.insert_or_assign(board, shape);
        }
    } catch (...) {}
}

std::uint64_t worn_board_shape(std::uintptr_t board) noexcept {
    try {
        std::shared_lock lock(worn_mutex);
        const auto& boards = worn();
        if (const auto held = boards.find(board); held != boards.end()) return held->second;
    } catch (...) {}
    return 0;
}

} // namespace dingosdk::mods
