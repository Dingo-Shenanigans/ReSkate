#include "gui_internal.h"

#include <imgui_internal.h>

#include "mod_manager.h"
#include "Engine/Vfs/builtin_packs.h"

#include "Engine/Core/Log/logging.h"

#include <cstring>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cctype>
#include <chrono>
#include <format>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>

using Microsoft::WRL::ComPtr;

// The Mods page: its pages as tiles along the top, the open page under them, and along the
// foot the way back. MY MODS is the installed mods in load order, a row each, with the one last
// clicked in a panel beside them; GET MODS is Thunderstore (gui_mods_browse.cpp).
namespace dingosdk::launcher_gui::detail {
namespace {

// The list changed: check it for conflicts again once it has been still for a moment, so a mod
// dragged about is checked once, where it lands.
void want_conflict_check(ModsPanel& panel, double delay = 0.5) {
    panel.conflicts.due = ImGui::GetTime() + delay;
    ++panel.conflicts.asked;
}

// Takes in a finished conflict check, and starts the one asked for once it is due and none runs.
void pump_conflict_check(ModsPanel& panel) {
    auto& check = panel.conflicts;
    {
        std::lock_guard lock(panel.mutex);
        if (check.pending.ready) {
            check.pending.ready = false;
            check.rows = std::move(check.pending.rows);
            check.order = std::move(check.pending.order);
            check.checked = check.pending.asked;
            check.ready = true;
            // A mod left out for a reason of its own (it could not be merged) is out whoever wins.
            std::set<std::string, std::less<>> out;
            for (const auto& [name, problems] : panel.list.excluded)
                if (problems.empty() || !problems.front().starts_with("conflicts with ")) out.insert(name);
            check.losses = mods::conflict_losses(check.order, check.rows, out);
            check.beats.clear();
            for (const auto& [lost, loss] : check.losses) check.beats[loss.winner].push_back(lost);
        }
    }
    if (!check.running && check.worker.joinable()) check.worker.join();
    // (Not while mods are being installed or updated: it reads the files they replace.)
    if (check.due < 0 || ImGui::GetTime() < check.due || check.running || panel.root.empty() || panel.installing || panel.removal.busy) return;
    check.due = -1;
    // The worker gets its own copy of the mods: the list can change while it runs.
    auto snapshot = std::make_shared<std::vector<mods::Mod>>();
    for (const auto& entry : panel.list.entries)
        if (entry.enabled && entry.mod.provides_layout && entry.mod.outdated.empty()) snapshot->push_back(entry.mod);
    if (!check.checker) check.checker = std::make_unique<mods::ConflictChecker>(panel.root.parent_path());
    check.running = true;
    try {
        check.worker = std::thread([&panel, snapshot, asked = check.asked] {
            std::vector<const mods::Mod*> order;
            std::vector<std::string> names;
            for (const auto& mod : *snapshot) {
                order.push_back(&mod);
                names.push_back(mod.name);
            }
            // Half the cores, under normal priority: the launcher stays quick while it runs.
            auto rows = panel.conflicts.checker->check(order, std::max(1U, std::thread::hardware_concurrency() / 2), true);
            {
                std::lock_guard lock(panel.mutex);
                panel.conflicts.pending = {true, asked, std::move(rows), std::move(names)};
            }
            panel.conflicts.running = false;
        });
    } catch (const std::system_error&) {
        check.running = false;
    }
}

void save(ModsPanel& panel) {
    if (mods_list_refreshing(panel)) {
        panel.message = "Wait for the Mods folder refresh to finish before saving changes.";
        panel.message_error = true;
        return;
    }
    try {
        mods::save_mod_order(panel.root, panel.list.entries);
        // Phase 2 folder-size measurements stay valid across order/enable edits and must not be cancelled.
        want_conflict_check(panel);
        panel.list.issue.clear();
        panel.message = "Saved. Changes apply the next time Skate starts.";
        panel.message_error = false;
    } catch (const std::exception& failure) {
        panel.message = failure.what();
        panel.message_error = true;
    }
}

// The picker for a mod to install: a .zip, or a folder.
fs::path pick(HWND owner, bool folder) {
    return folder ? pick_path(owner, true, L"Choose a mod folder to install", nullptr, nullptr)
                  : pick_path(owner, false, L"Choose a mod .zip to install", L"Mod archive (*.zip)", L"*.zip");
}

std::string folded(std::string_view text);

std::string summary(const ModsPanel& panel, const mods::Mod& mod) {
    std::vector<std::string> parts;
    if (!mod.version.empty()) parts.push_back("v" + mod.version);
    if (const auto size = panel.sizes.find(mod.name); size != panel.sizes.end() && size->second)
        parts.push_back(size_text(size->second));
    if (!mod.author.empty()) parts.push_back("by " + mod.author);
    if (!mod.levels.empty()) parts.push_back(mod.levels.size() == 1 ? "1 map" : std::to_string(mod.levels.size()) + " maps");
    else if (mod.provides_layout) parts.push_back("game data");
    if (!mod.park_maps.empty()) parts.push_back(mod.park_maps.size() == 1 ? "1 park" : std::to_string(mod.park_maps.size()) + " parks");
    if (mod.provides_plugin) parts.push_back("plugin");
    if (!mods::has_content(mod)) parts.push_back("nothing to load");
    if (const auto off = panel.items_off.find(folded(mod.name)); off != panel.items_off.end())
        parts.push_back(off->second == 1 ? "1 item left out" : std::to_string(off->second) + " items left out");
    std::string text;
    for (const auto& part : parts) text += (text.empty() ? "" : "  /  ") + part;
    return text;
}

// ---------------------------------------------------------------- the pages' tiles

// The way out to Thunderstore's website, in Thunderstore's colours (its green on its dark blue),
// taller than the plain buttons beside it.
bool thunderstore_button(const Fonts& fonts, const char* label, float height) {
    const ImVec2 position = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, height);
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end(position.x + size.x, position.y + size.y);
    draw->AddRectFilled(position, end, hovered ? rgba(28, 44, 74) : rgba(19, 30, 52), S(4));
    draw->AddRect(position, end, rgba(35, 255, 176, hovered ? 1.f : 0.6f), S(4), 0, S(1.5f));
    // [ link  Thunderstore  mark ]: the link sign first, so it reads as a way out to a website,
    // the name, and Thunderstore's mark at the far end.
    const ImU32 green = rgba(35, 255, 176);
    const float pad = S(14), mark = g_icon_thunderstore.id ? height - S(20) : 0;
    {
        // A box with its top right corner open and an arrow leaving through it.
        const float box = S(13), stroke = S(1.8f);
        const ImVec2 at(position.x + pad, position.y + (height - box) * 0.5f);
        const ImVec2 outline[]{ImVec2(at.x + box * 0.45f, at.y + box * 0.15f), ImVec2(at.x, at.y + box * 0.15f),
                               ImVec2(at.x, at.y + box), ImVec2(at.x + box * 0.85f, at.y + box),
                               ImVec2(at.x + box * 0.85f, at.y + box * 0.55f)};
        draw->AddPolyline(outline, 5, green, 0, stroke);
        draw->AddLine(ImVec2(at.x + box * 0.4f, at.y + box * 0.6f), ImVec2(at.x + box, at.y), green, stroke);
        const ImVec2 head[]{ImVec2(at.x + box * 0.6f, at.y), ImVec2(at.x + box, at.y), ImVec2(at.x + box, at.y + box * 0.4f)};
        draw->AddPolyline(head, 3, green, 0, stroke);
    }
    const char* shown = std::strstr(label, "##"); // what follows only names the button
    if (!shown) shown = label + std::strlen(label);
    const auto text = fonts.body->CalcTextSizeA(fonts.body->FontSize, FLT_MAX, 0, label, shown);
    const float text_x = position.x + pad + S(13) + S(10);
    const ImVec4 clip(position.x, position.y, end.x - pad - mark - (mark ? S(8) : 0), end.y);
    draw->AddText(fonts.body, fonts.body->FontSize, ImVec2(text_x, position.y + (height - text.y) * 0.5f), green, label, shown, 0,
        &clip);
    if (mark) {
        const ImVec2 at(end.x - pad - mark, position.y + (height - mark) * 0.5f);
        draw->AddImage(g_icon_thunderstore.id, at, ImVec2(at.x + mark, at.y + mark));
    }
    return pressed;
}

// The pages, a tile each in a row after the title, and at the row's far end the way out to
// Thunderstore's website. (Installing a file or a folder is ADD MOD on MY MODS, and UPDATE ALL
// sits over the list, next to the rows it updates.)
void page_tiles(const Fonts& fonts, ModsPanel& panel, const std::vector<const thunderstore::Package*>& pending) {
    const auto installed = panel.list.entries.size();
    const auto& store = panel.store;
    const float width = S(196), gap = S(8), link = S(196);
    const ImVec2 origin = ImGui::GetCursorPos();
    const auto place = [&](int at) { ImGui::SetCursorPos(ImVec2(origin.x + static_cast<float>(at) * (width + gap), origin.y)); };

    place(0);
    if (nav_tile(fonts, width, "MY MODS", panel.tab == 0,
            pending.empty() ? std::to_string(installed) : std::to_string(pending.size()), !pending.empty(),
            pending.empty() ? std::string()
                            : pending.size() == 1 ? std::string("1 update on Thunderstore")
                                                  : std::format("{} updates on Thunderstore", pending.size())))
        panel.tab = 0;
    // A controller starts on the open page's tile.
    if (panel.tab == 0) default_focus();
    place(1);
    if (nav_tile(fonts, width, "GET MODS", panel.tab == 1,
            store.loaded ? std::to_string(store.packages.size()) : std::string("..."), false,
            store.loaded ? std::string() : std::string("Loading the Thunderstore listing")))
        panel.tab = 1;
    if (panel.tab == 1) default_focus();
    place(2);
    if (nav_tile(fonts, width, "PROFILES", panel.tab == 2,
            panel.profiles_loaded ? std::to_string(panel.profiles.list.size()) : std::string(), false, std::string()))
        panel.tab = 2;
    if (panel.tab == 2) default_focus();

    ImGui::SetCursorPos(ImVec2(std::max(origin.x + 3 * (width + gap), ImGui::GetWindowWidth() - link), origin.y + S(3)));
    if (thunderstore_button(fonts, "Thunderstore##visit", S(48)))
        open_url(utf8(thunderstore::community_page(thunderstore::community())));
}

// ---------------------------------------------------------------- MY MODS

// What MY MODS shows: a kind of mod (ModsPanel::filter: all, maps, data, plugins), and with it any of
// the states, a bit each in ModsPanel::filter_states.
enum Filter : int { filter_all, filter_on, filter_off, filter_maps, filter_data, filter_updates, filter_problems, filter_conflicts,
                    filter_plugins };
constexpr std::array<const char*, 3> order_names{"Load order", "Name", "Largest first"};
// What a row dragged by its handle carries: its place in the load order.
constexpr const char* dragged_row = "RESKATE_MOD_ROW";

// Something the page was asked to do to one mod or to all the ticked ones.
// Carried out once the list is drawn: most of it reorders or shrinks the list.
struct Request {
    enum class Kind { none, enable, disable, top, bottom, up, down, move, place, update, uninstall };
    Kind kind{Kind::none};
    std::vector<std::string> mods;       // folder names
    std::string target;                  // move: the mod they go next to
    bool above{};                        // move: above it, not below
    int position{};                      // place: where in the load order, counted from 1
};

std::string folded(std::string_view text) {
    std::string result(text);
    for (auto& letter : result) letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    return result;
}

bool update_waiting(const ModsPanel& panel, const thunderstore::Installed& installed, const std::string& name) {
    const auto* package = package_for(panel.store, name);
    return package && thunderstore::update_available(*package, installed);
}

// Left out at the last launch for a reason of its own (it could not be merged), not a conflict.
bool broken(const ModsPanel& panel, const std::string& name) {
    const auto found = panel.list.excluded.find(name);
    return found != panel.list.excluded.end() && (found->second.empty() || !found->second.front().starts_with("conflicts with "));
}

// The mod `name` loses a conflict to, so that only that one loads: as the latest check of the list
// found it, or before one is in, as the last launch did (mod_catalog.cpp). Empty when none.
std::string conflict_winner(const ModsPanel& panel, const std::string& name) {
    if (panel.conflicts.ready) {
        const auto found = panel.conflicts.losses.find(name);
        return found == panel.conflicts.losses.end() ? std::string{} : found->second.winner;
    }
    constexpr std::string_view prefix = "conflicts with ";
    const auto found = panel.list.excluded.find(name);
    if (found == panel.list.excluded.end() || found->second.empty() || !found->second.front().starts_with(prefix)) return {};
    const auto& problem = found->second.front();
    return problem.substr(prefix.size(), problem.find(':') - prefix.size());
}
// What that conflict is over, for a player: "both change menus and skater setup (52 files)".
// Empty before a check is in.
std::string conflict_reason(const ModsPanel& panel, const std::string& name) {
    const auto found = panel.conflicts.losses.find(name);
    if (!panel.conflicts.ready || found == panel.conflicts.losses.end()) return {};
    std::vector<std::string> areas;
    std::size_t files{};
    for (const auto* row : found->second.rows) {
        files += row->assets;
        for (const auto& area : row->areas)
            if (std::ranges::find(areas, area) == areas.end()) areas.push_back(area);
    }
    std::string text;
    for (std::size_t at = 0; at < areas.size(); ++at)
        text += (at == 0 ? "" : at + 1 == areas.size() ? " and " : ", ") + areas[at];
    return "both change " + (text.empty() ? std::string("the same game files") : text) +
           std::format(" ({} {})", files, files == 1 ? "file" : "files");
}
// The mods `name` wins over in the latest check: they are left out for it.
const std::vector<std::string>* conflict_beats(const ModsPanel& panel, const std::string& name) {
    const auto found = panel.conflicts.beats.find(name);
    return panel.conflicts.ready && found != panel.conflicts.beats.end() ? &found->second : nullptr;
}
// A mod's title, by its folder name.
std::string title_of(const ModsPanel& panel, const std::string& name) {
    for (const auto& entry : panel.list.entries)
        if (entry.mod.name == name) return entry.mod.title.empty() ? name : entry.mod.title;
    return name;
}
// The conflicts the player has settled in the Resolve conflicts popup: of each pair, the mod they
// chose to load, kept in Mods/.reskate-conflict-choices.txt as "loads<TAB>left out" lines. A
// conflict that comes out as chosen is not asked about again; one that comes out the other way (a
// mod moved past the other) or is new is.
constexpr wchar_t conflict_choices_file[] = L".reskate-conflict-choices.txt";

std::set<std::pair<std::string, std::string>> read_conflict_choices_from(const fs::path& root) {
    std::set<std::pair<std::string, std::string>> choices;
    std::ifstream in(root / conflict_choices_file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto tab = line.find('\t');
        if (tab != std::string::npos && tab > 0 && tab + 1 < line.size())
            choices.emplace(line.substr(0, tab), line.substr(tab + 1));
    }
    return choices;
}

void read_conflict_choices(ModsPanel& panel) {
    panel.conflict_choices = read_conflict_choices_from(panel.root);
}

void write_conflict_choices(ModsPanel& panel) {
    // Do not cancel Phase 2 folder sizes; only if Phase 1 is still outstanding, bump the epoch so
    // the refresh re-reads the updated choices instead of overwriting them.
    if (mods_list_refreshing(panel)) panel.scan_state.note_disk_change(false);
    std::ofstream out(panel.root / conflict_choices_file, std::ios::binary | std::ios::trunc);
    for (const auto& [loads, left_out] : panel.conflict_choices) out << loads << '\t' << left_out << '\n';
}

// One conflict as the latest check has it: the mod that loads, the one left out for it, and what
// they both change.
struct ConflictPair {
    std::string loads, left_out;
    const mods::MergeReport::Conflict* row{};
};
// Every conflict that leaves a mod out, the highest left-out mod first.
std::vector<ConflictPair> conflict_pairs(const ModsPanel& panel) {
    std::vector<ConflictPair> pairs;
    if (!panel.conflicts.ready) return pairs;
    for (const auto& name : panel.conflicts.order)
        if (const auto loss = panel.conflicts.losses.find(name); loss != panel.conflicts.losses.end())
            for (const auto* row : loss->second.rows) pairs.push_back({row->kept, name, row});
    return pairs;
}
bool settled(const ModsPanel& panel, const ConflictPair& pair) {
    return panel.conflict_choices.contains({pair.loads, pair.left_out});
}
// Whether a mod left out for a conflict is so because the player chose it (every conflict it loses
// is settled). Before a check is in, none is.
bool left_out_by_choice(const ModsPanel& panel, const std::string& name) {
    bool any{};
    for (const auto& pair : conflict_pairs(panel)) {
        if (pair.left_out != name) continue;
        if (!settled(panel, pair)) return false;
        any = true;
    }
    return any;
}
// What two mods both change, for a player: "Both change scripts (6 files)".
std::string pair_reason(const ConflictPair& pair) {
    std::string areas;
    for (std::size_t at = 0; at < pair.row->areas.size(); ++at)
        areas += (at == 0 ? "" : at + 1 == pair.row->areas.size() ? " and " : ", ") + pair.row->areas[at];
    return "Both change " + (areas.empty() ? std::string("the same game files") : areas) +
           std::format(" ({} {})", pair.row->assets, pair.row->assets == 1 ? "file" : "files");
}

// What a mod brings, for the list's Type column: what says most about it, and on hover all of it.
struct Kind {
    std::string label, tip;
};
Kind kind_of(const mods::Mod& mod) {
    const auto parts = mods::mod_contents(mod);
    if (parts.empty()) return {"Nothing", "Holds nothing ReSkate loads"};
    std::string all;
    for (std::size_t at = 0; at < parts.size(); ++at) {
        auto part = parts[at];
        if (at) part[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(part[0])));
        all += (at == 0 ? "" : at + 1 == parts.size() ? " and " : ", ") + part;
    }
    return {parts.size() == 1 ? parts.front() : parts.front() + " +", "Holds: " + all};
}

