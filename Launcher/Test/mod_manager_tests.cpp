// Launcher mod manager: install from .zip and folders, the Mods list and mods.json.
#include "Launcher/mod_manager.h"

#include "Engine/Vfs/builtin_pack_format.h"
#include "Engine/Vfs/builtin_packs.h"
#include "Engine/Vfs/mod_catalog.h"
#include <zstd.h>
#include "Engine/Vfs/mod_list.h"

#include <Windows.h>

#include <miniz.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace dingosdk;

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    if (condition) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}

// A stored (uncompressed) .zip, enough to exercise the reader.
void make_zip(const fs::path& path, const std::vector<std::pair<std::string, std::string>>& files) {
    std::string out, directory;
    const auto u16 = [](std::string& s, unsigned v) { s += char(v & 0xff); s += char(v >> 8 & 0xff); };
    const auto u32 = [](std::string& s, unsigned long v) { for (int i = 0; i < 4; ++i) s += char(v >> (8 * i) & 0xff); };
    for (const auto& [name, data] : files) {
        const auto crc = mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(data.data()), data.size());
        const auto offset = out.size();
        u32(out, 0x04034b50); u16(out, 20); u16(out, 0); u16(out, 0); u16(out, 0); u16(out, 0);
        u32(out, crc); u32(out, static_cast<unsigned long>(data.size())); u32(out, static_cast<unsigned long>(data.size()));
        u16(out, static_cast<unsigned>(name.size())); u16(out, 0);
        out += name; out += data;
        u32(directory, 0x02014b50); u16(directory, 20); u16(directory, 20); u16(directory, 0); u16(directory, 0);
        u16(directory, 0); u16(directory, 0); u32(directory, crc);
        u32(directory, static_cast<unsigned long>(data.size())); u32(directory, static_cast<unsigned long>(data.size()));
        u16(directory, static_cast<unsigned>(name.size())); u16(directory, 0); u16(directory, 0); u16(directory, 0);
        u16(directory, 0); u32(directory, name.ends_with('/') ? 0x10 : 0); u32(directory, static_cast<unsigned long>(offset));
        directory += name;
    }
    const auto start = out.size();
    out += directory;
    u32(out, 0x06054b50); u16(out, 0); u16(out, 0);
    u16(out, static_cast<unsigned>(files.size())); u16(out, static_cast<unsigned>(files.size()));
    u32(out, static_cast<unsigned long>(directory.size())); u32(out, static_cast<unsigned long>(start)); u16(out, 0);
    write(path, out);
}

std::string install(const fs::path& mods, const fs::path& source, bool replace = false) {
    std::atomic<bool> cancel{};
    return launcher_mods::install(mods, source, replace, {}, cancel);
}

template<class F> std::string error_of(F&& run) {
    try { run(); } catch (const std::exception& failure) { return failure.what(); }
    return {};
}

// install(), but a failure is the result instead of ending the checks: "error: " and its message.
std::string tried_install(const fs::path& mods, const fs::path& source, bool replace = false) {
    try { return install(mods, source, replace); } catch (const std::exception& failure) { return std::string("error: ") + failure.what(); }
}

// A file of the copy of `name` an install is unpacking into `folder`: each install unpacks into a folder of its own,
// .reskate-install/<id>/<name>. Empty when there is none.
fs::path staged_file(const fs::path& folder, const wchar_t* name, const wchar_t* leaf) {
    std::error_code error;
    for (fs::directory_iterator it(folder / L".reskate-install", error), end; !error && it != end; it.increment(error)) {
        const auto file = it->path() / name / leaf;
        if (fs::exists(file, error)) return file;
    }
    return {};
}

// The row the Mods page shows for a skipped folder (launcher_mods::skipped_folders), as a click on it passes it on.
launcher_mods::SkippedFolder offered_row(const fs::path& mods, const std::string& folder) {
    for (const auto& row : launcher_mods::skipped_folders(mods::scan_mods(mods.parent_path())))
        if (row.folder == folder) return row;
    launcher_mods::SkippedFolder none;
    none.folder = folder;
    return none;
}

} // namespace

