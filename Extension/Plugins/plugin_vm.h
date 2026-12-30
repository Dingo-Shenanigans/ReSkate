#pragma once
#include "plugin_manifest.h"
#include "plugin_ui.h"
#include "plugin_usage.h"
#include "plugin_game.h"
#include "Engine/Core/Json/json.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

// One plugin: its own Luau VM, the reskate API registered in it, and the limits that keep it from
// harming the game. Nothing a plugin does reaches the game except through the API, and every
// limit it goes over stops it, not the game.
//
// Not thread safe: a plugin is loaded, ticked and unloaded on one thread (the client tick).
namespace dingosdk::plugins {
enum class LogLevel { info, warn, error };

struct Limits {
    std::size_t memory = 512u << 20;    // the VM's heap (64 MB until 2.1.4, 128 MB until 2.1.5: an editor that holds
                                        // a library's catalogue and the clips it works on in Lua)
    double call_ms = 100;               // one call into the plugin (load, a handler, a command): past it, said
                                        // (50 ms until 2.1.5)...
    double hang_ms = 1000;              // ...and past this, stopped as a hang
    double io_ms = 250;                 // ReSkate's own reading and compiling in one call, kept out of call_ms up to this
    double unload_ms = 20;              // its unload handlers, together
    double tick_ms = 16;                // the average time a tick, over a window of 1 s (6 ms until 2.1.5: a plugin
                                        // with screens of its own drawn in Lua takes more)...
    int over_windows = 5;               // ...over it this many windows in a row stops it
    int errors = 5;                     // more errors than this...
    double error_window_ms = 10'000;    // ...in this long stops it
    int log_lines_per_second = 50;
    std::size_t storage_bytes = 1u << 20;
    std::size_t file_bytes = 16u << 20; // a package file read
    std::size_t source_bytes = 1u << 20; // a source file
    std::size_t handlers = 256;         // per event
    std::size_t timers = 1024;
    std::size_t commands = 64;
    std::size_t chat_commands = 8;      // "/" commands in chat
    int raycasts_per_tick = 64;
    float raycast_metres = 1000;        // the longest ray
    int teleports_per_second = 2;
    int warps_per_second = 10;          // skater.warp (it keeps the skater as it is; a teleport makes it anew)
    int doorway_calls_per_tick = 4;     // world.doorways
    int view_calls_per_tick = 8;        // world.view, both places together
    int parameter_sets_per_tick = 64;   // entities.set_parameter
    int file_calls_per_second = 2000;   // reskate.files and the calls that write files (64 until 2.1.5: a plugin that
                                        // keeps a library of files moves a few hundred in one save)
    // (4000 shapes, 64 KB of text and 32 pictures until 2.1.5: a plugin that draws a whole editor or a
    // shop of its own, every control and cover its own shapes, passed all three.)
    std::size_t shapes = 24000;         // drawn each frame
    std::size_t shape_text_bytes = 512u << 10;
    std::size_t mesh_corners = 200000;  // the corners of a frame's meshes together (d:mesh)
    std::size_t images = 4096; // different pictures a plugin draws
    std::size_t clip_bytes = 256u << 20; // the clips a plugin holds, as poses (40 bytes a joint a frame; 48 MB until
                                         // 2.1.5: an editor holds the clip it edits, its base and a few to compare)
    // Different waves a plugin holds at once, each at most 30 s, and their decoded samples together
    // (48 kHz mono 16-bit, so 30 s is about 2.9 MB). Past either, the wave played longest ago that
    // no sound still plays is let go; only when every one is still playing is a new one refused.
    // 96 waves, most of them a few seconds, stay inside sound_bytes (64 MB until 2.1.4, when a wave was
    // kept at 16 kHz and a third the size). A plugin may play more sounds at once than it holds
    // waves (plugin_sound.cpp), many of them the same wave: 96 different ones all playing at once
    // refuses a 97th.
    std::size_t sounds = 256;           // (32 until 2.1.4, 96 until 2.1.5: a kit of two guns, a vehicle's set and
                                        // the rest passed 96 different waves, and the one put out to make room was
                                        // read from disk again, on the game's own thread, the next time it played)
    std::size_t sound_bytes = 128u << 20;
    std::size_t preloads = 8;           // clips and sounds being read at once (reskate.animation.preload, reskate.audio.preload)
    int toasts = 3;                     // in 5 s
    int sounds_per_second = 10;
    std::size_t message_bytes = 4096 - 14; // a plugin message's payload (plugin_wire.h's header is 14)
    std::size_t message_bytes_per_second = 16u << 10;
    std::size_t panels = 8;
    std::size_t widgets = 64;           // a panel's
    std::size_t page_widgets = 160;     // its page's (one tab of it, as a page builds only the tab shown)
    std::size_t exposed = 64;           // functions a plugin offers others
    std::size_t listeners = 64;         // on_plugin handlers
    std::size_t event_bytes = 64u << 10; // an emitted event's data, as JSON
    std::size_t events_per_tick = 64;   // emitted by one plugin
    // (10 a minute, 4 waiting and a 64 KB body until 2.1.5: a plugin that shows a shop's pictures, or sends
    // what a player made, passed all three.)
    int http_per_minute = 240;
    int http_in_flight = 8;
    std::size_t http_body_bytes = 8u << 20;
    std::size_t http_url_bytes = 2048;
};

// The game, as plugins see it (Environment, plugin_host.h, gives the host these).
using Vec3 = std::array<float, 3>;
// A console command a plugin added, or a subcommand it declared for one (Plugin::commands).
struct CommandInfo {
    std::string name, args, help;
};
struct SkaterState {
    Vec3 position{};
    // Radians about world up, -pi to pi: 0 faces +Z, pi/2 faces +X, and a higher heading is turned
    // to the skater's left (checked in game). Teleports take it the same way.
    float heading{};
    float speed{};        // metres per second over the ground
    float vertical{};     // metres per second, up
    bool airborne{};
    float air_time{};     // seconds into the jump going on
    // The skater root's right axis, and whether it rides switch (Extension/Skater/launches.h), when known.
    std::optional<Vec3> right;
    bool switch_stance{};
};
enum class Teleport { sent, unavailable, forbidden };
// A trick of the local skater, read from the score HUD (Extension/Skater/trick_watch.h).
struct TrickNews {
    enum class Kind { started, landed, broken } kind{Kind::started};
    float points{}, multiplier{}; // landed
    Vec3 started_at{}, landed_at{};
    double ms{};                  // landed: from its start
    std::string reason;           // broken: "slam" or "wipeout"
    std::string name;             // landed: the trick the HUD named last (may be empty)
};
struct ScoreState {
    float line{}, multiplier{};
    bool in_trick{};
    std::string trick, detail; // the HUD's sequence header and descriptor ("Manual", "Kickflip"...)
    bool manual{};             // a manual is going on, as the HUD names it
    float timer{};             // the HUD's line timer: what is left before the multiplier ends
};
// The multiplayer session as plugins see it: who is in it (the local player too).
struct SessionPlayer {
    std::uint64_t id{}; // SteamID64
    std::string name;
    bool me{}, host{};
    bool server{}; // the session's authority: a message from a plugin's server copy
    bool operator==(const SessionPlayer&) const = default;
};
struct SessionState {
    bool active{}, dedicated{};
    std::vector<SessionPlayer> players;
};
// net.http: a request the host makes for a plugin, and what came back.
struct HttpRequest {
    std::uint64_t id{};
    std::string plugin, method, host, path, body, content_type;
    // Its own headers, as the API checked them (name, value), sent as they are.
    std::vector<std::pair<std::string, std::string>> headers;
    // Where the answer's body goes in place of memory (a file of the plugin's own folders, as the game
    // placed it): written beside it as "<file>.part" and moved into place when whole. `resume`: a part
    // left by a request that broke off is gone on with, when the server still has the same file.
    std::filesystem::path to_file;
    bool resume{};
    std::uint64_t most = 1u << 20; // the answer's body, at most
    int timeout_ms = 10000;        // each step of it: connecting, sending, each wait for more
    // Redirects followed (at most 5), each to a host of `domains` only; its own headers are not sent on
    // to another host.
    bool follow{};
    std::vector<std::string> domains;
    // The body from a file of the plugin's own folders instead (as the game placed it): `body_length`
    // bytes from `body_offset`, read where the request is made. `content_md5`: with its Content-MD5.
    std::filesystem::path body_file;
    std::uint64_t body_offset{}, body_length{};
    bool content_md5{};
};
struct HttpResponse {
    std::uint64_t id{};
    std::string plugin;
    int status{};          // 0 when it failed
    std::string body, error;
    std::vector<std::pair<std::string, std::string>> headers; // the answer's, names in lower case
};
// How far a request's answer has come (reskate.http.progress): bytes so far, and in all when the
// server said (0: not known).
struct HttpProgress {
    std::uint64_t received{}, total{};
};
// A mod in the Mods folder: its folder, the name it gives itself, whether it is on, and the author
// and version its manifest declares (empty when it names none).
struct ModInfo {
    std::string folder, title;
    bool on{};
    std::string author, version;
};

// What a plugin's VM can reach outside itself. The host implements it.
class Services {
public:
    virtual ~Services() = default;
    virtual void log(std::string_view plugin, LogLevel level, std::string_view text) = 0;
    virtual void console(std::string_view text) = 0;
    virtual double now_ms() = 0;           // a steady clock, for reskate.time and the windows
    virtual std::string level() = 0;       // the level being played, or empty
    virtual std::filesystem::path storage_file(std::string_view plugin) = 0;
    // Empty when the plugin may have the console command; otherwise why not.
    virtual std::string claim_command(std::string_view plugin, std::string_view name) = 0;
    // Empty when the plugin may have the chat's "/name"; otherwise why not.
    virtual std::string claim_chat_command(std::string_view plugin, std::string_view name) = 0;
    // The local skater, or empty without one (the menu, a load).
    virtual std::optional<SkaterState> skater() = 0;
    // `plugin`: whose call it is (a throwdown match of its own may let it through, kit::allows_teleports).
    // An empty on_board leaves the native spawn preference unchanged. An explicit value sets it
    // at dispatch; native code may retain it for later teleports rather than automatically restoring it.
    virtual Teleport teleport(std::string_view plugin, const Vec3& position, float heading, std::optional<bool> on_board = std::nullopt) = 0;
    // Where the line first meets the world's collision, or empty when it is clear (or not loaded).
    virtual std::optional<Vec3> raycast(const Vec3& from, const Vec3& to) = 0;
    // The score HUD now, or empty without one.
    virtual std::optional<ScoreState> score() = 0;
    virtual void toast(std::string_view plugin, LogLevel level, std::string_view text) = 0;
    // One of the game's menu sounds by name; false for a name there is none of.
    virtual bool ui_sound(std::string_view name) = 0;
    virtual std::vector<ModInfo> mods() = 0;
    virtual const SessionState& session() = 0;
    // A plugin message to the same plugin on other players' games (to 0: everyone). False without a session.
    virtual bool send(std::uint32_t channel, std::uint64_t to, std::string_view payload) = 0;
    // A world position on screen (x, y in pixels, z its depth in front of the camera), or empty behind it.
    virtual std::optional<Vec3> world_to_screen(const Vec3& position) = 0;
    virtual std::array<float, 2> display() = 0;
    // Libraries and events between plugins: another running plugin's exposed function called with
    // plain data (empty, and the result set, when it worked; else why not), the names it exposes,
    // and an event for every plugin that listens (delivered at the next tick).
    virtual std::string call_plugin(std::string_view caller, std::string_view target, std::string_view function,
                                    const Json& arguments, Json& result) = 0;
    virtual std::string exposed(std::string_view target, std::vector<std::string>& names) = 0;
    virtual bool emit(std::string_view source, std::string_view event, Json data) = 0;
    // net.http: false when it cannot be sent now (the answer comes as Plugin::http_done).
    virtual bool http(HttpRequest request) = 0;
    // How far a request of this plugin's has come; nothing once it is answered. And giving one up: its
    // answer then says so.
    virtual std::optional<HttpProgress> http_progress(std::string_view /*plugin*/, std::uint64_t /*id*/) { return std::nullopt; }
    virtual void http_cancel(std::string_view /*plugin*/, std::uint64_t /*id*/) {}
    // The number of the plugin's next web request: new across its reloads, so the answer to a request
    // an earlier copy of it made never reaches the next copy as one of its own.
    std::uint64_t next_http_id(std::string_view plugin) {
        auto found = http_ids_.find(plugin);
        if (found == http_ids_.end()) found = http_ids_.emplace(std::string(plugin), 0).first;
        return ++found->second;
    }
    // The wider set's game (plugin_game.h).
    virtual Game& game() = 0;
    // Whether this is the session's authority: plugins' server copies, on the lobby's host or the
    // dedicated server.
    virtual bool authority() = 0;

private:
    std::map<std::string, std::uint64_t, std::less<>> http_ids_;
};

enum class State { loading, running, stopped };

class Plugin {
    friend struct ObjectPhysicsApi;
public:
    // `directory` is the mod folder; `id` its folder name.
    Plugin(std::string id, std::filesystem::path directory, Manifest manifest, Services& services, Limits limits,
           std::shared_ptr<const PluginSources> sources = {});
    ~Plugin();
    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    // Creates the VM, runs the entry (or `entry` in its place, for the test runner), then the load
    // handlers. False when it stopped; reason() says why.
    bool load(std::string entry = {});
    // The unload handlers (while it runs), its storage saved, the VM closed. Safe to call twice.
    void unload();
    // Stops it at the next safe point: the VM is closed by close_if_stopped().
    void stop(std::string reason);
    void close_if_stopped();