// The rows the list shows, as places in the load order: what the search and the
// filter leave, in the order asked for.
// An installed mod's categories, as Thunderstore lists its package ("No category" when it lists none,
// or does not list the mod at all).
constexpr const char* no_category = "No category";
std::vector<std::string> categories_of(const ModsPanel& panel, const mods::Mod& mod) {
    const auto found = panel.categories_by_folder.find(mod.name);
    if (found == panel.categories_by_folder.end() || found->second.empty()) return {no_category};
    return found->second;
}

// A mod's name as a list shows it: Thunderstore's names have underscores for spaces.
std::string shown_title(const mods::Mod& mod) {
    auto title = mod.title;
    std::replace(title.begin(), title.end(), '_', ' ');
    return title;
}

// Whether `filter` shows this mod.
bool filter_shows(const ModsPanel& panel, const thunderstore::Installed& installed, const mods::ModEntry& entry, int filter) {
    const auto& mod = entry.mod;
    switch (filter) {
    case filter_on: return entry.enabled;
    case filter_off: return !entry.enabled;
    case filter_maps: return !mod.levels.empty();
    case filter_data: return mod.levels.empty() && mod.provides_layout;
    case filter_updates: return update_waiting(panel, installed, mod.name);
    case filter_problems: return !mod.outdated.empty() || broken(panel, mod.name);
    case filter_conflicts: return mod.outdated.empty() && (!conflict_winner(panel, mod.name).empty() || conflict_beats(panel, mod.name));
    case filter_plugins: return mod.provides_plugin;
    default: return true;
    }
}

std::vector<int> visible_mods(const ModsPanel& panel, const thunderstore::Installed& installed, const thunderstore::CategoryFilter& categories) {
    const auto& entries = panel.list.entries;
    const auto query = folded(panel.search.data());
    std::vector<int> view;
    for (int index = 0; index < static_cast<int>(entries.size()); ++index) {
        const auto& entry = entries[static_cast<std::size_t>(index)];
        const auto& mod = entry.mod;
        bool keep = filter_shows(panel, installed, entry, panel.filter);
        // Every state chip pressed has to hold too.
        for (int state = 0; keep && state < 32; ++state)
            if (panel.filter_states & (1u << state)) keep = filter_shows(panel, installed, entry, state);
        if (keep && !categories.empty()) keep = thunderstore::shown_by(categories_of(panel, mod), categories);
        if (keep && !query.empty())
            keep = folded(mod.title).find(query) != std::string::npos ||
                   folded(shown_title(mod)).find(query) != std::string::npos ||
                   folded(mod.name).find(query) != std::string::npos ||
                   folded(mod.author).find(query) != std::string::npos;
        if (keep) view.push_back(index);
    }
    const auto size = [&](int index) {
        const auto found = panel.sizes.find(entries[static_cast<std::size_t>(index)].mod.name);
        return found == panel.sizes.end() ? std::uint64_t{} : found->second;
    };
    if (panel.order == 1)
        std::stable_sort(view.begin(), view.end(), [&](int a, int b) {
            return folded(entries[static_cast<std::size_t>(a)].mod.title) <
                   folded(entries[static_cast<std::size_t>(b)].mod.title);
        });
    else if (panel.order == 2)
        std::stable_sort(view.begin(), view.end(), [&](int a, int b) { return size(a) > size(b); });
    return view;
}

// Ticks or unticks the row at `position`; with `range`, every row from the last
// one ticked to it, the way Shift-click works in a file list.
void mark(ModsPanel& panel, const std::vector<int>& view, int position, bool on, bool range) {
    const auto name = [&](int at) -> const std::string& {
        return panel.list.entries[static_cast<std::size_t>(view[static_cast<std::size_t>(at)])].mod.name;
    };
    int from = position;
    if (range)
        for (int at = 0; at < static_cast<int>(view.size()); ++at)
            if (name(at) == panel.anchor) from = at;
    for (int at = std::min(from, position); at <= std::max(from, position); ++at) {
        if (on) panel.marked.insert(name(at));
        else panel.marked.erase(name(at));
    }
    panel.anchor = name(position);
}

// The mods a drag of the row at `index` moves: every ticked one when it is ticked among others,
// in their load order, else that one.
std::vector<std::string> dragged_mods(const ModsPanel& panel, int index) {
    const auto& entries = panel.list.entries;
    if (index < 0 || index >= static_cast<int>(entries.size())) return {};
    const auto& name = entries[static_cast<std::size_t>(index)].mod.name;
    if (!panel.marked.contains(name) || panel.marked.size() < 2) return {name};
    std::vector<std::string> names;
    for (const auto& entry : entries)
        if (panel.marked.contains(entry.mod.name)) names.push_back(entry.mod.name);
    return names;
}

void carry_out(ModsPanel& panel, const thunderstore::Installed& installed, const Request& request) {
    auto& entries = panel.list.entries;
    const auto asked = [&](const mods::ModEntry& entry) {
        return std::find(request.mods.begin(), request.mods.end(), entry.mod.name) != request.mods.end();
    };
    const auto count = request.mods.size();
    const auto saved = [&](const std::string& one, const std::string& many) {
        save(panel);
        if (!panel.message_error)
            panel.message = (count == 1 ? one : std::format("{} {}", count, many)) +
                            " Changes apply the next time Skate starts.";
    };
    // The open overview follows its mod through a reorder.
    const std::string open = panel.selected >= 0 && panel.selected < static_cast<int>(entries.size())
        ? entries[static_cast<std::size_t>(panel.selected)].mod.name : std::string();
    // Takes the asked mods out of the list and puts them back, in their order, at `at` (a place in
    // what is left: 0 is the top).
    const auto put = [&](auto&& at) {
        std::vector<mods::ModEntry> moving, rest;
        for (auto& entry : entries) (asked(entry) ? moving : rest).push_back(std::move(entry));
        const auto place = std::min<std::size_t>(at(rest), rest.size());
        rest.insert(rest.begin() + static_cast<std::ptrdiff_t>(place), std::make_move_iterator(moving.begin()),
                    std::make_move_iterator(moving.end()));
        entries = std::move(rest);
    };
    switch (request.kind) {
    case Request::Kind::enable:
    case Request::Kind::disable: {
        const bool on = request.kind == Request::Kind::enable;
        for (auto& entry : entries)
            if (asked(entry)) entry.enabled = on;
        saved(on ? "Mod enabled." : "Mod disabled.", on ? "mods enabled." : "mods disabled.");
        break;
    }
    case Request::Kind::top:
        std::stable_partition(entries.begin(), entries.end(), asked);
        saved("Moved to the top.", "mods moved to the top.");
        break;
    case Request::Kind::bottom:
        std::stable_partition(entries.begin(), entries.end(),
            [&](const mods::ModEntry& entry) { return !asked(entry); });
        saved("Moved to the bottom.", "mods moved to the bottom.");
        break;
    case Request::Kind::up:
    case Request::Kind::down: {
        const auto found = std::find_if(entries.begin(), entries.end(), asked);
        if (found == entries.end()) break;
        const bool up = request.kind == Request::Kind::up;
        if (up ? found == entries.begin() : found + 1 == entries.end()) break;
        std::iter_swap(found, up ? found - 1 : found + 1);
        save(panel);
        break;
    }
    case Request::Kind::move: {
        // (Dropped on one of the mods being moved: nothing to do.)
        if (std::ranges::find(request.mods, request.target) != request.mods.end()) break;
        const auto target = title_of(panel, request.target);
        put([&](const std::vector<mods::ModEntry>& rest) {
            const auto found = std::ranges::find_if(rest, [&](const mods::ModEntry& entry) { return entry.mod.name == request.target; });
            return static_cast<std::size_t>(found - rest.begin()) + (found != rest.end() && !request.above ? 1 : 0);
        });
        saved(std::format("Moved {} {} {}.", title_of(panel, request.mods.front()), request.above ? "above" : "below", target),
              std::format("mods moved {} {}.", request.above ? "above" : "below", target));
        break;
    }
    case Request::Kind::place:
        put([&](const std::vector<mods::ModEntry>&) { return static_cast<std::size_t>(std::max(request.position, 1) - 1); });
        saved(std::format("Moved to position {}.", std::max(request.position, 1)), "mods moved.");
        break;
    case Request::Kind::update: {
        std::vector<thunderstore::Package> packages;
        for (const auto& name : request.mods)
            if (update_waiting(panel, installed, name)) packages.push_back(*package_for(panel.store, name));
        start_store_install(panel, std::move(packages));
        break;
    }
    case Request::Kind::uninstall:
        panel.confirm_remove = request.mods;
        break;
    case Request::Kind::none:
        break;
    }
    if (!open.empty())
        for (std::size_t i = 0; i < entries.size(); ++i)
            if (entries[i].mod.name == open) panel.selected = static_cast<int>(i);
}

// Over the list while Thunderstore has updates, as the conflicts bar is: how many and what they
// download, each mod's old -> new version, a switch to show only those mods, and UPDATE ALL. Mods
// with an update are listed first, so it sits right above the rows it updates.
void updates_bar(const Fonts& fonts, ModsPanel& panel, const std::vector<const thunderstore::Package*>& pending) {
    if (pending.empty()) return;
    std::uint64_t download{};
    for (const auto* package : pending) download += package->latest().file_size;
    // One line: how many, how much, the first few by name (the Updates chip shows every one), and the
    // button that takes them all.
    std::string names;
    for (const auto* package : pending) names += (names.empty() ? "" : ",  ") + package->title();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, tall = S(42), button = S(150);
    const ImVec2 end(start.x + width, start.y + tall);
    const auto blue = ImGui::ColorConvertU32ToFloat4(color::blue);
    draw->AddRectFilled(start, end, ImGui::ColorConvertFloat4ToU32(ImVec4(blue.x, blue.y, blue.z, 0.08f)));
    draw->AddRectFilled(start, ImVec2(start.x + S(3), end.y), color::blue);
    auto heading = std::format("{} {}", pending.size(), pending.size() == 1 ? "UPDATE" : "UPDATES");
    const float text_y = start.y + (tall - fonts.bold->FontSize) * 0.5f;
    draw->AddText(fonts.bold, fonts.bold->FontSize, ImVec2(start.x + S(16), text_y), color::blue, heading.c_str());
    float x = start.x + S(16) + fonts.bold->CalcTextSizeA(fonts.bold->FontSize, FLT_MAX, 0, heading.c_str()).x + S(12);
    const auto rest = (download ? size_text(download) + "   " : std::string()) + names;
    const ImVec4 clip(x, start.y, end.x - button - S(24), end.y);
    draw->AddText(fonts.body, fonts.body->FontSize, ImVec2(x, start.y + (tall - fonts.body->FontSize) * 0.5f), color::muted,
                  rest.c_str(), nullptr, 0, &clip);
    ImGui::SetCursorScreenPos(ImVec2(end.x - button - S(8), start.y + (tall - S(30)) * 0.5f));
    push_primary_button();
    const bool update_all = ImGui::Button(std::format("UPDATE ALL ({})", pending.size()).c_str(), ImVec2(button, S(30)));
    pop_primary_button();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", download ? ("Downloads " + size_text(download) + " from Thunderstore").c_str()
                                         : "Downloads the new versions from Thunderstore");
    if (update_all) {
        std::vector<thunderstore::Package> packages;
        for (const auto* package : pending) packages.push_back(*package);
        start_store_install(panel, std::move(packages));
    }
    ImGui::SetCursorScreenPos(ImVec2(start.x, end.y));
    ImGui::Dummy(ImVec2(width, 0));
}

// Where a row's parts are: from its left edge on the left, and the widths of those at its right,
// which are laid out from the right edge in. A row starts with the handle and the switch; the box
// that ticks it is over the handle's place and shows only when it is wanted (installed_row).
struct Columns {
    float grip = S(12), on = S(38), icon = S(92), name = S(138);
    float more = S(28), figure = S(112), update = S(84);
};
// Where the right-hand parts of a row `width` wide start, from its left edge.
struct RightColumns {
    float more, figure;
};
RightColumns right_columns(float width) {
    const Columns c;
    RightColumns r{};
    r.more = width - S(10) - c.more;
    r.figure = r.more - S(10) - c.figure;
    return r;
}

// A row of MY MODS: flat, with a line under it, the rows making one list with the panel beside
// them. Tinted while it is ticked or is the mod the panel is about, which also gets a blue edge.
// Returns true when the row itself was clicked; the widgets drawn over it keep their clicks.
bool flat_row(const char* id, float width, float height, bool ticked, bool chosen) {
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const ImVec2 end(start.x + width, start.y + height);
    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(start, end);
    if (ticked || chosen) draw->AddRectFilled(start, end, rgba(28, 38, 52));
    if (hovered) draw->AddRectFilled(start, end, rgba(255, 255, 255, 0.035f));
    draw->AddLine(ImVec2(start.x, end.y - 0.5f), ImVec2(end.x, end.y - 0.5f), color::outline);
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImGui::ColorConvertU32ToFloat4(rgba(255, 255, 255, 0.05f)));
    const bool pressed = ImGui::Selectable(id, false, ImGuiSelectableFlags_AllowOverlap, ImVec2(width, height));
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (chosen) draw->AddRectFilled(start, ImVec2(start.x + S(3), end.y), color::blue);
    return pressed;
}

