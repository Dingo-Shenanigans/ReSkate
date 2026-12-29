#include "plugin_host.h"
#include <cctype>
#include "plugin_api.h"
#include "plugin_wire.h"
#include "Engine/Core/Console/console_core.h"
#include "Extension/Throwdowns/throwdown_kit.h"
#include <algorithm>
#include <format>
#include <utility>

namespace dingosdk::plugins {
namespace {
std::string lowercase(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return text;
}
}

Host::Host(Environment& environment, Side side, Limits limits, std::string suffix)
    : environment_(environment), side_(side), limits_(limits), suffix_(std::move(suffix)) {}

Host::~Host() { shutdown(); }

Host::Entry* Host::find(std::string_view id) {
    // An owner's id, as the game was given it, names its entry too.
    if (!suffix_.empty() && id.ends_with(suffix_)) id.remove_suffix(suffix_.size());
    const auto found = entries_.find(id);
    return found == entries_.end() ? nullptr : &found->second;
}

void Host::load(Entry& entry) {
    entry.failure.clear();
    entry.plugin.reset();
    const auto& id = entry.candidate.id;
    if (!entry.candidate.refusal.empty()) {
        entry.failure = entry.candidate.refusal;
        environment_.log(LogLevel::warn, std::format("Plugin {} was not loaded: {}", id, entry.failure));
        return;
    }
    Manifest manifest;
    try {
        if (entry.candidate.sources) {
            const auto found = entry.candidate.sources->find(plugin_source_key(manifest_file));
            if (found == entry.candidate.sources->end()) throw std::runtime_error("reskate-plugin.json is missing from the approved source snapshot");
            manifest = parse_manifest(found->second);
        } else {
            std::string error;
            const auto text = read_package_file(entry.candidate.directory / manifest_file, maximum_manifest_bytes, error);
            if (!error.empty()) throw std::runtime_error(std::string(manifest_file) + " " + error);
            manifest = parse_manifest(text);
        }
        // (The files it names, its fonts, are on disk whichever way its manifest was read.)
        if (auto why = check_manifest_files(manifest, entry.candidate.directory); !why.empty()) throw std::runtime_error(why);
    } catch (const std::exception& error) {
        entry.failure = error.what();
        environment_.log(LogLevel::warn, std::format("Plugin {} was not loaded: {}", id, entry.failure));
        return;
    }
    const bool here = manifest.side == Side::both || manifest.side == side_;
    if (!here) {
        entry.failure = std::format("it is a {} plugin", side_name(manifest.side));
        environment_.log(LogLevel::info, std::format("Plugin {} was not loaded here: {}", id, entry.failure));
        return;
    }
    std::string permissions;
    for (const auto& permission : manifest.permissions) permissions += (permissions.empty() ? "" : ", ") + permission;
    Services& services = *this;
    entry.plugin = std::make_unique<Plugin>(id + suffix_, entry.candidate.directory, std::move(manifest), services, limits_, entry.candidate.sources);
    // Its messages go under the name its manifest.json gives it, the same on every player's game
    // whatever its folder is called; the folder's name when it has none.
    std::string channel = id;
    try {
        std::string error;
        const auto text = read_package_file(entry.candidate.directory / "manifest.json", maximum_manifest_bytes, error);
        if (error.empty()) {
            const auto json = Json::parse(text, {maximum_manifest_bytes, 8, 4096});
            if (json.is_object() && json.contains("name") && json.at("name").is_string() && !json.at("name").string().empty())
                channel = json.at("name").string();
        }
    } catch (const std::exception&) {}
    entry.plugin->set_channel(channel);
    if (!entry.plugin->load()) {
        // Startup can own native resources already, even though no tick ran.
        collect(entry);
        return;
    }
    environment_.log(LogLevel::info, std::format("Plugin {} loaded ({}).", id, permissions.empty() ? "no permissions" : permissions));
}

void Host::unload(Entry& entry) {
    if (entry.plugin) {
        entry.plugin->unload();
        entry.plugin.reset();
    }
    release_commands(entry.candidate.id + suffix_);
    environment_.game().release(entry.candidate.id + suffix_);
    throwdowns::kit::release(entry.candidate.id + suffix_);
}

void Host::collect(Entry& entry) {
    if (!entry.plugin || entry.plugin->state() != State::stopped) return;
    entry.failure = entry.plugin->reason();
    entry.plugin->close_if_stopped();
    entry.plugin.reset();
    release_commands(entry.candidate.id + suffix_);
    environment_.game().release(entry.candidate.id + suffix_);
    throwdowns::kit::release(entry.candidate.id + suffix_);
}

void Host::release_commands(std::string_view id) {
    std::erase_if(commands_, [&](const auto& item) { return item.second == id; });
    if (std::erase_if(chat_commands_, [&](const auto& item) { return item.second == id; }) > 0) chat_commands_changed_ = true;
}

void Host::run_chat_commands() {
    if (side_ != Side::client) return; // (a lobby host's server copies share its game: they leave these alone)
    for (const auto& call : environment_.game().take_chat_commands()) {
        const auto owner = chat_commands_.find(call.name);
        if (owner == chat_commands_.end()) continue;
        auto* entry = find(owner->second);
        if (!entry || !entry->plugin) continue;
        entry->plugin->run_chat_command(call.name, call.arguments);
        collect(*entry);
    }
}

void Host::publish_chat_commands() {
    if (side_ != Side::client || !chat_commands_changed_) return;
    chat_commands_changed_ = false;
    std::vector<ChatCommandInfo> list;
    for (const auto& [id, entry] : entries_)
        if (entry.plugin)
            for (auto& info : entry.plugin->chat_commands()) list.push_back(std::move(info));
    environment_.game().set_chat_commands(std::move(list));
}

void Host::set_limits(const Limits& limits) {
    limits_ = limits;
    for (auto& [id, entry] : entries_)
        if (entry.plugin) entry.plugin->set_limits(limits);
}

void Host::apply(const std::vector<Candidate>& found) {
    std::map<std::string, const Candidate*, std::less<>> wanted;
    for (const auto& candidate : found) wanted.emplace(candidate.id, &candidate);
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (wanted.contains(it->first)) {
            ++it;
            continue;
        }
        if (it->second.plugin) environment_.log(LogLevel::info, std::format("Plugin {} unloaded: its mod was switched off or removed.", it->first));
        unload(it->second);
        it = entries_.erase(it);
    }
    for (const auto& [id, candidate] : wanted) {
        auto* entry = find(id);
        if (!entry) {
            entry = &entries_.emplace(id, Entry{*candidate, {}, {}, environment_.approved(*candidate) == false}).first->second;
            if (!entry->held) load(*entry);
            continue;
        }
        // The player's answer is read each time, so turning a plugin on or off applies here too.
        const auto answer = environment_.approved(*candidate);
        const bool held = answer ? !*answer : entry->held;
        if (entry->candidate == *candidate && entry->held == held) continue;
        const bool changed = entry->candidate != *candidate;
        entry->candidate = *candidate;
        entry->held = held;
        unload(*entry);
        if (held) continue;
        if (changed) environment_.log(LogLevel::info, std::format("Plugin {} reloading: its files changed.", id));
        load(*entry);
    }
}