int main() {
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    const auto root = fs::path(temp) / (L"reskate-mod-manager-tests-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(root);
    const auto game = root / L"game";
    const auto sources = root / L"sources";
    fs::create_directories(game);
    const auto mods = launcher_mods::mods_root(game);
    check(mods == game / L"Mods", "Without ModData the Mods folder sits beside the game");

    // A mod inside a top-level folder, with its own description.
    make_zip(sources / L"download (1).zip", {
        {"Cool Park/", ""},
        {"Cool Park/layout.toc", "toc"},
        {"Cool Park/Win32/levels/cool.sb", "bundle"},
        {"Cool Park/reskate-mod.json", R"({"schema":1,"name":"Cool Park Deluxe","author":"Zee","version":"1.2","description":"A park."})"},
        {"Cool Park/reskate-levels.json", R"({"schema":1,"levels":[{"asset":"levels/game/cool/cool"}]})"}});
    check(install(mods, sources / L"download (1).zip") == "Cool Park", "A zip's top folder names the mod");
    check(read(mods / L"Cool Park" / L"Win32" / L"levels" / L"cool.sb") == "bundle", "Nested files are extracted");
    check(!fs::exists(mods / L".reskate-install"), "Staging is cleaned up");

    // Files at the top of the zip: the archive's name becomes the folder name.
    make_zip(sources / L"Flat Mod!.zip", {{"reskate-levels.json", R"({"schema":1,"levels":[]})"}});
    check(install(mods, sources / L"Flat Mod!.zip") == "Flat Mod_", "Unsafe characters in names are replaced");

    // Mods packed deeper, as release zips often are.
    make_zip(sources / L"pack.zip", {{"readme.txt", "hi"}, {"pack/Mods/Deep_Mod/layout.toc", "toc"}});
    check(install(mods, sources / L"pack.zip") == "Deep_Mod", "The folder holding the marker is the mod");
    check(!fs::exists(mods / L"Deep_Mod" / L"readme.txt"), "Files outside the mod are left behind");

    // Same name again: refused, then replaced on request.
    bool conflict = false;
    try { install(mods, sources / L"download (1).zip"); } catch (const launcher_mods::AlreadyInstalled& existing) {
        conflict = existing.name == "Cool Park";
    }
    check(conflict, "Installing over an installed mod asks first");
    make_zip(sources / L"v2.zip", {{"Cool Park/layout.toc", "toc v2"}});
    // A file of the installed copy held open: the replacement is refused and the copy stays whole.
    {
        const auto held = CreateFileW((mods / L"Cool Park" / L"layout.toc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        bool refused = false;
        try { install(mods, sources / L"v2.zip", true); } catch (const std::exception&) { refused = true; }
        CloseHandle(held);
        check(refused && read(mods / L"Cool Park" / L"layout.toc") == "toc" && !fs::exists(mods / L".reskate-install"),
              "A copy in use is not replaced, and stays as it was");
    }
    check(install(mods, sources / L"v2.zip", true) == "Cool Park" && read(mods / L"Cool Park" / L"layout.toc") == "toc v2",
          "Replacing installs the new copy");
    check(!fs::exists(mods / L".reskate-install"), "The replaced copy is deleted, not left beside the mods");
    {
        std::atomic<bool> cancel{};
        unsigned callbacks{};
        make_zip(sources / L"cancelled.zip", {{"Cool Park/layout.toc", "must not replace"}});
        const auto issue = error_of([&] {
            launcher_mods::install(mods, sources / L"cancelled.zip", true,
                [&](float) { if (++callbacks == 2) cancel.store(true); }, cancel);
        });
        check(issue == "Install cancelled." && callbacks == 2,
              "Cancellation at the final safe installation boundary was ignored");
        check(read(mods / L"Cool Park" / L"layout.toc") == "toc v2" &&
                  !fs::exists(mods / L".reskate-install"),
              "Cancelled replacement damaged the existing mod or left staging files");
        write(sources / L"cancelled folder" / L"Cool Park" / L"layout.toc", "must not replace");
        cancel.store(false);
        callbacks = 0;
        check(error_of([&] {
            launcher_mods::install(mods, sources / L"cancelled folder", true,
                [&](float) { if (++callbacks == 2) cancel.store(true); }, cancel);
        }) == "Install cancelled." && read(mods / L"Cool Park" / L"layout.toc") == "toc v2",
              "Cancelled folder replacement did not preserve the installed mod");
    }

    // Hostile or unrelated archives.
    make_zip(sources / L"evil.zip", {{"../evil.txt", "x"}, {"layout.toc", "toc"}});
    check(error_of([&] { install(mods, sources / L"evil.zip"); }).find("unsafe path") != std::string::npos &&
              !fs::exists(game / L"evil.txt") && !fs::exists(mods / L"evil"),
          "Paths leaving the mod folder are refused");
    make_zip(sources / L"photos.zip", {{"a.jpg", "x"}});
    check(error_of([&] { install(mods, sources / L"photos.zip"); }).find("does not contain a ReSkate mod") != std::string::npos,
          "Archives without a mod are refused");
    write(sources / L"notes.txt", "x");
    check(!error_of([&] { install(mods, sources / L"notes.txt"); }).empty(), "Only .zip files and folders install");

    // A folder.
    write(sources / L"Loose" / L"My Folder Mod" / L"layout.toc", "toc");
    check(install(mods, sources / L"Loose") == "My Folder Mod", "Folders install like zips");
    check(fs::exists(sources / L"Loose" / L"My Folder Mod" / L"layout.toc"), "Installing a folder copies it");

    // Links in a mod folder (issue #265): one inside it refuses the install and nothing outside is
    // written; links on the way to the folder or to the Mods folder are fine. Junctions need no
    // rights to make; a file symbolic link needs Developer Mode, so that case is skipped without it.
    {
        const auto place = root / L"links";
        const auto junction = [](const fs::path& link, const fs::path& target) {
            fs::create_directories(target);
            return _wsystem((L"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul").c_str()) == 0;
        };
        const auto real_game = place / L"real game";
        fs::create_directories(real_game);
        const bool made = junction(place / L"linked game", real_game);
        const auto linked_mods = launcher_mods::mods_root(place / L"linked game");
        write(place / L"outside" / L"sentinel.txt", "untouched");

        write(place / L"Junction Mod" / L"layout.toc", "toc");
        const bool inner = junction(place / L"Junction Mod" / L"stuff", place / L"outside");
        check(made && inner, "links: junctions could be made for the checks");
        const auto refused = error_of([&] { install(linked_mods, place / L"Junction Mod"); });
        check(refused.find("holds a link (stuff)") != std::string::npos && !fs::exists(linked_mods / L"Junction Mod") &&
                  read(place / L"outside" / L"sentinel.txt") == "untouched",
              ("A junction inside a mod folder refuses the install: " + refused).c_str());
        check(!fs::exists(linked_mods / L".reskate-install"), "A refused folder leaves no staging behind");

        write(place / L"Plain Mod" / L"layout.toc", "toc");
        check(install(linked_mods, place / L"Plain Mod") == "Plain Mod" && read(real_game / L"Mods" / L"Plain Mod" / L"layout.toc") == "toc",
              "A Mods folder reached through a junction still installs");
        junction(place / L"picked", place / L"Picked Mod");
        write(place / L"Picked Mod" / L"layout.toc", "toc");
        check(install(linked_mods, place / L"picked") == "picked", "A mod folder picked through a junction still installs");

        write(place / L"File Link Mod" / L"layout.toc", "toc");
        const auto link = place / L"File Link Mod" / L"linked.txt";
        if (CreateSymbolicLinkW(link.c_str(), (place / L"outside" / L"sentinel.txt").c_str(),
                                SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            const auto file_refused = error_of([&] { install(linked_mods, place / L"File Link Mod"); });
            check(file_refused.find("holds a link (linked.txt)") != std::string::npos &&
                      read(place / L"outside" / L"sentinel.txt") == "untouched" && !fs::exists(linked_mods / L"File Link Mod"),
                  ("A file link inside a mod folder refuses the install: " + file_refused).c_str());
        } else {
            std::cout << "SKIP: file symbolic link (Windows error " << GetLastError() << "; needs Developer Mode)\n";
        }
        // Junctions first, so nothing below follows one.
        for (const auto* name : {L"linked game", L"picked", L"Junction Mod\\stuff"})
            RemoveDirectoryW((place / name).c_str());
    }

    // The list: unlisted folders load after listed ones, by name.
    auto list = mods::scan_mods(game);
    check(list.present && list.issue.empty() && list.entries.size() == 4, "Every installed mod is listed");
    check(list.entries[0].mod.name == "Cool Park" && list.entries[0].enabled, "Unlisted mods are enabled");
    check(list.entries[0].mod.title == "Cool Park" && list.entries[0].mod.provides_layout,
          "The replaced mod shows its new contents");
    const auto deep = std::find_if(list.entries.begin(), list.entries.end(), [](const auto& e) { return e.mod.name == "Deep_Mod"; });
    check(deep != list.entries.end() && deep->mod.title == "Deep_Mod", "Titles fall back to the folder name");

    // Save an order with one mod disabled, then read it back.
    std::reverse(list.entries.begin(), list.entries.end());
    list.entries[1].enabled = false;
    mods::save_mod_order(mods, list.entries);
    const auto saved = mods::scan_mods(game);
    check(saved.issue.empty() && saved.entries.size() == 4, "The saved mods.json reads back");
    for (std::size_t i = 0; i < 4; ++i)
        check(saved.entries[i].mod.name == list.entries[i].mod.name && saved.entries[i].enabled == list.entries[i].enabled,
              "Order and enabled state round-trip");
    check(read(mods / L"mods.json").find(R"("enabled": false)") != std::string::npos, "mods.json is plain readable JSON");

    // Metadata from reskate-mod.json.
    write(mods / L"Deep_Mod" / L"reskate-mod.json",
          "\xef\xbb\xbf{\"name\":\"Deep\",\"author\":\"Someone\",\"version\":\"3\",\"description\":\"Line\\u0001\"}");
    for (const auto& entry : mods::scan_mods(game).entries)
        if (entry.mod.name == "Deep_Mod")
            check(entry.mod.title == "Deep" && entry.mod.author == "Someone" && entry.mod.version == "3" &&
                  entry.mod.description == "Line?", "reskate-mod.json fills the details, control characters removed");

    // manifest.json is preferred, with version_number.
    write(mods / L"Deep_Mod" / L"manifest.json",
          R"({"name":"Deep Manifest","author":"Park Maker","version_number":"2.1.0","description":"From the manifest"})");
    for (const auto& entry : mods::scan_mods(game).entries)
        if (entry.mod.name == "Deep_Mod")
            check(entry.mod.title == "Deep Manifest" && entry.mod.author == "Park Maker" && entry.mod.version == "2.1.0" &&
                  entry.mod.description == "From the manifest", "manifest.json fills the details ahead of reskate-mod.json");

    // Park mods: parks/<map>.park.json is listed per map.
    write(mods / L"Deep_Mod" / L"parks" / L"bam.park.json", "{}");
    write(mods / L"Deep_Mod" / L"parks" / L"grom.park.json", "{}");
    for (const auto& entry : mods::scan_mods(game).entries)
        if (entry.mod.name == "Deep_Mod")
            check(entry.mod.park_maps == std::vector<std::string>{"bam", "grom"}, "Park maps are listed");

    // What a mod holds, for the Type column: a plugin is one only when its manifest names code.
    write(mods / L"Deep_Mod" / L"reskate-plugin.json", R"({"variants":{"folder":"decks"}})");
    for (const auto& entry : mods::scan_mods(game).entries)
        if (entry.mod.name == "Deep_Mod")
            check(!entry.mod.provides_plugin && mods::mod_contents(entry.mod) == std::vector<std::string>{"Parks", "Game data"},
                  "A reskate-plugin.json without an entry is no plugin");
    write(mods / L"Deep_Mod" / L"reskate-plugin.json", R"({"entry":"plugin/main.lua","permissions":[]})");
    write(mods / L"Deep_Mod" / L"reskate-music.json", "{}");
    write(mods / L"Deep_Mod" / L"reskate-objects.json", "{}");
    for (const auto& entry : mods::scan_mods(game).entries)
        if (entry.mod.name == "Deep_Mod")
            check(entry.mod.provides_plugin &&
                      mods::mod_contents(entry.mod) == std::vector<std::string>{"Parks", "Plugin", "Game data", "Objects", "Music"},
                  "Plugins, objects and music are listed with what else the mod holds");
    std::filesystem::remove(mods / L"Deep_Mod" / L"reskate-plugin.json");
    std::filesystem::remove(mods / L"Deep_Mod" / L"reskate-music.json");
    std::filesystem::remove(mods / L"Deep_Mod" / L"reskate-objects.json");
    // A plugin-only mod has something to load (the Mods page does not warn about it); an empty one has not.
    write(mods / L"Plugin_Only" / L"reskate-plugin.json", R"({"entry":"plugin/main.lua","permissions":[]})");
    write(mods / L"Nothing_Here" / L"manifest.json", R"({"name":"Nothing_Here"})");
    bool plugin_has_content = false, empty_has_content = true, only_plugin = false, deep_only_plugin = true;
    for (const auto& entry : mods::scan_mods(game).entries) {
        if (entry.mod.name == "Plugin_Only") plugin_has_content = mods::has_content(entry.mod), only_plugin = mods::plugin_only(entry.mod);
        if (entry.mod.name == "Nothing_Here") empty_has_content = mods::has_content(entry.mod);
        if (entry.mod.name == "Deep_Mod") deep_only_plugin = mods::plugin_only(entry.mod);
    }
    check(plugin_has_content && !empty_has_content, "A plugin-only mod has content, an empty folder has none");
    // A mod that is only a plugin is switched on and off live, without applying the mods; one with
    // anything a merge puts in the game (Deep_Mod's game data and parks) is not.
    check(only_plugin && !deep_only_plugin, "Only a mod with a plugin and nothing to merge is plugin-only");
    std::filesystem::remove_all(mods / L"Plugin_Only");
    std::filesystem::remove_all(mods / L"Nothing_Here");
    make_zip(sources / L"parkmod.zip", {{"My Park/manifest.json", R"({"name":"My Park"})"},
                                        {"My Park/parks/bam.park.json", "{}"}});
    check(install(mods, sources / L"parkmod.zip") == "My Park", "A park mod (manifest.json only) installs");

    // Left-out mods: reported while their files are unchanged, forgotten once they change.
    {
        std::map<std::string, mods::Exclusion, std::less<>> exclusions;
        exclusions["Deep_Mod"] = {mods::mod_fingerprint(mods / L"Deep_Mod"), "sdk", {"levels/game/x: damaged"}};
        mods::write_exclusions(mods, exclusions);
        const auto read_back = mods::read_exclusions(mods);
        check(read_back.size() == 1 && read_back.at("Deep_Mod").sdk == "sdk" &&
                  read_back.at("Deep_Mod").problems == std::vector<std::string>{"levels/game/x: damaged"},
              "Exclusions round-trip");
        const auto listed = mods::scan_mods(game);
        check(listed.excluded.contains("Deep_Mod") && listed.excluded.size() == 1, "An unchanged left-out mod is reported");
        write(mods / L"Deep_Mod" / L"new file.txt", "reinstalled");
        check(mods::scan_mods(game).excluded.empty(), "A changed mod is no longer reported as left out");
        mods::write_exclusions(mods, {});
        check(!fs::exists(mods / mods::exclusions_file), "An empty exclusion list removes the file");
    }

    // A broken mods.json still lists the folders, so the manager can repair it.
    write(mods / L"mods.json", R"({"schema":1,"mods":[{"name":"Cool Park"}]})");
    const auto broken = mods::scan_mods(game);
    check(!broken.issue.empty() && broken.entries.size() == 5, "A malformed mods.json is reported, folders still listed");
    mods::save_mod_order(mods, broken.entries);
    check(mods::scan_mods(game).issue.empty(), "Saving repairs a malformed mods.json");

    // A big collection, with the longest names, can be switched off and reordered, and the
    // list reads back. (There was a limit of 64 mods once: past it nothing could be saved, so
    // no mod could be disabled.)
    {
        constexpr std::size_t collection = 300;
        const auto big_game = root / L"big";
        const auto big = launcher_mods::mods_root(big_game);
        for (std::size_t i = 0; i < collection; ++i) {
            auto name = std::to_string(i);
            name = std::string(4 - name.size(), '0') + name + "-";
            name.resize(mods::maximum_mod_name, 'x');
            write(big / name / L"layout.toc", "toc");
        }
        auto many = mods::scan_mods(big_game);
        check(many.issue.empty() && many.entries.size() == collection, "A big Mods folder is listed");
        for (std::size_t i = 0; i < many.entries.size(); i += 3) many.entries[i].enabled = false;
        std::swap(many.entries.front(), many.entries.back());
        std::string refusal;
        try { mods::save_mod_order(big, many.entries); } catch (const std::exception& failure) { refusal = failure.what(); }
        if (!refusal.empty()) std::cerr << "save refused: " << refusal << '\n';
        check(refusal.empty(), "A big mod list can be saved");
        const auto again = mods::scan_mods(big_game);
        check(again.issue.empty() && again.entries.size() == many.entries.size(), "A big mods.json reads back");
        bool same = again.entries.size() == many.entries.size();
        for (std::size_t i = 0; same && i < again.entries.size(); ++i)
            same = again.entries[i].mod.name == many.entries[i].mod.name && again.entries[i].enabled == many.entries[i].enabled;
        check(same, "Every mod keeps its place and whether it loads");
    }

    // Thunderstore packages: manifest.json, icon.png and README.md at the top of the zip.
    {
        const auto store_game = root / L"store";
        fs::create_directories(store_game);
        const auto store = launcher_mods::mods_root(store_game);
        const std::string manifest =
            R"({"name":"Desert_Springs","version_number":"1.2.3","website_url":"","description":"Sand.","dependencies":[]})";
        const auto installed = [&](std::string_view name) -> std::optional<mods::Mod> {
            for (const auto& entry : mods::scan_mods(store_game).entries)
                if (entry.mod.name == name) return entry.mod;
            return std::nullopt;
        };

        // Downloaded from the site: files at the top, the archive named Namespace-Name-Version.
        make_zip(sources / L"Zee-Desert_Springs-1.2.3.zip", {{"manifest.json", manifest}, {"icon.png", "png"},
            {"README.md", "# Desert"}, {"layout.toc", "toc"}, {"Win32/levels/desert.sb", "bundle"}});
        check(install(store, sources / L"Zee-Desert_Springs-1.2.3.zip") == "Zee-Desert_Springs",
              "A downloaded package installs without the version in its folder name");
        check(read(store / L"Zee-Desert_Springs" / L"icon.png") == "png" &&
                  read(store / L"Zee-Desert_Springs" / L"Win32" / L"levels" / L"desert.sb") == "bundle",
              "Package files install with the mod");
        make_zip(sources / L"Map-2.zip", {{"layout.toc", "toc"}});
        check(install(store, sources / L"Map-2.zip") == "Map-2", "Names that merely end in a number keep it");
        // The same download saved again: the browser numbers the copy, " (1)" or "(1)", and so does the
        // folder it is extracted to. It is still that package, not a second mod beside it.
        make_zip(sources / L"Zee-Desert_Springs-1.2.3 (1).zip", {{"manifest.json", manifest}, {"layout.toc", "toc"}});
        std::string copy;
        try { install(store, sources / L"Zee-Desert_Springs-1.2.3 (1).zip"); } catch (const launcher_mods::AlreadyInstalled& existing) {
            copy = existing.name;
        }
        check(copy == "Zee-Desert_Springs", "A package downloaded twice asks to replace the installed one");
        write(sources / L"Zee-Desert_Springs-1.2.3(2)" / L"manifest.json", manifest);
        write(sources / L"Zee-Desert_Springs-1.2.3(2)" / L"layout.toc", "toc");
        check(install(store, sources / L"Zee-Desert_Springs-1.2.3(2)", true) == "Zee-Desert_Springs",
              "A numbered copy's extracted folder installs as the package");

        // The usual packaging mistake: the mod folder zipped inside the package.
        make_zip(sources / L"nested.zip", {{"manifest.json", manifest}, {"icon.png", "png"}, {"README.md", "readme"},
            {"CHANGELOG.md", "log"}, {"DesertSprings/layout.toc", "toc"},
            {"DesertSprings/manifest.json", R"({"name":"Old"})"}, {"DesertSprings/Win32/levels/desert.sb", "bundle"}});
        check(install(store, sources / L"nested.zip") == "DesertSprings",
              "Content in a folder is found past the package's own manifest.json");
        check(read(store / L"DesertSprings" / L"manifest.json") == manifest &&
                  read(store / L"DesertSprings" / L"icon.png") == "png" &&
                  read(store / L"DesertSprings" / L"CHANGELOG.md") == "log" &&
                  read(store / L"DesertSprings" / L"Win32" / L"levels" / L"desert.sb") == "bundle",
              "Package files at the top follow the mod in and replace its own copies");
        check(!fs::exists(store / L"DesertSprings" / L"DesertSprings"), "The wrapper folder is not kept");

        // A package only replaces the nested metadata files it actually supplies.
        const std::vector<std::pair<std::string, std::string>> partial_package{
            {"manifest.json", manifest}, {"rEaDmE.md", "package readme"},
            {"Partial/layout.toc", "toc"}, {"Partial/manifest.json", R"({"name":"Old"})"},
            {"Partial/README.md", "old readme"}, {"Partial/icon.png", "nested icon"},
            {"Partial/CHANGELOG.md", "nested changelog"}};
        make_zip(sources / L"partial.zip", partial_package);
        const auto folder_package = sources / L"partial-folder";
        for (const auto& [name, data] : partial_package) write(folder_package / name, data);
        for (const auto& source : {sources / L"partial.zip", folder_package}) {
            check(install(store, source, true) == "Partial", "Partial packages install from zips and folders");
            check(read(store / L"Partial" / L"manifest.json") == manifest &&
                      read(store / L"Partial" / L"README.md") == "package readme",
                  "Present package files replace nested copies regardless of filename case");
            check(read(store / L"Partial" / L"icon.png") == "nested icon" &&
                      read(store / L"Partial" / L"CHANGELOG.md") == "nested changelog",
                  "Nested metadata survives when the package has no replacement");
        }

        // What the launcher's Thunderstore installs ask for.
        launcher_mods::InstallOptions options;
        options.folder = "Zee-Desert_Springs";
        options.author = "Zee";
        options.require_content = true;
        std::atomic<bool> cancel{};
        check(launcher_mods::install(store, sources / L"nested.zip", true, {}, cancel, options) == "Zee-Desert_Springs",
              "The package's own folder name wins");
        const auto desert = installed("Zee-Desert_Springs");
        check(desert && desert->author == "Zee" && desert->version == "1.2.3" && desert->title == "Desert_Springs" &&
                  desert->provides_layout,
              "The team becomes the author and the manifest gives the version");

        make_zip(sources / L"authored.zip", {{"manifest.json", R"({"name":"Park","author":"Someone","version_number":"1.0.0"})"},
            {"icon.png", "png"}, {"README.md", "readme"}, {"parks/bam.park.json", "{}"}});
        options.folder = "Team-Park";
        check(launcher_mods::install(store, sources / L"authored.zip", true, {}, cancel, options) == "Team-Park",
              "A park package installs");
        const auto park = installed("Team-Park");
        check(park && park->author == "Someone" && park->park_maps == std::vector<std::string>{"bam"},
              "An author the manifest already names is kept");

        make_zip(sources / L"empty.zip", {{"manifest.json", manifest}, {"icon.png", "png"}, {"README.md", "readme"}});
        options.folder = "Team-Empty";
        check(error_of([&] { launcher_mods::install(store, sources / L"empty.zip", true, {}, cancel, options); })
                      .find("nothing for ReSkate to load") != std::string::npos &&
                  !fs::exists(store / L"Team-Empty"),
              "Thunderstore installs refuse a package with nothing to load");
        check(install(store, sources / L"empty.zip") == "empty", "A plain install still takes a description-only mod");
        make_zip(sources / L"empty-list.zip", {{"manifest.json", R"({"name":"Nothing","dependencies":[]})"}});
        options.folder = "Team-Empty_List";
        check(error_of([&] { launcher_mods::install(store, sources / L"empty-list.zip", true, {}, cancel, options); })
                      .find("plugins and mod packs") != std::string::npos &&
                  !fs::exists(store / L"Team-Empty_List"),
              "An empty dependencies list is not a mod pack, and the refusal names plugins and packs");

        // A plugin-only package: reskate-plugin.json is something to load, at the top or one folder down.
        make_zip(sources / L"plugin.zip", {{"manifest.json", manifest}, {"icon.png", "png"}, {"README.md", "readme"},
            {"reskate-plugin.json", R"({"api":1})"}, {"main.luau", "-- plugin"}});
        options.folder = "Team-Plugin";
        check(launcher_mods::install(store, sources / L"plugin.zip", true, {}, cancel, options) == "Team-Plugin" &&
                  read(store / L"Team-Plugin" / L"main.luau") == "-- plugin" &&
                  read(store / L"Team-Plugin" / L"icon.png") == "png",
              "Thunderstore installs take a plugin-only package");
        make_zip(sources / L"nested-plugin.zip", {{"manifest.json", manifest}, {"icon.png", "png"}, {"README.md", "readme"},
            {"Plugin/reskate-plugin.json", R"({"api":1})"}, {"Plugin/main.luau", "-- nested"}});
        options.folder = "Team-Nested_Plugin";
        check(launcher_mods::install(store, sources / L"nested-plugin.zip", true, {}, cancel, options) == "Team-Nested_Plugin" &&
                  read(store / L"Team-Nested_Plugin" / L"reskate-plugin.json") == R"({"api":1})" &&
                  read(store / L"Team-Nested_Plugin" / L"main.luau") == "-- nested" &&
                  read(store / L"Team-Nested_Plugin" / L"icon.png") == "png" &&
                  read(store / L"Team-Nested_Plugin" / L"README.md") == "readme" &&
                  !fs::exists(store / L"Team-Nested_Plugin" / L"Plugin"),
              "A plugin one folder down is the mod, and the package files follow it in");
        const auto plugin_manifest = read(store / L"Team-Nested_Plugin" / L"manifest.json");
        check(plugin_manifest.find("Desert_Springs") != std::string::npos && plugin_manifest.find(R"("Zee")") != std::string::npos,
              "The carried manifest.json gets the team as author");

        // A mod pack: nothing of its own to load, only dependencies the launcher installs first.
        make_zip(sources / L"modpack.zip", {
            {"manifest.json", R"({"name":"Pack","version_number":"1.0.0","dependencies":["Zee-Desert_Springs-1.2.3"]})"},
            {"icon.png", "png"}, {"README.md", "readme"}});
        options.folder = "Team-Pack";
        check(launcher_mods::install(store, sources / L"modpack.zip", true, {}, cancel, options) == "Team-Pack" &&
                  read(store / L"Team-Pack" / L"icon.png") == "png",
              "Thunderstore installs take a mod pack that only lists dependencies");
        const auto pack = installed("Team-Pack");
        check(pack && pack->author == "Zee" && pack->version == "1.0.0", "A mod pack is listed with its team as author");
    }

    // A built-in pack in ReSkate's own format unpacks to exactly its files (a name with spaces
    // included), and one with a path that leaves its folder unpacks nothing.
    {
        const auto pack = [](const std::vector<std::pair<std::string, std::string>>& files) {
            std::string plain(mods::builtin_pack::magic.begin(), mods::builtin_pack::magic.end());
            const auto put = [&](auto value) { plain.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
            put(static_cast<std::uint32_t>(files.size()));
            for (const auto& [name, bytes] : files) {
                put(static_cast<std::uint16_t>(name.size()));
                plain += name;
                put(static_cast<std::uint64_t>(bytes.size()));
            }
            for (const auto& file : files) plain += file.second;
            std::vector<unsigned char> packed(ZSTD_compressBound(plain.size()));
            packed.resize(ZSTD_compress(packed.data(), packed.size(), plain.data(), plain.size(), 19));
            return packed;
        };
        const auto target = root / L"builtin" / L"good";
        std::string issue;
        const auto good = pack({{"layout.toc", "toc"}, {"sounds/body/Body Impact 1.wav", "RIFF"}, {"decks/wide/layout.toc", "deck"}});
        check(mods::unpack_builtin_pack(good, target, issue) && issue.empty() && read(target / L"layout.toc") == "toc" &&
                  read(target / L"sounds" / L"body" / L"Body Impact 1.wav") == "RIFF" && read(target / L"decks" / L"wide" / L"layout.toc") == "deck",
              "A built-in pack unpacks to its files");
        const auto bad_target = root / L"builtin" / L"bad";
        check(!mods::unpack_builtin_pack(pack({{"../escape.txt", "x"}}), bad_target, issue) && !issue.empty() &&
                  !fs::exists(root / L"builtin" / L"escape.txt"),
              "A built-in pack may not write outside its folder");
        auto cut = good;
        cut.resize(cut.size() / 2);
        check(!mods::unpack_builtin_pack(cut, root / L"builtin" / L"cut", issue), "A cut-short built-in pack is refused");
        // The packs this build made (RESKATE_BUILTIN_PACKS: their folder), each unpacked whole.
        std::wstring built(32768, L'\0');
        built.resize(GetEnvironmentVariableW(L"RESKATE_BUILTIN_PACKS", built.data(), static_cast<DWORD>(built.size())));
        if (!built.empty()) {
            for (const auto& file : fs::directory_iterator(fs::path(built))) {
                if (file.path().extension() != L".rskpack") continue;
                std::ifstream in(file.path(), std::ios::binary);
                const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
                const auto out = root / L"builtin" / file.path().stem();
                std::size_t count{};
                std::uintmax_t size{};
                const bool ok = mods::unpack_builtin_pack(bytes, out, issue);
                for (const auto& entry : fs::recursive_directory_iterator(out))
                    if (entry.is_regular_file()) { ++count; size += entry.file_size(); }
                std::cout << "  " << file.path().filename().string() << ": " << (ok ? "unpacked " : "FAILED ") << count << " files, "
                          << size << " bytes" << (ok ? "" : " (" + issue + ")") << '\n';
                check(ok, "A built-in pack this build made unpacks");
            }
        }
    }

    // A retired mod (the deprecated first Board Break) is left out by ReSkate; every other mod is the player's.
    {
        const auto store = root / L"retired" / L"Mods";
        fs::create_directories(store);
        check(mods::kept_by_reskate(store, "fourth_studio-board_break") && mods::kept_by_reskate(store, "Fourth_Studio-Board_Break") &&
                  !mods::kept_by_reskate(store, "Fourth_Studio-Road_Rash") && !mods::kept_by_reskate(store, "Someone-Other_Mod") &&
                  !mods::kept_by_reskate(store, ""),
              "Only a retired mod is left out");
    }

    // A mod pack's dependencies: only what its install brought in (brought-in.json), and nothing another mod needs.
    {
        const auto packs = root / L"pack-mods";
        const auto manifest = [&](const char* folder, const char* dependencies) {
            write(packs / folder / "manifest.json",
                  std::string(R"({"name":"x","version_number":"1.0.0","dependencies":)") + dependencies + "}");
        };
        manifest("Me-Pack", R"(["Team-A-1.0.0","Team-B-2.0.0","Team-Had-1.0.0"])");
        manifest("Team-A", R"(["Team-C-1.0.0"])");
        manifest("Team-B", "[]");
        manifest("Team-C", "[]");
        manifest("Team-Had", "[]");
        manifest("Me-Other", R"(["team-b-2.0.0"])");
        manifest("Team-D", "[]");
        const std::vector<std::string> all{"Team-D", "Team-Had", "Team-C", "Me-Other", "Team-B", "Team-A", "Me-Pack"};
        // Uninstalling several stops at the first that is no mod folder here, before anything goes.
        // (One that goes is moved to the Recycle Bin, which a test does not fill.)
        {
            std::string why;
            check(launcher_mods::remove_many(packs, {"..\\Team-D", "Team-D"}, why).empty() && why.find("not a mod folder") != std::string::npos &&
                      fs::is_directory(packs / L"Team-D"),
                  "A name that is no mod folder stops the uninstall before the mods after it");
            check(launcher_mods::remove_many(packs, {"Team-Gone", "Team-D"}, why).empty() && why.find("not installed") != std::string::npos &&
                      fs::is_directory(packs / L"Team-D"),
                  "A mod that is not installed stops the uninstall before the mods after it");
            check(launcher_mods::remove_many(packs, {}, why).empty() && why.empty(), "Uninstalling nothing is not a failure");
        }
        check(launcher_mods::orphaned_dependencies(packs, {"Me-Pack"}, all).empty(), "A pack with no record offered mods");
        // Team-Had was installed before the pack: its install brought in A, B and C only.
        launcher_mods::record_brought_in(packs, "Me-Pack", {"Team-A", "Team-C"});
        launcher_mods::record_brought_in(packs, "me-pack", {"Team-B", "Team-A"});
        check(launcher_mods::brought_in(packs, "Me-Pack") == std::vector<std::string>{"Team-A", "Team-C", "Team-B"},
              "What a pack brought in was not kept, or kept twice");
        check(launcher_mods::orphaned_dependencies(packs, {"Me-Pack"}, all) == std::vector<std::string>{"Team-C", "Team-A"},
              "A pack's brought-in mods were not offered, or one another mod needs (or the player had) was");
        check(launcher_mods::orphaned_dependencies(packs, {"Me-Pack", "Me-Other"}, all) ==
                  std::vector<std::string>{"Team-C", "Team-B", "Team-A"},
              "A brought-in mod only removed mods need was not offered");
        check(launcher_mods::orphaned_dependencies(packs, {"Team-D"}, all).empty(), "A mod that brought nothing in offered some");
        check(launcher_mods::orphaned_dependencies(packs, {"Me-Pack", "Team-A"}, all) == std::vector<std::string>{"Team-C"},
              "A brought-in mod removed already was offered again");
        launcher_mods::forget_brought_in(packs, {"me-pack"});
        check(launcher_mods::brought_in(packs, "Me-Pack").empty(), "An uninstalled pack's record was kept");
        // A dependency with a name longer than a folder's is installed cut, as thunderstore::folder_for has it.
        const std::string long_name = "Team-" + std::string(70, 'x');
        manifest("Me-Long", (R"([")" + long_name + R"(-1.0.0"])").c_str());
        launcher_mods::record_brought_in(packs, "Me-Long", {long_name.substr(0, 64)});
        check(launcher_mods::orphaned_dependencies(packs, {"Me-Long"}, {"Me-Long", long_name.substr(0, 64)}) ==
                  std::vector<std::string>{long_name.substr(0, 64)},
              "A dependency with a long name was not matched to its cut folder");
    }

    {
        // What the mods give the game's data, for emptying the game's shader cache when it changes: the mods
        // with a layout, in load order, with their files, and the variants in play.
        const auto park = root / L"signature" / L"Park", skin = root / L"signature" / L"Skin";
        write(park / L"layout.toc", "toc");
        write(skin / L"layout.toc", "toc");
        const std::vector<launcher_mods::DataMod> both{{"Park", park}, {"Skin", skin}}, swapped{{"Skin", skin}, {"Park", park}};
        const auto before = launcher_mods::game_data_signature(both, {});
        check(before == launcher_mods::game_data_signature(both, {}), "The same mods give the same signature");
        check(before != launcher_mods::game_data_signature(swapped, {}), "Another load order is another signature");
        check(before != launcher_mods::game_data_signature({{"Park", park}}, {}), "A mod taken out is another");
        check(before != launcher_mods::game_data_signature(both, {{"Skin", "red"}}), "Another variant is another");
        write(skin / L"Win32" / L"skin.sb", "bundle");
        check(before != launcher_mods::game_data_signature(both, {}), "A mod's files changing is another");
        mods::Catalog catalog;
        catalog.mods = {{.name = "Park", .directory = park, .provides_layout = true}};
        catalog.variants_in_play = {{"Decks", "red"}};
        catalog.board_shapes = {{.owner = "Decks", .variant = "red"}, {.owner = "Decks", .variant = "blue"}};
        const auto red = launcher_mods::game_data_signature(catalog);
        catalog.variants_in_play["Decks"] = "blue";
        check(red == launcher_mods::game_data_signature(catalog), "Another board shape chosen gives the same signature");
        catalog.mods.push_back({.name = "Shape", .directory = skin, .provides_layout = true});
        check(red != launcher_mods::game_data_signature(catalog), "An added shape mod is another");
        catalog.board_shapes.clear();
        const auto blue = launcher_mods::game_data_signature(catalog);
        catalog.variants_in_play["Decks"] = "red";
        check(blue != launcher_mods::game_data_signature(catalog), "Without board shapes, another variant is another");
        // Emptying the cache: everything in it goes, the folder stays.
        const auto cache = root / L"cache";
        write(cache / L"6803938.PcDx12", "shaders");
        write(cache / L"nested" / L"cache.manifest", "manifest");
        check(launcher_mods::empty_folder(cache).empty() && fs::is_directory(cache) && fs::is_empty(cache), "The shader cache is emptied, its folder kept");
        check(launcher_mods::empty_folder(root / L"no such folder").empty(), "No cache folder is nothing to do");
        check(launcher_mods::game_shader_cache().filename() == L"cache" &&
                  launcher_mods::game_shader_cache().parent_path().filename() == L"Skate",
              "The game's shader cache is ReSkate's own, under Game/Skate");
    }

    // An antivirus opens the files of a fresh unpack to scan them, and Windows will not rename a folder
    // while a file in it is open: the install's last move waits a scan out instead of failing.
    {
        const auto scanned_mods = root / L"scanned" / L"Mods";
        // Opens the unpacked file once the unpack is done, as a scan does, and lets it go `release_ms`
        // later (or only once the install has given up, when that is negative). The install reports
        // 1.0 just before its last move; if it ever stops doing so, the held_* checks below fail.
        const auto install_scanned = [&](const fs::path& source, bool replace, int release_ms) {
            HANDLE held = INVALID_HANDLE_VALUE;
            std::thread scan;
            std::atomic<bool> cancel{};
            const auto failure = error_of([&] {
                launcher_mods::install(scanned_mods, source, replace, [&](float fraction) {
                    if (fraction < 1.f || held != INVALID_HANDLE_VALUE) return;
                    held = CreateFileW(staged_file(scanned_mods, L"Scanned Mod", L"layout.toc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (held != INVALID_HANDLE_VALUE && release_ms >= 0)
                        scan = std::thread([held, release_ms] { Sleep(static_cast<DWORD>(release_ms)); CloseHandle(held); });
                }, cancel);
            });
            if (scan.joinable()) scan.join();
            else if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
            return std::pair(held != INVALID_HANDLE_VALUE, failure);
        };
        make_zip(sources / L"scanned-v1.zip", {{"Scanned Mod/layout.toc", "v1"}});
        make_zip(sources / L"scanned-v2.zip", {{"Scanned Mod/layout.toc", "v2"}});
        make_zip(sources / L"scanned-v3.zip", {{"Scanned Mod/layout.toc", "v3"}});
        const auto [held_new, new_failure] = install_scanned(sources / L"scanned-v1.zip", false, 300);
        if (!new_failure.empty()) std::cerr << "  (" << new_failure << ")\n";
        check(held_new && new_failure.empty() && read(scanned_mods / L"Scanned Mod" / L"layout.toc") == "v1" &&
                  !fs::exists(scanned_mods / L".reskate-install"),
              "A new mod goes in once the scan of its unpacked files is over");
        const auto [held_update, update_failure] = install_scanned(sources / L"scanned-v2.zip", true, 300);
        if (!update_failure.empty()) std::cerr << "  (" << update_failure << ")\n";
        check(held_update && update_failure.empty() && read(scanned_mods / L"Scanned Mod" / L"layout.toc") == "v2" &&
                  !fs::exists(scanned_mods / L".reskate-install"),
              "An update goes in once the scan of its unpacked files is over");
        install(scanned_mods, sources / L"scanned-v2.zip", true);
        const auto [held_stuck, stuck_failure] = install_scanned(sources / L"scanned-v3.zip", true, -1);
        check(held_stuck && stuck_failure.find("Could not move the mod into the Mods folder") != std::string::npos &&
                  read(scanned_mods / L"Scanned Mod" / L"layout.toc") == "v2",
              "A file that stays open still fails the install, and the installed copy stays as it was");
        check(install(scanned_mods, sources / L"scanned-v3.zip", true) == "Scanned Mod" &&
                  read(scanned_mods / L"Scanned Mod" / L"layout.toc") == "v3" && !fs::exists(scanned_mods / L".reskate-install"),
              "Once nothing holds it, the same update goes in and nothing is left behind");
    }

    // Changes the game cannot make while it holds a mod's files: they wait for the next start.
    {
        const auto waiting_mods = root / L"waiting" / L"Mods";
        make_zip(sources / L"held-v1.zip", {{"Held Mod/layout.toc", "v1"}});
        make_zip(sources / L"held-v2.zip", {{"Held Mod/layout.toc", "v2"}});
        check(install(waiting_mods, sources / L"held-v1.zip") == "Held Mod", "pending: the first copy installs");
        auto held = CreateFileW((waiting_mods / L"Held Mod" / L"layout.toc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(!error_of([&] { install(waiting_mods, sources / L"held-v2.zip", true); }).empty(), "pending: a copy in use cannot be replaced now");
        std::atomic<bool> cancel{};
        check(launcher_mods::install_later(waiting_mods, sources / L"held-v2.zip", {}, cancel) == "Held Mod", "pending: the update is kept for later");
        auto waiting = launcher_mods::pending(waiting_mods);
        check(waiting.updates == std::vector<std::string>{"Held Mod"} && waiting.removals.empty(), "pending: the update is what waits");
        check(read(waiting_mods / L"Held Mod" / L"layout.toc") == "v1", "pending: the copy in use is untouched");
        check(dingosdk::mods::scan_mods(waiting_mods.parent_path()).entries.size() == 1, "pending: the waiting copy is not a mod of its own");
        const auto still_held = launcher_mods::apply_pending(waiting_mods);
        check(still_held.size() == 1 && still_held.front().find("waits") != std::string::npos &&
                  read(waiting_mods / L"Held Mod" / L"layout.toc") == "v1" && launcher_mods::pending(waiting_mods).updates.size() == 1,
              "pending: while the game still holds it, the update keeps waiting and the old copy stays");
        CloseHandle(held);
        const auto applied = launcher_mods::apply_pending(waiting_mods);
        check(applied.size() == 1 && read(waiting_mods / L"Held Mod" / L"layout.toc") == "v2", "pending: at the next start the update goes in");
        check(!fs::exists(waiting_mods / launcher_mods::pending_folder), "pending: nothing is left behind once it is all done");
        check(launcher_mods::apply_pending(waiting_mods).empty(), "pending: nothing waiting is nothing to do");

        launcher_mods::remove_later(waiting_mods, "held mod");
        launcher_mods::remove_later(waiting_mods, "Held Mod");
        waiting = launcher_mods::pending(waiting_mods);
        check(waiting.removals == std::vector<std::string>{"held mod"} && waiting.updates.empty(), "pending: an uninstall waits, once, its name spelt in any case");
        check(launcher_mods::install_later(waiting_mods, sources / L"held-v1.zip", {}, cancel) == "Held Mod" &&
                  launcher_mods::pending(waiting_mods).removals.empty(),
              "pending: installing it again takes back the uninstall, its name spelt in any case");
        launcher_mods::remove_later(waiting_mods, "Held Mod");
        waiting = launcher_mods::pending(waiting_mods);
        check(waiting.updates.empty() && waiting.removals.size() == 1, "pending: uninstalling it takes back the update");
        check(!error_of([&] { launcher_mods::remove_later(waiting_mods, "..\\elsewhere"); }).empty(), "pending: only mod folder names are uninstalled");
        // (A mod to uninstall that is gone already is simply dropped; the Recycle Bin is not tried here.)
        launcher_mods::remove_later(waiting_mods, "Never Installed");
        fs::remove_all(waiting_mods / L"Held Mod");
        launcher_mods::apply_pending(waiting_mods);
        check(!fs::exists(waiting_mods / launcher_mods::pending_folder), "pending: uninstalls of mods already gone are dropped");
        // The start drops a waiting update whose mod is gone (uninstalled after it was put aside), so one is put aside only
        // for a mod that is installed.
        check(error_of([&] { launcher_mods::install_later(waiting_mods, sources / L"held-v2.zip", {}, cancel); }).find("is not installed") != std::string::npos &&
                  launcher_mods::pending(waiting_mods).updates.empty() && !fs::exists(waiting_mods / launcher_mods::pending_folder),
              "pending: an update of a mod that is not installed is refused, and nothing waits");
    }

    // A change waiting for the next start, and the player's own install or uninstall of that mod made before that
    // start (in the launcher, or in game once the mod is let go). What was asked for last is what happens: that start
    // moved an older waiting copy over a newer install, uninstalled a mod installed again, and put back one uninstalled.
    // Each case has a Mods folder of its own.
    {
        for (const auto* version : {"v1", "v2", "v3"})
            make_zip(sources / (L"taken-" + std::wstring(version, version + 2) + L".zip"), {
                {"Taken Mod/manifest.json", std::string(R"({"name":"Taken_Mod","version_number":")") + version + R"("})"},
                {"Taken Mod/layout.toc", version}, {std::string("Taken Mod/") + version + "-only.txt", version}});
        struct Case {
            fs::path root, mods, queue, installed;
        };
        const auto make_case = [&](const wchar_t* name) {
            Case at;
            at.root = root / L"taken-back" / name;
            at.mods = at.root / L"Mods";
            at.queue = at.mods / launcher_mods::pending_folder;
            at.installed = at.mods / L"Taken Mod";
            return at;
        };
        std::atomic<bool> cancel{};
        const auto hold = [](const fs::path& file) {
            return CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        };
        const auto nothing_waits = [](const Case& at) {
            const auto left = launcher_mods::pending(at.mods);
            return left.updates.empty() && left.removals.empty() && !fs::exists(at.queue);
        };
        // v1 installed, and the update to `zip` put aside in game for the next start.
        const auto update_waits = [&](const Case& at, const wchar_t* zip) {
            return install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" &&
                   launcher_mods::install_later(at.mods, sources / zip, {}, cancel) == "Taken Mod" &&
                   launcher_mods::pending(at.mods).updates == std::vector<std::string>{"Taken Mod"};
        };

        {
            const auto at = make_case(L"newer");
            check(update_waits(at, L"taken-v2.zip"), "taken back, newer: an update of the mod waits for the next start");
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && read(at.installed / L"layout.toc") == "v3",
                  "taken back, newer: a newer copy is installed before that start");
            check(nothing_waits(at), "taken back, newer: the older update is taken back with it");
            check(launcher_mods::apply_pending(at.mods).empty() && read(at.installed / L"layout.toc") == "v3" && !fs::exists(at.installed / L"v2-only.txt"),
                  "taken back, newer: the next start leaves the newer copy as it is");
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && nothing_waits(at) &&
                      launcher_mods::apply_pending(at.mods).empty() && read(at.installed / L"layout.toc") == "v3",
                  "taken back, newer: a second install with nothing waiting, and its start, change nothing more");
        }
        {
            const auto at = make_case(L"again");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "taken back, installed again: the mod is installed");
            launcher_mods::remove_later(at.mods, "taken mod");
            check(launcher_mods::pending(at.mods).removals.size() == 1, "taken back, installed again: an uninstall waits for the next start");
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && nothing_waits(at),
                  "taken back, installed again: installing it takes the uninstall back, its name spelt in any case");
            // (Only once nothing waits: a start that still uninstalled it would fill the Recycle Bin, which a test does not.)
            if (nothing_waits(at))
                check(launcher_mods::apply_pending(at.mods).empty() && read(at.installed / L"layout.toc") == "v3",
                      "taken back, installed again: the next start does not uninstall it");
        }
        {
            const auto at = make_case(L"uninstalled");
            check(update_waits(at, L"taken-v2.zip"), "taken back, uninstalled: an update waits");
            fs::rename(at.installed, at.root / L"Uninstalled");   // (the launcher's uninstall moves it to the Recycle Bin)
            const auto gone = launcher_mods::apply_pending(at.mods);
            check(!fs::exists(at.installed) && gone.size() == 1 && gone.front().find("was dropped") != std::string::npos &&
                      gone.front().find("no longer installed") != std::string::npos,
                  "taken back, uninstalled: the next start does not put the mod back, and its line says why");
            check(nothing_waits(at) && launcher_mods::apply_pending(at.mods).empty() && !fs::exists(at.installed),
                  "taken back, uninstalled: nothing waits after it, and the start after does nothing");
        }
        {
            // A file of the waiting copy open at that start: the copy stays whole in the queue, never cut short
            // (v2-only.txt comes after manifest.json, so a delete in place would take the manifest first).
            const auto at = make_case(L"uninstalled-held");
            check(update_waits(at, L"taken-v2.zip"), "taken back, uninstalled and held open: an update waits");
            fs::rename(at.installed, at.root / L"Uninstalled");
            const auto held = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
            check(held != INVALID_HANDLE_VALUE, "taken back, uninstalled and held open: a file of the waiting copy is open");
            const auto first = launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(!fs::exists(at.installed) && first.size() == 1 && first.front().find("no longer installed") != std::string::npos &&
                      fs::exists(at.queue / L"Taken Mod" / L"manifest.json") && launcher_mods::pending(at.mods).updates.size() == 1,
                  "taken back, uninstalled and held open: the mod is not put back, and the copy waits whole");
            const auto second = launcher_mods::apply_pending(at.mods);
            check(!fs::exists(at.installed) && second.size() == 1 && second.front().find("was dropped") != std::string::npos && nothing_waits(at),
                  "taken back, uninstalled and held open: once it is closed, the next start drops it");
        }
        {
            // An install while a file of the waiting copy is open is refused before anything changes: going in, it
            // would leave that copy to be moved over it at the next start.
            const auto at = make_case(L"install-held");
            check(update_waits(at, L"taken-v2.zip"), "taken back, held open: an update waits");
            const auto held = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
            const auto refused = error_of([&] { install(at.mods, sources / L"taken-v3.zip", true); });
            CloseHandle(held);
            check(refused.find("is in use") != std::string::npos && refused.find("Taken Mod") != std::string::npos &&
                      read(at.installed / L"layout.toc") == "v1" && fs::exists(at.queue / L"Taken Mod" / L"manifest.json") &&
                      launcher_mods::pending(at.mods).updates.size() == 1 && !fs::exists(at.mods / L".reskate-install"),
                  "taken back, held open: the install is refused, and the copy installed and the update waiting stay as they were");
            bool typed = false;
            const auto again = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
            try { install(at.mods, sources / L"taken-v3.zip", true); } catch (const launcher_mods::WaitingChangeInUse&) { typed = true; } catch (...) {}
            CloseHandle(again);
            check(typed, "taken back, held open: the refusal is its own kind, which the in-game Mod Manager shows rather than putting the update aside");
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && read(at.installed / L"layout.toc") == "v3" && nothing_waits(at),
                  "taken back, held open: once it is closed, the install goes in and takes the update back");
        }
        {
            // An install that fails at its last move (a file of the unpacked copy stays open) leaves what waited waiting.
            const auto at = make_case(L"failed");
            const auto install_stuck = [&] {
                HANDLE stuck = INVALID_HANDLE_VALUE;
                const auto failure = error_of([&] {
                    launcher_mods::install(at.mods, sources / L"taken-v3.zip", true, [&](float fraction) {
                        if (fraction >= 1.f && stuck == INVALID_HANDLE_VALUE) stuck = hold(staged_file(at.mods, L"Taken Mod", L"layout.toc"));
                    }, cancel);
                });
                if (stuck != INVALID_HANDLE_VALUE) CloseHandle(stuck);
                return failure.find("Could not move the mod into the Mods folder") != std::string::npos && read(at.installed / L"layout.toc") == "v1";
            };
            check(update_waits(at, L"taken-v2.zip") && install_stuck() && launcher_mods::pending(at.mods).updates == std::vector<std::string>{"Taken Mod"} &&
                      read(at.queue / L"Taken Mod" / L"layout.toc") == "v2" && fs::exists(at.queue / L"Taken Mod" / L"v2-only.txt") &&
                      !fs::exists(at.queue / L".refused"),
                  "taken back, failed install: the update that waited waits again, whole");
            launcher_mods::remove_later(at.mods, "Taken Mod");
            check(install_stuck() && launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                  "taken back, failed install: so does an uninstall");
        }
        {
            // Left over from an earlier start (a refused or dropped copy that could not be deleted then): no matter.
            const auto at = make_case(L"leftovers");
            write(at.queue / L".refused" / L"Taken Mod" / L"left.txt", "left");
            check(update_waits(at, L"taken-v2.zip") && install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" &&
                      read(at.installed / L"layout.toc") == "v3" && nothing_waits(at),
                  "taken back, leftovers: an earlier start's leftover in the queue does not stop it, and goes with it");
        }
        {
            // The same leftover with a file of it still open: it cannot be deleted, but it is no reason to call the copy that
            // waits now in use. The next start deletes it.
            const auto at = make_case(L"leftovers-held");
            write(at.queue / L".refused" / L"Taken Mod" / L"left.txt", "left");
            const auto held = hold(at.queue / L".refused" / L"Taken Mod" / L"left.txt");
            bool installed = update_waits(at, L"taken-v2.zip");
            try { installed = installed && install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod"; } catch (...) { installed = false; }
            const auto left = launcher_mods::pending(at.mods);
            CloseHandle(held);
            check(installed && read(at.installed / L"layout.toc") == "v3" && left.updates.empty() && left.removals.empty(),
                  "taken back, leftovers held open: an earlier start's leftover that cannot go does not stop the install");
            check(launcher_mods::apply_pending(at.mods).empty() && nothing_waits(at) && read(at.installed / L"layout.toc") == "v3",
                  "taken back, leftovers held open: the next start deletes it and leaves the install as it is");
        }
        {
            // The Mods page's Fix for a skipped folder puts a mod into its folder too, without an install. An update waits,
            // the mod is uninstalled, and Fix moves a copy of it, found in a folder of its own, into the empty folder.
            const auto at = make_case(L"fix-skipped");
            check(update_waits(at, L"taken-v2.zip"), "taken back, skipped folder fixed: an update waits");
            fs::rename(at.installed, at.root / L"Uninstalled");
            write(at.mods / L"Holder" / L"Taken Mod" / L"manifest.json", R"({"name":"Taken_Mod","version_number":"3.0.0"})");
            write(at.mods / L"Holder" / L"Taken Mod" / L"layout.toc", "fixed");
            const auto held = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
            bool typed = false;
            std::string refused;
            try { launcher_mods::fix_skipped(at.mods, "Holder"); } catch (const launcher_mods::WaitingChangeInUse& failure) {
                typed = true;
                refused = failure.what();
            } catch (...) {}
            CloseHandle(held);
            check(typed && refused.find("is in use") != std::string::npos && !fs::exists(at.installed) &&
                      read(at.mods / L"Holder" / L"Taken Mod" / L"layout.toc") == "fixed" && launcher_mods::pending(at.mods).updates.size() == 1,
                  "taken back, skipped folder fixed: with a file of the waiting copy open, Fix is refused and nothing moves");
            std::string fixed;
            try { fixed = launcher_mods::fix_skipped(at.mods, "Holder"); } catch (...) {}
            check(fixed == "Taken Mod" && read(at.installed / L"layout.toc") == "fixed" && nothing_waits(at),
                  "taken back, skipped folder fixed: once it is closed, Fix moves the mod in and takes the update back");
            check(launcher_mods::apply_pending(at.mods).empty() && read(at.installed / L"layout.toc") == "fixed" && !fs::exists(at.installed / L"v2-only.txt"),
                  "taken back, skipped folder fixed: the next start leaves the mod Fix moved in as it is");
        }
        {
            // Replace (a newer second copy for the installed one) takes the update back before the installed copy goes to the
            // Recycle Bin, so a waiting copy in use stops it with nothing changed. (Only that refusal is run here: Replace
            // itself fills the Recycle Bin. A file of the installed copy is held open too, so a build without the take-back
            // cannot send it there either.)
            const auto at = make_case(L"replace-skipped");
            check(update_waits(at, L"taken-v2.zip"), "taken back, replaced by a skipped copy: an update waits");
            write(at.mods / L"Taken Mod-3.0.0 (1)" / L"manifest.json", R"({"name":"Taken_Mod","version_number":"3.0.0"})");
            write(at.mods / L"Taken Mod-3.0.0 (1)" / L"layout.toc", "copy");
            const auto held = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
            const auto installed_held = hold(at.installed / L"layout.toc");
            bool typed = false;
            try { launcher_mods::replace_with_skipped(at.mods, offered_row(at.mods, "Taken Mod-3.0.0 (1)")); } catch (const launcher_mods::WaitingChangeInUse&) { typed = true; } catch (...) {}
            CloseHandle(installed_held);
            CloseHandle(held);
            check(typed && read(at.installed / L"layout.toc") == "v1" && read(at.mods / L"Taken Mod-3.0.0 (1)" / L"layout.toc") == "copy" &&
                      fs::exists(at.queue / L"Taken Mod" / L"manifest.json") && launcher_mods::pending(at.mods).updates.size() == 1,
                  "taken back, replaced by a skipped copy: with a file of the waiting copy open, Replace is refused before the installed copy goes anywhere");
        }
        {
            // The list of mods to uninstall held open (an editor, an antivirus) while the mod is installed again: the
            // uninstall can be neither read nor taken back. Read as empty, or its delete let go, the install went in and the
            // start still uninstalled the mod. The install is refused with nothing changed, and goes in once the list is
            // closed. One uninstall waiting (the list deleted) and two (the list rewritten) fail apart, so both are run.
            const auto held_list = [&](const wchar_t* name, DWORD share, const std::vector<std::string>& others) {
                const auto at = make_case(name);
                bool ok = install(at.mods, sources / L"taken-v1.zip") == "Taken Mod";
                launcher_mods::remove_later(at.mods, "Taken Mod");
                for (const auto& other : others) launcher_mods::remove_later(at.mods, other);
                auto all = std::vector<std::string>{"Taken Mod"};
                all.insert(all.end(), others.begin(), others.end());
                const auto list = at.queue / L"remove.txt";
                const auto held = CreateFileW(list.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                ok = ok && held != INVALID_HANDLE_VALUE;
                bool typed = false;
                std::string refused;
                try {
                    install(at.mods, sources / L"taken-v3.zip", true);
                } catch (const launcher_mods::WaitingChangeInUse& failure) {
                    typed = true;
                    refused = failure.what();
                } catch (const std::exception& failure) {
                    refused = failure.what();
                }
                CloseHandle(held);
                ok = ok && typed && refused.find("list of mods to uninstall") != std::string::npos && read(at.installed / L"layout.toc") == "v1" &&
                     launcher_mods::pending(at.mods).removals == all && !fs::exists(at.mods / L".reskate-install") && !fs::exists(at.mods / L".reskate-replaced");
                return ok && install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && read(at.installed / L"layout.toc") == "v3" &&
                       launcher_mods::pending(at.mods).removals == others;
            };
            check(held_list(L"list-read-shared", FILE_SHARE_READ, {}),
                  "taken back, list held open: one uninstall and the list open (its delete refused): the install is refused and the uninstall stays; closed, it goes in");
            check(held_list(L"list-exclusive", 0, {}),
                  "taken back, list held open: one uninstall and the list open with no sharing (it cannot be read): the install is refused and the uninstall stays");
            check(held_list(L"list-read-shared-two", FILE_SHARE_READ, {"Other Mod"}),
                  "taken back, list held open: two uninstalls and the list open: the install is refused, both stay; closed, only its own is taken back");
        }
        {
            // A start stopped between its two moves: the installed copy set aside (.reskate-updating), its update not in yet.
            // The mod's folder is empty, but the mod was never uninstalled: the next start puts it back, then the update goes in.
            const auto at = make_case(L"stopped-start");
            check(update_waits(at, L"taken-v2.zip"), "taken back, stopped start: an update waits");
            fs::create_directories(at.queue / L".reskate-updating");
            fs::rename(at.installed, at.queue / L".reskate-updating" / L"Taken Mod");
            const auto lines = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && !fs::exists(at.installed / L"v1-only.txt") && nothing_waits(at) &&
                      lines.size() == 2 && lines.front().find("Put back Taken Mod") != std::string::npos && lines.back().find("Updated") != std::string::npos,
                  "taken back, stopped start: the next start puts the mod back and the update goes in");
        }
        {
            // The same with a file of the copy set aside open: it cannot go back yet. Both copies stay whole and the update
            // waits, and the start after finishes it.
            const auto at = make_case(L"stopped-start-held");
            check(update_waits(at, L"taken-v2.zip"), "taken back, stopped start held open: an update waits");
            const auto aside = at.queue / L".reskate-updating" / L"Taken Mod";
            fs::create_directories(aside.parent_path());
            fs::rename(at.installed, aside);
            const auto held = hold(aside / L"v1-only.txt");
            const auto first = launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(!fs::exists(at.installed) && read(aside / L"layout.toc") == "v1" && fs::exists(aside / L"manifest.json") &&
                      read(at.queue / L"Taken Mod" / L"layout.toc") == "v2" && fs::exists(at.queue / L"Taken Mod" / L"manifest.json") &&
                      first.size() == 1 && first.front().find("waits") != std::string::npos && first.front().find("could not be put back") != std::string::npos,
                  "taken back, stopped start held open: the mod set aside and its update both stay whole, and the line says where");
            const auto second = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && nothing_waits(at) && second.size() == 2,
                  "taken back, stopped start held open: once it is closed, the next start puts the mod back and the update goes in");
        }
        {
            // A copy set aside left from an update that went in (a file of it was open as it was deleted) is never put back:
            // the next start deletes it, with the mod installed or not.
            const auto at = make_case(L"stale-aside");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "taken back, left over: the mod is installed");
            write(at.queue / L".reskate-updating" / L"Taken Mod" / L"left.txt", "left");
            check(launcher_mods::apply_pending(at.mods).empty() && read(at.installed / L"layout.toc") == "v1" && nothing_waits(at),
                  "taken back, left over: the next start deletes it and leaves the mod as it is");
            write(at.queue / L".reskate-updating" / L"Taken Mod" / L"manifest.json", R"({"name":"Taken_Mod","version_number":"v0"})");
            write(at.queue / L".reskate-updating" / L"Taken Mod" / L"layout.toc", "v0");
            fs::rename(at.installed, at.root / L"Uninstalled");
            check(launcher_mods::apply_pending(at.mods).empty() && !fs::exists(at.installed) && nothing_waits(at),
                  "taken back, left over: with the mod uninstalled and nothing waiting for it, it is deleted, not put back");
        }
        {
            // An install refused after it set the installed copy aside (a file of the waiting update is open) puts that copy
            // back. Should that fail too (something opened the copy set aside meanwhile), it stays where it was set aside,
            // apart from the staging folder, whose cleanup deleted its files; the message says where, and the next start
            // puts it back before the update goes in. Another thread opens the copy set aside the moment it is there; a try
            // where the install put it back first is run again.
            const auto at = make_case(L"put-back-held");
            const auto aside = at.mods / L".reskate-replaced" / L"Taken Mod";
            check(update_waits(at, L"taken-v2.zip"), "taken back, put back held open: an update waits");
            bool hit = false;
            std::string refused;
            for (int attempt = 0; attempt < 10 && !hit; ++attempt) {
                const auto held = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
                std::atomic<bool> stop{};
                HANDLE grabbed = INVALID_HANDLE_VALUE;
                std::thread grabber([&] {
                    while (!stop.load()) {
                        const auto handle = CreateFileW(aside.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                                        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                        if (handle != INVALID_HANDLE_VALUE) {
                            grabbed = handle;
                            return;
                        }
                    }
                });
                bool typed = false;
                try {
                    install(at.mods, sources / L"taken-v3.zip", true);
                } catch (const launcher_mods::WaitingChangeInUse& failure) {
                    typed = true;
                    refused = failure.what();
                } catch (const std::exception& failure) {
                    refused = failure.what();
                }
                stop = true;
                grabber.join();
                CloseHandle(held);
                if (grabbed == INVALID_HANDLE_VALUE) continue;
                hit = true;
                check(typed && refused.find("is in use") != std::string::npos && refused.find("could not be put back") != std::string::npos &&
                          refused.find("goes back at the next start") != std::string::npos,
                      "taken back, put back held open: the refusal says the installed copy could not be put back, where it is, and that it goes back");
                check(!fs::exists(at.installed) && read(aside / L"layout.toc") == "v1" && fs::exists(aside / L"manifest.json") &&
                          fs::exists(aside / L"v1-only.txt") && !fs::exists(at.mods / L".reskate-install") &&
                          read(at.queue / L"Taken Mod" / L"layout.toc") == "v2" && fs::exists(at.queue / L"Taken Mod" / L"manifest.json"),
                      "taken back, put back held open: the installed copy stays whole where it was set aside, and the update still waits whole");
                CloseHandle(grabbed);
            }
            check(hit, "taken back, put back held open: the copy set aside was opened before it could go back");
            const auto lines = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && !fs::exists(at.installed / L"v1-only.txt") && nothing_waits(at) &&
                      !fs::exists(at.mods / L".reskate-replaced") && lines.size() == 2 && lines.front().find("put back") != std::string::npos,
                  "taken back, put back held open: the next start puts the mod back, then its update goes in");
        }
        {
            // A mod may be called remove.txt, the queue's own list of mods to uninstall. Installing one takes back nothing
            // of what waits for other mods, and an update of it is never put aside over the list.
            const auto at = make_case(L"named-remove-txt");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "taken back, a mod named remove.txt: another mod is installed");
            launcher_mods::remove_later(at.mods, "Taken Mod");
            launcher_mods::remove_later(at.mods, "Other Mod");
            const std::vector<std::string> both{"Taken Mod", "Other Mod"};
            write(at.root / L"source" / L"remove.txt" / L"layout.toc", "named");
            check(install(at.mods, at.root / L"source" / L"remove.txt") == "remove.txt" && read(at.mods / L"remove.txt" / L"layout.toc") == "named" &&
                      launcher_mods::pending(at.mods).removals == both,
                  "taken back, a mod named remove.txt: installing it leaves the uninstalls of other mods waiting");
            make_zip(sources / L"remove-txt-v2.zip", {{"remove.txt/layout.toc", "v2"}});
            check(!error_of([&] { launcher_mods::install_later(at.mods, sources / L"remove-txt-v2.zip", {}, cancel); }).empty() &&
                      fs::is_regular_file(at.queue / L"remove.txt") && launcher_mods::pending(at.mods).removals == both &&
                      launcher_mods::pending(at.mods).updates.empty(),
                  "taken back, a mod named remove.txt: an update of it is not put aside over the list, which stays as it was");
        }
        {
            // Replace acts on the row the player chose. An install of the mod that went in since (3.0.0 over the 1.0.0 the
            // row showed) makes it out of date: nothing goes to the Recycle Bin and nothing moves.
            const auto at = make_case(L"replace-out-of-date");
            for (const auto* version : {"1.0.0", "3.0.0"})
                make_zip(sources / (L"numbered-" + std::wstring(version, version + 5) + L".zip"), {
                    {"Taken Mod/manifest.json", std::string(R"({"name":"Taken_Mod","version_number":")") + version + R"("})"},
                    {"Taken Mod/layout.toc", version}});
            check(install(at.mods, sources / L"numbered-1.0.0.zip") == "Taken Mod", "replace, out of date: 1.0.0 is installed");
            write(at.mods / L"Taken Mod-2.0.0 (1)" / L"manifest.json", R"({"name":"Taken_Mod","version_number":"2.0.0"})");
            write(at.mods / L"Taken Mod-2.0.0 (1)" / L"layout.toc", "copy");
            const auto row = offered_row(at.mods, "Taken Mod-2.0.0 (1)");
            check(row.newer && row.installed_version == "1.0.0", "replace, out of date: the page offers Replace for the newer copy");
            check(install(at.mods, sources / L"numbered-3.0.0.zip", true) == "Taken Mod", "replace, out of date: 3.0.0 goes in before the click");
            const auto refused = error_of([&] { launcher_mods::replace_with_skipped(at.mods, row); });
            check(refused.find("changed since the list was read") != std::string::npos && read(at.installed / L"layout.toc") == "3.0.0" &&
                      read(at.mods / L"Taken Mod-2.0.0 (1)" / L"layout.toc") == "copy",
                  "replace, out of date: with another copy installed since, Replace moves nothing");
        }

        // What a failed install leaves when it cannot put back the copy it set aside ("put back held open" above makes one for
        // real, as do the cases with a mod named <name>.put-back below): the copy in <folder>/.reskate-replaced, and its note in
        // .reskate-replaced/.notes, so the next start puts it back. `old_layout`: the note as an earlier build of this change
        // wrote it, <copy>.put-back beside the copy, which is still read.
        const auto leave_kept = [&](const fs::path& folder, const char* version, bool old_layout = false) {
            const auto copy = folder / L".reskate-replaced" / L"Taken Mod";
            write(copy / L"manifest.json", std::string(R"({"name":"Taken_Mod","version_number":")") + version + R"("})");
            write(copy / L"layout.toc", version);
            write(old_layout ? fs::path(copy).concat(L".put-back") : copy.parent_path() / L".notes" / copy.filename(), "Taken Mod\n");
            return copy;
        };
        const auto note_of = [](const fs::path& copy) { return copy.parent_path() / L".notes" / copy.filename(); };
        const auto old_note_of = [](const fs::path& copy) { return fs::path(copy).concat(L".put-back"); };
        const auto noted = [&](const fs::path& copy) { return fs::exists(note_of(copy)) || fs::exists(old_note_of(copy)); };
        const auto size_of = [](const fs::path& file) {
            std::error_code error;
            const auto size = fs::file_size(file, error);
            return error ? static_cast<std::uintmax_t>(-1) : size;
        };
        {
            // An update put aside in game that an install_later could not put back in the queue: installing the mod again
            // calls it off. Left, the next start put it back in the queue and moved it over the newer install.
            const auto at = make_case(L"kept-update");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "kept, an update: v1 is installed");
            const auto copy = leave_kept(at.queue, "v2");
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && !noted(copy) && !fs::exists(copy),
                  "kept, an update: installing the mod again calls off the update set aside, and deletes it");
            const auto first = launcher_mods::apply_pending(at.mods);
            const auto second = launcher_mods::apply_pending(at.mods);
            check(first.empty() && second.empty() && read(at.installed / L"layout.toc") == "v3" && nothing_waits(at),
                  "kept, an update: two starts after it leave the install as it is");
        }
        {
            // The same for the installed copy an install could not put back (the mod's folder is empty while it waits):
            // installed again, then uninstalled before the next start, the mod stays uninstalled.
            const auto at = make_case(L"kept-mod");
            const auto copy = leave_kept(at.mods, "v1");
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && read(at.installed / L"layout.toc") == "v3" && !noted(copy) && !fs::exists(copy),
                  "kept, the installed copy: installing the mod again calls off the copy set aside, and deletes it");
            fs::rename(at.installed, at.root / L"Uninstalled");
            const auto first = launcher_mods::apply_pending(at.mods);
            const auto second = launcher_mods::apply_pending(at.mods);
            check(first.empty() && second.empty() && !fs::exists(at.installed),
                  "kept, the installed copy: uninstalled before the next start, it stays uninstalled");
        }
        {
            // The same for Fix, which puts a mod into its empty folder without an install (with a note as the earlier build
            // wrote it).
            const auto at = make_case(L"kept-fix");
            const auto copy = leave_kept(at.mods, "v1", true);
            write(at.mods / L"Holder" / L"Taken Mod" / L"manifest.json", R"({"name":"Taken_Mod","version_number":"3.0.0"})");
            write(at.mods / L"Holder" / L"Taken Mod" / L"layout.toc", "fixed");
            std::string fixed;
            try { fixed = launcher_mods::fix_skipped(at.mods, "Holder"); } catch (...) {}
            check(fixed == "Taken Mod" && read(at.installed / L"layout.toc") == "fixed" && !noted(copy) && !fs::exists(copy),
                  "kept, Fix: moving the mod in calls off the copy set aside, and deletes it");
            fs::rename(at.installed, at.root / L"Uninstalled");
            const auto first = launcher_mods::apply_pending(at.mods);
            const auto second = launcher_mods::apply_pending(at.mods);
            check(first.empty() && second.empty() && !fs::exists(at.installed), "kept, Fix: uninstalled before the next start, the mod stays uninstalled");
        }
        for (const bool old_layout : {false, true}) {
            // Replace calls it off the same way, before the installed copy goes to the Recycle Bin, so a note that cannot come
            // off stops it with nothing moved. (Only that refusal is run, as for Replace above, with a file of the installed
            // copy held open too, so a build without it cannot send that copy to the Recycle Bin either.)
            const auto at = make_case(old_layout ? L"kept-replace-old-note" : L"kept-replace");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "kept, Replace: v1 is installed");
            const auto copy = leave_kept(at.mods, "v0", old_layout);
            write(at.mods / L"Taken Mod-3.0.0 (1)" / L"manifest.json", R"({"name":"Taken_Mod","version_number":"3.0.0"})");
            write(at.mods / L"Taken Mod-3.0.0 (1)" / L"layout.toc", "copy");
            const auto note = old_layout ? old_note_of(copy) : note_of(copy);
            const auto held = hold(note);
            const auto installed_held = hold(at.installed / L"layout.toc");
            bool typed = false;
            try { launcher_mods::replace_with_skipped(at.mods, offered_row(at.mods, "Taken Mod-3.0.0 (1)")); } catch (const launcher_mods::WaitingChangeInUse&) { typed = true; } catch (...) {}
            CloseHandle(installed_held);
            CloseHandle(held);
            check(typed && read(at.installed / L"layout.toc") == "v1" && read(at.mods / L"Taken Mod-3.0.0 (1)" / L"layout.toc") == "copy" &&
                      fs::exists(note) && read(copy / L"layout.toc") == "v0",
                  "kept, Replace: with the note open, Replace is refused before the installed copy goes anywhere");
        }
        for (const bool old_layout : {false, true}) {
            // An install that cannot call them off (a note is open) is refused before anything changes, and one that fails
            // after calling them off puts the notes back: both copies still go back at the next start.
            const auto at = make_case(old_layout ? L"kept-refused-old-notes" : L"kept-refused");
            const auto mod_copy = leave_kept(at.mods, "v1", old_layout), update_copy = leave_kept(at.queue, "v2", old_layout);
            const auto both_wait = [&] {
                return noted(mod_copy) && noted(update_copy) && read(mod_copy / L"layout.toc") == "v1" && read(update_copy / L"layout.toc") == "v2" &&
                       !fs::exists(at.installed);
            };
            for (const auto& copy : {mod_copy, update_copy}) {
                const auto held = hold(old_layout ? old_note_of(copy) : note_of(copy));
                bool typed = false;
                std::string refused;
                try { install(at.mods, sources / L"taken-v3.zip", true); } catch (const launcher_mods::WaitingChangeInUse& failure) {
                    typed = true;
                    refused = failure.what();
                } catch (...) {}
                CloseHandle(held);
                check(held != INVALID_HANDLE_VALUE && typed && refused.find("could not put back") != std::string::npos && both_wait() &&
                          !fs::exists(at.mods / L".reskate-install"),
                      "kept, refused: with a note open, the install is refused and both copies still go back");
            }
            if (!old_layout) {   // (the notes put back are written as this build writes them, whichever way they were)
                HANDLE stuck = INVALID_HANDLE_VALUE;
                const auto failure = error_of([&] {
                    launcher_mods::install(at.mods, sources / L"taken-v3.zip", true, [&](float fraction) {
                        if (fraction >= 1.f && stuck == INVALID_HANDLE_VALUE) stuck = hold(staged_file(at.mods, L"Taken Mod", L"layout.toc"));
                    }, cancel);
                });
                if (stuck != INVALID_HANDLE_VALUE) CloseHandle(stuck);
                check(failure.find("Could not move the mod into the Mods folder") != std::string::npos && both_wait(),
                      "kept, refused: an install that fails after calling them off puts both notes back");
            }
            check(install(at.mods, sources / L"taken-v3.zip", true) == "Taken Mod" && read(at.installed / L"layout.toc") == "v3" &&
                      !fs::exists(mod_copy) && !fs::exists(update_copy) && !noted(mod_copy) && !noted(update_copy),
                  "kept, refused: once nothing is open, the install goes in and calls both off");
        }
        {
            // The installed copy an install could not put back, still in use at the next start: what waits for the mod waits
            // with it. Its update went in over nothing and was dropped as if the mod were uninstalled, and the start after put
            // the old copy back.
            const auto at = make_case(L"kept-busy-update");
            check(update_waits(at, L"taken-v2.zip"), "kept busy, an update: an update waits");
            const auto copy = at.mods / L".reskate-replaced" / L"Taken Mod";
            fs::create_directories(copy.parent_path());
            fs::rename(at.installed, copy);
            write(fs::path(copy).concat(L".put-back"), "Taken Mod\n");
            const auto held = hold(copy / L"layout.toc");
            const auto first = launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(!fs::exists(at.installed) && read(copy / L"layout.toc") == "v1" && launcher_mods::pending(at.mods).updates == std::vector<std::string>{"Taken Mod"} &&
                      read(at.queue / L"Taken Mod" / L"layout.toc") == "v2" && fs::exists(at.queue / L"Taken Mod" / L"v2-only.txt") &&
                      first.size() == 1 && first.front().find("waits until then") != std::string::npos,
                  "kept busy, an update: the update waits whole while the copy set aside cannot go back, and the line says so");
            const auto second = launcher_mods::apply_pending(at.mods);
            const auto third = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && !fs::exists(at.installed / L"v1-only.txt") && second.size() == 2 && third.empty() &&
                      nothing_waits(at) && !fs::exists(at.mods / L".reskate-replaced"),
                  "kept busy, an update: once it is let go, the next start puts the mod back and the update goes in, and the start after does nothing");
        }
        {
            const auto at = make_case(L"kept-busy-uninstall");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "kept busy, an uninstall: v1 is installed");
            launcher_mods::remove_later(at.mods, "Taken Mod");
            const auto copy = at.mods / L".reskate-replaced" / L"Taken Mod";
            fs::create_directories(copy.parent_path());
            fs::rename(at.installed, copy);
            write(fs::path(copy).concat(L".put-back"), "Taken Mod\n");
            const auto held = hold(copy / L"layout.toc");
            const auto first = launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(!fs::exists(at.installed) && read(copy / L"layout.toc") == "v1" && launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"} &&
                      first.size() == 2 && first.back().find("seen to first") != std::string::npos,
                  "kept busy, an uninstall: the uninstall waits while the copy set aside cannot go back, and the line says so");
            // (The start after puts the mod back and uninstalls it, to the Recycle Bin, which a test does not fill.)
        }
        {
            // What a start sets aside while an update goes in, left over from one that went in: an update put aside in game
            // deletes it first, and while it cannot (a file of it is open) the update is refused. Left, a start after the mod
            // was uninstalled took it for the mod set aside at a start that did not finish, and put it back.
            const auto at = make_case(L"stale-updating-held");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "left over, held open: v1 is installed");
            const auto stale = at.queue / L".reskate-updating" / L"Taken Mod";
            write(stale / L"manifest.json", R"({"name":"Taken_Mod","version_number":"v0"})");
            write(stale / L"layout.toc", "v0");
            const auto held = hold(stale / L"layout.toc");
            bool typed = false;
            try { launcher_mods::install_later(at.mods, sources / L"taken-v2.zip", {}, cancel); } catch (const launcher_mods::WaitingChangeInUse&) { typed = true; } catch (...) {}
            CloseHandle(held);
            check(typed && launcher_mods::pending(at.mods).updates.empty() && read(stale / L"layout.toc") == "v0",
                  "left over, held open: the update is refused while the copy left over cannot be deleted, and nothing waits");
            check(launcher_mods::install_later(at.mods, sources / L"taken-v2.zip", {}, cancel) == "Taken Mod" && !fs::exists(stale),
                  "left over, held open: once it is let go, the update deletes it and waits");
            fs::rename(at.installed, at.root / L"Uninstalled");
            launcher_mods::apply_pending(at.mods);
            check(launcher_mods::apply_pending(at.mods).empty() && !fs::exists(at.installed) && nothing_waits(at),
                  "left over, held open: the mod uninstalled after that stays uninstalled");
        }
        {
            // The list of mods to uninstall is read whole or not at all. Read up to its 1 MiB limit, a name crossing it was cut
            // short into another mod's name ("Taken" for "Taken Mod"), and that mod went.
            const auto at = make_case(L"list-limit");
            write(at.root / L"source" / L"Taken" / L"layout.toc", "short");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" && install(at.mods, at.root / L"source" / L"Taken") == "Taken",
                  "list limit: Taken Mod and Taken are installed");
            const auto removals = at.queue / L"remove.txt";
            const std::string last = "Taken Mod\n";
            constexpr std::size_t limit = std::size_t{1} << 20;
            write(removals, std::string(limit - last.size(), '\n') + last);
            check(size_of(removals) == limit && launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                  "list limit: a list whose last name ends at the limit is read whole");
            write(removals, std::string(limit - 5, '\n') + last);   // ("Taken" ends at the limit, and the rest of the name crosses it)
            const auto size = size_of(removals);
            bool typed = false;
            std::string refused;
            try { install(at.mods, at.root / L"source" / L"Taken", true); } catch (const launcher_mods::WaitingChangeInUse& failure) {
                typed = true;
                refused = failure.what();
            } catch (...) {}
            check(typed && refused.find("over 1 MiB") != std::string::npos && size_of(removals) == size && read(at.mods / L"Taken" / L"layout.toc") == "short",
                  "list limit: with a name crossing it, an install is refused and the list is left as it is");
            // (Only once refused: a start that still read it cut short would send Taken to the Recycle Bin, which a test does not fill.)
            if (typed) {
                const auto lines = launcher_mods::apply_pending(at.mods);
                check(size_of(removals) == size && fs::exists(at.mods / L"Taken") && fs::exists(at.installed) && lines.size() == 1 &&
                          lines.front().find("over 1 MiB") != std::string::npos,
                      "list limit: and the start uninstalls nothing and leaves the list as it is");
            }
        }
        // A failed install's copy that cannot go back, made for real: the install's last move fails, and so does putting back
        // the copy it set aside. Both fail at once: the moment the copy is set aside, another thread puts a file where the mod's
        // folder goes, and lets go of a file of the unpacked copy, held open from the end of the unpack so that the last move
        // waits a busy folder out and cannot go in before that thread acts. `later`: an update put aside in game, whose copy
        // set aside is the update that waited in the queue. Returns the failure's message; the file in the way is deleted
        // after, leaving what a failed install leaves. Empty when that thread never acted.
        const auto fail_twice = [&](const fs::path& mods, const fs::path& zip, const wchar_t* name, bool later) {
            const auto folder = later ? mods / launcher_mods::pending_folder : mods;
            const auto aside = folder / L".reskate-replaced" / name, target = folder / name;
            std::atomic<bool> stop{}, acted{};
            std::atomic<HANDLE> stuck{INVALID_HANDLE_VALUE};
            std::thread blocker([&] {
                while (!stop.load()) {
                    std::error_code error;
                    if (fs::is_directory(aside, error)) {
                        std::ofstream(target, std::ios::binary) << "in the way";
                        acted = true;
                        if (const auto handle = stuck.exchange(INVALID_HANDLE_VALUE); handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
                        return;
                    }
                    Sleep(1);
                }
            });
            const launcher_mods::Progress progress = [&](float fraction) {
                if (fraction >= 1.f && stuck.load() == INVALID_HANDLE_VALUE) stuck = hold(staged_file(folder, name, L"layout.toc"));
            };
            const auto failure = error_of([&] {
                if (later) launcher_mods::install_later(mods, zip, progress, cancel);
                else launcher_mods::install(mods, zip, true, progress, cancel);
            });
            stop = true;
            blocker.join();
            if (const auto handle = stuck.exchange(INVALID_HANDLE_VALUE); handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
            std::error_code error;
            if (fs::is_regular_file(target, error)) fs::remove(target, error);
            fs::remove_all(folder / L".reskate-install", error);   // (what the failed install's cleanup could not delete then)
            return acted ? failure : std::string();
        };
        {
            // A mod may be named as another mod's note once was. X's note, that its copy set aside goes back at the next start,
            // was .reskate-replaced/X.put-back: where a mod called X.put-back is set aside while it is replaced. Replacing that
            // mod deleted the note, and X never went back: its copy stayed set aside, and its waiting update was dropped as if X
            // had been uninstalled. Then (`both`) the same failure for X.put-back while X's copy still waits to go back.
            for (const bool both : {false, true}) {
                const auto at = make_case(both ? L"note-named-both" : L"note-named-mod");
                const auto other = at.mods / L"Taken Mod.put-back";
                const auto what = [&](const char* line) { return std::string(both ? "note named as a mod, both: " : "note named as a mod: ") + line; };
                write(at.root / L"source" / L"Taken Mod.put-back" / L"layout.toc", "other v1");
                for (const auto* version : {"v2", "v3"})
                    make_zip(sources / (L"note-named-" + std::wstring(version, version + 2) + L".zip"), {{"Taken Mod.put-back/layout.toc", std::string("other ") + version}});
                check(update_waits(at, L"taken-v2.zip") && install(at.mods, at.root / L"source" / L"Taken Mod.put-back") == "Taken Mod.put-back",
                      what("Taken Mod and Taken Mod.put-back are installed, and an update of Taken Mod waits").c_str());
                const auto failed = fail_twice(at.mods, sources / L"taken-v3.zip", L"Taken Mod", false);
                check(failed.find("goes back at the next start") != std::string::npos && !fs::exists(at.installed),
                      what("an install of Taken Mod fails, and its copy set aside is to go back at the next start").c_str());
                if (both) {
                    const auto again = fail_twice(at.mods, sources / L"note-named-v3.zip", L"Taken Mod.put-back", false);
                    check(again.find("goes back at the next start") != std::string::npos && !fs::exists(other),
                          what("an install of Taken Mod.put-back fails the same way, with Taken Mod's copy still to go back").c_str());
                } else {
                    check(install(at.mods, sources / L"note-named-v2.zip", true) == "Taken Mod.put-back" && read(other / L"layout.toc") == "other v2",
                          what("Taken Mod.put-back is replaced").c_str());
                }
                launcher_mods::apply_pending(at.mods);
                const auto second = launcher_mods::apply_pending(at.mods);
                check(read(at.installed / L"layout.toc") == "v2" && !fs::exists(at.installed / L"v1-only.txt") &&
                          read(other / L"layout.toc") == (both ? "other v1" : "other v2") && nothing_waits(at) && !fs::exists(at.mods / L".reskate-replaced") &&
                          second.empty(),
                      what("the next start puts back what was set aside and Taken Mod's update goes in, and the start after does nothing").c_str());
            }
        }
        {
            // The same in the queue: an update put aside in game that cannot go back into the queue has a note too, and an
            // update of Taken Mod.put-back replacing its own waiting update deleted it.
            const auto at = make_case(L"note-named-queue");
            const auto other = at.mods / L"Taken Mod.put-back";
            write(at.root / L"source" / L"Taken Mod.put-back" / L"layout.toc", "other v1");
            check(update_waits(at, L"taken-v2.zip") && install(at.mods, at.root / L"source" / L"Taken Mod.put-back") == "Taken Mod.put-back",
                  "note named as a mod, in the queue: both are installed, and an update of Taken Mod waits");
            const auto failed = fail_twice(at.mods, sources / L"taken-v3.zip", L"Taken Mod", true);
            check(failed.find("goes back at the next start") != std::string::npos && failed.find("update of Taken Mod that waited") != std::string::npos &&
                      read(at.installed / L"layout.toc") == "v1" && launcher_mods::pending(at.mods).updates.empty(),
                  "note named as a mod, in the queue: a second update of Taken Mod fails, and the first, set aside, is to go back in the queue");
            check(launcher_mods::install_later(at.mods, sources / L"note-named-v2.zip", {}, cancel) == "Taken Mod.put-back" &&
                      launcher_mods::install_later(at.mods, sources / L"note-named-v3.zip", {}, cancel) == "Taken Mod.put-back",
                  "note named as a mod, in the queue: an update of Taken Mod.put-back waits, then a newer one replaces it");
            launcher_mods::apply_pending(at.mods);
            const auto second = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && read(other / L"layout.toc") == "other v3" && nothing_waits(at) && second.empty(),
                  "note named as a mod, in the queue: the next start puts Taken Mod's update back and both updates go in, and the start after does nothing");
        }
        for (const auto& [other, spelt] : {std::pair<std::string, const wchar_t*>{"Taken Mod.put-back", L"mod"}, {"Taken Mod.PUT-BACK", L"upper"},
                                           {"Taken Mod.Put-Back", L"mixed"}}) {
            // A note an earlier build of this change wrote beside the copies, X.put-back, is still X's: a copy of the mod called
            // X.put-back set aside there moves it into the notes folder first, and X still goes back. So does one of a mod
            // whose name ends so in another case: Windows sets it aside at the note too.
            const auto leaf = std::wstring(other.begin(), other.end());
            const auto at = make_case((std::wstring(L"old-note-named-") + spelt).c_str());   // (one folder each: Windows names them in any case)
            const auto what = [&](const char* line) { return "old note named as a mod, " + other + ": " + line; };
            write(at.root / L"source" / leaf / L"layout.toc", "other v1");
            const auto zip = sources / (std::wstring(L"old-note-named-") + spelt + L".zip");
            make_zip(zip, {{other + "/layout.toc", "other v2"}});
            check(update_waits(at, L"taken-v2.zip") && install(at.mods, at.root / L"source" / leaf) == other,
                  what("both are installed, and an update of Taken Mod waits").c_str());
            const auto copy = at.mods / L".reskate-replaced" / L"Taken Mod";
            fs::create_directories(copy.parent_path());
            fs::rename(at.installed, copy);
            write(old_note_of(copy), "Taken Mod\n");
            check(install(at.mods, zip, true) == other && fs::exists(note_of(copy)) && !fs::exists(old_note_of(copy)),
                  what("replacing that mod moves Taken Mod's note into the notes folder").c_str());
            launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && read(at.mods / leaf / L"layout.toc") == "other v2" && nothing_waits(at) &&
                      launcher_mods::apply_pending(at.mods).empty(),
                  what("the next start puts Taken Mod back and its update goes in").c_str());
        }

        // An older ReSkate's start set the installed copy of a mod aside as <name>.replaced at the top of the queue, beside
        // its update, deleted that folder before each update went in, and never took a folder named so for an update. Stopped
        // between its two moves, it left the mod's folder empty and both copies in the queue.
        const auto old_start_stopped = [&](const Case& at) { fs::rename(at.installed, at.queue / L"Taken Mod.replaced"); };
        {
            const auto at = make_case(L"old-start-stopped");
            check(update_waits(at, L"taken-v2.zip"), "older start stopped: an update waits");
            old_start_stopped(at);
            const auto first = launcher_mods::apply_pending(at.mods);
            const auto second = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && !fs::exists(at.installed / L"v1-only.txt") && nothing_waits(at) && first.size() == 2 &&
                      first.front().find("Put back Taken Mod") != std::string::npos && first.back().find("Updated") != std::string::npos && second.empty(),
                  "older start stopped: the next start puts the mod back and its update goes in, and the start after does nothing");
        }
        {
            // The same with another mod installed under the copy's name: Taken Mod.replaced is left as it is.
            const auto at = make_case(L"old-start-stopped-named");
            const auto other = at.mods / L"Taken Mod.replaced";
            write(at.root / L"source" / L"Taken Mod.replaced" / L"layout.toc", "other v1");
            check(update_waits(at, L"taken-v2.zip") && install(at.mods, at.root / L"source" / L"Taken Mod.replaced") == "Taken Mod.replaced",
                  "older start stopped, a mod of the copy's name: both mods are installed, and an update of Taken Mod waits");
            old_start_stopped(at);
            launcher_mods::apply_pending(at.mods);
            const auto second = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && read(other / L"layout.toc") == "other v1" && !fs::exists(other / L"v1-only.txt") &&
                      nothing_waits(at) && second.empty(),
                  "older start stopped, a mod of the copy's name: Taken Mod is put back and updated, and the other mod is left as it is");
        }
        {
            // With a file of the copy open at the next start it cannot go back yet: both copies stay whole and the update waits,
            // and the start after finishes it.
            const auto at = make_case(L"old-start-stopped-held");
            check(update_waits(at, L"taken-v2.zip"), "older start stopped, held open: an update waits");
            old_start_stopped(at);
            const auto copy = at.queue / L"Taken Mod.replaced";
            const auto held = hold(copy / L"v1-only.txt");
            const auto first = launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(!fs::exists(at.installed) && read(copy / L"layout.toc") == "v1" && fs::exists(copy / L"manifest.json") &&
                      read(at.queue / L"Taken Mod" / L"layout.toc") == "v2" && first.size() == 1 && first.front().find("could not be moved") != std::string::npos,
                  "older start stopped, held open: the mod set aside and its update both stay whole, and the line says where");
            const auto second = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && nothing_waits(at) && second.size() == 2 && launcher_mods::apply_pending(at.mods).empty(),
                  "older start stopped, held open: once it is closed, the next start puts the mod back and the update goes in");
        }
        {
            // One left from an update that went in (a file of it was open as it was deleted) is out of date: the next start
            // deletes it, with the mod installed, and never puts it back.
            const auto at = make_case(L"old-start-left");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "older start's copy left: v1 is installed");
            write(at.queue / L"Taken Mod.replaced" / L"layout.toc", "v0");
            const auto lines = launcher_mods::apply_pending(at.mods);
            check(lines.size() == 1 && lines.front().find("Deleted") != std::string::npos && read(at.installed / L"layout.toc") == "v1" && nothing_waits(at) &&
                      launcher_mods::apply_pending(at.mods).empty(),
                  "older start's copy left: the next start deletes it and leaves the mod as it is, and the start after does nothing");
            // The same with an update an older ReSkate put aside waiting beside it: deleted, and the update goes in.
            write(at.queue / L"Taken Mod.replaced" / L"layout.toc", "v0");
            write(at.queue / L"Taken Mod" / L"layout.toc", "v2");
            launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && nothing_waits(at), "older start's copy left: with an update waiting, it is deleted and the update goes in");
        }
        {
            // Held open while an update of the mod is put aside, then the mod uninstalled. Left with the update waiting, a start
            // after the uninstall took it for the mod set aside at a start that stopped, and put it back. The update is refused
            // while the copy cannot go; once it can, the update deletes it, and the uninstall after stays.
            const auto at = make_case(L"old-start-left-held");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "older start's copy left, held open: v1 is installed");
            const auto copy = at.queue / L"Taken Mod.replaced";
            write(copy / L"manifest.json", R"({"name":"Taken_Mod","version_number":"v0"})");
            write(copy / L"layout.toc", "v0");
            const auto held = hold(copy / L"layout.toc");
            bool typed = false;
            try { launcher_mods::install_later(at.mods, sources / L"taken-v2.zip", {}, cancel); } catch (const launcher_mods::WaitingChangeInUse&) { typed = true; } catch (...) {}
            CloseHandle(held);
            check(typed && launcher_mods::pending(at.mods).updates.empty() && read(copy / L"layout.toc") == "v0",
                  "older start's copy left, held open: the update is refused while the copy cannot be deleted, and nothing waits");
            check(launcher_mods::install_later(at.mods, sources / L"taken-v2.zip", {}, cancel) == "Taken Mod" && !fs::exists(copy),
                  "older start's copy left, held open: once it is let go, the update deletes it and waits");
            fs::rename(at.installed, at.root / L"Uninstalled");
            launcher_mods::apply_pending(at.mods);
            check(launcher_mods::apply_pending(at.mods).empty() && !fs::exists(at.installed) && nothing_waits(at),
                  "older start's copy left, held open: the mod uninstalled after that stays uninstalled");
        }
        {
            // An uninstall in the launcher with an update of the mod waiting (an older ReSkate put both aside) deletes such a copy
            // first, and while it cannot, the uninstall is refused before anything goes to the Recycle Bin. (Only the refusal is
            // run, with a file of the installed copy held open too, so a build without it cannot send that copy there either.)
            const auto at = make_case(L"old-start-left-uninstall");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "older start's copy left, uninstalled: v1 is installed");
            const auto copy = at.queue / L"Taken Mod.replaced";
            write(copy / L"layout.toc", "v0");
            write(at.queue / L"Taken Mod" / L"layout.toc", "v2");
            const auto held = hold(copy / L"layout.toc");
            const auto installed_held = hold(at.installed / L"layout.toc");
            std::string failure;
            const auto removed = launcher_mods::remove_many(at.mods, {"Taken Mod"}, failure);
            const auto refused = error_of([&] { launcher_mods::remove(at.mods, "Taken Mod"); });
            CloseHandle(installed_held);
            CloseHandle(held);
            check(removed.empty() && failure.find("in use") != std::string::npos && refused.find("in use") != std::string::npos &&
                      read(at.installed / L"layout.toc") == "v1" && read(copy / L"layout.toc") == "v0" && launcher_mods::pending(at.mods).updates.size() == 1,
                  "older start's copy left, uninstalled: while the copy cannot be deleted, the uninstall is refused and nothing moves");
            launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && nothing_waits(at), "older start's copy left, uninstalled: the next start deletes the copy and the update goes in");
        }
        {
            // Two mods, Taken Mod and Taken Mod.replaced (both good names). The second's folder in the queue is where an older
            // start set Taken Mod aside, and a folder named so was never an update, so an update of it cannot wait there: put
            // aside, a start after Taken Mod was uninstalled took it for Taken Mod, put it in as Taken Mod, and that mod lost
            // its update. It is refused, and its message says to install it from the launcher; Taken Mod's own update waits,
            // and its uninstall stays.
            const auto at = make_case(L"named-like-aside");
            const auto other = at.mods / L"Taken Mod.replaced";
            write(at.root / L"source" / L"Taken Mod.replaced" / L"layout.toc", "other v1");
            make_zip(sources / L"named-like-aside-v2.zip", {{"Taken Mod.replaced/layout.toc", "other v2"}});
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" && install(at.mods, at.root / L"source" / L"Taken Mod.replaced") == "Taken Mod.replaced",
                  "named like a copy set aside: both mods are installed");
            check(launcher_mods::install_later(at.mods, sources / L"taken-v2.zip", {}, cancel) == "Taken Mod", "named like a copy set aside: an update of Taken Mod waits");
            const auto refused = error_of([&] { launcher_mods::install_later(at.mods, sources / L"named-like-aside-v2.zip", {}, cancel); });
            check(refused.find("install it from the launcher") != std::string::npos && launcher_mods::pending(at.mods).updates == std::vector<std::string>{"Taken Mod"} &&
                      !fs::exists(at.queue / L"Taken Mod.replaced"),
                  "named like a copy set aside: an update of Taken Mod.replaced is refused, and nothing of it waits");
            fs::rename(at.installed, at.root / L"Uninstalled");
            launcher_mods::apply_pending(at.mods);
            launcher_mods::apply_pending(at.mods);
            check(!fs::exists(at.installed) && read(other / L"layout.toc") == "other v1" && nothing_waits(at),
                  "named like a copy set aside: Taken Mod stays uninstalled, and the other mod is left as it is");
            check(install(at.mods, sources / L"named-like-aside-v2.zip", true) == "Taken Mod.replaced" && read(other / L"layout.toc") == "other v2" &&
                      launcher_mods::apply_pending(at.mods).empty(),
                  "named like a copy set aside: the launcher installs the other mod's update");
        }
        {
            // A mod named remove.txt, with no list of uninstalls waiting yet: an update of it is refused all the same. Put aside,
            // its copy took the list's place, and every change of the queue after it (an uninstall of another mod, an install)
            // failed to read the list. The same for remove.txt.tmp, which the list is written through.
            const auto at = make_case(L"named-remove-txt-first");
            for (const auto* name : {L"remove.txt", L"remove.txt.tmp", L"Other Mod"}) write(at.root / L"source" / name / L"layout.toc", "named");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" && install(at.mods, at.root / L"source" / L"remove.txt") == "remove.txt" &&
                      install(at.mods, at.root / L"source" / L"remove.txt.tmp") == "remove.txt.tmp" && !fs::exists(at.queue),
                  "a mod named remove.txt, no list: the mods are installed, and nothing waits");
            make_zip(sources / L"remove-txt-tmp-v2.zip", {{"remove.txt.tmp/layout.toc", "v2"}});
            const auto named = error_of([&] { launcher_mods::install_later(at.mods, sources / L"remove-txt-v2.zip", {}, cancel); });
            const auto temporary = error_of([&] { launcher_mods::install_later(at.mods, sources / L"remove-txt-tmp-v2.zip", {}, cancel); });
            check(named.find("install it from the launcher") != std::string::npos && temporary.find("install it from the launcher") != std::string::npos &&
                      !fs::exists(at.queue / L"remove.txt") && !fs::exists(at.queue / L"remove.txt.tmp"),
                  "a mod named remove.txt, no list: an update of it, or of remove.txt.tmp, is refused, and nothing takes the list's place");
            const auto noted_after = error_of([&] { launcher_mods::remove_later(at.mods, "Taken Mod"); });
            check(noted_after.empty() && tried_install(at.mods, at.root / L"source" / L"Other Mod") == "Other Mod" &&
                      launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                  "a mod named remove.txt, no list: an uninstall of another mod is noted after it, and an install of another goes in");
        }
        for (const std::string name : {"remove.txt", "remove.txt.tmp"}) {
            // An update of remove.txt an older ReSkate put aside, where the list goes: there is no list then. An install of
            // another mod goes in; an uninstall cannot be noted until the next start puts that update in, and says so. The
            // same for remove.txt.tmp, which the list is written through.
            const auto leaf = std::wstring(name.begin(), name.end());
            const auto at = make_case((L"remove-txt-left-" + leaf).c_str());
            const auto what = [&](const char* line) { return "an update of " + name + " left: " + line; };
            write(at.root / L"source" / leaf / L"layout.toc", "named");
            write(at.root / L"source" / L"Other Mod" / L"layout.toc", "other");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" && install(at.mods, at.root / L"source" / leaf) == name,
                  what("the mods are installed").c_str());
            write(at.queue / leaf / L"layout.toc", "v2");
            const auto refused = error_of([&] { launcher_mods::remove_later(at.mods, "Taken Mod"); });
            check(refused.find("goes in at the next start") != std::string::npos && launcher_mods::pending(at.mods).removals.empty() &&
                      launcher_mods::pending(at.mods).updates == std::vector<std::string>{name},
                  what("an uninstall cannot be noted yet, and the message says when it can").c_str());
            check(tried_install(at.mods, at.root / L"source" / L"Other Mod") == "Other Mod", what("an install of another mod goes in").c_str());
            const auto lines = launcher_mods::apply_pending(at.mods);
            const auto noted_after = error_of([&] { launcher_mods::remove_later(at.mods, "Taken Mod"); });
            check(noted_after.empty() && read(at.mods / leaf / L"layout.toc") == "v2" && lines.size() == 1 &&
                      launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                  what("the next start puts it in, and an uninstall is noted after").c_str());
        }
        {
            // A file where a mod's folder goes is the player's: a start never moves it aside for an update, nor puts a mod back
            // over it. What waits for the mod waits, and the line says what is in the way. Each start once more, the same.
            const std::string own = "the player's own file";
            const auto file_kept = [&](const Case& at) { return fs::is_regular_file(at.installed) && read(at.installed) == own; };
            const auto twice = [&](const Case& at, const char* what) {
                const auto first = launcher_mods::apply_pending(at.mods);
                const auto second = launcher_mods::apply_pending(at.mods);
                const bool said = std::any_of(first.begin(), first.end(), [](const std::string& line) { return line.find("not a mod's folder") != std::string::npos; });
                check(file_kept(at) && said && second.size() == first.size(), what);
            };
            {
                const auto at = make_case(L"file-in-place");
                check(update_waits(at, L"taken-v2.zip"), "a file in its place: an update waits");
                fs::rename(at.installed, at.root / L"Moved");
                write(at.installed, own);
                twice(at, "a file in its place: two starts leave the file as it is, and say what is in the way");
                check(read(at.queue / L"Taken Mod" / L"layout.toc") == "v2" && launcher_mods::pending(at.mods).updates.size() == 1,
                      "a file in its place: the update still waits");
            }
            {
                const auto at = make_case(L"file-in-place-stopped");
                check(update_waits(at, L"taken-v2.zip"), "a file in its place, a start stopped: an update waits");
                const auto aside = at.queue / L".reskate-updating" / L"Taken Mod";
                fs::create_directories(aside.parent_path());
                fs::rename(at.installed, aside);
                write(at.installed, own);
                twice(at, "a file in its place, a start stopped: two starts leave the file as it is, and say what is in the way");
                check(read(aside / L"layout.toc") == "v1" && read(at.queue / L"Taken Mod" / L"layout.toc") == "v2",
                      "a file in its place, a start stopped: the mod set aside and its update both wait whole");
            }
            {
                const auto at = make_case(L"file-in-place-kept");
                const auto copy = leave_kept(at.mods, "v1");
                write(at.installed, own);
                twice(at, "a file in its place, a copy to go back: two starts leave the file as it is, and say what is in the way");
                check(read(copy / L"layout.toc") == "v1" && noted(copy), "a file in its place, a copy to go back: the copy and its note wait");
            }
            {
                const auto at = make_case(L"file-in-place-old-start");
                check(update_waits(at, L"taken-v2.zip"), "a file in its place, an older start stopped: an update waits");
                old_start_stopped(at);
                write(at.installed, own);
                twice(at, "a file in its place, an older start stopped: two starts leave the file as it is, and say what is in the way");
                check(read(at.queue / L".reskate-updating" / L"Taken Mod" / L"layout.toc") == "v1" && read(at.queue / L"Taken Mod" / L"layout.toc") == "v2",
                      "a file in its place, an older start stopped: the mod set aside and its update both wait whole");
            }
            {
                // An uninstall waits the same: dropped for a file there, it was lost, and the mod stayed once its folder was back.
                const auto at = make_case(L"file-in-place-uninstall");
                check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "a file in its place, an uninstall: v1 is installed");
                launcher_mods::remove_later(at.mods, "Taken Mod");
                fs::rename(at.installed, at.root / L"Moved");
                write(at.installed, own);
                twice(at, "a file in its place, an uninstall: two starts leave the file as it is, and say what is in the way");
                check(launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"}, "a file in its place, an uninstall: the uninstall still waits");
                fs::remove(at.installed);
                fs::rename(at.root / L"Moved", at.installed);
                const auto held = hold(at.installed / L"layout.toc");   // (so the uninstall fails at the Recycle Bin, which a test does not fill)
                const auto lines = launcher_mods::apply_pending(at.mods);
                CloseHandle(held);
                check(held != INVALID_HANDLE_VALUE && lines.size() == 1 && lines.front().find("Uninstalling Taken Mod waits") != std::string::npos &&
                          launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                      "a file in its place, an uninstall: with the folder back, the start goes to uninstall it");
            }
            {
                // An update the uninstall could not take back (a file of it open), and the uninstall after it: with a file in the
                // mod's place, both wait. The uninstall, asked for last, was dropped, and the update went in once the folder was back.
                const auto at = make_case(L"file-in-place-update-uninstall");
                check(update_waits(at, L"taken-v2.zip"), "a file in its place, an update and an uninstall: an update waits");
                const auto held = hold(at.queue / L"Taken Mod" / L"v2-only.txt");
                launcher_mods::remove_later(at.mods, "Taken Mod");
                CloseHandle(held);
                check(launcher_mods::pending(at.mods).updates.size() == 1 && launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                      "a file in its place, an update and an uninstall: the uninstall waits after the update it could not take back");
                fs::rename(at.installed, at.root / L"Moved");
                write(at.installed, own);
                twice(at, "a file in its place, an update and an uninstall: two starts leave the file as it is, and say what is in the way");
                check(launcher_mods::pending(at.mods).updates.size() == 1 && launcher_mods::pending(at.mods).removals == std::vector<std::string>{"Taken Mod"},
                      "a file in its place, an update and an uninstall: both still wait, the uninstall last");
            }
        }
        {
            // An uninstall in the launcher, with something set aside for the mod that a start puts back once the mod's folder is
            // empty, and the mod in its folder again by then (copied back by the player after a start or an install that did not
            // finish): what is set aside is out of date, and goes first. Left, the start after the uninstall took the empty
            // folder for one that had not finished, and put the mod back. Through remove() and remove_many(), with an update of
            // the mod waiting and without. (A file of the mod is held open, so the uninstall itself fails at the Recycle Bin,
            // which a test does not fill, once what is set aside went. Then the mod is moved out, as the Recycle Bin would, and
            // two starts run.)
            enum class Aside { old_start, updating, kept };
            for (const auto how : {Aside::old_start, Aside::updating, Aside::kept})
                for (const bool waiting : {false, true})
                    for (const bool bulk : {false, true}) {
                        const std::string kind = how == Aside::old_start ? "old-start" : how == Aside::updating ? "updating" : "kept";
                        const auto id = kind + (waiting ? "-update" : "") + (bulk ? "-bulk" : "");
                        const auto at = make_case((L"uninstall-" + std::wstring(id.begin(), id.end())).c_str());
                        const auto what = [&](const char* line) { return "uninstalled, " + id + ": " + line; };
                        check(waiting ? update_waits(at, L"taken-v2.zip") : install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", what("v1 is installed").c_str());
                        const auto copy = how == Aside::kept       ? leave_kept(at.mods, "v0")
                                          : how == Aside::updating ? at.queue / L".reskate-updating" / L"Taken Mod"
                                                                   : at.queue / L"Taken Mod.replaced";
                        if (how != Aside::kept) {
                            write(copy / L"manifest.json", R"({"name":"Taken_Mod","version_number":"v0"})");
                            write(copy / L"layout.toc", "v0");
                        }
                        const auto held = hold(at.installed / L"layout.toc");
                        std::string failure;
                        if (bulk) launcher_mods::remove_many(at.mods, {"Taken Mod"}, failure);
                        else failure = error_of([&] { launcher_mods::remove(at.mods, "Taken Mod"); });
                        CloseHandle(held);
                        // (With no update of the mod waiting, a start puts back neither copy a start set aside: it deletes them.)
                        const bool goes = how == Aside::kept || waiting;
                        check(held != INVALID_HANDLE_VALUE && failure.find("Recycle Bin") != std::string::npos && read(at.installed / L"layout.toc") == "v1" &&
                                  fs::exists(copy) != goes && !noted(copy),
                              what("what is set aside goes before the mod goes to the Recycle Bin (which fails here)").c_str());
                        fs::rename(at.installed, at.root / L"Uninstalled");
                        launcher_mods::apply_pending(at.mods);
                        const auto second = launcher_mods::apply_pending(at.mods);
                        check(!fs::exists(at.installed) && nothing_waits(at) && second.empty(), what("the mod stays uninstalled through two starts, and nothing waits").c_str());
                    }
            // While what is set aside cannot go (a file of the copy a start set aside open, or the note of one an install could not
            // put back), the uninstall is refused, with the mod and what is set aside as they were. Once it is let go, the starts
            // see to it with the mod installed.
            for (const bool note : {false, true})
                for (const bool bulk : {false, true}) {
                    const std::string id = std::string(note ? "note" : "copy") + "-held" + (bulk ? "-bulk" : "");
                    const auto at = make_case((L"uninstall-" + std::wstring(id.begin(), id.end())).c_str());
                    const auto what = [&](const char* line) { return "uninstalled, " + id + ": " + line; };
                    check(update_waits(at, L"taken-v2.zip"), what("an update waits").c_str());
                    const auto copy = note ? leave_kept(at.mods, "v0") : at.queue / L".reskate-updating" / L"Taken Mod";
                    if (!note) write(copy / L"layout.toc", "v0");
                    const auto held = hold(note ? note_of(copy) : copy / L"layout.toc");
                    const auto installed_held = hold(at.installed / L"layout.toc");   // (should the uninstall go on, it fails at the Recycle Bin)
                    std::string failure;
                    bool typed = bulk;   // (remove_many says why in `failure`)
                    if (bulk) launcher_mods::remove_many(at.mods, {"Taken Mod"}, failure);
                    else try {
                        launcher_mods::remove(at.mods, "Taken Mod");
                    } catch (const launcher_mods::WaitingChangeInUse& refused) {
                        typed = true;
                        failure = refused.what();
                    } catch (const std::exception& other) {
                        failure = other.what();
                    }
                    CloseHandle(installed_held);
                    CloseHandle(held);
                    check(held != INVALID_HANDLE_VALUE && typed && !failure.empty() && failure.find("Recycle Bin") == std::string::npos &&
                              read(at.installed / L"layout.toc") == "v1" && read(copy / L"layout.toc") == "v0" && (!note || noted(copy)),
                          what("the uninstall is refused, and the mod and what is set aside stay as they were").c_str());
                    launcher_mods::apply_pending(at.mods);
                    const auto second = launcher_mods::apply_pending(at.mods);
                    check(read(at.installed / L"layout.toc") == "v2" && !fs::exists(at.installed / L"v1-only.txt") && nothing_waits(at) && !fs::exists(copy) &&
                              second.empty(),
                          what("once it is let go, the next start deletes what is set aside and the update goes in").c_str());
                }
        }
        {
            // A copy an install could not put back is out of date at a start once a copy is in its place again, and is deleted.
            // Its note comes off first. Deleted with its note still on, what a delete left of it (a file or its folder open)
            // went back at a later start, once its place was empty: in the queue, over the update that had gone in since; in
            // the Mods folder, after the mod was uninstalled. Here an older update set aside in the queue whose folder is held
            // open, so it cannot be deleted, with a newer update waiting.
            const auto at = make_case(L"kept-cut-short-queue");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" && launcher_mods::install_later(at.mods, sources / L"taken-v3.zip", {}, cancel) == "Taken Mod",
                  "kept, cut short, in the queue: v1 is installed and v3 waits");
            const auto copy = leave_kept(at.queue, "v2");
            const auto folder_held = CreateFileW(copy.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            launcher_mods::apply_pending(at.mods);
            CloseHandle(folder_held);
            check(folder_held != INVALID_HANDLE_VALUE && read(at.installed / L"layout.toc") == "v3" && fs::exists(copy) && !noted(copy),
                  "kept, cut short, in the queue: the newer update goes in, and the older copy's note is off though the copy could not be deleted");
            launcher_mods::apply_pending(at.mods);
            const auto third = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v3" && fs::exists(at.installed / L"v3-only.txt") && nothing_waits(at) && third.empty(),
                  "kept, cut short, in the queue: the starts after leave the newer update in, and what was left of the older copy goes");
        }
        {
            // The same in the Mods folder, with one file of the copy open (layout.toc goes, manifest.json stays), and the mod
            // uninstalled after.
            const auto at = make_case(L"kept-cut-short-mod");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod", "kept, cut short, in Mods: v1 is installed");
            const auto copy = leave_kept(at.mods, "v0");
            const auto held = hold(copy / L"manifest.json");
            launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(held != INVALID_HANDLE_VALUE && read(at.installed / L"layout.toc") == "v1" && !noted(copy) && !fs::exists(copy / L"layout.toc"),
                  "kept, cut short, in Mods: the copy's note is off before its files go");
            fs::rename(at.installed, at.root / L"Uninstalled");
            launcher_mods::apply_pending(at.mods);
            launcher_mods::apply_pending(at.mods);
            check(!fs::exists(at.installed) && nothing_waits(at), "kept, cut short, in Mods: the mod uninstalled after stays uninstalled through two starts");
        }
        {
            // While the note cannot come off (it is open), the copy stays whole with it, and what waits for the mod waits.
            const auto at = make_case(L"kept-note-held");
            check(install(at.mods, sources / L"taken-v1.zip") == "Taken Mod" && launcher_mods::install_later(at.mods, sources / L"taken-v3.zip", {}, cancel) == "Taken Mod",
                  "kept, its note held open: v1 is installed and v3 waits");
            const auto copy = leave_kept(at.queue, "v2");
            const auto held = hold(note_of(copy));
            const auto first = launcher_mods::apply_pending(at.mods);
            CloseHandle(held);
            check(held != INVALID_HANDLE_VALUE && read(at.installed / L"layout.toc") == "v1" && read(copy / L"layout.toc") == "v2" && noted(copy) &&
                      read(at.queue / L"Taken Mod" / L"layout.toc") == "v3" && first.size() == 1 && first.front().find("could not be deleted") != std::string::npos,
                  "kept, its note held open: the older copy stays whole with its note, the newer update waits, and the line says why");
            launcher_mods::apply_pending(at.mods);
            const auto third = launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v3" && nothing_waits(at) && third.empty(),
                  "kept, its note held open: once it is let go, the older copy goes and the newer update goes in");
        }
        {
            // A note an earlier build wrote beside the copies, its ending in another case, is still read as the note.
            const auto at = make_case(L"old-note-upper");
            check(update_waits(at, L"taken-v2.zip"), "old note in upper case: an update waits");
            const auto copy = at.mods / L".reskate-replaced" / L"Taken Mod";
            fs::create_directories(copy.parent_path());
            fs::rename(at.installed, copy);
            write(fs::path(copy).concat(L".PUT-BACK"), "Taken Mod\n");
            launcher_mods::apply_pending(at.mods);
            check(read(at.installed / L"layout.toc") == "v2" && nothing_waits(at) && !fs::exists(at.mods / L".reskate-replaced"),
                  "old note in upper case: the next start puts the mod back and its update goes in");
        }
    }

    // The game and the launcher both change what waits, and the launcher's Mods page works while the game runs: each change
    // holds the queue's lock, a mutex both processes take (queue_lock_name).
    {
        const auto lock_root = root / L"queue-lock";
        const auto lock_mods = lock_root / L"Mods";
        fs::create_directories(lock_mods);
        const auto name = launcher_mods::queue_lock_name(lock_mods);
        auto shouted = lock_mods.wstring();
        CharUpperBuffW(shouted.data(), static_cast<DWORD>(shouted.size()));
        check(name.starts_with(L"Local\\ReSkate-mod-queue-") && name == launcher_mods::queue_lock_name(shouted) &&
                  name == launcher_mods::queue_lock_name(lock_mods / L"") && name == launcher_mods::queue_lock_name(lock_root / L"x" / L".." / L"Mods") &&
                  name == launcher_mods::queue_lock_name(lock_mods / launcher_mods::pending_folder),
              "queue lock: one name for a Mods folder however its path is spelt, and for its pending folder");
        check(name != launcher_mods::queue_lock_name(root / L"queue-lock-2" / L"Mods"), "queue lock: another name for another Mods folder");

        // Runs `change` while another thread holds the lock, standing in for the other process (a Windows mutex is its
        // owning thread's, so a second thread waits for it as another process does). True when `change` was still
        // waiting half a second in, with `before` true then, and was done once the lock was let go.
        const auto waits_for_lock = [&](const auto& change, const auto& before) {
            std::atomic<int> stage{0};
            std::thread other([&] {
                const auto mutex = CreateMutexW(nullptr, FALSE, name.c_str());
                WaitForSingleObject(mutex, INFINITE);
                stage = 1;
                while (stage.load() != 2) Sleep(10);
                ReleaseMutex(mutex);
                CloseHandle(mutex);
            });
            while (stage.load() != 1) Sleep(10);
            std::atomic<bool> done{};
            std::thread changing([&] {
                try { change(); } catch (...) {}
                done = true;
            });
            Sleep(500);
            const bool waited = !done.load() && before();
            stage = 2;
            changing.join();
            other.join();
            return waited && done.load();
        };
        make_zip(sources / L"lock-v1.zip", {{"Lock Mod/layout.toc", "v1"}});
        make_zip(sources / L"lock-v2.zip", {{"Lock Mod/layout.toc", "v2"}});
        check(install(lock_mods, sources / L"lock-v1.zip") == "Lock Mod", "queue lock: the mod is installed");
        check(waits_for_lock([&] { launcher_mods::remove_later(lock_mods, "Lock Mod"); },
                             [&] { return launcher_mods::pending(lock_mods).removals.empty(); }) &&
                  launcher_mods::pending(lock_mods).removals == std::vector<std::string>{"Lock Mod"},
              "queue lock: an uninstall noted while the other side holds the lock waits for it, then is noted");
        check(waits_for_lock([&] { install(lock_mods, sources / L"lock-v2.zip", true); },
                             [&] { return read(lock_mods / L"Lock Mod" / L"layout.toc") == "v1" && launcher_mods::pending(lock_mods).removals.size() == 1; }) &&
                  read(lock_mods / L"Lock Mod" / L"layout.toc") == "v2" && launcher_mods::pending(lock_mods).removals.empty(),
              "queue lock: an install waits for it before it takes back what waits, then goes in and takes the uninstall back");

        // The skipped folders' moves, which the Mods page makes as the player clicks, answer at once while the other side
        // holds the lock, rather than holding the page up to the lock's limit.
        const auto while_held = [&](const auto& change) {
            std::atomic<int> stage{0};
            std::thread other([&] {
                const auto mutex = CreateMutexW(nullptr, FALSE, name.c_str());
                WaitForSingleObject(mutex, INFINITE);
                stage = 1;
                while (stage.load() != 2) Sleep(10);
                ReleaseMutex(mutex);
                CloseHandle(mutex);
            });
            while (stage.load() != 1) Sleep(10);
            change();
            stage = 2;
            other.join();
        };
        write(lock_mods / L"Lock Holder" / L"Lock Fixed" / L"layout.toc", "fixed");
        std::string busy;
        ULONGLONG took = 0;
        while_held([&] {
            const auto start = GetTickCount64();
            busy = error_of([&] { launcher_mods::fix_skipped(lock_mods, "Lock Holder"); });
            took = GetTickCount64() - start;
        });
        check(busy.find("Try again in a moment") != std::string::npos && took < 2000 && fs::exists(lock_mods / L"Lock Holder" / L"Lock Fixed" / L"layout.toc") &&
                  !fs::exists(lock_mods / L"Lock Fixed"),
              "queue lock: Fix answers at once that the queue is busy, and moves nothing");
        check(error_of([&] { launcher_mods::fix_skipped(lock_mods, "Lock Holder"); }).empty() && read(lock_mods / L"Lock Fixed" / L"layout.toc") == "fixed",
              "queue lock: once it is let go, Fix goes through");

        // A cancel that comes while a change waits for the lock stops it: nothing has moved yet.
        launcher_mods::remove_later(lock_mods, "Lock Mod");
        std::atomic<bool> cancel{};
        std::string stopped;
        check(waits_for_lock([&] { stopped = error_of([&] { launcher_mods::install(lock_mods, sources / L"lock-v1.zip", true, {}, cancel); }); },
                             [&] { cancel = true; return true; }) &&
                  stopped.find("cancelled") != std::string::npos && read(lock_mods / L"Lock Mod" / L"layout.toc") == "v2" &&
                  launcher_mods::pending(lock_mods).removals == std::vector<std::string>{"Lock Mod"},
              "queue lock: an install cancelled while it waits for the lock is cancelled, and the uninstall still waits");
        cancel = false;
        check(waits_for_lock([&] { stopped = error_of([&] { launcher_mods::install_later(lock_mods, sources / L"lock-v1.zip", {}, cancel); }); },
                             [&] { cancel = true; return true; }) &&
                  stopped.find("cancelled") != std::string::npos && launcher_mods::pending(lock_mods).updates.empty() &&
                  launcher_mods::pending(lock_mods).removals == std::vector<std::string>{"Lock Mod"},
              "queue lock: an update put aside in game, cancelled while it waits for the lock, does not wait, and the uninstall still waits");

        // An update put aside in game is one change holding the lock: once its copy is in the queue, the uninstall it takes
        // back is gone too. Taken twice, with the copy in the queue between, another change could come between, and one
        // holding the lock past the limit failed the update with its copy left to go in at the next start. Another thread
        // takes the lock the moment the copy shows in the queue, and looks at the queue then.
        cancel = false;
        launcher_mods::remove_later(lock_mods, "Lock Mod");   // (the uninstall waits, and no update)
        check(launcher_mods::pending(lock_mods).updates.empty() && launcher_mods::pending(lock_mods).removals.size() == 1,
              "queue lock: an uninstall waits, and no update");
        std::atomic<bool> seen{}, uninstall_then{true};
        std::thread watcher([&] {
            const auto copy = lock_mods / launcher_mods::pending_folder / L"Lock Mod";
            const auto until = GetTickCount64() + 10'000;
            std::error_code error;
            while (!fs::is_directory(copy, error) && GetTickCount64() < until) {}
            const auto mutex = CreateMutexW(nullptr, FALSE, name.c_str());
            WaitForSingleObject(mutex, INFINITE);
            seen = fs::is_directory(copy, error);
            uninstall_then = !launcher_mods::pending(lock_mods).removals.empty();
            ReleaseMutex(mutex);
            CloseHandle(mutex);
        });
        const auto later = error_of([&] { launcher_mods::install_later(lock_mods, sources / L"lock-v1.zip", {}, cancel); });
        watcher.join();
        check(later.empty() && seen && !uninstall_then && launcher_mods::pending(lock_mods).updates == std::vector<std::string>{"Lock Mod"} &&
                  launcher_mods::pending(lock_mods).removals.empty(),
              "queue lock: the moment an update's copy is in the queue, the uninstall it takes back is gone too");

        // An update put aside in game that waits for the lock past its 30 s limit fails then, once: its cleanup only tries
        // the lock. Waiting for it again, the cleanup made the player wait a minute for the same message.
        {
            std::atomic<int> stage{0};
            std::thread other([&] {
                const auto mutex = CreateMutexW(nullptr, FALSE, name.c_str());
                WaitForSingleObject(mutex, INFINITE);
                stage = 1;
                while (stage.load() != 2) Sleep(10);
                ReleaseMutex(mutex);
                CloseHandle(mutex);
            });
            while (stage.load() != 1) Sleep(10);
            // At the same time, an install, and an uninstall with something set aside for the mod (which has it take the lock):
            // each fails at the limit with QueueBusy, so the in-game Mod Manager neither puts the update aside nor notes the
            // uninstall for the next start then, which waited for the lock as long again. (A file of the mod is held open, so an
            // uninstall that went on would fail at the Recycle Bin, which a test does not fill.)
            write(lock_mods / L".reskate-replaced" / L".notes" / L"Lock Mod", "Lock Mod\n");
            const auto installed_held = CreateFileW((lock_mods / L"Lock Mod" / L"layout.toc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                                    FILE_ATTRIBUTE_NORMAL, nullptr);
            const auto busy_after = [&](const auto& change, bool& typed, ULONGLONG& took) {
                return std::thread([&, change] {
                    const auto start = GetTickCount64();
                    try { change(); } catch (const launcher_mods::QueueBusy&) { typed = true; } catch (...) {}
                    took = GetTickCount64() - start;
                });
            };
            bool install_typed = false, remove_typed = false;
            ULONGLONG install_took = 0, remove_took = 0;
            auto installing = busy_after([&] { launcher_mods::install(lock_mods, sources / L"lock-v1.zip", true, {}, cancel); }, install_typed, install_took);
            auto removing = busy_after([&] { launcher_mods::remove(lock_mods, "Lock Mod"); }, remove_typed, remove_took);
            const auto start = GetTickCount64();
            bool later_typed = false;
            std::string later_busy;
            try {
                launcher_mods::install_later(lock_mods, sources / L"lock-v2.zip", {}, cancel);
            } catch (const launcher_mods::QueueBusy& failure) {
                later_typed = true;
                later_busy = failure.what();
            } catch (const std::exception& failure) {
                later_busy = failure.what();
            }
            const auto later_took = GetTickCount64() - start;
            installing.join();
            removing.join();
            stage = 2;
            other.join();
            CloseHandle(installed_held);
            check(later_typed && later_busy.find("Try again in a moment") != std::string::npos && later_took < 45'000 &&
                      read(lock_mods / launcher_mods::pending_folder / L"Lock Mod" / L"layout.toc") == "v1",
                  "queue lock: an update put aside in game that waits past the limit says so once, at the limit, and the update waiting stays");
            check(installed_held != INVALID_HANDLE_VALUE && install_typed && install_took < 45'000 && remove_typed && remove_took < 45'000 &&
                      read(lock_mods / L"Lock Mod" / L"layout.toc") == "v2",
                  "queue lock: an install, and an uninstall, that wait past the limit fail then as QueueBusy, and the mod is as it was");
            fs::remove_all(lock_mods / L".reskate-replaced");
        }
    }

    // Installs at once: the launcher's downloads beside its Mods page, and the game's beside both. Each unpacks into a
    // folder of its own. They shared one: an install of the same mod deleted the first's unpacked copy and unpacked its own
    // there, so the first put in the second's (one cancelled, too) and said it had put in its own; and the first to end
    // deleted the whole staging folder, with what another was still unpacking into it. Zips and folders; three files each,
    // layout.toc first.
    {
        const auto at_once = root / L"at-once";
        const auto source = [&](const std::wstring& id, const std::string& mod, const std::string& text, bool zip) {
            const std::vector<std::pair<std::string, std::string>> files{
                {"layout.toc", text}, {"manifest.json", R"({"version_number":")" + text + R"("})"}, {"z.txt", text}};
            if (zip) {
                std::vector<std::pair<std::string, std::string>> entries;
                for (const auto& [file, data] : files) entries.emplace_back(mod + "/" + file, data);
                const auto path = at_once / L"sources" / (id + L".zip");
                make_zip(path, entries);
                return path;
            }
            const auto folder = at_once / L"sources" / id / std::wstring(mod.begin(), mod.end());
            for (const auto& [file, data] : files) write(folder / std::wstring(file.begin(), file.end()), data);
            return folder;
        };
        const auto whole = [&](const fs::path& folder, const std::string& text) {
            return read(folder / L"layout.toc") == text && read(folder / L"z.txt") == text && read(folder / L"manifest.json").find(text) != std::string::npos;
        };
        // Waits up to 10 s for `flag`.
        const auto until = [](const std::atomic<bool>& flag) {
            const auto end = GetTickCount64() + 10'000;
            while (!flag.load() && GetTickCount64() < end) Sleep(1);
            return flag.load();
        };
        for (const bool zip : {true, false}) {
            const std::wstring kind = zip ? L"zip" : L"folder";
            const std::string what_kind = zip ? "a zip" : "a folder";
            // Two installs of one mod. The first has unpacked and waits for the queue's lock, held by another thread; the
            // second unpacks then and waits too. One is cancelled while both wait (`first`: the first), then the lock is let go:
            // the other goes in with its own files, and the cancelled one changes nothing.
            for (const bool first : {false, true}) {
                const auto id = kind + (first ? L"-first" : L"-second");
                const auto same_mods = at_once / (L"same-" + id) / L"Mods";
                const auto what = [&](const char* line) { return "at once, one mod, " + what_kind + (first ? ", the first cancelled: " : ", the second cancelled: ") + line; };
                check(install(same_mods, source(L"same-v1-" + id, "Same Mod", "v1", zip)) == "Same Mod", what("v1 is installed").c_str());
                const auto a = source(L"same-a-" + id, "Same Mod", "A", zip), b = source(L"same-b-" + id, "Same Mod", "B", zip);
                const auto lock = launcher_mods::queue_lock_name(same_mods);
                std::atomic<int> stage{0};
                std::thread holder([&] {
                    const auto mutex = CreateMutexW(nullptr, FALSE, lock.c_str());
                    WaitForSingleObject(mutex, INFINITE);
                    stage = 1;
                    while (stage.load() != 2) Sleep(1);
                    ReleaseMutex(mutex);
                    CloseHandle(mutex);
                });
                while (stage.load() != 1) Sleep(1);
                std::atomic<bool> cancel_a{}, cancel_b{}, a_unpacked{}, b_unpacked{};
                std::string a_result, b_result;
                const auto run = [&](const fs::path& from, std::atomic<bool>& cancel, std::atomic<bool>& unpacked, std::string& result) {
                    // (It reports 1.0 at its last unpacked byte, then once more when the unpack is done, right before the lock.)
                    return std::thread([&, from] {
                        int ones = 0;
                        try {
                            launcher_mods::install(same_mods, from, true, [&](float fraction) { if (fraction >= 1.f && ++ones == 2) unpacked = true; }, cancel);
                            result = "installed";
                        } catch (const std::exception& failure) {
                            result = failure.what();
                        }
                        unpacked = true;
                    });
                };
                auto installing_a = run(a, cancel_a, a_unpacked, a_result);
                const bool a_waits = until(a_unpacked);
                auto installing_b = run(b, cancel_b, b_unpacked, b_result);
                const bool b_waits = until(b_unpacked);
                (first ? cancel_a : cancel_b) = true;
                stage = 2;
                installing_a.join();
                installing_b.join();
                holder.join();
                const auto& went = first ? b_result : a_result;
                const auto& cancelled = first ? a_result : b_result;
                check(a_waits && b_waits && went == "installed" && cancelled.find("cancelled") != std::string::npos && whole(same_mods / L"Same Mod", first ? "B" : "A") &&
                          !fs::exists(same_mods / L".reskate-install") && !fs::exists(same_mods / L".reskate-replaced"),
                      what("the other goes in with its own files, and nothing is left").c_str());
            }
            {
                // Two mods: one is part-way through its unpack (paused in its progress, after layout.toc) while the other
                // installs whole. Then it ends: all of its files are in.
                const auto two_mods = at_once / (L"two-" + kind) / L"Mods";
                const auto what = [&](const char* line) { return "at once, two mods, " + what_kind + ": " + line; };
                const auto one = source(L"two-one-" + kind, "One Mod", "one", zip), two = source(L"two-two-" + kind, "Two Mod", "two", zip);
                std::atomic<bool> paused{}, resume{}, cancel{};
                std::string result;
                // (A zip reports as it writes, with the file open: it pauses at z.txt, the other two written and closed. A folder
                // reports each file once it is copied: it pauses after layout.toc.)
                const int pause_at = zip ? 3 : 1;
                std::thread installing([&] {
                    int calls = 0;
                    try {
                        launcher_mods::install(two_mods, one, true, [&](float) {
                            if (++calls != pause_at) return;
                            paused = true;
                            while (!resume.load()) Sleep(1);
                        }, cancel);
                        result = "installed";
                    } catch (const std::exception& failure) {
                        result = failure.what();
                    }
                    paused = true;
                });
                const bool was_paused = until(paused);
                const auto other = tried_install(two_mods, two);
                resume = true;
                installing.join();
                check(was_paused && other == "Two Mod" && result == "installed" && whole(two_mods / L"One Mod", "one") && whole(two_mods / L"Two Mod", "two") &&
                          !fs::exists(two_mods / L".reskate-install"),
                      what("both go in whole, and nothing is left").c_str());
            }
        }
        {
            // What an install left in the staging folder and no install holds (it stopped without cleaning up: the launcher
            // closed mid-unpack, or a build before this one) is deleted by the next install; what one holds is left.
            const auto left_mods = at_once / L"left" / L"Mods";
            const auto staging = left_mods / L".reskate-install";
            write(staging / L"1-0" / L"Left Mod" / L"layout.toc", "left");
            write(staging / L"Older Mod" / L"layout.toc", "an older build's");
            write(staging / L"2-0" / L"Live Mod" / L"layout.toc", "live");
            write(staging / L"2-0.lock", "");
            const auto live = CreateFileW((staging / L"2-0.lock").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            check(install(left_mods, source(L"left-one", "One Mod", "one", true)) == "One Mod" && !fs::exists(staging / L"1-0") && !fs::exists(staging / L"Older Mod") &&
                      read(staging / L"2-0" / L"Live Mod" / L"layout.toc") == "live",
                  "at once, left over: an install deletes what no install holds, and leaves what one holds");
            CloseHandle(live);
            check(live != INVALID_HANDLE_VALUE && install(left_mods, source(L"left-two", "Two Mod", "two", true)) == "Two Mod" && !fs::exists(staging),
                  "at once, left over: once it is let go, the next install deletes that too, and the staging folder goes");
        }
    }

    // A name cut to the limit with a '.' or ' ' where it is cut: Windows drops those from a folder's name, so the folder was a
    // character shorter than the name an install returned, and an install did not take back a change waiting for the mod by
    // its folder's name (same_mod): an uninstall noted in game stayed, and the next start uninstalled the copy installed after.
    // The name returned is the folder's now, as scan_mods lists it.
    {
        const std::string a61(61, 'a'), a63(63, 'a'), a64(64, 'a');
        struct Edge { std::string id, top, folder; };
        for (const auto& edge : {Edge{"dot", a63 + ".tail", a63}, Edge{"space", a63 + " tail", a63}, Edge{"run", a61 + ". .tail", a61},
                                 Edge{"whole", a64, a64}}) {
            for (const bool update : {false, true}) {
                const auto id = edge.id + (update ? "-update" : "");
                const auto edge_root = root / L"cut-edge" / std::wstring(id.begin(), id.end());
                const auto edge_mods = edge_root / L"Mods";
                const auto what = [&](const char* line) { return "cut at a dot, " + id + ": " + line; };
                const auto zip = [&](const char* version) {
                    const auto path = edge_root / (std::wstring(version, version + 2) + L".zip");
                    make_zip(path, {{edge.top + "/layout.toc", version}});
                    return path;
                };
                std::atomic<bool> cancel{};
                const auto first = tried_install(edge_mods, zip("v1"));
                std::string scanned;
                for (const auto& entry : mods::scan_mods(edge_root).entries) scanned = entry.mod.name;
                check(first == edge.folder && scanned == edge.folder, what("the name an install returns is the folder's").c_str());
                // (With `update`, an update of it waits first, which the uninstall takes back.)
                if (update) {
                    std::string later;
                    const auto failed = error_of([&] { later = launcher_mods::install_later(edge_mods, zip("v2"), {}, cancel); });
                    check(failed.empty() && later == edge.folder, what("an update waits under the same name").c_str());
                }
                check(error_of([&] { launcher_mods::remove_later(edge_mods, scanned); }).empty(), what("an uninstall is noted under the folder's name").c_str());
                check(tried_install(edge_mods, zip("v3"), true) == edge.folder && launcher_mods::pending(edge_mods).removals.empty() &&
                          launcher_mods::pending(edge_mods).updates.empty(),
                      what("installed again, it takes back the uninstall noted under the folder's name").c_str());
                // (Only once nothing waits: a start that still uninstalled it would fill the Recycle Bin, which a test does not.)
                if (launcher_mods::pending(edge_mods).removals.empty()) {
                    launcher_mods::apply_pending(edge_mods);
                    launcher_mods::apply_pending(edge_mods);
                    check(read(edge_mods / std::wstring(edge.folder.begin(), edge.folder.end()) / L"layout.toc") == "v3",
                          what("two starts leave the copy installed again").c_str());
                }
            }
        }
        {
            // Cut there, two packages share the folder as any two cut alike do, and one is not put over the other.
            const auto other_mods = root / L"cut-edge" / L"other" / L"Mods";
            make_zip(root / L"cut-edge" / L"one.zip", {{a63 + ".one/manifest.json", R"({"name":"One"})"}, {a63 + ".one/layout.toc", "one"}});
            make_zip(root / L"cut-edge" / L"two.zip", {{a63 + ".two/manifest.json", R"({"name":"Two"})"}, {a63 + ".two/layout.toc", "two"}});
            check(tried_install(other_mods, root / L"cut-edge" / L"one.zip") == a63, "cut at a dot, two packages: the first is installed");
            bool refused = false;
            try { install(other_mods, root / L"cut-edge" / L"two.zip", true); } catch (const launcher_mods::OtherPackageInstalled&) { refused = true; } catch (...) {}
            check(refused && read(other_mods / std::wstring(a63.begin(), a63.end()) / L"layout.toc") == "one",
                  "cut at a dot, two packages: the second is refused, and the first stays");
        }
    }

    // Folder names are cut to 64 characters (thunderstore::folder_for), so two packages whose names start
    // alike get one folder: Valhalla_Industries' Street_Fighter_6_Skateboard_Deck_Collection_Vol1 and _Vol2.
    {
        const auto cut_mods = root / L"cut" / L"Mods";
        const std::string folder = "Valhalla_Industries-Street_Fighter_6_Skateboard_Deck_Collection_";
        check(folder.size() == mods::maximum_mod_name, "cut name: the test folder is at the limit");
        make_zip(sources / L"cut-vol1.zip", {{"manifest.json", R"({"name":"Street_Fighter_6_Skateboard_Deck_Collection_Vol1","version_number":"1.0.0"})"},
            {"layout.toc", "vol1"}, {"vol1-only.txt", "vol1"}});
        make_zip(sources / L"cut-vol2.zip", {{"manifest.json", R"({"name":"Street_Fighter_6_Skateboard_Deck_Collection_Vol2","version_number":"1.0.0"})"},
            {"layout.toc", "vol2"}});
        make_zip(sources / L"cut-vol1-update.zip", {{"manifest.json", R"({"name":"street_fighter_6_skateboard_deck_collection_vol1","version_number":"1.0.1"})"},
            {"layout.toc", "vol1 update"}});
        launcher_mods::InstallOptions options;
        options.folder = folder;
        options.author = "Valhalla_Industries";
        options.require_content = true;
        std::atomic<bool> cancel{};
        const auto install_package = [&](const wchar_t* zip) {
            return launcher_mods::install(cut_mods, sources / zip, true, {}, cancel, options);
        };
        check(install_package(L"cut-vol1.zip") == folder, "cut name: the first package installs into the cut folder");
        const auto refused = error_of([&] { install_package(L"cut-vol2.zip"); });
        check(refused.find("Deck_Collection_Vol2 was not installed") != std::string::npos &&
                  refused.find("holds Street_Fighter_6_Skateboard_Deck_Collection_Vol1") != std::string::npos &&
                  refused.find("Nothing was replaced") != std::string::npos,
              "cut name: another package for the same folder is refused, and the message names both");
        check(read(cut_mods / folder / L"layout.toc") == "vol1" && read(cut_mods / folder / L"manifest.json").find("Vol1") != std::string::npos &&
                  !fs::exists(cut_mods / L".reskate-install"),
              "cut name: the package installed stays as it was, and nothing is left behind");
        bool typed = false;
        try { install_package(L"cut-vol2.zip"); } catch (const launcher_mods::OtherPackageInstalled&) { typed = true; } catch (...) {}
        check(typed, "cut name: the refusal is its own kind, which the in-game Mod Manager does not take for a held update");
        check(install_package(L"cut-vol1.zip") == folder && read(cut_mods / folder / L"layout.toc") == "vol1",
              "cut name: the same package installs over itself");
        check(install_package(L"cut-vol1-update.zip") == folder && read(cut_mods / folder / L"layout.toc") == "vol1 update",
              "cut name: an update of the same package goes in, its name in any case");

        check(!error_of([&] { launcher_mods::install_later(cut_mods, sources / L"cut-vol2.zip", {}, cancel, options); }).empty() &&
                  launcher_mods::pending(cut_mods).updates.empty() && !fs::exists(cut_mods / launcher_mods::pending_folder),
              "cut name: the in-game update that waits for the next start is refused too, and nothing waits");
        check(launcher_mods::install_later(cut_mods, sources / L"cut-vol1.zip", {}, cancel, options) == folder &&
                  launcher_mods::pending(cut_mods).updates == std::vector<std::string>{folder},
              "cut name: the same package still waits for the next start");
        const auto applied = launcher_mods::apply_pending(cut_mods);
        check(read(cut_mods / folder / L"layout.toc") == "vol1" && applied.size() == 1 && applied.front().starts_with("Updated " + folder) &&
                  !fs::exists(cut_mods / launcher_mods::pending_folder),
              "cut name: and goes in then");

        // The update is checked again at the start: the folder can hold another package by then. Vol2 is
        // installed and an update of it put aside in game; before the next start Vol2's folder is moved out
        // of Mods and Vol1 installed, into the same cut folder.
        {
            const auto swap_root = root / L"cut-swap";
            const auto swap_mods = swap_root / L"Mods";
            make_zip(sources / L"cut-vol2-update.zip", {{"manifest.json", R"({"name":"Street_Fighter_6_Skateboard_Deck_Collection_Vol2","version_number":"1.0.1"})"},
                {"layout.toc", "vol2 update"}});
            check(launcher_mods::install(swap_mods, sources / L"cut-vol2.zip", true, {}, cancel, options) == folder &&
                      launcher_mods::install_later(swap_mods, sources / L"cut-vol2-update.zip", {}, cancel, options) == folder &&
                      launcher_mods::pending(swap_mods).updates == std::vector<std::string>{folder},
                  "cut name, moved out: an update of the package installed waits for the next start");
            fs::rename(swap_mods / folder, swap_root / L"Vol2 moved out");
            // (Vol1 put in by hand, or by an older build: an install takes the waiting update back at once, below.)
            check(launcher_mods::install(swap_root / L"Elsewhere", sources / L"cut-vol1.zip", true, {}, cancel, options) == folder,
                  "cut name, moved out: the other package is installed elsewhere");
            fs::rename(swap_root / L"Elsewhere" / folder, swap_mods / folder);
            const auto lines = launcher_mods::apply_pending(swap_mods);
            check(read(swap_mods / folder / L"manifest.json").find("Deck_Collection_Vol1") != std::string::npos &&
                      read(swap_mods / folder / L"layout.toc") == "vol1" && fs::exists(swap_mods / folder / L"vol1-only.txt"),
                  "cut name, moved out: the waiting update is not moved over the other package installed since");
            check(lines.size() == 1 && lines.front().find("dropped") != std::string::npos &&
                      lines.front().find("Deck_Collection_Vol1") != std::string::npos && lines.front().find("Deck_Collection_Vol2") != std::string::npos,
                  "cut name, moved out: the line for the log says it was dropped and names both packages");
            const auto left = launcher_mods::pending(swap_mods);
            check(left.updates.empty() && left.removals.empty() && !fs::exists(swap_mods / launcher_mods::pending_folder),
                  "cut name, moved out: the refused copy is dropped and nothing waits");
            bool replaced = false;
            std::error_code walk_error;
            for (fs::recursive_directory_iterator it(swap_root, walk_error), end; !walk_error && it != end; it.increment(walk_error))
                replaced = replaced || it->path().filename().wstring().ends_with(L".replaced");
            check(!walk_error && !replaced, "cut name, moved out: nothing is left aside");
        }

        // The same, with a file of the waiting Vol2 update open at that start. Deleting the refused copy where it
        // waited stopped at that file with its manifest.json gone, and the next start moved what was left over Vol1.
        {
            const auto held_root = root / L"cut-held";
            const auto held_mods = held_root / L"Mods";
            make_zip(sources / L"cut-vol2-update-held.zip", {{"manifest.json", R"({"name":"Street_Fighter_6_Skateboard_Deck_Collection_Vol2","version_number":"1.0.1"})"},
                {"layout.toc", "vol2 update"}, {"vol2-only.txt", "vol2"}});
            check(launcher_mods::install(held_mods, sources / L"cut-vol2.zip", true, {}, cancel, options) == folder &&
                      launcher_mods::install_later(held_mods, sources / L"cut-vol2-update-held.zip", {}, cancel, options) == folder,
                  "cut name, held open: an update of Vol2 waits for the next start");
            fs::rename(held_mods / folder, held_root / L"Vol2 moved out");
            check(launcher_mods::install(held_root / L"Elsewhere", sources / L"cut-vol1.zip", true, {}, cancel, options) == folder,
                  "cut name, held open: Vol1 is installed elsewhere");
            fs::rename(held_root / L"Elsewhere" / folder, held_mods / folder);   // (by hand, as in the case above)
            const auto vol1_stays = [&] {
                return read(held_mods / folder / L"manifest.json").find("Deck_Collection_Vol1") != std::string::npos &&
                    read(held_mods / folder / L"layout.toc") == "vol1" && fs::exists(held_mods / folder / L"vol1-only.txt") &&
                    !fs::exists(held_mods / folder / L"vol2-only.txt");
            };
            // (vol2-only.txt comes after manifest.json, so a delete in place takes the manifest first.)
            auto held = CreateFileW((held_mods / launcher_mods::pending_folder / folder / L"vol2-only.txt").c_str(), GENERIC_READ,
                                    FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            check(held != INVALID_HANDLE_VALUE, "cut name, held open: a file of the waiting update is open");
            const auto first = launcher_mods::apply_pending(held_mods);
            CloseHandle(held);
            check(vol1_stays() && first.size() == 1 && first.front().find("Deck_Collection_Vol1") != std::string::npos &&
                      first.front().find("Deck_Collection_Vol2") != std::string::npos,
                  "cut name, held open: the update is refused while its file is open, and Vol1 stays");
            launcher_mods::apply_pending(held_mods);
            check(vol1_stays(), "cut name, held open: at the start after, Vol1 still stays");
            const auto left = launcher_mods::pending(held_mods);
            check(left.updates.empty() && left.removals.empty() && !fs::exists(held_mods / launcher_mods::pending_folder),
                  "cut name, held open: once the file is closed, the refused copy is gone and nothing waits");
            check(launcher_mods::apply_pending(held_mods).empty() && vol1_stays(), "cut name, held open: and the start after that does nothing");
        }

        // Vol1 installed into the empty folder with the launcher (or in game): the install takes the update waiting for
        // that folder back at once, as it does any change waiting for the mod it installs.
        {
            const auto take_root = root / L"cut-taken-back";
            const auto take_mods = take_root / L"Mods";
            make_zip(sources / L"cut-vol2-update-taken.zip", {{"manifest.json", R"({"name":"Street_Fighter_6_Skateboard_Deck_Collection_Vol2","version_number":"1.0.1"})"},
                {"layout.toc", "vol2 update"}});
            check(launcher_mods::install(take_mods, sources / L"cut-vol2.zip", true, {}, cancel, options) == folder &&
                      launcher_mods::install_later(take_mods, sources / L"cut-vol2-update-taken.zip", {}, cancel, options) == folder,
                  "cut name, taken back: an update of Vol2 waits for the next start");
            fs::rename(take_mods / folder, take_root / L"Vol2 moved out");
            check(launcher_mods::install(take_mods, sources / L"cut-vol1.zip", true, {}, cancel, options) == folder &&
                      launcher_mods::pending(take_mods).updates.empty() && !fs::exists(take_mods / launcher_mods::pending_folder),
                  "cut name, taken back: installing Vol1 into the empty folder takes the waiting update back");
            check(launcher_mods::apply_pending(take_mods).empty() && read(take_mods / folder / L"layout.toc") == "vol1",
                  "cut name, taken back: and the next start leaves Vol1 as it is");
        }

        options.folder = "Valhalla_Industries-Short";
        check(install_package(L"cut-vol1.zip") == options.folder && install_package(L"cut-vol2.zip") == options.folder &&
                  read(cut_mods / options.folder / L"layout.toc") == "vol2",
              "cut name: a folder under the limit is replaced as before");
    }

    // Folders in Mods holding a mod the game passes by without a word, and the way out the Mods page offers.
    {
        const auto skip_game = root / L"skip-game";
        const auto skip_mods = launcher_mods::mods_root(skip_game);
        const std::wstring long_name(70, L'L');
        write(skip_mods / L"Fine Mod" / L"layout.toc", "toc");
        write(skip_mods / L"Owner-Pack-1.2.3 (1)" / L"layout.toc", "toc");      // Explorer's Extract All of a zip saved twice
        write(skip_mods / L"Caf\x00e9 Park" / L"reskate-levels.json", "{}");
        write(skip_mods / long_name / L"layout.toc", "toc");
        write(skip_mods / L"Nested" / L"Nested" / L"layout.toc", "toc");      // unpacked into a folder of its own
        write(skip_mods / L"Nested" / L"Nested" / L"Win32" / L"a.sb", "bundle");
        write(skip_mods / L"Kept" / L"Kept" / L"layout.toc", "toc");
        write(skip_mods / L"Kept" / L"__MACOSX" / L"._layout.toc", "junk");
        write(skip_mods / L"Holder" / L"Packs" / L"Inner Mod" / L"reskate-plugin.json", "{}");
        write(skip_mods / L"Holder" / L"notes" / L"todo.txt", "keep");
        write(skip_mods / L"Thunder (2)" / L"manifest.json", R"({"name":"Thunder"})");
        write(skip_mods / L"Thunder (2)" / L"icon.png", "package icon");
        write(skip_mods / L"Thunder (2)" / L"Thunder" / L"layout.toc", "toc");
        write(skip_mods / L"Thunder (2)" / L"Thunder" / L"icon.png", "own icon");
        write(skip_mods / L"Dup" / L"layout.toc", "toc");
        write(skip_mods / L"Dup-1.0.0 (1)" / L"layout.toc", "toc");
        write(skip_mods / L"Tool Data" / L"cache" / L"state.bin", "data");     // a tool's saved data: no mod
        write(skip_mods / L"Odd & Empty" / L"readme.txt", "no mod");
        write(skip_mods / L".reskate-other" / L"Inner" / L"layout.toc", "toc");   // ReSkate's own
        write(skip_mods / L"Deep" / L"a" / L"b" / L"c" / L"Mod" / L"layout.toc", "toc");   // further in than looked
        // A Thunderstore zip unpacked whole under a name the game takes: listed, as its top holds files,
        // but nothing there for the game to load.
        write(skip_mods / L"Team-Map" / L"manifest.json", R"({"name":"Map","version_number":"1.0.0"})");
        write(skip_mods / L"Team-Map" / L"icon.png", "package icon");
        write(skip_mods / L"Team-Map" / L"Team-Map" / L"layout.toc", "toc");
        write(skip_mods / L"Pack Only" / L"manifest.json", R"({"name":"Pack","dependencies":["Team-Map-1.0.0"]})");   // a mod pack
        // Second copies whose manifest.json says which is newer, and one carried at the package's top.
        write(skip_mods / L"Ver" / L"layout.toc", "toc");
        write(skip_mods / L"Ver" / L"manifest.json", R"({"name":"Ver","version_number":"1.0.0"})");
        write(skip_mods / L"Ver-2.0.0 (1)" / L"layout.toc", "toc v2");
        write(skip_mods / L"Ver-2.0.0 (1)" / L"manifest.json", R"({"name":"Ver","version_number":"2.0.0"})");
        write(skip_mods / L"Old" / L"layout.toc", "toc");
        write(skip_mods / L"Old" / L"manifest.json", R"({"name":"Old","version_number":"1.10.0"})");
        write(skip_mods / L"Old-1.9.0 (1)" / L"layout.toc", "toc");
        write(skip_mods / L"Old-1.9.0 (1)" / L"manifest.json", R"({"name":"Old","version_number":"1.9.0"})");
        write(skip_mods / L"Nest" / L"layout.toc", "toc");
        write(skip_mods / L"Nest" / L"manifest.json", R"({"name":"Nest","version_number":"2.5.0"})");
        write(skip_mods / L"Nest-3.0.0" / L"manifest.json", R"({"name":"Nest","version_number":"3.0.0"})");
        write(skip_mods / L"Nest-3.0.0" / L"Nest" / L"layout.toc", "toc");
        write(skip_mods / L"Nest-3.0.0" / L"Nest" / L"manifest.json", R"({"name":"Nest","version_number":"0.0.1"})");

        const auto listed = mods::scan_mods(skip_game);
        check(std::any_of(listed.entries.begin(), listed.entries.end(), [](const mods::ModEntry& entry) { return entry.mod.name == "Team-Map"; }),
              "skipped: a package unpacked whole under a name the game takes is in its list");
        const auto skipped = launcher_mods::skipped_folders(listed);
        std::map<std::string, launcher_mods::SkippedFolder> by_folder;
        for (const auto& folder : skipped) by_folder[folder.folder] = folder;
        const std::string cafe = "Caf\xc3\xa9 Park", long_folder(70, 'L');
        check(skipped.size() == 12, "skipped: each folder holding a mod the game does not load is named, and only those");
        check(!by_folder.contains("Fine Mod") && !by_folder.contains("Dup") && !by_folder.contains("Tool Data") &&
                  !by_folder.contains("Odd & Empty") && !by_folder.contains(".reskate-other") && !by_folder.contains("Deep") &&
                  !by_folder.contains("Pack Only") && !by_folder.contains("Ver") && !by_folder.contains("Nest"),
              "skipped: mods that load, folders with no mod in them and ReSkate's own are left out");
        check(skipped.empty() || skipped.front().folder == cafe, "skipped: listed by folder name");
        const auto reason = [&](const std::string& folder, std::string_view says) {
            const auto found = by_folder.find(folder);
            return found != by_folder.end() && found->second.reason.find(says) != std::string::npos;
        };
        const auto name = [&](const std::string& folder) {
            const auto found = by_folder.find(folder);
            return found == by_folder.end() ? std::string("(not listed)") : found->second.name;
        };
        check(reason("Owner-Pack-1.2.3 (1)", "has \"(\"") && name("Owner-Pack-1.2.3 (1)") == "Owner-Pack",
              "skipped: a twice-saved zip's folder says which character, and goes in under the mod's own name");
        check(reason(cafe, "has \"\xc3\xa9\"") && name(cafe) == "Caf__ Park", "skipped: an accent is named whole");
        check(reason(long_folder, "70 characters") && name(long_folder) == std::string(64, 'L'), "skipped: a name too long says how long");
        check(reason("Nested", "further in, at Nested/Nested") && name("Nested") == "Nested", "skipped: a mod one folder in");
        check(reason("Holder", "at Holder/Packs/Inner Mod") && name("Holder") == "Inner Mod", "skipped: a mod two folders in");
        check(by_folder.contains("Dup-1.0.0 (1)") && by_folder["Dup-1.0.0 (1)"].copy && name("Dup-1.0.0 (1)") == "Dup" &&
                  !by_folder["Nested"].copy && !by_folder["Owner-Pack-1.2.3 (1)"].copy,
              "skipped: a second copy of an installed mod is told apart");
        check(reason("Team-Map", "further in, at Team-Map/Team-Map") && name("Team-Map") == "Team-Map" && !by_folder["Team-Map"].copy,
              "skipped: a listed folder with nothing at its top to load and its mod one folder in");
        const auto versions = [&](const std::string& folder, std::string_view version, std::string_view installed, bool newer) {
            const auto found = by_folder.find(folder);
            return found != by_folder.end() && found->second.copy && found->second.version == version &&
                   found->second.installed_version == installed && found->second.newer == newer;
        };
        check(versions("Ver-2.0.0 (1)", "2.0.0", "1.0.0", true), "skipped: a second copy with a newer version says so");
        check(versions("Old-1.9.0 (1)", "1.9.0", "1.10.0", false), "skipped: a second copy with an older version is not newer");
        check(versions("Nest-3.0.0", "3.0.0", "2.5.0", true), "skipped: a package's manifest.json at its top gives the copy's version");
        check(versions("Dup-1.0.0 (1)", "", "", false), "skipped: copies without a manifest.json are not compared");

        const auto fix = [&](const std::string& folder) {
            try { return launcher_mods::fix_skipped(skip_mods, folder); } catch (const std::exception& failure) { return std::string("error: ") + failure.what(); }
        };
        check(error_of([&] { launcher_mods::replace_with_skipped(skip_mods, offered_row(skip_mods, "Nested")); }).find("No other copy") != std::string::npos &&
                  fs::exists(skip_mods / L"Nested" / L"Nested" / L"layout.toc"),
              "replace: only a second copy replaces anything, and a folder that is none is left as it was");
        check(fix("Team-Map") == "Team-Map" && read(skip_mods / L"Team-Map" / L"layout.toc") == "toc" &&
                  read(skip_mods / L"Team-Map" / L"icon.png") == "package icon" && fs::exists(skip_mods / L"Team-Map" / L"manifest.json") &&
                  !fs::exists(skip_mods / L"Team-Map" / L"Team-Map") && !fs::exists(skip_mods / L"Team-Map (rest)"),
              "fix: a listed folder's mod one folder in moves up, with the package's files at the top");
        check(fix("Owner-Pack-1.2.3 (1)") == "Owner-Pack" && read(skip_mods / L"Owner-Pack" / L"layout.toc") == "toc" &&
                  !fs::exists(skip_mods / L"Owner-Pack-1.2.3 (1)"),
              "fix: a folder with a name the game does not take is renamed");
        check(fix(cafe) == "Caf__ Park" && fix(long_folder) == std::string(64, 'L'), "fix: accented and long names are renamed");
        check(fix("Nested") == "Nested" && read(skip_mods / L"Nested" / L"layout.toc") == "toc" &&
                  read(skip_mods / L"Nested" / L"Win32" / L"a.sb") == "bundle" && !fs::exists(skip_mods / L"Nested" / L"Nested") &&
                  !fs::exists(skip_mods / L"Nested (rest)"),
              "fix: a mod in a folder of its own name moves up, and the empty folder it was in goes");
        check(fix("Kept") == "Kept" && read(skip_mods / L"Kept" / L"layout.toc") == "toc" &&
                  read(skip_mods / L"Kept (rest)" / L"__MACOSX" / L"._layout.toc") == "junk",
              "fix: what else the folder held stays, set aside");
        check(fix("Holder") == "Inner Mod" && fs::exists(skip_mods / L"Inner Mod" / L"reskate-plugin.json") &&
                  read(skip_mods / L"Holder" / L"notes" / L"todo.txt") == "keep" && !fs::exists(skip_mods / L"Holder" / L"Packs" / L"Inner Mod"),
              "fix: a mod further in moves out, and the folder it was in keeps the rest");
        check(fix("Thunder (2)") == "Thunder" && read(skip_mods / L"Thunder" / L"icon.png") == "package icon" &&
                  fs::exists(skip_mods / L"Thunder" / L"manifest.json") && !fs::exists(skip_mods / L"Thunder (2)"),
              "fix: Thunderstore's package files at the top go in with the mod, as an install takes them");
        bool copy = false;
        try { launcher_mods::fix_skipped(skip_mods, "Dup-1.0.0 (1)"); } catch (const launcher_mods::AlreadyInstalled& existing) {
            copy = existing.name == "Dup";
        }
        check(copy && read(skip_mods / L"Dup-1.0.0 (1)" / L"layout.toc") == "toc", "fix: a second copy is refused and left as it was");
        check(fix("Ver-2.0.0 (1)").starts_with("error") && read(skip_mods / L"Ver" / L"layout.toc") == "toc" &&
                  read(skip_mods / L"Ver-2.0.0 (1)" / L"layout.toc") == "toc v2",
              "fix: a newer second copy is refused too, both copies left as they were (Replace is its way in)");
        check(fix("Fine Mod").find("loads already") != std::string::npos, "fix: a mod that loads is not moved");
        check(fix("Tool Data").starts_with("error") && read(skip_mods / L"Tool Data" / L"cache" / L"state.bin") == "data",
              "fix: a folder holding no mod is not touched");
        check(fix("../elsewhere").starts_with("error") && fix(".reskate-other").starts_with("error"),
              "fix: only folders of the Mods folder, never ReSkate's own");
        check(!error_of([&] { launcher_mods::remove_skipped(skip_mods, "Fine Mod"); }).empty() &&
                  !error_of([&] { launcher_mods::remove_skipped(skip_mods, "..\\elsewhere"); }).empty() &&
                  fs::exists(skip_mods / L"Fine Mod" / L"layout.toc"),
              "remove: a mod that loads, or anything outside the Mods folder, is refused (the Recycle Bin is not tried here)");

        const auto after = mods::scan_mods(skip_game);
        const auto left = launcher_mods::skipped_folders(after);
        check(left.size() == 4 && std::all_of(left.begin(), left.end(), [](const launcher_mods::SkippedFolder& folder) { return folder.copy; }),
              "skipped: once fixed, only the second copies are left");
        std::set<std::string> loading;
        for (const auto& entry : after.entries)
            if (entry.mod.provides_layout || entry.mod.provides_levels || !entry.mod.park_maps.empty() ||
                fs::exists(entry.mod.directory / mods::plugin_manifest_file))
                loading.insert(entry.mod.name);
        for (const auto* folder : {"Owner-Pack", "Caf__ Park", "Nested", "Kept", "Inner Mod", "Thunder", "Team-Map"})
            check(loading.contains(folder), "fix: the moved mods are in the game's list");
        check(loading.contains(std::string(64, 'L')), "fix: the shortened name is in the game's list");
    }

    std::error_code ignored;
    fs::remove_all(root, ignored);
    if (failures) {
        std::cerr << failures << " mod manager check(s) failed\n";
        return 1;
    }
    std::cout << "Mod manager checks passed.\n";
    return 0;
}
