#include "plugin_runtime.h"
#include "plugin_approval.h"
#include "plugin_discovery.h"
#include "plugin_listing.h"
#include "plugin_server_scope.h"
#include "Engine/Vfs/mod_list.h"
#include "Engine/Vfs/https_download.h"
#include "plugin_host.h"
#include "plugin_camera.h"
#include "plugin_http.h"
#include "plugin_game_runtime.h"
#include "Extension/Music/game_mute.h"
#include "Extension/Objects/placement_physics.h"
#include "plugin_wire.h"
#include "Engine/Vfs/thunderstore_package.h"
#include "Engine/Vfs/initfs.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Engine/Core/Profiling/profiler.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/UI/NativeMenu/native_menu.h"
#include "Extension/UI/NativeMenu/ui_sound.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/Console/commands.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/ReplayKeyframes/replay_editor.h"
#include "Extension/Skater/launches.h"
#include "Extension/Skater/no_bail.h"
#include "Extension/Skater/score_hud.h"
#include "Extension/Skater/trick_watch.h"
#include "Extension/UI/score_line_hud.h"
#include "Extension/Trainer/trainer.h"
#include "Extension/Throwdowns/throwdown_kit.h"
#include <Windows.h>
#include <ShlObj.h>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <mutex>
#include <numbers>
#include <set>
#include <thread>