    void tick(double dt_ms);
    void level_changed(const std::string& previous, const std::string& current);
    // trick_started, trick_landed or line_broken, to a plugin with events.tricks.
    void trick(const TrickNews& news);
    // Its draw handlers (overlay): what they drew is taken after.
    void draw();
    std::vector<plugin_ui::Shape> take_shapes() { return std::exchange(shapes_, {}); }
    // Its page and its menu panels, built with what the player did in them since the last build.
    std::vector<plugin_ui::Panel> build_panels(const std::vector<plugin_ui::Action>& actions);
    // Its name in the menu's PLUGINS section: its page's title, its id when it only has panels, or
    // empty for none.
    std::string page_name() const;
    // Its currently visible plugin-owned tabs (reskate.menu.tab).
    std::vector<plugin_ui::TabEntry> tab_entries(bool evaluate_dynamic = true);
    // session.read: players who came and went.
    void session_changed(const std::vector<SessionPlayer>& joined, const std::vector<SessionPlayer>& left);
    // net.session: a message from the same plugin on another player's game.
    void receive(const SessionPlayer& from, const std::string& payload);
    // The name its messages go under: the same plugin on every game has it (its manifest.json name).
    void set_channel(std::string channel);
    const std::string& channel_name() const noexcept { return channel_; }
    // Libraries: one of its exposed functions, called by another plugin. Empty when it worked.
    std::string call_exposed(const std::string& function, const Json& arguments, Json& result);
    std::vector<std::string> exposed_names() const;
    // In a call now: it cannot be called into until that returns.
    bool busy() const noexcept { return calls_ > 0; }
    // An event another plugin emitted, to its on_plugin handlers for that plugin and event.
    void plugin_event(const std::string& source, const std::string& source_channel, const std::string& event, const Json& data);
    // net.http: the answer to one of its requests, to the function it gave.
    void http_done(const HttpResponse& response);
    // The wider set's events, each to a plugin with its permission and a handler for it.
    void skater_changed(const char* state, const char* previous);
    // menu: the pause menu, ReSkate's menu or the replay editor came up or went (menu_changed).
    void menu_changed(const Game::MenuState& state, const Game::MenuState& previous);
    void bailed(std::uint64_t wipeouts, std::optional<SlamNews> slam);
    void launched(const LaunchNews& launch);
    // A game event with plain data (board_landed, body_hit, bail_end), to a plugin with `permission`.
    void game_event(std::string_view event, std::string_view permission, const Json& data);
    void chat_line(const ChatLine& line);
    // session.skaters: touching (reskate.session.touch). How near counts as touching while it is on,
    // and the players its skater touches now; touch_tick fires "touch" as one comes within reach and
    // "touch_end" once the two are 10 cm further apart than that (or the player is gone).
    struct Contact {
        std::uint8_t part{}, their_part{};
        float gap{};
        Vec3 at{};
    };
    std::optional<float> touch_reach() const noexcept { return touch_reach_; }
    void touch_tick(const std::vector<Body>& bodies);
    void track_changed(const Track& track);
    // music: the same song started or stopped playing (music_state), or was moved (music_seek).
    void music_state(const Track& track);
    void music_seek(const Track& track);
    void throwdown_phase(const char* phase);
    void action(const std::string& name);
    // menu: the player's starred items changed (reskate.menu.favorites). No arguments.
    void favorites_changed();
    // ui.screen: the screen it has open, built; and closed (by Esc), which it hears.
    std::optional<plugin_ui::Panel> build_screen(const std::vector<plugin_ui::Action>& actions);
    void close_screen();
    std::uint32_t channel() const noexcept { return channel_hash_; }
    // A console command it registered: the words after the command's name.
    void run_command(const std::string& name, const std::vector<std::string>& arguments);
    // A chat "/" command it registered: the rest of the line the player typed.
    void run_chat_command(const std::string& name, const std::string& arguments);
    // Its chat "/" commands: the name, its arguments as help shows them, and its help.
    std::vector<ChatCommandInfo> chat_commands() const;
    void save_storage();