// One installed mod, a row of the list. The handle on the left drags it to another place in the
// load order and, clicked, moves it to a place typed in; the switch is whether it loads; a click
// anywhere else puts the mod in the panel beside the list, and a double click opens everything it
// says about itself. The box that ticks it for the bar above the list takes the handle's place
// while mods are ticked, and Ctrl or Shift with a click ticks as in a file list. After the name:
// what it is, who made it, and at the right how it stands (only when there is something to say)
// and one figure: the video memory it can take, or its size on disk while the list is ordered by
// that. Its version and the rest are in the panel.
void installed_row(const Fonts& fonts, ModsPanel& panel, const thunderstore::Installed& installed,
                   const std::vector<int>& view, int position, float tall, bool reorder, Request& request) {
    const int index = view[static_cast<std::size_t>(position)];
    auto& entry = panel.list.entries[static_cast<std::size_t>(index)];
    const auto& mod = entry.mod;
    ImGui::PushID(mod.name.c_str());
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool ticked = panel.marked.contains(mod.name);
    begin_row();
    const bool pressed = flat_row("##row", width, tall, ticked, panel.selected == index);
    bool menu = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    row_buttons();
    if (pressed) {
        // Ctrl and Shift pick, as they do in a file list; a plain click shows the mod in the panel.
        if (ImGui::GetIO().KeyShift) mark(panel, view, position, true, true);
        else if (ImGui::GetIO().KeyCtrl) mark(panel, view, position, !ticked, false);
        else panel.selected = index;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyCtrl) {
        panel.selected = index;
        panel.details = true;
    }
    const auto* package = package_for(panel.store, mod.name);
    const bool update = package && thunderstore::update_available(*package, installed);
    const Columns c;
    const auto r = right_columns(width);
    const float middle = start.y + tall * 0.5f;
    // Ticking: the box is there once any mod is ticked (by Ctrl or Shift and a click, Ctrl+A, or
    // a controller, which has no other way), in the handle's place.
    const bool picking = !panel.marked.empty() || ImGui::GetIO().NavVisible;
    if (picking) {
        // A box of the handle's size, drawn here: the usual one is a frame tall and ran under the switch.
        const float box = S(18);
        const ImVec2 at(start.x + c.grip - S(1), middle - box * 0.5f), corner(at.x + box, at.y + box);
        ImGui::SetCursorScreenPos(at);
        if (ImGui::InvisibleButton("##pick", ImVec2(box, box), ImGuiButtonFlags_EnableNav))
            mark(panel, view, position, !ticked, ImGui::GetIO().KeyShift);
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetTooltip("Shift-click ticks every mod in between.");
        draw->AddRectFilled(at, corner, ticked ? color::blue : rgba(255, 255, 255, hovered ? 0.16f : 0.09f), S(4));
        if (!ticked) draw->AddRect(at, corner, rgba(255, 255, 255, hovered ? 0.5f : 0.28f), S(4));
        else {
            draw->AddLine(ImVec2(at.x + box * 0.24f, at.y + box * 0.52f), ImVec2(at.x + box * 0.43f, at.y + box * 0.72f), color::ink, S(2));
            draw->AddLine(ImVec2(at.x + box * 0.43f, at.y + box * 0.72f), ImVec2(at.x + box * 0.78f, at.y + box * 0.30f), color::ink, S(2));
        }
    } else {
        // The handle: six dots, brighter while it can be grabbed. Clicked, it asks for a place.
        const ImVec2 at(start.x + c.grip, start.y);
        ImGui::SetCursorScreenPos(at);
        if (ImGui::InvisibleButton("##grip", ImVec2(S(16), tall)) && reorder) {
            panel.place = index + 1;
            ImGui::OpenPopup("##place_popup");
        }
        const bool hovered = ImGui::IsItemHovered();
        if (hovered && reorder) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (hovered && !ImGui::GetDragDropPayload())
            ImGui::SetTooltip("%s", reorder ? std::format("Number {} in the load order. Drag to move it (ticked mods move together), "
                                                          "or click to type a place.", index + 1).c_str()
                                            : std::format("Number {} in the load order. To move mods, show the list in load order.",
                                                          index + 1).c_str());
        // Dragged, the row itself follows the pointer (installed_page draws it there): no tooltip.
        if (reorder && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
            ImGui::SetDragDropPayload(dragged_row, &index, sizeof index);
            if (panel.drag_name != mod.name) {
                panel.drag_name = mod.name;
                panel.drag_grab = ImGui::GetMousePos().y - start.y;
            }
            ImGui::EndDragDropSource();
        }
        const ImU32 dots = !reorder ? rgba(255, 255, 255, 0.12f) : hovered ? color::text : color::muted;
        for (int row = -1; row <= 1; ++row)
            for (int column = 0; column < 2; ++column)
                draw->AddCircleFilled(ImVec2(at.x + S(5) + column * S(6), middle + row * S(6)), S(1.6f), dots);
        if (ImGui::BeginPopup("##place_popup")) {
            ImGui::TextUnformatted("Move to position");
            ImGui::SetNextItemWidth(S(110));
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            const bool entered = ImGui::InputInt("##position", &panel.place, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button("Move") || entered) {
                request = {Request::Kind::place, {mod.name}, {}, false,
                           std::clamp(panel.place, 1, static_cast<int>(panel.list.entries.size()))};
                ImGui::CloseCurrentPopup();
            }
            ImGui::TextDisabled("1 is the top: it wins over every mod below it.");
            ImGui::EndPopup();
        }
    }

    ImGui::SetCursorScreenPos(ImVec2(start.x + c.on, middle - S(11)));
    bool enabled = entry.enabled;
    if (toggle("##enabled", &enabled))
        request = {enabled ? Request::Kind::enable : Request::Kind::disable, {mod.name}};
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(entry.enabled ? "Enabled: loads when Skate starts" : "Disabled: stays installed, does not load");

    // The same icon the store shows, so a mod looks like itself on both pages.
    mod_icon(panel, package, ImVec2(start.x + c.icon, middle - S(15)), S(30), mod.directory);

    const auto wide = [&](ImFont* font, const std::string& text) {
        return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, text.c_str()).x;
    };
    const float body_y = middle - fonts.body->FontSize * 0.5f;
    const float pill_y = middle - (fonts.caption->FontSize + S(8)) * 0.5f;

    // Right to left: the menu, its figure, and how it stands.
    ImGui::SetCursorScreenPos(ImVec2(start.x + r.more, middle - c.more * 0.5f));
    if (more_button("##more", c.more)) menu = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("More");
    const auto right_text = [&](float column, float column_width, const std::string& text) {
        if (text.empty()) return;
        draw->AddText(fonts.body, fonts.body->FontSize,
                      ImVec2(start.x + column + column_width - wide(fonts.body, text), body_y), color::muted, text.c_str());
    };
    if (panel.order == 2) {
        // Ordered by size on disk: that is the figure to compare down the list.
        if (const auto size = panel.sizes.find(mod.name); size != panel.sizes.end() && size->second)
            right_text(r.figure, c.figure, size_text(size->second));
    } else if (const auto vram = mod_vram_text(panel, mod); !vram.empty()) {
        // What it can take of the graphics card's memory, and on hover what of it loads when.
        right_text(r.figure, c.figure, vram + " VRAM");
        if (ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(ImVec2(start.x + r.figure, start.y), ImVec2(start.x + r.figure + c.figure, start.y + tall)))
            ImGui::SetTooltip("Video memory (an estimate)\n%s", mod_vram_detail(panel, mod).c_str());
    } else if (const auto on_demand = mod_vram_on_demand_text(panel, mod); !on_demand.empty()) {
        right_text(r.figure, c.figure, on_demand);
        if (ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(ImVec2(start.x + r.figure, start.y), ImVec2(start.x + r.figure + c.figure, start.y + tall)))
            ImGui::SetTooltip("Video memory (an estimate)\n%s", mod_vram_detail(panel, mod).c_str());
    }

    // How it stands: pills, only when there is something to say, and on hover why.
    float pills = start.x + r.figure - S(6);   // the left edge of what is drawn so far
    const auto pill = [&](const std::string& label, ImU32 fill, ImU32 ink, const std::string& tip) {
        const float across = badge_width(fonts, label);
        pills -= across + S(6);
        const ImVec2 at(pills, pill_y);
        badge(draw, fonts, at, label, fill, ink);
        if (!tip.empty() && ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(ImVec2(at.x, start.y), ImVec2(at.x + across, start.y + tall)))
            ImGui::SetTooltip("%s", tip.c_str());
    };
    {
        const auto winner = conflict_winner(panel, mod.name);
        if (!mod.outdated.empty()) {
            pill("OUTDATED", color::warning, color::ink, "Made for another version of Skate (" + mod.outdated + "): it does not load.");
        } else if (!entry.enabled) {
            // (The switch says it is off; nothing more to say.)
        } else if (!winner.empty()) {
            const bool chosen = left_out_by_choice(panel, mod.name);
            const auto reason = conflict_reason(panel, mod.name);
            pill(chosen ? "LEFT OUT" : "CONFLICT", chosen ? color::tile_grey : color::warning, chosen ? color::text : color::ink,
                 (chosen ? "Left out: you chose " + title_of(panel, winner) + " to load instead."
                         : "Left out: it loses to " + title_of(panel, winner) + ", which is higher in the load order.") +
                 (reason.empty() ? std::string() : " They " + reason + ".") +
                 (chosen ? "" : " Resolve conflicts to choose which loads."));
        } else if (broken(panel, mod.name)) {
            pill("NOT LOADED", color::danger, color::ink, "The game could not merge it cleanly, so none of it is used. Open it to see why.");
        }
        if (const auto off = panel.items_off.find(folded(mod.name)); off != panel.items_off.end())
            pill(off->second == 1 ? "1 ITEM OFF" : std::format("{} ITEMS OFF", off->second), rgba(255, 255, 255, 0.09f), color::text,
                 "Items of this mod you chose to leave out. Click it and press CHOOSE ITEMS to change them.");
    }

    // The name, and under it who made it and what it is; with an update waiting, the new version
    // in blue and the UPDATE button right after the name, so the button sits with the change it
    // makes. A name too long for the row is cut short rather than running under what is at the right.
    {
        const float x = start.x + c.name, limit = pills - S(10);
        const auto title = shown_title(mod);
        const auto kind = kind_of(mod);
        const auto to = update ? "\xe2\x86\x92 v" + package->latest().number : std::string();
        const float title_y = middle - (fonts.bold->FontSize + S(4) + fonts.caption->FontSize) * 0.5f;
        const float under_y = title_y + fonts.bold->FontSize + S(4);
        float name_end = limit;
        if (update) {
            const float text = wide(fonts.bold, title) + S(10) + wide(fonts.body, to);
            const float button_x = std::min(x + text + S(12), limit - c.update);
            ImGui::SetCursorScreenPos(ImVec2(button_x, middle - S(13)));
            push_primary_button();
            if (ImGui::Button("UPDATE", ImVec2(c.update, S(26)))) request = {Request::Kind::update, {mod.name}};
            pop_primary_button();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Thunderstore has v%s", package->latest().number.c_str());
            name_end = button_x - S(12);
        }
        const ImVec4 clip(x, start.y, name_end, start.y + tall);
        draw->PushClipRect(ImVec2(clip.x, clip.y), ImVec2(clip.z, clip.w), true);
        draw->AddText(fonts.bold, fonts.bold->FontSize, ImVec2(x, title_y), entry.enabled ? color::text : color::muted, title.c_str());
        if (update)
            draw->AddText(fonts.body, fonts.body->FontSize,
                          ImVec2(x + wide(fonts.bold, title) + S(10), title_y + (fonts.bold->FontSize - fonts.body->FontSize) * 0.5f),
                          color::blue, to.c_str());
        const auto under = (mod.author.empty() ? std::string() : mod.author + "  /  ") + kind.label;
        draw->AddText(fonts.caption, fonts.caption->FontSize, ImVec2(x, under_y), color::muted, under.c_str());
        draw->PopClipRect();
        if (ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(ImVec2(x, under_y), ImVec2(std::min(x + wide(fonts.caption, under), name_end), start.y + tall)))
            ImGui::SetTooltip("%s", kind.tip.c_str());
    }
    end_row();

    if (menu) ImGui::OpenPopup("##menu");
    if (ImGui::BeginPopup("##menu")) {
        // Opened on one of several ticked mods, the menu is about all of them.
        const bool group = ticked && panel.marked.size() > 1;
        const std::vector<std::string> names = group
            ? std::vector<std::string>(panel.marked.begin(), panel.marked.end()) : std::vector<std::string>{mod.name};
        const auto ask = [&](Request::Kind kind) { request = {kind, names}; };
        if (group) {
            ImGui::TextDisabled("%s", std::format("{} mods selected", names.size()).c_str());
            ImGui::Separator();
            if (ImGui::MenuItem("Enable")) ask(Request::Kind::enable);
            if (ImGui::MenuItem("Disable")) ask(Request::Kind::disable);
        } else {
            if (ImGui::MenuItem("README")) {
                panel.selected = index;
                panel.details = true;
            }
            if (ImGui::MenuItem(entry.enabled ? "Disable" : "Enable"))
                ask(entry.enabled ? Request::Kind::disable : Request::Kind::enable);
        }
        if (std::any_of(names.begin(), names.end(),
                [&](const std::string& name) { return update_waiting(panel, installed, name); }) &&
            ImGui::MenuItem("Update")) ask(Request::Kind::update);
        ImGui::Separator();
        if (!group) {
            if (ImGui::MenuItem("Move up", nullptr, false, index > 0)) ask(Request::Kind::up);
            if (ImGui::MenuItem("Move down", nullptr, false, index + 1 < static_cast<int>(panel.list.entries.size())))
                ask(Request::Kind::down);
        }
        if (ImGui::MenuItem("Move to top")) ask(Request::Kind::top);
        if (ImGui::MenuItem("Move to bottom")) ask(Request::Kind::bottom);
        if (!group) {
            ImGui::Separator();
            if (ImGui::MenuItem("Open folder")) open_path(mod.directory);
            if (package && !package->package_url.empty() && ImGui::MenuItem("Thunderstore page"))
                open_url(package->package_url);
        }
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color::danger));
        if (ImGui::MenuItem("Uninstall")) ask(Request::Kind::uninstall);
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

// Over the list: whether conflicts wait for the player, with the button that opens the popup to
// settle them; once all are settled, a quiet line to look at them again.
void conflicts_bar(const Fonts& fonts, ModsPanel& panel) {
    const auto& check = panel.conflicts;
    const bool checking = check.running || check.asked != check.checked;
    if (!check.ready) {
        if (checking) ImGui::TextDisabled("Checking your mods for conflicts...");
        return;
    }
    const auto pairs = conflict_pairs(panel);
    if (pairs.empty()) return;
    const auto open = static_cast<std::size_t>(std::count_if(pairs.begin(), pairs.end(),
        [&](const ConflictPair& pair) { return !settled(panel, pair); }));
    if (!open) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", std::format("{} {} resolved: the mods you chose load.", pairs.size(),
                                              pairs.size() == 1 ? "conflict" : "conflicts").c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Review")) panel.resolving = true;
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(rgba(255, 190, 60, 0.07f)));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(rgba(255, 190, 60, 0.35f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, S(6));
    ImGui::BeginChild("##conflicts", ImVec2(0, 0),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    const float button = S(190);
    const float top = ImGui::GetCursorPosY();
    ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x - button - S(16));
    ImGui::PushFont(fonts.bold);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::warning), "%s",
        std::format("{} {} TO RESOLVE", open, open == 1 ? "CONFLICT" : "CONFLICTS").c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("Some of your mods change the same parts of the game in ways that can't be combined, so only one "
                        "of each pair can load. Choose which.");
    ImGui::PopTextWrapPos();
    const float bottom = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionMax().x - button, top + (bottom - top - S(34)) * 0.5f));
    push_primary_button();
    if (ImGui::Button("RESOLVE CONFLICTS", ImVec2(button, S(34)))) panel.resolving = true;
    pop_primary_button();
    ImGui::SetCursorPosY(std::max(bottom, top + S(34)));
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

// Mods that clash over the same part of the game, as the popup shows them: every mod linked to
// another by a conflict, whichever way it came out, with what they change.
struct ConflictGroup {
    std::vector<std::string> mods;
    std::vector<std::string> areas;
    bool fresh{};   // a conflict in it the player has not settled
};
std::vector<ConflictGroup> conflict_groups(const ModsPanel& panel) {
    const auto& check = panel.conflicts;
    std::map<std::string, std::string, std::less<>> parent;
    const auto root = [&](std::string name) {
        while (parent.contains(name) && parent.at(name) != name) name = parent.at(name);
        return name;
    };
    const auto enabled = [&](const std::string& name) { return std::ranges::find(check.order, name) != check.order.end(); };
    for (const auto& row : check.rows) {
        if (!enabled(row.kept) || !enabled(row.lost)) continue;
        parent.try_emplace(row.kept, row.kept);
        parent.try_emplace(row.lost, row.lost);
        if (const auto a = root(row.kept), b = root(row.lost); a != b) parent[b] = a;
    }
    std::map<std::string, ConflictGroup> groups;
    for (const auto& name : check.order)
        if (parent.contains(name)) groups[root(name)].mods.push_back(name);
    for (const auto& row : check.rows) {
        if (!parent.contains(row.kept)) continue;
        auto& group = groups[root(row.kept)];
        for (const auto& area : row.areas)
            if (std::ranges::find(group.areas, area) == group.areas.end()) group.areas.push_back(area);
    }
    for (const auto& pair : conflict_pairs(panel))
        if (!settled(panel, pair) && parent.contains(pair.left_out)) groups[root(pair.left_out)].fresh = true;
    std::vector<ConflictGroup> result;
    for (auto& [first, group] : groups) result.push_back(std::move(group));
    return result;
}

