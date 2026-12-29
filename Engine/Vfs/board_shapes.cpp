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
#include <shared_mutex>
#include <span>
#include <system_error>
#include <utility>

namespace dingosdk::mods {
namespace {
namespace fs = std::filesystem;

constexpr std::string_view mod_prefix = "reskate-builtin-shape-";
constexpr wchar_t record_name[] = L"shape.txt";
// Goes up when what is written for a shape changes, so that the ones kept are made again.
constexpr int record_version = 2;

// What is known of a variant: a shape (and its id), plain (it changes nothing) or refused (and why).
struct Record {
    std::string state, text;
};
constexpr std::string_view is_shape = "shape", is_plain = "plain", is_refused = "refused";

// (Named by a number: the mod's own name and the game's folders under it can be too long for a path.)
fs::path kept_in(const fs::path& data_root, std::string_view variant) {
    const auto number = detail::name_hash(variant);
    return data_root / mods_folder / fs::path(board_shapes_folder) / hex_digits(std::as_bytes(std::span(&number, 1)));
}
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
std::optional<Record> read_record(const fs::path& directory, const std::string& from) {
    std::ifstream file(long_path(directory / record_name), std::ios::binary);
    std::string held;
    Record record;
    if (!file || !std::getline(file, held) || held != from || !std::getline(file, record.state)) return std::nullopt;
    std::getline(file, record.text);
    if (record.state != is_plain && (record.text.empty() || (record.state != is_shape && record.state != is_refused))) return std::nullopt;
    return record;
}
void write_record(const fs::path& directory, const std::string& from, const Record& record) {
    const auto text = from + '\n' + record.state + '\n' + one_line(record.text) + '\n';
    detail::write_file(directory / record_name, std::as_bytes(std::span(text)));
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
    std::vector<BoardShape> result;
    try {
        bool found{};
        for (const auto& variant : variants) {
            const auto directory = kept_in(data_root, variant.name);
            const auto from = made_from(data_root, variant.directory);
            auto record = read_record(directory, from);
            if (!record) {
                std::error_code error;
                fs::remove_all(long_path(directory), error);
                const auto began = std::chrono::steady_clock::now();
                try {
                    auto made = make_board_shape(data_root, variant.directory, directory);
                    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
                    if (!made.id.empty()) notes.push_back("Board shapes: made " + made.id + " of " + variant.name + " in " + std::to_string(took) + " ms");
                    for (const auto& note : made.notes) notes.push_back("Board shapes: " + variant.name + ": " + note);
                    record = Record{std::string(made.id.empty() ? is_plain : is_shape), made.id};
                } catch (const std::exception& failure) {
                    fs::remove_all(long_path(directory), error);
                    record = Record{std::string(is_refused), one_line(failure.what())};
                }
                write_record(directory, from, *record);
            }
            if (record->state == is_refused) {
                notes.push_back("Board shapes: the variants of " + owner.name + " are merged in place, one at a time, because of " +
                                variant_of(variant.name) + ": " + record->text);
                return {};
            }
            const bool changes = record->state == is_shape;
            found = found || changes;
            result.push_back({owner.name, variant_of(variant.name), changes ? record->text : std::string{}, changes ? directory : fs::path{}});
        }
        if (!found) result.clear();
    } catch (const std::exception& failure) {
        result.clear();
        try {
            notes.push_back("Board shapes: " + owner.name + "'s could not be made: " + failure.what());
        } catch (...) {}
    } catch (...) {
        result.clear();
    }
    return result;
}

bool refuse_left_out_shapes(const Catalog& catalog) noexcept {
    bool any_left{};
    try {
        for (const auto& mod : catalog.excluded) {
            if (!is_board_shape_mod(mod.name)) continue;
            std::string from;
            {
                std::ifstream file(long_path(mod.directory / record_name), std::ios::binary);
                if (!file || !std::getline(file, from)) continue;
            }
            write_record(mod.directory, from, {std::string(is_refused), mod.problems.empty() ? std::string("it could not be merged") : mod.problems.front()});
            any_left = true;
        }
    } catch (...) {}
    return any_left;
}

void tidy_board_shapes(const fs::path& data_root, const std::vector<std::string>& variants) noexcept {
    try {
        std::vector<fs::path> gone;
        std::error_code error;
        for (fs::directory_iterator it(data_root / mods_folder / fs::path(board_shapes_folder), error), end; !error && it != end; it.increment(error))
            if (std::ranges::none_of(variants, [&](const std::string& variant) { return kept_in(data_root, variant).filename() == it->path().filename(); }))
                gone.push_back(it->path());
        for (const auto& directory : gone) fs::remove_all(long_path(directory), error);
    } catch (...) {}
}

void board_shapes_are(const Catalog& catalog) noexcept {
    try {
        std::lock_guard lock(state_mutex);
        auto& now = state();
        const auto before = std::exchange(now.chosen, {});
        now.shapes.clear();
        for (const auto& each : catalog.board_shapes) {
            // (One whose mod did not make it into the merge is not in the game.)
            if (!each.id.empty() && std::ranges::none_of(catalog.mods, [&](const Mod& mod) { return mod.name == board_shape_mod(each.id); })) continue;
            now.shapes.push_back(each);
            const auto owner = ascii_lower(each.owner);
            // What the player has on now stays on when other mods are applied: the saved choice can be for the next launch.
            const auto had = before.find(owner);
            const auto saved = catalog.variants_in_play.find(each.owner);
            if (had != before.end() && had->second == each.variant) now.chosen.insert_or_assign(owner, each.variant);
            else if (saved != catalog.variants_in_play.end()) now.chosen.try_emplace(owner, saved->second);
        }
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
            // (Boards that are gone are not told: far more than a session has at once are not all there.)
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