    const std::string& id() const noexcept { return id_; }
    // This VM's instance, new at each load: what owns its native bodies, never its plugin name.
    std::uint64_t instance() const noexcept { return instance_; }
    const std::filesystem::path& directory() const noexcept { return directory_; }
    const Manifest& manifest() const noexcept { return manifest_; }
    State state() const noexcept { return state_; }
    const std::string& reason() const noexcept { return reason_; }
    std::size_t memory() const noexcept { return memory_; }
    std::string level() const { return services_.level(); } // the level being played, or empty
    void collect_when_nearly_full();
    double tick_ms() const noexcept { return last_window_ms_; }
    // Its limits from now on (the player's own choice of how strict: Host::set_limits).
    void set_limits(const Limits& limits) noexcept { limits_ = limits; }
    double load_ms() const noexcept { return load_ms_; } // its entry and load handlers, kept out of its ticks
    // Each of its last windows (a second each), oldest first: the profiler's graphs.
    const std::vector<plugin_usage::Second>& seconds() const noexcept { return seconds_; }
    // Its console commands, and the subcommands each declared ("prop random", run by "prop"'s
    // function): the name, its arguments as help shows them, and its help.
    std::vector<CommandInfo> commands() const;
    bool has(std::string_view permission) const { return manifest_.permissions.contains(permission); }
    // Whether it has a handler for `event` (reskate.on).
    bool listens(std::string_view event) const { return handlers_.contains(event); }
    // Its own fonts (the manifest's "fonts"). The number a text's style carries for the one at `path`
    // in the package (plugin_ui::own_fonts on), or 0 for a path the manifest does not list.
    int font_number(std::string_view path) const noexcept;
    // That font's metrics, asked of the game the first time a text names it. None for a font that
    // cannot be read, which is said once: its texts are then set in "body".
    const plugin_ui::detail::FontMetrics* font_metrics(int number);
    // Where the fonts are on disk, for what draws its shapes (plugin_ui::Layer::fonts); none without any.
    const std::shared_ptr<const std::vector<std::string>>& font_files() const noexcept { return font_files_; }
    // Over a limit or stopped: the API refuses every call until the VM is closed.
    bool halted() const noexcept { return halt_ != Halt::none || memory_exceeded_; }

private:
    friend struct Api;
    friend struct ApiFunctions;
    friend struct UiApi;
    friend struct MoreApi;
    friend struct WorldApi;
    friend struct VehiclesApi;
    friend struct KitApi;
    friend struct CaptureApi;
    friend struct ValuesApi;
    friend struct PhysicsApi;
    friend struct EffectsApi;
    friend struct ViewmodelApi;
    friend struct InputLeaseApi;
    friend struct FilesApi;
    friend struct SystemApi;
    friend struct PictureApi;
    friend struct ReplayApi;
    friend Game& game_of(Plugin& plugin); // plugin_api.h
    friend bool is_authority(Plugin& plugin); // plugin_api.h
    std::uint64_t instance_{};
    struct Subcommand { std::string name, args, help; };
    struct Command { std::string help; int function{}; std::vector<Subcommand> subcommands; };
    struct Timer { double due{}, every{}; int function{}; };
    using Clock = std::chrono::steady_clock;
    enum class Halt { none, time, memory, stopped };