// The popup that settles them: each clash as a card with its mods, a row each in an order that
// stays put while the popup is open, saying which loads and which is left out. "Load this one"
// moves a left-out mod above the others it clashes with; only the words beside the mods change.
// What the player leaves as it is counts as chosen (Done), so the list asks again only about a
// conflict that is new or has come out the other way since.
void resolve_popup(const Fonts& fonts, ModsPanel& panel, Request& request) {
    if (panel.resolving || panel.conflicts.show_report) {
        panel.resolve_order = panel.conflicts.order;
        ImGui::OpenPopup("##resolve_conflicts");
        panel.resolving = false;
        panel.conflicts.show_report = false;
    }
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 extent(std::min(S(860), viewport->Size.x - S(80)), std::min(S(680), viewport->Size.y - S(60)));
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + (viewport->Size.x - extent.x) * 0.5f,
                                   viewport->Pos.y + (viewport->Size.y - extent.y) * 0.5f));
    ImGui::SetNextWindowSize(extent);
    if (!ImGui::BeginPopupModal("##resolve_conflicts", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
        return;
    // Where each mod stood when the popup opened: rows and cards keep that order.
    const auto place = [&](const std::string& name) {
        const auto found = std::ranges::find(panel.resolve_order, name);
        return static_cast<std::size_t>(found - panel.resolve_order.begin());
    };
    auto groups = conflict_groups(panel);
    for (auto& group : groups)
        std::ranges::sort(group.mods, [&](const std::string& a, const std::string& b) { return place(a) < place(b); });
    std::ranges::sort(groups, [&](const ConflictGroup& a, const ConflictGroup& b) { return place(a.mods.front()) < place(b.mods.front()); });
    const bool checking = panel.conflicts.running || panel.conflicts.asked != panel.conflicts.checked;

    ImGui::PushFont(fonts.heading);
    ImGui::TextUnformatted("RESOLVE CONFLICTS");
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Each card is mods that change the same part of the game in ways that can't be combined. "
                        "Pick the one you want with Load this one: it moves above the others, and they are left out. "
                        "Your choice is kept until the load order changes.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    const float footer = ImGui::GetFrameHeight() + S(24);
    ImGui::BeginChild("##resolve_list", ImVec2(0, ImGui::GetContentRegionAvail().y - footer), ImGuiChildFlags_NavFlattened);
    if (groups.empty()) {
        if (checking) {
            ImGui::TextDisabled("Checking your enabled mods for conflicts...");
        } else {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::good), "%s",
                std::format("No conflicts found across {} enabled {}.",
                    panel.conflicts.order.size(), panel.conflicts.order.size() == 1 ? "mod" : "mods").c_str());
        }
    }
    auto* draw = ImGui::GetWindowDrawList();
    const float pad = S(14), row = S(40), head = S(30);
    for (const auto& group : groups) {
        ImGui::PushID(group.mods.front().c_str());
        const auto in_group = [&](const std::string& m) {
            return std::ranges::find(group.mods, m) != group.mods.end();
        };
        std::string why_line;
        std::vector<std::string> examples;
        std::size_t total_assets{};
        for (const auto& r : panel.conflicts.rows) {
            if (!in_group(r.kept) || !in_group(r.lost)) continue;
            total_assets += r.assets;
            if (!r.why.empty()) {
                if (why_line.empty()) why_line = r.why;
                else if (why_line != r.why) why_line = "both modify the same Lua scripts and game data (EBX)";
            }
            for (const auto& ex : r.examples)
                if (examples.size() < 6 && std::ranges::find(examples, ex) == examples.end())
                    examples.push_back(ex);
        }
        const float line_h = fonts.caption->FontSize + S(4);
        const float detail_h = (why_line.empty() ? 0.0f : line_h) +
                               (examples.empty() ? 0.0f : line_h * static_cast<float>(examples.size() + (total_assets > examples.size() ? 1 : 0)) + S(4));
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const float tall = pad * 2 + head + detail_h + row * static_cast<float>(group.mods.size());
        card(draw, start, ImVec2(width, tall));
        float x = start.x + pad;
        if (group.fresh) {
            badge(draw, fonts, ImVec2(x, start.y + pad), "NEW", color::warning, color::ink);
            x += badge_width(fonts, "NEW") + S(10);
        }
        std::string areas;
        for (std::size_t at = 0; at < group.areas.size(); ++at)
            areas += (at == 0 ? "" : at + 1 == group.areas.size() ? " and " : ", ") + group.areas[at];
        const auto heading = "They clash over " + (areas.empty() ? std::string("the same game files") : areas) +
                             (group.mods.size() == 2 ? ": only one can load." : ": only mods whose changes agree can load together.");
        draw->AddText(fonts.body, fonts.body->FontSize, ImVec2(x, start.y + pad + S(1)), color::muted, heading.c_str());
        float detail_y = start.y + pad + head;
        if (!why_line.empty()) {
            const ImVec4 clip(start.x + pad, detail_y, start.x + width - pad, detail_y + line_h);
            draw->AddText(fonts.caption, fonts.caption->FontSize, ImVec2(start.x + pad, detail_y), color::warning,
                          ("Why: " + why_line).c_str(), nullptr, 0, &clip);
            detail_y += line_h;
        }
        if (!examples.empty()) {
            for (const auto& ex : examples) {
                const ImVec4 clip(start.x + pad, detail_y, start.x + width - pad, detail_y + line_h);
                draw->AddText(fonts.caption, fonts.caption->FontSize, ImVec2(start.x + pad, detail_y), color::muted,
                              ("  \xe2\x80\xa2 " + ex).c_str(), nullptr, 0, &clip);
                detail_y += line_h;
            }
            if (total_assets > examples.size()) {
                draw->AddText(fonts.caption, fonts.caption->FontSize, ImVec2(start.x + pad, detail_y), color::muted,
                              std::format("  ... and {} more", total_assets - examples.size()).c_str());
            }
        }
        for (std::size_t at = 0; at < group.mods.size(); ++at) {
            const auto& name = group.mods[at];
            ImGui::PushID(name.c_str());
            const float y = start.y + pad + head + detail_h + row * static_cast<float>(at);
            const float middle = y + row * 0.5f;
            const bool loads = !panel.conflicts.losses.contains(name);
            if (at > 0)
                draw->AddLine(ImVec2(start.x + pad, y), ImVec2(start.x + width - pad, y), color::outline);
            const char* standing = loads ? "LOADS" : "LEFT OUT";
            badge(draw, fonts, ImVec2(start.x + pad, middle - (fonts.caption->FontSize + S(8)) * 0.5f), standing,
                  loads ? color::good : color::tile_grey, loads ? color::ink : color::text);
            const float name_x = start.x + pad + badge_width(fonts, "LEFT OUT") + S(14);
            const float button = S(150);
            const ImVec4 clip(name_x, y, start.x + width - pad - button - S(12), y + row);
            draw->AddText(fonts.bold, fonts.bold->FontSize, ImVec2(name_x, middle - fonts.bold->FontSize * 0.5f),
                          loads ? color::text : color::muted, title_of(panel, name).c_str(), nullptr, 0, &clip);
            if (!loads) {
                ImGui::SetCursorScreenPos(ImVec2(start.x + width - pad - button, middle - S(15)));
                ImGui::BeginDisabled(mods_mutating(panel) || mods_list_refreshing(panel));
                if (ImGui::Button("Load this one", ImVec2(button, S(30)))) {
                    // Above the highest of the others it clashes with; settled as chosen over each.
                    std::string highest;
                    for (const auto& other : panel.conflicts.order) {
                        if (other == name) break;
                        const bool clash = std::ranges::any_of(panel.conflicts.rows, [&](const mods::MergeReport::Conflict& r) {
                            return (r.kept == other && r.lost == name) || (r.kept == name && r.lost == other); });
                        if (clash) {
                            highest = other;
                            break;
                        }
                    }
                    for (const auto& r : panel.conflicts.rows) {
                        const auto& other = r.kept == name ? r.lost : r.lost == name ? r.kept : std::string();
                        if (other.empty()) continue;
                        panel.conflict_choices.erase({other, name});
                        panel.conflict_choices.emplace(name, other);
                    }
                    write_conflict_choices(panel);
                    if (!highest.empty()) request = {Request::Kind::move, {name}, highest, true};
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", ("Move " + title_of(panel, name) + " above the mods here it clashes with, so it "
                                             "loads and they are left out").c_str());
            }
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + tall + S(10)));
        ImGui::Dummy(ImVec2(width, 0));
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - S(16) - ImGui::GetFrameHeight());
    if (checking) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Checking again...");
        ImGui::SameLine();
    }
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - S(24) - S(120));
    // Done keeps every conflict as it stands now: what the player saw and left is their choice.
    if (ImGui::Button("DONE", ImVec2(S(120), 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        // (Not a pair the player just turned round, which the list has not checked again yet.)
        for (const auto& pair : conflict_pairs(panel))
            if (!panel.conflict_choices.contains({pair.left_out, pair.loads})) panel.conflict_choices.emplace(pair.loads, pair.left_out);
        write_conflict_choices(panel);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// The ways out a skipped folder's row offers (launcher_mods::fix_skipped, replace_with_skipped, remove_skipped).
enum class SkippedWay { fix, replace, remove };

// Starts a skipped folder's Fix, Replace or Remove off the UI thread, holding a ModsScan::Exclusion
// across the disk mutation so active scans release their handles first and never stall the UI.
void settle_skipped(ModsPanel& panel, const launcher_mods::SkippedFolder& skipped, SkippedWay way) {
    auto& op = panel.skipped_op;
    if (op.busy || mods_mutating(panel) || mods_list_refreshing(panel)) return;
    if (op.worker.joinable()) op.worker.join();
    op.message.clear();
    op.error = false;
    op.mutated = false;
    op.busy = true;
    op.running = true;
    try {
        op.worker = std::thread([&panel, root = panel.root, skipped, way] {
            auto& op = panel.skipped_op;
            wait_for_conflict_check(panel);
            wait_for_vram_scan(panel);
            auto scan_exclusion = acquire_mod_scan_exclusion(panel);
            if (!scan_exclusion) {
                op.message = "Could not update the Mods folder while a scan is still busy. Try again.";
                op.error = true;
                op.running = false;
                return;
            }
            const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
            try {
                op.mutated = true;
                if (way == SkippedWay::remove) {
                    launcher_mods::remove_skipped(root, skipped.folder);
                    op.message = "Moved " + skipped.folder + " to the Recycle Bin.";
                } else if (way == SkippedWay::replace) {
                    const auto name = launcher_mods::replace_with_skipped(root, skipped);
                    op.message = "Moved the other copy of " + name + " to the Recycle Bin and " + skipped.folder + " to " + name +
                                 ". It loads the next time Skate starts.";
                } else {
                    const auto name = launcher_mods::fix_skipped(root, skipped.folder);
                    op.message = "Moved " + skipped.folder + " to " + name + ". It loads the next time Skate starts.";
                }
                logging::write(logging::Level::info, logging::Channel::launcher, op.message);
            } catch (const std::exception& failure) {
                op.message = failure.what();
                op.error = true;
            }
            if (com) CoUninitialize();
            op.running = false;
        });
    } catch (const std::system_error&) {
        op.running = false;
        op.message = "Could not update the skipped folder. Try again.";
        op.error = true;
    }
}

void collect_skipped_op(ModsPanel& panel, const launcher_app::Session& session) {
    auto& op = panel.skipped_op;
    if (!op.busy || op.running) return;
    if (op.worker.joinable()) op.worker.join();
    op.busy = false;
    panel.message = op.message;
    panel.message_error = op.error;
    if (op.mutated) request_scan(panel, session, true);
}

// Beside the list, in the same box: the mod last clicked, with what a row has no room for (what
// it says it is, its version, its size) and what is done to one mod. Its README and its items
// want the whole window, so they stay in the overview popup, opened from here. With no mod
// clicked, how to get one here.
void mod_side_panel(const Fonts& fonts, ModsPanel& panel, const thunderstore::Installed& installed, ImVec2 size,
                    bool installing, Request& request) {
    auto& entries = panel.list.entries;
    if (panel.selected >= static_cast<int>(entries.size())) panel.selected = -1;
    // The mod's items are read as it is clicked, so the panel can say how many it adds.
    if (panel.selected < 0) {
        if (!panel.items.mod.empty() && !panel.details) close_mod_items(panel);
    } else if (const auto& mod = entries[static_cast<std::size_t>(panel.selected)].mod; panel.items.mod != mod.name) {
        open_mod_items(panel, mod);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(18), S(16)));
    // A slim scrollbar, for a mod with more to say than the panel is tall.
    const float scrollbar = S(8);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, scrollbar);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, S(4));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##mod_side", size, ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    auto* draw = ImGui::GetWindowDrawList();
    // As wide as the panel less its padding and the scrollbar's place, whether the scrollbar is there
    // or not. By the room the window says it has, the panel was a little narrower with the scrollbar
    // and so a little shorter (the items' thumbnails are as tall as they are wide), which took the
    // scrollbar away again, which made it wider and taller: it shook between the two every frame.
    const float inner = size.x - S(18) * 2 - scrollbar;
    const float left = ImGui::GetCursorPosX();
    const auto divider = [&] {
        ImGui::Dummy(ImVec2(0, S(6)));
        const ImVec2 line = ImGui::GetCursorScreenPos();
        draw->AddLine(line, ImVec2(line.x + inner, line.y), color::outline);
        ImGui::Dummy(ImVec2(0, S(8)));
    };
    const auto caption = [&](const char* text) {
        ImGui::PushFont(fonts.caption);
        ImGui::TextDisabled("%s", text);
        ImGui::PopFont();
    };
    ImGui::PushTextWrapPos(left + inner);
    if (panel.selected < 0) {
        ImGui::PushFont(fonts.bold);
        ImGui::TextUnformatted("NO MOD PICKED");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, S(2)));
        ImGui::TextDisabled("%s", entries.empty() ? "Mods you install are listed on the left."
                                                 : "Click a mod for what it is, its size, its items to choose from and what "
                                                   "you can do with it. Double-click one for its README.");
    } else {
        auto& entry = entries[static_cast<std::size_t>(panel.selected)];
        const auto& mod = entry.mod;
        const auto* package = package_for(panel.store, mod.name);
        const bool update = package && thunderstore::update_available(*package, installed);
        ImGui::PushID(mod.name.c_str());

        // Its icon, with its name and under it who made it and what it is.
        const float icon = S(52);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        mod_icon(panel, package, at, icon, mod.directory);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + icon + S(14));
        ImGui::BeginGroup();
        ImGui::PushFont(fonts.bold);
        ImGui::TextUnformatted(shown_title(mod).c_str());
        ImGui::PopFont();
        caption(((mod.author.empty() ? std::string() : "by " + mod.author + "  /  ") + kind_of(mod).label).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kind_of(mod).tip.c_str());
        ImGui::EndGroup();
        ImGui::SetCursorScreenPos(ImVec2(at.x, std::max(ImGui::GetCursorScreenPos().y, at.y + icon + S(4))));
        ImGui::Dummy(ImVec2(0, S(4)));
        if (!mod.description.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(rgba(196, 201, 210)));
            ImGui::TextUnformatted(mod.description.c_str());
            ImGui::PopStyleColor();
        }
        // Why it does not load, when it does not: in a line, with the whole of it in the overview.
        {
            const auto winner = conflict_winner(panel, mod.name);
            const auto warn = [&](ImU32 ink, const std::string& text) {
                ImGui::Dummy(ImVec2(0, S(2)));
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(ink));
                ImGui::TextUnformatted(text.c_str());
                ImGui::PopStyleColor();
            };
            if (!mod.outdated.empty()) warn(color::danger, "Outdated: made for another version of Skate, so it does not load.");
            else if (!entry.enabled) warn(color::muted, "Turned off: it stays installed and does not load.");
            else if (!winner.empty()) warn(color::warning, "Left out: " + title_of(panel, winner) + " changes the same parts of the game and is higher in the load order.");
            else if (broken(panel, mod.name)) warn(color::danger, "Not loaded: the game could not merge it cleanly.");
        }
        divider();

        // What a row has no room for, side by side. (How many items it adds is on their card, below.)
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, S(3)));
        if (ImGui::BeginTable("##facts", 3, ImGuiTableFlags_SizingStretchSame, ImVec2(inner, 0))) {
            const auto fact = [&](const char* name, const std::string& value, const std::string& note = {}) {
                ImGui::TableNextColumn();
                caption(name);
                ImGui::TextUnformatted(value.c_str());
                if (!note.empty()) caption(note.c_str());
            };
            const auto vram = mod_vram_text(panel, mod);
            const auto on_demand = vram.empty() ? mod_vram_on_demand_text(panel, mod) : std::string();
            const auto detail = mod_vram_detail(panel, mod);
            fact("VIDEO MEMORY", !vram.empty() ? vram : (!on_demand.empty() ? on_demand : (panel.vram.waiting ? std::string("Reading...") : std::string("None counted"))));
            if (!detail.empty() && ImGui::IsItemHovered())
                ImGui::SetTooltip("An estimate\n%s", detail.c_str());
            const auto found = panel.sizes.find(mod.name);
            fact("ON DISK", found != panel.sizes.end() && found->second ? size_text(found->second) : std::string("-"));
            fact("VERSION", mod.version.empty() ? std::string("-") : "v" + mod.version,
                 !package ? std::string("Not listed") : update ? "v" + package->latest().number + " is out" : std::string("Up to date"));
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
        divider();

        // Its items, for a mod that adds any: how many load, the first few of them, and the way
        // to the page where they are chosen.
        if (mod_items_known(panel, mod)) {
            ImGui::PushFont(fonts.bold);
            ImGui::TextUnformatted("ITEMS");
            ImGui::PopFont();
            const auto count = mod_items_count(panel, mod);
            const auto standing = count.find(" of ") == std::string::npos ? "All " + count + " on" : count;
            ImGui::SameLine();
            ImGui::SetCursorPosX(left + inner - ImGui::CalcTextSize(standing.c_str()).x);
            ImGui::TextDisabled("%s", standing.c_str());
            ImGui::Dummy(ImVec2(0, S(2)));
            mod_items_strip(fonts, panel, mod, inner);
            ImGui::Dummy(ImVec2(0, S(2)));
            push_primary_button();
            if (ImGui::Button("CHOOSE ITEMS", ImVec2(inner, S(34)))) panel.items.tab = true;
            pop_primary_button();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Leave out the items of this mod you do not want");
            divider();
        }

        // What is done to it: buttons as wide as what they say, on as many lines as they take.
        if (update) {
            const auto coming = download_label(panel, package->full_name);
            ImGui::BeginDisabled(!coming.empty() || installing);
            push_primary_button();
            if (ImGui::Button(coming.empty() ? ("UPDATE TO v" + package->latest().number).c_str() : coming.c_str(), ImVec2(inner, 0)))
                request = {Request::Kind::update, {mod.name}};
            pop_primary_button();
            ImGui::EndDisabled();
        }
        // In one row, each as wide as the others: what opens something of the mod's.
        {
            const bool listed = package && !package->package_url.empty();
            const float gap = S(8), each = (inner - gap * (listed ? 2.0f : 1.0f)) / (listed ? 3.0f : 2.0f), tall = S(32);
            if (ImGui::Button("README", ImVec2(each, tall))) panel.details = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Everything the mod says about itself");
            ImGui::SameLine(0, gap);
            if (ImGui::Button("Folder", ImVec2(each, tall))) open_path(mod.directory);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open Mods\\%s", mod.name.c_str());
            if (listed) {
                ImGui::SameLine(0, gap);
                if (ImGui::Button("Store page", ImVec2(each, tall))) open_url(package->package_url);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Its page on Thunderstore");
            }
        }
        // Apart from them, at the panel's foot while there is room: taking the mod away, edged in red.
        {
            const float tall = S(32);
            // (By the panel's height alone, not by whether it scrolls: that would change with where this puts the button.)
            ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY() + S(6), ImGui::GetWindowHeight() - S(16) - tall - S(2)));
            ImGui::BeginDisabled(installing);
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color::danger));
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(rgba(255, 92, 92, 0.07f)));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::ColorConvertU32ToFloat4(rgba(255, 92, 92, 0.18f)));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::ColorConvertU32ToFloat4(rgba(255, 92, 92, 0.28f)));
            ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(rgba(255, 92, 92, 0.55f)));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            if (ImGui::Button("Uninstall", ImVec2(inner, tall))) request = {Request::Kind::uninstall, {mod.name}};
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(5);
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

