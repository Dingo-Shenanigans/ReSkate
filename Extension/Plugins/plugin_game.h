#pragma once
#include "plugin_ui_values.h"
#include "plugin_effects.h"
#include "plugin_wave.h"
#include "Engine/Game/Input/input_lease.h"
#include "Engine/Game/Input/input_lease_capture.h"
#include "plugin_stream_wave.h"
#include "plugin_object_physics.h"
#include "plugin_skater_movement.h"
#include "plugin_picture.h"
#include "plugin_zip_file.h"
#include "plugin_ui.h"
#include "Extension/World/traffic_vehicles.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Game/World/body_query.h"
#include "Engine/Game/World/body_follow.h"
#include "Extension/AnimationStudio/anim_core.h"
#include "Extension/Skater/pose_place.h"
#include "Extension/Throwdowns/throwdown_kit.h"
#include "Extension/UI/score_line.h"
#include "Extension/UI/Overlay/screen_shader_file.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The game behind the wider set of the plugin API (docs: ReSkate Plugin System Design): what plugins
// may read and change of the skater, the world, the session and the rest. Every function has an
// "unavailable" default, so the host runs without a game (the tests give it a fake one) and the
// game side fills in what it can (plugin_game_runtime.cpp). Client thread throughout.
//
// A string a function returns is empty when it worked, and otherwise says why not, for the plugin.
namespace dingosdk::plugins {
using Vec3 = std::array<float, 3>;
inline constexpr char unavailable[] = "unavailable here";
// A plugin's own line in skate.'s score HUD (reskate.hud.score_line; Extension/UI/score_line.h).
using ScoreLine = score_line::Line;

// The game's camera as it is now: where it is, the way it looks, and its vertical field of view.
struct CameraView {
    Vec3 position{}, forward{};
    float fov{};
    Vec3 right{}, up{};
    bool free_camera{}; // the view is Freecam's, verified selected (not just asked for)
    // The plugins' zoom and shift put on that view (camera.zoom, camera.shift; 1 and none: neither, or not put on): the
    // position and field of view above are as drawn, with them, so a plugin can tell its own camera from what is drawn.
    float zoom{1};
    Vec3 shift{}; // metres along the camera's own right, up and back
};
// What a game layer reads of the local skater each tick (reskate.skater.telemetry): the trainer's
// telemetry and its last measured jump, the physics state the skater's selector chose (with No
// Bail's wipeout and runout counts), the Bone Cam's slams and where the body is during a bail.
struct SkaterTelemetry {
    bool skater{}, airborne{};
    Vec3 position{};
    float heading{}; // the trainer's degrees: 0 faces +Z, forward (sin, 0, cos)
    float speed{}, vertical{}, air_time{}, height{}, top_speed{};
    std::uint32_t physics_state{};
    struct Jump {
        std::uint64_t serial{};
        float takeoff_speed{}, takeoff_angle{}, air_time{}, height{}, distance{}, drop{}, landing_speed{};
        float spin{}, spin_rate{}, flip{}, board_turn{};
        std::uint32_t state{};
        Vec3 takeoff{}, landing{};
    } last;
    struct Watch {
        bool valid{}, ragdoll_known{}, ragdoll{};
        std::uint32_t state{}, previous{};
        float previous_seconds{};
        std::uint64_t changes{}, wipeouts{}, runouts{};
    } watch;
    bool teleport_pending{}, slam{}, struck{};
    std::optional<Vec3> body; // the hips, during a bail (Bone Cam)
};
struct TrickNote {
    std::uint64_t entry{};
    char kind{}; // 'n' name, 's' side, 'l' landing, 'b' body spin, 'r' board spin, 'k' stance, 'm' modifier
    std::string text;
};
// Input for a plugin that flies something: the flight keys and mouse look (as Freecam reads them),
// a gamepad's sticks, triggers and buttons (XInput's bits), a joystick or radio's axes and buttons.
struct FlightInput {
    float right{}, up{}, forward{}, look_x{}, look_y{};
    bool boost{};
};
struct PadInput {
    float left_x{}, left_y{}, right_x{}, right_y{}, left_trigger{}, right_trigger{};
    std::uint32_t buttons{};
    bool playstation{};
};
// A joystick or radio's eight axes (X, Y, Z, Rx, Ry, Rz, the two sliders) and 32 buttons.
struct StickInput {
    std::array<float, 8> axes{};
    std::uint32_t buttons{};
    std::string name;
    int device = -1; // its number, as joysticks() lists it
};
// A controller plugged in: its number (for joystick(device)) and name.
struct StickDevice {
    int device{};
    std::string name;
};
// A sound a plugin plays (reskate.audio): its wave, or the motor synth when it has none.
struct SoundStart {
    std::shared_ptr<const StreamWave> stream;
    MusicLoop music_loop;
    bool clear{};
    MusicLoop sample_range; // Decoded short sound, in 48 kHz frames.
    std::shared_ptr<const Wave> wave;
    float volume{1}, pitch{1}, range{40}, throttle{}, speed{};
    bool loop{};
    std::optional<Vec3> position; // empty: at the local skater
    bool listener{};              // at the listener itself: no falling off with distance
};
struct SoundChange {
    std::optional<float> volume, pitch, range, throttle, speed;
    std::optional<std::optional<Vec3>> position;
    std::optional<bool> listener; // set with a position: whether it is "listener"
};
// What the local skater's physics did since the last tick (events.skater).
struct SkaterNews {
    struct Landing {
        float down_speed{}, speed{};
        bool rail{};
    };
    struct Hit {
        std::string bone; // as the game names its body ("Left forearm")
        float impact{};
        bool vehicle{}, board{};
    };
    struct Fall {
        float seconds{}, left{}, right{};
        struct Bone {
            std::string name;
            float impact{}, slide{};
        };
        std::vector<Bone> bones; // those that hit or slid
    };
    std::vector<Landing> landings;
    std::vector<Hit> hits;
    std::vector<Fall> falls;
};
// One physics step of the local skater (events.physics): when (the steady clock, ms, as
// reskate.time.now), how long it simulated, contacts, and available body poses even in the air.
struct PhysicsStep {
    double at{};
    float seconds{};
    bool wipeout{}, airborne{};
    std::optional<bool> ragdoll;
    std::optional<Vec3> velocity;
    std::optional<float> spin;
    struct Body {
        std::string name; // as body_hit names it
        float impact{}, slide{};
        bool board{}, vehicle{}, world{}; // world: anything but the board and vehicles
        std::optional<Vec3> point, normal;
    };
    std::vector<Body> bodies;
    struct Pose { EffectMatrix transform{}; Vec3 velocity{}; };
    std::map<std::string, Pose, std::less<>> poses; // all available local bodies, including airborne ones
    std::optional<std::uint32_t> state;
};
// What a plugin sets of a launch into the air, m/s, each if given: across the direction of travel
// (+ its left), along it, and up. And a launch as it went (Extension/Skater/launches.h).
struct LaunchShape {
    std::optional<float> across, along, up;
};
struct LaunchNews {
    std::string from;      // "grind", "ollie", "no_comply", "boneless" or "other"
    Vec3 game{}, velocity{}; // as the game made it, as it left
    std::optional<std::array<float, 2>> travel; // the horizontal direction of travel (x, z), when moving
    float travel_speed{};
    std::string reason; // "applied", "none", "slow", "not_ours"
    std::string by;     // the plugin whose shape applied
};
// The last slam: its force and the game's cause number, and how long ago (ms).
struct SlamNews {
    float force{};
    int cause{-1};
    double ago_ms{};
};
struct CatalogItem {
    std::string key, title, category;
};
// A plugin's collision copy (reskate.world.physics.copy_collision) as Lua holds it: the plugin instance and the copy.
namespace collision_copy {
inline constexpr char type[] = "reskate.world.physics.copy";
struct CopyValue { std::uint64_t owner{}; owned_body::Handle handle{}; };
}
// A park editor object on the map being played: its layout id, the item, where and how it sits.
struct GameObject {
    std::uint64_t id{};
    std::string item;
    Vec3 position{};
    std::array<float, 4> rotation{0, 0, 0, 1}; // x, y, z, w
    float scale{1};
};
struct Destination {
    std::string id, name, map; // fast travel
};
struct LevelInfo {
    std::string asset, name;
    bool can_load{};
};
// A skater's body as capsules: `part` indexes body_part_names; a and b are its ends in the world.
struct BodyCapsule {
    std::uint8_t part{};
    Vec3 a{}, b{};
    float radius{};
};
struct Body {
    std::uint64_t player{}; // 0: the local skater
    std::vector<BodyCapsule> capsules;
};
inline constexpr std::array<const char*, 7> body_part_names{"head", "body", "left_arm", "right_arm", "left_leg", "right_leg", "board"};
// Another player's skater as the session last heard it.
struct PeerSkater {
    std::uint64_t id{};
    Vec3 position{};
    float heading{}; // as the local skater's
    double age_ms{}; // since its pose arrived
};
struct ChatLine {
    std::uint64_t sequence{}, sender{};
    std::string name, text;
    bool local{}, server{};
};
// A plugin's "/" command (reskate.chat.command), and one the player typed.
struct ChatCommandInfo {
    std::string plugin, name, args, help;
};
struct ChatCommandCall {
    std::string name, arguments;
};
struct Track {
    bool available{}, playing{};
    std::string app, title, artist, album;
    std::uint64_t revision{};
    // Where the song is now and how long it is, in seconds, from a player that says. Not part of
    // `revision`: a song playing on is no change.
    std::optional<double> position, duration;
    // Where the player last said the song was, in seconds: `position` goes on from it while the song plays. Only the
    // player moves it (a start, a pause, a seek, or putting right where it is after a stall), so a seek can be told
    // from the guess at `position` being put right.
    std::optional<double> position_said;
};
// reskate.spatialize_music: the Spotify station's song between the speakers (each side's gain 0 to
// 4, low-pass 0.04 to 1, the delay between ears -32 to 32 samples, room 0 to 0.65), and short world
// loops silenced while it is on. Values arrive within those ranges.
struct MusicSpatial {
    float left{1}, right{1}, lpf_left{1}, lpf_right{1};
    int itd{};
    float env{};
    bool mute_loops{true};
};
// reskate.music.levels, beat and the beat and onset events (music.listen): the music as the game plays
// it, analysed once for every plugin (Extension/Music/music_listen.h).
struct MusicLevels {
    double left{}, right{}, peak{}, rms{}; // 0 to 1
};
struct MusicBeat {
    std::optional<double> bpm;   // none while no steady beat is heard
    double confidence{};         // 0 to 1
    double phase{};              // 0 at a beat, to 1 at the next
    std::optional<double> since; // seconds since the last beat
};
struct MusicHit {
    bool beat{};       // a beat reached, or else an onset (a sharp hit)
    double strength{}; // 0 to 1
    double bpm{};      // a beat's tempo
    int band{};        // an onset's: 0 low, 1 mid, 2 high
};
struct ThrowdownState {
    bool active{}, host{};
    struct Player {
        std::string name;
        int letters{};
        bool up{}, out{};
    };
    std::vector<Player> skate; // S.K.A.T.E.'s players and letters, while one is shown
};
// A throwdown mode on the game's Throwdowns page: a card on its picker, the game's own setup page
// (relabelled from the plugin's setup document) and the game's start flag. The plugin runs it.
struct ThrowdownMode {
    std::string id, name, description;
    std::string art;  // the logo: a texture or image asset the plugin's mod adds, by path; empty: the card's own
    std::string flag; // the placement-preview prefab its native flag shows, by path; empty: Spot Battle's
    std::string card = "spot"; // the stock card it is cloned from: "skate", "spot" or "jam"
    std::string replaces; // the stock throwdown whose place it takes: "skate", "spot", "jam" or empty
    std::uint32_t color{};
    int order{};          // among the plugin modes on the picker
    int min_players = 1, max_players = 6, players = 4;
    float cursor_height{}; // > 0: its flag's placement cursor may rise this far (metres)
};
// reskate.ui.dialog: an overlay dialog over the game (plugin_dialog.cpp). Its answers come back to
// the plugin as throwdown_ui events with action "dialog" (throwdown_kit.h).
struct DialogSpec {
    std::string id, title, message;
    struct Field {
        bool present{};
        std::string text;
        std::size_t max{64};
    } field;
    struct Row {
        std::string text, sub;
        std::vector<std::string> buttons; // each answers with its name and the row
    };
    bool list{};
    std::vector<Row> rows;
    std::string empty; // shown in a list with no rows
    struct Button {
        std::string id, label;
    };
    std::vector<Button> buttons;
    struct File {
        bool present{};
        std::string label, filter; // filter: "*.json" or "*.json;*.txt"
    } file;
};
struct Progress {
    bool available{};
    struct District {
        std::string id, name;
        int rank{};
    };
    std::vector<District> districts;
    struct Challenge {
        std::string id, type, neighborhood;
        int attempts{}, completed_goals{}, goal_count{};
    };
    std::vector<Challenge> challenges;
    double score{}, score_cap{};
    int score_level{};
};

class Game {
public:
    virtual ~Game() = default;
    // One VM's passive reservation of an observed XInput stream. No report is
    // suppressed or changed, and none of these observations controls an actor.
    virtual bool input_lease_request(std::uint64_t, std::uint32_t, input_lease::Handle&, input_lease::Reason& reason) noexcept { reason = input_lease::Reason::unavailable; return false; }
    virtual bool input_lease_read(std::uint64_t, input_lease::Handle, input_lease::Snapshot&, input_lease::Reason& reason) noexcept { reason = input_lease::Reason::unavailable; return false; }
    virtual bool input_lease_renew(std::uint64_t, input_lease::Handle, const input_lease::Snapshot&, input_lease::Reason& reason) noexcept { reason = input_lease::Reason::unavailable; return false; }
    virtual bool input_lease_release(std::uint64_t, input_lease::Handle, input_lease::Reason& reason) noexcept { reason = input_lease::Reason::unavailable; return false; }
    virtual bool input_lease_state(std::uint64_t, input_lease::Handle, input_lease::Receipt&, input_lease::Reason& reason) noexcept { reason = input_lease::Reason::unavailable; return false; }
    virtual bool input_lease_acknowledge(std::uint64_t, input_lease::Handle, input_lease::Reason& reason) noexcept { reason = input_lease::Reason::unavailable; return false; }
    virtual void input_lease_release_all(std::uint64_t) noexcept {}
    // Selected-stream capture is a separate permission and owns no native actor.
    virtual bool input_lease_capture_request(std::uint64_t, input_lease::Handle, const input_lease::Snapshot&, input_lease_capture::Reason& why) noexcept { why = input_lease_capture::Reason::unavailable; return false; }
    virtual bool input_lease_capture_state(std::uint64_t, input_lease::Handle, input_lease_capture::Receipt&) noexcept { return false; }
    virtual bool input_lease_capture_release(std::uint64_t, input_lease::Handle) noexcept { return false; }
    virtual bool input_lease_capture_acknowledge(std::uint64_t, input_lease::Handle) noexcept { return false; }
    // Publish incremental, plugin-owned float models for authored game UI; unavailable on dedicated servers.
    virtual std::string publish_ui_values(std::string_view, const ui_values::Values&) { return unavailable; }
    // ---- native bodies a plugin owns (reskate.world.physics; Extension/World/owned_bodies.h) ------
    // Owned by one VM instance, not by a reloadable plugin name. Client phase only; the typed
    // handles and epochs reach Lua only inside opaque userdata.
    // Generic deferred producer setup and readiness only; no owner or definition is kept.
    virtual std::string body_prepare() { return unavailable; }
    virtual std::string body_create(std::uint64_t, const owned_body::Definition&, owned_body::Handle&) { return unavailable; }
    // create with options: true asks to re-activate one of this owner's own parked bodies before
    // allocating, and the report says which happened (owned_bodies::create).
    virtual std::string body_create_reusing(std::uint64_t, const owned_body::Definition&, owned_body::Handle&, bool, owned_body::CreateReport&) {
        return unavailable;
    }
    virtual std::string body_read(std::uint64_t, const owned_body::Handle&, owned_body::Sample&) { return unavailable; }
    // allowed is the VM's remaining native cast budget; the result counts every native call made.
    virtual body_query::Result body_probe_batch(std::uint64_t, const owned_body::Handle&, const body_query::Request&, unsigned) { return {}; }
    virtual std::string body_submit(std::uint64_t, const owned_body::Handle&, const owned_body::Command&, std::uint64_t&) { return unavailable; }
    virtual std::string body_receipt(std::uint64_t, const owned_body::Handle&, std::uint64_t, owned_body::Receipt&) { return unavailable; }
    virtual std::string body_acknowledge(std::uint64_t, const owned_body::Handle&, std::uint64_t) { return unavailable; }
    virtual std::string body_release(std::uint64_t, const owned_body::Handle&) { return unavailable; }
    // When the VM closes: every body it still owns is released (retained and parked).
    virtual void body_release_all(std::uint64_t) {}
    // The local skater follows the body for body_follow::lease_ms after each accepted call: "" or one
    // body_follow::Reason name (owned_bodies::follow). Stopping leaves the body active and owned.
    virtual std::string body_follow(std::uint64_t, const owned_body::Handle&, const dingosdk::body_follow::Attachment&) { return unavailable; }
    virtual void body_stop_follow(std::uint64_t, const owned_body::Handle&) {}
    // Copies of the collision the rays (from, to) hit, on one keyframed body set to pose
    // (owned_bodies::copy_collision). allowed is the VM's remaining native cast budget and casts
    // counts the rays cast.
    virtual std::string collision_copy(std::uint64_t, const std::vector<std::array<Vec3, 2>>&, unsigned, const owned_body::CopyPose&,
        const owned_body::CopyMasks&, const owned_body::CopyRules&, owned_body::Handle&, owned_body::CopyReport&, unsigned& casts) { casts = 0; return unavailable; }
    virtual std::string collision_copy_move(std::uint64_t, const owned_body::Handle&, const owned_body::CopyPose&) { return unavailable; }
    virtual std::string collision_copy_release(std::uint64_t, const owned_body::Handle&) { return unavailable; }
    // Client-only particles and projected materials. Handles are owned by their plugin.
    virtual std::uint64_t effect_create(std::string_view, const EffectRequest&) { return 0; }
    // Asks for one of the game's effect bundles, so the named effect in it can be played.
    virtual EffectBundleState effect_bundle(std::string_view, std::string_view /*bundle*/, std::string_view /*asset*/) {
        return EffectBundleState::unavailable;
    }
    virtual void effect_move(std::string_view, std::uint64_t, const EffectMatrix&) {}
    virtual void effect_stop(std::string_view, std::uint64_t) {}
    virtual void effect_opacity(std::string_view, std::uint64_t, float) {}
    virtual void effect_release(std::string_view, std::uint64_t) {}
    virtual std::vector<std::uint64_t> effects_live(std::string_view) { return {}; }
    virtual void effects_clear(std::string_view) {}
    virtual std::pair<bool, std::uint64_t> effects_state() { return {false, 0}; }
    // The time of day forced on the map now (morning, noon, afternoon, evening, night, weatherday,
    // weathernight), "default" for the level's own, or empty with no map.
    virtual std::string time_of_day_now() { return {}; }
    // The world controls the player has set in ReSkate's menu (fog, sky, wind and the detailed
    // atmosphere values), one "key=value" a line; those at the level's own are left out.
    virtual std::string world_controls_text() { return {}; }
    // Atmosphere values (the detailed fog, sky and wind ones, as world_controls_text names them) set
    // together, each a value as text or "default" for the level's own; saved in the player's profile
    // as the menu's are. Empty, or what was refused.
    virtual std::string set_atmosphere(const std::vector<std::pair<std::string, std::string>>&) { return unavailable; }
    // The sun as the game draws it (reskate.world.sun; Extension/World/sun.h): the direction to it, of length 1, its
    // brightness and its colour. A change of the plugin's is held until it is replaced or let go of (none), and what is not in
    // it is the level's own; nothing is saved. Empty, or why not.
    struct SunChange {
        std::optional<Vec3> direction;
        std::optional<float> intensity;
        std::optional<std::array<float, 3>> color;
    };
    virtual std::string sun(std::string_view /*plugin*/, std::optional<SunChange>) { return unavailable; }
    // The level's own sun, whatever a plugin has made of it; none until it is known.
    struct Sun {
        Vec3 direction{};
        float intensity{};
        std::array<float, 3> color{};
    };
    virtual std::optional<Sun> sun_state() { return std::nullopt; }