    // ReSkate's own work for a call (reading a package file, decoding a clip or a sound, compiling
    // a module): the call's deadline moves on by the time it took, up to limits_.io_ms a call. A
    // slow disk, or a game still starting, no longer stops a plugin for what ReSkate did, and a
    // plugin that reads in a loop is still stopped once the allowance is spent.
    struct Untimed {
        Plugin& plugin;
        Clock::time_point start = Clock::now();
        explicit Untimed(Plugin& of) : plugin(of) {}
        Untimed(const Untimed&) = delete;
        Untimed& operator=(const Untimed&) = delete;
        ~Untimed() { plugin.untime(Clock::now() - start); }
    };
    void untime(Clock::duration took);
    // A library's function this plugin called (require_plugin): the call's deadline moves on by the time it took, up to
    // limits_.hang_ms a call. That is the longest one library call may run, so a library that hangs is stopped and not its
    // caller, while a plugin that calls a library in a loop is still stopped.
    struct InLibrary {
        Plugin& plugin;
        Clock::time_point start = Clock::now();
        explicit InLibrary(Plugin& of) : plugin(of) {}
        InLibrary(const InLibrary&) = delete;
        InLibrary& operator=(const InLibrary&) = delete;
        ~InLibrary() { plugin.library_ran(Clock::now() - start); }
    };
    void library_ran(Clock::duration took);