// The whole list added up, for the page's foot: how many mods load, the video memory they can
// take (each as its row says it) and what they all take on disk.
std::string mods_totals(const ModsPanel& panel) {
    const auto& entries = panel.list.entries;
    if (entries.empty()) return {};
    const auto on = std::count_if(entries.begin(), entries.end(), [](const mods::ModEntry& entry) { return entry.enabled; });
    std::uint64_t disk{}, video{};
    for (const auto& entry : entries) {
        if (const auto found = panel.sizes.find(entry.mod.name); found != panel.sizes.end()) disk += found->second;
        if (const auto* vram = mod_vram(panel, entry.mod.name); vram && entry.enabled) video += vram->level + vram->always;
    }
    auto text = std::format("{} of {} on", on, entries.size());
    if (video) text += "        " + size_text(video) + " video memory";
    else if (panel.vram.waiting) text += "        reading video memory...";
    if (disk) text += "        " + size_text(disk) + " on disk";
    return text;
}

void installed_page(Launcher& launcher, const Fonts& fonts, ModsPanel& panel, HWND window, const thunderstore::Installed& installed,
                    const std::vector<const thunderstore::Package*>& pending, float height, bool installing) {
    auto& entries = panel.list.entries;
    // The picked mod's items to choose from, while that is open, take the page (gui_mods_items.cpp).
    if (panel.items.tab) {
        if (panel.selected >= 0 && panel.selected < static_cast<int>(entries.size()) &&
            panel.items.mod == entries[static_cast<std::size_t>(panel.selected)].mod.name) {
            const auto& mod = entries[static_cast<std::size_t>(panel.selected)].mod;
            mod_items_page(fonts, panel, package_for(panel.store, mod.name), mod, height);
            return;
        }
        panel.items.tab = false;
    }
    const float top = ImGui::GetCursorPosY();
    // ------------------------------------------------ search, category, order, the rest in a menu, add
    const float combo = S(170), more = ImGui::GetFrameHeight(), add = S(110), gap = S(10);
    ImGui::SetNextItemWidth(std::max(S(140), ImGui::GetContentRegionAvail().x - (combo + gap) * 2 - more - gap - add - gap));
    // Ctrl+F jumps to the search, as it does in a browser.
    if (!installing && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        ImGui::SetKeyboardFocusHere();
    ImGui::InputTextWithHint("##installed_search", "Search your mods  (Ctrl+F)", panel.search.data(), panel.search.size());
    ImGui::SameLine(0, gap);
    const auto choice = [&](const char* id, const auto& names, int& value) {
        const int last = static_cast<int>(names.size()) - 1;
        ImGui::SetNextItemWidth(combo);
        if (ImGui::BeginCombo(id, names[static_cast<std::size_t>(std::clamp(value, 0, last))])) {
            for (int i = 0; i <= last; ++i)
                if (ImGui::Selectable(names[static_cast<std::size_t>(i)], value == i)) value = i;
            ImGui::EndCombo();
        }
    };
    {
        std::vector<std::pair<std::string, int>> categories;
        for (const auto& entry : entries)
            for (const auto& category : categories_of(panel, entry.mod)) ++category_count(categories, category);
        auto& settings = launcher.settings();
        if (category_menu("##installed_category", settings.installed_categories_only, settings.installed_categories_hidden, std::move(categories), combo))
            launcher.save();
    }
    ImGui::SameLine(0, gap);
    choice("##installed_order", order_names, panel.order);
    ImGui::SameLine(0, gap);
    // What is seldom wanted, behind three dots: the list checks itself for conflicts after every
    // change, and reads the folder again each time the page opens.
    if (more_button("##list_more", more)) ImGui::OpenPopup("##list_menu");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Check conflicts, refresh");
    if (ImGui::BeginPopup("##list_menu")) {
        const bool checking = panel.conflicts.running || panel.conflicts.asked != panel.conflicts.checked;
        if (ImGui::MenuItem(checking ? "Checking for conflicts..." : "Check conflicts", nullptr, false, !checking)) {
            panel.conflicts.show_report = true;
            want_conflict_check(panel, 0);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Checks your enabled mods, in this order, for mods that change the same parts of the game. "
                              "The list checks itself after every change too.");
        if (ImGui::MenuItem("Refresh")) refresh_mods(launcher, panel);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reads the Mods folder and the Thunderstore listing again");
        ImGui::Separator();
        ImGui::TextDisabled("Ctrl-click or Shift-click mods to select several.");
        ImGui::TextDisabled("Ctrl+A selects all. Double-click a mod for its README.");
        ImGui::EndPopup();
    }
    // A mod from a file or a folder (one from Thunderstore is GET MODS), and the folder they are all in.
    ImGui::SameLine(0, gap);
    push_primary_button();
    if (ImGui::Button("+  ADD MOD", ImVec2(add, 0))) ImGui::OpenPopup("##add_mod");
    pop_primary_button();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Install a mod from a .zip or a folder. A .zip dropped on the window installs too.");
    if (ImGui::BeginPopup("##add_mod")) {
        if (ImGui::MenuItem("Install a .zip..."))
            if (const auto path = pick(window, false); !path.empty()) start_install(panel, path, false);
        if (ImGui::MenuItem("Install a folder..."))
            if (const auto path = pick(window, true); !path.empty()) start_install(panel, path, false);
        ImGui::Separator();
        if (ImGui::MenuItem("Open the Mods folder")) open_path(panel.root);
        ImGui::EndPopup();
    }

    // ------------------------------------------------ what to show: the kind of mod, one at a time, and how they stand
    {
        const auto count_of = [&](int filter) {
            return static_cast<int>(std::count_if(entries.begin(), entries.end(),
                [&](const mods::ModEntry& entry) { return filter_shows(panel, installed, entry, filter); }));
        };
        // The kinds, joined into one control: one of them shows at a time. A kind no mod is of is
        // not offered, unless it is the one showing.
        struct Kind { int filter; const char* label; };
        const std::array kinds{Kind{filter_all, "All"}, Kind{filter_data, "Game data"}, Kind{filter_maps, "Maps"},
                               Kind{filter_plugins, "Plugins"}};
        struct Segment { int filter; const char* label; std::string count; };
        std::vector<Segment> segments;
        for (const auto& kind : kinds) {
            const int count = count_of(kind.filter);
            if (kind.filter != filter_all && !count && panel.filter != kind.filter) continue;
            segments.push_back({kind.filter, kind.label, std::to_string(count)});
        }
        for (std::size_t at = 0; at < segments.size(); ++at) {
            const auto& part = segments[at];
            if (segment(fonts, std::format("##kind{}", part.filter).c_str(), part.label, part.count, panel.filter == part.filter,
                        segment_place(at, segments.size())))
                panel.filter = part.filter;
        }
        // How they stand, a chip each: pressed together they narrow the kind shown to the mods that
        // are all of them. One with nothing in it is not offered, unless it is pressed.
        struct Chip { int filter; const char* label; const char* tip; ImU32 tint; };
        const std::array chips{Chip{filter_on, "Turned on", "Loaded when Skate starts", 0},
            Chip{filter_off, "Turned off", "Installed, and not loaded", 0},
            Chip{filter_updates, "Update ready", "Thunderstore has a newer version", color::blue},
            Chip{filter_problems, "Problems", "Outdated, or could not be merged: not loaded", color::danger},
            Chip{filter_conflicts, "Conflicts", "Changes the same parts of the game as another enabled mod", color::warning}};
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, S(13));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(12), S(4)));
        bool first = true;
        for (const auto& chip : chips) {
            const int count = count_of(chip.filter);
            const unsigned bit = 1u << chip.filter;
            const bool pressed = (panel.filter_states & bit) != 0;
            if (!count && !pressed) continue;
            ImGui::SameLine(0, first ? S(14) : S(6));
            first = false;
            if (pressed) push_primary_button();
            else if (chip.tint) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(chip.tint));
            if (ImGui::Button(std::format("{}  {}###chip{}", chip.label, count, chip.filter).c_str())) {
                panel.filter_states ^= bit;
                // On and off together would show nothing: pressing one lets the other go.
                if (chip.filter == filter_on) panel.filter_states &= ~(1u << filter_off);
                if (chip.filter == filter_off) panel.filter_states &= ~(1u << filter_on);
            }
            if (pressed) pop_primary_button();
            else if (chip.tint) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", chip.tip);
        }
        ImGui::PopStyleVar(2);
        if (first) ImGui::NewLine();   // no chip after the kinds: their line ends here
        // What the category menu is set to, where it can be seen with the menu shut.
        auto& settings = launcher.settings();
        if (category_chips(settings.installed_categories_only, settings.installed_categories_hidden)) launcher.save();
    }

    const auto view = visible_mods(panel, installed, {launcher.settings().installed_categories_only, launcher.settings().installed_categories_hidden});
    const bool edit_locked = installing || mods_mutating(panel) || mods_list_refreshing(panel);
    // Dragging, and typing a place, move a mod among the others in the load order: the order the
    // list must be shown in for where it lands to be what it looks like.
    const bool reorder = panel.order == 0 && !edit_locked;
    const auto shown = [&](int at) -> const std::string& {
        return entries[static_cast<std::size_t>(view[static_cast<std::size_t>(at)])].mod.name;
    };
    Request request;

    // ------------------------------------------------ the conflicts, and the way to settle them
    conflicts_bar(fonts, panel);

    // ------------------------------------------------ the updates waiting on Thunderstore
    if (!pending.empty()) {
        ImGui::Spacing();
        updates_bar(fonts, panel, pending);
    }

    // ------------------------------------------------ the ticked mods, and what to do with them
    // (Nothing is ticked until Ctrl or Shift and a click, or Ctrl+A, ticks: no bar, and no boxes.)
    ImGui::BeginDisabled(edit_locked);
    if (!panel.marked.empty()) {
        ImGui::Spacing();
        bool all = !view.empty();
        for (int at = 0; at < static_cast<int>(view.size()) && all; ++at) all = panel.marked.contains(shown(at));
        if (ImGui::Checkbox("##all", &all))
            for (int at = 0; at < static_cast<int>(view.size()); ++at) {
                if (all) panel.marked.insert(shown(at));
                else panel.marked.erase(shown(at));
            }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(view.size() == entries.size() ? "Tick every mod" : "Tick every mod shown");
        ImGui::SameLine(0, S(10));
        ImGui::AlignTextToFramePadding();
    }
    const auto total = [&](auto&& counted) {
        std::uint64_t bytes{};
        for (const auto& [name, size] : panel.sizes)
            if (counted(name)) bytes += size;
        return bytes;
    };
    if (!panel.marked.empty()) {
        const std::vector<std::string> names(panel.marked.begin(), panel.marked.end());
        auto line = std::format("{} selected", names.size());
        if (const auto bytes = total([&](const std::string& name) { return panel.marked.contains(name); }))
            line += "  /  " + size_text(bytes);
        ImGui::TextUnformatted(line.c_str());
        const auto waiting = std::count_if(names.begin(), names.end(),
            [&](const std::string& name) { return update_waiting(panel, installed, name); });
        const auto update_label = std::format("UPDATE {}", waiting);
        struct Action { const char* label; float width; Request::Kind kind; };
        const std::array actions{Action{"Enable", S(84), Request::Kind::enable},
            Action{"Disable", S(84), Request::Kind::disable}, Action{"Move to top", S(112), Request::Kind::top},
            Action{"Move to bottom", S(132), Request::Kind::bottom},
            Action{update_label.c_str(), S(104), Request::Kind::update},
            Action{"Uninstall", S(96), Request::Kind::uninstall}};
        const float action_gap = S(8), clear = S(70);
        float across = clear;
        for (const auto& action : actions)
            if (action.kind != Request::Kind::update || waiting) across += action.width + action_gap;
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - across));
        for (const auto& action : actions) {
            if (action.kind == Request::Kind::update && !waiting) continue;
            const bool primary = action.kind == Request::Kind::update, danger = action.kind == Request::Kind::uninstall;
            if (primary) push_primary_button();
            if (danger) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color::danger));
            if (ImGui::Button(action.label, ImVec2(action.width, 0))) request = {action.kind, names};
            if (danger) ImGui::PopStyleColor();
            if (primary) pop_primary_button();
            ImGui::SameLine(0, action_gap);
        }
        if (ImGui::Button("Clear", ImVec2(clear, 0))) panel.marked.clear();
    }
    ImGui::EndDisabled();

    // ------------------------------------------------ what else the player should know
    ImGui::PushTextWrapPos(0);
    if (launcher.game())
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::warning),
            "Skate is running: restart it to apply changes.");
    if (!panel.list.issue.empty())
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::danger),
            "mods.json could not be read (%s), so the game loads no mods. Any change here rewrites it.",
            panel.list.issue.c_str());
    std::vector<std::string> dropped;
    for (const auto& entry : entries)
        if (entry.enabled && entry.mod.outdated.empty() && broken(panel, entry.mod.name)) dropped.push_back(entry.mod.title);
    if (!dropped.empty()) {
        std::string names;
        for (const auto& title : dropped) names += (names.empty() ? "" : ", ") + title;
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::danger),
            dropped.size() == 1 ? "%s did not load: the game could not merge it cleanly, so none of its content is "
                                  "used. Open it to see what went wrong."
                                : "%s did not load: the game could not merge them cleanly, so none of their content "
                                  "is used. Open one to see what went wrong.", names.c_str());
    }
    if (!panel.list.missing.empty()) {
        std::string missing;
        for (const auto& name : panel.list.missing) missing += (missing.empty() ? "" : ", ") + name;
        ImGui::TextDisabled("mods.json also lists folders that are not installed: %s", missing.c_str());
    }
    // Folders the game passes by without a word (launcher_mods::skipped_folders): a name it does not
    // take, or a mod unpacked into a folder of its own. Each has its way out beside it: Fix moves the
    // mod to where it loads, a second copy of an installed mod can go to the Recycle Bin, and one
    // with a newer version than the installed copy can take its place.
    std::optional<std::pair<launcher_mods::SkippedFolder, SkippedWay>> skipped_action;
    for (const auto& skipped : panel.skipped) {
        ImGui::PushID(skipped.folder.c_str());
        const auto button = [&](const char* label, SkippedWay way, const std::string& tooltip) {
            ImGui::BeginDisabled(edit_locked);
            if (ImGui::SmallButton(label)) skipped_action.emplace(skipped, way);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tooltip.c_str());
            ImGui::SameLine();
        };
        if (skipped.newer)
            button("Replace", SkippedWay::replace, "Moves the installed " + skipped.name + " (" + skipped.installed_version +
                   ") to the Recycle Bin, where it can be restored, and puts this one (" + skipped.version + ") in its place.");
        if (skipped.copy)
            button("Remove", SkippedWay::remove, "Moves " + skipped.folder + " to the Recycle Bin, where it can be restored.");
        else
            button("Fix", SkippedWay::fix, "Moves it to Mods\\" + skipped.name + ", where the game loads it.");
        auto line = skipped.folder + " does not load: " + skipped.reason;
        if (skipped.copy) {
            line += ". It looks like a second copy of " + skipped.name + ", which is in the Mods folder already";
            if (skipped.newer) line += ", and newer: " + skipped.version + " here, " + skipped.installed_version + " installed";
            else if (!skipped.version.empty() && !skipped.installed_version.empty())
                line += " (" + skipped.version + " here, " + skipped.installed_version + " installed)";
        }
        line += ".";
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::warning), "%s", line.c_str());
        ImGui::PopID();
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    // ------------------------------------------------ the list
    const float body = std::max(S(120), height - (ImGui::GetCursorPosY() - top));
    // One box: the list, and beside it, past a line, the panel about the mod last clicked (mod_side_panel).
    const float across = ImGui::GetContentRegionAvail().x, side = std::clamp(across * 0.32f, S(300), S(390));
    {
        auto* behind = ImGui::GetWindowDrawList();
        const ImVec2 box = ImGui::GetCursorScreenPos(), end(box.x + across, box.y + body);
        const float split = end.x - side;
        behind->AddRectFilled(box, end, color::tile, S(6));
        behind->AddRectFilled(ImVec2(split, box.y), end, rgba(31, 31, 34), S(6), ImDrawFlags_RoundCornersRight);
        behind->AddRect(box, end, color::outline, S(6));
        behind->AddLine(ImVec2(split, box.y), ImVec2(split, end.y), color::outline);
    }
    ImGui::BeginChild("##mod_list", ImVec2(across - side, body), ImGuiChildFlags_NavFlattened);
    const auto note = [](const char* first, const char* second = nullptr) {
        ImGui::Spacing();
        ImGui::Indent(S(14));
        ImGui::TextDisabled("%s", first);
        if (second) ImGui::TextDisabled("%s", second);
        ImGui::Unindent(S(14));
    };
    if (entries.empty()) {
        if (panel.scan_state.scan_pending && !panel.scanned)
            note("Reading your Mods folder...");
        else
            note(panel.list.present ? "No mods installed yet." : "No Mods folder yet.",
                 "Use GET MODS to browse Thunderstore, or drop a mod .zip on the window.");
    } else if (view.empty()) note("No mods match.");
    const float row = S(56);   // no gap between rows: a line under each
    const ImVec2 origin = ImGui::GetCursorPos();
    const ImVec2 origin_screen = ImGui::GetCursorScreenPos();
    // A row dragged by its handle: the mods it moves, lifted out of the list and following the
    // pointer, and where among the rest they would land (slot).
    const auto* carried = ImGui::GetDragDropPayload();
    const bool dragging = reorder && carried && carried->IsDataType(dragged_row) && !panel.drag_name.empty();
    if (!dragging) panel.drag_name.clear();
    std::vector<std::string> moving;
    if (dragging) moving = dragged_mods(panel, *static_cast<const int*>(carried->Data));
    const auto lifted = [&](int index) {
        return std::ranges::find(moving, entries[static_cast<std::size_t>(index)].mod.name) != moving.end();
    };
    std::vector<int> rest, raised;
    for (const int index : view) (dragging && lifted(index) ? raised : rest).push_back(index);
    const float held = ImGui::GetMousePos().y - origin_screen.y - panel.drag_grab;   // the dragged row's top
    const auto slot = static_cast<std::size_t>(std::clamp(static_cast<int>(std::floor(held / row + 0.5f)), 0,
                                                          static_cast<int>(rest.size())));
    // Where each row goes: in view order, or with a drag on, the rest with a gap at the slot.
    std::vector<std::pair<int, float>> places;   // (index, height)
    if (!dragging || raised.empty()) {
        for (std::size_t at = 0; at < view.size(); ++at) places.emplace_back(view[at], static_cast<float>(at) * row);
    } else {
        for (std::size_t at = 0; at < rest.size(); ++at)
            places.emplace_back(rest[at], static_cast<float>(at < slot ? at : at + raised.size()) * row);
    }
    // Eased toward it: a row moved slides there. One never drawn before starts where it goes.
    const float ease = std::min(1.0f, ImGui::GetIO().DeltaTime * 16.0f);
    const auto eased = [&](const std::string& name, float target, bool follow) {
        auto [at, fresh] = panel.row_y.try_emplace(name, target);
        float& y = at->second;
        if (follow || fresh || std::abs(target - y) < 0.5f) y = target;
        else y += (target - y) * ease;
        return y;
    };
    std::map<int, int> position_of;   // place in the view, for ticking a run of rows
    for (std::size_t at = 0; at < view.size(); ++at) position_of[view[at]] = static_cast<int>(at);
    const float scroll = ImGui::GetScrollY(), seen = ImGui::GetWindowHeight();
    ImGui::BeginDisabled(edit_locked);
    for (const auto& [index, target] : places) {
        const float y = eased(entries[static_cast<std::size_t>(index)].mod.name, target, false);
        // Only the rows in sight, and one past each edge (a controller moving off the last one needs the next).
        if (y + 2 * row < scroll || y > scroll + seen + row) continue;
        ImGui::SetCursorPos(ImVec2(origin.x, origin.y + y));
        installed_row(fonts, panel, installed, view, position_of[index], row, reorder, request);
    }
    // The dragged rows last, over the rest, where the pointer holds them, edged in blue.
    for (std::size_t at = 0; dragging && at < raised.size(); ++at) {
        const int index = raised[at];
        const float y = eased(entries[static_cast<std::size_t>(index)].mod.name, held + static_cast<float>(at) * row, true);
        ImGui::SetCursorPos(ImVec2(origin.x, origin.y + y));
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(ImVec2(start.x + S(4), start.y + S(6)), ImVec2(start.x + width + S(4), start.y + row + S(6)),
                            rgba(0, 0, 0, 0.35f), S(6));
        draw->AddRectFilled(start, ImVec2(start.x + width, start.y + row), rgba(36, 36, 40), S(6));   // lifted: over the rows under it
        installed_row(fonts, panel, installed, view, position_of[index], row, reorder, request);
        draw->AddRect(start, ImVec2(start.x + width, start.y + row), color::blue, S(6), 0, S(2));
    }
    // So the list scrolls over every row and no further.
    ImGui::SetCursorPos(ImVec2(origin.x, origin.y + static_cast<float>(view.size()) * row));
    ImGui::Dummy(ImVec2(1, 0));
    ImGui::EndDisabled();
    // Dropped anywhere on the list: the dragged mods go where the gap is, above the row after it
    // (or below the last).
    if (dragging && !rest.empty()) {
        const ImRect area(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth(),
                                                        ImGui::GetWindowPos().y + ImGui::GetWindowHeight()));
        if (ImGui::BeginDragDropTargetCustom(area, ImGui::GetID("##drop"))) {
            if (const auto* delivered = ImGui::AcceptDragDropPayload(dragged_row,
                    ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
                delivered && delivered->IsDelivery()) {
                const bool last = slot >= rest.size();
                request = {Request::Kind::move, moving, entries[static_cast<std::size_t>(last ? rest.back() : rest[slot])].mod.name, !last};
            }
            ImGui::EndDragDropTarget();
        }
    }
    // While a row is dragged near the list's top or bottom edge, the list scrolls that way.
    if (const auto* payload = ImGui::GetDragDropPayload(); payload && payload->IsDataType(dragged_row)) {
        const float mouse = ImGui::GetMousePos().y, edge = S(56);
        const float top_edge = ImGui::GetWindowPos().y, bottom_edge = top_edge + ImGui::GetWindowHeight();
        const float speed = S(900) * ImGui::GetIO().DeltaTime;
        if (mouse < top_edge + edge) ImGui::SetScrollY(ImGui::GetScrollY() - speed * (top_edge + edge - mouse) / edge);
        else if (mouse > bottom_edge - edge) ImGui::SetScrollY(ImGui::GetScrollY() + speed * (mouse - (bottom_edge - edge)) / edge);
    }
    keep_focus_in_list();
    ImGui::EndChild();
    ImGui::SameLine(0, 0);
    mod_side_panel(fonts, panel, installed, ImVec2(side, body), edit_locked, request);

    // Ctrl+A and Delete, as in a file list, while nothing is being typed.
    if (!edit_locked && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
            for (int at = 0; at < static_cast<int>(view.size()); ++at) panel.marked.insert(shown(at));
        if (!panel.marked.empty() && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            request = {Request::Kind::uninstall, std::vector<std::string>(panel.marked.begin(), panel.marked.end())};
    }
    resolve_popup(fonts, panel, request);
    if (request.kind != Request::Kind::none) carry_out(panel, installed, request);
    if (skipped_action) settle_skipped(panel, skipped_action->first, skipped_action->second);
}