    virtual std::string object_physics(std::string_view, std::uint64_t, const std::optional<ObjectPhysics>&) { return unavailable; }
    virtual std::string object_velocity(std::string_view, std::uint64_t, const Vec3&) { return unavailable; }
    virtual std::string object_pose(std::string_view, std::uint64_t, const Vec3&, const std::array<float, 4>&) { return unavailable; }
    virtual std::optional<ObjectMotion> object_motion(std::string_view, std::uint64_t) { return std::nullopt; }
    virtual std::optional<MarkerEvents> marker_events(std::string_view) { return std::nullopt; }
    virtual std::optional<ObjectContact> object_contact(std::string_view, const Vec3&, const Vec3&) { return std::nullopt; }
    // The local skater's movement (reskate.skater.movement); nil without a local skater.
    virtual std::optional<SkaterMovement> skater_movement() { return std::nullopt; }
    // ---- the local skater ----------------------------------------------------------------------
    // Its physics state (100s riding, 200s in the air, 300 a wipeout, 400s grinding, 504 off the
    // board), or empty without a skater; and how many wipeouts it has had this session.
    virtual std::optional<std::uint32_t> physics_state() { return std::nullopt; }
    virtual std::uint64_t wipeouts() { return 0; }
    // "noclip_on", "noclip_off", "boost_forward", "boost_up", "boost_offboard": queued as the
    // console's own are, under the host's rules.
    virtual std::string control(std::string_view) { return unavailable; }
    // The game's HUD hidden while any plugin asks; given back when the last one stops asking.
    virtual void hide_hud(std::string_view /*plugin*/, bool) {}
    // ---- the world -------------------------------------------------------------------------------
    virtual std::vector<CatalogItem> object_catalog() { return {}; }
    virtual std::vector<GameObject> objects() { return {}; }
    // "place" (item and pose), "move" (id and pose) or "delete" (id): through the park editor,
    // under the session's object rules and limits. One at a time: it is busy until done.
    virtual std::string edit_object(std::string_view, const GameObject&) { return unavailable; }
    // A plugin's own world objects (world_entities.h): an entity of a world object blueprint at a
    // full transform (rows: right, up, forward axes with their scale, then the position), kept by the
    // plugin's id for it. Only this player's game shows them. Status: 0 none, 1 waiting, 2 loading,
    // 3 missing, 4 ready, 5 hidden.
    // With `attach`, kept on a joint of a skater (player 0: the local one) and the transform in that
    // joint's frame, moved with it every frame.
    struct EntityAttach {
        std::uint64_t player{};
        std::uint16_t joint{};
        bool upright{}; // level at the joint, turned only by its heading
        bool turn{true}; // false: the joint's position only, the transform's rotation in the world
        float ground{};  // metres below the joint to find the floor in, 0 none
        float lead{};    // 0 to 1: placed ahead by that much of the joint's last motion (world_entities.h Attach)
    };
    virtual std::string entity_set(std::string_view /*plugin*/, std::uint32_t, std::string_view, const std::array<float, 16>&, bool,
                                   std::optional<EntityAttach> /*attach*/, bool /*solid*/) {
        return unavailable;
    }
    virtual void entity_remove(std::string_view /*plugin*/, std::uint32_t) {}
    // One of a world object's own shader parameters (world_entities.h set_parameter; reskate.entities.set_parameter):
    // a colour (all three) or a number (value[0]); nullopt lets the key go. Why not, or an empty text.
    virtual std::string entity_set_parameter(std::string_view /*plugin*/, std::uint32_t, std::uint64_t /*key*/,
                                             std::optional<std::array<float, 3>> /*value*/, bool /*colour*/) {
        return unavailable;
    }
    // A copy of the local skater drawn with its root at a place (skater_copy.h; reskate.skater.copy), with
    // its board or not; nullopt lets it go. Why not, or an empty text. Whether it is drawn now.
    struct SkaterCopyPlace {
        std::array<float, 3> position{};
        bool board{};
    };
    virtual std::string skater_copy(std::string_view /*plugin*/, std::optional<SkaterCopyPlace>) { return unavailable; }
    virtual bool skater_copy_shown() { return false; }
    // A set piece of the game's own (world_entities.h set_piece; reskate.entities.piece): a light rig or a
    // menu backdrop prefab at a transform, everything in it made. Why not, or an empty text.
    virtual std::string piece_set(std::string_view /*plugin*/, std::uint32_t, std::string_view /*prefab*/, const std::array<float, 16>&) { return unavailable; }
    virtual void piece_remove(std::string_view /*plugin*/, std::uint32_t) {}
    virtual bool piece_ready(std::string_view /*plugin*/, std::uint32_t) { return false; }
    virtual void entity_clear(std::string_view /*plugin*/) {}
    virtual int entity_status(std::string_view /*plugin*/, std::uint32_t) { return 0; }
    // Where the plugin's object was last put in the world (right, up, forward rows, scaled, then its place), or none.
    virtual std::optional<std::array<float, 16>> entity_placed(std::string_view /*plugin*/, std::uint32_t) { return std::nullopt; }
    virtual bool entities_ready(std::string_view /*plugin*/) { return false; }
    // The world object blueprints loaded now, those starting with `prefix` (case ignored), sorted
    // (Extension/World/world_entities.h).
    virtual std::vector<std::string> entity_blueprints(std::string_view /*prefix*/, bool /*meshes_only*/) { return {}; }
    // A world object blueprint's mesh box in its own frame (min, max), when it has a loaded mesh.
    virtual std::optional<std::array<Vec3, 2>> entity_bounds(std::string_view /*blueprint*/) { return std::nullopt; }
    // reskate.world.probe's ray: one current client-world ray that tells an unavailable query from
    // a successful clear ray. A hit supplies its actual position and segment fraction only. No
    // surface normal, velocity, native handles or world/owner epoch is qualified by this observation.
    struct WorldProbe {
        bool available{}, hit{};
        Vec3 position{};
        float fraction{};
        Vec3 normal{};
        bool normal_available{};
        // (world_trace_bounded) Whether what was hit moves: a dynamic or keyframed physics body (true) or the still
        // level (false), when that could be read of the hit.
        bool moving{}, moving_known{};
    };
    // At most `allowed` native casts (what is left of the VM's native cast budget, never more than
    // body_query::casts_per_ray), all of them counted, failed ones included; the game's ray makes
    // one. An unavailable backend reports zero casts. world.raycast and world.pick do not use it.
    struct CountedProbe { WorldProbe probe{}; unsigned native_casts{}; };
    virtual CountedProbe world_probe_bounded(const Vec3&, const Vec3&, unsigned) { return {}; }
    // A current-world ray with a measured contact normal, when the native contact reader is
    // available, and whether the body hit moves (moving_known). No body, owner, velocity or world
    // epoch is exposed; the cast uses the camera filter.
    virtual CountedProbe world_trace_bounded(const Vec3&, const Vec3&, unsigned) { return {}; }
    // The world raycast and the object it meets (Extension/Objects/ParkEditor/park_editor_runtime.h,
    // local_world_pick): where; and the object's transform (rows right, up, forward with their
    // scale, then position) and blueprint, when known.
    struct WorldPick {
        Vec3 at{};
        bool object{};
        std::optional<std::array<float, 16>> matrix;
        std::string blueprint;
        std::uint64_t vehicle_owner{};
        std::uint64_t vehicle_root{};
    };
    virtual std::optional<WorldPick> world_pick(const Vec3& /*from*/, const Vec3& /*to*/) { return std::nullopt; }
    // What the game's own map of the loaded level covers (reskate.world.map; the draw handler's
    // d:game_map draws a part of it): its middle and its size in metres, its right the world's +x and
    // its top the world's -z. Nothing for a level the game has no map of, or while it is being read.
    struct MapArea {
        Vec3 centre{}, size{};
    };
    virtual std::optional<MapArea> map_area() { return std::nullopt; }
    virtual std::string vehicle_take(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t&) { return unavailable; }
    virtual traffic_vehicles::Sample vehicle_read(std::uint64_t, std::uint64_t) { return {}; }
    virtual std::string vehicle_set_pose(std::uint64_t, std::uint64_t, const traffic_vehicles::Pose&) { return unavailable; }
    virtual bool vehicle_release(std::uint64_t, std::uint64_t) { return false; }
    virtual void vehicle_release_all(std::uint64_t) {}
    // kind "tod" (key: morning, noon, afternoon, evening, night, weatherday, weathernight, default),
    // "control" (key: fog, fog_distance, sky_brightness, clouds, wind_strength, wind_direction,
    // traffic, pedestrians; value a number, -1 the default) or "park" (key: a lot, value a layout).
    virtual std::string set_environment(std::string_view, std::string_view, std::string_view) { return unavailable; }
    // The world controls as the player's profile holds them now (the "control" keys above, -1 each one
    // left to the level), so a plugin that changes one can put the player's own value back; empty
    // without a profile.
    virtual std::vector<std::pair<std::string, double>> world_controls() { return {}; }
    virtual std::vector<Destination> destinations() { return {}; }
    virtual std::vector<LevelInfo> levels() { return {}; }
    // kind "location" (a destination's id) or "level" (a level's asset); a guest is refused.
    virtual std::string travel(std::string_view, std::string_view) { return unavailable; }
    // "spawn" (count) or "clear"; refused in a session, where others would never see them.
    virtual std::string ai(std::string_view, int) { return unavailable; }
    virtual int ai_count() { return 0; }
    // ---- the session ----------------------------------------------------------------------------
    virtual std::vector<PeerSkater> peer_skaters() { return {}; }
    // Every skater's body in the session as this game drew it last (plugin_session_feed.h body_of):
    // the other players' (hidden ones too) and the local skater's, as player 0. Asking keeps them read
    // for two seconds, so the first ask comes back empty.
    virtual std::vector<Body> bodies() { return {}; }
    // Another player's skater, board, sound, nametag and map marker not shown on this screen while
    // any plugin hides them (at most 256 between them).
    virtual std::string hide_player(std::string_view /*plugin*/, std::uint64_t, bool /*hidden*/) { return unavailable; }
    virtual std::vector<std::uint64_t> hidden_players(std::string_view /*plugin*/) { return {}; }
    // Another player's skater drawn somewhere else on this screen: the whole skater and its board
    // turned to `rotation` (left out: as it is) and moved so that `joint` (left out: where it stands)
    // is at `position`; nothing: where their game has it again. Only what is drawn here changes (at
    // most 64 between the plugins).
    struct SkaterPlacement {
        Vec3 position{};
        std::optional<std::array<float, 4>> rotation;
        std::optional<std::uint16_t> joint;
        bool board{true}; // false: their board is not drawn
    };
    virtual std::string place_player(std::string_view /*plugin*/, std::uint64_t, std::optional<SkaterPlacement>) { return unavailable; }
    // What another player wears, as their game sent it: the item names of their skater and of their
    // board. Nothing until their outfit has arrived.
    struct PlayerOutfit {
        std::vector<std::string> skater, board;
    };
    virtual std::optional<PlayerOutfit> player_outfit(std::uint64_t) { return std::nullopt; }
    // Items shown on other players, on this screen, as items this PC does not have are (a stand-in,
    // the default or nothing): the plugin's whole list, on everyone and on some players, which
    // replaces the one before. Empty lists take it away. Any case matches.
    struct HiddenItems {
        std::vector<std::string> everyone;
        std::vector<std::pair<std::uint64_t, std::vector<std::string>>> players;
    };
    virtual std::string hide_items(std::string_view /*plugin*/, HiddenItems) { return unavailable; }
    // A short tag beside a player's nametag, the plugin's own (empty text takes it away).
    virtual void set_nametag(std::string_view /*plugin*/, std::uint64_t, std::string, std::uint32_t) {}
    // The names over the other players held off while any plugin asks (chat bubbles still show).
    virtual void hide_nametags(std::string_view /*plugin*/, bool /*hidden*/) {}
    // 0 mutes, 1 is as heard, up to 10. The local player's ears only.
    virtual std::string voice_volume(std::uint64_t, float) { return unavailable; }
    // Chat lines after `sequence`, as this player sees them (filtered when they filter).
    virtual std::vector<ChatLine> chat_since(std::uint64_t) { return {}; }
    virtual std::string send_chat(std::string_view) { return unavailable; }
    // A line in this player's chat only, under the plugin's name with a "Plugin" tag.
    virtual std::string local_chat(std::string_view /*plugin*/, std::string_view, std::uint32_t /*colour, 0 the usual*/) { return unavailable; }
    // The "/" commands the plugins have now, for /help and the chat's "/" list (the whole list each
    // time it changes); and the ones the player typed since the last call. A typed one stays on this
    // PC: it is not sent to the server.
    virtual void set_chat_commands(std::vector<ChatCommandInfo>) {}
    virtual std::vector<ChatCommandCall> take_chat_commands() { return {}; }
    virtual ThrowdownState throwdowns() { return {}; }
    // A drop the local player hosts where the skater stands, for chosen players of the session
    // (`series` "JamSession", "SpotBattle" or "ThrowdownSkate"): they see it and join it with the
    // game's own Join, and it starts once all have. Its status: "", "asked", "spawning", "open",
    // "started", "cancelled", or why it failed.
    virtual std::string host_throwdown(std::string_view /*plugin*/, std::string_view /*series*/, std::vector<std::uint64_t> /*players*/,
                                       int /*max players*/) {
        return unavailable;
    }
    virtual void cancel_throwdown(std::string_view /*plugin*/) {}
    virtual std::string throwdown_status(std::string_view /*plugin*/) { return {}; }
    // Adds the mode to the Throwdowns page, or updates it (by id).
    virtual std::string set_throwdown_mode(std::string_view /*plugin*/, const ThrowdownMode&) { return unavailable; }
    virtual void remove_throwdown_mode(std::string_view /*plugin*/, std::string_view /*id*/) {}
    // The throwdown kit (throwdown_kit.h): the plugin's documents for the native UI, and the one
    // native flag registration (`mode` is the SDK's id, "<plugin>/<id>"). Leave lets go of the
    // registration only when it is one of the plugin's modes.
    virtual std::string publish_throwdown_ui(std::string_view /*plugin*/, const Json&) { return unavailable; }
    virtual bool throwdown_flag_begin(std::string_view /*mode*/, std::uint32_t /*game*/, const throwdowns::kit::flag::Options&) { return false; }
    virtual throwdowns::kit::flag::State throwdown_flag_state() { return {}; }
    virtual void throwdown_flag_leave(std::string_view /*plugin*/) {}
    // ---- general services for a game layer in Lua (plugin_api_services.cpp) ----------------------
    // `plugin`: whose read it is (slam and struck are news since that plugin's last read).
    virtual std::optional<SkaterTelemetry> skater_telemetry(std::string_view /*plugin*/) { return std::nullopt; }
    // The pad's XInput button bits, LT 0x10000 and RT 0x20000 (empty: no pad). `menu`: read while
    // ReSkate's menu is open too.
    virtual std::optional<std::uint32_t> pad_bits(bool /*menu*/) { return std::nullopt; }
    virtual bool key_down(int /*virtual_key*/) { return false; }
    virtual int mouse_wheel() { return 0; }
    // The mouse since this plugin's last read (reskate.input.mouse): raw counts right and down, the
    // wheel in notches (away from you positive). Empty while the game is not in front or a menu is open.
    struct MouseMotion {
        double x{}, y{}, wheel{};
    };
    // `hold`: the pointer is kept at the middle of the game's window while it is read (it cannot
    // leave the window), and its own movement is the look where the game takes no raw mouse.
    virtual std::optional<MouseMotion> mouse_motion(std::string_view /*plugin*/, bool /*hold*/ = false) { return std::nullopt; }
    // The mouse over the game window while a plugin's screen is open (reskate.input.cursor): where
    // (pixels from the top left), its buttons, the wheel's notches since the last read, and whether
    // it is over the screen's own panel.
    struct Cursor {
        float x{}, y{}, wheel{};
        bool left{}, right{}, middle{}, over_screen{};
    };
    virtual std::optional<Cursor> cursor() { return std::nullopt; }
    // What was typed since the last call while a plugin's screen is open (reskate.input.text);
    // `capture` keeps the typing the plugin's for 300 ms more.
    virtual std::string typed_text(bool /*capture*/) { return {}; }
    // The game menu's character room (Extension/World/character_room.h; reskate.room): walked to, the
    // local skater shown in it once there, and walked back from. One plugin at a time. state: "idle",
    // "opening", "open", "leaving" or "failed" (with why).
    // `quiet`: the game's own interface is not drawn while the plugin has the room (its menu is walked
    // and stays open, unseen), for a plugin that shows a screen of its own over the room.
    virtual std::string room_open(std::string_view /*plugin*/, bool /*quiet*/ = false) { return unavailable; }
    virtual void room_leave(std::string_view /*plugin*/) {}
    struct RoomState {
        std::string state, why;
    };
    virtual RoomState room_state(std::string_view /*plugin*/) { return {"idle", {}}; }
    // The room's set and lights shown without the game's menu (character_room::show_set; reskate.room.show):
    // `skater`, the local skater is drawn on its floor as well. One plugin at a time, the one that has
    // the room if one has. Returns why not, or an empty text.
    virtual std::string room_show(std::string_view /*plugin*/, bool /*on*/, bool /*skater*/) { return unavailable; }
    // The spot on the room's floor where its skater stands.
    virtual std::array<float, 3> room_place() { return {}; }
    // The game menu's preview (the skater on the Skaters page, the board on a Board tab) turned by a
    // stick of a stand-in pad: `value` -1..1 of the stick held for 300 ms (call it every tick), 0 lets
    // go; `stick` 0 left x, 1 left y, 2 right x, 3 right y. Only while the game's menu is open.
    virtual std::string room_turn(std::string_view /*plugin*/, float /*value*/, int /*stick*/) { return unavailable; }
    struct RoomPose {
        Vec3 position{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        double age{};
        std::uint64_t sequence{};
    };
    virtual std::optional<RoomPose> room_pose(bool /*skater*/) { return std::nullopt; }
    // The game's menu: whether it is open, whether it shows the Skaters page, and the navigations of
    // the open page's buttons (how the game names where each goes: "CASPresetPurchase", ...).
    struct GameMenu {
        bool open{}, skaters{};
        std::vector<std::string> buttons;
        bool known{}; // The native screen model was resolved; false is not a known closed menu.
    };
    virtual GameMenu game_menu() { return {}; }
    // What is up over the game (reskate.menu.state and the menu_changed event): the game's own
    // pause menu, on any of its pages; ReSkate's menu, its window or one of its pages in the pause
    // menu (`page`: "multiplayer", "mod_options" or "mod_manager", empty for none); and the replay
    // editor. Read every tick while a plugin has the menu permission, so it should be cheap.
    struct MenuState {
        bool pause{}, reskate{}, replay_editor{};
        std::string page;
        bool known{}; // The native screen model was resolved, as for GameMenu; false is not a known closed pause menu.
        bool park_editor{}; // the park editor is up
        bool operator==(const MenuState&) const = default;
    };
    virtual MenuState menu_state() { return {}; }
    // Where the replay editor's playhead is, in seconds on the replay's own clock (reskate.menu.replay_time): nothing while
    // the editor is not open. Not part of MenuState: it changes every frame and menu_changed would be heard each tick.
    virtual std::optional<double> replay_time() { return std::nullopt; }
    // The customization grid that has the focus (Extension/Customization/item_browser.h), when one does.
    struct MenuGrid {
        std::string focused, title, category; // the highlighted item: key, title, catalog category
        std::vector<std::string> items;        // every item's key in the grid
        unsigned shown{}, total{};
        bool showing{}, held{};                // a plugin's list is shown; it has nothing in it (grid_show)
        float prompts_left{}, prompts_top{}, prompts_width{}, prompts_unit{}; // where the grid's own prompts end
    };
    virtual std::optional<MenuGrid> menu_grid() { return std::nullopt; }
    // A plugin's own list shown in the grid that has the focus (item_browser::show_items), nullopt to
    // give it back; and the tiles it marks with the game's check. Empty when taken, else why not.
    virtual std::string grid_show(std::string_view /*plugin*/, std::optional<std::vector<std::string>> /*keys*/) { return unavailable; }
    virtual void grid_mark(std::string_view /*plugin*/, std::vector<std::string> /*keys*/) {}
    // Where an item key comes from (Customization/item_origins.h). `ready` is false until the merge
    // file has been read and the content catalogues are available: until then a key is not a game
    // item. `from_mod` is the winning mod; `game` means the game itself ships the key.
    struct ItemFact {
        bool from_mod{};
        bool game{};
        std::string folder, title, author, version;
    };
    struct ItemFacts {
        bool ready{};
        std::vector<ItemFact> facts;
    };
    virtual ItemFacts item_facts(const std::vector<std::string>& /*keys*/) { return {}; }
    // The player's starred items. `ready` false, with `why`, means the set has not been read, which
    // is not an empty set. `generation` changes when the set does.
    struct MenuFavorites {
        bool ready{};
        std::string why;
        std::vector<std::string> keys;
        std::uint64_t generation{};
    };
    virtual MenuFavorites menu_favorites() { return {false, "not loaded"}; }
    virtual std::uint64_t favorites_generation() { return 0; }
    // ---- capture: the screen as the game draws it (Extension/Rendering/Capture) ---------------------
    // One plugin records at a time; frames are numbered from 0 as they are taken.
    struct CaptureStart {
        float left{}, top{}, right{1}, bottom{1};
        bool menu{};            // fractions of the game's menu frame (at most 21:9), else of the screen
        bool depth{true};
        std::uint32_t height{}, skip{}, most{2400};
        double seconds{60};
        bool background{};
    };
    virtual std::string capture_start(std::string_view /*plugin*/, const CaptureStart&) { return unavailable; }
    virtual void capture_stop(std::string_view /*plugin*/) {}
    virtual void capture_discard(std::string_view /*plugin*/) {}
    struct CaptureStatus {
        std::string state; // "idle", "recording", "stopped", "saving", "saved", "failed"
        std::uint32_t taken{}, kept{};
        bool depth{};
        std::string message, file; // file: its path in the plugin's data folder
        std::uint32_t dropped{},pending{};
    };
    // Another plugin's capture reads as idle.
    virtual CaptureStatus capture_status(std::string_view /*plugin*/) { return {"idle"}; }
    virtual float capture_compare(std::string_view /*plugin*/, std::uint32_t, std::uint32_t) { return -1; }
    virtual std::vector<std::uint32_t> capture_kept(std::string_view /*plugin*/) { return {}; }
    struct CaptureSave {
        std::vector<std::uint32_t> frames;
        std::string format{"gif"}; // "gif", "apng", "png", "webm"
        std::uint32_t fps{30}, size{512};
        std::optional<std::uint32_t> background; // 0xRRGGBB; none: transparent
        std::string cutout{"auto"};               // "auto", "depth", "colour", "none"
        bool solid{true};
        std::string card_title;
        std::vector<std::pair<std::string, std::string>> card; // label, value
        std::string path;                        // in the plugin's data folder
    };
    virtual std::string capture_save(std::string_view /*plugin*/, const CaptureSave&) { return unavailable; }
    // Game buttons kept from the game while asked (overlay::hide_game_buttons/hold_game_buttons),
    // and all game input paused for half a second at a time.
    virtual void game_buttons(std::string_view /*plugin*/, std::uint16_t /*hidden*/, std::uint16_t /*held*/, bool /*paused*/) {}
    // Keys (virtual key codes) whose presses the game does not see until the next call (overlay::hide_game_keys).
    virtual void game_keys(std::string_view /*plugin*/, std::vector<std::uint8_t> /*keys*/) {}
    // The game window has the focus, ReSkate's menu is shut and the native UI lets the game play.
    virtual bool input_allowed() { return false; }
    virtual std::string free_camera(std::string_view /*plugin*/, bool) { return unavailable; }
    // The free camera flown from the pad while placing from the air (Extension/Skater/pad_flight.h);
    // one plugin holds it at a time.
    virtual std::string pad_flight(std::string_view /*plugin*/, bool) { return unavailable; }
    // The stock physics while the local player competes (set_competition_stock_physics).
    virtual void competition(std::string_view /*plugin*/, bool) {}
    virtual bool stock_physics_ready() { return false; }
    // physics_tuning::prepare(): the game's stock tuning read, without switching anything.
    virtual void prepare_physics() {}
    // The session's world (it changes with the map or session), whether the local player's mods bar
    // them from scoring, and the map's name.
    virtual std::string world_map() { return {}; }
    virtual std::uint64_t world_id() { return 0; }
    virtual bool world_barred() { return false; }
    virtual std::optional<bool> stance_goofy() { return std::nullopt; }
    virtual void trick_feed(std::string_view /*plugin*/, bool) {}
    virtual std::vector<TrickNote> take_trick_notes() { return {}; }
    // The Bone Cam (Extension/Skater/bone_cam.h): no words for its setting, "status", "bail",
    // "ringing", "game on|off" (the plugin's game asks for it), or the bonecam console words.
    virtual std::string bone_cam(std::string_view /*plugin*/, const std::vector<std::string>& /*words*/) { return {}; }
    // Three focus checks: the game window has focus, ReSkate's overlay is open, and the throwdown
    // flow lets gameplay input through.
    struct InputFocus {
        bool focused{}, interface_open{}, gameplay{};
    };
    virtual InputFocus input_focus() { return {}; }
    // Watch another player's skater the way the native party menu does (0: back to our own).
    virtual void spectate(std::uint64_t /*player*/) {}
    // The flick diagram of a flip trick as skate. names it (trick_gestures.h): read in the
    // background the first time; empty until then, or for a trick without one.
    virtual std::vector<std::array<float, 2>> trick_gesture(std::string_view /*trick*/) { return {}; }
    // What the game shows and records of the local skater's tricks (Extension/Skater/trick_rewrite.h):
    // the ticker's label `from` shown as `to` (empty: that label is the game's again), and the next
    // trick with one of `from`'s ids, within `within_ms`, recorded as `to`. Empty when done, else why not.
    virtual std::string trick_label(std::string_view /*plugin*/, std::string_view /*from*/, std::string_view /*to*/) { return unavailable; }
    virtual std::string trick_record_as(std::string_view /*plugin*/, std::vector<std::uint32_t> /*from*/, std::uint32_t /*to*/, int /*within_ms*/) {
        return unavailable;
    }
    // ---- strings: the text the game shows for its ids (Extension/Localization/text_overrides.h) ----
    // Each key (an id, or "#" and 1 to 8 hex digits for one known by its hash) shown as its UTF-8
    // text, checked by the API; stored over the next ticks. Empty when taken, else why not.
    virtual std::string strings_set(std::string_view /*plugin*/, const std::vector<std::pair<std::string, std::string>>& /*texts*/) {
        return unavailable;
    }
    // Whether the game has text for the key; nullopt when it cannot say.
    virtual std::optional<bool> string_exists(std::string_view /*key*/) { return std::nullopt; }
    // The casing rules the UI's own capitalization follows while the plugin is loaded: "tr" (i to U+0130,
    // I to U+0131), or "" for the game's. Empty when taken, else why not.
    virtual std::string strings_case_rules(std::string_view /*plugin*/, std::string_view /*rules*/) { return unavailable; }
    // ---- content: a folder of every enabled mod, as the plugin's manifest names it ("content") -------
    struct ContentFile {
        std::string mod, title; // the mod's folder name and its own name
        std::string path;       // under <mod>/<folder>/, with / between folders
        std::uint64_t size{};
    };
    // The files there, mod by mod in load order; `folder` is checked against the manifest already.
    virtual std::string content_list(std::string_view /*folder*/, std::vector<ContentFile>& /*files*/) { return unavailable; }
    // One of them: `path` is checked already (safe_relative_path). Empty when read, else why not.
    virtual std::string content_read(std::string_view /*mod*/, std::string_view /*folder*/, std::string_view /*path*/, std::string& /*text*/) {
        return unavailable;
    }
    // ---- files: the plugin's own data folder, <game>/Mods/.reskate_plugin_data/<plugin>/ -----------
    // Paths are relative to it and already checked (plugin_manifest.h's safe_relative_path). A listing
    // names the files and folders in `folder` (empty: the top), folders ending in "/".
    virtual std::string files_list(std::string_view /*plugin*/, std::string_view /*folder*/, std::vector<std::string>& /*names*/) { return unavailable; }
    virtual std::string files_read(std::string_view /*plugin*/, std::string_view /*path*/, std::string& /*text*/) { return unavailable; }
    virtual std::string files_write(std::string_view /*plugin*/, std::string_view /*path*/, std::string_view /*text*/) { return unavailable; }
    virtual std::string files_remove(std::string_view /*plugin*/, std::string_view /*path*/) { return unavailable; }
    // Where a file of the data folder is on disk, and a number that changes when it is written again
    // (0: there is no such file), for what reads it elsewhere (the overlay's pictures). Empty when
    // found, else why not.
    virtual std::string files_place(std::string_view /*plugin*/, std::string_view /*path*/, std::filesystem::path& /*file*/, std::uint64_t& /*stamp*/) {
        return unavailable;
    }
    // A file or a folder there: its size (0 for a folder), when it was written (seconds since 1970) and
    // which it is. "not found" when there is none.
    struct FileInfo {
        std::uint64_t size{};
        double modified{};
        bool folder{};
    };
    virtual std::string files_info(std::string_view /*plugin*/, std::string_view /*path*/, FileInfo&) { return unavailable; }
    // A file or a folder moved (in place of a file there, never of a folder), a file copied, a file's
    // time set, files and folders put in the Recycle Bin (all or none), and a file's SHA-256 in hex.
    virtual std::string files_move(std::string_view /*plugin*/, std::string_view /*from*/, std::string_view /*to*/) { return unavailable; }
    virtual std::string files_copy(std::string_view /*plugin*/, std::string_view /*from*/, std::string_view /*to*/) { return unavailable; }
    virtual std::string files_touch(std::string_view /*plugin*/, std::string_view /*path*/, double /*modified*/) { return unavailable; }
    virtual std::string files_recycle(std::string_view /*plugin*/, const std::vector<std::string>& /*paths*/) { return unavailable; }
    virtual std::string files_hash(std::string_view /*plugin*/, std::string_view /*path*/, std::string& /*digest*/) { return unavailable; }
    // The data folder (or a folder in it) opened in the player's file manager.
    virtual std::string files_reveal(std::string_view /*plugin*/, std::string_view /*folder*/) { return unavailable; }
    // The same, for a file up to `most` bytes (an animation clip's, say).
    virtual std::string files_read_bytes(std::string_view plugin, std::string_view path, std::string& out, std::size_t /*most*/) {
        return files_read(plugin, path, out);
    }
    virtual std::string files_write_bytes(std::string_view plugin, std::string_view path, std::string_view bytes, std::size_t /*most*/) {
        return files_write(plugin, path, bytes);
    }
    // ---- a zip that is a file of the data folder (plugin_zip_file.h; reskate.zip.list, reskate.files.unzip) ----
    // Its files, read from its directory alone: nothing is unpacked. Empty when read, else why not.
    virtual std::string zip_list(std::string_view /*plugin*/, std::string_view /*path*/, std::vector<zip_file::Entry>& /*entries*/) { return unavailable; }
    // The request's files unpacked off this thread into its folder, all of them or none. Why it cannot
    // be started, or an empty text: then `job` says how it went once it is done (the plugin's next tick
    // calls back with it), and a job that is abandoned meanwhile stops and removes what it wrote.
    virtual std::string files_unzip(std::string_view /*plugin*/, zip_file::Request, std::shared_ptr<zip_file::Job>) { return unavailable; }
    // ---- picture: a picture composed from drawing steps (plugin_picture.h; reskate.picture) -----------
    // The request drawn off this thread and written as a PNG at its path in the data folder, whole or
    // not at all. Why it cannot be started, or an empty text: then `job` says how it went once it is
    // done (the plugin's next tick calls back with it).
    virtual std::string picture_make(std::string_view /*plugin*/, picture::Request, std::shared_ptr<picture::Job>) { return unavailable; }
    // How wide a line of text is in a font of the plugin's package, in pixels, as a text step lays
    // it out; nothing when the font cannot be read.
    virtual std::optional<double> picture_text_width(std::string_view /*plugin*/, const picture::File& /*font*/, std::string_view /*text*/, float /*size*/) {
        return std::nullopt;
    }
    // The size in pixels of a picture of the package or of the data folder; nothing for one a step
    // would not draw.
    virtual std::optional<std::pair<std::uint32_t, std::uint32_t>> picture_size(std::string_view /*plugin*/, const picture::File&) { return std::nullopt; }
    // ---- a plugin's own fonts (its manifest's "fonts"; style.font in a drawn text) -----------------------
    // The metrics of a font file of the plugin's package, for d:measure and d:glyph, as the overlay
    // draws a text in it: each character's advance, with no kerning (plugin_ui.h's FontMetrics, `own`).
    // `path` is the font's in the package and `file` where that is on disk. Nothing when the font
    // cannot be read: the plugin's texts in it are then set in "body". Asked once a font a load.
    virtual std::shared_ptr<const plugin_ui::detail::FontMetrics> plugin_font_metrics(std::string_view /*plugin*/, std::string_view /*path*/,
                                                                                      const std::filesystem::path& /*file*/) {
        return nullptr;
    }
    // ---- ui.dialog -----------------------------------------------------------------------------------
    // One dialog at a time over the game; the same id again updates it (what was typed is kept).
    virtual std::string dialog_open(std::string_view /*plugin*/, const DialogSpec&) { return unavailable; }
    virtual void dialog_close(std::string_view /*plugin*/, std::string_view /*id, empty: any of the plugin's*/) {}
    // ---- skater.push / hold ----------------------------------------------------------------------------
    // The skater's velocity set to this (metres per second, world) once it is back on its board, and
    // the skater held where it is (no input, no physics) while asked. A pending push may wait two
    // seconds more (the skater is still getting back on its board) or be dropped.
    virtual std::string skater_push(std::string_view /*plugin*/, const Vec3&) { return unavailable; }
    virtual std::string skater_push_wait(std::string_view /*plugin*/) { return unavailable; }
    virtual std::string skater_push_reset(std::string_view /*plugin*/) { return unavailable; }
    virtual std::string skater_hold(std::string_view /*plugin*/, bool) { return unavailable; }
    // ---- the rest ----------------------------------------------------------------------------------
    // The music an outside player (Spotify and the like) is playing, and "play", "pause",
    // "next" or "previous" for it.
    virtual Track track() { return {}; }
    virtual std::string music(std::string_view) { return unavailable; }
    // The game's own soundtrack on the player's headphones (none while a Spotify station is on:
    // then the outside player's song is the one heard), and "next" for it.
    virtual std::optional<Track> game_track() { return std::nullopt; }
    virtual std::string game_music(std::string_view) { return unavailable; }
    // The music as the game plays it, analysed (music.listen): the station's sound while it goes
    // through the game, else the game's own songs; none (or empty) while neither is heard. Each one
    // asked keeps the analysis running for 2 s. The spectrum in
    // `bands` (8 to 64) log-spaced bands, lowest first; the samples, `count` (16 to 2048) points across
    // the newest `frames` (count to 2048) frames as they are heard now (mono, or with `stereo` each
    // point as left then right); the beats and onsets heard since last asked.
    virtual std::optional<MusicLevels> music_levels() { return std::nullopt; }
    virtual std::vector<float> music_spectrum(int /*bands*/) { return {}; }
    virtual std::optional<MusicBeat> music_beat() { return std::nullopt; }
    virtual std::vector<float> music_samples(int /*count*/, int /*frames*/, bool /*stereo*/) { return {}; }
    virtual std::vector<MusicHit> music_hits() { return {}; }
    // All of the game's sound as it is played, voice chat included, analysed apart from the music
    // (game.listen; Extension/Music/game_listen_runtime.h): the same, but never the sound itself, and
    // the spectrum in 8 to 16 bands. None (or empty) while nothing is heard.
    virtual std::optional<MusicLevels> game_audio_levels() { return std::nullopt; }
    virtual std::vector<float> game_audio_spectrum(int /*bands*/) { return {}; }
    virtual std::optional<MusicBeat> game_audio_beat() { return std::nullopt; }
    virtual std::vector<MusicHit> game_audio_hits() { return {}; }
    // The station's song spatialized for about 2 s (a plugin renews it each tick), or off for none;
    // whether it is on now.
    virtual bool spatialize_music(std::optional<MusicSpatial>) { return false; }
    virtual Progress progress() { return {}; }
    virtual std::optional<std::string> setting(std::string_view) { return std::nullopt; }
    virtual std::vector<std::string> setting_names() { return {}; }
    // A game setting held at `value` while the plugin keeps it, then put back as it was found
    // (reskate.settings.set); no value lets go. One plugin holds a setting at a time.
    virtual std::string set_setting(std::string_view /*plugin*/, std::string_view /*name*/, std::optional<std::string> /*value*/) { return unavailable; }
    // ---- camera ------------------------------------------------------------------------------------
    // The view from a pose (rows right, up, back and position, as follow_camera.h builds them) with
    // a vertical field of view in degrees (0 the camera's own). One plugin holds it at a time, and
    // Spectate takes it back while it runs; the game's own camera returns on release.
    virtual std::optional<CameraView> camera_view() { return std::nullopt; }
    virtual std::string set_camera(std::string_view /*plugin*/, const std::array<float, 16>&, float) { return unavailable; }
    // Spectate's camera on a session player (0 stops the one this plugin started).
    virtual std::string follow_player(std::string_view /*plugin*/, std::uint64_t) { return unavailable; }
    virtual void release_camera(std::string_view /*plugin*/) {}
    // "" while the plugin's view is the one shown, otherwise why not.
    virtual std::string camera_status(std::string_view /*plugin*/) { return unavailable; }
    // ---- the replay editor (reskate.replay; Extension/ReplayKeyframes/replay_editor.h says how each is read) ------------
    struct ReplayChunk {
        double clock_from{}, clock_to{}; // its footage on the replay's clock
        float from{}, to{};              // the share of the whole replay it fills
    };
    struct ReplayState {
        double time{};     // the moment the picture shows, on the replay's clock (an export's: the frame it films)
        double playhead{}; // the editor's playhead on the clock
        double from{}, to{}; // the replay's footage on its clock
        bool timeline{};   // the editor's timeline was read: its bar's start on the clock and length (seconds), the
                           // playhead's share of it, the trim and the part of the whole replay the bar shows (shares)
        double start{}, length{};
        float at{}, trim_from{}, trim_to{1}, shown_from{}, shown_to{1};
        std::vector<ReplayChunk> chunks;
        bool keys_playing{}, exporting{}, ui_hidden{};
        std::uint64_t frame{}; // an export's frames encoded so far
        float fps{};           // and its frame rate
    };
    // Nothing outside the replay editor.
    virtual std::optional<ReplayState> replay_state() { return std::nullopt; }
    struct ReplayKey {
        int session{};
        double time{};
        int camera{}; // 0 orbit, 1 free
        float fov{}, speed{};
    };
    virtual std::vector<ReplayKey> replay_keys() { return {}; }
    // A copy of every camera keyframe, kept by ReSkate for the plugin (it gets only the copy's number; 0: none), and that
    // copy put back (`put`: how many; else why not, and `unfinished` when part of it went back and calling again with the
    // copy finishes it).
    virtual std::uint64_t replay_copy_keys(std::string_view /*plugin*/) { return 0; }
    virtual std::string replay_put_keys(std::string_view /*plugin*/, std::uint64_t /*copy*/, std::size_t& /*put*/, bool& /*unfinished*/) {
        return unavailable;
    }
    struct ReplaySkater {
        Vec3 body{}, upper{}, board{};
    };
    virtual std::optional<ReplaySkater> replay_skater() { return std::nullopt; }
    // The plugin's camera as a step of the game's camera height button cycle (Engine/Game/Skater/
    // first_person_cycle.h): out of it, in it and off (ready to start), or in it and on. Held 300 ms,
    // so said every tick; one plugin at a time. The steps the button asks for come back from
    // take_camera_cycle, for the plugin in the cycle.
    enum class CycleCamera : std::uint8_t { out, ready, active };
    virtual std::string camera_cycle(std::string_view /*plugin*/, CycleCamera) { return unavailable; }
    struct CycleNews {
        std::string plugin;
        bool enter{};
    };
    virtual std::vector<CycleNews> take_camera_cycle() { return {}; }
    // The game's own camera, for a plugin that has just moved what it follows (reskate.camera.cut and
    // reskate.camera.carry; Extension/Skater/camera_carry.h). cut: at its next update the camera is where
    // it means to be, with none of its easing. carry: it is turned by `rotation` in one update, as the
    // skater it follows was just moved and turned by it, and follows on from there (its yaw turned by
    // `rotation`, its place worked out again about the moved skater). Neither while another plugin or
    // Spectate holds the camera. Empty, or why not.
    virtual std::string camera_cut(std::string_view /*plugin*/) { return unavailable; }
    // hold_ms: for that long after, the camera swung back toward its old heading is turned again (camera_carry.h).
    virtual std::string camera_carry(std::string_view /*plugin*/, const std::array<float, 4>& /*rotation*/, std::uint32_t /*hold_ms*/) {
        return unavailable;
    }
    // The view the game draws, whichever camera has it (the game's, a plugin's, Spectate's, Freecam's, first person's), with
    // its field of view times `scale` while the plugin asks (reskate.camera.zoom: every tick; 1 lets it go). Every plugin's
    // zoom counts, multiplied. No camera is touched: neither its place, its own field of view, nor which has the view.
    // Empty, or why not.
    virtual std::string camera_zoom(std::string_view /*plugin*/, float /*scale*/) { return unavailable; }
    // The view the game draws moved by `offset`, metres along its camera's own right, up and back, while the plugin asks
    // (reskate.camera.shift: every tick; all 0 lets it go). Every plugin's shift counts, added. No camera is touched, as
    // with camera_zoom. Empty, or why not.
    virtual std::string camera_shift(std::string_view /*plugin*/, const std::array<float, 3>& /*offset*/) { return unavailable; }
    // Holds the skater where it is (noclip, with no input), while any plugin asks.
    virtual std::string freeze(std::string_view /*plugin*/, bool) { return unavailable; }
    // The local skater's sounds as on the surface a physics material word names, wherever it is, in the
    // sound's material fields `fields` (bit i: field i + 1); nothing: each surface its own. One plugin at a time.
    virtual std::string skater_surface_sound(std::string_view /*plugin*/, std::optional<std::uint32_t>, std::uint32_t /*fields*/ = ~0U) {
        return unavailable;
    }
    // The local skater's board sounds while it is in the air (the bearings spinning, a flick): quiet while any plugin asks
    // (on false), the game's own once none does; with flicks, a flick's sound still plays (unless another plugin asks
    // for none).
    virtual std::string skater_air_sounds(std::string_view /*plugin*/, bool /*on*/, bool /*flicks*/ = false) { return unavailable; }
    // The local skater's footsteps as they walk: quiet while any plugin asks (on false), the game's own once none does.
    virtual std::string skater_foot_sounds(std::string_view /*plugin*/, bool /*on*/) { return unavailable; }
    // The game's own background sounds (Extension/World/ambience.h): quiet while any plugin asks (on false), the game's own
    // once none does.
    virtual std::string ambience_sounds(std::string_view /*plugin*/, bool /*on*/) { return unavailable; }
    // The local board's bushings in turns, quiet while any plugin asks.
    virtual std::string skater_bushing_sounds(std::string_view /*plugin*/, bool /*on*/) { return unavailable; }
    // ---- the session's authority (plugins' server copies) --------------------------------------------
    // Drops a player from the session; a chat line to everyone; one to one player (a dedicated
    // server's only: a lobby has no private chat); moves a player's skater (their game does the move).
    virtual std::string kick(std::uint64_t, std::string_view /*why*/) { return unavailable; }
    virtual std::string announce(std::string_view /*plugin*/, std::string_view) { return unavailable; }
    virtual std::string tell(std::string_view /*plugin*/, std::uint64_t, std::string_view) { return unavailable; }
    virtual std::string move_player(std::uint64_t, const Vec3&) { return unavailable; }
    // Bans a player by SteamID64, connected or not (a dedicated server's only); lifts a ban.
    virtual std::string ban(std::uint64_t) { return unavailable; }
    virtual std::string unban(std::uint64_t) { return unavailable; }
    // A player's permissions, true where they may: what the server holds for them now, or nothing
    // for one it cannot hold any for. Applying makes them exactly these.
    struct Permissions {
        bool noclip = true, nobail = true, boosts = true, tuning = true, objects = true, ollies = true;
    };
    virtual std::optional<Permissions> permissions(std::uint64_t) { return std::nullopt; }
    virtual std::string apply_permissions(std::string_view /*plugin*/, std::uint64_t, const Permissions&) { return unavailable; }
    // A player's role on a dedicated server (data/roles.json): its name, its rank (0 to 1000), and
    // whether it gives any of the server's commands. Nothing for a player with no role, nor where
    // there are no roles (a lobby's host).
    struct Role {
        std::string name;
        int rank{};
        bool staff{};
    };
    virtual std::optional<Role> role(std::uint64_t) { return std::nullopt; }
    // A dedicated server's park mods (server.parks): those it has set up, whether each fits the map
    // running now and is spawned (its objects, and minutes left; 0 until removed). Spawning one (for
    // `minutes`, 0 until removed) or removing it goes as the server's own park-mod does.
    struct ServerPark {
        std::string name, map;
        bool here{}, spawned{};
        std::size_t objects{};
        unsigned minutes_left{};
    };
    virtual std::vector<ServerPark> server_parks() { return {}; }
    virtual std::string spawn_park(std::string_view /*plugin*/, std::string_view /*name*/, unsigned /*minutes*/) { return unavailable; }
    virtual std::string remove_park(std::string_view /*plugin*/, std::string_view /*name*/) { return unavailable; }
    // Cards and polls on players' screens (a dedicated server's only): each player's own, shown over
    // the server's announcement or vote until it ends, then the server's again. `players` empty is
    // everyone on the server now. A card is up for `seconds` (0: long enough to read). A poll has
    // 2 to max_vote_answers answers and runs `seconds` (0: the server's poll time); it is one card
    // with one `id` for all its players, and closes for each when they answer. A newer poll for a
    // player replaces theirs. What each player did comes back from take_poll_news.
    virtual std::string server_card(std::string_view /*plugin*/, const std::vector<std::uint64_t>& /*players*/, std::string_view /*text*/,
                                    unsigned /*seconds*/) {
        return unavailable;
    }
    virtual std::string server_poll(std::string_view /*plugin*/, const std::vector<std::uint64_t>& /*players*/, std::string_view /*question*/,
                                    const std::vector<std::string>& /*answers*/, unsigned /*seconds*/, std::uint32_t& /*id*/) {
        return unavailable;
    }
    // Closes a poll of the plugin's for everyone it is still open for.
    virtual std::string server_poll_close(std::string_view /*plugin*/, std::uint32_t /*id*/) { return unavailable; }
    // A player answered a plugin's poll (`answer` from 1, its text), or it closed for them unanswered
    // (`answer` 0, and why: "timeout", "left", "replaced" or "closed").
    struct PollNews {
        std::string plugin;
        std::uint32_t id{};
        std::uint64_t player{};
        std::size_t answer{};
        std::string text, why;
    };
    virtual std::vector<PollNews> take_poll_news() { return {}; }
    // One player hidden from others (a dedicated server's only): `skater` takes them out of those
    // players' games altogether (skater, name, objects, voice and sound, as if they had left);
    // without it, only their voice and/or sound is held back. `viewers` empty is everyone on now
    // but the target. Refused while the target shares a party or a throwdown with one of them.
    // Showing them again (`viewers` empty: everyone the plugin hid them from) sends their outfit,
    // poses and objects anew.
    struct Hiding {
        bool skater = true, voice = true, sound = true;
    };
    virtual std::string server_hide(std::string_view /*plugin*/, std::uint64_t /*target*/, const std::vector<std::uint64_t>& /*viewers*/,
                                    const Hiding&) {
        return unavailable;
    }
    virtual std::string server_unhide(std::string_view /*plugin*/, std::uint64_t /*target*/, const std::vector<std::uint64_t>& /*viewers*/) {
        return unavailable;
    }
    // ---- skater.animation: clips on the local skater's body (Extension/Skater/skater_animation.h) ------
    // One plugin plays at a time; none while a throwdown runs. A replacement plays when the game does
    // `trick` ("kickflip") with that pop ("" any, "low", "mid", "high"); a null clip takes it away.
    using ClipRef = std::shared_ptr<const anim_studio::Clip>;
    // The game's own animations (Extension/AnimationStudio/game_clips.h): the names containing `containing`
    // (lower case), at most `most`; and one read as a clip. Empty, and why, while they are still read or
    // when that one is not a clip on the skater's rig.
    virtual std::vector<std::string> game_clip_names(std::string_view /*containing*/, std::size_t /*most*/, std::string& why) {
        why = unavailable;
        return {};
    }
    virtual ClipRef game_clip(std::string_view /*name*/, std::string& why) {
        why = unavailable;
        return nullptr;
    }
    // The stance a clip of the skater stands in at its first frame (true: goofy), from the skeleton the
    // game's clips are read with; empty when it cannot be told, or before the game's animations are read.
    virtual std::optional<bool> clip_goofy(const ClipRef&) { return std::nullopt; }
    // The clip mirrored for the other stance (game_clips.h Library::mirror), or empty and why.
    virtual ClipRef mirror_clip(const ClipRef&, std::string& why) {
        why = unavailable;
        return nullptr;
    }
    // `at`: seconds into the clip it starts from; `paused`: held there (seek and pause move it).
    virtual std::string play_clip(std::string_view /*plugin*/, ClipRef, float /*speed*/, float /*blend*/, bool /*loop*/, float /*at*/, bool /*paused*/,
                                  bool /*floor*/) {
        return unavailable;
    }
    virtual void stop_clip(std::string_view /*plugin*/) {}
    virtual void seek_clip(std::string_view /*plugin*/, float /*seconds*/) {}
    virtual void pause_clip(std::string_view /*plugin*/, bool /*paused*/) {}
    virtual std::optional<float> clip_time(std::string_view /*plugin*/) { return std::nullopt; }
    virtual bool clip_playing(std::string_view /*plugin*/) { return false; }
    // Who sees a pose, a carry or a reach of the local skater (Extension/Skater/skater_animation.h
    // Shown): everyone, only the other players (sent, not drawn), or only this player (drawn, not sent).
    enum class Shown : std::uint8_t { everyone, others, me };
    // An arm of the local skater reaching (Extension/Skater/arm_reach.h): its hand joint to `at` in the
    // world, turned to `rotation` when given, `weight` of the way; held 0.3 s, set every tick. One
    // plugin at a time; none ends that plugin's. Empty when done, else why not.
    struct Reach {
        bool left{};
        Vec3 at{};
        std::optional<std::array<float, 4>> rotation;
        float weight{1};
        Shown shown{};
    };
    virtual std::string skater_reach(std::string_view /*plugin*/, std::optional<Reach>) { return unavailable; }
    // Something held out in the local skater's hands and aimed (Extension/Skater/carry.h): its front
    // to `front` in the world, pointing as `aim` says (its -Z the way it points); held 0.3 s, set every
    // tick. One plugin at a time; none ends that plugin's. Empty when done, else why not.
    struct Carry {
        bool left{}, both{};
        Vec3 front{};
        Vec3 support{}; // with both: the other hand moved from where it takes the item, in the item's frame
        bool exact{};   // the front held at `front` itself, not on the aim's own sweep
        std::optional<Vec3> look_at; // the face turned to look at this point
        float look_weight{1};        // how far of the way to look_at (0 to 1)
        std::array<float, 4> aim{0, 0, 0, 1};
        Vec3 front_from_grip{};
        // Worn on the hand: the item's rotation in the hand joint's frame, and its grip from the hand joint.
        std::optional<std::pair<std::array<float, 4>, Vec3>> worn;
        // With both: the other hand's grip, the same way (it is turned on the item, its grip at the support point).
        std::optional<std::pair<std::array<float, 4>, Vec3>> support_worn;
        float weight{1}, crouch{}, hunch{}, twist{1}, hips{0.25f}, turn{}, step{}, step_phase{};
        float hand_out{0.24f}, body_room{0.24f}; // (Extension/Skater/carry.h Goal's)
        Vec3 elbow{0.8f, 0.45f, 0.35f};
        std::optional<Vec3> support_elbow;
        float head{1};
        bool still{}, push_straightens{};
        Shown shown{};
    };
    virtual std::string skater_carry(std::string_view /*plugin*/, std::optional<Carry>) { return unavailable; }
    // Joints of the local skater turned (in their own frame) and scaled on top of the animation, in
    // the pose drawn and sent (Extension/Skater/skater_animation.h pose) or one of them (`shown`); held
    // 0.3 s, so set every tick; empty ends it. One plugin at a time.
    struct JointOffset {
        std::uint16_t joint{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        Vec3 scale{1, 1, 1}; // each of its own axes
        Vec3 offset{}; // added to its position, in its parent's frame
        std::optional<pose_place::Place> place; // set instead of added, after the above
        std::optional<Vec3> scale_to;           // its scale set to this, not multiplied
        bool keep_children{};                   // its children stay where they were in the world
    };
    // The joints come in the order they are posed in (pose_place::order).
    // `still`: the game's animation is held under the pose (the body as it stood when the pose first
    // asked), so none of the game's idle moves a joint the pose leaves alone.
    virtual std::string skater_pose(std::string_view /*plugin*/, const std::vector<JointOffset>&, float /*weight*/, Shown /*shown*/, bool /*still*/ = false) {
        return unavailable;
    }
    // Where a hand joint of the local skater is in the world, as last evaluated (after any reach).
    struct HandPlace {
        Vec3 position{};
        std::array<float, 4> rotation{0, 0, 0, 1};
    };
    virtual std::optional<HandPlace> skater_hand(bool /*left*/) { return std::nullopt; }
    // Where a joint (0..394) of a skater is in the world: player 0 the local skater as its pose was
    // last evaluated, else another player's as the session draws it. Asking keeps it read for two
    // seconds, so the first ask comes back empty.
    struct JointPlace {
        Vec3 position{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        float scale{1};
    };
    virtual std::optional<JointPlace> skater_joint(std::uint64_t /*player*/, std::uint16_t /*joint*/) { return std::nullopt; }
    // The local skater's whole pose as the game animated it in its last update, before anything of a
    // plugin's: 10 floats a joint (scale x y z, rotation x y z w, position x y z, each joint in its
    // parent's frame: a clip file's joint). Empty without a skater, and on the first ask: asking keeps it
    // read for two seconds.
    virtual std::vector<float> skater_local_pose() { return {}; }
    // The same pose as it last went to the renderer: after the game's body physics, before a plugin's pose.
    virtual std::vector<float> skater_drawn_pose() { return {}; }
    // The physics tuning's values, as the trainer has them (Extension/Trainer/trainer.h): read,
    // found by words, and set over the player's own while the plugin keeps them (never saved).
    struct Tuning {
        std::string id, label, group, kind; // kind: number, integer, flag, multiplier
        double value{}, stock{};
        std::string tuner; // the plugin whose value it is, if any
    };
    virtual std::optional<Tuning> tuning(std::string_view /*id*/, std::string& why) {
        why = unavailable;
        return std::nullopt;
    }
    virtual std::vector<Tuning> find_tuning(std::string_view /*text*/, std::size_t /*most*/) { return {}; }
    virtual std::string tune(std::string_view /*plugin*/, std::string_view /*id*/, std::optional<double> /*value*/) { return unavailable; }
    // The plugin's preset held in the trainer (trainer::plugin_preset): no values lets go. Empty when done, else why not.
    virtual std::string trainer_preset(std::string_view /*plugin*/, std::string_view /*name*/,
                                       std::optional<std::map<std::string, double, std::less<>>> /*values*/) { return unavailable; }
    virtual std::string replace_trick(std::string_view /*plugin*/, std::string /*trick*/, std::string /*pop*/, ClipRef, float /*speed*/) {
        return unavailable;
    }
    // Records the skater's pose for so many seconds; the clip comes from take_recording once done.
    virtual std::string record_clip(std::string_view /*plugin*/, float /*seconds*/) { return unavailable; }
    virtual ClipRef take_recording(std::string_view /*plugin*/) { return nullptr; }
    // The game's name for the trick the skater is doing now ("kickflip"), or empty.
    virtual std::string current_trick() { return {}; }
    // ---- outfit: items worn over the local skater's outfit (Extension/Skater/outfit_overlay.h) ----------
    struct OutfitSlot {
        std::string name, item;
        std::vector<float> parameters;
    };
    virtual std::string outfit_set(std::string_view /*plugin*/, std::string_view /*slot*/, std::string_view /*item*/, std::vector<float>, bool) {
        return unavailable;
    }
    virtual void outfit_clear(std::string_view /*plugin*/, std::string_view /*slot, empty: all*/) {}
    virtual std::string outfit_find(std::string_view) { return {}; }
    virtual std::vector<OutfitSlot> outfit_slots() { return {}; }
    virtual std::string outfit_status() { return unavailable; }
    // What the skater wears now (the selected preset): `slot` the kind of item ("Headwear", "Top", ...,
    // "Shoes", in the order worn from head to foot; clothes and accessories only), or the board's part
    // ("Deck", "Grip tape", "Grip cutout", "Trucks", "Wheels").
    struct WornItem {
        std::string slot, item, title;
    };
    virtual std::vector<WornItem> outfit_worn() { return {}; }
    // Items worn on top of the outfit (outfit_overlay::set_layers): the plugin's list replaced; empty
    // takes them off. Empty when taken, else why not.
    virtual std::string outfit_on_top(std::string_view /*plugin*/, std::vector<std::string> /*items*/) { return unavailable; }
    struct OnTop {
        std::vector<std::string> items, worn;
        std::string note;
    };
    virtual OnTop outfit_on_top_state(std::string_view /*plugin*/) { return {}; }
    // What this PC shows in place of other players' items it does not have (their cosmetics mods;
    // Extension/Multiplayer/Remote/stand_ins.h): `items` the ones that may stand in (empty: every
    // installed item that fits), the first that fits or one at random, on the skater, the board or
    // both. nullopt: the game's defaults again. Empty when set, else why not.
    struct StandIns {
        bool random{};
        int parts{}; // 0 both, 1 skater, 2 board
        std::vector<std::string> items;
        std::vector<std::string> exclude; // never to stand in: names, or a name's start and "*"
        std::uint32_t seed{};
    };
    virtual std::string outfit_stand_ins(std::string_view /*plugin*/, std::optional<StandIns>) { return unavailable; }
    virtual std::vector<WornItem> board_parts() { return {}; }
    // An item's title as the game shows it (its catalog's, the one an item grid showed, or its key
    // made readable).
    virtual std::string item_title(std::string_view key) { return std::string(key); }
    // ---- board: what is drawn of the local skateboard (Extension/Skater/board_pose.h) ------------------
    struct BoardBone {
        Vec3 position{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        Vec3 scale{1, 1, 1};
    };
    virtual std::optional<std::array<BoardBone, 16>> board_bones() { return std::nullopt; }
    virtual std::string board_set(std::string_view /*plugin*/, int, const BoardBone&, bool /*world*/) { return unavailable; }
    // The whole local board drawn with its deck's mount at a place, `weight` of the way from where the game has
    // it (Extension/Skater/skater_animation.h board_mount): in the world, or in the skater's placement frame.
    // Held 0.3 s; nothing ends it. One plugin at a time.
    struct BoardMount {
        Vec3 position{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        bool with_skater{};
        float weight{1};
        // Bones under the deck's mount (3 to 15) placed in their parent's frame while the board is mounted;
        // the others ride the deck as they stood when the board was taken.
        struct Bone {
            int bone{};
            std::optional<Vec3> position;
            std::optional<std::array<float, 4>> rotation;
        };
        std::vector<Bone> bones;
    };
    virtual std::string board_mount(std::string_view /*plugin*/, std::optional<BoardMount>) { return unavailable; }
    // `everyone`: hidden from the other players too, not only on this screen.
    virtual std::string board_hide(std::string_view /*plugin*/, int, bool /*everyone*/) { return unavailable; }
    virtual void board_clear(std::string_view /*plugin*/, int /*bone, -1: all*/) {}
    // A size held on a bone of the local board over its animation (board_pose.h scale); none: it ends.
    virtual std::string board_scale(std::string_view /*plugin*/, int /*bone*/, std::optional<Vec3>) { return unavailable; }
    // `variant`: of the plugin's own mod; empty for the one in play (board_pose.h).
    virtual void board_park(std::string_view /*plugin*/, std::vector<int>, std::string_view /*variant*/) {}
    virtual std::string board_toss(std::string_view /*plugin*/, std::vector<int>, const Vec3&, const Vec3&, float) { return unavailable; }
    // How the boards are fitted (board_pose.h fit), `variant` as for board_park; none: that fit ends.
    struct BoardFit {
        bool plates{};
        float axle = 1.0f;
    };
    virtual std::string board_fit(std::string_view /*plugin*/, std::optional<BoardFit>, std::string_view /*variant*/) { return unavailable; }
    // The shader parameters of a part of the local board (Extension/Customization/board_material.h):
    // part 0 the deck, 1 its grip, 2 the trucks, 3 the wheels. `type` is "colour", "number",
    // "integer", "switch" or "other"; `value` a colour's three channels or a number in [0], and
    // `integer` an integer's or a switch's. None without a board.
    struct BoardParameter {
        std::uint64_t key{};
        std::string type;
        std::array<float, 3> value{};
        std::int32_t integer{};
        // Declared by the equipped item's mod (reskate-materials.json) and not held by the material
        // yet: `value` is the default its shader has; set_parameter adds it.
        bool inherited{};
    };
    virtual std::optional<std::vector<BoardParameter>> board_parameters(int /*part*/, bool /*preview*/ = false) { return std::nullopt; }
    // A colour (`colour`, all three) or a number (value[0]) held there until cleared; empty when held.
    virtual std::string board_set_parameter(std::string_view /*plugin*/, int /*part*/, std::uint64_t, std::array<float, 3>, bool /*colour*/, bool /*preview*/ = false) {
        return unavailable;
    }
    // Part -1: every part; no key: every key.
    virtual void board_clear_parameter(std::string_view /*plugin*/, int /*part*/, std::optional<std::uint64_t>, bool /*preview*/ = false) {}
    // ---- variants: of the plugin's own mod (Engine/Vfs/mod_list.h Variants) -----------------------------
    struct VariantState {
        std::vector<std::string> installed; // its "order" first
        std::string chosen;                 // empty: none was
        std::string in_play;                // empty: none of them is in the game
        bool together{};                    // all of them are, and `in_play` is the one of the player's board (board_shapes.h)
    };
    // Empty when the mod declares no variants.
    virtual std::optional<VariantState> variants(std::string_view /*plugin*/, const std::filesystem::path& /*package*/) { return std::nullopt; }
    // The variant saved as the mod's choice, and (now) the mods applied again and the level loaded
    // again with it; without now, it only waits for the next launch.
    virtual std::string choose_variant(std::string_view /*plugin*/, const std::filesystem::path& /*package*/, std::string_view /*variant*/,
                                       bool /*now*/ = true) {
        return unavailable;
    }
    // ---- the skater's physics -----------------------------------------------------------------------
    virtual SkaterNews take_skater_news() { return {}; }
    virtual std::optional<Vec3> board_velocity() { return std::nullopt; }
    // Its spin in that step: angular velocity in the world, radians a second.
    virtual std::optional<Vec3> board_spin() { return std::nullopt; }
    virtual std::optional<SlamNews> last_slam() { return std::nullopt; }
    // Every physics step since the last tick (kept once asked for: at most 512).
    virtual std::vector<PhysicsStep> take_physics_steps() { return {}; }
    // The skater's x-ray ready while any plugin asks (Extension/Skater/xray.h); d:skeleton draws it.
    virtual std::string xray(std::string_view /*plugin*/, bool) { return unavailable; }
    // The local skater not drawn on this screen while any plugin asks (Extension/Skater/xray.h).
    virtual std::string hide_skater(std::string_view /*plugin*/, bool) { return unavailable; }
    // skate.'s bottom left HUD hidden while any plugin asks; false keeps the plugin ready to hide it.
    virtual std::string hud_corner(std::string_view /*plugin*/, bool) { return unavailable; }
    // A plugin's own line shown in skate.'s score HUD at the bottom left while it sets it again within
    // 500 ms, display only (it never counts); nullopt clears it. One plugin's line at a time; never in
    // a multiplayer session, a throwdown or match, a challenge or activity, the replay editor or a
    // menu, and it yields to skate.'s own line and to a hidden corner (Extension/UI/score_line_hud.h).
    virtual std::string score_line(std::string_view /*plugin*/, const std::optional<ScoreLine>&) { return unavailable; }
    // The game run at `speed` (0.05 to 1; 1 drops the ask) while it is the slowest asked; never in a
    // multiplayer session. And the speed it runs at for plugins now.
    virtual std::string game_speed(std::string_view /*plugin*/, float) { return unavailable; }
    virtual float game_speed_now() { return 1; }
    // The local skater's launches out of `from` ("grind", "ollie", "no_comply" or "boneless") from
    // now on (Extension/Skater/launches.h); empty: the game's own. One plugin a kind at a time. Every
    // launch comes back from take_launches.
    virtual std::string shape_launch(std::string_view /*plugin*/, std::string_view /*from*/, std::optional<LaunchShape>) { return unavailable; }
    virtual std::vector<LaunchNews> take_launches() { return {}; }
    // The skater carried up to a speed (m/s, 0 off) for the next 300 ms, eased down to it with may_slow.
    virtual std::string cruise(std::string_view /*plugin*/, float /*speed*/, bool /*may_slow*/) { return unavailable; }
    // The board's velocity set (or `add`ed to) by the next physics step with the skater on its board,
    // within 500 ms. hold_steps (a set one, off the board): set again for that many physics steps after the first,
    // gravity taken off each; spin (world axis times rad/s): the first step turns the skater about its middle too.
    struct VelocityOptions {
        std::uint32_t hold_steps{};
        std::optional<Vec3> spin;
    };
    virtual std::string set_velocity(std::string_view /*plugin*/, const Vec3& /*velocity*/, bool /*add*/, const VelocityOptions& /*options*/) {
        return unavailable;
    }
    // The skater and its board moved as one rigid piece by the next physics step, within
    // 250 ms: a point p goes to turn * (p - from) + to (turn a proper rotation, row-major), velocities
    // and spins turned with it. Nothing is made anew, as teleport does. The options as a doorway's of the same names:
    // bail_grace_ms, level_out (the half-life, s; 0 none), airborne (the warp leaves the skater in the air).
    struct WarpOptions {
        std::uint32_t bail_grace_ms{};
        float level_out{};
        bool airborne{};
    };
    virtual std::string warp(std::string_view /*plugin*/, const std::array<float, 9>& /*turn*/, const Vec3& /*from*/, const Vec3& /*to*/,
                             const WarpOptions& /*options*/) {
        return unavailable;
    }
    // The skater this plugin holds (freeze) flown at `velocity` (m/s, in the world) for the next 300 ms;
    // nothing: let go of, hovering as held.
    virtual std::string fly(std::string_view /*plugin*/, std::optional<Vec3> /*velocity*/) { return unavailable; }
    // This plugin asked for the skater held (freeze) and the game has it held now.
    virtual bool skater_held(std::string_view /*plugin*/) { return false; }
    // Flip tricks in the air turn at `factor` times their speed for the next 300 ms (1 ends it).
    virtual std::string flip_speed(std::string_view /*plugin*/, float /*factor*/) { return unavailable; }
    // What of the pad the game does not see (reskate.input.hide): the triggers, the left stick's
    // sideways while grinding, the right stick, the stick clicks, and buttons (XInput's bits; never
    // Start, which stays the player's way to the pause menu); and chords (pad_hide.h's bits): a
    // chord's button pressed while the rest of it is held, until it is let go of (Start too: alone it
    // reaches the game).
    struct PadHidden {
        bool left_trigger{}, right_trigger{}, left_x_grinding{}, right_stick{}, left_stick_click{}, right_stick_click{};
        std::uint16_t buttons{};
        std::array<std::uint32_t, 4> chords{};
    };
    virtual std::string hide_pad(std::string_view /*plugin*/, const PadHidden&) { return unavailable; }
    // A camcorder look over the game's picture (reskate.screen.look; Extension/UI/Overlay/screen_look.h
    // says what each is) for the next 300 ms; empty ends it. One plugin at a time.
    struct ScreenLook {
        float bend{}, fov{60}, age{};
        float edge_blur{}, edge_start{0.45f}; // soft towards the edges: how much (0 none), and from how far out
        bool bars{}, hood{}, grade{}, soft{}, scanlines{}, grain{}, dropouts{}, head_switching{}, tracking{}, smear{}, iris{};
        // How strongly each of these is drawn while on, 0..1 (strengths = {grade = 0.6, ...}; 1 when not given).
        float bars_strength{1}, hood_strength{1}, grade_strength{1}, soft_strength{1}, scanlines_strength{1}, grain_strength{1},
            dropouts_strength{1}, head_switching_strength{1}, smear_strength{1};
        double rolling{-1};
        // tone = {dark, bright, curve, noise}: the picture by its brightness alone, between two colours.
        bool tone{};
        std::array<float, 3> tone_dark{}, tone_bright{1, 1, 1};
        float tone_curve{1}, tone_noise{};
        std::array<std::string, 5> text;
    };
    virtual std::string screen_look(std::string_view /*plugin*/, std::optional<ScreenLook>) { return unavailable; }
    // The plugin's own pixel shader over the game's picture (reskate.screen.shader; Extension/UI/Overlay/screen_shader.h):
    // `file` its path in the package, `bytes` its content as checked (screen_shader::check_file), `values` the numbers
    // it is given, `layer` its place among the plugins' screen shaders on (lower drawn first). None: the plugin's ends.
    // Empty, or why it is not drawn.
    struct ScreenShader {
        std::string file;
        std::shared_ptr<const std::string> bytes;
        screen_shader::Kind kind{};
        std::array<float, screen_shader::value_count> values{};
        int layer{};
    };
    virtual std::string screen_shader(std::string_view /*plugin*/, std::optional<ScreenShader>) { return unavailable; }
    // The plugin's own pixel shader in the game's lit picture of the world, before its UI (reskate.world.shader;
    // Extension/UI/Overlay/world_shader.h): as ScreenShader, whether the ground heights are measured for it, and whether
    // the local skater's body coordinates are drawn for it, and the room for its data (bytes). On until none. Empty, or
    // why it is not drawn.
    struct WorldShader {
        std::string file;
        std::shared_ptr<const std::string> bytes;
        screen_shader::Kind kind{};
        std::array<float, screen_shader::value_count> values{};
        bool heights{};
        bool body{};
        bool view{};       // camera view planes & jitter (reskate_view, reskate_jitter) without the body GPU pass
        std::size_t data_most{screen_shader::world_data_most_bytes};
        int layer{};
        bool memory{}; // what it writes through SV_Target1 kept for it, read back next frame (t7)
        bool sun_shadow{}; // the game's picture of the sun's shadows given to it (t12)
        bool menus{};      // drawn while a game menu is open over the level in play too
        // Objects of the plugin it follows: each one's id and where in the data (float4s) its place goes.
        std::vector<std::pair<std::uint32_t, std::size_t>> follow;
    };
    virtual std::string world_shader(std::string_view /*plugin*/, std::optional<WorldShader>) { return unavailable; }
    // The plugins' shaders on (reskate.world.shaders, reskate.screen.shaders), in the order they are drawn: whose, its
    // file, its layer, its average time a frame on the GPU once known, and whether it is "compiling", "ready",
    // "refused" or "off" (the player turned it off in the menu: still on for the plugin, not drawn).
    struct ShaderLayer {
        std::string plugin, file;
        int layer{};
        std::optional<double> cost_ms;
        std::string state;
    };
    virtual std::vector<ShaderLayer> world_shaders() { return {}; }
    virtual std::vector<ShaderLayer> screen_shaders() { return {}; }
    // Its data (float4s, within its room; none: none; with `at`, the float4s from that one on, the rest kept), where its
    // near distance is measured (for 300 ms), and its average time a frame on the GPU (milliseconds), once known.
    virtual std::string world_shader_data(std::string_view /*plugin*/, std::shared_ptr<const std::string>, std::optional<std::size_t> /*at*/) {
        return unavailable;
    }
    virtual void world_shader_anchor(std::string_view /*plugin*/, std::optional<Vec3>) {}
    virtual std::optional<double> world_shader_cost(std::string_view /*plugin*/) { return std::nullopt; }
    // The world shader's clock (its reskate_clock.x): seconds, from 0 again every 1000.
    virtual double world_shader_clock() { return 0; }
    // Another view of the world, drawn by the game each frame beside its own and given to the plugins' world shaders
    // as a picture (reskate.world.view; Extension/Rendering/world_views.h): a camera of the plugin's own, or the game's
    // camera of each frame carried through a rigid move (a point p goes to to + rotation * (p - from)): what is seen
    // through a doorway to somewhere else, or in a mirror's place. Held 300 ms, so said every tick; `world_view_slots` of
    // them at once, among all plugins. Empty, or why it is not drawn.
    struct WorldView {
        bool through{};                     // the game's camera, carried through the move below
        std::array<float, 16> pose{};       // otherwise the plugin's camera: rows right, up, back and position
        float fov{};                        // and its vertical field of view in degrees (0: the game's camera's)
        Vec3 from{}, to{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        bool clipped{};                     // only what is in front of a plane is drawn: the one through
        Vec3 clip_point{}, clip_normal{};   // clip_point, whose normal points at what is drawn
        bool clip_strict{};                 // brought out to the opening's farthest point, not the view's nearest
        float scale{0.5f};                  // its picture's size against the game's own
        bool opening{};                     // a view through a move takes in only the opening at `to`: its half width
        Vec3 opening_right{}, opening_up{}; // and half height there, as vectors
        float shadows{1};                   // how far its sun shadows reach against the game's own view's (0: none)
        bool seen_through{true};            // particles, glass and flares are drawn in it
        std::uint32_t keep_ms{5000};        // its texture kept this long after it was last drawn
        bool depth{};                       // its depth given to the world shaders beside its picture
    };
    static constexpr int world_view_slots = 2; // views among all plugins at once, places 1 to this (shared: one plugin's at a time)
    virtual std::string world_view(std::string_view /*plugin*/, int /*slot*/, std::optional<WorldView>) { return unavailable; }
    // "off", "waiting" (asked for, no picture yet), "drawn" or "refused" (and why); its picture's size, and how old
    // the newest one is (ms; -1 without one).
    struct WorldViewState {
        std::string state{"off"}, why;
        int width{}, height{};
        double age_ms{-1};
        bool fitted{}; // drawn of its opening alone now, not whole
        bool depth{};  // with its depth
    };
    virtual WorldViewState world_view_state(std::string_view /*plugin*/, int /*slot*/) { return {}; }
    // Two doorways linked to each other, for 300 ms a call (Extension/World/doorways.h); none ends them.
    struct Doorway {
        Vec3 point{}, normal{}, right{};
        float half_width{}, half_height{};
        float least_out{}, most_out{};
        // (behind.generation 0: none) A guarded collision copy of the plugin instance behind_owner's, solid behind this
        // end's surface while the skater goes into it (doorways::End::behind_world).
        std::uint64_t behind_owner{};
        owned_body::Handle behind{};
    };
    struct DoorwayOptions {
        bool holes{true}, floor_fall{false}, room_check{true}, exact{false};
        float floor_angle{30.0f}, level_out{0.0f};
        std::uint32_t reenter_ms{150}, exit_solid_ms{600}, camera_hold_ms{0}, bail_grace_ms{0};
        float loop_gain{1.0f}, exit_centring{0.0f}, exit_margin{0.1f};
        bool unstick{false}, keep_floor{false}, keep_loaded{false}, carry{true}, objects{false};
    };
    virtual std::string doorways(std::string_view /*plugin*/, std::optional<std::array<Doorway, 2>>, const DoorwayOptions&) { return unavailable; }
    struct DoorwayState {
        bool held{}, holes{};
        std::uint32_t crossings{};
        int last_from{};
        double last_ago_ms{-1};
        std::string why;
        bool carry{true};
    };
    virtual DoorwayState doorway_state(std::string_view /*plugin*/) { return {}; }
    // Whatever world views need made ready (the game's hooks), on ReSkate's own tick while a loaded plugin may ask for
    // views: their first one then costs that plugin's handler nothing more than any other.
    virtual void prepare_world_views() {}
    // A hand slaps the lens, while this plugin has the look.
    virtual std::string screen_slap(std::string_view /*plugin*/) { return unavailable; }
    // The skater bails as from a slam of `force` (0.5 to 3); not in a throwdown. While No Bail protects
    // the skater the wipeout is dropped, as any other is.
    virtual std::string wipeout(float /*force*/) { return unavailable; }
    // The game's skydive for a skater falling on foot; asked every tick.
    virtual std::string skydive() { return unavailable; }
    // ---- audio: plugins' own sounds, in a level ---------------------------------------------------------
    // Its id, or 0 when the plugin plays 8 already (or there is no level).
    virtual std::uint64_t play_sound(std::string_view /*plugin*/, SoundStart) { return 0; }
    virtual bool change_sound(std::string_view /*plugin*/, std::uint64_t, const SoundChange&) { return false; }
    virtual void stop_sound(std::string_view /*plugin*/, std::uint64_t) {}
    virtual bool sound_playing(std::string_view /*plugin*/, std::uint64_t) { return false; }
    // ---- input -------------------------------------------------------------------------------------
    // The flight keys and mouse only while the plugin's camera is shown; pads while the game has the
    // focus. Capture keeps the game from the controller too, for 250 ms a call (renewed each tick),
    // and only while the plugin's camera is shown.
    virtual std::optional<FlightInput> flight_input(std::string_view /*plugin*/) { return std::nullopt; }
    struct RailTarget { bool available{}, targeting{}; Vec3 direction{}; };
    virtual std::optional<RailTarget> rail_target() { return std::nullopt; }
    virtual std::string select_rail_target(std::string_view, std::optional<int>, bool) { return unavailable; }
    struct SkaterFrame { Vec3 position{}, forward{}; bool backwards{}, mirrored{}, fakie{}, basis{}; std::uint64_t serial{}; };
    virtual std::optional<SkaterFrame> skater_frame() { return std::nullopt; }
    // A read-only snapshot. Missing flags are unknown, not false; the trick remains the base flip.
    struct FlipState {
        std::uint32_t trick{};
        std::optional<bool> underflip_anim, underflip_state, underflip_window;
    };
    virtual std::optional<FlipState> flip_state() { return std::nullopt; }
    // `listed`: among the values the rider's animation graph lists, so whether it is an output is known.
    struct AnimationValue { std::string name; double value{}; bool boolean{}, output{}, listed{true}; };
    virtual std::vector<AnimationValue> animation_values() { return {}; }
    // The ones named, wherever the game keeps them: a name the graph does not list is looked for among every value
    // the game has (on `level`: what is found is a level's own). One the rider does not hold is left out.
    virtual std::vector<AnimationValue> animation_values(const std::vector<std::string>& /*names*/, std::string_view /*level*/) { return {}; }
    virtual std::string set_animation_value(std::string_view, double) { return unavailable; }
    virtual std::optional<bool> gameplay_option(std::string_view) { return std::nullopt; }
    virtual std::string hold_gameplay_option(std::string_view, std::string_view, std::optional<bool>) { return unavailable; }
    virtual std::optional<PadInput> gamepad(int /*controller*/ = -1) { return std::nullopt; }
    virtual std::string rumble_pad(std::string_view, float, float, unsigned) { return unavailable; }
    virtual std::string write_pad(std::string_view /*plugin*/, unsigned /*controller*/, std::optional<PadInput>) { return unavailable; }
    // The first controller (a radio first), or with device >= 0 that one (StickDevice::device).
    // Neither ever waits on Windows: a thread of ReSkate's reads the controllers.
    virtual std::optional<StickInput> joystick(int /*device*/ = -1) { return std::nullopt; }
    virtual std::vector<StickDevice> joysticks() { return {}; }
    virtual std::string capture_input(std::string_view /*plugin*/, bool) { return unavailable; }
    // A named action on a key or pad combo (controller_bindings.h's encoding); presses come back
    // from take_presses as (plugin, action), only while the game itself has the input.
    virtual std::string bind(std::string_view /*plugin*/, std::string_view, std::uint32_t) { return unavailable; }
    virtual std::vector<std::pair<std::string, std::string>> take_presses() { return {}; }
    // ---- viewmodel: a rigged, animated model in front of the camera (Extension/UI/Overlay/viewmodel.h) --
    // One plugin's at a time: the one that loaded it, until it unloads it or stops. Its file (.rsvm,
    // from contrib/viewmodel_export.py) and pictures are read in the background.
    virtual std::string viewmodel_load(std::string_view /*plugin*/, const std::filesystem::path& /*file*/, const std::vector<std::filesystem::path>& /*attachments*/ = {}) { return unavailable; }
    virtual std::string viewmodel_prepare(std::string_view /*plugin*/, const std::filesystem::path& /*file*/, const std::vector<std::filesystem::path>& /*attachments*/) { return unavailable; }
    virtual std::string viewmodel_activate_prepared(std::string_view /*plugin*/) { return unavailable; }
    virtual void viewmodel_unload(std::string_view /*plugin*/) {}
    struct ViewmodelInfo {
        std::string status;  // "loading", "ready" or "failed"
        std::string why;
        std::vector<std::pair<std::string, double>> clips; // name, seconds
        std::vector<std::string> bones;
        bool render_ready{};
        std::string prepared_status,prepared_why;
        bool prepared_ready{};
        std::string display_status,display_why;
    };
    virtual std::optional<ViewmodelInfo> viewmodel_info(std::string_view /*plugin*/) { return std::nullopt; }
    // Where and how it is drawn, for the next 300 ms (view space: x right, y up, z forward, metres).
    struct ViewmodelLook {
        struct Reflection {
            struct PortalView { Vec3 eye{}, forward{0,0,1}, up{0,1,0}, exit{}, normal{0,0,1}; };
            std::vector<PortalView> portal_views;
            Vec3 position{},normal{0,1,0},tint{1,1,1};
            std::vector<std::string> parts;
            float time{},distortion{.01f},strength{.6f},texture_scale{1};
        };
        std::optional<Reflection> reflection;
        struct Inset {
            Vec3 position{},forward{0,0,1},up{0,1,0};
            Vec3 centre{1,1,0},radius{.2f,.2f,0},projection_offset{};
            float fov{60},background_alpha{.35f};
            std::vector<std::string> hidden_bones,hidden_materials;
        };
        std::optional<Inset> inset;
        Vec3 offset{};
        float yaw{}, pitch{}, roll{}, fov{60};
        Vec3 light{-0.35f, 0.75f, -0.55f}, light_colour{1.0f, 0.96f, 0.9f}, sky{0.55f, 0.62f, 0.75f}, ground{0.32f, 0.29f, 0.26f};
        float ambient{0.6f}, brightness{1};
        std::array<float,3> fog{}, fog_colour{};
        std::vector<std::string> fog_exempt_parts;
        std::vector<std::pair<std::string, std::array<float, 12>>> transforms;
        std::vector<std::pair<std::string, float>> opacities;
        // Known visible surface points in view space, for matching the scene's depth projection.
        std::vector<std::array<float, 3>> depth_points;
        std::optional<std::array<float,12>> pose_transform;
        std::vector<std::pair<std::string,std::array<float,12>>> part_transforms;
        std::vector<std::string> hidden_parts;
        std::vector<std::pair<std::string,std::array<float,3>>> part_effects;
        std::vector<std::pair<std::string,std::array<float,3>>> material_colours;
        std::optional<std::array<float,3>> view_position, backdrop;
        std::array<float,3> view_forward{0,0,1}, view_up{0,1,0};
        float view_fov{60};
        bool scene_depth{};
        bool scene_clear{}; // caller verified this object is unobstructed with world queries
        std::optional<std::array<float, 3>> contact_position;
        std::array<float, 3> contact_normal{0,1,0};
        float contact_margin{0.08f};
        std::optional<std::array<float, 3>> world_position;
        std::array<float, 3> world_forward{0,0,1}, world_up{0,1,0};
    };
    virtual std::string viewmodel_show(std::string_view /*plugin*/, std::optional<ViewmodelLook>) { return unavailable; }
    struct ViewmodelDisplay {
        Vec3 position{},forward{0,0,1},up{0,1,0};
        std::string material;
        std::vector<Vec3> depth_points;
        bool live{},scene_clear{};
    };
    virtual std::string viewmodel_display(std::string_view,const std::filesystem::path&,std::optional<ViewmodelDisplay>) {return unavailable;}
    virtual std::string viewmodel_play(std::string_view /*plugin*/, std::string_view /*clip*/, bool /*loop*/, float /*speed*/, float /*fade*/, bool /*restart*/ = true) {
        return unavailable;
    }
    virtual void viewmodel_stop(std::string_view /*plugin*/) {}
    virtual std::string viewmodel_seek(std::string_view /*plugin*/, double /*seconds*/) { return unavailable; }
    struct ViewmodelState {
        std::string clip;
        double time{}, duration{};
        bool done{};
    };
    virtual std::optional<ViewmodelState> viewmodel_state(std::string_view /*plugin*/) { return std::nullopt; }
    struct ViewmodelBone {
        Vec3 position{}, x{}, y{}, z{};
    };
    virtual std::optional<ViewmodelBone> viewmodel_bone(std::string_view /*plugin*/, std::string_view /*bone*/) { return std::nullopt; }
    // ui.open_url: an https page the API checked, in the player's browser. Why not, or empty.
    virtual std::string open_url(std::string_view /*plugin*/, const std::string& /*url*/) { return unavailable; }
    // audio.game_mute: the game's sound muted while any plugin asks. Why not, or empty.
    virtual std::string game_mute(std::string_view /*plugin*/, bool /*muted*/) { return unavailable; }
    // Live TierManager graphics settings and per-monitor Windows HDR query (reskate.graphics).
    virtual bool graphics_apply_tier_setting(std::string_view /*plugin*/, std::string_view /*key*/,
                                             std::string_view /*value*/, std::string& /*error*/) { return false; }
    virtual std::string graphics_read_tier_setting(std::string_view /*key*/) { return {}; }
    virtual void graphics_request_tier_rebuild() {}
    virtual std::vector<std::string> graphics_presets() { return {"Low", "Medium", "High", "Ultra"}; }
    virtual bool graphics_monitor_windows_hdr(std::size_t /*monitor*/) { return false; }
    // Local co-op lifecycle, window layout, pad routing, and audio routing (plugin_api_splitscreen.cpp).
    struct SplitscreenMonitorInfo {
        std::size_t index{};
        std::string name;
        std::uint32_t width{};
        std::uint32_t height{};
        bool is_primary{};
    };
    virtual void splitscreen_enable(bool /*on*/) {}
    virtual bool splitscreen_is_enabled() { return false; }
    virtual void splitscreen_spawn_guest(std::uint32_t /*slot*/, std::uint32_t /*pad_slot*/) {}
    virtual void splitscreen_despawn_guest(std::uint32_t /*slot*/) {}
    virtual void splitscreen_despawn_all_guests() {}
    virtual bool splitscreen_is_guest_spawned(std::uint32_t /*slot*/) { return false; }
    virtual std::uint32_t splitscreen_active_guest_count() { return 0; }
    virtual std::uint32_t splitscreen_active_player_count() { return 1; }
    virtual bool splitscreen_is_guest() { return false; }
    virtual std::uint32_t splitscreen_guest_slot() { return 0; }
    virtual bool splitscreen_is_active() { return false; }
    virtual void splitscreen_dropout() {}
    virtual void splitscreen_teleport_guest_to_p1(std::uint32_t /*slot*/) {}
    virtual void splitscreen_set_verbose_logging(std::string_view /*plugin*/, bool /*on*/) {}
    virtual bool splitscreen_is_verbose_logging() { return false; }
    virtual void splitscreen_set_layout(std::string_view /*layout*/) {}
    virtual std::string splitscreen_get_layout() { return "horizontal"; }
    virtual std::size_t splitscreen_monitor_count() { return 1; }
    virtual std::vector<SplitscreenMonitorInfo> splitscreen_get_monitors_info() { return {}; }
    virtual void splitscreen_identify_monitors() {}
    virtual std::uint32_t splitscreen_get_primary_monitor() { return 0; }
    virtual std::uint32_t splitscreen_get_player_monitor(std::uint32_t /*slot*/) { return 0; }
    virtual void splitscreen_set_player_monitor(std::uint32_t /*slot*/, std::uint32_t /*monitor*/) {}
    virtual std::string splitscreen_get_monitor_layout(std::size_t /*monitor*/) { return "horizontal"; }
    virtual void splitscreen_set_monitor_layout(std::size_t /*monitor*/, std::string_view /*layout*/) {}
    virtual bool splitscreen_is_in_cas() { return false; }
    virtual std::uint32_t splitscreen_get_player_pad(std::uint32_t /*slot*/) { return 0; }
    virtual void splitscreen_set_player_pad(std::uint32_t /*slot*/, std::uint32_t /*pad*/) {}
    virtual bool splitscreen_is_pad_connected(std::uint32_t /*pad*/) { return false; }
    virtual bool splitscreen_is_guest_rumble() { return true; }
    virtual void splitscreen_set_guest_rumble(bool /*on*/) {}
    virtual void splitscreen_set_audio_mode(std::string_view /*mode*/) {}
    virtual std::string splitscreen_get_audio_mode() { return "full_both"; }
    virtual void splitscreen_set_audio_inverted(bool /*inverted*/) {}
    virtual bool splitscreen_is_audio_inverted() { return false; }
    // Everything a plugin holds of the game (its HUD hide, nametags, binds), when it stops.
    virtual void release(std::string_view /*plugin*/) {}
};

// "F7", "Ctrl+K", "Shift+Alt+1", "Space"; or a pad combo, "Pad.LB+Pad.RB", "Pad.A", "Pad.Up"...
// As controller_bindings.h encodes binds; 0 for a name that is not one.
std::uint32_t combo_of(std::string_view name);
// A physics state as plugins hear it: "riding", "air", "wipeout", "grinding", "off_board",
// "planted", "other" or "none".
const char* skater_state_name(std::uint32_t state);
}