void Host::tick(double dt_ms) {
    const double now = environment_.now_ms();
    const bool save = now >= next_save_;
    if (save) next_save_ = now + 2000;
    follow_session();
    deliver_messages();
    deliver_events();
    deliver_http();
    follow_game();
    run_chat_commands();
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin) continue;
        entry.plugin->tick(dt_ms);
        collect(entry);
        if (save && entry.plugin) entry.plugin->save_storage();
    }
    draw_and_build();
    publish_chat_commands();
}

void Host::follow_session() {
    auto now = environment_.session();
    if (!now.active) now.players.clear();
    std::vector<SessionPlayer> joined, left;
    const auto has = [](const std::vector<SessionPlayer>& list, std::uint64_t id) {
        return std::any_of(list.begin(), list.end(), [&](const auto& p) { return p.id == id; });
    };
    for (const auto& player : now.players)
        if (!has(session_.players, player.id)) joined.push_back(player);
    for (const auto& player : session_.players)
        if (!has(now.players, player.id)) left.push_back(player);
    session_ = std::move(now);
    if (joined.empty() && left.empty()) return;
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin) continue;
        entry.plugin->session_changed(joined, left);
        collect(entry);
    }
}

void Host::deliver_messages() {
    std::uint64_t me = 0;
    for (const auto& player : session_.players)
        if (player.me) me = player.id;
    const bool server = side_ == Side::server;
    for (const auto& received : environment_.take_messages()) {
        const auto message = wire::decode(received.bytes);
        // A server copy hears what is for everyone or for the authority; a client copy, what is
        // for everyone or for it, and the authority's words only from the authority (the session
        // checks who sent those).
        if (!message || (server ? message->to > wire::authority && message->to != me : message->to && message->to != me) ||
            (server && message->authority))
            continue;
        SessionPlayer from{received.from};
        for (const auto& player : session_.players)
            if (player.id == received.from) from = player;
        if (message->authority) {
            from.server = true;
            if (from.name.empty()) from.name = "Server";
        }
        for (auto& [id, entry] : entries_) {
            if (!entry.plugin || entry.plugin->channel() != message->channel) continue;
            entry.plugin->receive(from, message->payload);
            collect(entry);
        }
    }
}