// Everything an installed mod says about itself, in a popup over the page: its README, which wants
// more room than the panel beside the list has, with its facts beside it. Opened from that panel,
// or by a double click on a row (ModsPanel::details); the mod stays picked when it closes. (Its
// items to choose from have a page of their own: mod_items_page.)
void mod_overview(const Fonts& fonts, ModsPanel& panel, const thunderstore::Installed& installed, ImVec2 size,
                  bool installing) {
    if (panel.selected < 0 || panel.selected >= static_cast<int>(panel.list.entries.size())) {
        panel.selected = -1;
        panel.details = false;
        return;
    }
    if (!panel.details) return;
    auto& entry = panel.list.entries[static_cast<std::size_t>(panel.selected)];
    const auto& mod = entry.mod;
    const auto* package = package_for(panel.store, mod.name);
    const bool update = package && thunderstore::update_available(*package, installed);

    if (!panel.overview) {
        ImGui::OpenPopup("##mod_overview");
        panel.overview = true;
        if (panel.items.mod != mod.name) open_mod_items(panel, mod);
    }
    const ImVec2 extent(std::min(S(1080), size.x - S(80)), std::min(S(740), size.y - S(60)));
    ImGui::SetNextWindowPos(ImVec2((size.x - extent.x) * 0.5f, (size.y - extent.y) * 0.5f));
    ImGui::SetNextWindowSize(extent);
    if (!ImGui::BeginPopupModal("##mod_overview", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        panel.overview = false;        // dismissed with Escape
        panel.details = false;
        return;
    }
    const auto close = [&] {
        panel.overview = false;
        panel.details = false;
        ImGui::CloseCurrentPopup();
    };
    // The icon (the package's when the mod is on Thunderstore, else its own icon.png), with the name,
    // a line of what it is and its description beside it.
    const float icon = S(104), header_top = ImGui::GetCursorPosY();
    mod_icon(panel, package, ImGui::GetCursorScreenPos(), icon, mod.directory);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + icon + S(20));
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0);
    ImGui::PushFont(fonts.heading);
    ImGui::TextUnformatted(shown_title(mod).c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("%s", summary(panel, mod).c_str());
    if (!mod.description.empty()) {
        ImGui::Dummy(ImVec2(0, S(4)));
        ImGui::TextUnformatted(mod.description.c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), header_top + icon) + S(14));
    if (update) {
        const auto coming = download_label(panel, package->full_name);
        ImGui::BeginDisabled(!coming.empty());
        push_primary_button();
        if (ImGui::Button(coming.empty() ? ("UPDATE TO v" + package->latest().number).c_str() : coming.c_str(), ImVec2(0, S(34)))) {
            start_store_install(panel, {*package});
            close();
        }
        pop_primary_button();
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    if (ImGui::Button("Open folder", ImVec2(0, S(34)))) open_path(mod.directory);
    if (package && !package->package_url.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Thunderstore page", ImVec2(0, S(34)))) open_url(package->package_url);
    }
    ImGui::SameLine();
    const bool edit_locked = installing || mods_mutating(panel) || mods_list_refreshing(panel);
    ImGui::BeginDisabled(edit_locked);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color::danger));
    // The confirmation is its own modal, so this one has to go first.
    if (ImGui::Button("Uninstall", ImVec2(0, S(34)))) {
        const auto name = mod.name;
        close();
        panel.confirm_remove = {name};
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::Spacing();

    ImGui::Dummy(ImVec2(0, S(6)));
    const auto columns = overview_columns(extent.y);
    {
        ImGui::BeginChild("##mod_overview_body", ImVec2(columns.readme, columns.height), ImGuiChildFlags_NavFlattened);
        ImGui::PushTextWrapPos(0);
        if (!mod.outdated.empty())
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::danger),
                "Outdated: this mod does not load. It was made for another version of Skate (%s). Get an updated "
                "version, or rebuild it with the latest ReSkate Studio.", mod.outdated.c_str());
        if (const auto other = conflict_winner(panel, mod.name); !other.empty() && mod.outdated.empty()) {
            const auto winner = title_of(panel, other);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::warning),
                "Not loaded: this mod changes the same parts of the game as %s, which is higher in the load order, in a "
                "way the two cannot share, so only %s loads. To use this mod instead, move it above %s, or switch one "
                "of them off.", winner.c_str(), winner.c_str(), winner.c_str());
            if (const auto reason = conflict_reason(panel, mod.name); !reason.empty())
                ImGui::TextDisabled("%s", ("They " + reason + ".").c_str());
            else if (const auto found = panel.list.excluded.find(mod.name); found != panel.list.excluded.end() && !found->second.empty())
                ImGui::TextDisabled("%s", found->second.front().c_str());
        } else if (const auto* beats = conflict_beats(panel, mod.name); beats && entry.enabled) {
            std::string names;
            for (std::size_t at = 0; at < beats->size(); ++at)
                names += (at == 0 ? "" : at + 1 == beats->size() ? " and " : ", ") + title_of(panel, (*beats)[at]);
            ImGui::TextDisabled("%s", ("Loads, and leaves out " + names +
                ": they change the same parts of the game and are lower in the load order.").c_str());
        }
        if (const auto missing = panel.list.excluded.find(mod.name); missing != panel.list.excluded.end() && broken(panel, mod.name)) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::danger),
                "Not loaded: the game could not merge this mod cleanly, so none of it is used. Reinstall the whole "
                "mod folder, or rebuild it with a current ReSkate Studio.");
            if (!missing->second.empty()) ImGui::TextDisabled("%s", missing->second.front().c_str());
        }
        if (!mods::has_content(mod))
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color::warning),
                "This folder has no layout.toc, reskate-levels.json, reskate-plugin.json or parks, so the game has "
                "nothing to load from it.");
        if (!readme_field(fonts, panel, package, &mod)) ImGui::TextDisabled("This mod has no README.");
        ImGui::PopTextWrapPos();
        ImGui::EndChild();

        begin_overview_details("##mod_overview_details", columns);
        overview_fact(fonts, "VERSION", mod.version.empty() ? std::string() : "v" + mod.version);
        overview_fact(fonts, "AUTHOR", mod.author);
        if (package)
            overview_fact(fonts, "THUNDERSTORE", package->full_name + (update ? "\nv" + package->latest().number + " available"
                                                                              : std::string("\nUp to date")));
        overview_fact(fonts, "FOLDER", "Mods\\" + mod.name);
        overview_fact(fonts, "ITEMS", mod_items_count(panel, mod));
        overview_fact(fonts, "VIDEO MEMORY", mod_vram_detail(panel, mod));
        if (!mod.tool.empty() || !mod.built.empty())
            overview_fact(fonts, "BUILT WITH", mod.tool + (mod.built.empty() ? "" : (mod.tool.empty() ? "" : ", ") + mod.built));
        std::string levels;
        for (const auto& level : mod.levels) {
            const auto slash = level.rfind('/');
            levels += (levels.empty() ? "" : "\n") + (slash == std::string::npos ? level : level.substr(slash + 1));
        }
        overview_fact(fonts, "MAPS", levels);
        std::string parks;
        for (const auto& map : mod.park_maps) parks += (parks.empty() ? "" : ", ") + map;
        overview_fact(fonts, "PARKS", parks);
        end_overview_details();
    }

    ImGui::SetCursorPosY(extent.y - S(24) - ImGui::GetFrameHeight());
    bool enabled = entry.enabled;
    ImGui::BeginDisabled(edit_locked);
    if (ImGui::Checkbox("Loads when Skate starts", &enabled)) {
        entry.enabled = enabled;
        save(panel);
    }
    ImGui::EndDisabled();
    ImGui::SameLine(extent.x - S(28) - S(110));
    // Escape too, and so a controller's B: the modal has no other way out but CLOSE.
    if (ImGui::Button("CLOSE", ImVec2(S(110), 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close();
    ImGui::EndPopup();
}

} // namespace

namespace {

ComPtr<IFileOpenDialog> file_picker(FILEOPENDIALOGOPTIONS flags, const wchar_t* title, const wchar_t* filter_name, const wchar_t* filter_pattern) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    FILEOPENDIALOGOPTIONS options{};
    if (FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | flags))) return {};
    dialog->SetTitle(title);
    if (filter_name && filter_pattern) {
        const COMDLG_FILTERSPEC filter{filter_name, filter_pattern};
        dialog->SetFileTypes(1, &filter);
    }
    return dialog;
}