    static void* allocate(void* ud, void* ptr, std::size_t old_size, std::size_t new_size);
    static void interrupt(lua_State* L, int gc);
    // Calls the function under the `count` arguments on top of the main stack; false (and the
    // error reported) when it raised one. Stops the plugin past its limits.
    // With `results`, those are left on the main stack when it returns true.
    // A call past limit_ms is said, with where the script was, and goes on; one past
    // limits_.hang_ms is stopped. With `strict` (unload's share of its time) limit_ms stops it.
    bool call(int count, std::string_view what, double limit_ms, int results = 0, bool strict = false);
    void report(std::string_view what, std::string_view message);
    // reskate.log and console.print: at most limits_.log_lines_per_second lines between them.
    bool count_line();
    void log(LogLevel level, std::string_view text);
    void print(std::string_view text);
    // The compiled chunk of a source file on the main stack, or false and the error on it.
    bool load_chunk(lua_State* L, const std::string& relative, const std::filesystem::path& file);
    void fire(std::string_view event, const std::vector<std::string>& arguments);
    // Each handler of `event` with what `push` puts on the stack (it returns how many values).
    void fire_with(std::string_view event, const std::function<int(lua_State*)>& push);
    void close();

    std::string id_;
    std::filesystem::path directory_;
    std::string code_root_; // the entry's folder in the package: where require looks
    std::shared_ptr<const PluginSources> sources_; // absent only for direct test/legacy candidates
    Manifest manifest_;
    Services& services_;
    Limits limits_;
    lua_State* L_{};
    int script_thread_{}, modules_{};
    State state_{State::loading};
    std::string reason_;

