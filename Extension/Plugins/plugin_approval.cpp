#include "plugin_approval.h"
#include "plugin_api.h"
#include "Engine/Core/Json/json.h"
#include <algorithm>
#include "Engine/Core/Platform/launcher_support.h"
#include <fstream>

namespace dingosdk::plugins {
namespace {
// Each permission as a player reads it, in the words of the documented permissions table, with the
// category chip it is under and how much it matters. Red: other players see it, it changes your game
// settings or it reaches the internet (the table's "What other players see" column). Amber: it controls
// your own game or input, or touches your files. Grey: it only shows things to you or reads. Categories
// come out in the order they first appear here.
// Two calls that could be argued either way: world.environment is red because in a session only the host
// chooses parks, so as host it changes everyone's park; overlay is amber and not harmless because a full
// screen flash is how a plugin can startle or hurt a player (photosensitivity).
struct Capability {
    std::string_view permission, category;
    Risk risk;
    std::string_view phrase;
};
constexpr Capability capabilities[] = {
    {"settings.write", "SETTINGS", Risk::red, "Change your game settings, such as volume and graphics"},
    {"graphics", "SETTINGS", Risk::red, "Adjust live graphics settings and query display HDR"},
    {"settings.read", "SETTINGS", Risk::grey, "Read your game settings"},
    {"net.http", "WEB", Risk::red, "Send requests over the internet"},
    // Red: a file of its own folders goes wherever one of its sites says.
    {"net.upload", "WEB", Risk::red, "Upload any data it writes to its upload hosts"},
    {"links", "WEB", Risk::amber, "Open pages of its sites in your web browser when you press one of its buttons"},
    {"secrets", "WEB", Risk::grey, "Keep sign-ins for its sites, encrypted on your PC, and send them to those sites"},
    {"net.session", "PLAYERS", Risk::red, "Send messages to the same plugin on other players' games"},
    {"throwdowns", "PLAYERS", Risk::red, "Host and manage throwdowns"},
    {"session.skaters", "PLAYERS", Risk::amber, "Hide, touch and read other players' skaters"},
    {"session.nametags", "PLAYERS", Risk::amber, "Change nametags on your game"},
    {"voice.control", "PLAYERS", Risk::amber, "Set how loud each player is to you"},
    {"outfit.stand_ins", "PLAYERS", Risk::grey, "Choose what you see in place of other players' items you don't have"},
    {"session.read", "PLAYERS", Risk::grey, "Read the session and its players"},
    {"chat.send", "CHAT", Risk::red, "Send chat lines as you"},
    {"chat.read", "CHAT", Risk::grey, "Read the session's chat"},
    {"chat.local", "CHAT", Risk::grey, "Show chat notices on your screen"},
    {"chat.commands", "CHAT", Risk::grey, "Add / commands to your chat"},
    {"server", "SERVER", Risk::red, "Moderate, chat and run polls on a server you host"},
    {"server.parks", "SERVER", Risk::red, "Add or remove a server's park mods"},
    {"skater.teleport", "SKATER", Risk::red, "Teleport your skater"},
    {"skater.control", "SKATER", Risk::red, "Control your skater's movement, bails, pushes and physics"},
    {"skater.animation", "SKATER", Risk::red, "Play, edit and record your skater's animations"},
    {"trainer", "SKATER", Risk::red, "Send your skater back to a set point"},
    {"outfit", "SKATER", Risk::red, "Change what your skater wears"},
    {"board", "SKATER", Risk::amber, "Change how your board is drawn"},
    {"skater.read", "SKATER", Risk::grey, "Read your skater's position, speed, state and physics"},
    {"events.tricks", "SKATER", Risk::grey, "Follow your tricks, lines and trick score"},
    {"events.skater", "SKATER", Risk::grey, "Follow your skater's state, bails and launches"},
    {"events.physics", "SKATER", Risk::grey, "Follow your skater's physics every step"},
    {"events.physics.geometry", "SKATER", Risk::grey, "Follow your skater's physics every step"},
    {"marker.read", "SKATER", Risk::grey, "See when you save and return to your marker"},
    {"world.objects", "WORLD", Risk::red, "List, place, move and remove park objects"},
    // Red: real bodies in your game's physics world, pushed with forces, which the game cannot free until it restarts.
    {"world.physics", "WORLD", Risk::red, "Create physical bodies in your world and push them around"},
    {"world.physics.observe", "WORLD", Risk::red, "See what its rays hit, other skaters' shapes included"},
    // Red, like the world.physics it extends: it lets a plugin's bodies meet traffic and whatever
    // else your camera treats as solid. In game runs a camera body stopped at a parked car and was
    // pushed along by a car that drove off (rigid_bodies.h camera_solid_collisions), but what else
    // carries the camera filter's bits has not been seen. The mask shares no bit with the
    // categories named for skaters, ragdolls and boards; whether an actor's shape carries one of
    // its other bits has not been checked.
    {"world.physics.collide", "WORLD", Risk::red, "Make its own physical bodies hit traffic and other solid things"},
    // Amber: only its own parked bodies, but each comes back at any place it asks, every few ticks,
    // where world.physics alone sets a body's place once, at one of eight creations.
    {"world.physics.reuse", "WORLD", Risk::amber, "Bring its own physical bodies back, anywhere in your world"},
    // Red: copies of the world's own collision, solid to whatever the copied shapes were solid to,
    // anywhere the plugin puts them; like its bodies they are parked, never freed.
    {"world.physics.copy", "WORLD", Risk::red, "Copy pieces of the world's collision and put the copies anywhere"},
    // Red: while the plugin keeps asking, one of its bodies decides where your skater is, wherever it goes.
    {"world.physics.follow", "WORLD", Risk::red, "Let one of its physical bodies carry your skater, anywhere it goes, for as long as it keeps asking"},
    {"objects.physics", "WORLD", Risk::red, "Make your own park's objects fall, roll and get knocked over (offline)"},
    {"travel", "WORLD", Risk::red, "Travel to locations and levels"},
    {"world.environment", "WORLD", Risk::red, "Change the time of day, the sun, world controls and parks"},
    {"world.entities", "WORLD", Risk::amber, "Spawn objects that only you see"},
    {"world.sets", "WORLD", Risk::grey, "Place the game's studio lights and backdrops, for you only"},
    {"skater.copy", "WORLD", Risk::grey, "Show a copy of your skater somewhere else, for you only"},
    {"world.ai", "WORLD", Risk::amber, "Spawn and clear AI skaters"},
    {"effects", "WORLD", Risk::amber, "Draw particle effects and decals in the world"},
    {"effects.game", "WORLD", Risk::amber, "Play the game's own particle effects, including ones its store sells"},
    {"world.raycast", "WORLD", Risk::grey, "Cast rays and pick objects in the world"},
    {"world.vehicles", "WORLD", Risk::red, "Take over nearby traffic vehicles and move them"},
    {"camera", "CAMERA", Risk::amber, "Control the camera"},
    {"input", "INPUT", Risk::amber, "Bind your keys, pads and mouse, and read text input"},
    {"input.lease", "INPUT", Risk::amber, "Read one controller's input as the game gets it"},
    {"input.capture", "INPUT", Risk::red, "Keep one controller's input from the game"},
    {"input.write", "INPUT", Risk::amber, "Replace your controller input while you play"},
    // Red: it can relabel anything the game shows, its store's buttons and prices included.
    {"strings", "SCREEN", Risk::red, "Change the text the game shows, in its menus and its store"},
    {"capture", "SCREEN", Risk::amber, "Record your screen"},
    {"viewmodel", "SCREEN", Risk::grey, "Draw a model of its own in front of your camera, such as something held"},
    {"hud", "SCREEN", Risk::amber, "Hide your HUD and change the trick ticker"},
    {"hud.score", "SCREEN", Risk::amber, "Show its own tricks and points in skate.'s score HUD"},
    {"overlay", "SCREEN", Risk::amber, "Draw on your screen, with screen effects, toasts and x-ray view"},
    {"screen.shader", "SCREEN", Risk::red, "Run its own shader on your graphics card, over your whole screen"},
    {"world.shader", "SCREEN", Risk::red, "Run its own shader on your graphics card, drawing into the game's world"},
    {"world.view", "SCREEN", Risk::amber, "Have the game draw the world again each frame (up to two more views, at most a screen's size together), which costs frame rate"},
    {"ui.screen", "SCREEN", Risk::grey, "Open its own screens and dialogs"},
    {"ui.models", "SCREEN", Risk::grey, "Send numbers to its own mod's menus and HUD"},
    {"menu", "SCREEN", Risk::grey, "Edit the game's menu and add its own menu page"},
    {"window", "SCREEN", Risk::amber, "Arrange game windows across displays and query monitors"},
    {"music", "SOUND", Risk::amber, "Read and control your music playback"},
    {"music.listen", "SOUND", Risk::grey, "Read your music's loudness, spectrum and beat"},
    // Amber, though it only reads: other players' voice chat is in the game's sound.
    {"game.listen", "SOUND", Risk::amber, "Read the loudness, spectrum and beat of all the game's sound, voice chat included"},
    {"audio.game_mute", "SOUND", Risk::amber, "Mute the game's sound, voice chat included"},
    {"audio", "SOUND", Risk::grey, "Play, stop and adjust sounds, and keep the game's background sounds quiet"},
    {"audio.ui", "SOUND", Risk::grey, "Play interface sounds"},
    {"files", "FILES", Risk::amber, "Read and write files in its own data folder"},
    // Red: files outside the Mods folder, where the player's own things may be.
    {"files.folders", "FILES", Risk::red, "Read and write files in folders beside the game"},
    {"room", "GAME", Risk::red, "Open and control the character room, where others see your skater"},
    {"process", "GAME", Risk::red, "Launch and manage local co-op game instances"},
    {"game.speed", "GAME", Risk::amber, "Control slow motion and the speed of the game"},
    {"replay", "GAME", Risk::grey, "Read the replay editor and its camera keyframes"},
    // Amber: it changes your replay editor's camera keyframes (only in sessions with none of your own).
    {"replay.write", "GAME", Risk::amber, "Put camera keyframes back into your replay editor"},
    {"variants", "GAME", Risk::grey, "Choose which variant of its mod your game loads"},
    {"progression.read", "GAME", Risk::grey, "Read your progression"},
    {"mods.read", "GAME", Risk::grey, "Read your installed mods and their content"},
    {"storage", "BASIC", Risk::grey, "Keep its own saved data"},
    {"console", "BASIC", Risk::grey, "Add console commands"}};
}

std::optional<Manifest> read_manifest(const std::filesystem::path& directory) {
    try {
        std::string error;
        const auto text = read_package_file(directory / manifest_file, maximum_manifest_bytes, error);
        if (error.empty()) return parse_manifest(text);
    } catch (const std::exception&) {}
    return std::nullopt;
}

std::optional<Manifest> read_manifest(const PluginSources& sources) {
    const auto found = sources.find(plugin_source_key(manifest_file));
    if (found == sources.end()) return std::nullopt;
    try { return parse_manifest(found->second); } catch (const std::exception&) { return std::nullopt; }
}

PluginSnapshot plugin_snapshot(const std::filesystem::path& directory) {
    namespace fs = std::filesystem;
    const auto maximum_source_bytes = Limits{}.source_bytes;
    const auto maximum_snapshot_bytes = Limits{}.memory;
    PluginSnapshot result;
    auto sources = std::make_shared<PluginSources>();
    std::string manifest_error;
    const auto manifest_text = read_package_file(directory / manifest_file, maximum_manifest_bytes, manifest_error);
    if (manifest_error.empty()) sources->emplace(plugin_source_key(manifest_file), manifest_text);
    else result.error = std::string(manifest_file) + " " + manifest_error;
    fs::path root = directory;
    if (manifest_error.empty()) {
        try {
            const auto manifest = parse_manifest(manifest_text);
            if (const auto slash = manifest.entry.find('/'); slash != std::string::npos) root = directory / manifest.entry.substr(0, slash);
        } catch (const std::exception&) {}
    }
    std::vector<fs::path> files{directory / manifest_file};
    std::error_code iteration_error;
    for (fs::recursive_directory_iterator it(root, iteration_error), end; !iteration_error && it != end; it.increment(iteration_error)) {
        std::error_code status_error;
        if (it->is_regular_file(status_error)) files.push_back(it->path());
        if (status_error && result.error.empty()) result.error = it->path().string() + " cannot be checked for a source snapshot";
    }
    if (iteration_error && result.error.empty()) result.error = root.string() + " could not be scanned for a source snapshot";
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    // Each file by its own SHA-256, then the sorted list of "path NUL digest newline" lines: no file
    // can lend bytes to the next one's name.
    std::string listing;
    std::size_t captured_bytes = 0;
    for (const auto& file : files) {
        const auto relative = file.lexically_relative(directory).generic_u8string();
        const std::string name(relative.begin(), relative.end());
        std::string digest;
        if (name == manifest_file && manifest_error.empty()) {
            digest = launcher::sha256_bytes(manifest_text);
        } else if (plugin_source_key(name).ends_with(".lua") || plugin_source_key(name).ends_with(".luau")) {
            std::string read_error;
            const auto source = read_package_file(file, maximum_source_bytes, read_error);
            if (read_error.empty()) {
                digest = launcher::sha256_bytes(source);
                if (source.size() > maximum_snapshot_bytes - std::min(captured_bytes, maximum_snapshot_bytes)) {
                    if (result.error.empty()) result.error = name + " makes the plugin source snapshot larger than " +
                                                              std::to_string(maximum_snapshot_bytes >> 20) + " MB";
                } else {
                    captured_bytes += source.size();
                    sources->emplace(plugin_source_key(name), source);
                }
            } else {
                if (result.error.empty()) result.error = name + " " + read_error;
                try { digest = launcher::sha256_file(file); } catch (const std::exception&) { digest = "unreadable"; }
            }
        } else {
            try { digest = launcher::sha256_file(file); } catch (const std::exception&) { digest = "unreadable"; }
        }
        listing += name;
        listing += '\0';
        listing += digest;
        listing += '\n';
    }
    if (manifest_error.empty()) {
        try {
            const auto manifest = parse_manifest(manifest_text);
            if (!sources->contains(plugin_source_key(manifest.entry)) && result.error.empty())
                result.error = manifest.entry + " is missing from the plugin source snapshot";
        } catch (const std::exception&) {}
    }
    result.fingerprint = std::to_string(files.size()) + '-' + launcher::sha256_bytes(listing);
    result.sources = std::move(sources);
    return result;
}

std::string plugin_fingerprint(const std::filesystem::path& directory) {
    return plugin_snapshot(directory).fingerprint;
}

std::string_view permission_category(std::string_view name) {
    for (const auto& capability : capabilities)
        if (capability.permission == name) return capability.category;
    return {};
}

std::vector<PermissionGroup> permission_groups(const Manifest& manifest) {
    std::vector<PermissionGroup> result;
    const auto add = [&](std::string_view category, Risk risk, std::string permission, std::string text) {
        auto group = std::find_if(result.begin(), result.end(), [&](const PermissionGroup& g) { return g.category == category; });
        if (group == result.end()) {
            result.push_back({std::string(category), risk, {}, {}, 0});
            group = result.end() - 1;
        }
        if (!permission.empty() && std::find(group->permissions.begin(), group->permissions.end(), permission) == group->permissions.end())
            group->permissions.push_back(std::move(permission));
        if (std::find(group->phrases.begin(), group->phrases.end(), text) != group->phrases.end()) return;
        // The phrases that make the category as risky as it is come first.
        if (risk > group->risk) {
            group->risk = risk;
            group->loud = 0;
        }
        if (risk == group->risk) group->phrases.insert(group->phrases.begin() + static_cast<std::ptrdiff_t>(group->loud++), std::move(text));
        else group->phrases.push_back(std::move(text));
    };
    for (const auto& capability : capabilities) {
        if (!manifest.permissions.contains(capability.permission)) continue;
        auto text = std::string(capability.phrase);
        if (capability.permission == "files.folders" && !manifest.folders.empty()) {
            text += " (";
            for (const auto& folder : manifest.folders) text += (&folder == &manifest.folders.front() ? "" : ", ") + folder;
            text += ')';
        }
        if (capability.permission == "net.upload" && !manifest.upload_hosts.empty()) {
            text += " (";
            for (const auto& host : manifest.upload_hosts) text += (&host == &manifest.upload_hosts.front() ? "" : ", ") + host;
            text += ')';
        }
        // Its sites go beside each permission that reaches them, so links alone still names them.
        if ((capability.permission == "net.http" || capability.permission == "links" || capability.permission == "secrets") &&
            !manifest.domains.empty()) {
            text += " (";
            for (const auto& domain : manifest.domains) text += (&domain == &manifest.domains.front() ? "" : ", ") + domain;
            text += ')';
        }
        add(capability.category, capability.risk, std::string(capability.permission), std::move(text));
    }
    // A permission this has no words for is shown by its name, and is not taken lightly.
    for (const auto& name : manifest.permissions)
        if (permission_category(name).empty()) add("OTHER", Risk::amber, name, name);
    if (result.empty()) add("BASIC", Risk::grey, {}, "No special permissions: only what every plugin has");
    // The ones that matter first, each risk in the order the table lists its categories.
    std::stable_sort(result.begin(), result.end(), [](const PermissionGroup& a, const PermissionGroup& b) { return a.risk > b.risk; });
    return result;
}

std::string approval_prompt(const std::vector<PermissionGroup>& groups) {
    const auto join = [](const std::vector<std::string>& actions) {
        std::string text;
        for (std::size_t i = 0; i < actions.size(); ++i) {
            if (i) text += i + 1 == actions.size() ? " and " : ", ";
            text += actions[i];
        }
        return text;
    };
    std::string text = "This mod includes a plugin - a script that runs inside your game.\n\nWhat it can do\n";
    bool has_permissions = false;
    for (const auto& group : groups) {
        if (group.permissions.empty()) continue;
        has_permissions = true;
        const auto has = [&](std::string_view permission) {
            return std::find(group.permissions.begin(), group.permissions.end(), permission) != group.permissions.end();
        };
        std::vector<std::string> actions;
        if (group.category == "SETTINGS") {
            const bool changes = has("settings.write") || has("graphics");
            actions.push_back(has("settings.read") && changes ? "Read and change game settings"
                               : has("settings.read") ? "Read game settings" : "Change game settings");
        } else if (group.category == "WEB") {
            if (has("net.http")) actions.push_back("send requests over the internet");
            if (has("net.upload")) actions.push_back("upload what it writes to its upload hosts");
            if (has("links")) actions.push_back("open web pages");
            if (has("secrets")) actions.push_back("keep sign-ins");
        } else if (group.category == "PLAYERS") {
            std::vector<std::string> session;
            if (has("session.read")) session.push_back("read your session and its players");
            if (has("session.skaters")) session.push_back("hide, touch, or read other players' skaters");
            if (has("session.nametags")) session.push_back("change the nametags you see");
            if (has("voice.control")) session.push_back("set how loud each player sounds to you");
            if (has("outfit.stand_ins")) session.push_back("choose what you see in place of other players' items you don't have");
            if (!session.empty()) actions.push_back(join(session));
            if (has("net.session")) actions.push_back("send messages to other players using the same plugin");
            if (has("throwdowns")) actions.push_back("host and manage throwdowns");
        } else if (group.category == "CHAT") {
            if (has("chat.read")) actions.push_back("read chat");
            if (has("chat.send")) actions.push_back("send chat lines as you");
            if (has("chat.local")) actions.push_back("show chat notices on your screen");
            if (has("chat.commands")) actions.push_back("add / commands to your chat");
        } else if (group.category == "SERVER") {
            if (has("server")) actions.push_back("moderate servers you host");
            if (has("server.parks")) actions.push_back("add or remove park mods on servers you host");
        } else if (group.category == "SKATER") {
            if (has("skater.teleport")) actions.push_back("teleport your skater");
            if (has("skater.control")) actions.push_back("control your skater's movement, bails, pushes, and physics");
            if (has("trainer")) actions.push_back("send your skater back to a set point");
            if (has("skater.animation")) actions.push_back("play, edit, or record skater animations");
            if (has("outfit")) actions.push_back("change what your skater wears");
            if (has("board")) actions.push_back("change how your board is drawn");
            if (has("skater.read")) actions.push_back("read your skater's position, speed, state, and physics");
            if (has("events.tricks")) actions.push_back("follow your tricks, lines, and score");
            if (has("events.skater")) actions.push_back("follow your skater's state, bails, and launches");
            if (has("events.physics.geometry")) actions.push_back("follow detailed skater physics, including geometry, each step");
            else if (has("events.physics")) actions.push_back("follow your skater's physics each step");
            if (has("marker.read")) actions.push_back("see when you save and return to your marker");
        } else if (group.category == "WORLD") {
            if (has("world.objects")) actions.push_back("list and edit park objects");
            // Both permissions require world.physics. Mention each one requested in the same
            // sentence so the full question stays short even when a body can do both.
            if (has("world.physics")) {
                const bool collide = has("world.physics.collide");
                if (has("world.physics.follow"))
                    actions.push_back(collide ? "create physical bodies that hit traffic, push them, and let them carry your skater"
                                              : "create physical bodies, push them, carry your skater");
                else
                    actions.push_back(collide ? "create physical bodies that hit traffic too, and push them around"
                                              : "create physical bodies in your world and push them around");
            }
            if (has("world.physics.observe")) actions.push_back("see what its rays hit, other skaters' shapes included");
            if (has("world.physics.reuse")) actions.push_back("reuse its own parked bodies");
            if (has("world.physics.copy")) actions.push_back("copy pieces of the world's collision and place the copies");
            if (has("objects.physics")) actions.push_back("make your own park's objects fall, roll, and get knocked over (offline)");
            if (has("travel")) actions.push_back("travel to locations and levels");
            if (has("world.environment")) actions.push_back("change parks, world controls, the sun, and time of day");
            if (has("world.entities")) actions.push_back("spawn objects visible only to you");
            if (has("world.sets")) actions.push_back("place the game's studio lights and backdrops");
            if (has("skater.copy")) actions.push_back("show a copy of your skater somewhere else");
            if (has("world.ai")) actions.push_back("spawn or clear AI skaters");
            if (has("effects")) actions.push_back("draw particle effects and decals");
            if (has("effects.game")) actions.push_back("play the game's own particle effects");
            if (has("world.raycast")) actions.push_back("probe the world and pick objects");
            if (has("world.vehicles")) actions.push_back("take over nearby traffic vehicles and move them");
        } else if (group.category == "CAMERA") {
            actions.push_back("control the camera");
        } else if (group.category == "INPUT") {
            if (has("input")) actions.push_back("bind keys, pads, and mouse, and read text input");
            if (has("input.lease")) actions.push_back("read one controller's input as the game gets it");
            if (has("input.capture")) actions.push_back("keep one controller's input from the game");
            if (has("input.write")) actions.push_back("replace your controller input while you play");
        } else if (group.category == "SCREEN") {
            if (has("strings")) actions.push_back("change the text the game shows, in its menus and its store");
            if (has("capture")) actions.push_back("record your screen");
            if (has("viewmodel")) actions.push_back("draw a model in front of your camera");
            if (has("hud")) actions.push_back("hide your HUD or change the trick ticker");
            if (has("hud.score")) actions.push_back("show its own tricks and points in skate.'s score HUD (they never count)");
            if (has("overlay")) actions.push_back("draw on screen, including screen effects");
            if (has("screen.shader")) actions.push_back("run its own shader over your whole screen");
            if (has("world.shader")) actions.push_back("run its own shader drawing into the game's world");
            if (has("world.view")) actions.push_back("have the game draw the world again each frame");
            if (has("ui.screen")) actions.push_back("open plugin screens and dialogs");
            if (has("ui.models")) actions.push_back("send numbers to its own mod's menus and HUD");
            if (has("menu")) actions.push_back("edit the game's menu and add menu pages");
            if (has("window")) actions.push_back("arrange windows");
        } else if (group.category == "SOUND") {
            // (In one line: the question with every permission stays under 3500 characters.)
            const bool game_too = has("game.listen");
            if (has("music") && has("music.listen")) actions.push_back(game_too ? "control and hear music, game, voice chat" : "read, control and hear music playback");
            else if (has("music")) actions.push_back("read and control music playback");
            else if (has("music.listen")) actions.push_back(game_too ? "hear your music's and the game's loudness and beat, voice chat included" : "hear your music's loudness and beat");
            if (game_too && !has("music.listen")) actions.push_back("hear the game's loudness and beat, voice chat included");
            if (has("audio")) actions.push_back("play, stop, and adjust sounds, and quiet the game's background");
            if (has("audio.ui")) actions.push_back("play interface sounds");
            if (has("audio.game_mute")) actions.push_back("mute the game");
        } else if (group.category == "FILES") {
            actions.push_back("read and write files in its own data folder");
        } else if (group.category == "GAME") {
            if (has("game.speed")) actions.push_back("control game speed and slow motion");
            if (has("room")) actions.push_back("open and control the character room, where others see your skater");
            if (has("replay")) actions.push_back(has("replay.write") ? "read the replay editor and restore keyframes" : "read the replay editor");
            else if (has("replay.write")) actions.push_back("restore replay editor keyframes");
            if (has("process")) actions.push_back("manage local co-op instances");
            if (has("variants")) actions.push_back("choose variants for its mod");
            if (has("progression.read")) actions.push_back("read progression");
            if (has("mods.read")) actions.push_back("read installed mods and their content");
        } else if (group.category == "BASIC") {
            if (has("storage")) actions.push_back("keep its own saved data");
            if (has("console")) actions.push_back("add console commands");
        } else {
            for (const auto& permission : group.permissions) actions.push_back("use the " + permission + " permission");
        }
        if (!actions.empty()) {
            auto summary = join(actions);
            if (summary.front() >= 'a' && summary.front() <= 'z') summary.front() = static_cast<char>(summary.front() - ('a' - 'A'));
            text += "- " + summary + "\n";
        }
    }
    if (!has_permissions) text += "- No special permissions\n";
    text += "\nOnly turn it on if you trust its source. Full permissions: Insert menu -> Plugins -> Plugin Manager.\n";
    text += "The rest of the mod works with the plugin off.";
    return text;
}

Approvals::Approvals(std::filesystem::path file, bool read_only)
    : read_only_(read_only), file_(std::move(file)) {
    try {
        std::ifstream input(file_, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto json = Json::parse(text, {1 << 20, 4, 65536});
        for (const auto& [id, record] : json.items())
            if (record.is_object() && record.contains("fingerprint") && record.at("fingerprint").is_string())
                records_[id] = {record.at("fingerprint").string(), record.contains("on") && record.at("on").is_boolean() && record.at("on").get<bool>()};
    } catch (const std::exception&) {} // no file yet, or one that cannot be read: every plugin asks
}

Approval Approvals::state(std::string_view id, std::string_view fingerprint) {
    std::unique_lock lock(mutex_);
    const auto found = records_.find(id);
    if (found == records_.end()) return Approval::asking;
    if (found->second.fingerprint != fingerprint) {
        if (read_only_ || !developer_) return Approval::asking;
        const bool on = found->second.on;
        lock.unlock();
        set(id, fingerprint, on);
        return on ? Approval::on : Approval::off;
    }
    return found->second.on ? Approval::on : Approval::off;
}

void Approvals::set(std::string_view id, std::string_view fingerprint, bool on) {
    if (read_only_) return;
    std::lock_guard lock(mutex_);
    records_[std::string(id)] = {std::string(fingerprint), on};
    auto json = Json::object();
    for (const auto& [name, record] : records_) {
        auto& item = json[name];
        item["fingerprint"] = record.fingerprint;
        item["on"] = record.on;
    }
    try {
        std::filesystem::create_directories(file_.parent_path());
        auto temporary = std::filesystem::path(file_) += ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            const auto text = json.dump(2);
            if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) throw std::runtime_error("cannot write it");
        }
        std::filesystem::rename(temporary, file_);
    } catch (const std::exception&) { // kept for this run; the next answer tries to save again
        std::error_code ignored;
        std::filesystem::remove(std::filesystem::path(file_) += ".tmp", ignored);
    }
}
}