fs::path picked_path(IShellItem* item) {
    PWSTR chosen{};
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) return {};
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(chosen, CoTaskMemFree);
    return fs::path(path.get());
}

}

fs::path pick_path(HWND owner, bool folder, const wchar_t* title, const wchar_t* filter_name, const wchar_t* filter_pattern) {
    const auto dialog = file_picker(folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST, title, filter_name, filter_pattern);
    ComPtr<IShellItem> item;
    if (!dialog || FAILED(dialog->Show(owner)) || FAILED(dialog->GetResult(&item))) return {};
    return picked_path(item.Get());
}

std::vector<fs::path> pick_files(HWND owner, const wchar_t* title, const wchar_t* filter_name, const wchar_t* filter_pattern) {
    const auto dialog = file_picker(FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT, title, filter_name, filter_pattern);
    ComPtr<IShellItemArray> items;
    DWORD count{};
    if (!dialog || FAILED(dialog->Show(owner)) || FAILED(dialog->GetResults(&items)) || FAILED(items->GetCount(&count)))
        return {};
    std::vector<fs::path> paths;
    for (DWORD i = 0; i < count; ++i) {
        ComPtr<IShellItem> item;
        if (FAILED(items->GetItemAt(i, &item))) continue;
        auto path = picked_path(item.Get());
        if (!path.empty()) paths.push_back(std::move(path));
    }
    return paths;
}

void wait_for_conflict_check(const ModsPanel& panel) {
    for (int waited = 0; panel.conflicts.running && waited < 500; ++waited) Sleep(20);
}

// Uninstalls the mods on a thread of its own (ModsPanel::Removal). The scans that may be reading their
// files stop first (a second or two at most, ten at the outside), then the folders go to the Recycle
// Bin sixteen at a time, so the popup can say how far it is. Stops at the first that will not go.
void start_removal(ModsPanel& panel, std::vector<std::string> names) {
    auto& removal = panel.removal;
    if (removal.busy || names.empty()) return;
    if (removal.worker.joinable()) removal.worker.join();
    removal.removed.clear();
    removal.failure.clear();
    removal.done = 0;
    removal.total = names.size();
    removal.waited = removal.took = 0;
    removal.busy = true;
    removal.running = true;
    try {
        removal.worker = std::thread([&panel, root = panel.root, names = std::move(names)] {
            auto& removal = panel.removal;
            const auto seconds = [](std::chrono::steady_clock::time_point since) {
                return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
            };
            const auto began = std::chrono::steady_clock::now();
            wait_for_conflict_check(panel);
            wait_for_vram_scan(panel);
            auto scan_exclusion = acquire_mod_scan_exclusion(panel);
            removal.waited = seconds(began);
            if (!scan_exclusion) {
                removal.failure = "Could not uninstall while the Mods folder scan is still busy. Try again.";
                removal.running = false;
                return;
            }
            const auto recycling = std::chrono::steady_clock::now();
            // (The shell's file operations want COM on their thread.)
            const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
            try {
                constexpr std::size_t together = 16;
                for (std::size_t at = 0; at < names.size() && removal.failure.empty(); at += together) {
                    const std::vector<std::string> some(names.begin() + at, names.begin() + std::min(names.size(), at + together));
                    const auto gone = launcher_mods::remove_many(root, some, removal.failure);
                    removal.removed.insert(removal.removed.end(), gone.begin(), gone.end());
                    removal.done = removal.removed.size();
                }
            } catch (const std::exception& error) {
                removal.failure = error.what();
            }
            if (com) CoUninitialize();
            removal.took = seconds(recycling);
            removal.running = false;
        });
    } catch (const std::system_error&) {
        removal.running = false;
        removal.failure = "The uninstall could not start. Try again.";
    }
}

void prepare_mods(ModsPanel& panel, const launcher_app::Session& session) {
    if (panel.root.empty()) {
        panel.root = launcher_mods::mods_root(session.paths.directory);
        panel.list = mods::scan_mods(panel.root.parent_path());
        panel.skipped = launcher_mods::skipped_folders(panel.list);
        want_conflict_check(panel, 0);
        read_conflict_choices(panel);
    }
    pump_conflict_check(panel);
    // Mods go on installing with the page closed; their outcome is taken in here, so PLAY, held
    // until they are in, comes back.
    collect_install(panel, session);
    collect_skipped_op(panel, session);
}

void refresh_mods(Launcher& launcher, ModsPanel& panel) {
    request_scan(panel, launcher.session());
    refresh_listing(panel, ImGui::GetTime(), true);
    panel.message.clear();
}

namespace {

ModsScan::ListSnapshot read_mods_snapshot(const fs::path& root, const std::function<bool()>& cancelled) {
    ModsScan::ListSnapshot snap;
    if (cancelled && cancelled()) return snap;
    snap.list = mods::scan_mods(root.parent_path(), cancelled);
    if (cancelled && cancelled()) return snap;
    snap.skipped = launcher_mods::skipped_folders(snap.list, cancelled);
    if (cancelled && cancelled()) return snap;
    snap.conflict_choices = read_conflict_choices_from(root);
    if (cancelled && cancelled()) return snap;
    for (const auto& [mod, keys] : mods::items_left_out()) snap.items_off[mod] = keys.size();
    return snap;
}

void apply_scan_list(ModsPanel& panel, ModsScan::ListSnapshot&& snap) {
    const std::string picked = panel.selected >= 0 && panel.selected < static_cast<int>(panel.list.entries.size())
        ? panel.list.entries[static_cast<std::size_t>(panel.selected)].mod.name : std::string();
    panel.list = std::move(snap.list);
    panel.skipped = std::move(snap.skipped);
    panel.conflict_choices = std::move(snap.conflict_choices);
    panel.items_off = std::move(snap.items_off);
    panel.selected = -1;
    for (std::size_t at = 0; at < panel.list.entries.size() && !picked.empty(); ++at)
        if (panel.list.entries[at].mod.name == picked) panel.selected = static_cast<int>(at);
    if (panel.selected < 0) panel.details = false;
    // Keep existing known sizes for mods still present until Phase 2 refreshes them, in O(N) time.
    prune_for_list(panel.list, panel.sizes, panel.marked);
    panel.scanned = true;
    // ConflictChecker and ModVramScan fingerprint files to skip unchanged mods while catching in-place rebuilds.
    want_conflict_check(panel, 0);
    request_vram_scan(panel.vram);
}

} // namespace

bool mods_mutating(const ModsPanel& panel) noexcept {
    return panel.installing || panel.removal.busy || panel.skipped_op.busy;
}

bool mods_list_refreshing(const ModsPanel& panel) noexcept {
    return !panel.scanned || panel.scan_state.list_refresh_outstanding();
}

void request_scan(ModsPanel& panel, const launcher_app::Session& session, bool measure_sizes) {
    panel.root = launcher_mods::mods_root(session.paths.directory);
    if (!panel.mod_scan.has_reader()) panel.mod_scan.set_readers(read_mods_snapshot);
    if (!panel.scanned) panel.scan_state.scanned = false;
    panel.scan_state.request(panel.mod_scan, panel.root, mods_mutating(panel), measure_sizes);
}

void pump_scan(ModsPanel& panel) {
    if (!panel.scanned) panel.scan_state.scanned = false;
    if (!panel.root.empty() && !panel.mod_scan.has_reader()) panel.mod_scan.set_readers(read_mods_snapshot);
    panel.scan_state.pump(
        panel.mod_scan,
        panel.root,
        mods_mutating(panel),
        !panel.drag_name.empty(),
        [&](ModsScan::ListSnapshot&& list_snap) { apply_scan_list(panel, std::move(list_snap)); },
        [&](ModsScan::SizesSnapshot&& sizes_snap) { panel.sizes = std::move(sizes_snap.sizes); },
        [&] {
            ModsScan::FolderList dirs;
            dirs.reserve(panel.list.entries.size());
            for (const auto& entry : panel.list.entries) dirs.emplace_back(entry.mod.name, entry.mod.directory);
            return dirs;
        });
    panel.scanned = panel.scan_state.scanned;
}

ModsScan::Exclusion acquire_mod_scan_exclusion(ModsPanel& panel) {
    return panel.mod_scan.acquire_exclusion();
}

void scan(ModsPanel& panel, const launcher_app::Session& session) {
    panel.root = launcher_mods::mods_root(session.paths.directory);
    panel.mod_scan.cancel();
    // Synchronous fallback for callers that need `panel.list` immediately on this frame
    // (drag-and-drop install before Mods opened, or the pre-Play update prompt).
    // Folder sizes are measured in Phase 2 only (without re-running Phase 1) when no mutation is active.
    auto snap = read_mods_snapshot(panel.root, {});
    snap.root = panel.root;
    ModsScan::FolderList dirs;
    dirs.reserve(snap.list.entries.size());
    for (const auto& entry : snap.list.entries) dirs.emplace_back(entry.mod.name, entry.mod.directory);
    apply_scan_list(panel, std::move(snap));
    panel.scan_state.mark_sync_applied(!dirs.empty());
    panel.scanned = true;
    if (!mods_mutating(panel) && !dirs.empty()) {
        panel.scan_state.launch_sizes_if_needed(panel.mod_scan, panel.root, [&] { return std::move(dirs); });
    }
}