    std::size_t memory_{};
    Halt halt_{Halt::none};
    bool memory_exceeded_{};
    std::size_t collected_floor_{}; // what the VM still held after its garbage was last collected whole (collect_when_nearly_full)
    Clock::time_point deadline_{};  // past it, the call is stopped
    Clock::time_point slow_after_{}; // past it, the call is said (Plugin::call)
    std::optional<std::string> slow_at_; // where the script was when it passed slow_after_
    double slow_told_{-1e9};          // a slow call is said at most every 10 s
    Clock::duration untimed_{}; // of limits_.io_ms, used by this call
    Clock::duration library_left_{}; // of limits_.hang_ms, what the libraries this call calls may still move its deadline by
    bool timed_{};
    unsigned interrupts_{};
    double spent_ms_{};

    bool window_started_{};
    double window_start_{};
    double window_spent_{}, window_longest_{};
    int window_ticks_{}, over_windows_{};
    double last_window_ms_{}, load_ms_{};
    std::vector<plugin_usage::Second> seconds_;
    std::vector<double> errors_;
    double log_second_{};
    int log_lines_{};
    std::map<std::uint64_t, bool> effect_handles_; // bool: decal
    void prune_effects();
    int effect_calls_{};
    int raycasts_{};                    // since the last tick
    body_query::Budget native_casts_{}; // world.probe's and probe_batch's native casts, failed ones included
    unsigned body_prepares_{};          // explicit native body preparation calls since the last tick
    unsigned input_lease_requests_{}, input_lease_calls_{};
    bool input_lease_used_{}; // release a touched passive source before other VM cleanup
    unsigned body_reuses_{};            // creates that asked to reuse a parked native body since the last tick
    unsigned body_copies_{};            // collision copies asked for since the last tick
    unsigned copy_moves_{};             // collision copy moves since the last tick (at most as many as there are copies, of any of them)
    int doorway_calls_{}, view_calls_{}, parameter_sets_{}; // since the last tick (limits_)
    std::optional<float> touch_reach_;
    std::map<std::uint64_t, Contact> contacts_;
    double teleport_second_{};
    int teleports_{};
    double warp_second_{};
    int warps_{};
    std::vector<plugin_ui::Shape> shapes_;
    std::size_t shape_text_{};
    std::uint32_t marks_{}; // d:mark's numbers this frame, from 1
    std::size_t mesh_corners_{}; // d:mesh's corners this frame
    bool drawing_{};
    double shapes_warned_at_{-1e9}; // the drawing limit is said at most every 10 s
    std::map<std::string, std::string, std::less<>> image_files_; // a picture's path in the package, and its file
    // A data folder's picture ("data:<path>"): its name for the overlay (its file and a stamp, so one
    // written again is drawn again), and when the file was last looked at.
    struct DataImage {
        std::string name;
        double checked{-1e9};
    };
    std::map<std::string, DataImage, std::less<>> data_images_;
    // Its own fonts, in the manifest's order: each one's metrics once a text has named it.
    struct OwnFont {
        bool asked{};
        std::shared_ptr<const plugin_ui::detail::FontMetrics> metrics;
    };
    std::vector<OwnFont> fonts_;
    std::shared_ptr<const std::vector<std::string>> font_files_;
    // skater.animation: clips by their path in the package, or "rec:<n>" for a recording, and the
    // bytes they hold (at most limits_.clip_bytes).
    std::map<std::string, std::shared_ptr<const anim_studio::Clip>, std::less<>> clips_;
    std::size_t clip_bytes_{};
    int recordings_{};
    // reskate.audio: waves by their path in the package, each with when it was last played (a count
    // of plays, for letting go of the oldest), the bytes they hold (at most limits_.sound_bytes),
    // and how many sounds began this second.
    struct CachedWave {
        std::shared_ptr<const Wave> wave;
        std::uint64_t played{};
    };
    std::map<std::string, CachedWave, std::less<>> waves_;
    // reskate.screen.shader: shader files by their path in the package, as read and checked once (a few at a time).
    struct CachedShader {
        std::shared_ptr<const std::string> bytes;
        screen_shader::Kind kind{};
    };
    std::map<std::string, CachedShader, std::less<>> shader_files_;
    // reskate.world.shader's data_most, as last asked (the room world.shader_data is checked against).
    std::size_t world_data_most_{screen_shader::world_data_most_bytes};
    std::size_t wave_bytes_{};
    std::uint64_t wave_plays_{};
    // reskate.animation.preload and reskate.audio.preload: a package file read and decoded on a
    // thread of its own, which fills in `result` and then sets `done`. A tick hands what it made
    // into clips_ or waves_ and calls back (deliver_preloads, plugin_api_world.cpp).
    struct Preloaded {
        std::atomic<bool> done{};
        std::shared_ptr<const anim_studio::Clip> clip;
        std::shared_ptr<const Wave> wave;
        std::string error;
    };
    struct Preload {
        std::string path;
        bool sound{};
        int callback{}; // a ref, or 0
        std::shared_ptr<Preloaded> result;
    };
    std::vector<Preload> preloads_;
    // reskate.picture.make: the pictures being drawn, each with the job the game fills in and the
    // function a tick calls once it is done (deliver_pictures, plugin_api_picture.cpp); and how many
    // were started this second.
    struct PictureGoing {
        int callback{}; // a ref, or 0
        std::shared_ptr<picture::Job> job;
    };
    std::vector<PictureGoing> pictures_;
    double picture_second_{};
    int picture_starts_{};
    // The fonts its texts named, each by its path in the package: where it is on disk.
    std::map<std::string, std::filesystem::path, std::less<>> picture_fonts_;
    // reskate.files.unzip: the zips being unpacked, each with the job the game fills in and the
    // function a tick calls once it is done (deliver_unzips, plugin_api_files.cpp).
    struct UnzipGoing {
        int callback{}; // a ref, or 0
        std::shared_ptr<zip_file::Job> job;
    };
    std::vector<UnzipGoing> unzips_;
    double wave_second_{};
    int wave_starts_{};
    int draw_table_{}, ui_table_{};
    struct PanelEntry { std::string title; int function{}; int dock{}; float width{}; bool covers{}; int columns{}; };
    struct TabSpec {
        std::string target, title;
        int function{};
        int columns{};
        int order{};
        std::string after;
        bool visible{true};
        int visible_fn{};
        bool last_visible{true};
        bool visibility_evaluated{false};
    };
    std::vector<PanelEntry> panels_;
    std::optional<PanelEntry> page_;        // reskate.menu.page
    std::vector<TabSpec> tabs_;             // reskate.menu.tab
    bool evaluating_tabs_{false};
    bool tab_is_visible(TabSpec& tab, bool evaluate_dynamic);
    plugin_ui::Panel* building_{};          // the panel a build is filling
    std::vector<plugin_ui::Action> pending_; // what the player did, for the build going on
    std::vector<double> toasts_;
    double sound_second_{};
    int sounds_{};
    double message_second_{};
    std::size_t message_bytes_{};
    std::string channel_;
    std::uint32_t channel_hash_{};
    std::map<std::string, int, std::less<>> exposed_;
    struct Listener {
        std::string source, event;
        int function{};
    };
    std::vector<Listener> listeners_;
    int calls_{};
    std::uint64_t emit_tick_{}, tick_number_{}; // the tick events were emitted in; ticks so far
    std::size_t emitted_{};
    std::map<std::uint64_t, int> http_pending_; // request id: its callback
    // net.upload: the last few answers from the plugin's own sites, one of which may name where a
    // file is sent (issued_by); one that has been used is kept until the plugin goes. And the
    // requests that were sent to such an address, whose answers name nothing.
    std::deque<std::pair<std::uint64_t, std::string>> upload_answers_;
    std::map<std::uint64_t, std::pair<std::string, double>> upload_used_; // its answer, when it was first used
    std::set<std::uint64_t> upload_requests_;
    double opened_url_ms_{-1e9}; // ui.open_url: when it last opened one
    bool pressed_{};          // links: the build going on has a press of one of this plugin's buttons in it
    double muted_ms_{-1e9};   // audio.game_mute: when it last changed
    bool muting_{};           // ...and whether it asks for it now
    double control_second_{}, edit_second_{}, environment_second_{}, voice_second_{}, music_second_{};
    int controls_{}, edits_{}, environments_{}, voices_{}, musics_{};
    // What the control calls share a second (noclip, boost, freeze, camera.follow, animation.play,
    // board.toss, the outfit's, capture.start...). It was 4: a plugin that held the skater, played a
    // clip and followed with the camera in one second was refused the fourth thing it did, and a
    // call the game refused had used one up too.
    static constexpr int control_budget = 20;
    double travel_at_{-1e9}, chat_at_{-1e9}, local_chat_second_{}, server_second_{}, host_at_{-1e9}, wipeout_at_{-1e9};
    int local_chats_{}, server_calls_{};
    double files_second_{}, dialog_second_{}, reveal_second_{};
    int file_calls_{}, dialog_calls_{}, reveals_{};
    std::optional<std::pair<Vec3, float>> trainer_point_;
    std::set<std::string, std::less<>> binds_;
    std::vector<PanelEntry> screens_;
    std::string open_screen_;
    std::vector<double> http_sent_;

    std::map<std::string, std::vector<int>, std::less<>> handlers_;
    std::map<int, Timer> timers_;
    int next_timer_{1};
    std::map<std::string, Command, std::less<>> commands_;
    struct ChatCommand { std::string args, help; int function{}; };
    std::map<std::string, ChatCommand, std::less<>> chat_commands_;
    std::set<std::string, std::less<>> loading_modules_;

    Json storage_ = Json::object();
    bool storage_loaded_{}, storage_dirty_{};
};
}
