#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Vfs/board_shape_names.h"
#include "Engine/Game/Build/supported_build.h"
#include <Windows.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <process.h>
#include <string>

// Variants (Engine/Vfs/mod_list.h): a mod that brings several takes on the same game data, one of
// which loads, and what it displaces set aside.
namespace fs = std::filesystem;
using namespace dingosdk;
namespace {
void check(bool ok, const std::string &message) {
    if (ok) return;
    std::cerr << message << '\n';
    std::exit(1);
}
void write(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
bool listed(const std::vector<mods::Mod> &mods, std::string_view name) {
    return std::ranges::any_of(mods, [&](const mods::Mod &mod) { return mod.name == name; });
}
bool aside(const mods::Catalog &catalog, std::string_view name) {
    return std::ranges::find(catalog.set_aside, name) != catalog.set_aside.end();
}
} // namespace

int main(int argc, char** argv) {
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    const bool restart = argc == 4 && std::string_view(argv[1]) == "--restart";
    const std::string id = restart ? argv[2] : std::to_string(GetCurrentProcessId());
    const auto root = fs::path(temp) / ("reskate-mod-variants-" + id);
    // The choices go to %LOCALAPPDATA%\ReSkate\variants.json: here, the test's own folder.
    SetEnvironmentVariableW(L"RESKATE_DATA_ROOT", nullptr);
    SetEnvironmentVariableW(L"LOCALAPPDATA", (root / "appdata").wstring().c_str());
    if (restart) {
        mods::Catalog decks;
        decks.board_shapes = {{"Pack", "wide", "0000000000000001", {}}, {"Other", "tall", "0000000000000002", {}},
                              {"Other", "standard", "", {}}};
        for (const auto* name : {"Pack", "Other"}) decks.mods.emplace_back().name = name;
        for (const auto& shape : decks.board_shapes)
            if (!shape.id.empty()) decks.mods.emplace_back().name = mods::board_shape_mod(shape.id);
        decks.variants_in_play = {{"Pack", mods::chosen_variant("Pack")}, {"Other", mods::chosen_variant("Other")}};
        decks.variant_last_chosen = mods::last_chosen_from(decks.board_shapes);
        mods::board_shapes_are(decks);
        check(mods::last_chosen_from() == "music" && decks.variant_last_chosen == "other", "A music choice replaced the last deck pack");
        const bool plain = std::string_view(argv[3]) == "standard";
        check(mods::board_shape_to_wear() == (plain ? std::string{} : mods::board_shape_item("0000000000000002")),
              "A restart lost the player's last board");
        const auto previous = mods::board_shape_to_wear();
        decks.board_shapes.push_back({"Third", "long", "0000000000000003", {}});
        decks.mods.emplace_back().name = mods::board_shape_mod(decks.board_shapes.back().id);
        decks.mods.emplace_back().name = "Third";
        decks.variants_in_play["Third"] = "long";
        mods::variants_applied(decks);
        check(mods::save_variant("Third", "long") && mods::choose_board_shape("Third", "long") &&
                  mods::board_shape_to_wear() == mods::board_shape_item("0000000000000003"),
              "A third pack's deck could not be worn");
        decks.variant_last_chosen = mods::last_chosen_from(decks.board_shapes);
        decks.excluded.push_back(decks.mods.back());
        decks.mods.pop_back();
        mods::reconcile_variant_additions(decks);
        mods::variants_applied(decks);
        check(decks.variant_last_chosen == "other" && mods::board_shape_to_wear() == previous,
              "Removing the active pack live picked a different board than a restart");
        return 0;
    }
    fs::remove_all(root);
    const auto mods_root = root / "Mods";
    const auto stamp = "ReSkate Studio native Patch v1\nskate_sha256=" + std::string(supported_build::game_sha256) + "\n";
    // A pack of two variants, "wide" listed first; its own layout brings the bundle they replace.
    write(mods_root / "Pack" / "layout.toc", "superbundles deck_bundle");
    write(mods_root / "Pack" / ".reskate-studio-patch", stamp);
    write(mods_root / "Pack" / "reskate-plugin.json",
          R"({"api":1,"entry":"plugin/main.lua","variants":{"folder":"decks","order":["wide"],"displaces":["DECK_BUNDLE"]}})");
    write(mods_root / "Pack" / "decks" / "standard" / "layout.toc", "a");
    write(mods_root / "Pack" / "decks" / "wide" / "layout.toc", "b");
    write(mods_root / "Pack" / "decks" / "notes" / "readme.txt", "no layout: no variant");
    // Another mod with a deck model of its own, and one that has nothing to do with decks.
    write(mods_root / "OtherDeck" / "layout.toc", "superbundles Deck_Bundle");
    write(mods_root / "OtherDeck" / ".reskate-studio-patch", stamp);
    write(mods_root / "Plain" / "layout.toc", "x");
    write(mods_root / "Plain" / ".reskate-studio-patch", stamp);
    // A malformed declaration is a note, and the mod loads as any other.
    write(mods_root / "Odd" / "layout.toc", "x");
    write(mods_root / "Odd" / ".reskate-studio-patch", stamp);
    write(mods_root / "Odd" / "reskate-plugin.json", R"({"api":1,"variants":{"folder":"../up"}})");

    const auto list = mods::scan_mods(root);
    const auto pack = std::ranges::find_if(list.entries, [](const mods::ModEntry &e) { return e.mod.name == "Pack"; });
    check(pack != list.entries.end() && pack->mod.variants && pack->mod.variants->displaces.front() == "deck_bundle",
          "The pack's variants were not read");
    const auto installed = mods::installed_variants(pack->mod);
    check(installed == std::vector<std::string>{"wide", "standard"}, "The variants are not in the order the pack gives");
    check(mods::variant_folder(pack->mod, "standard") == mods_root / "Pack" / "decks" / "standard", "A variant's folder is not its own");

    auto catalog = mods::load_catalog(root, {}, false);
    check(catalog.issue.empty(), "The catalog was rejected: " + catalog.issue);
    check(!catalog.mods.empty() && catalog.mods.front().name == "Pack#wide", "With nothing chosen, the first of the order does not load first");
    check(catalog.variants_in_play.contains("Pack") && catalog.variants_in_play.at("Pack") == "wide", "The variant in play is not the one loaded");
    check(aside(catalog, "Pack#standard") && aside(catalog, "Pack") && aside(catalog, "OtherDeck"),
          "The other variant, the pack's own layout or another deck model was not set aside");
    check(!listed(catalog.mods, "Pack") && !listed(catalog.mods, "OtherDeck") && listed(catalog.mods, "Plain") && listed(catalog.mods, "Odd"),
          "The wrong mods load");
    check(listed(catalog.inactive, "Pack#standard"), "A set-aside variant is not among the mods that do not load, so it cannot be switched to live");
    check(std::ranges::any_of(catalog.notes, [](const std::string &n) { return n.find("Odd") != std::string::npos && n.find("variants") != std::string::npos; }),
          "A malformed declaration made no note");

    check(mods::last_chosen_from().empty(), "A mod was chosen from before any choice");
    check(mods::save_variant("Pack", "Standard") && mods::chosen_variant("pack") == "standard", "A choice was not kept");
    check(fs::is_regular_file(root / "appdata" / "ReSkate" / "variants.json"), "The choice was not saved");
    check(mods::last_chosen_from() == "pack", "The mod last chosen from was not kept");
    {
        std::ifstream file(root / "appdata" / "ReSkate" / "variants.json", std::ios::binary);
        const std::string saved{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        check(saved.find("\"pack\"") != std::string::npos && saved.find("\"standard\"") != std::string::npos &&
                  saved.find("\"#last\"") != std::string::npos,
              "The saved file does not hold the choice and the mod last chosen from");
    }
    check(mods::chosen_variant("#last").empty(), "The mod last chosen from is read as a choice");
    catalog = mods::load_catalog(root, {}, false);
    check(!catalog.mods.empty() && catalog.mods.front().name == "Pack#standard" && aside(catalog, "Pack#wide"),
          "The chosen variant does not load");
    check(catalog.variant_last_chosen == "pack", "The catalog does not name the mod last chosen from");
    // A fresh process reads the file without the in-memory choices of the previous run.
    for (const auto* deck : {"tall", "standard"}) {
        check(mods::save_variant("Pack", "wide") && mods::save_variant("Other", deck) && mods::save_variant("Music", "mix"),
              "The choices could not be saved");
        check(_spawnl(_P_WAIT, argv[0], "mod_variants_tests", "--restart", id.c_str(), deck, nullptr) == 0,
              "A restart changed the board");
    }
    // A choice that is not installed falls back to the order's first.
    check(mods::save_variant("Pack", "gone"), "A choice was not kept");
    catalog = mods::load_catalog(root, {}, false);
    check(!catalog.mods.empty() && catalog.mods.front().name == "Pack#wide", "A missing choice does not fall back to the order");
    // Disabled, the pack loads none of its variants and sets nothing aside.
    write(mods_root / "mods.json", R"({"schema":1,"mods":[{"name":"Pack","enabled":false}]})");
    catalog = mods::load_catalog(root, {}, false);
    check(catalog.set_aside.empty() && catalog.variants_in_play.empty() && listed(catalog.mods, "OtherDeck"),
          "A disabled pack still decided what loads");
    check(mods::variant_of("Pack#wide") == "wide" && mods::variant_owner("Pack#wide") == "Pack" && mods::variant_owner("Pack").empty(),
          "A variant's entry does not name its variant and mod");
    const auto cooperation = [&](const std::string& policy) {
        write(mods_root / "Pack" / "reskate-plugin.json",
              "{\"api\":1,\"variants\":{\"folder\":\"decks\",\"displaces\":[\"deck_bundle\"]},\"variant_additions\":" + policy + "}");
        std::vector<std::string> notes;
        return mods::describe_mod(mods_root / "Pack", "Pack", notes);
    };
    auto permitted = cooperation(R"({"accept":["WIN32/TEST/DECK"],"contribute":["win32/test/other"]})");
    check(permitted.variant_additions.accept == std::vector<std::string>{"win32/test/deck"} &&
          permitted.variant_additions.contribute == std::vector<std::string>{"win32/test/other"}, "Both exact bundle permissions are parsed");
    for (const auto* invalid : {R"({"accept":true})", R"({"accept":["win32/*"]})", R"({"accept":["win32/../deck"]})",
                               R"({"accept":["win32/test","WIN32/TEST"]})", R"({"accept":["win32/test"],"contribute":[3]})"}) {
        permitted = cooperation(invalid);
        check(permitted.variants && permitted.variants->displaces == std::vector<std::string>{"deck_bundle"},
              "Malformed cooperation retains the author's displacement rule");
        check(permitted.variant_additions.accept.empty() && permitted.variant_additions.contribute.empty(),
              "Malformed cooperation grants neither side, even after a valid first field");
    }
    // A variant goes with its mod when the mod is left out (a conflict, a failed merge): alone, its
    // meshes would load without the assets in the mod that own them.
    {
        mods::Catalog left;
        left.mods.resize(2);
        left.mods[0].name = "Shaped#standard";
        left.mods[1].name = "Plain";
        left.excluded.resize(1);
        left.excluded[0].name = "Shaped";
        mods::reconcile_variant_additions(left);
        check(left.mods.size() == 1 && left.mods[0].name == "Plain" &&
                  std::ranges::find(left.set_aside, std::string("Shaped#standard")) != left.set_aside.end(),
              "A left-out mod's variant still loads");
    }
    fs::remove_all(root);
    std::cout << "Mod variants: order, choice, fallback, set aside, disabled, malformed and left-out owners passed.\n";
}