Host::Entry* Host::running(std::string_view name) {
    const auto wanted = lowercase(std::string(name));
    for (auto& [id, entry] : entries_)
        if (entry.plugin && entry.plugin->state() == State::running &&
            (lowercase(id) == wanted || lowercase(entry.plugin->channel_name()) == wanted))
            return &entry;
    return nullptr;
}

std::string Host::call_plugin(std::string_view caller, std::string_view target, std::string_view function, const Json& arguments,
                              Json& result) {
    auto* entry = running(target);
    if (!entry) return std::format("there is no running plugin {}", target);
    if (entry->candidate.id + suffix_ == caller) return "a plugin calls its own functions directly";
    auto error = entry->plugin->call_exposed(std::string(function), arguments, result);
    // (It is closed if that stopped it; the plugin that called carries on.)
    if (entry->plugin->state() == State::stopped) collect(*entry);
    return error;
}

std::string Host::exposed(std::string_view target, std::vector<std::string>& names) {
    auto* entry = running(target);
    if (!entry) return std::format("there is no running plugin {}", target);
    names = entry->plugin->exposed_names();
    return {};
}

bool Host::emit(std::string_view source, std::string_view event, Json data) {
    if (events_.size() >= 1024) return false;
    events_.push_back({std::string(source), std::string(event), std::move(data)});
    return true;
}

