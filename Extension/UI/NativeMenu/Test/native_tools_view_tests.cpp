#include "Extension/UI/NativeMenu/native_tools_view.h"
#include <cstdio>
#include <stdexcept>

using namespace dingosdk;
using namespace dingosdk::native_tools;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
struct Capture {
    unsigned calls{};
    std::string command, root, destination, spawn;
    overlay::DebugRequest debug;
};
int main() {
    try {
        {
            // A BAM root with its seven time-of-day layers, as the level scan finds them.
            WorldLayerCatalog catalog{{{"Levels/Game/BAM_LevelRoot/Root", WorldMap::bam, -1, true}}, {0}, {}};
            for (const auto* time : time_of_day_keys) {
                const auto slot = static_cast<unsigned>(catalog.nodes.size());
                catalog.nodes.push_back({std::string("Levels/Game/BAM_LevelRoot/TOD_") + time, WorldMap::bam, 0, false});
                catalog.layers.push_back({std::string("bam_tod_") + time, time, "", WorldMap::bam, slot, slot, "Lighting"});
            }
            // Its high lighting tier's seven, one of them with a schematic beside it, and a tier with only some.
            for (const auto* time : time_of_day_keys) {
                const auto slot = static_cast<unsigned>(catalog.nodes.size());
                catalog.nodes.push_back({std::string("Levels/Game/BAM_LevelRoot/High_TOD_") + time, WorldMap::bam, 0, false});
                catalog.layers.push_back({std::string("bam_high_tod_") + time, time, "", WorldMap::bam, slot, slot, "Lighting"});
            }
            for (const auto* key : {"bam_high_tod_5_night_schematic", "bam_low_tod_2_noon", "bam_low_tod_5_night"}) {
                const auto slot = static_cast<unsigned>(catalog.nodes.size());
                catalog.nodes.push_back({std::string("Levels/Game/BAM_LevelRoot/") + key, WorldMap::bam, 0, false});
                catalog.layers.push_back({key, key, "", WorldMap::bam, slot, slot, "Lighting"});
            }
            install_world_layer_catalog(std::move(catalog));
            // Forcing a time switches the map's own layer and the complete tier's together; nothing else.
            const auto groups = time_of_day_layers(WorldMap::bam);
            for (std::size_t n = 0; n < groups.size(); ++n) {
                check(groups[n].size() == 2, "the map's own and the high tier's, each time");
                check(world_layers()[groups[n][0]].key == std::string("bam_tod_") + time_of_day_keys[n], "the map's own first");
                check(world_layers()[groups[n][1]].key == std::string("bam_high_tod_") + time_of_day_keys[n], "then the high tier's");
            }
            check(time_of_day_layers(WorldMap::grom).front().empty(), "a map with no time layers has none");
        }
        State state;
        overlay::Model model;
        Capture capture;
        overlay::CallbacksV3 cb;
        cb.user = &capture;
        cb.queue_load = [](void* user, const char* root, const char*, const char* destination, const char* spawn, char*, std::size_t) {
            auto& c = *static_cast<Capture*>(user); ++c.calls; c.root = root; c.destination = destination; c.spawn = spawn; return true;
        };
        cb.queue_debug = [](void* user, const overlay::DebugRequest& request, char*, std::size_t) {
            auto& c = *static_cast<Capture*>(user); ++c.calls; c.debug = request; return true;
        };
        cb.queue_console_command = [](void* user, const char* command, char*, std::size_t) {
            auto& c = *static_cast<Capture*>(user); ++c.calls; c.command = command; return true;
        };
        model.levels = {{std::string(root_asset), "Root"}, {"Studio/Example", "Studio", {"EntryA"}, {}, false}};
        model.can_queue_load = true;
        activate(state, model, cb, "select-level", "Studio/Example");
        check(capture.calls == 0 && state.destination == "Studio/Example", "Selecting a detached level must not load it");
        activate(state, model, cb, "load-level", "");
        check(capture.calls == 1 && capture.root == root_asset && capture.destination == "Studio/Example" && capture.spawn == "EntryA", "Detached level uses its sole manifest spawn automatically");
        model.levels.back().native_registered = true;
        activate(state, model, cb, "load-level", "");
        check(capture.calls == 2 && capture.spawn.empty(), "Registered level uses the engine's default spawn without retaining a previous selection");
        check(state.feedback.empty(), "Accepted changes do not display queue diagnostics");
        model.multiplayer.active = true;
        check(!can_load(state, model, cb), "Guest cannot load a level even with an otherwise ready loader");
        const auto guest_page = render(state, model, cb, 0);
        check(std::none_of(guest_page.main.begin(), guest_page.main.end(), [](const auto& row) {
            return row.command == "select-level";
        }), "Guest level choices are visibly locked");
        check(std::none_of(guest_page.side.begin(), guest_page.side.end(), [](const auto& row) {
            return row.command == "load-level";
        }), "Guest load button has no activation delegate");
        activate(state, model, cb, "load-level", "");
        check(capture.calls == 2 && state.feedback == "Only the lobby host can change levels.",
            "A stale level action cannot load after joining a host");
        model.multiplayer.hosting = true;
        check(can_load(state, model, cb), "Host retains level controls");
        model.multiplayer = {};
        check(can_load(state, model, cb), "Level controls return when the host ends the lobby");
        model.multiplayer.lobby_joining = true;
        check(!can_load(state, model, cb), "Joining cannot race a manual level change");
        model.multiplayer = {};
        model.can_queue_load = false;
        activate(state, model, cb, "load-level", "");
        check(capture.calls == 2, "Stale load button cannot queue during transition");
        model.can_queue_load = true;
        model.levels.pop_back();
        activate(state, model, cb, "load-level", "");
        check(capture.calls == 2 && state.destination.empty(), "Removed level selection must not load");
        model.world.map = WorldMap::bam; model.parks.available = true;
        activate(state, model, cb, "park-lot", "financial");
        activate(state, model, cb, "park-family", "");
        activate(state, model, cb, "load-park", "");
        check(capture.command == "park financial flumppark_01", "Selected park targets its own lot");
        const auto calls = capture.calls;
        model.parks.controlled_by_host = true;
        activate(state, model, cb, "load-park", "");
        check(capture.calls == calls, "Host ownership is rechecked on activation");
        activate(state, model, cb, "noclip", "");
        check(capture.calls == calls, "Unavailable debug control cannot queue");
        model.debug.noclip = true;
        activate(state, model, cb, "noclip", "");
        check(capture.debug.action == overlay::DebugAction::set_noclip && !capture.debug.enabled, "Active noclip can always be disabled");
        model.graphics.available = true; model.graphics.ready[0] = true; model.graphics.enabled[0] = false;
        activate(state, model, cb, "graphics", "film_grain");
        check(capture.command == "graphics film_grain 1", "Toggle reads effective authored graphic state");
        model.progression.challenges_enabled = true; model.progression.challenges_hidden = true;
        activate(state, model, cb, "challenges", "");
        check(capture.command == "challenges 1", "Hidden challenges use show command");
        model.world.ready = true; model.world_controls.population_available = true;
        model.world_controls.choices.traffic = 3;
        activate(state, model, cb, "traffic", "");
        check(capture.command == "environment traffic -1", "Population cycles back to authored default");
        const auto locked_parks = render(state, model, cb, parks_section);
        const auto load = std::find_if(locked_parks.side.begin(), locked_parks.side.end(), [](const auto& row) { return row.id == "load-park"; });
        check(load != locked_parks.side.end() && load->command.empty(), "Host-owned park action is visibly unavailable");
        cb.queue_debug = [](void*, const overlay::DebugRequest&, char* result, std::size_t size) {
            std::snprintf(result, size, "Queued for the game update thread."); return true;
        };
        activate(state, model, cb, "noclip", "");
        check(state.feedback.empty(), "Successful callback diagnostics stay out of the menu");
        model.debug.status = "Native callback diagnostic";
        const auto player_page = render(state, model, cb, player_section);
        check(std::none_of(player_page.side.begin(), player_page.side.end(), [](const auto& row) {
            return row.title.find("Native callback") != std::string::npos;
        }), "Debug model status stays out of the player menu");
        const auto find = [](const std::vector<Row>& rows, std::string_view id) {
            return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id; });
        };
        // Keyframe smoothing sits with what you see, under the replay editor.
        const auto smoothing_row = [&] {
            const auto page = render(state, model, cb, visuals_section);
            const auto row = find(page.main, "keyframe-smoothing");
            return row == page.main.end() ? Row{} : *row;
        };
        check(smoothing_row().title == "Keyframe smoothing: Off" && smoothing_row().command.empty(),
              "Keyframe smoothing waits until it started");
        model.keyframe_smoothing = {true, false};
        activate(state, model, cb, "keyframe-smoothing", "");
        check(smoothing_row().command == "keyframe-smoothing" && capture.command == "keysmooth on", "Keyframe smoothing turns on");
        model.keyframe_smoothing = {true, true};
        activate(state, model, cb, "keyframe-smoothing", "");
        check(smoothing_row().title == "Keyframe smoothing: On" && capture.command == "keysmooth off", "and off again");
        // Its smoothness steps down a quarter at a time and wraps to the smoothest; only while it is on.
        model.keyframe_smoothing = {true, true, 1.0f};
        activate(state, model, cb, "keyframe-smoothness", "");
        check(capture.command == "keysmooth amount 0.75", "Keyframe smoothness steps from 100% to 75%");
        model.keyframe_smoothing.amount = 0.1f;
        activate(state, model, cb, "keyframe-smoothness", "");
        check(capture.command == "keysmooth amount 1", "and from the lowest back to 100%");
        capture.command.clear();
        model.keyframe_smoothing = {true, false, 1.0f};
        activate(state, model, cb, "keyframe-smoothness", "");
        check(capture.command.empty(), "Keyframe smoothness waits until smoothing is on");
        model.multiplayer.local_name = "steam_name";
        model.player_card = {true, "Card Name", {}};
        const auto card_page = render(state, model, cb, player_section);
        const auto field = find(card_page.side, "card-name");
        check(field != card_page.side.end() && field->input && field->title == "steam_name" && field->argument == "Card Name",
            "Card name field shows the Steam name as its hint and the saved name as its text");
        check(find(card_page.side, "card-name-reset")->command == "card-name-reset", "A custom card name can be reset");
        model.player_card.custom_name.clear();
        const auto steam_page = render(state, model, cb, player_section);
        check(find(steam_page.side, "card-name-reset")->command.empty(), "Steam name reset is idle without a custom name");
        {
            State parks;
            overlay::Model m;
            m.world.map = WorldMap::bam;
            m.parks.available = true;
            m.parks.choices.fill("flumppark_01");
            Capture log;
            auto controls = cb;
            controls.user = &log;
            const auto control = [&](const Page& page, std::string_view id) -> const Row& {
                const auto found = find(page.main, id);
                check(found != page.main.end() && found->button, "Random park controls are controller-focusable buttons");
                return *found;
            };
            auto page = render(parks, m, controls, parks_section);
            check(control(page, "load-random-parks").title == "Load Random Parks" &&
                control(page, "load-random-parks").command == "load-random-parks", "Controller exposes random loading for all lots");
            check(control(page, "park-random-on-launch").title == "Randomize on Launch: Off", "Launch toggle reads the shared preference");
            parks.parks.fill("megapark_01");
            activate(parks, m, controls, "load-random-parks", {});
            check(log.calls == 1 && log.command == "park random", "Random loading queues one shared command, not three separate rolls");
            check(parks.parks == ParkChoices{}, "Accepted random loading discards every staged layout");
            sync(parks, m);
            check(parks.parks == m.parks.choices, "A reroll of the same saved layouts still replaces staged selections");

            m.parks.controlled_by_host = true;
            page = render(parks, m, controls, parks_section);
            check(control(page, "load-random-parks").command.empty(), "Guests cannot activate random loading");
            activate(parks, m, controls, "load-random-parks", {});
            check(log.calls == 1, "A stale random button cannot load after joining a host");
            activate(parks, m, controls, "park-random-on-launch", {});
            check(log.calls == 2 && log.command == "park random-on-launch 1", "Guests can save their own next-launch preference");
            m.parks.randomize_on_launch = true;
            page = render(parks, m, controls, parks_section);
            check(control(page, "park-random-on-launch").title == "Randomize on Launch: On", "Controller reflects changes from the other menu");
            activate(parks, m, controls, "park-random-on-launch", {});
            check(log.calls == 3 && log.command == "park random-on-launch 0", "Launch toggle uses the latest shared state");

            // A role on a dedicated server with every command (the park one among them).
            m.multiplayer.dedicated = m.multiplayer.server_admin = m.multiplayer.server_all_commands = true;
            page = render(parks, m, controls, parks_section);
            check(!control(page, "load-random-parks").command.empty(), "Dedicated-server admins keep random park controls");
            activate(parks, m, controls, "load-random-parks", {});
            check(log.calls == 4 && log.command == "park random", "Server admin sends one shared command for server-side routing");
            m.world.map = WorldMap::grom;
            activate(parks, m, controls, "load-random-parks", {});
            check(log.calls == 4, "Random loading is unavailable on maps without these park lots");
            m.world.map = WorldMap::bam;
            m.parks.available = false;
            activate(parks, m, controls, "load-random-parks", {});
            activate(parks, m, controls, "park-random-on-launch", {});
            check(log.calls == 4, "Unavailable park controls cannot queue actions");
            m.parks.available = true;
            controls.queue_console_command = nullptr;
            page = render(parks, m, controls, parks_section);
            check(control(page, "load-random-parks").command.empty() && control(page, "park-random-on-launch").command.empty(),
                "Missing command callbacks disable both controls");
            controls.queue_console_command = [](void*, const char*, char*, std::size_t) { return false; };
            parks.parks.fill("megapark_01");
            activate(parks, m, controls, "load-random-parks", {});
            check(parks.parks[0] == "megapark_01" && !parks.feedback.empty(), "A rejected queue retains staged choices and reports failure");
        }
        {
            // Time of day forces one of a map's seven time layers, others off.
            overlay::Model world;
            world.world.available = world.world.ready = true;
            world.world.map = WorldMap::bam;
            world.world.supported.assign(world_layers().size(), true);
            // The high tier is the one the game loaded: its noon is on.
            for (std::size_t i = 0; i < world_layers().size(); ++i)
                if (world_layers()[i].key == "bam_high_tod_2_noon") world.world.enabled[i] = true;
            State tod;
            Capture log;
            overlay::CallbacksV3 record;
            record.user = &log;
            record.queue_console_command = [](void* user, const char* command, char*, std::size_t) {
                auto& c = *static_cast<Capture*>(user); ++c.calls; c.command = command; return true;
            };
            check(time_of_day_available(world, record) && time_of_day(world) == 0, "Time of day starts at the level's default");
            activate(tod, world, record, "time-of-day", {});
            check(log.calls == 14 && log.command == "world bam_high_tod_1_morning on",
                "Cycling selects Morning last, after the others are off, the high tier's with the map's own");
            for (unsigned slot = 0; slot < time_of_day_keys.size(); ++slot)
                world.world.choices[time_of_day_layer(WorldMap::bam, slot)] = slot == 4 ? "on" : "off";
            check(time_of_day(world) == 5, "A single forced layer reads back as that time");
            const auto page = render(tod, world, record, 0);
            check(std::any_of(page.side.begin(), page.side.end(), [](const auto& row) { return row.title == "Time of day: Night"; }),
                "The World page shows the current time of day");
            for (unsigned slot = 0; slot < 6; ++slot) activate(tod, world, record, "time-of-day", {});
            world.world.choices[time_of_day_layer(WorldMap::bam, 6)] = "on";
            check(time_of_day(world) == 0, "Two forced times read as no single choice");
            for (auto& choice : world.world.choices) choice = "default";
            world.world.choices[time_of_day_layer(WorldMap::bam, 6)] = "on";
            for (unsigned slot = 0; slot < 6; ++slot) world.world.choices[time_of_day_layer(WorldMap::bam, slot)] = "off";
            log.calls = 0;
            activate(tod, world, record, "time-of-day", {});
            check(log.calls == 7 && log.command == "world bam_tod_7_weathernight default",
                "Cycling past the last time returns them all to default (the tier's already were default: left out)");
            // Every tier the level has is given the time picked, in use or not, so one the game takes up later has it too
            // (where the choices are applied, a tier not in use is left at the level's own: time_of_day_left_out).
            for (auto& choice : world.world.choices) choice = "default";
            world.world.enabled.assign(world_layers().size(), std::nullopt);
            for (std::size_t i = 0; i < world_layers().size(); ++i)
                if (world_layers()[i].key == "bam_high_tod_1_morning") world.world.choices[i] = "on";
            {
                const auto lines = time_of_day_commands(world, 2);
                check(lines.size() == 14 && lines.back() == "world bam_high_tod_2_noon on" &&
                          std::find(lines.begin(), lines.end(), "world bam_tod_2_noon on") != lines.end() &&
                          std::find(lines.begin(), lines.end(), "world bam_high_tod_1_morning off") != lines.end(),
                      "A tier not loaded now is given the time too");
            }
            // Where the choices are applied: a tier none of whose seven the level had is left at its own, the map's own
            // seven never; one whose noon it had is in use, between two times too, when nothing of it is loaded.
            {
                const auto layers = time_of_day_layers(WorldMap::bam);
                std::vector<bool> had(world_layers().size());
                const auto was_loaded = [&](std::size_t layer) { return static_cast<bool>(had[layer]); };
                auto left_out = time_of_day_left_out(layers, was_loaded);
                check(layers.front().size() >= 2 && left_out[layers[0][1]] && left_out[layers[4][1]] &&
                          std::none_of(layers.begin(), layers.end(), [&](const auto& time) { return static_cast<bool>(left_out[time[0]]); }),
                      "A tier the level did not have is left out, the map's own never");
                for (std::size_t i = 0; i < world_layers().size(); ++i)
                    if (world_layers()[i].key == "bam_high_tod_2_noon") had[i] = true;
                left_out = time_of_day_left_out(layers, was_loaded);
                check(std::none_of(left_out.begin(), left_out.end(), [](bool out) { return out; }), "A tier the level had is in use");
            }
            for (auto& choice : world.world.choices) choice = "default";
            // A dedicated server's admin asks the server, as the console's tod does; failing that, short requests.
            world.world.controlled_by_host = true;
            world.multiplayer.dedicated = true;
            world.multiplayer.server_commands = {"tod", "layers"};
            check(time_of_day_commands(world, 5) == std::vector<std::string>{"mp server tod night"}, "An admin asks the server for the time");
            world.multiplayer.server_commands = {"layers"};
            for (const auto& line : time_of_day_commands(world, 5))
                check(line.starts_with("mp server layers ") && line.size() - std::string_view("mp server ").size() <= 320,
                      "Each request to the server fits its limit");
            world.world.controlled_by_host = false;
            world.multiplayer = {};
            for (std::size_t i = 0; i < world_layers().size(); ++i)
                if (world_layers()[i].key == "bam_high_tod_2_noon") world.world.enabled[i] = true;
            // A tier this level does not have is left alone.
            for (std::size_t i = 0; i < world_layers().size(); ++i)
                if (world_layers()[i].key.starts_with("bam_high_")) world.world.supported[i] = false;
            for (auto& choice : world.world.choices) choice = "default";
            log.calls = 0;
            activate(tod, world, record, "time-of-day", {});
            check(log.calls == 7 && log.command == "world bam_tod_1_morning on", "Without the tier, the map's own seven alone");
            world.world.controlled_by_host = true;
            log.calls = 0;
            activate(tod, world, record, "time-of-day", {});
            check(log.calls == 0 && !time_of_day_available(world, record), "A host-forced lobby cannot change time of day");
        }
        {
            overlay::Model maps;
            maps.levels = {{std::string(root_asset), "Root"}, {"levels/Game/BAM_LevelRoot/BAM_LevelRoot"},
                {"levels/Game/DingoLevel_Splash/DingoLevel_Splash"}, {"Levels/Custom/Bedroom", "Bedroom"}};
            maps.levels.back().custom = true;
            State split;
            const auto shows = [](const Page& page, std::string_view asset) {
                return std::any_of(page.main.begin(), page.main.end(), [&](const auto& row) { return row.argument == asset; });
            };
            const auto world_page = render(split, maps, cb, world_section), custom_page = render(split, maps, cb, custom_section);
            check(shows(world_page, maps.levels[1].asset) && !shows(world_page, "Levels/Custom/Bedroom"), "World lists only official levels");
            check(shows(custom_page, "Levels/Custom/Bedroom") && !shows(custom_page, maps.levels[1].asset), "Custom Maps lists only mod levels");
            check(!shows(world_page, maps.levels[2].asset) && !shows(custom_page, maps.levels[2].asset), "Splash is never listed");
            activate(split, maps, cb, "select-level", maps.levels[2].asset);
            check(split.destination.empty(), "Splash cannot be selected");
        }
        {
            // Lighting tiers as the levels have them, each tier's seven under a layer of its own (the game loads one by its
            // quality setting) and the map's own seven under another: where the choices are applied, what each layer had
            // before ReSkate changed any is read at each look (world_layer_baselines), and a tier's forced time layer is
            // wanted alone (time_of_day_tier_layers).
            WorldLayerCatalog catalog;
            const auto node = [&](const std::string& name, int parent, bool autoload) {
                const auto slot = static_cast<unsigned>(catalog.nodes.size());
                catalog.nodes.push_back({"Levels/Game/BAM_LevelRoot/" + name, WorldMap::bam, parent, autoload});
                std::string key = "bam_" + name;
                for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                catalog.layers.push_back({key, name, "", WorldMap::bam, slot, slot, "Lighting"});
                return static_cast<int>(slot);
            };
            const int global = node("Lighting_Global", -1, true), lit = node("Lighting_Static", global, true);
            std::array<int, 2> tier{}, tier_noon{}, tier_night{};
            for (int t = 0; t < 2; ++t) {
                const std::string name = t ? "Low" : "High";
                tier[t] = node("Lighting_Static_" + name, lit, false);
                for (const auto* time : time_of_day_keys) {
                    const int at = node(name + "_TOD_" + time, tier[t], false);
                    if (std::string_view(time) == "2_noon") tier_noon[t] = at;
                    if (std::string_view(time) == "5_night") tier_night[t] = at;
                }
            }
            const int start = node("StartPoint_Sublevels", -1, false);
            std::vector<int> own;
            for (const auto* time : time_of_day_keys) own.push_back(node(std::string("TOD_") + time, start, false));
            const int noon = own[1], night = own[4];
            catalog.anchors = {static_cast<unsigned>(global)};
            install_world_layer_catalog(std::move(catalog));
            const auto layers = time_of_day_layers(WorldMap::bam);
            check(layers.front().size() == 3, "the map's own seven and each tier's");
            const auto count = world_layer_nodes().size();
            std::vector<std::optional<bool>> original(count), live(count);
            std::vector<bool> managed(count);
            const auto look = [&] { world_layer_baselines(WorldMap::bam, original, managed, [&](std::size_t slot) { return live[slot]; }); };
            const auto in_use = [&](int t) {
                // (One row per layer here, in the same order.)
                const auto left_out = time_of_day_left_out(layers, [&](std::size_t layer) { return original[layer].value_or(false); });
                return !left_out[static_cast<std::size_t>(tier_noon[t])];
            };
            const auto fresh = [&] {
                original.assign(count, std::nullopt), live.assign(count, std::nullopt), managed.assign(count, false);
                for (const int at : {global, lit, start}) live[static_cast<std::size_t>(at)] = true;
                for (const int at : tier) live[static_cast<std::size_t>(at)] = false;
                for (const int at : own) live[static_cast<std::size_t>(at)] = at == noon;
            };
            // Night saved: the first look comes while the level still loads, before the game asks for its tier.
            fresh();
            look();
            check(!in_use(0) && !in_use(1), "no tier in use before the game asks for one");
            for (const int at : own) managed[static_cast<std::size_t>(at)] = true, live[static_cast<std::size_t>(at)] = at == night;
            // The game asks for the high tier, and its noon, half a second later.
            live[static_cast<std::size_t>(tier[0])] = true;
            for (int at = tier[0] + 1; at < tier[0] + 8; ++at) live[static_cast<std::size_t>(at)] = at == tier_noon[0];
            look();
            check(in_use(0) && !in_use(1), "a tier the game asks for after the first look is in use");
            check(original[static_cast<std::size_t>(noon)] == true && original[static_cast<std::size_t>(night)] == false,
                  "a layer ReSkate holds keeps what the level had");
            // Forced, a tier's time layer is wanted alone: not its tier's layer, nor the ones over that.
            const auto tiers = time_of_day_tier_layers(layers);
            check(tiers[static_cast<std::size_t>(tier_night[0])] && tiers[static_cast<std::size_t>(tier_noon[1])], "each tier's time layers");
            check(!tiers[static_cast<std::size_t>(tier[0])] && !tiers[static_cast<std::size_t>(lit)] && !tiers[static_cast<std::size_t>(night)],
                  "not a tier's own layer, the ones over it, or the map's own times");
            // The game changes to the low tier during play: in use as soon as it asks for it.
            for (int at = tier[0] + 1; at < tier[0] + 8; ++at) managed[static_cast<std::size_t>(at)] = true;
            live[static_cast<std::size_t>(tier[0])] = false, live[static_cast<std::size_t>(tier[1])] = true;
            for (int at = tier[0] + 1; at < tier[0] + 8; ++at) live[static_cast<std::size_t>(at)] = std::nullopt;
            for (int at = tier[1] + 1; at < tier[1] + 8; ++at) live[static_cast<std::size_t>(at)] = at == tier_noon[1];
            look();
            check(in_use(1), "a tier the game changes to is in use");
            // Under a layer the level had on, held by ReSkate (a player's choice for it): still the level's to choose.
            fresh();
            look();
            managed[static_cast<std::size_t>(lit)] = true;
            live[static_cast<std::size_t>(tier[0])] = true;
            for (int at = tier[0] + 1; at < tier[0] + 8; ++at) live[static_cast<std::size_t>(at)] = at == tier_noon[0];
            look();
            check(original[static_cast<std::size_t>(tier[0])] == true && in_use(0), "under a held layer the level had on, a tier asked for later is read");
            // Under a layer ReSkate turned on that the level had off: what loads under it is ReSkate's doing.
            managed[static_cast<std::size_t>(tier[1])] = true;
            live[static_cast<std::size_t>(tier[1])] = true;
            for (int at = tier[1] + 1; at < tier[1] + 8; ++at) live[static_cast<std::size_t>(at)] = false;
            look();
            for (int at = tier[1] + 1; at < tier[1] + 8; ++at) live[static_cast<std::size_t>(at)] = at == tier_noon[1];
            look();
            check(original[static_cast<std::size_t>(tier[1])] == false && !in_use(1), "under a layer ReSkate turned on, the first reading stands");
        }
        std::puts("Native ReSkate control checks passed.");
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
}