// What PLAY shows instead of launching when the merge left mods out. The game
// would leave them out too, silently, three minutes into a loading screen.
void mods_broken_window(Launcher& launcher, const Fonts& fonts, ImVec2 size, Ui& ui, ModsPanel& panel,
                        const std::vector<ModProblem>& problems) {
    const bool one = problems.size() == 1;
    const float rows = static_cast<float>(problems.size()) * S(52);
    const auto frame = begin_panel("##mods_broken_panel", size,
        ImVec2(S(620), std::min(size.y - S(80), S(300) + rows)));
    panel_title(fonts, one ? "A MOD COULD NOT BE MERGED" : "MODS COULD NOT BE MERGED");
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled(one
        ? "This mod cannot be combined with the game's files, so none of its content would load. Skate would "
          "start without it and never say why."
        : "These mods cannot be combined with the game's files, so none of their content would load. Skate would "
          "start without them and never say why.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    const float footer = ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + S(56);
    ImGui::BeginChild("##broken_list", ImVec2(0, frame.y - ImGui::GetCursorPosY() - footer),
        ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    for (const auto& problem : problems) {
        ImGui::PushFont(fonts.bold);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color::danger));
        ImGui::TextUnformatted(problem.title.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", problem.reason.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
    }
    ImGui::EndChild();
    ImGui::Spacing();
    ImGui::PushFont(fonts.caption);
    ImGui::TextDisabled("Reinstall the whole mod folder, or rebuild it with a current ReSkate Studio.");
    ImGui::PopFont();

    ImGui::SetCursorPosY(frame.y - S(24) - ImGui::GetFrameHeight());
    // A rejected mods.json is not a mod, so there is nothing to switch off.
    const bool switchable = std::any_of(problems.begin(), problems.end(),
        [](const ModProblem& problem) { return !problem.name.empty(); });
    bool disable = false;
    if (switchable) {
        push_primary_button();
        disable = ImGui::Button(one ? "SWITCH IT OFF AND PLAY" : "SWITCH THEM OFF AND PLAY", ImVec2(S(260), 0));
        pop_primary_button();
        ImGui::SameLine(0, S(8));
    }
    if (disable) {
        // mods.json is the game's own switch, so the next launch skips them
        // without the merge finding out the hard way again.
        const auto root = launcher_mods::mods_root(launcher.session().paths.directory);
        auto list = mods::scan_mods(root.parent_path());
        for (auto& entry : list.entries)
            for (const auto& problem : problems)
                if (entry.mod.name == problem.name) entry.enabled = false;
        try {
            mods::save_mod_order(root, list.entries);
            logging::write(logging::Level::info, logging::Channel::launcher,
                "Mods switched off after a failed merge; launching without them");
        } catch (const std::exception& failure) {
            logging::write(logging::Level::warning, logging::Channel::launcher,
                std::string("Could not switch the mods off: ") + failure.what());
        }
        panel.scanned = false;
        launcher.play_anyway();
    }
    if (ImGui::Button("Open Mod Manager", ImVec2(S(160), 0))) {
        launcher.dismiss_mod_problems();
        ui.mods = true;
        panel.tab = 0;
        panel.scanned = false;
    }
    ImGui::SameLine(frame.x - S(28) - S(110));
    if (ImGui::Button("Play anyway", ImVec2(S(110), 0))) launcher.play_anyway();
    ImGui::End();
}

// What PLAY shows while mods have updates waiting. Playing on the version you
// have is a real choice -- a map you are mid-way through, an update you do not
// trust -- so it stays on offer, and taking it is remembered for the session.
void mods_outdated_window(Launcher& launcher, const Fonts& fonts, ImVec2 size, Ui& ui, ModsPanel& panel) {
    if (!panel.scanned) scan(panel, launcher.session());
    const auto installed = installed_versions(panel.list, true);
    const auto pending = updates(panel.store, installed);
    // Nothing left to update (an update ran, or the listing changed): just go.
    if (pending.empty()) {
        ui.mods_update_prompt = false;
        launcher.play();
        return;
    }
    const bool one = pending.size() == 1;
    const auto frame = begin_panel("##mods_outdated_panel", size,
        ImVec2(S(600), std::min(size.y - S(80), S(250) + static_cast<float>(pending.size()) * S(44))));
    panel_title(fonts, one ? "A MOD HAS AN UPDATE" : "MODS HAVE UPDATES");
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled(one ? "Thunderstore has a newer version of this mod."
                            : "Thunderstore has newer versions of these mods.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    const float footer = ImGui::GetFrameHeight() + S(44);
    ImGui::BeginChild("##outdated_list", ImVec2(0, frame.y - ImGui::GetCursorPosY() - footer),
        ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    for (const auto* package : pending) {
        const auto found = installed.find(thunderstore::folder_for(package->full_name));
        ImGui::PushFont(fonts.bold);
        ImGui::TextUnformatted(package->title().c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        if (found != installed.end() && !found->second.empty())
            ImGui::TextDisabled("v%s  ->  v%s", found->second.c_str(), package->latest().number.c_str());
        else
            ImGui::TextDisabled("-> v%s", package->latest().number.c_str());
        ImGui::Spacing();
    }
    ImGui::EndChild();

    ImGui::SetCursorPosY(frame.y - S(24) - ImGui::GetFrameHeight());
    push_primary_button();
    const bool update = ImGui::Button(one ? "UPDATE IT AND PLAY" : "UPDATE THEM AND PLAY", ImVec2(S(230), 0));
    pop_primary_button();
    if (update) {
        // The install panel lives on the mod manager page, so open it: an
        // update with no sign of it running is the same as a dead button.
        std::vector<thunderstore::Package> packages;
        for (const auto* package : pending) packages.push_back(*package);
        start_store_install(panel, std::move(packages));
        // Only promise the launch if the install really started.
        ui.play_after_install = panel.installing.load();
        ui.mods_update_prompt = false;
        ui.mods = true;
        panel.tab = 0;
    }
    ImGui::SameLine(0, S(8));
    if (ImGui::Button("Open Mod Manager", ImVec2(S(160), 0))) {
        ui.mods_update_prompt = false;
        ui.mods = true;
        panel.tab = 0;
        panel.scanned = false;
    }
    ImGui::SameLine(frame.x - S(28) - S(110));
    if (ImGui::Button("Play anyway", ImVec2(S(110), 0))) {
        ui.mods_update_prompt = false;
        ui.mods_updates_ignored = true;   // asked and answered; do not nag again
        launcher.play();
    }
    ImGui::End();
}

void mods_window(Launcher& launcher, const Fonts& fonts, ImVec2 size, Ui& ui, ModsPanel& panel, HWND window) {
    const auto& session = launcher.session();
    // MY MODS opened from another tab, or Mod Manager opened fresh: request the refresh BEFORE
    // pump_scan() so we never double-launch or skip refreshing after Mod Manager was closed.
    if (!panel.scanned) {
        if (panel.root.empty() || !panel.scan_state.list_refresh_requested())
            request_scan(panel, session);
    } else if (panel.tab == 0 && panel.shown_tab != -1 && panel.shown_tab != 0) {
        request_scan(panel, session);
    }
    pump_scan(panel);
    panel.shown_tab = panel.tab;
    collect_install(panel, session);
    collect_skipped_op(panel, session);
    pump_conflict_check(panel);
    settle_profile(panel);
    refresh_listing(panel, ImGui::GetTime());
    // A page, not a panel: the mod list and the Thunderstore browser both want
    // the whole window. It sits at (0, 0), so window and screen space agree.
    const auto frame = begin_page("##mods_panel", size);
    // Both lists draw mod icons, so both need finished ones uploaded.
    pump_mod_items(panel);
    pump_icons(panel);
    pump_vram_scan(panel);
    auto* draw = ImGui::GetWindowDrawList();
    const bool installing = panel.installing;
    const bool queue_open = panel.downloads.open;
    panel.downloads.parallel = launcher.settings().parallel_downloads;
    auto& entries = panel.list.entries;
    const auto installed = effective_installed_versions(panel);
    const auto pending = updates(panel.store, installed);
    const auto close = [&] {
        ui.mods = false;
        panel.message.clear();
        panel.scanned = false;
        panel.scan_state.scanned = false;
        ui.play_after_install = false;   // leaving the page is a change of mind
    };

    // The page covers the main screen's buttons, so it draws its own.
    window_buttons(draw, window, frame);
    const float edge = S(28);
    // The downloads' bar, when there is one, takes the foot of the page; over it, the way back
    // and what the list adds up to.
    const float dock = downloads_bar_height(panel);
    const float top = S(44), bottom = frame.y - S(24) - dock;
    const float tiles_tall = S(54), foot = S(34);

    // Along the top: the title, then the pages.
    const float title_size = S(34), title_width = S(262);
    page_title(draw, fonts, ImVec2(edge + S(2), top + (tiles_tall - title_size) * 0.5f), "MOD MANAGER", title_size);
    ImGui::SetCursorPos(ImVec2(edge + title_width, top));
    // Flattened, so a controller's D-pad crosses from the tiles into the list and back.
    // (Neither they nor GET MODS are held while mods install: more can be asked for, and join the queue.)
    ImGui::BeginChild("##rail", ImVec2(frame.x - edge * 2 - title_width, tiles_tall), ImGuiChildFlags_NavFlattened);
    page_tiles(fonts, panel, pending);
    ImGui::EndChild();

    const float content_top = top + tiles_tall + S(18), content_bottom = bottom - foot - S(10);
    ImGui::SetCursorPos(ImVec2(edge, content_top));
    ImGui::BeginChild("##content", ImVec2(frame.x - edge * 2, content_bottom - content_top), ImGuiChildFlags_NavFlattened);
    // With nothing to say, the page runs all the way down to the foot; a message takes two
    // lines off it until it is gone.
    const float status = panel.message.empty() ? S(4) : ImGui::GetTextLineHeight() * 2 + S(12);
    const float body = ImGui::GetWindowHeight() - status;
    if (panel.tab == 1) browse_page(launcher, fonts, panel, body, false);
    else if (panel.tab == 2) profiles_page(fonts, panel, window, body, installing);
    else installed_page(launcher, fonts, panel, window, installed, pending, body, installing);
    if (!panel.message.empty()) {
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - status + S(8));
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(panel.message_error ? color::danger : color::good), "%s",
            panel.message.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();

    // The foot: the way back and, on MY MODS, the list added up.
    // (BACK is plain: blue is for what a page is there to do, and leaving it is not that.)
    // (Not while a mod's items are being chosen: that page has its own way back, MY MODS at its
    // head and DONE at its foot, and a BACK under those read as a third one, when it left the
    // Mod Manager altogether.)
    ImGui::SetCursorPos(ImVec2(edge, bottom - foot));
    const bool choosing_items = panel.tab == 0 && panel.items.tab;
    const bool leave = !choosing_items && ImGui::Button("\xe2\x86\x90  BACK", ImVec2(S(130), foot));
    if (panel.tab == 0)
        if (const auto totals = mods_totals(panel); !totals.empty()) {
            const float wide = fonts.body->CalcTextSizeA(fonts.body->FontSize, FLT_MAX, 0, totals.c_str()).x;
            draw->AddText(fonts.body, fonts.body->FontSize,
                          ImVec2(frame.x - edge - wide, bottom - foot + (foot - fonts.body->FontSize) * 0.5f), color::muted, totals.c_str());
        }
    if (dock > 0) downloads_bar(fonts, panel, ImVec2(edge, bottom + S(10)), frame.x - edge * 2);

    // Read before the overviews: one closing on Escape must not also leave the page.
    const bool popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (panel.tab == 1) package_overview(fonts, panel, frame, false);
    else if (panel.tab == 0) mod_overview(fonts, panel, installed, frame, installing);
    if (leave) close();
    if (!queue_open && !popup_open && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !ImGui::IsAnyItemActive() &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        // Escape lets go of the ticked mods first, and leaves the page after that.
        if (panel.tab == 0 && panel.items.tab) panel.items.tab = false;   // the item chooser, back to the list
        else if (panel.tab == 0 && !panel.marked.empty()) panel.marked.clear();
        else close();
    }

    // ------------------------------------------------ confirmations
    // One title for both, so the popup is the same window whether it is one mod or several.
    const char* uninstall = panel.confirm_remove.size() > 1 ? "Uninstall mods###uninstall" : "Uninstall mod###uninstall";
    if (!panel.confirm_remove.empty() && !ImGui::IsPopupOpen(uninstall)) ImGui::OpenPopup(uninstall);
    if (!panel.conflict_name.empty() && !ImGui::IsPopupOpen("Replace mod")) ImGui::OpenPopup("Replace mod");
    ImGui::SetNextWindowSize(ImVec2(S(460), 0));
    // Centred every frame by its size now: its height changes with the dependencies it lists, and placed
    // only when it appears it would keep the last one's (a short confirmation after a long one sat high).
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (panel.removal.busy) {
        // Under way on its own thread (start_removal): how far it is, and its outcome once it is over.
        if (ImGui::BeginPopupModal(uninstall, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
            auto& removal = panel.removal;
            const auto done = removal.done.load();
            if (removal.total == 1) ImGui::TextUnformatted("Uninstalling. Its folder is going to the Recycle Bin.");
            else ImGui::Text("Uninstalling %d of %d mods. Their folders are going to the Recycle Bin.",
                             static_cast<int>(std::min(done + 1, removal.total)), static_cast<int>(removal.total));
            ImGui::Spacing();
            ImGui::ProgressBar(removal.total ? static_cast<float>(done) / static_cast<float>(removal.total) : 0.0f, ImVec2(-1, S(8)), "");
            ImGui::Spacing();
            if (!removal.running) {
                if (removal.worker.joinable()) removal.worker.join();
                removal.busy = false;
                const auto& removed = removal.removed;
                const auto& failure = removal.failure;
                const auto title = [&](const std::string& name) -> const std::string& {
                    for (const auto& entry : entries)
                        if (entry.mod.name == name) return entry.mod.title;
                    return name;
                };
                for (const auto& name : removed) logging::write(logging::Level::info, logging::Channel::launcher, "Mod removed: " + name);
                logging::write(logging::Level::info, logging::Channel::launcher,
                    std::format("Mods removed: {} of {} in {:.1f} s in the Recycle Bin, after {:.1f} s waiting for the scans of their files to stop.",
                                removed.size(), removal.total, removal.took, removal.waited));
                const auto gone = [&](const std::string& name) {
                    return std::find(removed.begin(), removed.end(), name) != removed.end();
                };
                const auto first = removed.empty() ? std::string() : title(removed.front());
                std::erase_if(entries, [&](const auto& entry) { return gone(entry.mod.name); });
                // A record that cannot be rewritten (a locked or read-only Mods folder) is only stale: the mods are gone already.
                if (!removed.empty())
                    try {
                        launcher_mods::forget_brought_in(panel.root, removed);
                    } catch (const std::exception& error) {
                        logging::write(logging::Level::warning, logging::Channel::launcher,
                                       std::string("Could not update what uninstalled packs brought in: ") + error.what());
                    }
                if (!removed.empty()) save(panel);
                auto message = !failure.empty() ? failure
                    : removed.size() == 1 ? "Uninstalled " + first + ". It is in the Recycle Bin if you want it back."
                    : std::format("Uninstalled {} mods. They are in the Recycle Bin if you want them back.", removed.size());
                const bool error = !failure.empty() || panel.message_error;
                if (failure.empty() && panel.message_error) message = panel.message;   // mods.json could not be rewritten
                panel.selected = -1;
                request_scan(panel, session);
                panel.message = message;
                panel.message_error = error;
                panel.confirm_remove.clear();
                panel.remove_extras_for.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    } else if (ImGui::BeginPopupModal(uninstall, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        const auto chosen = panel.confirm_remove;
        const auto title = [&](const std::string& name) -> const std::string& {
            for (const auto& entry : entries)
                if (entry.mod.name == name) return entry.mod.title;
            return name;
        };
        // A mod pack's dependencies stay installed unless asked: offer the ones nothing else needs.
        if (panel.remove_extras_for != chosen) {
            std::vector<std::string> everything;
            for (const auto& entry : entries) everything.push_back(entry.mod.name);
            panel.remove_extras = launcher_mods::orphaned_dependencies(panel.root, chosen, everything);
            panel.remove_extras_for = chosen;
            panel.remove_extras_picked.assign(panel.remove_extras.size(), 1);
        }
        auto names = chosen;
        int picked = 0;
        for (std::size_t i = 0; i < panel.remove_extras.size(); ++i)
            if (panel.remove_extras_picked[i]) {
                names.push_back(panel.remove_extras[i]);
                ++picked;
            }
        std::uint64_t bytes{};
        for (const auto& name : names)
            if (const auto found = panel.sizes.find(name); found != panel.sizes.end()) bytes += found->second;
        ImGui::PushTextWrapPos(0);
        if (chosen.size() == 1) {
            ImGui::Text("Uninstall \"%s\"? Its folder goes to the Recycle Bin.", title(chosen.front()).c_str());
        } else {
            ImGui::Text("Uninstall these %d mods? Their folders go to the Recycle Bin.", static_cast<int>(chosen.size()));
            ImGui::Spacing();
            const std::size_t listed = std::min<std::size_t>(chosen.size(), 8);
            for (std::size_t i = 0; i < listed; ++i) ImGui::TextDisabled("%s", title(chosen[i]).c_str());
            if (chosen.size() > listed) ImGui::TextDisabled("and %d more", static_cast<int>(chosen.size() - listed));
        }
        if (!panel.remove_extras.empty()) {
            ImGui::Spacing();
            const auto count = static_cast<int>(panel.remove_extras.size());
            const auto label = picked == count || picked == 0
                ? (count == 1 ? std::string("Uninstall 1 modpack dependency?") : std::format("Uninstall {} modpack dependencies?", count))
                : std::format("Uninstall {} of {} modpack dependencies?", picked, count);
            // The labels as far from their boxes as the settings page has them (an item's spacing, not the inner one).
            ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, ImGui::GetStyle().ItemInnerSpacing.y));
            // The first box ticks or unticks them all; it shows a mark of its own while only some are ticked.
            bool all = picked == count;
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, picked > 0 && picked < count);
            if (ImGui::Checkbox((label + "###all_extras").c_str(), &all))
                std::fill(panel.remove_extras_picked.begin(), panel.remove_extras_picked.end(), static_cast<char>(all));
            ImGui::PopItemFlag();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mods it brought in that no other installed mod needs. Untick any to keep.");
            // One box each, in a list that scrolls past eight.
            const float row = ImGui::GetFrameHeightWithSpacing();
            const float shown = std::min<float>(static_cast<float>(count), 8.0f) * row + ImGui::GetStyle().WindowPadding.y;
            ImGui::Indent(S(28));
            ImGui::BeginChild("##extras", ImVec2(0, shown), ImGuiChildFlags_NavFlattened);
            for (std::size_t i = 0; i < panel.remove_extras.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                bool on = panel.remove_extras_picked[i] != 0;
                if (ImGui::Checkbox(title(panel.remove_extras[i]).c_str(), &on)) panel.remove_extras_picked[i] = on;
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::Unindent(S(28));
            ImGui::PopStyleVar();
        }
        if (bytes) ImGui::TextDisabled("That frees %s.", size_text(bytes).c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        // Escape (and a controller's B) answers Cancel, never the destructive choice.
        if (ImGui::Button("Cancel", ImVec2(S(110), 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            panel.confirm_remove.clear();
            panel.remove_extras_for.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        push_primary_button();
        // Not while an install runs: it writes what packs brought in (brought-in.json) too.
        ImGui::BeginDisabled(installing);
        const bool confirmed = ImGui::Button("UNINSTALL", ImVec2(S(110), 0));
        ImGui::EndDisabled();
        if (installing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Wait for the install to finish");
        // On a thread of its own; this popup then shows how far it is, and takes in how it went.
        if (confirmed && !installing) start_removal(panel, names);
        pop_primary_button();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowSize(ImVec2(S(440), 0));
    if (ImGui::BeginPopupModal("Replace mod", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::PushTextWrapPos(0);
        ImGui::Text("\"%s\" is already installed. Replace it? The installed copy is deleted.",
            panel.conflict_name.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (ImGui::Button("Cancel", ImVec2(S(110), 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            panel.conflict_name.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        push_primary_button();
        if (ImGui::Button("REPLACE", ImVec2(S(110), 0))) {
            const auto source = panel.conflict_source;
            panel.conflict_name.clear();
            ImGui::CloseCurrentPopup();
            start_install(panel, source, true);
        }
        pop_primary_button();
        ImGui::EndPopup();
    }
    profile_popups(panel);
    g_drag_allowed = !ImGui::IsAnyItemHovered() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    ImGui::End();
    // collect_install at the top of this frame has already taken the result, so
    // an install that is no longer running is settled: go and play, as the
    // button that sent us here said it would.
    if (ui.play_after_install && !panel.installing) {
        ui.play_after_install = false;
        if (panel.message_error) {
            // It failed. Stay on the page, with the reason still on screen.
            logging::write(logging::Level::warning, logging::Channel::launcher,
                "Not launching after the mod update: " + panel.message);
        } else {
            close();
            launcher.play();
        }
    }
}

} // namespace dingosdk::launcher_gui::detail