void Host::follow_game() {
    auto& game = environment_.game();
    const auto wants = [&](std::string_view permission) {
        return std::any_of(entries_.begin(), entries_.end(),
            [&](const auto& item) { return item.second.plugin && item.second.plugin->has(permission); });
    };
    // (Before any plugin's tick: a plugin's first view then finds the game's hooks in. 2026-12-16, a plugin was stopped
    // for a tick of over a second while they went in at its first view.)
    if (wants("world.view")) game.prepare_world_views();
    const auto each = [&](const auto& tell) {
        for (auto& [id, entry] : entries_) {
            if (!entry.plugin) continue;
            tell(*entry.plugin, id);
            collect(entry);
        }
    };
    if (wants("events.skater")) {
        const auto now = game.physics_state();
        const auto name = [](std::optional<std::uint32_t> s) { return s ? skater_state_name(*s) : "none"; };
        if (std::string_view(name(now)) != name(skater_state_)) {
            const auto previous = name(skater_state_);
            each([&](Plugin& plugin, const std::string&) { plugin.skater_changed(name(now), previous); });
        }
        skater_state_ = now;
        const auto wipeouts = game.wipeouts();
        if (wipeouts_known_ && wipeouts > wipeouts_) {
            const auto slam = game.last_slam();
            each([&](Plugin& plugin, const std::string&) { plugin.bailed(wipeouts, slam); });
        }
        wipeouts_ = wipeouts;
        wipeouts_known_ = true;
        auto news = game.take_skater_news();
        for (const auto& l : news.landings) {
            auto data = Json::object();
            data["down_speed"] = l.down_speed;
            data["speed"] = l.speed;
            data["onto"] = l.rail ? "rail" : "ground";
            each([&](Plugin& plugin, const std::string&) { plugin.game_event("board_landed", "events.skater", data); });
        }
        for (const auto& h : news.hits) {
            auto data = Json::object();
            data["bone"] = h.bone;
            data["impact"] = h.impact;
            data["vehicle"] = h.vehicle;
            data["board"] = h.board;
            each([&](Plugin& plugin, const std::string&) { plugin.game_event("body_hit", "events.skater", data); });
        }
        for (const auto& f : news.falls) {
            auto data = Json::object();
            data["seconds"] = f.seconds;
            data["left"] = f.left;
            data["right"] = f.right;
            auto bones = Json::object();
            for (const auto& b : f.bones) {
                auto bone = Json::object();
                bone["impact"] = b.impact;
                bone["slide"] = b.slide;
                bones[b.name] = std::move(bone);
            }
            data["bones"] = std::move(bones);
            each([&](Plugin& plugin, const std::string&) { plugin.game_event("bail_end", "events.skater", data); });
        }
    }
    // The pause menu, ReSkate's menu and the replay editor coming up and going. A plugin that loads
    // with one already up reads it (menu.state); what was up before anyone listened is not news.
    if (wants("menu")) {
        const auto now = game.menu_state();
        if (menu_state_ && now != *menu_state_) {
            const auto previous = *menu_state_;
            each([&](Plugin& plugin, const std::string&) { plugin.menu_changed(now, previous); });
        }
        menu_state_ = now;
    } else {
        menu_state_.reset();
    }
    const bool geometry = wants("events.physics.geometry");
    if (wants("events.physics"))
        for (const auto& step : game.take_physics_steps()) {
            auto data = Json::object();
            data["at"] = step.at;
            data["seconds"] = step.seconds;
            data["wipeout"] = step.wipeout;
            data["airborne"] = step.airborne;
            if (step.ragdoll) data["ragdoll"] = *step.ragdoll;
            if (step.velocity) data["velocity"] = Json::array({(*step.velocity)[0], (*step.velocity)[1], (*step.velocity)[2]});
            if (step.spin) data["spin"] = *step.spin;
            auto bodies = Json::object();
            for (const auto& b : step.bodies) {
                auto body = Json::object();
                body["impact"] = b.impact;
                body["slide"] = b.slide;
                body["board"] = b.board;
                body["vehicle"] = b.vehicle;
                body["world"] = b.world;
                bodies[b.name] = std::move(body);
            }
            data["bodies"] = std::move(bodies);
            auto detailed = Json::object();
            if (geometry) {
                detailed = data;
                if (step.state) detailed["state"] = *step.state;
                for (const auto& b : step.bodies) {
                    auto& body = detailed["bodies"][b.name];
                    if (b.point) body["point"] = Json::array({(*b.point)[0], (*b.point)[1], (*b.point)[2]});
                    if (b.normal) body["normal"] = Json::array({(*b.normal)[0], (*b.normal)[1], (*b.normal)[2]});
                }
                auto poses = Json::object();
                for (const auto& [name, p] : step.poses) {
                    auto pose = Json::object(), matrix = Json::array();
                    for (const float v : p.transform) matrix.push_back(v);
                    pose["transform"] = std::move(matrix);
                    pose["velocity"] = Json::array({p.velocity[0], p.velocity[1], p.velocity[2]});
                    poses[name] = std::move(pose);
                }
                detailed["poses"] = std::move(poses);
            }
            each([&](Plugin& plugin, const std::string&) {
                plugin.game_event("physics_step", "events.physics", plugin.has("events.physics.geometry") ? detailed : data);
            });
        }
    if (wants("events.skater"))
        for (const auto& launch : game.take_launches()) each([&](Plugin& plugin, const std::string&) { plugin.launched(launch); });
    // The camera height button asking the plugin in its cycle to start or stop its camera.
    for (const auto& news : game.take_camera_cycle())
        each([&](Plugin& plugin, const std::string&) {
            if (plugin.id() == news.plugin) plugin.game_event("camera_cycle", "camera", Json(news.enter ? "enter" : "leave"));
        });
    // Touching (reskate.session.touch): the bodies read once for every plugin that has it on.
    {
        std::optional<std::vector<Body>> list;
        each([&](Plugin& plugin, const std::string&) {
            if (!plugin.touch_reach()) return;
            if (!list) list = game.bodies();
            plugin.touch_tick(*list);
        });
    }
    if (wants("chat.read")) {
        auto lines = game.chat_since(chat_seen_);
        // Lines from before the first plugin listened are not news.
        if (!chat_started_) {
            chat_started_ = true;
            for (const auto& line : lines) chat_seen_ = std::max(chat_seen_, line.sequence);
            lines.clear();
        }
        if (lines.size() > 20) lines.erase(lines.begin(), lines.end() - 20);
        for (const auto& line : lines) {
            chat_seen_ = std::max(chat_seen_, line.sequence);
            each([&](Plugin& plugin, const std::string&) { plugin.chat_line(line); });
        }
    }
    const double now = environment_.now_ms();
    if (wants("music") && now >= next_track_) {
        next_track_ = now + 1000;
        const auto track = game.track();
        // The same song as at the last look: one that is behind where it was then, or further on
        // than it can have played to since, was moved (music_seek: a seek, or the song begun
        // again), and one that started or stopped playing is told so (music_state). A song merely
        // playing on is neither. track_changed is as it was. Behind is a seek only when the player
        // itself says the song is further back than it said before: while a song plays its position
        // is a guess on from what the player said, and a player that stalled (buffering) puts it
        // right, back a moment, without anyone moving the song.
        const auto song = track.available ? track.app + '\n' + track.title + '\n' + track.artist : std::string();
        const bool same_song = track.available && song == track_song_;
        const bool said_back = !track.position_said || !track_said_ || *track.position_said < *track_said_ - 2;
        const bool moved = same_song && track.position && track_position_ &&
                           ((*track.position < *track_position_ - 2 && said_back) ||
                            *track.position > *track_position_ + (now - track_looked_) / 1000 + 2);
        const bool toggled = same_song && track_playing_ != track.playing;
        track_song_ = song;
        track_position_ = track.position;
        track_said_ = track.position_said;
        track_playing_ = track.playing;
        track_looked_ = now;
        if (track.available && track.revision != track_revision_) {
            track_revision_ = track.revision;
            each([&](Plugin& plugin, const std::string&) { plugin.track_changed(track); });
        }
        if (toggled) each([&](Plugin& plugin, const std::string&) { plugin.music_state(track); });
        if (moved) each([&](Plugin& plugin, const std::string&) { plugin.music_seek(track); });
    }
    // The music's beats and onsets (music.listen), as they are heard: looked for only while a plugin
    // listens for them, as looking keeps the music analysis running.
    const auto listening = [&](std::string_view event) {
        return std::any_of(entries_.begin(), entries_.end(), [&](const auto& item) {
            return item.second.plugin && item.second.plugin->has("music.listen") && item.second.plugin->listens(event);
        });
    };
    if (listening("beat") || listening("onset"))
        for (const auto& hit : game.music_hits()) {
            auto data = Json::object();
            data["strength"] = hit.strength;
            if (hit.beat) data["bpm"] = hit.bpm;
            else data["band"] = hit.band == 0 ? "low" : hit.band == 1 ? "mid" : "high";
            each([&](Plugin& plugin, const std::string&) { plugin.game_event(hit.beat ? "beat" : "onset", "music.listen", data); });
        }
    // The same for all of the game's sound (game.listen): looking keeps its capture running.
    const auto hearing = [&](std::string_view event) {
        return std::any_of(entries_.begin(), entries_.end(), [&](const auto& item) {
            return item.second.plugin && item.second.plugin->has("game.listen") && item.second.plugin->listens(event);
        });
    };
    if (hearing("audio_beat") || hearing("audio_onset"))
        for (const auto& hit : game.game_audio_hits()) {
            auto data = Json::object();
            data["strength"] = hit.strength;
            if (hit.beat) data["bpm"] = hit.bpm;
            else data["band"] = hit.band == 0 ? "low" : hit.band == 1 ? "mid" : "high";
            each([&](Plugin& plugin, const std::string&) { plugin.game_event(hit.beat ? "audio_beat" : "audio_onset", "game.listen", data); });
        }
    // The trick feed (tricks.feed): what the trick list wrote, to plugins that read tricks.
    if (wants("events.tricks"))
        if (const auto notes = game.take_trick_notes(); !notes.empty()) {
            auto list = Json::array();
            for (const auto& n : notes) list.push_back(Json{{"entry", std::to_string(n.entry)}, {"kind", std::string(1, n.kind)}, {"text", n.text}});
            auto data = Json::object();
            data["notes"] = std::move(list);
            each([&](Plugin& plugin, const std::string&) { plugin.game_event("trick_notes", "events.tricks", data); });
        }
    if (wants("throwdowns")) {
        each([&](Plugin& plugin, const std::string&) {
            // What the native Throwdowns UI reports of the plugin's modes (throwdown_kit.h), each
            // mode by the plugin's own id.
            const auto prefix = plugin.id() + "/";
            for (auto& e : throwdowns::kit::take(plugin.id())) {
                auto data = Json::object();
                data["action"] = std::move(e.action);
                data["mode"] = e.mode.starts_with(prefix) ? e.mode.substr(prefix.size()) : std::move(e.mode);
                auto args = Json::array();
                for (auto& a : e.args) args.push_back(std::move(a));
                data["args"] = std::move(args);
                plugin.game_event("throwdown_ui", "throwdowns", data);
            }
        });
        const bool active = game.throwdowns().active;
        if (active != throwdown_active_) {
            throwdown_active_ = active;
            each([&](Plugin& plugin, const std::string&) { plugin.throwdown_phase(active ? "started" : "ended"); });
        }
    }
    // Starred items (reskate.menu.favorites). The first look is the baseline: a plugin that starts
    // after the file was read calls favorites() rather than hearing a change that already happened.
    if (wants("menu")) {
        const auto generation = game.favorites_generation();
        if (favorites_known_ && generation != favorites_generation_)
            each([&](Plugin& plugin, const std::string&) { plugin.favorites_changed(); });
        favorites_generation_ = generation;
        favorites_known_ = true;
    }
    // Answers to a server copy's polls (server.poll), and polls that closed unanswered, to the
    // plugin that asked.
    for (const auto& news : game.take_poll_news()) {
        auto data = Json::object();
        data["id"] = static_cast<double>(news.id);
        data["player"] = std::to_string(news.player);
        if (news.answer) {
            data["answer"] = static_cast<double>(news.answer);
            data["text"] = news.text;
        } else data["why"] = news.why;
        each([&](Plugin& plugin, const std::string&) {
            if (plugin.id() == news.plugin) plugin.game_event(news.answer ? "poll_answer" : "poll_closed", "server", data);
        });
    }
    for (const auto& [plugin, action] : game.take_presses())
        if (auto* entry = find(plugin); entry && entry->plugin) {
            entry->plugin->action(action);
            collect(*entry);
        }
}