namespace dingosdk::plugins {
namespace {
std::uintptr_t base{};
// What the player let run (plugin_approval.h), and that it changed: the host reads it again.
Approvals* approvals{};
std::atomic<bool> reapply{};
// The player's limits (plugin_runtime.h LimitChoices): set from the menu on any thread, given to the
// player's host on the client thread.
std::mutex limits_mutex;
LimitChoices limit_choices_now;
std::atomic<bool> limits_changed{};
Limits limits_of(const LimitChoices& c) {
    Limits limits;
    limits.tick_ms = c.stop_slow ? std::clamp(c.tick_ms, 6.0, 50.0) : std::numeric_limits<double>::infinity();
    limits.errors = c.stop_errors ? limits.errors : std::numeric_limits<int>::max();
    limits.memory = static_cast<std::size_t>(std::clamp(c.memory_mb, 128, 1024)) << 20;
    return limits;
}
// id and plugin fingerprint of the files the discovery thread has hashed again since they were answered for.
std::mutex verified_mutex;
std::set<std::string> verified; // under verified_mutex
bool is_verified(const Candidate& candidate) {
    std::lock_guard lock(verified_mutex);
    return verified.contains(candidate.id + "|" + candidate.plugin_fingerprint);
}
void forget_verified(const std::string& id, const std::string& print) {
    std::lock_guard lock(verified_mutex);
    verified.erase(id + "|" + print);
}
// What the discovery thread last found of the Mods folder (reskate.mods).
std::mutex mods_mutex;
std::vector<ModInfo> found_mods; // under mods_mutex
// Plugin messages in and out of the session's throwdown packets: a few at a time. The server
// copies' (on a lobby's host) have their own.
std::mutex messages_mutex;
struct Mailbox {
    std::vector<Environment::Received> inbox;
    std::vector<std::vector<std::uint8_t>> outbox;
};
Mailbox client_mail, server_mail; // under messages_mutex
std::atomic<HANDLE> watch_wake_event{};
void wake_watch() noexcept {
    if (const HANDLE event = watch_wake_event.load(std::memory_order_acquire)) SetEvent(event);
}

// The game for the plugins: a player's copies (client), or the server copies a lobby's host runs,
// which draw nothing and keep their storage apart.
class GameEnvironment final : public Environment {
public:
    GameEnvironment(std::filesystem::path storage, bool server) : storage_(std::move(storage)), server_(server) {}
    void log(LogLevel level, std::string_view text) override {
        logging::write(level == LogLevel::error ? logging::Level::error : level == LogLevel::warn ? logging::Level::warning : logging::Level::info,
            logging::Channel::plugins, text);
    }
    // As the console's own lines are written (console_line): an "error: " line is shown as one.
    void console(std::string_view text) override {
        const bool error = text.starts_with("error: ");
        logging::write(error ? logging::Level::error : logging::Level::info, logging::Channel::command, error ? text.substr(7) : text);
    }
    double now_ms() override {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    std::filesystem::path storage_root() override { return storage_; }
    // On only for files the discovery thread has hashed again since the answer (verified): its cache goes
    // by size and time, and what loads must be what was answered for. The game thread hashes nothing.
    std::optional<bool> approved(const Candidate& candidate) override {
        return candidate.sources && approvals->state(candidate.id, candidate.plugin_fingerprint) == Approval::on && is_verified(candidate);
    }
    void approve(const Candidate& candidate, bool on) override {
        if (!approvals || approvals->read_only()) return;
        approvals->set(candidate.id, candidate.plugin_fingerprint, on);
        if (!on) forget_verified(candidate.id, candidate.plugin_fingerprint);
        wake_watch();
    }
    bool builtin_command(std::string_view word) override {
        const auto& commands = console::game_commands();
        return commands.find(word) || !commands.under(word).empty();
    }
    // The trainer's telemetry of the local skater, published each tick. Its heading is 0 to 360
    // degrees the same way round; plugins get -pi to pi.
    std::optional<SkaterState> skater() override {
        const auto t = trainer::telemetry();
        if (!t.skater) return std::nullopt;
        const float heading = std::remainder(t.heading * std::numbers::pi_v<float> / 180, 2 * std::numbers::pi_v<float>);
        SkaterState state{t.position, heading, t.speed, t.vertical, t.airborne, t.air_time};
        if (const auto facing = launches::facing()) {
            state.right = facing->right;
            state.switch_stance = facing->switch_stance;
        }
        return state;
    }
    // As the console's tp: refused in a session whose host has turned teleporting (and noclip) off.
    Teleport teleport(std::string_view plugin, const Vec3& position, float heading, std::optional<bool> on_board = std::nullopt) override {
        // A throwdown mode's own moves (line-ups, recoveries, returns to the start) are the game's:
        // allowed while that plugin's own match runs and asks for them (the kit's `match.teleports`),
        // never for another plugin's calls.
        if (!session_noclip_allowed()) {
            const auto flag = throwdowns::kit::flag::state();
            const bool mine = flag.owned && flag.mode.size() > plugin.size() && flag.mode.starts_with(plugin) && flag.mode[plugin.size()] == '/';
            if (!throwdowns::kit::allows_teleports(plugin, mine)) return Teleport::forbidden;
        }
        return teleport_local_skater_heading(position, heading, on_board) ? Teleport::sent : Teleport::unavailable;
    }
    std::optional<Vec3> raycast(const Vec3& from, const Vec3& to) override { return local_surface_hit(from, to); }
    std::optional<ScoreState> score() override { return score_now; }
    std::optional<ScoreState> score_now; // read each tick while a plugin wants tricks
    // ReSkate's notices in the top left, titled with the plugin's folder name.
    void toast(std::string_view plugin, LogLevel level, std::string_view text) override {
        overlay::notify(level == LogLevel::error ? overlay::NoticeLevel::error
                        : level == LogLevel::warn ? overlay::NoticeLevel::warning : overlay::NoticeLevel::info,
                        std::string(plugin), std::string(text));
    }
    bool ui_sound(std::string_view name) override {
        using multiplayer::UiSound;
        UiSound sound{};
        if (name == "select") sound = UiSound::select;
        else if (name == "cancel") sound = UiSound::cancel;
        else if (name == "navigate") sound = UiSound::navigate;
        else if (name == "toggle") sound = UiSound::toggle;
        else if (name == "tab") sound = UiSound::tab;
        else if (name == "countdown") sound = UiSound::countdown;
        else if (name == "go") sound = UiSound::go;
        else return false;
        multiplayer::queue_ui_sound(static_cast<std::uint32_t>(sound));
        return true;
    }
    std::vector<ModInfo> mods() override {
        std::lock_guard lock(mods_mutex);
        return found_mods;
    }
    // The session's model is large to copy: read four times a second.
    SessionState session() override {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_session_) return session_;
        next_session_ = now + std::chrono::milliseconds(250);
        const auto m = multiplayer::model();
        session_ = {};
        if (!m.active || !m.connected || !m.local_id || m.echo) return session_;
        session_.active = true;
        session_.dedicated = m.dedicated;
        session_.players.push_back({m.local_id, m.local_name, true, !m.dedicated && m.host_id == m.local_id});
        for (const auto& p : m.roster)
            if (p.connected && p.id && p.id != m.local_id)
                session_.players.push_back({p.id, p.name, false, !m.dedicated && p.id == m.host_id});
        return session_;
    }
    bool send_message(std::vector<std::uint8_t> bytes) override {
        std::lock_guard lock(messages_mutex);
        auto& outbox = mail().outbox;
        if (outbox.size() >= 64) return false;
        outbox.push_back(std::move(bytes));
        return true;
    }
    std::vector<Received> take_messages() override {
        std::lock_guard lock(messages_mutex);
        return std::exchange(mail().inbox, {});
    }
    std::optional<Vec3> world_to_screen(const Vec3& p) override {
        const auto display = plugin_ui::display();
        const auto projector = plugin_camera::projector(display[0], display[1]);
        return projector ? projector->project(p) : std::nullopt;
    }
    std::array<float, 2> display() override { return plugin_ui::display(); }
    void publish_layers(std::vector<plugin_ui::Layer> layers) override {
        if (!server_) plugin_ui::publish_layers(std::move(layers));
    }
    bool panels_shown() override { return !server_ && plugin_ui::panels_shown(); }
    bool menu_open() override { return !server_ && (plugin_ui::panels_shown() || plugin_ui::menu_open() || multiplayer::native_pause_menu_open()); }
    std::string shown_page() override { return plugin_ui::shown_page(); }
    void publish_pages(std::vector<plugin_ui::PageEntry> pages) override {
        if (!server_) plugin_ui::publish_pages(std::move(pages));
    }
    void publish_tabs(std::vector<plugin_ui::TabEntry> tabs) override {
        if (!server_) plugin_ui::publish_tabs(std::move(tabs));
    }
    void publish_panels(std::vector<plugin_ui::Panel> panels) override {
        if (!server_) plugin_ui::publish_panels(std::move(panels));
    }
    std::vector<plugin_ui::Action> take_actions() override { return server_ ? std::vector<plugin_ui::Action>{} : plugin_ui::take_actions(); }
    bool http_request(HttpRequest request) override { return http::start(std::move(request)); }
    std::optional<HttpProgress> http_progress(std::string_view plugin, std::uint64_t id) override { return http::progress(plugin, id); }
    void http_cancel(std::string_view plugin, std::uint64_t id) override { http::cancel(plugin, id); }
    Game& game() override { return real_game(base, storage_); }
    std::vector<HttpResponse> take_http_responses() override { return http::take(); }

private:
    std::chrono::steady_clock::time_point next_session_{};
    SessionState session_;

private:
    Mailbox& mail() { return server_ ? server_mail : client_mail; }
    std::filesystem::path storage_;
    bool server_{};
};

std::filesystem::path data_root;
// The plugins a dedicated server brought here (plugin_server_scope.h), as the discovery thread last
// read them, and what the server this PC is on requires: such a plugin runs only while it is required.
std::mutex scope_mutex;
server_scope::Folders server_only; // under scope_mutex
std::vector<std::string> required; // client thread: multiplayer::required_plugins, read when its serial changes
unsigned required_serial{};
std::filesystem::path mods_root() { return data_root / mods::mods_folder; }
// Of the plugins discovery found, those that run now: all but a server's own that no server here asks
// for. The host unloads what is left out, and loads it again when a server requires it. Client thread.
std::vector<Candidate> to_run(const std::vector<Candidate>& all) {
    server_scope::Folders scoped;
    {
        std::lock_guard lock(scope_mutex);
        scoped = server_only;
    }
    if (scoped.empty()) return all;
    std::vector<ModInfo> mods;
    {
        std::lock_guard lock(mods_mutex);
        mods = found_mods;
    }
    std::vector<Candidate> running;
    for (const auto& candidate : all) {
        const auto mod = std::find_if(mods.begin(), mods.end(), [&](const ModInfo& m) { return m.folder == candidate.id; });
        if (server_scope::runs(scoped, required, candidate.id, mod != mods.end() ? std::string_view(mod->title) : std::string_view{},
                               mod != mods.end() ? std::string_view(mod->author) : std::string_view{}))
            running.push_back(candidate);
    }
    return running;
}
// Left to the process's end on purpose: unloading plugins from a static destructor would run
// their scripts while the game shuts down.
GameEnvironment* environment{};
Host* host{};
// Plugins' server copies, while this game hosts a lobby: the session's authority.
GameEnvironment* server_environment{};
Host* server_host{};
bool serving{};
std::uint64_t local_player{};
std::mutex found_mutex;
std::vector<Candidate> found;      // under found_mutex
std::uint64_t found_generation{};  // under found_mutex
std::uint64_t applied_generation{};
struct ReloadRequest {
    std::string id, mod_fingerprint, plugin_fingerprint;
    bool server{};
};
std::mutex reload_mutex;
std::map<std::string, ReloadRequest, std::less<>> reload_requests; // awaiting a fresh discovery snapshot
std::map<std::string, ReloadRequest, std::less<>> reload_ready; // safe to reload on the client thread
std::string reload_key(std::string_view id, bool server) { return std::string(server ? "server|" : "client|") + std::string(id); }
// A change to the plugins waits for the game window to have the focus: a plugin being edited in
// another window loads once, when the player comes back to the game, not at every save. The first
// set loads at once, focused or not.
bool held_logged{};
bool game_focused() {
    DWORD process{};
    const auto window = GetForegroundWindow();
    return window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId();
}
std::chrono::steady_clock::time_point last_tick{};
// The local skater's tricks (Extension/Skater/trick_watch.h), and where and when the one going on began.
tricks::TrickWatch trick_watch;
Vec3 started_at{};
std::chrono::steady_clock::time_point started_time{};
std::string watched_level;
std::string last_trick_name; // the score HUD's last sequence header

// The score HUD (this tick's reading) into the trick watch, and what it saw to the plugins. Client thread.
void read_tricks(const std::optional<tricks::ScoreHud>& hud) {
    if (!hud) {
        environment->score_now.reset();
        return;
    }
    const auto skater = trainer::telemetry();
    tricks::TrickSignals signals;
    signals.action = hud->action;
    signals.line_score = hud->line_score;
    signals.multiplier = hud->multiplier;
    signals.slam = hud->slam;
    // A fall: a wipeout (physics states 300-399, often for a single tick, so its count too), a ragdoll,
    // or a runout (a failed landing on foot, which never leaves 504). Stepping off is none of them.
    const auto watch = watched_physics_state();
    static std::uint64_t falls = watch.wipeouts + watch.runouts;
    // The counts go on while no plugin wants tricks (this is not called then): after a gap, what
    // they counted meanwhile is not a fall now.
    static auto read_at = std::chrono::steady_clock::time_point{};
    if (const auto at = std::chrono::steady_clock::now(); at - std::exchange(read_at, at) > std::chrono::milliseconds(500))
        falls = watch.wipeouts + watch.runouts;
    const bool fell = watch.wipeouts + watch.runouts != falls;
    falls = watch.wipeouts + watch.runouts;
    signals.wipeout = (skater.skater && skater.physics_state >= 300 && skater.physics_state < 400) || fell || (watch.valid && watch.ragdoll);
    const auto event = trick_watch.update(signals);
    environment->score_now = ScoreState{hud->line_score, hud->multiplier, trick_watch.in_trick(), hud->header, hud->descriptor,
                                        tricks::names_manual(*hud), hud->line_timer};
    if (!hud->header.empty()) last_trick_name = hud->header;
    const auto now = std::chrono::steady_clock::now();
    TrickNews news;
    switch (event.kind) {
    case tricks::TrickEvent::Kind::none: return;
    case tricks::TrickEvent::Kind::started:
        started_at = skater.position;
        started_time = now;
        news.kind = TrickNews::Kind::started;
        news.started_at = started_at;
        break;
    case tricks::TrickEvent::Kind::landed:
        news.kind = TrickNews::Kind::landed;
        news.points = event.points;
        news.multiplier = event.multiplier;
        news.started_at = started_at;
        news.landed_at = skater.position;
        news.ms = std::chrono::duration<double, std::milli>(now - started_time).count();
        news.name = last_trick_name;
        break;
    case tricks::TrickEvent::Kind::broken:
        news.kind = TrickNews::Kind::broken;
        news.reason = signals.slam ? "slam" : "wipeout";
        break;
    }
    host->trick(news);
}

// A plugin the player can be asked about or has answered for: shown in the menu's PLUGINS page.
struct Row {
    std::string id, title, author, fingerprint;
    std::vector<PermissionGroup> can; // plugin_approval.h's groups
};
std::mutex rows_mutex;
std::vector<Row> rows; // under rows_mutex: the plugins discovery found that may load

// Asks about every plugin that has no answer, when nothing else is being asked: one card, each
// plugin in turn with everything it may do, the answer to one bringing up the next (a card each,
// one after another, was a wait between every two). An answer is kept as it is given, so a card
// that is replaced or never finished leaves only the rest to ask about, the next time this is
// called. Called by the discovery thread, which is not the game's.
void ask_next() {
    if (!approvals || approvals->read_only()) return;
    if (overlay::question_asking() || overlay::message_asking()) return;
    std::vector<Row> waiting;
    {
        std::lock_guard lock(rows_mutex);
        for (const auto& row : rows)
            if (approvals->state(row.id, row.fingerprint) == Approval::asking) waiting.push_back(row);
    }
    if (waiting.empty()) return;
    std::vector<overlay::PluginQuestion> asked;
    for (const auto& row : waiting) {
        overlay::PluginQuestion plugin;
        // A long title is cut to fit the card, not in the middle of a character.
        auto cut = std::min<std::size_t>(row.title.size(), 37);
        while (cut > 0 && cut < row.title.size() && (static_cast<unsigned char>(row.title[cut]) & 0xC0) == 0x80) --cut;
        plugin.title = row.title.size() > 40 ? row.title.substr(0, cut) + "..." : row.title;
        plugin.author = row.author;
        // Everything it may do, under its categories: all of each one's phrases, not a summary.
        for (const auto& group : row.can)
            if (!group.phrases.empty()) plugin.can.push_back({group.category, static_cast<int>(group.risk), group.phrases});
        asked.push_back(std::move(plugin));
    }
    // Keep off is the first answer, and what Esc or B means: only a click or press on Turn on turns one on.
    overlay::ask_plugins(std::move(asked), [waiting = std::move(waiting)](std::size_t place, bool on) {
        if (place >= waiting.size()) return;
        const auto& row = waiting[place];
        approvals->set(row.id, row.fingerprint, on);
        if (!on) forget_verified(row.id, row.fingerprint);
        reapply = true;
        wake_watch();
    });
}

// Thunderstore's answers about the plugins' packages (plugin_listing.h), and the ones the player
// has been told about this run.
Listings* listings{};
std::set<std::string> told_listing;
std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
// Looks packages up on thunderstore.io as discovery asks for them, a few seconds apart: off the
// discovery thread, so a slow or absent connection never holds up finding plugins.
void look_up_listings() {
    for (;;) {
        try {
            for (const auto& package : listings->take_wanted(unix_now())) {
                const auto name = thunderstore_package::parse_name(package);
                if (!name) continue;
                https::Download result;
                const auto answer = https::get_text(thunderstore_package::details_url(*name), 512 * 1024, 15, L"ReSkate", &result, nullptr);
                ListingAnswer got;
                if (answer) got = {ListingAnswer::Kind::listed, *answer};
                else if (result.http_status == 404) got.kind = ListingAnswer::Kind::missing;
                listings->record(package, got, unix_now());
                if (got.kind == ListingAnswer::Kind::failed)
                    logging::log(logging::Level::info, logging::Channel::plugins, "Plugins: {} could not be looked up on Thunderstore (HTTP {}, error {}); trying again in a minute.",
                                 package, result.http_status, result.error);
            }
        } catch (const std::exception& error) {
            logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins: a Thunderstore lookup failed: {}", error.what());
        }
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}

// A plugin's state as `plugin list` and the profiler say it: one nobody has answered for is held too,
// but it is waiting, not switched off. `plugin.id` ends "@server" for a server copy.
std::string shown_state(const Status& plugin, const std::vector<Installed>& answers) {
    const bool waiting = plugin.state == "switched off" && std::any_of(answers.begin(), answers.end(), [&](const Installed& row) {
        return row.approval == Approval::asking && (plugin.id == row.id || plugin.id == row.id + "@server");
    });
    return waiting ? "waiting for approval" : plugin.state;
}

// Every plugin's cost to the profiler, once a second while it shows.
std::chrono::steady_clock::time_point usage_published{};
void publish_usage(std::chrono::steady_clock::time_point now) {
    if (!profiler::shown() || now - usage_published < std::chrono::seconds(1)) return;
    usage_published = now;
    const auto answers = installed();
    plugin_usage::Plugins usage;
    const auto add = [&](const Host& from, std::string_view suffix) {
        const auto& limits = from.limits(); // the player's, or the server's defaults
        for (auto& status : from.status()) {
            status.id += suffix;
            auto state = shown_state(status, answers);
            usage.push_back({std::move(status.id), std::move(state), std::move(status.reason), std::move(status.seconds),
                static_cast<float>(limits.tick_ms), static_cast<float>(limits.memory >> 20), static_cast<float>(status.load_ms)});
        }
    };
    add(*host, "");
    if (serving) add(*server_host, "@server");
    plugin_usage::publish(std::move(usage));
}

void watch() {
    FileChecks checks;
    HANDLE dir_notify = INVALID_HANDLE_VALUE;
    const auto open_dir_notify = [&] {
        if (dir_notify != INVALID_HANDLE_VALUE) return;
        const auto root = mods_root();
        if (root.empty()) return;
        dir_notify = FindFirstChangeNotificationW(
            root.c_str(), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    };
    open_dir_notify();
    for (;;) {
        bool needs_short_poll = dir_notify == INVALID_HANDLE_VALUE;
        try {
            std::vector<ReloadRequest> rechecks;
            {
                std::lock_guard lock(reload_mutex);
                for (const auto& [key, request] : reload_requests) rechecks.push_back(request);
            }
            if (!rechecks.empty()) needs_short_poll = true;
            for (const auto& request : rechecks) checks.forget_plugin(request.id, request.mod_fingerprint);
            std::vector<ModInfo> mods;
            auto plugins = discover(data_root, checks, &mods);
            // Luau code runs only from a package Thunderstore lists as a plugin (plugin_listing.h).
            for (auto& candidate : plugins) {
                if (!candidate.refusal.empty()) continue;
                const auto listed = listings->verdict(candidate.id, unix_now());
                if (listed.runs) continue;
                candidate.refusal = listed.why;
                if (listed.why.starts_with("waiting")) {
                    needs_short_poll = true;
                } else if (told_listing.insert(candidate.id).second) {
                    logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins: {}: {}", candidate.id, listed.why);
                    overlay::notify(overlay::NoticeLevel::warning, "Plugin not run", candidate.id + ": " + listed.why);
                }
            }
            bool verified_new = false;
            for (auto& candidate : plugins) {
                if (!candidate.refusal.empty() || approvals->state(candidate.id, candidate.plugin_fingerprint) != Approval::on || is_verified(candidate)) continue;
                auto fresh = plugin_snapshot(candidate.directory);
                if (fresh.fingerprint == candidate.plugin_fingerprint && fresh.error.empty()) {
                    candidate.sources = fresh.sources;
                    checks.plugins[candidate.id + "|" + candidate.fingerprint] = fresh;
                    std::lock_guard lock(verified_mutex);
                    verified.insert(candidate.id + "|" + fresh.fingerprint);
                    verified_new = true;
                } else {
                    // (The cache was stale: the files are not the ones answered for. The cache is corrected too.)
                    candidate.plugin_fingerprint = fresh.fingerprint;
                    candidate.sources = fresh.sources;
                    if (!fresh.error.empty()) {
                        if (!candidate.refusal.empty()) candidate.refusal += "; ";
                        candidate.refusal += "plugin source snapshot: " + fresh.error;
                    }
                    checks.plugins[candidate.id + "|" + candidate.fingerprint] = std::move(fresh);
                }
            }
            if (!rechecks.empty()) {
                std::lock_guard lock(reload_mutex);
                for (const auto& request : rechecks) {
                    const auto key = reload_key(request.id, request.server);
                    const auto pending = reload_requests.find(key);
                    if (pending == reload_requests.end()) continue;
                    const auto current = std::find_if(plugins.begin(), plugins.end(), [&](const Candidate& candidate) { return candidate.id == request.id; });
                    if (current == plugins.end() || !current->refusal.empty() || current->fingerprint != request.mod_fingerprint ||
                        current->plugin_fingerprint != request.plugin_fingerprint) {
                        reload_requests.erase(pending); // a new candidate takes the ordinary approval and apply path
                        continue;
                    }
                    if (approvals->state(current->id, current->plugin_fingerprint) != Approval::on) {
                        reload_requests.erase(pending);
                        continue;
                    }
                    if (approvals->state(current->id, current->plugin_fingerprint) == Approval::on && is_verified(*current) && current->sources) {
                        reload_ready[key] = request;
                        reload_requests.erase(pending);
                    }
                }
            }
            {
                std::lock_guard lock(mods_mutex);
                found_mods = mods;
            }
            // Which of them are a server's own. A mod that was taken out is forgotten, so the same
            // plugin installed by the player later is theirs.
            if (!mods.empty() && !splitscreen_paths::is_guest_process()) {
                std::vector<std::string> folders;
                for (const auto& mod : mods) folders.push_back(mod.folder);
                server_scope::keep_only(mods_root(), folders);
            }
            {
                auto scoped = server_scope::read(mods_root());
                std::lock_guard lock(scope_mutex);
                if (scoped != server_only) {
                    server_only = std::move(scoped);
                    reapply = true;
                }
            }
            std::lock_guard lock(found_mutex);
            if (plugins != found || !found_generation) {
                std::vector<Row> built;
                for (const auto& candidate : plugins) {
                    const auto manifest = candidate.refusal.empty() && candidate.sources ? read_manifest(*candidate.sources) : std::nullopt;
                    if (!manifest) continue;
                    const auto mod = std::find_if(mods.begin(), mods.end(), [&](const ModInfo& m) { return m.folder == candidate.id; });
                    // A title a player reads: the mod's own, else its package's name; no underscores.
                    auto title = mod != mods.end() && !mod->title.empty() ? mod->title : candidate.id;
                    auto author = mod != mods.end() ? mod->author : std::string{};
                    if (title == candidate.id)
                        if (const auto name = thunderstore_package::parse_name(candidate.id)) {
                            title = name->name;
                            if (author.empty()) author = name->owner;
                        }
                    std::replace(title.begin(), title.end(), '_', ' ');
                    built.push_back({candidate.id, std::move(title), std::move(author), candidate.plugin_fingerprint, permission_groups(*manifest)});
                }
                {
                    std::lock_guard rows_lock(rows_mutex);
                    rows = std::move(built);
                }
                found = std::move(plugins);
                ++found_generation;
            }
            if (verified_new) reapply = true; // (what waited for the check loads now)
        } catch (const std::exception& error) {
            logging::log(logging::Level::warning, logging::Channel::plugins, "Looking for plugins failed: {}", error.what());
        }
        try { ask_next(); } catch (const std::exception&) {}
        open_dir_notify();
        const DWORD wait_ms = needs_short_poll ? 2000u : 30000u;
        std::array<HANDLE, 2> handles{};
        DWORD handle_count{};
        bool has_dir = false;
        if (dir_notify != INVALID_HANDLE_VALUE) {
            handles[handle_count++] = dir_notify;
            has_dir = true;
        }
        if (const HANDLE wake = watch_wake_event.load(std::memory_order_acquire))
            handles[handle_count++] = wake;
        if (handle_count) {
            const DWORD waited = WaitForMultipleObjects(handle_count, handles.data(), FALSE, wait_ms);
            if (has_dir && waited == WAIT_OBJECT_0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                if (!FindNextChangeNotification(dir_notify)) {
                    FindCloseChangeNotification(dir_notify);
                    dir_notify = INVALID_HANDLE_VALUE;
                }
            }
        } else {
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }
}

// Plugins' own storage, under a separate user-data root in a launch with --dev-data-root, where a
// root that cannot be used stops plugins with its reason: the folder beside the game is not
// separate. Otherwise empty, as before, when LocalAppData cannot be found, and storage then goes
// beside the game.
std::filesystem::path host_data_root() {
    if (user_data::development_requested()) return user_data::known_folder_root();
    try { return user_data::known_folder_root(); } catch (...) { return {}; }
}

std::filesystem::path local_storage() {
    auto root = host_data_root();
    if (root.empty()) return {};
    if (const auto slot = splitscreen_paths::current_guest_slot()) {
        return splitscreen_paths::guest_profile_root(root, *slot) / L"Plugins";
    }
    return root / L"Plugins";
}
}

bool start(std::uintptr_t image_base) noexcept {
    try {
        if (host) return true;
        base = image_base;
        plugin_camera::image_base().store(image_base);
        std::array<wchar_t, 32768> path{};
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) return false;
        data_root = std::filesystem::path(std::wstring(path.data(), length)).parent_path();
        auto storage = local_storage();
        if (storage.empty()) storage = data_root / L"ReSkate.Plugins";
        const bool is_guest = splitscreen_paths::is_guest_process();
        if (is_guest) {
            // Guests mirror the host's signed-off plugin approvals read-only with developer mode off.
            const auto root = host_data_root();
            const auto approval_dir = root.empty() ? data_root : root;
            approvals = new Approvals(approval_dir / L"plugin_approvals.json", true);
        } else {
            approvals = new Approvals(storage.parent_path() / L"plugin_approvals.json");
            try { approvals->set_developer(initfs::plugin_developer_mode(data_root)); } catch (const std::exception&) {}
        }
        listings = new Listings(storage.parent_path() / L"plugin_listings.json");
        // (Beside them, in the player's own folder: the game's folder may not be writable.) Puts back the
        // game's sound where an earlier run ended, or crashed, with a plugin's mute on.
        game_mute::start(storage.parent_path() / L"plugin_muted_sounds.txt");
        server_environment = new GameEnvironment(storage / L"server", true);
        environment = new GameEnvironment(std::move(storage), false);
        try {
            const auto kept = initfs::plugin_limits(data_root);
            std::lock_guard lock(limits_mutex);
            limit_choices_now = {kept.stop_slow, kept.tick_ms, kept.stop_errors, kept.memory_mb};
        } catch (const std::exception&) {}
        host = new Host(*environment, Side::client, limits_of(limit_choices()));
        server_host = new Host(*server_environment, Side::server, {}, "@server");
        if (!watch_wake_event.load(std::memory_order_acquire))
            watch_wake_event.store(CreateEventW(nullptr, FALSE, FALSE, nullptr), std::memory_order_release);
        std::thread(watch).detach();
        std::thread(look_up_listings).detach();
        logging::write(logging::Level::info, logging::Channel::plugins, "Plugins: watching Mods for reskate-plugin.json.");
        return true;
    } catch (const std::exception& error) {
        logging::log(logging::Level::error, logging::Channel::plugins, "Plugins could not start: {}", error.what());
        return false;
    }
}

void on_client_tick() noexcept {
    if (!host) return;
    try {
        // Ctrl+Shift+End switches every plugin off, whatever they draw or hold: read from the keys
        // themselves, which no plugin can keep from ReSkate.
        {
            static bool was_down{};
            DWORD pid{};
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            const bool down = pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                              (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState(VK_END) & 0x8000);
            if (down && !was_down) {
                const auto said = switch_off("all");
                logging::log(logging::Level::info, logging::Channel::plugins, "Plugins: Ctrl+Shift+End: {}", said);
                overlay::notify(overlay::NoticeLevel::info, "Plugins off", said);
            }
            was_down = down;
        }
        {
            std::vector<Candidate> latest;
            bool changed = false;
            {
                std::lock_guard lock(found_mutex);
                if (found_generation != applied_generation) {
                    if (applied_generation && !game_focused()) {
                        if (!std::exchange(held_logged, true))
                            logging::write(logging::Level::info, logging::Channel::plugins,
                                           "Plugins: a change waits for the game to have the focus.");
                    } else {
                        latest = found;
                        applied_generation = found_generation;
                        changed = true;
                        held_logged = false;
                    }
                }
            }
            // What the server this PC is on requires: a server's own plugins come on with it and go
            // off when it is left.
            if (const auto serial = multiplayer::required_plugins_serial(); serial != required_serial) {
                required_serial = serial;
                required = multiplayer::required_plugins();
                reapply = true;
            }
            if (changed) {
                latest = to_run(latest);
                host->apply(latest);
            }
            if (limits_changed.exchange(false)) host->set_limits(limits_of(limit_choices()));
            if (reapply.exchange(false)) {
                std::vector<Candidate> now;
                {
                    std::lock_guard lock(found_mutex);
                    now = found;
                }
                now = to_run(now);
                host->apply(now);
                if (serving) server_host->apply(now);
            }
            // The server copies run while this game hosts a lobby (a dedicated server runs its own).
            const auto session = environment->session();
            local_player = 0;
            bool hosting = false;
            for (const auto& player : session.players)
                if (player.me) {
                    local_player = player.id;
                    hosting = session.active && player.host && !session.dedicated;
                }
            if (hosting != serving) {
                serving = hosting;
                if (serving) {
                    std::vector<Candidate> now;
                    {
                        std::lock_guard lock(found_mutex);
                        now = found;
                    }
                    server_host->apply(to_run(now));
                    logging::write(logging::Level::info, logging::Channel::plugins, "Plugins: hosting a lobby, so server copies run here.");
                } else {
                    server_host->apply({});
                    std::lock_guard lock(messages_mutex);
                    server_mail = {};
                }
            } else if (serving && changed) server_host->apply(latest);
        }
        std::vector<ReloadRequest> ready_reloads_now;
        {
            std::lock_guard lock(reload_mutex);
            for (const auto& [key, request] : reload_ready) ready_reloads_now.push_back(request);
            reload_ready.clear();
        }
        for (const auto& request : ready_reloads_now) {
            const auto message = request.server
                ? (serving ? server_host->reload(request.id) : "error: server copies no longer run here.")
                : host->reload(request.id);
            environment->console(message);
        }
        const auto now = std::chrono::steady_clock::now();
        const double dt = last_tick == std::chrono::steady_clock::time_point{} ? 0
            : std::chrono::duration<double, std::milli>(now - last_tick).count();
        last_tick = now;
        // One reading of the score HUD a tick, for the trick watch and for a plugin's score line,
        // which yields to skate.'s own line (score_line_hud.h).
        const bool tricks_wanted = host->wants_tricks();
        if (tricks_wanted || score_line::wanted()) {
            const auto hud = tricks::read_score_hud(base);
            score_line::observe(hud);
            if (tricks_wanted) read_tricks(hud);
            else environment->score_now.reset();
        } else environment->score_now.reset();
        placement_physics::client_tick();
        host->tick(dt);
        if (serving) server_host->tick(dt);
        publish_usage(now);
    } catch (const std::exception& error) {
        logging::log(logging::Level::error, logging::Channel::plugins, "Plugin tick failed: {}", error.what());
    }
}

void set_level(std::string_view level) noexcept {
    if (!host) return;
    try {
        // A new level starts a new line: a trick going on before it scores nothing.
        if (level != watched_level) {
            placement_physics::reset();
            replay_editor::level_changed();
            watched_level = std::string(level);
            trick_watch = tricks::TrickWatch{};
        }
        host->set_level(std::string(level));
    }
    catch (const std::exception& error) {
        logging::log(logging::Level::error, logging::Channel::plugins, "Plugin level change failed: {}", error.what());
    }
}

bool run_console(const std::string& text) noexcept {
    if (!host) return false;
    try { return host->run_console(text) || (serving && server_host->run_console(text)); }
    catch (const std::exception& error) {
        logging::log(logging::Level::error, logging::Channel::plugins, "Plugin command failed: {}", error.what());
        return true;
    }
}

// Another player's plugin message. On a lobby's host the server copies hear what is for them and
// what is for everyone; the authority's words come only from the authority (session.cpp checks).
void receive_message(std::uint64_t sender, const std::vector<std::uint8_t>& bytes, bool to_client) noexcept {
    try {
        std::lock_guard lock(messages_mutex);
        const auto to = wire::to_of(bytes);
        const auto put = [&](Mailbox& mail) {
            if (mail.inbox.size() < 256) mail.inbox.push_back({sender, bytes});
        };
        if (serving) {
            if (wire::from_authority(bytes)) return;
            if (to == wire::authority || to == 0) put(server_mail);
            if (to != wire::authority && to_client) put(client_mail);
        } else if (to != wire::authority && to_client) put(client_mail);
    } catch (...) {}
}

// What goes out to the session. On a lobby's host, what its own copies say to the authority stays
// here, and what the authority says to everyone (or the host) is heard here too.
std::vector<std::vector<std::uint8_t>> take_outgoing() noexcept {
    std::lock_guard lock(messages_mutex);
    auto out = std::exchange(client_mail.outbox, {});
    if (!serving) return out;
    std::vector<std::vector<std::uint8_t>> sent;
    for (auto& bytes : out) {
        const auto to = wire::to_of(bytes);
        if ((to == wire::authority || to == 0) && server_mail.inbox.size() < 256) server_mail.inbox.push_back({local_player, bytes});
        if (to != wire::authority) sent.push_back(std::move(bytes));
    }
    for (auto& bytes : std::exchange(server_mail.outbox, {})) {
        const auto to = wire::to_of(bytes);
        if ((to == 0 || to == local_player) && client_mail.inbox.size() < 256) client_mail.inbox.push_back({local_player, bytes});
        if (to != local_player) sent.push_back(std::move(bytes));
    }
    return sent;
}

std::string describe() {
    if (!host) return "error: Plugins did not start.";
    auto plugins = host->status();
    // While this game hosts a lobby, its server copies too.
    if (serving)
        for (auto status : server_host->status()) {
            status.id += "@server";
            plugins.push_back(std::move(status));
        }
    const auto answers = installed();
    if (plugins.empty() && answers.empty()) return "No plugins. A plugin is a mod in Mods with a reskate-plugin.json.";
    std::string text = developer_mode() ? "Plugin developer mode is on: plugins you approved keep their approval when their files change." : "";
    for (const auto& plugin : plugins) {
        if (!text.empty()) text += '\n';
        text += std::format("{}: {}", plugin.id, shown_state(plugin, answers));
        if (plugin.state == "running")
            text += std::format(", {:.1f} MB, {:.3f} ms a tick, {} command{}", plugin.memory / 1048576.0, plugin.tick_ms,
                plugin.commands.size(), plugin.commands.size() == 1 ? "" : "s");
        else if (!plugin.reason.empty()) text += " (" + plugin.reason + ")";
    }
    // A server's own that no server here asks for is not loaded at all: said, so it is not taken for missing.
    for (const auto& row : answers)
        if (row.server_only && !row.required) {
            if (!text.empty()) text += '\n';
            text += row.id + ": only on servers that require it";
        }
    return text;
}

std::string list_commands() {
    if (!host) return "error: Plugins did not start.";
    std::string text;
    const auto add = [&](const std::vector<Status>& all, std::string_view suffix) {
        for (const auto& plugin : all)
            for (const auto& command : plugin.commands) {
                if (!text.empty()) text += '\n';
                text += std::format("{}{}{} - {} ({}{})", command.name, command.args.empty() ? "" : " ", command.args, command.help, plugin.id,
                                    suffix);
            }
    };
    add(host->status(), "");
    if (serving) add(server_host->status(), "@server"); // run when no player's copy has the command
    return text.empty() ? "No plugin has a console command." : text;
}

std::vector<CommandHint> command_hints() {
    static std::vector<CommandHint> hints;
    static std::uint64_t next{};
    const auto now = GetTickCount64();
    if (now < next) return hints;
    next = now + 500;
    hints.clear();
    if (!host) return hints;
    const auto add = [&](const std::vector<Status>& all, std::string_view suffix) {
        for (const auto& plugin : all)
            for (const auto& command : plugin.commands)
                if (std::none_of(hints.begin(), hints.end(), [&](const auto& hint) { return hint.name == command.name; }))
                    hints.push_back({command.name, command.args, command.help, plugin.id + std::string(suffix)});
    };
    add(host->status(), "");
    if (serving) add(server_host->status(), "@server");
    std::sort(hints.begin(), hints.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return hints;
}

// "<id>@server" names a server copy (on this game while it hosts a lobby); a plain id, the player's copy.
namespace {
template <class Do> std::string either(std::string_view id, Do&& act) {
    if (!host) return "error: Plugins did not start.";
    constexpr std::string_view server_suffix = "@server";
    if (id.ends_with(server_suffix)) {
        if (!serving) return "error: server copies run only while this game hosts a lobby.";
        return act(*server_host, id.substr(0, id.size() - server_suffix.size()));
    }
    return act(*host, id);
}
}
std::string reload(std::string_view id) {
    if (!host) return "error: Plugins did not start.";
    constexpr std::string_view server_suffix = "@server";
    const bool server = id.ends_with(server_suffix);
    if (server && !serving) return "error: server copies run only while this game hosts a lobby.";
    const auto plugin_id = server ? id.substr(0, id.size() - server_suffix.size()) : id;
    auto* target = server ? server_host : host;
    Candidate candidate;
    bool found_candidate = false;
    {
        std::lock_guard lock(found_mutex);
        const auto current = std::find_if(found.begin(), found.end(), [&](const Candidate& item) { return item.id == plugin_id; });
        if (current != found.end()) {
            candidate = *current;
            found_candidate = true;
        }
    }
    const auto statuses = target->status();
    if (!found_candidate || std::none_of(statuses.begin(), statuses.end(), [&](const Status& status) { return status.id == plugin_id; }) ||
        !candidate.refusal.empty() || !candidate.sources || approvals->state(candidate.id, candidate.plugin_fingerprint) != Approval::on ||
        !is_verified(candidate))
        return target->reload(plugin_id);
    const auto key = reload_key(plugin_id, server);
    {
        std::lock_guard lock(reload_mutex);
        if (reload_requests.contains(key) || reload_ready.contains(key))
            return std::format("Plugin {} is already being checked before reload.", plugin_id);
        reload_requests.emplace(key, ReloadRequest{candidate.id, candidate.fingerprint, candidate.plugin_fingerprint, server});
    }
    wake_watch();
    return std::format("Plugin {} will reload after its source files are checked.", plugin_id);
}
std::string switch_off(std::string_view id) {
    // "all": every plugin running on this game, as Ctrl+Shift+End does.
    if (id == "all") {
        if (!host) return "error: Plugins are not running.";
        std::size_t count = 0;
        for (const auto& status : host->status())
            if (status.state == "running") {
                (void)host->switch_off(status.id);
                ++count;
            }
        reapply = true;
        return count ? std::format("{} {} switched off. Turn {} on again in Insert, Plugins, Plugin Manager.", count,
                                   count == 1 ? "plugin" : "plugins", count == 1 ? "it" : "them")
                     : "No plugin is running.";
    }
    auto text = either(id, [](Host& h, std::string_view i) { return h.switch_off(i); });
    reapply = true; // (a server copy follows what the player's copy was set to)
    return text;
}
std::string switch_on(std::string_view id) {
    auto text = either(id, [](Host& h, std::string_view i) { return h.switch_on(i); });
    reapply = true;
    return text;
}
bool developer_mode() { return approvals && approvals->developer(); }

LimitChoices limit_choices() {
    std::lock_guard lock(limits_mutex);
    return limit_choices_now;
}
bool set_limit_choices(const LimitChoices& wanted) noexcept {
    if (splitscreen_paths::is_guest_process() || (approvals && approvals->read_only())) return false;
    LimitChoices choices = wanted;
    choices.tick_ms = std::clamp(choices.tick_ms, 6.0, 50.0);
    choices.memory_mb = std::clamp(choices.memory_mb, 128, 1024);
    try {
        initfs::set_plugin_limits(data_root, {choices.stop_slow, choices.tick_ms, choices.stop_errors, choices.memory_mb});
    } catch (const std::exception&) { return false; }
    {
        std::lock_guard lock(limits_mutex);
        limit_choices_now = choices;
    }
    limits_changed = true;
    return true;
}

bool set_developer_mode(bool on) noexcept {
    if (!approvals || approvals->read_only() || splitscreen_paths::is_guest_process()) return false;
    try { initfs::set_plugin_developer_mode(data_root, on); } catch (const std::exception&) { return false; }
    approvals->set_developer(on);
    wake_watch();
    return true;
}

std::vector<Installed> installed() {
    std::vector<Installed> result;
    if (!approvals) return result;
    server_scope::Folders scoped;
    {
        std::lock_guard lock(scope_mutex);
        scoped = server_only;
    }
    const auto wanted = scoped.empty() ? std::vector<std::string>{} : multiplayer::required_plugins();
    std::vector<ModInfo> mods;
    {
        std::lock_guard lock(mods_mutex);
        mods = found_mods;
    }
    std::lock_guard lock(rows_mutex);
    for (const auto& row : rows) {
        Installed plugin{row.id, row.title, row.author, row.can, approvals->state(row.id, row.fingerprint)};
        const auto mod = std::find_if(mods.begin(), mods.end(), [&](const ModInfo& m) { return m.folder == row.id; });
        const auto title = mod != mods.end() ? std::string_view(mod->title) : std::string_view{};
        const auto author = mod != mods.end() ? std::string_view(mod->author) : std::string_view{};
        plugin.server_only = !server_scope::runs(scoped, {}, row.id, title, author);
        plugin.required = plugin.server_only && server_scope::runs(scoped, wanted, row.id, title, author);
        result.push_back(std::move(plugin));
    }
    // Waiting for an answer first, then the rest by title, on or off, so a row stays put when it is switched.
    std::sort(result.begin(), result.end(), [](const Installed& a, const Installed& b) {
        const bool a_asking = a.approval == Approval::asking, b_asking = b.approval == Approval::asking;
        if (a_asking != b_asking) return a_asking;
        return std::lexicographical_compare(a.title.begin(), a.title.end(), b.title.begin(), b.title.end(),
                                            [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
    });
    return result;
}

std::string fingerprint_of(std::string_view id) {
    std::lock_guard lock(rows_mutex);
    for (const auto& row : rows)
        if (row.id == id) return row.fingerprint;
    return {};
}

void set_enabled(std::string_view id, bool on) {
    if (!approvals || approvals->read_only()) return;
    std::lock_guard lock(rows_mutex);
    for (const auto& row : rows)
        if (row.id == id) {
            approvals->set(row.id, row.fingerprint, on);
            if (!on) forget_verified(row.id, row.fingerprint);
            reapply = true;
            wake_watch();
        }
}

void set_server_only(std::string_view id, bool on) {
    if (!host || (approvals && approvals->read_only()) || splitscreen_paths::is_guest_process()) return;
    if (!server_scope::set(mods_root(), id, on)) {
        logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins: {} could not be saved as {}.", id,
                     on ? "a server's plugin" : "your own plugin");
        return;
    }
    auto scoped = server_scope::read(mods_root());
    std::lock_guard lock(scope_mutex);
    server_only = std::move(scoped);
    reapply = true;
}
}