void Host::deliver_http() {
    for (const auto& response : environment_.take_http_responses()) {
        auto* entry = find(response.plugin);
        if (!entry || !entry->plugin) continue; // unloaded since: its answer goes nowhere
        entry->plugin->http_done(response);
        collect(*entry);
    }
}

void Host::deliver_events() {
    const auto events = std::exchange(events_, {});
    for (const auto& emitted : events) {
        std::string channel = emitted.source;
        if (const auto* source = find(emitted.source); source && source->plugin) channel = source->plugin->channel_name();
        for (auto& [id, entry] : entries_) {
            if (!entry.plugin || id + suffix_ == emitted.source) continue;
            entry.plugin->plugin_event(emitted.source, channel, emitted.event, emitted.data);
            collect(entry);
        }
    }
}

bool Host::send(std::uint32_t channel, std::uint64_t to, std::string_view payload) {
    if (!session_.active) return false;
    if (side_ == Side::server && to == wire::authority) return false; // it is the authority
    return environment_.send_message(wire::encode(channel, to, payload, side_ == Side::server));
}

void Host::draw_and_build() {
    std::vector<plugin_ui::Layer> layers;
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin) continue;
        entry.plugin->draw();
        collect(entry);
        if (entry.plugin) {
            auto shapes = entry.plugin->take_shapes();
            if (!shapes.empty()) layers.push_back({id, std::move(shapes), entry.plugin->font_files()});
        }
    }
    environment_.publish_layers(std::move(layers));
    for (auto& action : environment_.take_actions()) {
        // Esc on a full-screen screen closes it at once; the plugin hears screen_closed.
        if (action.widget == plugin_ui::close_widget) {
            if (auto* entry = find(action.plugin); entry && entry->plugin) {
                entry->plugin->close_screen();
                collect(*entry);
            }
            continue;
        }
        if (actions_.size() < 256) actions_.push_back(std::move(action));
    }
    // Pages and screens are built ten times a second: a plugin's page (and its panels) only while the
    // menu shows it, a screen while its plugin has it open.
    const double now = environment_.now_ms();
    if (now < next_panels_) return;
    next_panels_ = now + 100;
    const bool panels_shown = environment_.panels_shown();
    const auto shown = environment_.shown_page();
    std::vector<plugin_ui::Panel> panels;
    std::vector<plugin_ui::PageEntry> pages;
    std::vector<plugin_ui::TabEntry> tabs;
    const bool evaluate_dynamic = environment_.menu_open();
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin) continue;
        if (auto name = entry.plugin->page_name(); !name.empty()) pages.push_back({id, std::move(name)});
        auto plugin_tabs = entry.plugin->tab_entries(evaluate_dynamic);
        collect(entry);
        if (!entry.plugin) continue;
        for (auto& t : plugin_tabs) tabs.push_back(std::move(t));
    }
    // By name, as the rail lists them, whatever their case.
    std::sort(pages.begin(), pages.end(), [](const auto& a, const auto& b) {
        return std::lexicographical_compare(a.title.begin(), a.title.end(), b.title.begin(), b.title.end(),
                                            [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
    });
    std::stable_sort(tabs.begin(), tabs.end(), [](const auto& a, const auto& b) {
        if (a.target != b.target) return a.target < b.target;
        return a.order < b.order;
    });
    if (pages != pages_) {
        pages_ = pages;
        environment_.publish_pages(std::move(pages));
    }
    if (tabs != tabs_) {
        tabs_ = tabs;
        environment_.publish_tabs(std::move(tabs));
    }
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin) continue;
        std::vector<plugin_ui::Action> mine;
        for (const auto& action : actions_)
            if (action.plugin == id) mine.push_back(action);
        if (auto screen = entry.plugin->build_screen(mine)) panels.push_back(std::move(*screen));
        collect(entry);
        if (!panels_shown || !entry.plugin || (!shown.empty() && shown != id)) continue;
        auto built = entry.plugin->build_panels(mine);
        collect(entry);
        for (auto& panel : built) panels.push_back(std::move(panel));
    }
    actions_.clear();
    environment_.publish_panels(std::move(panels));
}

void Host::set_level(std::string level) {
    if (level == level_) return;
    const auto previous = std::exchange(level_, std::move(level));
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin) continue;
        entry.plugin->level_changed(previous, level_);
        collect(entry);
    }
}

void Host::trick(const TrickNews& news) {
    for (auto& [id, entry] : entries_) {
        if (!entry.plugin || !entry.plugin->has("events.tricks")) continue;
        entry.plugin->trick(news);
        collect(entry);
    }
}

bool Host::wants_tricks() const {
    return std::any_of(entries_.begin(), entries_.end(),
        [](const auto& item) { return item.second.plugin && item.second.plugin->has("events.tricks"); });
}

bool Host::wants_chat() const {
    return std::any_of(entries_.begin(), entries_.end(),
        [](const auto& item) { return item.second.plugin && item.second.plugin->has("chat.read"); });
}

bool Host::run_console(std::string_view text) {
    if (commands_.empty()) return false;
    const auto parsed = parse_console_command(text);
    if (!parsed || parsed.arguments.empty()) return false;
    const auto& words = parsed.arguments;
    // The longest command name the text starts with.
    for (std::size_t count = std::min<std::size_t>(3, words.size()); count > 0; --count) {
        std::string name;
        for (std::size_t i = 0; i < count; ++i) name += (i ? " " : "") + lowercase(words[i]);
        const auto found = commands_.find(name);
        if (found == commands_.end()) continue;
        auto* entry = find(found->second);
        if (!entry || !entry->plugin) return false;
        entry->plugin->run_command(name, {words.begin() + static_cast<std::ptrdiff_t>(count), words.end()});
        collect(*entry);
        return true;
    }
    return false;
}

std::vector<Status> Host::status() const {
    std::vector<Status> result;
    for (const auto& [id, entry] : entries_) {
        Status status{id};
        if (entry.plugin) {
            status.state = "running";
            status.memory = entry.plugin->memory();
            status.tick_ms = entry.plugin->tick_ms();
            status.load_ms = entry.plugin->load_ms();
            status.commands = entry.plugin->commands();
            status.seconds = entry.plugin->seconds();
        } else if (entry.held) {
            status.state = "switched off";
            status.reason = "plugin on " + id + suffix_ + " starts it again";
        } else {
            status.state = entry.failure.starts_with("it is a ") ? "not loaded" : "stopped";
            status.reason = entry.failure;
        }
        result.push_back(std::move(status));
    }
    return result;
}

std::string Host::reload(std::string_view id) {
    auto* entry = find(id);
    if (!entry) return std::format("error: There is no plugin {}.", id);
    if (entry->held) return std::format("error: Plugin {} is switched off: plugin on {} turns it on.", id, id);
    // (Its files are asked about again: what loads is what the player answered for.)
    if (environment_.approved(entry->candidate) == false) {
        entry->held = true;
        unload(*entry);
        return std::format("error: Plugin {} is not turned on: plugin on {} turns it on.", id, id);
    }
    unload(*entry);
    load(*entry);
    return entry->plugin ? std::format("Plugin {} reloaded.", id) : std::format("error: Plugin {} did not start: {}", id, entry->failure);
}

std::string Host::switch_off(std::string_view id) {
    auto* entry = find(id);
    if (!entry) return std::format("error: There is no plugin {}.", id);
    environment_.approve(entry->candidate, false);
    entry->held = true;
    unload(*entry);
    return std::format("Plugin {} switched off until plugin on {}.", std::string(id) + suffix_, std::string(id) + suffix_);
}

std::string Host::switch_on(std::string_view id) {
    auto* entry = find(id);
    if (!entry) return std::format("error: There is no plugin {}.", id);
    if (entry->plugin) return std::format("Plugin {} is running.", id);
    environment_.approve(entry->candidate, true);
    // Where the files still have to be checked, it starts when they have been (apply loads it then).
    if (environment_.approved(entry->candidate) == false) return std::format("Plugin {} is turned on and starts once its files are checked.", id);
    entry->held = false;
    load(*entry);
    return entry->plugin ? std::format("Plugin {} started.", id) : std::format("error: Plugin {} did not start: {}", id, entry->failure);
}

void Host::shutdown() {
    for (auto& [id, entry] : entries_) unload(entry);
    entries_.clear();
}

void Host::log(std::string_view plugin, LogLevel level, std::string_view text) {
    environment_.log(level, std::format("[{}] {}", plugin, text));
}
void Host::console(std::string_view text) { environment_.console(text); }
double Host::now_ms() { return environment_.now_ms(); }
std::string Host::level() { return level_; }
std::filesystem::path Host::storage_file(std::string_view plugin) {
    return environment_.storage_root() / std::filesystem::path(std::string(plugin)) / "storage.json";
}

std::string Host::claim_command(std::string_view plugin, std::string_view name) {
    const auto first = name.substr(0, name.find(' '));
    if (first == "plugin" || first == "help" || environment_.builtin_command(first))
        return std::format("ReSkate has a console command \"{}\": pick another name", first);
    for (const auto& [taken, owner] : commands_) {
        if (owner == plugin) continue;
        const bool overlaps = taken == name || name.starts_with(taken + " ") || taken.starts_with(std::string(name) + " ");
        if (overlaps) return std::format("the plugin {} has the console command \"{}\"", owner, taken);
    }
    commands_.emplace(std::string(name), std::string(plugin));
    return {};
}

std::string Host::claim_chat_command(std::string_view plugin, std::string_view name) {
    // The chat's own commands and a dedicated server's (a session also keeps the ones it lists first).
    static constexpr std::string_view reserved[] = {
        "help", "tp", "p", "party", "ignore", "unignore", "ignored", "w", "whisper", "tell", "msg", "msg-party", "msg-admins", "vote", "votes", "vote-cancel",
        "yes", "no", "y", "n", "poll", "kick", "ban", "unban", "map", "map-pool", "rotation", "tod", "tpall", "tphere",
        "teleport", "announce", "announce-to", "announcements", "role", "roles", "park-mod", "bone-scale"};
    if (std::find(std::begin(reserved), std::end(reserved), name) != std::end(reserved))
        return std::format("the chat has a command \"/{}\": pick another name", name);
    if (const auto taken = chat_commands_.find(name); taken != chat_commands_.end() && taken->second != plugin)
        return std::format("the plugin {} has the chat command \"/{}\"", taken->second, name);
    chat_commands_.insert_or_assign(std::string(name), std::string(plugin));
    chat_commands_changed_ = true;
    return {};
}
}
