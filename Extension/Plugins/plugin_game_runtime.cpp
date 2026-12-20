#include "plugin_game_runtime.h"
#include "Extension/Input/native_input_source.h"
#include "Extension/Input/native_input_capture.h"
#include "Extension/Input/pad_output_publication.h"
#include "Extension/Input/native_menu_observation.h"
#include "Engine/Game/Input/plugin_input_policy.h"
#include "plugin_ui_values.h"
#include "Extension/Rendering/plugin_effects.h"
#include "Extension/Objects/placement_physics.h"
#include "Extension/Skater/skater_movement.h"
#include "Extension/World/ambience.h"
#include "Extension/World/sun.h"
#include "plugin_session_feed.h"
#include "plugin_content.h"
#include "plugin_font.h"
#include "Runtime/runtime_internal.h"
#include "plugin_ui.h"
#include "Engine/Game/World/park_rotation.h"
#include "Engine/Core/Json/json.h"
#include "Engine/Game/Input/controller_bindings.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Engine/Game/World/world_layer_catalog.h"
#include "Engine/Game/World/world_layer_types.h"
#include "Extension/Multiplayer/Hud/game_ui_state.h"
#include "Extension/UI/NativeMenu/native_menu.h"
#include "Extension/Splitscreen/splitscreen_service.h"
#include "Extension/Multiplayer/Hud/native_party.h"
#include "Extension/Skater/client_source_spawn.h"
#include "Extension/Skater/skater_animation.h"
#include "Extension/AnimationStudio/game_clips.h"
#include "Extension/Plugins/plugin_joystick.h"
#include "plugin_sound.h"
#include "Extension/Skater/skater_events.h"
#include "Extension/Skater/outfit_overlay.h"
#include "Extension/Skater/board_pose.h"
#include "Extension/Customization/board_material.h"
#include "Extension/Customization/board_shape_worn.h"
#include "Extension/Localization/text_overrides.h"
#include "Engine/Vfs/mod_catalog.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Engine/Core/Log/logging.h"
#include <atomic>
#include <mutex>
#include "Extension/Assets/live_mods.h"
#include "Extension/Skater/game_speed.h"
#include "Extension/Rendering/graphics_labels.h"
#include "held_tier_settings.h"
#include "Extension/Skater/launches.h"
#include "Extension/Skater/pad_hide.h"
#include "Engine/Game/Skater/first_person_cycle.h"
#include "Extension/Multiplayer/Hud/custom_nametags.h"
#include "Extension/Skater/xray.h"
#include "Extension/UI/hud_corner.h"
#include "Extension/ReplayKeyframes/replay_editor.h"
#include "Extension/UI/score_line_hud.h"
#include "Extension/Progression/challenge_attempts.h"
#include "Extension/Throwdowns/custom_modes.h"
#include "Extension/Throwdowns/throwdown_kit.h"
#include "plugin_camera.h"
#include "Extension/Multiplayer/Session/skater_copy.h"
#include "Extension/Multiplayer/Session/session.h"
#include "Extension/Multiplayer/Remote/stand_ins.h"
#include "Extension/Multiplayer/Remote/native_audio.h"
#include "Extension/Music/external_player.h"
#include "Extension/Music/game_listen_runtime.h"
#include "Extension/Music/game_mute.h"
#include "Extension/Music/music_inject.h"
#include "Extension/Music/music_listen_runtime.h"
#include "Extension/Music/spotify_station.h"
#include "Extension/Objects/ParkEditor/park_editor_runtime.h"
#include "Extension/Profile/local_profile_runtime.h"
#include "Extension/Settings/named_settings.h"
#include "Engine/Game/Settings/multiplayer_settings_lock.h"
#include "Extension/Skater/ai_skaters.h"
#include "Extension/Skater/no_bail.h"
#include "Engine/Game/Build/20260929/no_bail.h"
#include "Extension/Throwdowns/native_throwdowns.h"
#include "Extension/Throwdowns/throwdown_relay.h"
#include "Extension/Throwdowns/throwdown_debug_text.h"
#include "Extension/Trainer/trainer.h"
#include "Extension/Trainer/trainer_gamestate.h"
#include "Extension/Travel/local_location_travel.h"
#include "Extension/World/world_entities.h"
#include "Extension/World/owned_bodies.h"
#include "Extension/World/world_holes.h"
#include "Extension/World/traffic_vehicles.h"
#include "Extension/Skater/bone_cam.h"
#include "Extension/Skater/pad_flight.h"
#include "Extension/Skater/trick_feed.h"
#include "Extension/Skater/skater_push.h"
#include "Extension/Skater/trick_gestures.h"
#include "Extension/Skater/trick_rewrite.h"
#include "Extension/Throwdowns/throwdown_lab.h"
#include "Extension/Console/commands.h"
#include "Extension/Settings/local_gameplay_settings.h"
#include "Extension/Skater/physics_tuning.h"
#include "Extension/Skater/plant_search.h"
#include "Engine/Game/Multiplayer/session_competition.h"
#include "Extension/UI/NativeMenu/throwdown_menu.h"
#include <filesystem>
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/game_map.h"
#include "Extension/UI/Overlay/screen_look.h"
#include "Extension/UI/Overlay/screen_shader.h"
#include "Extension/UI/Overlay/world_shader.h"
#include "Extension/UI/Overlay/world_shader_play.h"
#include "Extension/Rendering/world_detail.h"
#include "Extension/Rendering/sun_shadow.h"
#include "Extension/Rendering/world_views.h"
#include "Extension/Rendering/view_requests.h"
#include "Extension/Skater/camera_carry.h"
#include "Extension/UI/Overlay/viewmodel.h"
#include "Extension/UI/Overlay/scripted_pad.h"
#include "Engine/Game/Input/pad_output.h"
#include "Engine/Game/Skater/animation_values.h"
#include "Extension/Skater/animation_states.h"
#include "Extension/Skater/grind_target.h"
#include "Engine/Game/Input/gameplay_options.h"
#include "Extension/World/character_room.h"
#include "Extension/Rendering/Capture/capture_runtime.h"
#include "Extension/Customization/item_browser.h"
#include "Extension/Customization/item_origins.h"
#include "Extension/Customization/worn_items.h"
#include "Extension/Multiplayer/Hud/game_ui_state.h"
#include "Extension/World/doorways.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/20260929/body_motion.h"
#include "Engine/Game/Build/20260929/physics_bodies.h"
#include "Engine/Game/Build/20260929/rigid_bodies.h"
#include "Engine/Game/World/body_hit_identity.h"
#include <shellapi.h>
#include "Engine/Core/Platform/launcher_support.h"
#include "Extension/Plugins/plugin_manifest.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <thread>

namespace dingosdk::plugins {
// Game settings plugins hold (reskate.settings.set): what each found and wrote. Client thread (the
// game's update thread, which named settings need).
namespace held_settings {
namespace {
struct Held {
    std::string plugin, name, found, ours;
};
std::vector<Held>& list() {
    static auto* value = new std::vector<Held>; // held settings may still be out at exit
    return *value;
}
bool failed(const std::string& result) { return result.starts_with("error: "); }
std::string why_of(const std::string& result) { return failed(result) ? result.substr(7) : result; }
// Put back what was found, unless the setting no longer holds ours (changed elsewhere: it stays).
void put_back(const Held& h) {
    if (named_setting_value(h.name) == h.ours) (void)change_named_setting(h.name, h.found, false);
}
}
std::string set(std::string_view plugin, std::string_view name, std::optional<std::string> value) {
    auto& held = list();
    const auto at = std::find_if(held.begin(), held.end(), [&](const Held& h) { return console::equal(h.name, name); });
    if (!value) {
        if (at != held.end() && at->plugin == plugin) {
            put_back(*at);
            held.erase(at);
        }
        return {};
    }
    const auto now = named_setting_value(name);
    if (!now) return "no game setting is called \"" + std::string(name) + "\"";
    if (at != held.end() && at->plugin != plugin) return at->plugin + " holds " + at->name;
    if (multiplayer_settings_locked() && locked_in_multiplayer(name))
        return std::string(name) + " changes how the game plays, so it cannot be changed during a multiplayer session";
    if (at == held.end() && std::count_if(held.begin(), held.end(), [&](const Held& h) { return h.plugin == plugin; }) >= 32)
        return "a plugin holds at most 32 settings";
    const auto result = change_named_setting(name, *value, false);
    if (failed(result)) return why_of(result);
    const auto ours = named_setting_value(name).value_or(*value);
    if (at != held.end()) at->ours = ours;
    else held.push_back({std::string(plugin), std::string(name), *now, ours});
    return {};
}
void release(std::string_view plugin) {
    auto& held = list();
    for (auto it = held.end(); it != held.begin();) {
        --it;
        if (it->plugin == plugin) {
            put_back(*it);
            it = held.erase(it);
        }
    }
}
}
namespace held_tier_settings {
namespace {
HeldTierSettings& store() {
    static auto* value = new HeldTierSettings({
        [](std::string_view key) { return dingosdk::read_tier_user_setting(key); },
        [](std::string_view key, std::string_view val) { return dingosdk::apply_tier_user_setting(key, val, false); },
        [](std::string_view key) { return dingosdk::erase_tier_user_setting(key); },
        [](bool urgent) { dingosdk::request_tier_rebuild(urgent); },
        []() { return multiplayer_settings_locked(); },
    });
    return *value;
}
}
bool set(std::string_view plugin, std::string_view key, std::string_view value, std::string& error) {
    return store().set(plugin, key, value, error);
}
void release(std::string_view plugin) {
    store().release(plugin);
}
void restore_locked() {
    store().restore_locked();
}
}
void tick_plugin_settings() noexcept {
    try {
        if (!multiplayer_settings_locked()) return;
        auto& held = held_settings::list();
        for (auto it = held.begin(); it != held.end();) {
            if (locked_in_multiplayer(it->name)) {
                held_settings::put_back(*it);
                it = held.erase(it);
            } else ++it;
        }
        held_tier_settings::restore_locked();
    } catch (...) {}
}

namespace {
// What a follow needs from the game, read on the client thread. Only a plugin's follow call and
// the tick while a follow runs read these, so a player with no follow pays nothing for them.
// A state that cannot be read counts as not clear.
dingosdk::body_follow::Facts follow_facts() noexcept {
    dingosdk::body_follow::Facts f;
    f.ready = client_motion_hook_active() && client_motion_writers_idle() && !competition_stock_physics() &&
        !multiplayer::local_throwdown_active();
    const auto now = GetTickCount64();
    const bool closed = native_menu_observation::known_closed(now);
    f.menu_known = closed || native_menu_observation::known_open(now);
    // The throwdown menu's answer is a menu fact, not readiness: it is false while a game menu or its
    // match panel is up, so a skater standing in the pause menu hears menu_open. It is false while a
    // level loads too, but then the menu state is unknown and not_ready is said first. And it stays
    // false when ReSkate's native menu could not start (the log says "Native ReSkate menu disabled"
    // at startup): every follow is then refused as menu_open.
    f.menu_closed = closed && !overlay::interface_open() && multiplayer::native_throwdown_gameplay_input_allowed();
    DWORD process{};
    const auto window = GetForegroundWindow();
    f.focused = window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId();
    f.debug_clear = client_debug_motion_clear() && !client_free_camera_active();
    try { f.no_teleport = !local_skater_teleport_pending(); } catch (...) {}
    const auto w = watched_physics_state();
    f.on_foot = w.valid && w.state == addr::no_bail::offboard_physics_state && w.ragdoll_known && !w.ragdoll;
    return f;
}
}
// One line for each warp a physics step gave up, with why.
static void tick_skater_warp() noexcept {
    static std::uint32_t last_refused{}, last_done{}, last_reason{}, same_said{};
    static ULONGLONG said_at{};
    const auto r = plugin_warp_report();
    if (r.done != last_done) {
        last_done = r.done;
        if (r.reason == warp_in_part) logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins: a warp was carried out in part: a write failed.");
    }
    if (r.refused == last_refused) return;
    last_refused = r.refused;
    // (The refusal's own reason: a warp done since has its own.)
    if (r.refusal == warp_cancelled) return; // (its plugin is gone: nothing to say)
    // (A plugin asking again every tick and refused for the same reason is said three times, then again once it changes
    // or ten seconds on.)
    const auto now = GetTickCount64();
    if (r.refusal != last_reason || now - said_at > 10000) last_reason = r.refusal, same_said = 0;
    if (++same_said > 3) return;
    said_at = now;
    try {
        logging::log(logging::Level::info, logging::Channel::plugins, "Plugins: a warp was not carried out: {}.",
            r.refusal == warp_late          ? std::string("no physics step of the skater took it in time")
            : r.refusal == warp_body_unlike ? std::format("a physics body was not as expected (body {}: {})", r.refused_body,
                                                    r.refused_check == 1 ? "its rotation" : r.refused_check == 2 ? "its place or speed not finite or past belief" : "too far from the skater")
                                      : std::string("a read failed"));
    } catch (...) {}
}
void tick_body_follow() noexcept {
    tick_skater_warp();
    if (doorways::active()) plant_search::say();
    if (doorways::active() || doorways::unsaid()) doorways::tick(reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
    if (owned_bodies::following()) owned_bodies::follow_check(follow_facts());
    // One line per tick that saw an end: how many of the skater's steps the follow that ended last
    // filled and how many it let the game keep, which is the measure of whether the motion callback
    // could read the body in time. More than one end since the last line is said with its count.
    static std::uint64_t last_ends{};
    const auto stats = owned_bodies::follow_stats();
    if (stats.ends == last_ends) return;
    const auto ended = stats.ends - last_ends;
    last_ends = stats.ends;
    const char* why = stats.last_reason == dingosdk::body_follow::Reason::none ? "stopped by its plugin" :
        dingosdk::body_follow::name(stats.last_reason);
    if (ended > 1)
        logging::log(logging::Level::info, logging::Channel::plugins,
            "Plugins: a body stopped carrying the skater ({}): {} steps, {} skipped ({} follows ended, this is the last).",
            why, stats.steps, stats.skipped, ended);
    else
        logging::log(logging::Level::info, logging::Channel::plugins, "Plugins: a body stopped carrying the skater ({}): {} steps, {} skipped.",
            why, stats.steps, stats.skipped);
}

namespace {
// reskate.world.trace's `moving`: whether the body carrying the shape a ray hit (rigid_bodies.h's shape_body_indices,
// qualified as body_hit_identity resolves it) is dynamic or keyframed, read as the game's motion type getter reads it
// (body_motion.h, whose bytes are compared once). Empty when any of it cannot be read. Client thread, just after the ray.
std::optional<bool> hit_moves(std::uintptr_t base, std::uintptr_t world, const std::array<std::uint64_t, 2>& hit) noexcept {
    namespace r = addr::rigid_bodies;
    namespace m = addr::body_motion;
    static const bool known = [base] {
        if (!base) return false;
        for (const auto* f : {&m::dynamic_test, &m::keyframed_test}) {
            std::array<unsigned char, 32> bytes{};
            if (!memory::peek_bytes(base + f->rva, bytes.data(), bytes.size()) || bytes != f->bytes) return false;
        }
        return true;
    }();
    if (!known || !world || hit[0] != world) return std::nullopt;
    body_hit_identity::NativeHandle shape, body;
    std::memcpy(&shape, hit.data(), sizeof(shape));
    std::uintptr_t state{};
    if (!memory::peek(world + addr::physics_bodies::store_offset, state) || !state) return std::nullopt;
    const auto read = [](std::uintptr_t at, auto& value) { return memory::peek(at, value); };
    // (A bit of an array of one bit a body, by the body's index, the array's place read from the store.)
    const auto bit = [&](std::uintptr_t field, std::uint32_t index, bool& out) {
        std::uintptr_t bits{};
        std::uint8_t byte{};
        if (!read(state + field, bits) || !body_hit_identity::element(read, bits, index >> 3, byte)) return false;
        out = ((byte >> (index & 7U)) & 1U) != 0;
        return true;
    };
    const auto allocated = [&](std::uint32_t index) {
        std::uint32_t capacity{};
        bool in{};
        return read(state + r::body_capacity, capacity) && index < capacity && capacity <= 1048576 && bit(r::allocated_bits, index, in) && in;
    };
    const auto yes = [](const auto&...) { return true; };
    if (!body_hit_identity::resolve(world, state, shape, body, read, [] { return true; }, yes, allocated, yes)) return std::nullopt;
    bool dynamic{}, keyframed{};
    if (!bit(r::dynamic_bits, body.index, dynamic) || !bit(m::keyframed_bits, body.index, keyframed)) return std::nullopt;
    return dynamic || keyframed;
}
// A request on the queue the console's own debug commands use; its outcome shows in the console's
// model a tick later, so "" here means it was queued.
std::string queue(overlay::DebugAction action, bool enabled = false, float value = 0) {
    std::array<char, 512> reply{};
    const overlay::DebugRequest request{action, enabled, value};
    if (runtime::detail::queue_debug(nullptr, request, reply.data(), reply.size())) return {};
    reply.back() = '\0';
    return reply[0] ? std::string(reply.data()) : std::string("the game is busy; try again");
}

// The game's folder (the executable's), where Mods is.
std::filesystem::path game_folder() {
    std::array<wchar_t, 32768> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length == executable.size()) throw std::runtime_error("The game folder is unavailable.");
    return std::filesystem::path(executable.data()).parent_path();
}

class RealGame final : public Game {
public:
    explicit RealGame(std::uintptr_t base) : base_(base) {}
    std::string open_url(std::string_view, const std::string& url) override {
        // (The API checked it: https, printable, a host of the plugin's "domains".)
        // On a thread of its own: a browser that starts cold can take seconds, which the game's tick never waits for.
        try {
            std::thread([wide = std::wstring(url.begin(), url.end())] {
                const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                const auto done = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
                if (done <= 32) logging::log(logging::Level::warning, logging::Channel::plugins, "Plugins: the browser could not be opened.");
                if (SUCCEEDED(com)) CoUninitialize();
            }).detach();
        } catch (...) {
            return "the browser could not be opened";
        }
        return {};
    }
    std::string game_mute(std::string_view plugin, bool muted) override {
        const bool was = muters_.asks(plugin);
        const auto why = game_mute::set(muters_.ask(plugin, muted));
        if (!why.empty()) muters_.ask(plugin, was); // (refused: as it was)
        return why;
    }
    game_mute::Askers muters_;
    bool input_lease_request(std::uint64_t owner, std::uint32_t user, input_lease::Handle& h, input_lease::Reason& why) noexcept override { return native_input_source::lease_request(owner, user, h, why); }
    bool input_lease_read(std::uint64_t owner, input_lease::Handle h, input_lease::Snapshot& s, input_lease::Reason& why) noexcept override { return native_input_source::lease_read(owner, h, s, why); }
    bool input_lease_renew(std::uint64_t owner, input_lease::Handle h, const input_lease::Snapshot& s, input_lease::Reason& why) noexcept override { return native_input_source::lease_renew(owner, h, s, why); }
    bool input_lease_release(std::uint64_t owner, input_lease::Handle h, input_lease::Reason& why) noexcept override { return native_input_source::lease_release(owner, h, why); }
    bool input_lease_state(std::uint64_t owner, input_lease::Handle h, input_lease::Receipt& s, input_lease::Reason& why) noexcept override { return native_input_source::lease_state(owner, h, s, why); }
    bool input_lease_acknowledge(std::uint64_t owner, input_lease::Handle h, input_lease::Reason& why) noexcept override { return native_input_source::lease_acknowledge(owner, h, why); }
    void input_lease_release_all(std::uint64_t owner) noexcept override { native_input_source::lease_release_all(owner); }
    bool input_lease_capture_request(std::uint64_t owner, input_lease::Handle h, const input_lease::Snapshot& s, input_lease_capture::Reason& why) noexcept override { return native_input_source::capture_request(owner, h, s, why); }
    bool input_lease_capture_state(std::uint64_t owner, input_lease::Handle h, input_lease_capture::Receipt& r) noexcept override { return native_input_source::capture_state(owner, h, r); }
    bool input_lease_capture_release(std::uint64_t owner, input_lease::Handle h) noexcept override { return native_input_source::capture_release(owner, h); }
    bool input_lease_capture_acknowledge(std::uint64_t owner, input_lease::Handle h) noexcept override { return native_input_source::capture_acknowledge(owner, h); }
    std::string publish_ui_values(std::string_view plugin, const ui_values::Values& values) override {
        return ui_values::publish(base_, plugin, values);
    }
    std::string body_prepare() override { return owned_bodies::prepare(); }
    std::string body_create(std::uint64_t owner, const owned_body::Definition& d, owned_body::Handle& h) override { return owned_bodies::create(owner, d, h); }
    std::string body_create_reusing(std::uint64_t owner, const owned_body::Definition& d, owned_body::Handle& h, bool reuse,
                                    owned_body::CreateReport& report) override {
        return owned_bodies::create(owner, d, h, reuse, report);
    }
    std::string body_read(std::uint64_t owner, const owned_body::Handle& h, owned_body::Sample& s) override { return owned_bodies::read(owner, h, s); }
    body_query::Result body_probe_batch(std::uint64_t owner, const owned_body::Handle& h, const body_query::Request& request, unsigned allowed) override {
        return owned_bodies::probe_batch(owner, h, request, allowed);
    }
    std::string body_submit(std::uint64_t owner, const owned_body::Handle& h, const owned_body::Command& c, std::uint64_t& sequence) override { return owned_bodies::submit(owner, h, c, sequence); }
    std::string body_receipt(std::uint64_t owner, const owned_body::Handle& h, std::uint64_t selected, owned_body::Receipt& r) override { return owned_bodies::receipt(owner, h, selected, r); }
    std::string body_acknowledge(std::uint64_t owner, const owned_body::Handle& h, std::uint64_t sequence) override { return owned_bodies::acknowledge(owner, h, sequence); }
    std::string body_release(std::uint64_t owner, const owned_body::Handle& h) override { return owned_bodies::release(owner, h); }
    void body_release_all(std::uint64_t owner) override { owned_bodies::release_all(owner); }
    std::string body_follow(std::uint64_t owner, const owned_body::Handle& h, const dingosdk::body_follow::Attachment& a) override {
        return owned_bodies::follow(owner, h, a, follow_facts());
    }
    void body_stop_follow(std::uint64_t owner, const owned_body::Handle& h) override { owned_bodies::stop_follow(owner, h); }
    std::string collision_copy(std::uint64_t owner, const std::vector<std::array<Vec3, 2>>& rays, unsigned allowed, const owned_body::CopyPose& pose,
        const owned_body::CopyMasks& masks, const owned_body::CopyRules& rules, owned_body::Handle& h, owned_body::CopyReport& report, unsigned& casts) override {
        casts = 0;
        // (A guarded copy is switched off in the game's contact pass: without it the copy would be solid everywhere.)
        if (rules.guarded && !world_holes::watch()) return "a guarded copy needs the game's contact pass, which is not the one known here";
        if (rays.empty() || rays.size() > owned_body::maximum_copied_shapes) return "a collision copy casts 1 to 32 rays";
        if (rays.size() > allowed) return "not enough ray budget left this tick";
        std::array<std::array<std::uint64_t, 2>, owned_body::maximum_copied_shapes> shapes{};
        std::size_t hits{};
        std::uintptr_t context{}, world{};
        for (const auto& ray : rays) {
            const auto p = probe_local_surface_counted(ray[0], ray[1], {true, false});
            casts += p.native_casts;
            if (!p.available) return "a ray could not be cast";
            if (!p.hit || (!p.hit_shape[0] && !p.hit_shape[1])) continue;
            // Every hit must come from the same world, which copy_collision checks is the current one.
            if (hits && (p.context != context || p.world != world)) return "the rays were cast in different worlds";
            context = p.context, world = p.world;
            shapes[hits++] = p.hit_shape;
        }
        if (!hits) return "no ray hit anything";
        const auto why = owned_bodies::copy_collision(owner, context, world, shapes.data(), hits, pose, masks, rules, h, report);
        // (Said the first few times, then one in a hundred; one not made the first three times for each reason in a row,
        // then one in a hundred: a plugin may copy each tick.)
        static std::atomic<std::uint32_t> copies_said{0};
        static std::string refused_why;
        static std::uint32_t refused_times{};
        bool say_refused = false;
        if (why.empty()) refused_why.clear(), refused_times = 0;
        else {
            if (why != refused_why) refused_why = why, refused_times = 0;
            say_refused = ++refused_times <= 3 || refused_times % 100 == 0;
        }
        if (const auto n = copies_said.fetch_add(1, std::memory_order_relaxed); (why.empty() && (n < 16 || n % 100 == 0)) || say_refused)
            logging::log(logging::Level::info, logging::Channel::plugins,
                         "Plugins: collision copy{}: {} of {} shapes copied ({} put back to use); free shapes {} of {} before, {} after; {}",
                         rules.guarded ? " (guarded)" : "", report.copied, report.count, report.reused, report.free_before, report.capacity,
                         report.free_after, why.empty() ? std::string("made") : why);
        return why;
    }
    std::string collision_copy_move(std::uint64_t owner, const owned_body::Handle& h, const owned_body::CopyPose& pose) override {
        return owned_bodies::move_copy(owner, h, pose);
    }
    std::string collision_copy_release(std::uint64_t owner, const owned_body::Handle& h) override { return owned_bodies::release_copy(owner, h); }
    std::string object_physics(std::string_view plugin, std::uint64_t id, const std::optional<ObjectPhysics>& options) override {
        return placement_physics::configure(base_, plugin, id, options);
    }
    std::string object_velocity(std::string_view plugin, std::uint64_t id, const Vec3& value) override {
        return placement_physics::velocity(plugin, id, value);
    }
    std::string object_pose(std::string_view plugin, std::uint64_t id, const Vec3& at, const std::array<float, 4>& q) override {
        return placement_physics::pose(plugin, id, at, q);
    }
    std::optional<ObjectMotion> object_motion(std::string_view plugin, std::uint64_t id) override { return placement_physics::sample(plugin, id); }
    std::optional<MarkerEvents> marker_events(std::string_view plugin) override { return placement_physics::marker_events(base_, plugin); }
    std::optional<ObjectContact> object_contact(std::string_view plugin, const Vec3& from, const Vec3& to) override { return placement_physics::contact(plugin, from, to); }
    std::optional<SkaterMovement> skater_movement() override { return dingosdk::skater_movement::read(base_); }

    // ---- the local skater ----------------------------------------------------------------------
    std::optional<std::uint32_t> physics_state() override {
        const auto t = trainer::telemetry();
        if (!t.skater) return std::nullopt;
        return t.physics_state;
    }
    std::uint64_t wipeouts() override { return watched_physics_state().wipeouts; }
    std::string control(std::string_view action) override {
        using overlay::DebugAction;
        if (action == "noclip_on" || action == "noclip_off") {
            const bool on = action == "noclip_on";
            if (on && !session_noclip_allowed()) return "the host has turned noclip off";
            return queue(DebugAction::set_noclip, on);
        }
        if (!session_boosts_allowed()) return "the host has turned boosts off";
        if (action == "boost_forward") return queue(DebugAction::add_forward_velocity, true);
        if (action == "boost_up") return queue(DebugAction::add_up_velocity, true);
        if (action == "boost_offboard") return queue(DebugAction::add_offboard_up_velocity, true);
        return "there is no such control";
    }
    // The game's whole HUD, as `hideui` hides it, while any plugin asks; as it was when none does.
    void hide_hud(std::string_view plugin, bool hidden) override {
        const bool before = !hud_hiders_.empty();
        if (hidden) hud_hiders_.insert(std::string(plugin));
        else hud_hiders_.erase(std::string(plugin));
        const bool now = !hud_hiders_.empty();
        if (now == before) return;
        if (now) hud_was_hidden_ = base_ && multiplayer::sample_game_ui_state(base_).ui_hidden;
        if (hud_was_hidden_) return;
        // (Asked while a menu is up: hidden once it closes, tick_hud. Let go while one is up: it
        // is shown already.)
        const bool menu = multiplayer::native_pause_menu_open();
        if (now) hud_shown_for_menu_ = menu;
        if (!menu || !now) {
            if (!(hud_shown_for_menu_ && !now)) queue(overlay::DebugAction::set_game_ui_hidden, now);
            if (!now) hud_shown_for_menu_ = false;
        }
    }
    // `hideui` hides the game's menus with its HUD, the pause menu too: a player whose HUD a plugin
    // hid pressed Start and saw nothing. So while a game menu is up the UI is shown again, and hidden
    // once more when the menu closes. Each client tick.
    void tick_hud() {
        keep_hold();
        // A room opened quietly: the game's interface stays hidden with its menu up, until the walk back
        // is done (or the room failed); then it is as it was, or as the plugins that hide the HUD have it.
        if (room_quiet_) {
            const auto phase = character_room::phase();
            const bool held = !room_owner_.empty() && (phase == character_room::Phase::opening || phase == character_room::Phase::arrived);
            if (held || phase == character_room::Phase::leaving) return;
            room_quiet_ = false;
            const bool menu = multiplayer::native_pause_menu_open();
            const bool hidden = room_ui_was_hidden_ || (!hud_hiders_.empty() && !hud_was_hidden_ && !menu);
            hud_shown_for_menu_ = menu;
            queue(overlay::DebugAction::set_game_ui_hidden, hidden);
            return;
        }
        if (hud_hiders_.empty() || hud_was_hidden_) return;
        const bool menu = multiplayer::native_pause_menu_open();
        if (menu == hud_shown_for_menu_) return;
        hud_shown_for_menu_ = menu;
        queue(overlay::DebugAction::set_game_ui_hidden, !menu);
    }

    // ---- the world -------------------------------------------------------------------------------
    std::vector<CatalogItem> object_catalog() override {
        std::vector<CatalogItem> result;
        const auto model = local_park_editor();
        if (model.assets)
            for (const auto& asset : *model.assets) result.push_back({asset.key, asset.title, asset.category});
        return result;
    }
    std::vector<GameObject> objects() override {
        std::vector<GameObject> result;
        for (const auto& o : local_park_editor().objects) result.push_back({o.id, o.item, o.position, o.rotation, o.scale});
        return result;
    }
    // Through the park editor's own edits (park_editor_runtime.h), its limits and the session's
    // object rules included. The editor need not be open.
    std::string edit_object(std::string_view operation, const GameObject& object) override {
        const auto model = local_park_editor();
        if (!model.available) return "objects cannot be placed here now";
        if (model.busy) return "the last edit is still being applied";
        profile::PlacedObject placed;
        placed.id = object.id;
        placed.item = object.item;
        placed.position = object.position;
        placed.rotation = object.rotation;
        placed.scale = object.scale;
        const auto status = edit_local_park(operation, model.map, model.generation, model.revision, {}, placed);
        return status.starts_with("error: ") ? status.substr(7) : std::string{};
    }
    std::string entity_set(std::string_view plugin, std::uint32_t id, std::string_view asset, const std::array<float, 16>& matrix, bool hidden,
                           std::optional<EntityAttach> attach, bool solid) override {
        register_world_physics();
        if (!attach) return world_entities::set(plugin, id, std::string(asset), matrix, hidden, std::nullopt, solid);
        world_entities::set_joint_source(&joint_matrix);
        return world_entities::set(plugin, id, std::string(asset), matrix, hidden,
                                   world_entities::Attach{attach->player, attach->joint, attach->upright, attach->turn, attach->ground, attach->lead}, solid);
    }
    // Where a skater's joint is (world_entities' attach): the local skater's as last drawn (skater_animation.h
    // joint_as_drawn), led on by the attach's lead (joint_led); another player's as the session draws it.
    static std::optional<world_entities::Matrix> joint_matrix(std::uint64_t player, std::uint16_t joint, float lead) noexcept {
        try {
            std::array<float, 3> position{};
            std::array<float, 4> q{0, 0, 0, 1};
            float scale = 1;
            if (!player) {
                const auto at = lead > 0 ? skater_animation::joint_led(joint, lead) : skater_animation::joint_as_drawn(joint);
                if (!at) return std::nullopt;
                position = at->position, q = at->rotation, scale = at->scale[0];
            } else {
                const auto at = plugin_feed::joint_place(player, joint);
                if (!at) return std::nullopt;
                position = at->position, q = at->rotation, scale = at->scale;
            }
            // The rotation's axes as rows (right, up, forward), scaled, then the position.
            const float x = q[0], y = q[1], z = q[2], w = q[3];
            return world_entities::Matrix{(1 - 2 * (y * y + z * z)) * scale, 2 * (x * y + w * z) * scale, 2 * (x * z - w * y) * scale, 0,
                                          2 * (x * y - w * z) * scale, (1 - 2 * (x * x + z * z)) * scale, 2 * (y * z + w * x) * scale, 0,
                                          2 * (x * z + w * y) * scale, 2 * (y * z - w * x) * scale, (1 - 2 * (x * x + y * y)) * scale, 0,
                                          position[0], position[1], position[2], 1};
        } catch (...) {
            return std::nullopt;
        }
    }
    void entity_remove(std::string_view plugin, std::uint32_t id) override { world_entities::remove(plugin, id); }
    std::string entity_set_parameter(std::string_view plugin, std::uint32_t id, std::uint64_t key, std::optional<std::array<float, 3>> value,
                                     bool colour) override {
        return world_entities::set_parameter(plugin, id, key, value, colour);
    }
    // Which of the game's prefabs a plugin may place: its light rigs and its menus' backdrops. Nothing
    // with gameplay in it: a prefab can hold any logic the game has (a store, a challenge, a spawner).
    std::string piece_set(std::string_view plugin, std::uint32_t id, std::string_view prefab, const std::array<float, 16>& matrix) override {
        std::string name(prefab);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool allowed = (name.starts_with("lighting/prefabs/") || name.starts_with("presentation/assets/prefabs/backgrounds/prefab_background_")) &&
                             name.find("..") == std::string::npos;
        if (!allowed) return "only the game's light rigs (lighting/prefabs/) and menu backdrops (presentation/assets/prefabs/backgrounds/prefab_background_) are set pieces";
        return world_entities::set_piece(plugin, id, std::move(name), matrix);
    }
    void piece_remove(std::string_view plugin, std::uint32_t id) override { world_entities::remove_piece(plugin, id); }
    std::string skater_copy(std::string_view plugin, std::optional<SkaterCopyPlace> place) override {
        if (!place) return multiplayer::set_skater_copy(plugin, std::nullopt);
        multiplayer::SkaterCopy copy;
        copy.position = place->position;
        copy.board = place->board;
        return multiplayer::set_skater_copy(plugin, copy);
    }
    bool skater_copy_shown() override { return multiplayer::skater_copy_shown(); }
    bool piece_ready(std::string_view plugin, std::uint32_t id) override { return world_entities::piece_ready(plugin, id); }
    void entity_clear(std::string_view plugin) override { world_entities::clear(plugin); }
    int entity_status(std::string_view plugin, std::uint32_t id) override { return static_cast<int>(world_entities::status(plugin, id)); }
    std::optional<std::array<float, 16>> entity_placed(std::string_view plugin, std::uint32_t id) override { return world_entities::placed(plugin, id); }
    bool entities_ready(std::string_view plugin) override { return world_entities::ready(plugin); }
    std::vector<std::string> entity_blueprints(std::string_view prefix, bool meshes_only) override {
        return world_entities::blueprints(base_, prefix, 4096, meshes_only);
    }
    std::optional<std::array<Vec3, 2>> entity_bounds(std::string_view blueprint) override {
        const auto box = world_entities::blueprint_bounds(base_, blueprint);
        if (!box) return std::nullopt;
        return std::array<Vec3, 2>{(*box)[0], (*box)[1]};
    }
    CountedProbe world_probe_bounded(const Vec3& from, const Vec3& to, unsigned allowed) override {
        if (!allowed) return {};
        // The client-thread query locks native_mutex and resolves the current TLS context and
        // world. Its native identities stay here; this is not an ownership or epoch receipt.
        const auto p = probe_local_surface_counted(from, to);
        return {{p.available, p.hit, p.position, p.fraction}, p.native_casts};
    }
    CountedProbe world_trace_bounded(const Vec3& from, const Vec3& to, unsigned allowed) override {
        if (!allowed) return {};
        // (The shape hit is read too, for whether it moves: the same one cast.)
        const auto p = probe_local_surface_counted(from, to, {true, true});
        CountedProbe out{{p.available, p.hit, p.position, p.fraction, p.normal, p.normal_available}, p.native_casts};
        if (p.available && p.hit)
            if (const auto moving = hit_moves(base_, p.world, p.hit_shape)) out.probe.moving = *moving, out.probe.moving_known = true;
        return out;
    }
    std::optional<MapArea> map_area() override {
        const auto area = overlay::game_map_area();
        if (!area) return std::nullopt;
        return MapArea{{area->centre_x, 0, area->centre_z}, {area->width, 0, area->height}};
    }
    std::optional<WorldPick> world_pick(const Vec3& from, const Vec3& to) override {
        return convert_pick(local_world_pick(from, to));
    }
    std::string vehicle_take(std::uint64_t owner, std::uint64_t entity, std::uint64_t root, std::uint64_t& handle) override {
        return traffic_vehicles::take(base_, owner, entity, root, handle);
    }
    traffic_vehicles::Sample vehicle_read(std::uint64_t owner, std::uint64_t handle) override {
        return traffic_vehicles::read(owner, handle);
    }
    std::string vehicle_set_pose(std::uint64_t owner, std::uint64_t handle, const traffic_vehicles::Pose& pose) override {
        return traffic_vehicles::set_pose(owner, handle, pose);
    }
    bool vehicle_release(std::uint64_t owner, std::uint64_t handle) override { return traffic_vehicles::release(owner, handle); }
    void vehicle_release_all(std::uint64_t owner) override { traffic_vehicles::release_all(owner); }
    static std::optional<WorldPick> convert_pick(const std::optional<dingosdk::WorldPick>& pick) {
        if (!pick) return std::nullopt;
        WorldPick out{pick->at, pick->entity != 0 || !pick->blueprint.empty(), std::nullopt, pick->blueprint};
        out.vehicle_owner = pick->ecs_owner;
        out.vehicle_root = pick->entity;
        if (pick->pose) {
            // The pose: scale xyz, -, rotation xyzw, position xyz. Rows: the rotated x, y and z axes
            // times their scale (the same rotation objects.list's heading reads), then position.
            const auto& p = *pick->pose;
            const float x = p[4], y = p[5], z = p[6], w = p[7];
            const std::array<std::array<float, 3>, 3> axes{{{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
                                                           {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
                                                           {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}}};
            std::array<float, 16> m{};
            for (int row = 0; row < 3; ++row)
                for (int k = 0; k < 3; ++k) m[row * 4 + k] = axes[row][k] * p[row];
            m[12] = p[8], m[13] = p[9], m[14] = p[10], m[15] = 1;
            out.matrix = m;
        }
        return out;
    }
    std::vector<std::pair<std::string, double>> world_controls() override {
        const auto c = local_profile_world_controls().choices;
        return {{"fog", c.fog}, {"fog_distance", c.fog_distance}, {"sky_brightness", c.sky_brightness}, {"clouds", c.clouds},
                {"wind_strength", c.wind_strength}, {"wind_direction", c.wind_direction}, {"traffic", c.traffic}, {"pedestrians", c.pedestrians}};
    }
    std::string set_environment(std::string_view kind, std::string_view key, std::string_view value) override {
        if (kind == "tod") return time_of_day(key);
        if (kind == "control") {
            float number{};
            try {
                number = std::stof(std::string(value));
            } catch (...) {
                return "not a number";
            }
            return set_local_world_control(key, number) ? std::string{} : "the game refused it (no map loaded, or not that control)";
        }
        if (kind == "park") {
            const auto lot = std::find_if(park_lots.begin(), park_lots.end(), [&](const auto& l) { return l.key == key; });
            if (lot == park_lots.end() || !valid_park(static_cast<unsigned>(lot - park_lots.begin()), value))
                return "that is not a lot and one of its layouts";
            if (set_local_park(key, value)) return {};
            return "the host chooses the parks, or that is not a lot and layout";
        }
        return "there is no such setting";
    }
    std::vector<Destination> destinations() override {
        std::vector<Destination> result;
        for (const auto& [id, d] : profile_runtime::location_travel_runtime().policy.destinations) result.push_back({id, d.name, d.map});
        return result;
    }
    std::vector<LevelInfo> levels() override {
        std::vector<LevelInfo> result;
        auto& r = runtime::detail::runtime();
        std::lock_guard lock(r.mutex);
        for (const auto& level : r.model.levels) result.push_back({level.asset, level.display_name, level.can_load});
        return result;
    }
    std::string travel(std::string_view kind, std::string_view target) override {
        if (multiplayer_controls_level(multiplayer::model())) return "only the session's host changes where everyone is";
        if (kind == "location") {
            const auto& destinations = profile_runtime::location_travel_runtime().policy.destinations;
            const auto found = destinations.find(target);
            if (found == destinations.end()) return "there is no destination " + std::string(target);
            return runtime::detail::queue_location_travel(found->second.map.c_str()) ? std::string{} : "it cannot travel now";
        }
        std::array<char, 512> reply{};
        const std::string asset(target);
        if (runtime::detail::queue_load(nullptr, asset.c_str(), "", "", "", reply.data(), reply.size())) return {};
        reply.back() = '\0';
        return reply[0] ? std::string(reply.data()) : std::string("that level cannot be loaded now");
    }
    std::string ai(std::string_view operation, int count) override {
        if (operation == "clear") {
            ai_skaters::request_clear();
            return {};
        }
        if (multiplayer_session_active()) return "AI skaters are left out of sessions: the other players would never see them";
        if (static_cast<int>(ai_skaters::active_count()) + count > 16) return "at most 16 AI skaters";
        ai_skaters::request_spawn(static_cast<unsigned>(count), true, true);
        return {};
    }
    int ai_count() override { return static_cast<int>(ai_skaters::active_count()); }

    // ---- the session ------------------------------------------------------------------------------
    std::vector<PeerSkater> peer_skaters() override {
        std::vector<PeerSkater> result;
        for (const auto& p : plugin_feed::latest_peers()) {
            const auto& q = p.rotation;
            // Where the skater faces: the rotation's +Z about world up, as the local skater's heading.
            const float heading = std::atan2(2 * (q[0] * q[2] + q[3] * q[1]), 1 - 2 * (q[0] * q[0] + q[1] * q[1]));
            result.push_back({p.id, p.position, heading, p.age_ms});
        }
        return result;
    }
    std::vector<Body> bodies() override {
        std::vector<Body> result;
        for (const auto& b : plugin_feed::latest_bodies()) {
            Body body{b.player, {}};
            for (const auto& c : b.capsules) body.capsules.push_back({c.part, c.a, c.b, c.radius});
            result.push_back(std::move(body));
        }
        return result;
    }
    std::string hide_player(std::string_view plugin, std::uint64_t player, bool hidden) override {
        return plugin_feed::hide(std::string(plugin), player, hidden) ? std::string{} : "at most 256 players are hidden";
    }
    std::vector<std::uint64_t> hidden_players(std::string_view plugin) override { return plugin_feed::hidden_by(std::string(plugin)); }
    std::string place_player(std::string_view plugin, std::uint64_t player, std::optional<SkaterPlacement> placement) override {
        std::optional<plugin_feed::Placement> wanted;
        if (placement) wanted = plugin_feed::Placement{placement->position, placement->rotation, placement->joint, placement->board};
        return plugin_feed::place(std::string(plugin), player, std::move(wanted)) ? std::string{} : "at most 64 players are placed";
    }
    std::optional<PlayerOutfit> player_outfit(std::uint64_t player) override {
        auto outfit = plugin_feed::outfit_of(player);
        if (!outfit) return std::nullopt;
        return PlayerOutfit{std::move(outfit->skater), std::move(outfit->board)};
    }
    std::string hide_items(std::string_view plugin, HiddenItems items) override {
        const auto lower = [](std::string name) {
            for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return name;
        };
        plugin_feed::HiddenItems hidden;
        for (auto& name : items.everyone) hidden.everyone.insert(lower(std::move(name)));
        for (auto& [player, names] : items.players)
            for (auto& name : names) hidden.players[player].insert(lower(std::move(name)));
        plugin_feed::hide_items(std::string(plugin), std::move(hidden));
        return {};
    }
    void set_nametag(std::string_view plugin, std::uint64_t player, std::string text, std::uint32_t colour) override {
        plugin_feed::set_tag(std::string(plugin), player, std::move(text), colour);
    }
    void hide_nametags(std::string_view plugin, bool hidden) override {
        if (hidden) nametag_hiders_.emplace(plugin);
        else if (const auto at = nametag_hiders_.find(plugin); at != nametag_hiders_.end()) nametag_hiders_.erase(at);
        multiplayer::nametags_held_off.store(!nametag_hiders_.empty(), std::memory_order_relaxed);
    }
    std::string voice_volume(std::uint64_t player, float volume) override {
        const auto id = std::to_string(player);
        const auto mute = multiplayer::command("voice-mute", id + (volume <= 0 ? " on" : " off"));
        if (volume <= 0) return reply(mute);
        return reply(multiplayer::command("voice-volume", id + " " + std::format("{:.2f}", volume)));
    }
    std::vector<ChatLine> chat_since(std::uint64_t sequence) override {
        std::vector<ChatLine> result;
        const auto chat = multiplayer::chat();
        if (chat.latest <= sequence) return result;
        for (const auto& line : chat.lines)
            if (line.sequence > sequence && line.tag != "Plugin") result.push_back({line.sequence, line.sender, line.name, line.text, line.local, line.server});
        return result;
    }
    std::string send_chat(std::string_view text) override {
        if (!multiplayer_session_active()) return "not in a session";
        const auto answer = multiplayer::command("chat", text);
        return answer == "Message sent." ? std::string{} : answer;
    }
    std::string local_chat(std::string_view plugin, std::string_view text, std::uint32_t colour) override {
        return multiplayer::plugin_chat(plugin, text, colour);
    }
    void set_chat_commands(std::vector<ChatCommandInfo> commands) override {
        std::vector<multiplayer::PluginChatCommand> list;
        for (auto& c : commands) list.push_back({std::move(c.plugin), std::move(c.name), std::move(c.args), std::move(c.help)});
        multiplayer::set_plugin_chat_commands(std::move(list));
    }
    std::vector<ChatCommandCall> take_chat_commands() override {
        std::vector<ChatCommandCall> result;
        for (auto& call : multiplayer::take_plugin_chat_commands()) result.push_back({std::move(call.name), std::move(call.arguments)});
        return result;
    }
    ThrowdownState throwdowns() override {
        ThrowdownState state{multiplayer::local_throwdown_active(), multiplayer::local_throwdown_host(), {}};
        for (const auto& p : multiplayer::skate_hud().players) state.skate.push_back({p.name, p.letters, p.up, p.out});
        return state;
    }

    // ---- the rest -------------------------------------------------------------------------------------
    Track track() override {
        if (!music_started_) {
            music_started_ = true;
            external_player::start();
        }
        const auto now = external_player::now();
        Track track{now.available, now.playing, now.app, now.title, now.artist, now.album, now.revision};
        if (const auto at = external_player::position_now(now); at >= 0) track.position = static_cast<double>(at) / 1000.0;
        if (now.position_ms >= 0) track.position_said = static_cast<double>(now.position_ms) / 1000.0;
        if (now.duration_ms >= 0) track.duration = static_cast<double>(now.duration_ms) / 1000.0;
        return track;
    }
    std::string music(std::string_view command) override {
        using external_player::Command;
        if (!music_started_) {
            music_started_ = true;
            external_player::start();
        }
        if (command == "play") external_player::send(Command::play);
        else if (command == "pause") external_player::send(Command::pause);
        else if (command == "next") external_player::send(Command::next);
        else if (command == "previous") external_player::send(Command::previous);
        else return "there is no such command";
        return {};
    }
    std::optional<Track> game_track() override {
        const auto song = spotify_station::game_song();
        if (!song) return std::nullopt;
        return Track{true, true, "skate.", song->title, song->artist, {}, 0};
    }
    std::string game_music(std::string_view command) override {
        if (command != "next") return "there is no such command";
        return spotify_station::game_next() ? std::string{} : "the game's music cannot skip now (a Spotify station is on, or no song has started)";
    }
    bool spatialize_music(std::optional<MusicSpatial> spatial) override {
        if (!spatial) music_inject::set_spatial(false, 1.0f, 1.0f);
        else music_inject::set_spatial(true, spatial->left, spatial->right, spatial->lpf_left, spatial->lpf_right, spatial->itd, spatial->env, spatial->mute_loops);
        return music_inject::spatial_active();
    }
    std::optional<MusicLevels> music_levels() override {
        const auto levels = music_listen::heard_levels();
        if (!levels) return std::nullopt;
        return MusicLevels{levels->left, levels->right, levels->peak, levels->rms};
    }
    std::vector<float> music_spectrum(int bands) override { return music_listen::heard_spectrum(bands); }
    std::optional<MusicBeat> music_beat() override {
        const auto beat = music_listen::heard_beat();
        if (!beat) return std::nullopt;
        MusicBeat out{beat->bpm, beat->confidence, beat->phase, std::nullopt};
        if (beat->since_ms) out.since = *beat->since_ms / 1000.0;
        return out;
    }
    std::vector<float> music_samples(int count, int frames, bool stereo) override { return music_listen::heard_samples(count, frames, stereo); }
    std::vector<MusicHit> music_hits() override {
        std::vector<MusicHit> out;
        for (const auto& hit : music_listen::take_hits())
            out.push_back({hit.kind == music_listen::Hit::Kind::beat, hit.strength, hit.bpm, hit.band});
        return out;
    }
    std::optional<MusicLevels> game_audio_levels() override {
        const auto levels = game_listen::heard_levels();
        if (!levels) return std::nullopt;
        return MusicLevels{levels->left, levels->right, levels->peak, levels->rms};
    }
    std::vector<float> game_audio_spectrum(int bands) override { return game_listen::heard_spectrum(bands); }
    std::optional<MusicBeat> game_audio_beat() override {
        const auto beat = game_listen::heard_beat();
        if (!beat) return std::nullopt;
        MusicBeat out{beat->bpm, beat->confidence, beat->phase, std::nullopt};
        if (beat->since_ms) out.since = *beat->since_ms / 1000.0;
        return out;
    }
    std::vector<MusicHit> game_audio_hits() override {
        std::vector<MusicHit> out;
        for (const auto& hit : game_listen::take_hits())
            out.push_back({hit.kind == music_listen::Hit::Kind::beat, hit.strength, hit.bpm, hit.band});
        return out;
    }
    Progress progress() override {
        const auto model = local_profile_progression();
        Progress p;
        p.available = model.available;
        for (const auto& d : model.districts) p.districts.push_back({d.id, d.name, static_cast<int>(d.rank)});
        for (const auto& c : model.challenges)
            p.challenges.push_back({c.id, c.type, c.neighborhood, static_cast<int>(c.attempts), static_cast<int>(c.completed_goals.size()),
                                    static_cast<int>(c.goal_count)});
        p.score = static_cast<double>(model.score);
        p.score_cap = static_cast<double>(model.score_cap);
        p.score_level = model.score_level;
        return p;
    }
    std::optional<std::string> setting(std::string_view name) override { return named_setting_value(name); }
    std::string set_setting(std::string_view plugin, std::string_view name, std::optional<std::string> value) override {
        return held_settings::set(plugin, name, std::move(value));
    }
    std::vector<std::string> setting_names() override { return named_setting_names(); }

    // ---- input -------------------------------------------------------------------------------------------
    std::string bind(std::string_view plugin, std::string_view action, std::uint32_t combo) override {
        if (combo && !valid_action_binding(combo)) return "that is not a key or pad combo"; // (0: none of its own)
        binds_[{std::string(plugin), std::string(action)}].own = combo;
        publish_binds();
        return {};
    }
    // Each bind's press, once, while the game itself has the input (no menu, console or text box).
    // The player's own combo from the Binds page wins over the plugin's.
    std::vector<std::pair<std::string, std::string>> take_presses() override {
        apply_rebinds();
        std::vector<std::pair<std::string, std::string>> presses;
        if (binds_.empty()) return presses;
        ControllerInput input;
        DingoSDKOverlayReadControllerInput(&input, false);
        for (auto& [key, bind] : binds_)
            if (bind.latch.update(combo_in_use(key, bind), input, false)) presses.push_back(key);
        return presses;
    }
    std::string host_throwdown(std::string_view plugin, std::string_view series, std::vector<std::uint64_t> players, int most) override {
        if (!multiplayer_session_active()) return "not in a session";
        if (!thrower_.empty() && thrower_ != plugin) {
            const auto status = multiplayer::throwdown_relay_host_status();
            if (status == "asked" || status == "spawning" || status == "open") return thrower_ + " is hosting a drop";
        }
        auto why = multiplayer::throwdown_relay_host(std::string(series), std::move(players), static_cast<std::uint32_t>(std::max(most, 0)));
        if (why.empty()) thrower_ = plugin;
        return why;
    }
    void cancel_throwdown(std::string_view plugin) override {
        if (thrower_ != plugin) return;
        multiplayer::throwdown_relay_cancel_host(); // its status says "cancelled" from the relay's next tick
    }
    std::string throwdown_status(std::string_view plugin) override {
        return thrower_ == plugin ? multiplayer::throwdown_relay_host_status() : std::string{};
    }
    // ---- board -----------------------------------------------------------------------------------------
    std::optional<std::array<BoardBone, 16>> board_bones() override {
        const auto drawn = board_pose::read();
        if (!drawn) return std::nullopt;
        std::array<BoardBone, 16> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = {(*drawn)[i].position, (*drawn)[i].rotation, (*drawn)[i].scale};
        return out;
    }
    std::string board_set(std::string_view plugin, int bone, const BoardBone& value, bool world) override {
        return board_pose::set(plugin, bone, {value.position, value.rotation, value.scale}, world ? board_pose::Space::world : board_pose::Space::local);
    }
    std::string board_mount(std::string_view plugin, std::optional<BoardMount> mount) override {
        const auto now = GetTickCount64();
        if (!mounter_.empty() && mounter_ != plugin && now < mount_at_ + 300) return mount ? mounter_ + " places the board" : std::string{};
        if (!mount) {
            if (mounter_ == plugin) {
                skater_animation::board_mount(std::nullopt);
                mounter_.clear();
            }
            return {};
        }
        mounter_ = plugin;
        mount_at_ = now;
        skater_animation::BoardMount out;
        out.place.position = mount->position;
        out.place.rotation = mount->rotation;
        out.with_skater = mount->with_skater;
        out.weight = mount->weight;
        for (const auto& bone : mount->bones) out.bones.push_back({static_cast<std::uint8_t>(bone.bone), bone.position, bone.rotation});
        skater_animation::board_mount(out);
        return {};
    }
    std::string board_hide(std::string_view plugin, int bone, bool everyone) override { return board_pose::hide(plugin, bone, everyone); }
    void board_clear(std::string_view plugin, int bone) override { board_pose::clear(plugin, bone); }
    std::string board_scale(std::string_view plugin, int bone, std::optional<Vec3> size) override { return board_pose::scale(plugin, bone, size); }
    void board_park(std::string_view plugin, std::vector<int> bones, std::string_view variant) override { board_pose::park(plugin, std::move(bones), variant); }
    std::string board_toss(std::string_view plugin, std::vector<int> bones, const Vec3& velocity, const Vec3& spin, float ground) override {
        return board_pose::toss(plugin, std::move(bones), velocity, spin, ground);
    }
    std::string board_fit(std::string_view plugin, std::optional<BoardFit> fit, std::string_view variant) override {
        if (!fit) return board_pose::fit(plugin, std::nullopt, variant);
        return board_pose::fit(plugin, board_pose::Fit{fit->plates, fit->axle}, variant);
    }
    std::optional<std::vector<BoardParameter>> board_parameters(int part, bool preview = false) override {
        const auto found = board_material::read(static_cast<board_material::Part>(part), preview);
        if (!found) return std::nullopt;
        std::vector<BoardParameter> out;
        for (const auto& p : *found) {
            using board_material::Kind;
            const char* type = p.kind == Kind::colour ? "colour" : p.kind == Kind::number ? "number" : p.kind == Kind::integer ? "integer"
                             : p.kind == Kind::toggle ? "switch" : "other";
            out.push_back({p.key, type, p.value, p.integer, p.inherited});
        }
        return out;
    }
    std::string board_set_parameter(std::string_view plugin, int part, std::uint64_t key, std::array<float, 3> value, bool colour, bool preview = false) override {
        return board_material::set(plugin, static_cast<board_material::Part>(part), key, value, colour, preview);
    }
    void board_clear_parameter(std::string_view plugin, int part, std::optional<std::uint64_t> key, bool preview = false) override {
        board_material::clear(plugin, part < 0 ? std::nullopt : std::optional(static_cast<board_material::Part>(part)), key, preview);
    }
    // ---- variants ------------------------------------------------------------------------------------
    // The mod's folder is read again at most every 2 s: a menu page asks every frame.
    std::optional<VariantState> variants(std::string_view plugin, const std::filesystem::path& package) override {
        const auto now = GetTickCount64();
        auto& kept = variant_reads_[std::string(plugin)];
        if (!kept.at || now - kept.at > 2000) {
            std::vector<std::string> notes;
            const auto mod = mods::describe_mod(package, std::string(plugin), notes);
            kept.declared = mod.variants.has_value();
            kept.installed = kept.declared ? mods::installed_variants(mod) : std::vector<std::string>{};
            kept.at = now;
        }
        if (!kept.declared) return std::nullopt;
        return VariantState{kept.installed, mods::chosen_variant(plugin), mods::variant_in_play(plugin), mods::board_shape_in_play(plugin).has_value()};
    }
    std::string choose_variant(std::string_view plugin, const std::filesystem::path& package, std::string_view variant, bool now) override {
        if (splitscreen_paths::is_guest_process()) return "splitscreen guests cannot change mod variants";
        const auto state = variants(plugin, package);
        if (!state) return "its mod declares no variants";
        std::string name(variant);
        for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (std::find(state->installed.begin(), state->installed.end(), name) == state->installed.end()) return "its mod has no variant " + name;
        if (now && live_mods::busy()) return "the mods are being applied";
        if (!mods::save_variant(plugin, name)) return "the choice could not be saved";
        // (A variant that is a board shape is in the game already: the board changes, and nothing is merged or loaded. That
        // is asked first: the one in play for this mod is not on the board while the player has another mod's.)
        if (now && !mods::choose_board_shape(plugin, name) && name != state->in_play)
            return live_mods::apply_variant(plugin, name);
        return {};
    }
    // ---- outfit --------------------------------------------------------------------------------------
    std::string outfit_set(std::string_view plugin, std::string_view slot, std::string_view item, std::vector<float> placement, bool covers) override {
        return outfit_overlay::set(std::string(plugin), std::string(slot), std::string(item), std::move(placement), covers);
    }
    void outfit_clear(std::string_view plugin, std::string_view slot) override { outfit_overlay::clear(plugin, slot); }
    std::string outfit_find(std::string_view ending) override { return outfit_overlay::find_item(ending); }
    std::vector<OutfitSlot> outfit_slots() override {
        std::vector<OutfitSlot> out;
        for (auto& s : outfit_overlay::slots()) out.push_back({std::move(s.name), std::move(s.item), std::move(s.parameters)});
        return out;
    }
    std::string outfit_status() override { return outfit_overlay::status(); }
    std::string outfit_on_top(std::string_view plugin, std::vector<std::string> items) override {
        return outfit_overlay::set_layers(std::string(plugin), std::move(items));
    }
    OnTop outfit_on_top_state(std::string_view plugin) override {
        auto layers = outfit_overlay::layers(plugin);
        return {std::move(layers.items), std::move(layers.worn), std::move(layers.note)};
    }
    std::string outfit_stand_ins(std::string_view plugin, std::optional<StandIns> wanted) override {
        if (!wanted) {
            multiplayer::stand_ins::clear(plugin);
            return {};
        }
        multiplayer::stand_ins::Policy policy;
        policy.owner = std::string(plugin);
        policy.pick = wanted->random ? multiplayer::stand_ins::Pick::random : multiplayer::stand_ins::Pick::first;
        policy.parts = static_cast<multiplayer::stand_ins::Parts>(std::clamp(wanted->parts, 0, 2));
        policy.items = std::move(wanted->items);
        policy.exclude = std::move(wanted->exclude);
        policy.seed = wanted->seed;
        return multiplayer::stand_ins::set(std::move(policy));
    }
    std::uint64_t effect_create(std::string_view plugin, const EffectRequest& request) override { return effects::create(plugin, request); }
    EffectBundleState effect_bundle(std::string_view plugin, std::string_view bundle, std::string_view asset) override {
        return effects::load_bundle(plugin, bundle, asset);
    }
    void effect_move(std::string_view plugin, std::uint64_t id, const EffectMatrix& transform) override { effects::move(plugin, id, transform); }
    void effect_stop(std::string_view plugin, std::uint64_t id) override { effects::stop(plugin, id); }
    void effect_opacity(std::string_view plugin, std::uint64_t id, float value) override { effects::opacity(plugin, id, value); }
    void effect_release(std::string_view plugin, std::uint64_t id) override { effects::release(plugin, id); }
    std::vector<std::uint64_t> effects_live(std::string_view plugin) override { return effects::live(plugin); }
    void effects_clear(std::string_view plugin) override { effects::clear(plugin); }
    std::pair<bool, std::uint64_t> effects_state() override { return effects::status(); }
    // ---- the skater's physics ------------------------------------------------------------------------
    SkaterNews take_skater_news() override {
        skater_events::want();
        SkaterNews news;
        for (const auto& l : skater_events::take_landings()) news.landings.push_back({l.down_speed, l.speed, l.rail});
        for (const auto& h : skater_events::take_hits())
            news.hits.push_back({skater_body::names[std::min<std::size_t>(h.bone, skater_body::count - 1)], h.impact, h.vehicle, h.board});
        for (const auto& f : skater_events::take_falls()) {
            SkaterNews::Fall fall{f.seconds, f.left, f.right, {}};
            for (std::size_t i = 1; i < skater_body::count; ++i)
                if (f.impact[i] > 0 || f.slide[i] > 0) fall.bones.push_back({skater_body::names[i], f.impact[i], f.slide[i]});
            news.falls.push_back(std::move(fall));
        }
        return news;
    }
    std::vector<PhysicsStep> take_physics_steps() override {
        skater_events::want_steps();
        std::vector<PhysicsStep> out;
        NoBailSkater owner;
        const bool owned = no_bail_skater(owner);
        for (const auto& news : skater_events::take_steps()) {
            if (!owned || news.entity != owner.entity || news.rig != owner.rig) continue;
            const auto& s = news.step;
            PhysicsStep step{news.at, s.seconds, s.wipeout, s.airborne, s.ragdoll, std::nullopt, s.spin, {}, {}, s.state};
            if (s.velocity) step.velocity = Vec3{(*s.velocity)[0], (*s.velocity)[1], (*s.velocity)[2]};
            for (std::size_t i = 1; i < skater_body::count; ++i) {
                const auto& c = s.body.bodies[i];
                if (const auto& pose = s.poses[i]) step.poses.emplace(skater_body::names[i], PhysicsStep::Pose{pose->transform, pose->velocity});
                if (!c.touching) continue;
                const float slide = std::sqrt(c.slide[0] * c.slide[0] + c.slide[1] * c.slide[1] + c.slide[2] * c.slide[2]);
                step.bodies.push_back({skater_body::names[i], c.impact, std::isfinite(slide) ? slide : 0.0f, c.hit.board, c.hit.vehicle,
                                      c.hit.world || c.hit.kind_5 || c.hit.kind_11, c.point, c.normal});
            }
            out.push_back(std::move(step));
        }
        return out;
    }
    std::string xray(std::string_view plugin, bool on) override {
        if (!xray::available()) return "the x-ray is unavailable for this game build";
        xray::prepare(plugin, on);
        return {};
    }
    std::string hide_skater(std::string_view plugin, bool hidden) override {
        if (!xray::hide(plugin, hidden)) return "hiding the skater is unavailable for this game build";
        return {};
    }
    std::string hud_corner(std::string_view plugin, bool hidden) override {
        hud_corner::ask(plugin, hidden);
        return {};
    }
    std::string score_line(std::string_view plugin, const std::optional<ScoreLine>& line) override {
        if (line) {
            if (auto why = score_line_refusal(); !why.empty()) {
                score_line::ask(plugin, std::nullopt); // a refused line does not stay up
                return why;
            }
        }
        return score_line::ask(plugin, line);
    }
    std::string game_speed(std::string_view plugin, float speed) override {
        if (speed < 1.0f && multiplayer_session_active()) return "never in a multiplayer session";
        game_speed::ask(plugin, speed);
        return {};
    }
    float game_speed_now() override { return game_speed::current(); }
    std::string shape_launch(std::string_view plugin, std::string_view from, std::optional<LaunchShape> shape) override {
        const auto kind = launches::from_name(from);
        if (!kind) return "a launch is out of a grind, ollie, no_comply or boneless";
        std::optional<launches::Shape> s;
        if (shape) s = launches::Shape{shape->across, shape->along, shape->up};
        return launches::shape(plugin, *kind, s);
    }
    std::string set_throwdown_mode(std::string_view plugin, const ThrowdownMode& m) override {
        multiplayer::custom_throwdowns::Mode mode;
        mode.plugin = plugin;
        mode.id = m.id;
        mode.name = m.name;
        mode.description = m.description;
        mode.art = m.art;
        mode.flag = m.flag;
        mode.replaces = m.replaces;
        mode.card = m.card;
        mode.order = m.order;
        mode.color = m.color;
        mode.min_players = m.min_players;
        mode.max_players = m.max_players;
        mode.players = m.players;
        mode.cursor_height = m.cursor_height;
        return multiplayer::custom_throwdowns::set_mode(std::move(mode));
    }
    // ---- the throwdown kit -------------------------------------------------------------------------
    std::string publish_throwdown_ui(std::string_view plugin, const Json& document) override { return throwdowns::kit::publish(plugin, document); }
    bool throwdown_flag_begin(std::string_view mode, std::uint32_t game, const throwdowns::kit::flag::Options& options) override {
        return throwdowns::kit::flag::begin(mode, game, options);
    }
    throwdowns::kit::flag::State throwdown_flag_state() override { return throwdowns::kit::flag::state(); }
    // Only the plugin whose mode the registration is may let it go.
    void throwdown_flag_leave(std::string_view plugin) override {
        if (throwdowns::kit::flag::state().mode.starts_with(std::string(plugin) + "/")) throwdowns::kit::flag::leave();
    }
    // ---- files: <game>/Mods/.reskate_plugin_data/<plugin>/ (mod_list.h plugin_data_folder) -------------
    // (1 MB a file and 1000 files until 2.1.5: a plugin that keeps a library of clips, or of anything it
    // makes from the game, passed both.)
    static constexpr std::size_t most_file_bytes = 512u << 20, most_files = 50000;
    // Before 2026-10-20 the folder was Mods/.reskate/data/<plugin>/, which a full merge deletes. The
    // merge moves what is still there first (mods::keep_plugin_data); a merge that kept its patch did
    // not run it, so the first look for a plugin's folder does.
    static void move_old_data() {
        static std::once_flag once;
        std::call_once(once, [] {
            for (const auto& plugin : mods::keep_plugin_data(game_folder() / mods::mods_folder))
                logging::write(logging::Level::info, logging::Channel::plugins,
                    "Plugins: " + plugin + "'s data folder moved to Mods/" + mods::plugin_data_folder);
        });
    }
    // The plugin's folder and the path in it, or why not. A path that resolves outside the folder
    // (through a junction someone made in it) is refused.
    static std::string data_file(std::string_view plugin, std::string_view path, std::filesystem::path& root, std::filesystem::path& file) {
        try {
            // "<folder>:<path>": a folder beside the game the plugin's manifest names (the API checked it does).
            if (const auto colon = path.find(':'); colon != std::string_view::npos) {
                const auto name = path.substr(0, colon);
                if (!granted_folder_name(name)) return "not a folder a plugin may be granted";
                root = game_folder() / std::filesystem::path(std::string(name));
                path = path.substr(colon + 1);
                std::error_code status;
                if (std::filesystem::exists(root, status) && !std::filesystem::is_directory(root, status)) return "a file is there, not a folder";
            } else {
                root = game_folder() / mods::mods_folder / mods::plugin_data_folder / std::filesystem::path(std::string(plugin));
                move_old_data();
            }
            file = path.empty() ? root : root / std::filesystem::path(std::string(path));
            std::error_code error;
            const auto real_root = std::filesystem::weakly_canonical(root, error);
            const auto real_file = error ? std::filesystem::path{} : std::filesystem::weakly_canonical(file, error);
            if (error) return "the data folder cannot be read";
            const auto relative = real_file.lexically_relative(real_root);
            if (relative.empty() || *relative.begin() == "..") return "outside the data folder";
            return {};
        } catch (const std::exception& e) {
            return e.what();
        }
    }
    std::string files_list(std::string_view plugin, std::string_view folder, std::vector<std::string>& names) override {
        std::filesystem::path root, at;
        if (auto why = data_file(plugin, folder, root, at); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::exists(at, error)) return folder.empty() ? std::string{} : std::string("not found");
        if (!std::filesystem::is_directory(at, error)) return "not a folder";
        for (std::filesystem::directory_iterator it(at, error), end; !error && it != end && names.size() < most_files; it.increment(error)) {
            auto name = it->path().filename().string();
            if (name.ends_with(".tmp")) continue; // a write going on
            if (it->is_directory(error)) name += "/";
            names.push_back(std::move(name));
        }
        if (error) return "the folder cannot be read";
        std::sort(names.begin(), names.end());
        return {};
    }
    std::string files_read(std::string_view plugin, std::string_view path, std::string& text) override {
        return files_read_bytes(plugin, path, text, most_file_bytes);
    }
    std::string files_read_bytes(std::string_view plugin, std::string_view path, std::string& text, std::size_t most) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error)) return "not found";
        const auto size = std::filesystem::file_size(file, error);
        if (error) return "the file cannot be read";
        if (size > most) return std::format("the file is larger than {} MB", most >> 20);
        std::ifstream in(file, std::ios::binary);
        text.resize(static_cast<std::size_t>(size));
        if (!in || !in.read(text.data(), static_cast<std::streamsize>(size))) return "the file cannot be read";
        return {};
    }
    std::string files_write(std::string_view plugin, std::string_view path, std::string_view text) override {
        return files_write_bytes(plugin, path, text, most_file_bytes);
    }
    std::string files_write_bytes(std::string_view plugin, std::string_view path, std::string_view text, std::size_t most) override {
        if (text.size() > most) return std::format("a file is at most {} MB", most >> 20);
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        if (std::filesystem::is_directory(file, error)) return "a folder is there";
        if (!std::filesystem::exists(file, error) && !room_for_a_file(root)) return "the folder holds 50000 files already";
        std::filesystem::create_directories(file.parent_path(), error);
        if (error) return "the folder cannot be made";
        auto temporary = file;
        temporary += ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) return "the file cannot be written";
        }
        std::filesystem::rename(temporary, file, error);
        if (error) {
            std::filesystem::remove(temporary, error);
            return "the file cannot be written";
        }
        return {};
    }
    // Whether `root` has room for one more file. Counting tens of thousands of files takes milliseconds,
    // so a count is kept for five seconds and only counted up meanwhile.
    bool room_for_a_file(const std::filesystem::path& root) {
        auto& known = file_counts_[root.native()];
        const auto now = GetTickCount64();
        if (!known.counted_at || now - known.counted_at > 5000) {
            std::error_code error;
            known.files = 0;
            if (std::filesystem::exists(root, error))
                for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error))
                    if (it->is_regular_file(error)) ++known.files;
            known.counted_at = now ? now : 1;
        }
        if (known.files >= most_files) return false;
        ++known.files;
        return true;
    }
    struct FileCount {
        std::size_t files{};
        std::uint64_t counted_at{};
    };
    std::map<std::wstring, FileCount> file_counts_;
    static double seconds_of(std::filesystem::file_time_type written) {
        // (Windows' file clock counts 100 ns from 1601; 11644473600 s lie between that and 1970.)
        return static_cast<double>(written.time_since_epoch().count()) / 1e7 - 11644473600.0;
    }
    std::string files_info(std::string_view plugin, std::string_view path, FileInfo& found) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::exists(file, error)) return "not found";
        found.folder = std::filesystem::is_directory(file, error);
        found.size = found.folder ? 0 : std::filesystem::file_size(file, error);
        const auto written = std::filesystem::last_write_time(file, error);
        if (error) return "it cannot be read";
        found.modified = seconds_of(written);
        return {};
    }
    std::string files_move(std::string_view plugin, std::string_view from, std::string_view to) override {
        std::filesystem::path root, source, target_root, target;
        if (auto why = data_file(plugin, from, root, source); !why.empty()) return why;
        if (auto why = data_file(plugin, to, target_root, target); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::exists(source, error)) return "not found";
        if (std::filesystem::is_directory(target, error)) return "a folder is there";
        if (!std::filesystem::exists(target, error) && target_root != root && !room_for_a_file(target_root)) return "the folder holds 50000 files already";
        std::filesystem::create_directories(target.parent_path(), error);
        if (error) return "the folder cannot be made";
        // (In place of a file there, in one step where Windows can: what a saved file is replaced with.)
        if (!MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))
            return "it cannot be moved";
        file_counts_.clear();
        return {};
    }
    std::string files_copy(std::string_view plugin, std::string_view from, std::string_view to) override {
        std::filesystem::path root, source, target_root, target;
        if (auto why = data_file(plugin, from, root, source); !why.empty()) return why;
        if (auto why = data_file(plugin, to, target_root, target); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::is_regular_file(source, error)) return "not found";
        if (std::filesystem::file_size(source, error) > most_file_bytes) return std::format("the file is larger than {} MB", most_file_bytes >> 20);
        if (std::filesystem::is_directory(target, error)) return "a folder is there";
        if (!std::filesystem::exists(target, error) && !room_for_a_file(target_root)) return "the folder holds 50000 files already";
        std::filesystem::create_directories(target.parent_path(), error);
        if (error) return "the folder cannot be made";
        if (!std::filesystem::copy_file(source, target, std::filesystem::copy_options::overwrite_existing, error) || error) return "it cannot be copied";
        return {};
    }
    std::string files_touch(std::string_view plugin, std::string_view path, double modified) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error)) return "not found";
        const auto ticks = static_cast<std::filesystem::file_time_type::rep>((modified + 11644473600.0) * 1e7);
        std::filesystem::last_write_time(file, std::filesystem::file_time_type(std::filesystem::file_time_type::duration(ticks)), error);
        return error ? std::string("its time cannot be set") : std::string{};
    }
    std::string files_recycle(std::string_view plugin, const std::vector<std::string>& paths) override {
        // SHFileOperation takes every path in one list, each ended by a zero and the list by another.
        std::wstring list;
        for (const auto& path : paths) {
            std::filesystem::path root, file;
            if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
            std::error_code error;
            if (file == root) return "the folder itself cannot be put in the Recycle Bin";
            if (!std::filesystem::exists(file, error)) return path + ": not found";
            list += file.native();
            list.push_back(L'\0');
        }
        if (list.empty()) return {};
        list.push_back(L'\0');
        SHFILEOPSTRUCTW operation{};
        operation.wFunc = FO_DELETE;
        operation.pFrom = list.c_str();
        // To the Recycle Bin, asking nothing and showing nothing; never deleted for good where there is no bin.
        operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;
        if (SHFileOperationW(&operation) != 0 || operation.fAnyOperationsAborted) return "they could not be put in the Recycle Bin";
        file_counts_.clear();
        return {};
    }
    std::string files_hash(std::string_view plugin, std::string_view path, std::string& digest) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error)) return "not found";
        try {
            digest = launcher::sha256_file(file);
        } catch (const std::exception&) {
            return "the file cannot be read";
        }
        return digest.empty() ? std::string("the file cannot be read") : std::string{};
    }
    std::string files_place(std::string_view plugin, std::string_view path, std::filesystem::path& file, std::uint64_t& stamp) override {
        std::filesystem::path root;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        stamp = 0;
        if (!std::filesystem::is_regular_file(file, error)) return {};
        const auto written = std::filesystem::last_write_time(file, error);
        const auto size = error ? 0 : std::filesystem::file_size(file, error);
        // (Never 0 for a file that is there.)
        if (!error) stamp = (static_cast<std::uint64_t>(written.time_since_epoch().count()) * 1099511628211ull ^ size) | 1;
        return {};
    }
    std::string files_remove(std::string_view plugin, std::string_view path) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::exists(file, error)) return "not found";
        if (std::filesystem::is_directory(file, error) && !std::filesystem::is_empty(file, error)) return "the folder is not empty";
        if (!std::filesystem::remove(file, error) || error) return "it cannot be removed";
        return {};
    }
    // ---- a zip that is a file: read and unpacked by plugin_zip_file.cpp ---------------------------------
    std::string zip_list(std::string_view plugin, std::string_view path, std::vector<zip_file::Entry>& entries) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, path, root, file); !why.empty()) return why;
        return zip_file::list(file, entries);
    }
    // The zip and the folder are placed here, and the folder's room counted, as for a file a plugin
    // writes; reading the zip, checking what is in it and the writes are the thread's.
    std::string files_unzip(std::string_view plugin, zip_file::Request request, std::shared_ptr<zip_file::Job> job) override {
        zip_file::Place place;
        std::filesystem::path root;
        if (auto why = data_file(plugin, request.zip, root, place.zip); !why.empty()) return why;
        if (auto why = data_file(plugin, request.folder, place.root, place.folder); !why.empty()) return why;
        std::error_code error;
        if (!std::filesystem::is_regular_file(place.zip, error)) return "not found";
        if (std::filesystem::exists(place.folder, error) && !std::filesystem::is_directory(place.folder, error)) return "a file is there, not a folder";
        // How many more files the folder's top may hold. The thread's files are not counted as they
        // land, so the count is taken again the next time it is asked for.
        if (!room_for_a_file(place.root)) return "the folder holds 50000 files already";
        auto& known = file_counts_[place.root.native()];
        place.room = most_files - (known.files - 1);
        known.counted_at = 0;
        return zip_file::unpack_later(std::move(request), std::move(place), std::move(job));
    }
    // ---- picture: drawn by plugin_picture.cpp, off this thread -----------------------------------------
    // Where a picture of the data folder is on disk; nothing for one that cannot be placed, and its
    // step then draws nothing.
    static std::filesystem::path data_picture(std::string_view plugin, std::string_view path) {
        std::filesystem::path root, file;
        return data_file(plugin, path, root, file).empty() ? file : std::filesystem::path{};
    }
    static void place_pictures(std::string_view plugin, std::vector<picture::Step>& steps) {
        for (auto& step : steps) {
            if (!step.picture.data.empty()) step.picture.file = data_picture(plugin, step.picture.data);
            place_pictures(plugin, step.steps);
        }
    }
    // The file is placed and counted here, as a file a plugin writes is; the drawing and the write
    // (beside it, then moved into place) are the thread's.
    std::string picture_make(std::string_view plugin, picture::Request request, std::shared_ptr<picture::Job> job) override {
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, request.path, root, file); !why.empty()) return why;
        std::error_code error;
        if (std::filesystem::is_directory(file, error)) return "a folder is there";
        if (!std::filesystem::exists(file, error) && !room_for_a_file(root)) return "the folder holds 50000 files already";
        std::filesystem::create_directories(file.parent_path(), error);
        if (error) return "the folder cannot be made";
        place_pictures(plugin, request.steps);
        picture::make_later(std::move(request), std::move(file), std::move(job));
        return {};
    }
    std::optional<double> picture_text_width(std::string_view, const picture::File& font, std::string_view text, float size) override {
        return picture::text_width(font.file, text, size);
    }
    std::optional<std::pair<std::uint32_t, std::uint32_t>> picture_size(std::string_view plugin, const picture::File& file) override {
        return picture::size_of(file.data.empty() ? file.file : data_picture(plugin, file.data));
    }
    // A plugin's own font: DirectWrite reads it (plugin_font.h), once a file, and the overlay sets its
    // texts by the same metrics (Extension/UI/Overlay/plugin_fonts.cpp).
    std::shared_ptr<const plugin_ui::detail::FontMetrics> plugin_font_metrics(std::string_view, std::string_view, const std::filesystem::path& file) override {
        return font::metrics(file);
    }
    // ---- ui.dialog ----------------------------------------------------------------------------------
    std::string dialog_open(std::string_view plugin, const DialogSpec& spec) override { return overlay::open_plugin_dialog(plugin, spec); }
    void dialog_close(std::string_view plugin, std::string_view id) override { overlay::close_plugin_dialog(plugin, id); }
    // ---- skater.push / hold --------------------------------------------------------------------------
    // A velocity the next on-board physics step writes (Extension/Skater/skater_push.h), and a hold
    // that keeps the board still. Both are written on the game's stock physics only (client_noclip.cpp):
    // without it they would be dropped unseen, so they say so.
    static constexpr char needs_stock_physics[] = "needs the game's stock physics: reskate.physics.competition(true) first";
    std::string skater_push(std::string_view, const Vec3& velocity) override {
        if (!::dingosdk::skater_push::valid(velocity)) return "a push is horizontal (y 0) and at most 120 m/s";
        if (!competition_stock_physics()) return std::string("a push ") + needs_stock_physics;
        ::dingosdk::skater_push::request(velocity);
        return {};
    }
    std::string skater_push_wait(std::string_view) override {
        ::dingosdk::skater_push::wait();
        return {};
    }
    std::string skater_push_reset(std::string_view) override {
        ::dingosdk::skater_push::reset();
        return {};
    }
    std::string skater_hold(std::string_view plugin, bool on) override {
        if (on && !competition_stock_physics()) return std::string("a hold ") + needs_stock_physics;
        if (on) hold_owner_ = plugin;
        else if (hold_owner_ != plugin) return {};
        else hold_owner_.clear();
        ::dingosdk::skater_push::hold(on);
        return {};
    }
    void remove_throwdown_mode(std::string_view plugin, std::string_view id) override {
        multiplayer::custom_throwdowns::remove_mode(plugin, id);
    }
    std::vector<LaunchNews> take_launches() override {
        std::vector<LaunchNews> out;
        for (auto& l : launches::take()) {
            LaunchNews news{launches::name(l.from), l.game, l.velocity, std::nullopt, l.travel_speed, std::move(l.reason), std::move(l.by)};
            if (l.travel[0] != 0 || l.travel[1] != 0) news.travel = l.travel;
            out.push_back(std::move(news));
        }
        return out;
    }
    // A speed boost: off where the session's host turned boosts off, and while a throwdown runs.
    std::string cruise(std::string_view, float speed, bool may_slow) override {
        if (speed > 0 && multiplayer_session_active() && !session_boosts_allowed()) return "the host has turned boosts off";
        if (speed > 0 && multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        set_plugin_cruise(speed, may_slow);
        return {};
    }
    bool skater_held(std::string_view plugin) override { return freezers_.contains(std::string(plugin)) && noclip_active(); }
    std::string fly(std::string_view plugin, std::optional<Vec3> velocity) override {
        if (!velocity) {
            set_plugin_flight({}, false);
            return {};
        }
        if (!freezers_.contains(std::string(plugin))) return "the skater is not held: reskate.skater.freeze(true) first";
        set_plugin_flight(*velocity, true);
        return {};
    }
    std::string set_velocity(std::string_view plugin, const Vec3& velocity, bool add, const VelocityOptions& options) override {
        // The velocity would be written to the skater off the board, where a follow places it.
        if (owned_bodies::following()) return "the skater is following a plugin's body";
        if (multiplayer_session_active() && !session_boosts_allowed()) return "the host has turned boosts off";
        if (multiplayer::local_throwdown_active() && !competition_stock_physics()) return "not while a throwdown runs";
        const std::array<float, 3> spin = options.spin ? std::array<float, 3>{(*options.spin)[0], (*options.spin)[1], (*options.spin)[2]}
                                                       : std::array<float, 3>{};
        velocity_sequence_ = set_plugin_velocity(velocity, add, add ? 0 : options.hold_steps, options.spin ? &spin : nullptr);
        velocity_asker_ = plugin;
        return {};
    }
    // A warp moves the skater as a teleport does and keeps its speed as a set velocity does: refused under either of the
    // host's rules (teleporting, boosts).
    std::string warp(std::string_view plugin, const std::array<float, 9>& turn, const Vec3& from, const Vec3& to, const WarpOptions& options) override {
        if (owned_bodies::following()) return "the skater is following a plugin's body";
        if (competition_stock_physics()) return "not in a competition";
        if (!session_noclip_allowed()) return "the host has turned teleporting off";
        if (multiplayer_session_active() && !session_boosts_allowed()) return "the host has turned boosts off";
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        try { if (local_skater_teleport_pending()) return "a teleport is under way"; } catch (...) { return "the skater is not ready"; }
        std::uint64_t sequence{};
        if (const char* why = set_plugin_warp(turn, {from[0], from[1], from[2]}, {to[0], to[1], to[2]}, options.bail_grace_ms, options.level_out,
                                              options.airborne, &sequence))
            return why;
        warp_sequence_ = sequence;
        warp_asker_ = plugin;
        return {};
    }
    // A flip's speed is a trick setting like the trainer's flip speed: the host's word and no throwdown.
    std::string flip_speed(std::string_view plugin, float factor) override {
        if (factor != 1 && multiplayer_session_active() && !session_boosts_allowed()) return "the host has turned boosts off";
        if (factor != 1 && multiplayer::local_throwdown_active() && !competition_stock_physics()) return "not while a throwdown runs";
        return trainer::plugin_flip_speed(plugin, factor, 300);
    }
    std::string hide_pad(std::string_view plugin, const PadHidden& h) override {
        if (const char* why = pad_hide::hide(plugin, {h.left_trigger, h.right_trigger, h.left_x_grinding, h.right_stick, h.left_stick_click,
                                                      h.right_stick_click, static_cast<std::uint16_t>(h.buttons & ~input::menu_button), h.chords}))
            return why;
        return {};
    }
    std::optional<Vec3> board_spin() override { return skater_events::board_spin(); }
    std::optional<Vec3> board_velocity() override {
        skater_events::want();
        return skater_events::board_velocity();
    }
    std::optional<SlamNews> last_slam() override {
        const auto slam = skater_events::last_slam();
        if (!slam.at) return std::nullopt;
        return SlamNews{slam.force, slam.cause, static_cast<double>(GetTickCount64() - slam.at)};
    }
    std::string skydive() override {
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        if (!input_allowed()) return "gameplay input is unavailable";
        NoBailSkater skater;
        if (!no_bail_skater(skater)) return "the local skater is unavailable";
        no_bail_request_skydive();
        return {};
    }
    std::string wipeout(float force) override {
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        no_bail_request_wipeout(std::clamp(force, 0.5f, 3.0f));
        return {};
    }
    // ---- audio ---------------------------------------------------------------------------------------
    std::uint64_t play_sound(std::string_view plugin, SoundStart sound) override {
        plugin_sound::Voice voice;
        voice.owner = plugin;
        voice.wave = std::move(sound.wave);
        voice.stream = std::move(sound.stream);
        voice.music_loop = sound.music_loop;
        voice.clear = sound.clear;
        voice.sample_range = sound.sample_range;
        voice.volume = sound.volume;
        voice.pitch = sound.pitch;
        voice.range = sound.range;
        voice.throttle = sound.throttle;
        voice.speed = sound.speed;
        voice.loop = sound.loop;
        voice.position = sound.position;
        voice.listener = sound.listener;
        return plugin_sound::start(std::move(voice));
    }
    bool change_sound(std::string_view plugin, std::uint64_t id, const SoundChange& change) override {
        auto* voice = plugin_sound::find(id, plugin);
        if (!voice) return false;
        if (change.volume) voice->volume = *change.volume;
        if (change.pitch) voice->pitch = *change.pitch;
        if (change.range) voice->range = *change.range;
        if (change.throttle) voice->throttle = *change.throttle;
        if (change.speed) voice->speed = *change.speed;
        if (change.position) voice->position = *change.position;
        if (change.listener) voice->listener = *change.listener;
        return true;
    }
    void stop_sound(std::string_view plugin, std::uint64_t id) override { plugin_sound::stop(id, plugin); }
    bool sound_playing(std::string_view plugin, std::uint64_t id) override { return plugin_sound::find(id, plugin) != nullptr; }
    // ---- input -------------------------------------------------------------------------------------
    bool camera_mine(std::string_view plugin) const { return !camera_holder_.empty() && camera_holder_ == plugin && camera_shown_; }
    std::optional<FlightInput> flight_input(std::string_view plugin) override {
        const auto now = GetTickCount64();
        if (!camera_mine(plugin) && (capturer_ != plugin || !capturing())) return std::nullopt;
        // Read once a tick: the mouse's movement is used up as it is read.
        if (now - flight_read_at_ > 4) {
            flight_read_at_ = now;
            overlay::FlightInput in;
            DingoSDKOverlayReadFlightInput(&in, true, false);
            flight_ = in.active ? std::optional<FlightInput>(FlightInput{in.right, in.up, in.forward, in.look_x, in.look_y, in.boost})
                                : std::nullopt;
        }
        return flight_;
    }
    std::optional<RailTarget> rail_target() override {
        const auto value = grind_target::read();
        if (!value) return std::nullopt;
        return RailTarget{value->available, value->targeting, value->direction};
    }
    // Choosing the rail, physics outputs and gameplay options are boosts like flip_speed's: not where
    // the host has turned boosts off, nor in a throwdown on stock physics. Releasing always works.
    static std::string boost_refusal() {
        if (multiplayer_session_active() && !session_boosts_allowed()) return "the host has turned boosts off";
        if (multiplayer::local_throwdown_active() && !competition_stock_physics()) return "not while a throwdown runs";
        return {};
    }
    std::string select_rail_target(std::string_view plugin, std::optional<int> type, bool negative) override {
        if (type && !input_allowed()) return "gameplay input is unavailable";
        if (type) if (auto why = boost_refusal(); !why.empty()) return why;
        return grind_target::request(plugin, type, negative);
    }
    std::optional<SkaterFrame> skater_frame() override {
        namespace layout = addr::animation_values;
        NoBailSkater skater{}, after{};
        std::uintptr_t source{}, root{}, exported{};
        std::array<std::uint8_t, 3> export_flags{};
        std::array<std::uint8_t, 5> flags{};
        std::uint8_t backwards{}; std::uint32_t context{}, basis{};
        SkaterFrame result;
        if (!no_bail_skater(skater) || !memory::peek(skater.core + layout::frame_source, source) ||
            !dingosdk::animation_values::pointer(source) || !memory::peek(source + layout::frame_flags, flags) ||
            flags[0] > 1 || flags[2] > 1 || flags[3] > 1 || flags[4] > 1 || flags[2] + flags[3] != 1 ||
            !memory::peek(skater.context + layout::frame_context, context) || (flags[4] != 0) != ((context & layout::native_mask) != 0) ||
            !memory::peek(skater.context + layout::basis_context, basis) || (flags[0] != 0) != ((basis & layout::basis_mask) != 0) ||
            !memory::peek(skater.core + layout::state_root, root) || !dingosdk::animation_values::pointer(root) ||
            !memory::peek(root + layout::export_state, exported) || !dingosdk::animation_values::pointer(exported) ||
            !memory::peek(exported + layout::exported_flags, export_flags) ||
            export_flags[0] != flags[4] || export_flags[1] != flags[2] || export_flags[2] != flags[3] ||
            !memory::peek(skater.core + layout::core_position, result.position) ||
            !memory::peek(skater.core + layout::core_forward, result.forward) ||
            !memory::peek(skater.core + layout::core_backwards, backwards) || backwards > 1 ||
            !no_bail_skater(after) || skater.core != after.core || skater.entity != after.entity) return std::nullopt;
        float length{};
        for (const auto v : result.forward) { if (!std::isfinite(v)) return std::nullopt; length += v * v; }
        for (const auto v : result.position) if (!std::isfinite(v)) return std::nullopt;
        if (length < 0.95f || length > 1.05f) return std::nullopt;
        static std::uintptr_t owner{}; static std::uint64_t serial{};
        if (owner != source) { owner = source; ++serial; }
        result.serial = serial; result.backwards = backwards != 0; result.mirrored = flags[2] != 0; result.fakie = flags[4] != 0; result.basis = flags[0] != 0;
        return result;
    }
    std::optional<FlipState> flip_state() override {
        NoBailSkater skater{}, after{};
        if (!no_bail_skater(skater)) return std::nullopt;
        const auto state = trainer::read_flip_state(skater.base, skater.entity);
        // Reject a despawn or local rider change during the read. No addresses leave the runtime.
        if (!state || !no_bail_skater(after) || skater.base != after.base ||
            skater.core != after.core || skater.entity != after.entity || skater.context != after.context)
            return std::nullopt;
        const auto flag = [](std::int8_t value) -> std::optional<bool> {
            if (value == 0) return false;
            if (value == 1) return true;
            return std::nullopt;
        };
        return FlipState{state.trick, flag(state.underflip_anim), flag(state.underflip_state),
                         flag(state.underflip_window)};
    }
    std::vector<AnimationValue> animation_values() override {
        NoBailSkater skater;
        std::vector<AnimationValue> result;
        if (!no_bail_skater(skater)) return result;
        for (const auto& [name, value] : dingosdk::animation_values::read(skater.base, skater.core))
            result.push_back({name, value.number, value.boolean, value.output});
        return result;
    }
    std::vector<AnimationValue> animation_values(const std::vector<std::string>& names, std::string_view level) override {
        NoBailSkater skater;
        std::vector<AnimationValue> result;
        if (!no_bail_skater(skater)) return result;
        const auto listed = dingosdk::animation_values::read(skater.base, skater.core);
        bool missing = false;
        for (const auto& name : names) {
            if (const auto at = listed.find(name); at != listed.end())
                result.push_back({name, at->second.number, at->second.boolean, at->second.output, true});
            else if (const auto value = animation_states::read(skater.base, skater.core, name))
                result.push_back({name, value->number, value->boolean, false, false});
            else if (!animation_states::known(name))
                missing = true;
        }
        animation_states::wanted(skater.base, level, missing, GetTickCount64());
        return result;
    }
    std::string set_animation_value(std::string_view name, double value) override {
        if (!input_allowed()) return "gameplay input is unavailable";
        if (auto why = boost_refusal(); !why.empty()) return why;
        NoBailSkater a{}, b{};
        if (!no_bail_skater(a)) return "the local skater is unavailable";
        const auto first = dingosdk::animation_values::read(a.base, a.core);
        const auto at = first.find(name);
        if (at == first.end() || !dingosdk::animation_values::writable(name, at->second)) return "not a live numeric physics output";
        if (!no_bail_skater(b) || a.base != b.base || a.core != b.core || a.entity != b.entity || a.context != b.context)
            return "the local skater changed";
        const auto second = dingosdk::animation_values::read(b.base, b.core);
        const auto again = second.find(name);
        if (again == second.end() || !dingosdk::animation_values::writable(name, again->second) ||
            again->second.address != at->second.address || again->second.descriptor != at->second.descriptor ||
            again->second.page != at->second.page || again->second.key != at->second.key) return "the animation property changed";
        const auto number = static_cast<float>(value);
        SIZE_T written{};
        return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(again->second.address), &number, sizeof(number), &written) &&
            written == sizeof(number) ? std::string{} : "the animation property could not be written";
    }
    std::optional<bool> gameplay_option(std::string_view name) override { return input::gameplay_options().get(name); }
    std::string hold_gameplay_option(std::string_view plugin, std::string_view name, std::optional<bool> value) override {
        if (value.has_value() && !input_allowed()) return "gameplay input is unavailable";
        if (value.has_value()) if (auto why = boost_refusal(); !why.empty()) return why;
        return input::gameplay_options().hold(plugin, name, value, GetTickCount64());
    }
    std::optional<PadInput> gamepad(int controller) override {
        if (!joystick::game_in_foreground()) return std::nullopt;
        overlay::Gamepad pad;
        {
            joystick::InputAccess access; // seen even while captured from the game
            pad = overlay::read_gamepad(controller);
        }
        if (!pad.valid) return std::nullopt;
        return PadInput{pad.left_x, pad.left_y, pad.right_x, pad.right_y, pad.left_trigger, pad.right_trigger, pad.buttons, pad.playstation};
    }
    void stop_rumble() noexcept {
        if (rumble_slot_ >= 0) (void)overlay::set_controller_rumble(rumble_slot_, 0, 0);
        rumble_slot_ = -1;
    }
    std::string rumble_pad(std::string_view plugin, float low, float high, unsigned ms) override {
        if (viewmodeler_ != plugin) return "only the plugin using the current viewmodel can rumble";
        if (!ms || (low == 0 && high == 0)) { stop_rumble(); return {}; }
        if (!input_allowed()) return "the game does not have gameplay input";
        const auto now = GetTickCount64();
        if (rumble_slot_ >= 0 && now < rumble_next_) return "a rumble pulse was just sent";
        const int slot = overlay::first_xinput_slot();
        if (slot < 0) return "there is no XInput controller";
        if (rumble_slot_ != slot) stop_rumble();
        if (!overlay::set_controller_rumble(slot, low, high)) return "the controller did not accept rumble";
        rumble_slot_ = slot;
        rumble_until_ = now + ms;
        rumble_next_ = now + 40;
        return {};
    }
    std::string write_pad(std::string_view plugin, unsigned controller, std::optional<PadInput> pad) override {
        if (!pad) return native_input_source::write_pad_output(plugin, controller, std::nullopt, GetTickCount64());
        if (!input_allowed()) return "the game does not have gameplay input";
        const auto axis = [](float v) { return static_cast<std::int16_t>(std::round(v * (v < 0 ? 32768.0f : 32767.0f))); };
        const input::PadOutput out{static_cast<std::uint16_t>(pad->buttons),
            static_cast<std::uint8_t>(std::round(pad->left_trigger * 255)), static_cast<std::uint8_t>(std::round(pad->right_trigger * 255)),
            axis(pad->left_x), axis(pad->left_y), axis(pad->right_x), axis(pad->right_y)};
        return native_input_source::write_pad_output(plugin, controller, out, GetTickCount64());
    }
    std::optional<StickInput> joystick(int device) override {
        if (!joystick::game_in_foreground()) return std::nullopt;
        const auto sample = joystick::poll(device);
        if (!sample.valid) return std::nullopt;
        // (Binds take a joystick's first six axes.)
        overlay::note_joystick(sample.buttons, {sample.axes[0], sample.axes[1], sample.axes[2], sample.axes[3], sample.axes[4], sample.axes[5]});
        return StickInput{sample.axes, sample.buttons, sample.name, sample.device};
    }
    std::vector<StickDevice> joysticks() override {
        std::vector<StickDevice> out;
        for (const auto& sample : joystick::list()) out.push_back({sample.device, sample.name});
        return out;
    }
    bool presents_input_scene(std::string_view plugin, std::uint64_t now) const noexcept {
        // A full-screen world replacement can own its controls, like a native plugin camera.
        return camera_mine(plugin) || (viewmodeler_ == plugin && now < input_scene_until_);
    }
    std::string capture_input(std::string_view plugin, bool on) override {
        if (!on) {
            if (capturer_ == plugin) capturer_.clear();
            return {};
        }
        const auto now = GetTickCount64();
        if (!presents_input_scene(plugin, now)) return "only while the plugin's camera or full-screen scene is shown";
        if (capturer_ != plugin && capture_held(now)) return "another plugin owns the gameplay input";
        capturer_ = plugin;
        capture_until_ = now + 250;
        return {};
    }
    // Who holds the gameplay input, also while an open game menu has it back for now: another plugin
    // cannot take it over in the menu.
    bool capture_held(std::uint64_t now) const noexcept {
        return !capturer_.empty() && now < capture_until_ && presents_input_scene(capturer_, now);
    }
    // Whether the gameplay input is kept from the game: not while a game menu is known to be open.
    bool capturing() const noexcept {
        const auto now = GetTickCount64();
        return !native_menu_observation::known_open(now) && capture_held(now);
    }
    // ---- skater.animation ---------------------------------------------------------------------------
    // The game's own clips, read in the background from the first ask.
    static std::shared_ptr<const anim_studio::game_clips::Library> game_clips_library(std::string& why) {
        auto library = anim_studio::game_clips::library();
        if (!library) {
            const auto failed = anim_studio::game_clips::failure();
            why = failed.empty() ? "the game's animations are still being read" : "the game's animations cannot be read: " + failed;
        }
        return library;
    }
    std::vector<std::string> game_clip_names(std::string_view containing, std::size_t most, std::string& why) override {
        const auto library = game_clips_library(why);
        return library ? library->names(containing, most) : std::vector<std::string>{};
    }
    std::optional<bool> clip_goofy(const ClipRef& clip) override {
        std::string why;
        const auto library = game_clips_library(why);
        return library && clip ? library->goofy(*clip) : std::nullopt;
    }
    ClipRef mirror_clip(const ClipRef& clip, std::string& why) override {
        const auto library = game_clips_library(why);
        if (!library || !clip) return nullptr;
        try {
            return std::make_shared<const anim_studio::Clip>(library->mirror(*clip));
        } catch (const std::exception& e) {
            why = e.what();
            return nullptr;
        }
    }
    ClipRef game_clip(std::string_view name, std::string& why) override {
        const auto library = game_clips_library(why);
        if (!library) return nullptr;
        try {
            return std::make_shared<const anim_studio::Clip>(library->load(name));
        } catch (const std::exception& e) {
            why = e.what();
            return nullptr;
        }
    }
    std::string play_clip(std::string_view plugin, ClipRef clip, float speed, float blend, bool loop, float at, bool paused, bool floor) override {
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        if (!player_.empty() && player_ != plugin && skater_animation::playing()) return player_ + " is playing a clip";
        player_ = plugin;
        skater_animation::play(skater_animation::Play{std::move(clip), speed, blend, loop, at, paused, floor});
        return {};
    }
    void seek_clip(std::string_view plugin, float seconds) override {
        if (player_ == plugin) skater_animation::seek(seconds);
    }
    void pause_clip(std::string_view plugin, bool paused) override {
        if (player_ == plugin) skater_animation::pause(paused);
    }
    std::optional<float> clip_time(std::string_view plugin) override {
        if (player_ != plugin || !skater_animation::playing()) return std::nullopt;
        return skater_animation::play_time();
    }
    void stop_clip(std::string_view plugin) override {
        if (player_ != plugin) return;
        skater_animation::play(std::nullopt);
        player_.clear();
    }
    bool clip_playing(std::string_view plugin) override { return player_ == plugin && skater_animation::playing(); }
    std::string screen_look(std::string_view plugin, std::optional<ScreenLook> look) override {
        const auto now = GetTickCount64();
        if (!looker_.empty() && looker_ != plugin && now < look_at_ + 300) return look ? looker_ + " has the screen's look" : std::string{};
        if (!look) {
            if (looker_ == plugin) {
                screen_look::clear();
                looker_.clear();
            }
            return {};
        }
        looker_ = plugin;
        look_at_ = now;
        screen_look::Settings s;
        s.bend = look->bend, s.fov = look->fov, s.age = look->age;
        s.edge_blur = look->edge_blur, s.edge_start = look->edge_start;
        s.bars = look->bars, s.hood = look->hood, s.grade = look->grade, s.soft = look->soft, s.scanlines = look->scanlines, s.grain = look->grain;
        s.dropouts = look->dropouts, s.head_switching = look->head_switching, s.tracking = look->tracking, s.smear = look->smear, s.iris = look->iris;
        s.rolling = look->rolling;
        s.tone = look->tone, s.tone_dark = look->tone_dark, s.tone_bright = look->tone_bright;
        s.tone_curve = look->tone_curve, s.tone_noise = look->tone_noise;
        s.strength = {look->bars_strength, look->hood_strength, look->grade_strength, look->soft_strength, look->scanlines_strength,
                      look->grain_strength, look->dropouts_strength, look->head_switching_strength, look->smear_strength};
        s.text = look->text;
        screen_look::set(s);
        return {};
    }
    std::string screen_shader(std::string_view plugin, std::optional<ScreenShader> shader) override {
        if (!shader) {
            screen_shader::clear(plugin);
            return {};
        }
        return screen_shader::set(plugin, shader->file, shader->bytes, shader->kind, shader->values, shader->layer);
    }
    std::string world_shader(std::string_view plugin, std::optional<WorldShader> shader) override {
        if (!shader) {
            world_shader::clear(plugin);
            sun_shadow::want(plugin, false);
            world_entities::follow(plugin, {});
            return {};
        }
        std::vector<world_entities::Follow> follows;
        for (const auto& [id, at] : shader->follow) follows.push_back({id, at});
        auto why = world_shader::set(plugin, shader->file, shader->bytes, shader->kind, shader->values, shader->heights, shader->body, shader->data_most,
                                     shader->layer, shader->memory, shader->sun_shadow, shader->menus, shader->view);
        // (Refused, the shader running stays as it was, and so do its follows and the sun's shadows.)
        if (why.empty()) {
            world_entities::follow(plugin, std::move(follows));
            sun_shadow::want(plugin, shader->sun_shadow);
            if (shader->view) xray::watch_views();
        }
        return why;
    }
    template <class Layers>
    static std::vector<ShaderLayer> shader_layers(const Layers& layers) {
        std::vector<ShaderLayer> out;
        for (const auto& l : layers) {
            using State = decltype(l.state);
            out.push_back({l.owner, l.name, l.layer, l.cost_ms,
                           l.off                         ? "off"
                           : l.state == State::ready   ? "ready"
                           : l.state == State::refused ? "refused"
                           : l.state == State::no_room ? "no_room"
                                                       : "compiling"});
        }
        return out;
    }
    std::vector<ShaderLayer> world_shaders() override { return shader_layers(world_shader::layers()); }
    std::vector<ShaderLayer> screen_shaders() override { return shader_layers(screen_shader::layers()); }
    std::string world_shader_data(std::string_view plugin, std::shared_ptr<const std::string> bytes, std::optional<std::size_t> at) override {
        return world_shader::set_data(plugin, std::move(bytes), at);
    }
    void world_shader_anchor(std::string_view plugin, std::optional<Vec3> at) override { world_shader::set_anchor(plugin, at); }
    std::optional<double> world_shader_cost(std::string_view plugin) override { return world_shader::cost_ms(plugin); }
    double world_shader_clock() override { return world_shader::clock_seconds(); }
    // ---- world views (Extension/Rendering/world_views.h) -----------------------------------------------
    static_assert(Game::world_view_slots == world_views::most, "a plugin's view slots are the renderer's");
    std::string doorways(std::string_view plugin, std::optional<std::array<Doorway, 2>> pair, const DoorwayOptions& options) override {
        if (!pair) {
            doorways::end(plugin);
            world_detail::release(plugin);
            return {};
        }
        if (owned_bodies::following()) {
            doorways::end(plugin);
            world_detail::release(plugin);
            return "the skater is following a plugin's body";
        }
        // (What comes out is given its velocity, as skater.set_velocity gives it: the same rule. Held 300 ms a call, the
        // pair ends that soon after the host turns boosts off.)
        if (!session_noclip_allowed() || (multiplayer_session_active() && !session_boosts_allowed())) {
            doorways::end(plugin);
            world_detail::release(plugin);
            return competition_stock_physics() ? "not in a competition"
                   : session_noclip_allowed()   ? "the host has turned boosts off"
                                                : "the host has turned teleporting off";
        }
        if (multiplayer::local_throwdown_active()) {
            doorways::end(plugin);
            world_detail::release(plugin);
            return "not while a throwdown runs";
        }
        std::array<doorways::End, 2> ends{};
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& d = (*pair)[i];
            ends[i] = {{d.point[0], d.point[1], d.point[2]}, {d.normal[0], d.normal[1], d.normal[2]}, {d.right[0], d.right[1], d.right[2]},
                       d.half_width, d.half_height, d.least_out, d.most_out};
            // (A copy no longer active, released or gone with its world, leaves the end with nothing behind it: going
            // through goes on as without one rather than stop between two ticks.)
            if (d.behind.generation) {
                const auto copy = owned_bodies::guarded_copy_body(d.behind_owner, d.behind, ends[i].behind_world, ends[i].behind_body);
                if (copy == owned_bodies::GuardedCopy::not_guarded) return "a doorway's behind is a collision copy made with guarded = true";
                if (copy == owned_bodies::GuardedCopy::gone) ends[i].behind_world = 0, ends[i].behind_body = 0;
            }
        }
        doorways::Options o;
        o.holes = options.holes, o.floor_fall = options.floor_fall, o.room_check = options.room_check, o.exact = options.exact;
        o.floor_angle = options.floor_angle, o.level_out = options.level_out, o.reenter_ms = options.reenter_ms, o.camera_hold_ms = options.camera_hold_ms;
        o.exit_solid_ms = options.exit_solid_ms;
        o.bail_grace_ms = options.bail_grace_ms;
        o.loop_gain = options.loop_gain, o.exit_centring = options.exit_centring, o.exit_margin = options.exit_margin;
        o.unstick = options.unstick, o.keep_floor = options.keep_floor, o.carry = options.carry, o.objects = options.objects;
        auto why = doorways::set(plugin, ends[0], ends[1], o);
        // keep_loaded: the world round each end loaded as round a player, so going through to a far one comes out where
        // the game has the level's collision (as its own teleport loads where it is going first).
        if (options.keep_loaded && why.empty()) {
            world_detail::start(base_);
            static_assert(world_detail::most_kept >= std::tuple_size_v<std::remove_cvref_t<decltype(*pair)>>, "a place kept for each end");
            for (std::size_t i = 0; i < pair->size(); ++i) (void)world_detail::keep(plugin, i, (*pair)[i].point);
        } else {
            world_detail::release(plugin);
        }
        return why;
    }
    void prepare_world_views() override {
        world_views::prepare(base_);
        xray::watch_views(); // (which camera each view was drawn with is seen there)
    }
    DoorwayState doorway_state(std::string_view plugin) override {
        const auto s = doorways::state(plugin);
        return {s.held, s.holes, s.crossings, s.last_from, s.last_ago_ms, s.why, s.carry};
    }
    std::string world_view(std::string_view plugin, int slot, std::optional<WorldView> view) override {
        if (!view) return world_views::set(base_, plugin, slot, std::nullopt);
        world_views::Ask ask;
        ask.through = view->through;
        ask.pose = view->pose;
        ask.fov = view->fov;
        ask.from = view->from, ask.to = view->to;
        ask.rotation = view->rotation;
        ask.clipped = view->clipped;
        ask.clip_point = view->clip_point, ask.clip_normal = view->clip_normal, ask.clip_strict = view->clip_strict;
        ask.scale = view->scale;
        ask.opening = view->opening;
        ask.shadows = view->shadows, ask.seen_through = view->seen_through;
        ask.keep_ms = view->keep_ms;
        ask.depth = view->depth;
        ask.opening_right = view->opening_right, ask.opening_up = view->opening_up;
        return world_views::set(base_, plugin, slot, ask);
    }
    WorldViewState world_view_state(std::string_view plugin, int slot) override {
        auto s = world_views::status(plugin, slot);
        return {std::move(s.state), std::move(s.why), s.width, s.height, s.age_ms, s.fitted, s.depth};
    }
    // ---- viewmodel -----------------------------------------------------------------------------------
    std::string viewmodel_load(std::string_view plugin, const std::filesystem::path& file, const std::vector<std::filesystem::path>& attachments) override {
        if (!viewmodeler_.empty() && viewmodeler_ != plugin) return viewmodeler_ + " has the viewmodel";
        viewmodeler_ = plugin;
        viewmodel::load(file,attachments);
        return {};
    }
    std::string viewmodel_prepare(std::string_view plugin,const std::filesystem::path& file,const std::vector<std::filesystem::path>& attachments) override {
        if (!viewmodeler_.empty()&&viewmodeler_!=plugin) return viewmodeler_+" has the viewmodel";
        if (file.empty()) {if(viewmodeler_==plugin)viewmodel::prepare({});return {};}
        viewmodeler_=plugin;viewmodel::prepare(file,attachments);return {};
    }
    std::string viewmodel_activate_prepared(std::string_view plugin) override {
        if (viewmodeler_!=plugin) return "this plugin has no viewmodel loaded";
        return viewmodel::activate_prepared();
    }
    void viewmodel_unload(std::string_view plugin) override {
        if (viewmodeler_ != plugin) return;
        viewmodel::unload();
        stop_rumble();
        input_scene_until_ = 0;
        viewmodeler_.clear();
    }
    std::optional<ViewmodelInfo> viewmodel_info(std::string_view plugin) override {
        if (viewmodeler_ != plugin) return std::nullopt;
        const auto now = viewmodel::info();
        ViewmodelInfo out;
        out.status = now.status == viewmodel::Status::ready ? "ready" : now.status == viewmodel::Status::failed ? "failed" : "loading";
        out.why = now.why;
        for (const auto& clip : now.clips) out.clips.emplace_back(clip.name, clip.duration);
        out.bones = now.bones;
        out.render_ready = now.render_ready;
        out.prepared_status=now.prepared_status==viewmodel::Status::ready?"ready":now.prepared_status==viewmodel::Status::loading?"loading":now.prepared_status==viewmodel::Status::failed?"failed":"none";
        out.prepared_why=now.prepared_why;out.prepared_ready=now.prepared_ready;
        out.display_status=now.display_status==viewmodel::Status::ready?"ready":now.display_status==viewmodel::Status::loading?"loading":now.display_status==viewmodel::Status::failed?"failed":"none";
        out.display_why=now.display_why;
        return out;
    }
    std::string viewmodel_show(std::string_view plugin, std::optional<ViewmodelLook> look) override {
        if (viewmodeler_ != plugin) return "this plugin has no viewmodel loaded";
        // Never over the game's own menu (paused, the customization pages): the plugin is told why.
        if (!look || (base_ && multiplayer::sample_game_ui_state(base_).in_menu)) {
            input_scene_until_ = 0;
            stop_rumble();
            viewmodel::hide();
            return look ? "the game's menu is open" : std::string{};
        }
        viewmodel::Look v;
        if (look->reflection) {
            const auto& source=*look->reflection;viewmodel::Look::Reflection reflection;
            for (const auto& p:source.portal_views)
                reflection.portal_views.push_back({p.eye,p.forward,p.up,p.exit,p.normal});
            reflection.position=source.position;reflection.normal=source.normal;reflection.tint=source.tint;reflection.parts=source.parts;
            reflection.time=source.time;reflection.distortion=source.distortion;reflection.strength=source.strength;reflection.texture_scale=source.texture_scale;
            v.reflection=std::move(reflection);
        }
        if (look->inset) {
            const auto& source=*look->inset;viewmodel::Inset inset;
            inset.position=source.position;inset.forward=source.forward;inset.up=source.up;
            inset.centre=source.centre;inset.radius=source.radius;inset.projection_offset=source.projection_offset;
            inset.fov=source.fov;inset.background_alpha=source.background_alpha;
            inset.hidden_bones=source.hidden_bones;inset.hidden_materials=source.hidden_materials;
            v.inset=std::move(inset);
        }
        v.offset = look->offset;
        v.yaw = look->yaw, v.pitch = look->pitch, v.roll = look->roll, v.fov = look->fov;
        v.light = look->light, v.light_colour = look->light_colour, v.sky = look->sky, v.ground = look->ground;
        v.ambient = look->ambient, v.brightness = look->brightness;
        v.fog=look->fog;v.fog_colour=look->fog_colour;v.fog_exempt_parts=look->fog_exempt_parts;
        v.transforms = look->transforms;
        v.opacities = look->opacities;
        v.depth_points = look->depth_points;
        v.pose_transform=look->pose_transform;v.part_transforms=look->part_transforms;v.hidden_parts=look->hidden_parts;
        v.part_effects=look->part_effects;
        v.material_colours=look->material_colours;
        v.view_position=look->view_position;v.view_forward=look->view_forward;v.view_up=look->view_up;v.view_fov=look->view_fov;v.backdrop=look->backdrop;
        v.scene_depth = look->scene_depth;
        v.scene_clear = look->scene_clear;
        v.contact_position = look->contact_position; v.contact_normal = look->contact_normal;
        v.contact_margin = look->contact_margin;
        v.world_position = look->world_position; v.world_forward = look->world_forward; v.world_up = look->world_up;
        viewmodel::show(v);
        input_scene_until_ = v.backdrop && v.view_position && v.world_position && !v.scene_depth
            ? GetTickCount64() + 250 : 0;
        return {};
    }
    std::string viewmodel_display(std::string_view plugin,const std::filesystem::path& file,std::optional<ViewmodelDisplay> look) override {
        if (viewmodeler_!=plugin) return "this plugin has no viewmodel loaded";
        if (!look) {viewmodel::display({},std::nullopt);return {};}
        if (base_ && multiplayer::sample_game_ui_state(base_).in_menu) {viewmodel::display({},std::nullopt);return "the game's menu is open";}
        viewmodel::Display out;out.owner=plugin;out.material=look->material;
        out.position=look->position;out.forward=look->forward;out.up=look->up;
        out.depth_points=look->depth_points;out.live=look->live;out.scene_clear=look->scene_clear;
        viewmodel::display(file,out);return {};
    }
    std::string viewmodel_play(std::string_view plugin, std::string_view clip, bool loop, float speed, float fade, bool restart) override {
        if (viewmodeler_ != plugin) return "this plugin has no viewmodel loaded";
        return viewmodel::play(clip, {-1, loop, speed, fade, restart});
    }
    void viewmodel_stop(std::string_view plugin) override {
        if (viewmodeler_ == plugin) viewmodel::stop();
    }
    std::string viewmodel_seek(std::string_view plugin, double seconds) override {
        if (viewmodeler_ != plugin) return "this plugin has no viewmodel loaded";
        return viewmodel::seek(seconds);
    }
    std::optional<ViewmodelState> viewmodel_state(std::string_view plugin) override {
        if (viewmodeler_ != plugin) return std::nullopt;
        const auto now = viewmodel::state();
        if (now.clip.empty()) return std::nullopt;
        return ViewmodelState{now.clip, now.time, now.duration, now.done};
    }
    std::optional<ViewmodelBone> viewmodel_bone(std::string_view plugin, std::string_view name) override {
        if (viewmodeler_ != plugin) return std::nullopt;
        const auto found = viewmodel::bone(name);
        if (!found) return std::nullopt;
        return ViewmodelBone{found->position, found->x, found->y, found->z};
    }
    std::string screen_slap(std::string_view plugin) override {
        if (looker_ != plugin || GetTickCount64() >= look_at_ + 300) return "only over this plugin's screen look";
        screen_look::slap();
        return {};
    }
    static skater_animation::Shown shown_of(Shown shown) {
        return shown == Shown::others ? skater_animation::Shown::others : shown == Shown::me ? skater_animation::Shown::me : skater_animation::Shown::everyone;
    }
    std::string skater_pose(std::string_view plugin, const std::vector<JointOffset>& offsets, float weight, Shown shown, bool still) override {
        const auto now = GetTickCount64();
        if (!poser_.empty() && poser_ != plugin && now < pose_at_ + 300) return offsets.empty() ? std::string{} : poser_ + " poses the skater";
        if (offsets.empty()) {
            // (The others' own pose let go: the pose drawn here stays, and whose it is.)
            if (shown == Shown::others) {
                if (poser_ == plugin) skater_animation::pose({}, 1, skater_animation::Shown::others);
                return {};
            }
            if (poser_ == plugin) {
                skater_animation::pose({}, 1);
                poser_.clear();
            }
            return {};
        }
        poser_ = plugin;
        pose_at_ = now;
        std::vector<skater_animation::PoseOffset> out;
        for (const auto& o : offsets) out.push_back({o.joint, o.rotation, o.scale, o.offset, o.place, o.scale_to, o.keep_children});
        skater_animation::pose(std::move(out), weight, shown_of(shown), still);
        return {};
    }
    std::string camera_cycle(std::string_view plugin, CycleCamera state) override {
        const auto now = GetTickCount64();
        auto& link = first_person::plugin_link;
        if (!cycler_.empty() && cycler_ != plugin && now < cycle_at_ + 300)
            return state == CycleCamera::out ? std::string{} : cycler_ + " is in the camera cycle";
        if (state == CycleCamera::out) {
            if (cycler_ == plugin) {
                link.flags.store(0, std::memory_order_release);
                cycler_.clear();
            }
            return {};
        }
        if (cycler_ != plugin) link.request.store(0, std::memory_order_release); // (a step asked of another plugin)
        cycler_ = plugin;
        cycle_at_ = now;
        link.flags.store(static_cast<std::uint8_t>(first_person::plugin_flag_enabled |
                                                   (state == CycleCamera::active ? first_person::plugin_flag_on : first_person::plugin_flag_can_enter)),
                         std::memory_order_release);
        link.published.store(now, std::memory_order_release);
        return {};
    }
    std::vector<CycleNews> take_camera_cycle() override {
        const auto step = static_cast<first_person::CycleStep>(first_person::plugin_link.request.exchange(0, std::memory_order_acq_rel));
        if (step == first_person::CycleStep::none || cycler_.empty() || GetTickCount64() >= cycle_at_ + 300) return {};
        return {{cycler_, step == first_person::CycleStep::enter}};
    }
    std::string skater_carry(std::string_view plugin, std::optional<Carry> goal) override {
        const auto now = GetTickCount64();
        if (!carrier_.empty() && carrier_ != plugin && now < carry_at_ + 300) {
            if (!goal) return {};
            return carrier_ + " has the skater carrying";
        }
        if (!goal) {
            if (carrier_ == plugin) {
                skater_animation::carry(std::nullopt);
                carrier_.clear();
            }
            return {};
        }
        carrier_ = plugin;
        carry_at_ = now;
        carry::Goal g;
        g.hand = goal->left ? arm_reach::Hand::left : arm_reach::Hand::right;
        g.both = goal->both;
        g.support = goal->support;
        g.exact = goal->exact;
        g.look_at = goal->look_at;
        g.look_weight = goal->look_weight;
        g.front = goal->front;
        g.aim = goal->aim;
        g.front_from_grip = goal->front_from_grip;
        if (goal->worn) g.worn = carry::Grip{goal->worn->first, goal->worn->second};
        if (goal->support_worn) g.support_worn = carry::Grip{goal->support_worn->first, goal->support_worn->second};
        g.weight = goal->weight;
        g.crouch = goal->crouch;
        g.hunch = goal->hunch;
        g.twist = goal->twist;
        g.hips = goal->hips;
        g.still = goal->still;
        g.turn = goal->turn;
        g.step = goal->step;
        g.step_phase = goal->step_phase;
        g.hand_out = goal->hand_out;
        g.body_room = goal->body_room;
        g.elbow = goal->elbow;
        g.support_elbow = goal->support_elbow;
        g.head = goal->head;
        skater_animation::carry(g, goal->push_straightens, shown_of(goal->shown));
        return {};
    }
    std::string skater_reach(std::string_view plugin, std::optional<Reach> goal) override {
        const auto now = GetTickCount64();
        if (!reacher_.empty() && reacher_ != plugin && now < reach_at_ + 300) {
            if (!goal) return {};
            return reacher_ + " holds the skater's arm";
        }
        if (!goal) {
            if (reacher_ == plugin) {
                skater_animation::reach(std::nullopt);
                reacher_.clear();
            }
            return {};
        }
        reacher_ = plugin;
        reach_at_ = now;
        arm_reach::Goal g;
        g.hand = goal->left ? arm_reach::Hand::left : arm_reach::Hand::right;
        g.at = goal->at;
        if (goal->rotation) g.rotation = *goal->rotation;
        g.weight = goal->weight;
        skater_animation::reach(g, shown_of(goal->shown));
        return {};
    }
    static Tuning tuning_of(const trainer::TuningValue& v) {
        const char* kind = v.kind == trainer::Kind::integer ? "integer"
                         : v.kind == trainer::Kind::flag ? "flag"
                         : v.kind == trainer::Kind::curve || v.kind == trainer::Kind::graph ? "multiplier" : "number";
        return {v.id, v.label, v.group, kind, v.value, v.stock, v.tuner};
    }
    std::optional<Tuning> tuning(std::string_view id, std::string& why) override {
        const auto v = trainer::tuning_value(id, &why);
        if (!v) return std::nullopt;
        return tuning_of(*v);
    }
    std::vector<Tuning> find_tuning(std::string_view text, std::size_t most) override {
        std::vector<Tuning> out;
        for (const auto& v : trainer::find_tuning(text, most)) out.push_back(tuning_of(v));
        return out;
    }
    std::string tune(std::string_view plugin, std::string_view id, std::optional<double> value) override {
        return trainer::plugin_tune(plugin, id, value);
    }
    std::string trainer_preset(std::string_view plugin, std::string_view name,
                               std::optional<std::map<std::string, double, std::less<>>> values) override {
        return trainer::plugin_preset(plugin, name, std::move(values));
    }
    static std::vector<float> pose_floats(const std::vector<anim_studio::Joint>& pose) {
        std::vector<float> out;
        out.reserve(pose.size() * 10);
        for (const auto& j : pose) {
            out.insert(out.end(), j.scale.begin(), j.scale.end());
            out.insert(out.end(), j.rotation.begin(), j.rotation.end());
            out.insert(out.end(), j.position.begin(), j.position.end());
        }
        return out;
    }
    std::vector<float> skater_local_pose() override { return pose_floats(skater_animation::local_pose()); }
    std::vector<float> skater_drawn_pose() override { return pose_floats(skater_animation::drawn_pose()); }
    std::optional<JointPlace> skater_joint(std::uint64_t player, std::uint16_t joint) override {
        if (!player) {
            const auto at = skater_animation::joint(joint);
            if (!at) return std::nullopt;
            return JointPlace{at->position, at->rotation, at->scale[0]};
        }
        const auto at = plugin_feed::joint_place(player, joint);
        if (!at) return std::nullopt;
        return JointPlace{at->position, at->rotation, at->scale};
    }
    std::optional<HandPlace> skater_hand(bool left) override {
        const auto placed = skater_animation::hand(left ? arm_reach::Hand::left : arm_reach::Hand::right);
        if (!placed) return std::nullopt;
        return HandPlace{placed->position, placed->rotation};
    }
    std::string replace_trick(std::string_view plugin, std::string trick, std::string pop, ClipRef clip, float speed) override {
        const auto key = std::make_pair(trick, pop);
        if (const auto found = replacements_.find(key); found != replacements_.end() && found->second.first != plugin)
            return found->second.first + " replaces that trick already";
        if (!clip) replacements_.erase(key);
        else {
            const auto mine = std::count_if(replacements_.begin(), replacements_.end(), [&](const auto& r) { return r.second.first == plugin; });
            if (!replacements_.contains(key) && mine >= 32) return "a plugin replaces at most 32 tricks";
            replacements_[key] = {std::string(plugin), skater_animation::Replacement{std::move(trick), std::move(pop), std::move(clip), speed}};
        }
        publish_replacements();
        return {};
    }
    std::string record_clip(std::string_view plugin, float seconds) override {
        if (!recorder_.empty() && recorder_ != plugin && skater_animation::recording()) return recorder_ + " is recording";
        if (!skater_animation::record(seconds)) return "a recording is going on";
        recorder_ = plugin;
        return {};
    }
    ClipRef take_recording(std::string_view plugin) override {
        if (recorder_ != plugin || skater_animation::recording()) return nullptr;
        auto clip = skater_animation::take_recording();
        if (clip) recorder_.clear();
        return clip;
    }
    std::string current_trick() override { return skater_animation::current_trick(); }
    void tick_rumble(bool ready) noexcept {
        if (rumble_slot_ >= 0 && (GetTickCount64() >= rumble_until_ || !ready || !input_allowed())) stop_rumble();
    }
    void tick_animation(std::uintptr_t base, std::uintptr_t client) {
        xray::tick();
        hud_corner::tick();
        if (score_line::wanted()) score_line::tick(base, score_line_refusal());
        game_speed::tick();
        launches::tick(client);
        outfit_overlay::tick();
        board_shape_worn::tick();
        board_pose::tick(base, local_skater_component(base, client));
        board_material::tick(base, client);
        const bool allowed = !multiplayer::local_throwdown_active();
        const auto component = local_skater_component(base, client);
        skater_animation::tick(base, component, allowed);
        // The character room's walk: its scripted pad moves on by game ticks; once there, the skater shows in it.
        overlay::pad_tick();
        character_room::tick(base, component, component != 0, false);
        const auto room = character_room::phase();
        skater_animation::show_in_room((!room_owner_.empty() && room == character_room::Phase::arrived) ||
                                       (!set_owner_.empty() && set_skater_ && character_room::set_shown()));
    }
    // ---- general services for a game layer in Lua ------------------------------------------------------
    std::optional<SkaterTelemetry> skater_telemetry(std::string_view plugin) override {
        const auto t = trainer::telemetry();
        const auto w = watched_physics_state();
        SkaterTelemetry m;
        m.skater = t.skater;
        m.airborne = t.airborne;
        m.position = t.position;
        m.heading = t.heading;
        m.speed = t.speed;
        m.vertical = t.vertical;
        m.air_time = t.air_time;
        m.height = t.height;
        m.top_speed = t.top_speed;
        m.physics_state = t.physics_state;
        const auto& j = t.last;
        m.last = {j.serial, j.takeoff_speed, j.takeoff_angle, j.air_time, j.height, j.distance, j.drop, j.landing_speed,
                  j.spin, j.spin_rate, j.flip, j.board_turn, j.state, j.takeoff, j.landing};
        m.watch = {w.valid, w.ragdoll_known, w.ragdoll, w.state, w.previous, w.previous_seconds, w.changes, w.wipeouts, w.runouts};
        m.teleport_pending = local_skater_teleport_pending();
        // Each plugin hears of a slam or a strike once, whoever else reads the telemetry; its first
        // read only takes its place.
        const auto slams = bonecam::bone_cam_slams(), strikes = bonecam::bone_cam_strikes();
        auto seen = telemetry_seen_.find(plugin);
        if (seen == telemetry_seen_.end()) seen = telemetry_seen_.emplace(std::string(plugin), std::pair{slams, strikes}).first;
        m.slam = slams != seen->second.first;
        m.struck = strikes != seen->second.second;
        seen->second = {slams, strikes};
        m.body = bonecam::bail_body_position();
        return m;
    }
    std::optional<std::uint32_t> pad_bits(bool menu) override {
        ControllerInput pad;
        DingoSDKOverlayReadControllerInput(&pad, menu);
        if (!pad.available) return std::nullopt;
        return pad.buttons;
    }
    // Only while the game's own window is in front, as the pad is read: a key held in another
    // program is not the game's (a plugin's keys fired while the player typed elsewhere).
    // And not while chat, the console or a search box is typed in: reskate.input.key is read by
    // plugins that never ask reskate.input.allowed, and a letter of a chat message opened their
    // menus and drove their vehicles (binds were always held back there, take_presses above).
    bool key_down(int virtual_key) override {
        return joystick::game_in_foreground() && !overlay::text_entry_open() && overlay::key_down(virtual_key);
    }
    int mouse_wheel() override { return overlay::take_mouse_wheel(); }
    // One read of the overlay's mouse a call, shared out: every plugin that read it in the last two
    // seconds gets the movement, so two plugins never take it from each other.
    std::string typed_text(bool capture) override { return overlay::take_plugin_text(capture); }
    std::string room_open(std::string_view plugin, bool quiet) override {
        if (!room_owner_.empty() && room_owner_ != plugin) return room_owner_ + " has the character room";
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        const auto phase = character_room::phase();
        if (room_owner_ == plugin && (phase == character_room::Phase::opening || phase == character_room::Phase::arrived)) return {};
        room_owner_ = plugin;
        if (quiet && !room_quiet_) {
            room_quiet_ = true;
            room_ui_was_hidden_ = base_ && multiplayer::sample_game_ui_state(base_).ui_hidden;
            queue(overlay::DebugAction::set_game_ui_hidden, true);
        }
        character_room::open();
        return {};
    }
    void room_leave(std::string_view plugin) override {
        if (room_owner_ != plugin) return;
        room_owner_.clear();
        skater_animation::show_in_room(false);
        character_room::leave();
    }
    std::string room_show(std::string_view plugin, bool on, bool skater) override {
        if (!on) {
            if (set_owner_ != plugin) return {};
            set_owner_.clear();
            set_skater_ = false;
            character_room::show_set(false);
            return {};
        }
        if (!set_owner_.empty() && set_owner_ != plugin) return set_owner_ + " has the character room";
        if (!room_owner_.empty() && room_owner_ != plugin) return room_owner_ + " has the character room";
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        set_owner_ = plugin;
        set_skater_ = skater;
        character_room::show_set(true);
        return {};
    }
    std::array<float, 3> room_place() override { return skater_animation::room_floor_spot(); }
    std::optional<RoomPose> room_pose(bool skater) override {
        if (!game_menu().open) return std::nullopt;
        const auto pose = skater_animation::preview_pose(skater);
        if (!pose) return std::nullopt;
        return RoomPose{pose->place.position, pose->place.rotation, pose->age, pose->sequence};
    }
    std::string room_turn(std::string_view, float value, int stick) override {
        if (value != 0 && !multiplayer::sample_game_ui_state(base_).in_menu) return "the game's menu is not open";
        overlay::hold_stick(stick, value, 300);
        return {};
    }
    GameMenu game_menu() override {
        GameMenu menu;
        const auto state = multiplayer::sample_game_ui_state(base_);
        menu.open = state.in_menu;
        menu.known = state.available;
        if (!menu.open) return menu;
        const auto buttons = character_room::menu_buttons(base_);
        menu.skaters = character_room::is_skaters_page(buttons);
        std::size_t start = 0;
        while (start < buttons.size() && menu.buttons.size() < 64) {
            const auto end = std::min(buttons.find(' ', start), buttons.size());
            if (end > start) menu.buttons.push_back(buttons.substr(start, end - start));
            start = end + 1;
        }
        return menu;
    }
    MenuState menu_state() override {
        MenuState state;
        if (!base_) return state;
        // The native menu's tick reads the game's own flag (none while a level loads); ReSkate's pages
        // in it are seen while drawn, in the order of overlay::HubPage's sections. A page counts only
        // while the pause menu is up: the page is sampled every 50 ms and taken as current for up to
        // 200 ms, so closing the menu on one would otherwise report the page a moment after the menu.
        state.pause = multiplayer::native_pause_menu_open();
        state.known = multiplayer::sample_game_ui_state(base_).available;
        if (const auto page = multiplayer::native_menu_page();
            state.pause && page.visible && page.section >= 0 && page.section < 3) // (Enums.MenuPage's order)
            state.page = std::array{"multiplayer", "mod_options", "mod_manager"}[page.section];
        state.reskate = overlay::menu_visible() || !state.page.empty();
        state.park_editor = overlay::park_editor_visible();
        state.replay_editor = multiplayer::replay_editor_open(base_);
        return state;
    }
    std::optional<double> replay_time() override { return base_ ? multiplayer::replay_playhead(base_) : std::nullopt; }
    std::optional<MenuGrid> menu_grid() override {
        const auto view = item_browser::view();
        if (!view.open) return std::nullopt;
        const auto prompts = overlay::item_browser_prompts();
        return MenuGrid{view.focused_key, view.focused_title, view.focused_category, view.grid_keys, view.shown, view.total,
                        view.showing, view.held, prompts.left, prompts.top, prompts.width, prompts.unit};
    }
    std::string grid_show(std::string_view plugin, std::optional<std::vector<std::string>> keys) override {
        return item_browser::show_items(std::string(plugin), std::move(keys));
    }
    void grid_mark(std::string_view plugin, std::vector<std::string> keys) override { item_browser::mark_items(std::string(plugin), std::move(keys)); }
    ItemFacts item_facts(const std::vector<std::string>& keys) override {
        const auto found = ::dingosdk::item_origins::lookup(keys);
        ItemFacts out;
        out.ready = found.ready && found.facts.size() == keys.size();
        if (!out.ready) return out;
        out.facts.reserve(found.facts.size());
        for (const auto& fact : found.facts)
            out.facts.push_back(ItemFact{fact.from_mod, fact.game, fact.folder, fact.title, fact.author, fact.version});
        return out;
    }
    MenuFavorites menu_favorites() override {
        const auto set = item_browser::favorites();
        if (!set.ready) return {false, "not loaded", {}, set.generation};
        return {true, {}, set.keys, set.generation};
    }
    std::uint64_t favorites_generation() override { return item_browser::favorites_generation(); }
    // ---- capture: one plugin records at a time (capture_runtime.h) --------------------------------
    std::string capture_start(std::string_view plugin, const CaptureStart& request) override {
        auto& recorder = capture::recorder();
        const auto now = recorder.status().state;
        const bool busy = now == capture::State::recording || now == capture::State::saving;
        if (busy && !capture_owner_.empty() && capture_owner_ != plugin) return capture_owner_ + " is capturing";
        capture::RecordRequest r;
        r.area = {request.left, request.top, request.right, request.bottom, request.menu};
        r.depth = request.depth;
        r.background = request.background;
        r.height = request.height;
        r.skip = request.skip;
        r.most = request.most;
        r.seconds = request.seconds;
        std::string why;
        if (!recorder.start(r, why)) return why;
        capture_owner_ = plugin;
        capture_file_.clear();
        return {};
    }
    void capture_stop(std::string_view plugin) override {
        if (capture_owner_ == plugin) capture::recorder().stop();
    }
    void capture_discard(std::string_view plugin) override {
        // While it saves, the save goes on and is still this plugin's to read.
        if (capture_owner_ != plugin || capture::recorder().status().state == capture::State::saving) return;
        capture::recorder().discard();
        capture_owner_.clear();
    }
    CaptureStatus capture_status(std::string_view plugin) override {
        if (capture_owner_ != plugin) return {"idle"};
        static constexpr const char* names[] = {"idle", "recording", "stopped", "saving", "saved", "failed"};
        const auto s = capture::recorder().status();
        CaptureStatus out{names[static_cast<int>(s.state)], s.taken, s.kept, s.depth, s.message, {}};
        out.dropped=s.dropped;out.pending=s.pending;
        if (s.state == capture::State::saved) out.file = capture_file_;
        return out;
    }
    float capture_compare(std::string_view plugin, std::uint32_t a, std::uint32_t b) override {
        return capture_owner_ == plugin ? capture::recorder().compare(a, b) : -1.0f;
    }
    std::vector<std::uint32_t> capture_kept(std::string_view plugin) override {
        return capture_owner_ == plugin ? capture::recorder().kept() : std::vector<std::uint32_t>{};
    }
    std::string capture_save(std::string_view plugin, const CaptureSave& request) override {
        if (capture_owner_ != plugin) return "nothing was recorded";
        std::filesystem::path root, file;
        if (auto why = data_file(plugin, request.path, root, file); !why.empty()) return why;
        std::error_code error;
        if (std::filesystem::is_directory(file, error)) return "a folder is there";
        capture::SaveRequest r;
        r.frames = request.frames;
        r.format = request.format == "apng" ? capture::Format::apng : request.format == "png" ? capture::Format::png
                   : request.format == "webm" ? capture::Format::webm : capture::Format::gif;
        r.fps = request.fps;
        r.size = request.size;
        if (request.background)
            r.background = capture::Rgb{static_cast<std::uint8_t>(*request.background >> 16), static_cast<std::uint8_t>(*request.background >> 8),
                                        static_cast<std::uint8_t>(*request.background)};
        r.cutout = request.cutout == "depth" ? capture::Cutout::depth : request.cutout == "colour" ? capture::Cutout::colour
                   : request.cutout == "none" ? capture::Cutout::none : capture::Cutout::automatic;
        r.solid = request.solid;
        r.card_title = request.card_title;
        for (const auto& [label, value] : request.card) r.card.push_back({label, value});
        r.fonts = capture::menu_fonts();
        r.file = file;
        std::string why;
        capture::recorder().stop();
        if (!capture::recorder().save(std::move(r), why)) return why;
        capture_file_ = request.path;
        return {};
    }
    RoomState room_state(std::string_view plugin) override {
        using P = character_room::Phase;
        const auto phase = character_room::phase();
        if (room_owner_ != plugin) return {phase == P::leaving ? "leaving" : "idle", {}};
        switch (phase) {
        case P::opening: return {"opening", {}};
        case P::arrived: return {"open", {}};
        case P::leaving: return {"leaving", {}};
        case P::failed: return {"failed", character_room::failure()};
        default: return {"idle", {}};
        }
    }
    std::optional<Cursor> cursor() override {
        overlay::PluginCursor c;
        if (!overlay::read_plugin_cursor(c)) return std::nullopt;
        return Cursor{c.x, c.y, c.wheel, c.left, c.right, c.middle, c.over_screen};
    }
    std::optional<MouseMotion> mouse_motion(std::string_view plugin, bool hold) override {
        overlay::MouseLook look;
        const bool live = overlay::read_mouse_look(look, hold);
        const auto now = GetTickCount64();
        std::erase_if(mouse_readers_, [&](const auto& entry) { return now - entry.second.at > 2000; });
        for (auto& [who, reader] : mouse_readers_) {
            reader.motion.x += look.x;
            reader.motion.y += look.y;
            reader.motion.wheel += look.wheel / 120.0;
        }
        auto& mine = mouse_readers_[std::string(plugin)];
        if (!mine.at) mine.motion = {static_cast<double>(look.x), static_cast<double>(look.y), look.wheel / 120.0};
        mine.at = now;
        const auto out = std::exchange(mine.motion, {});
        if (!live) return std::nullopt;
        return out;
    }
    void game_buttons(std::string_view plugin, std::uint16_t hidden, std::uint16_t held, bool paused) override {
        buttons_owner_ = plugin;
        overlay::hide_game_buttons(hidden);
        overlay::hold_game_buttons(held);
        if (paused) overlay::pause_game_input(true);
    }
    void game_keys(std::string_view plugin, std::vector<std::uint8_t> keys) override {
        if (keys.empty() && keys_owner_ != plugin) return;
        keys_owner_ = keys.empty() ? std::string{} : std::string(plugin);
        overlay::hide_game_keys(keys);
    }
    bool input_allowed() override {
        DWORD process{};
        const auto window = GetForegroundWindow();
        const bool focused = window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId();
        return focused && !native_menu_observation::known_open(GetTickCount64()) &&
            !overlay::interface_open() && multiplayer::native_throwdown_gameplay_input_allowed();
    }
    std::string free_camera(std::string_view plugin, bool on) override {
        if (on) free_camera_owner_ = plugin;
        else if (free_camera_owner_ != plugin) return {};
        else free_camera_owner_.clear();
        console::request_debug(overlay::DebugAction::set_free_camera, on);
        return {};
    }
    std::string pad_flight(std::string_view plugin, bool on) override {
        if (on) {
            if (!pad_flight_owner_.empty() && pad_flight_owner_ != plugin) return pad_flight_owner_ + " flies the camera from the pad";
            pad_flight_owner_ = plugin;
        } else if (pad_flight_owner_ != plugin) return {};
        else pad_flight_owner_.clear();
        ::dingosdk::pad_flight::request(on);
        return {};
    }
    void competition(std::string_view plugin, bool on) override {
        if (on) competition_owner_ = plugin;
        else if (competition_owner_ != plugin) return;
        else competition_owner_.clear();
        if (on) physics_tuning::prepare();
        set_competition_stock_physics(on);
    }
    bool stock_physics_ready() override { return physics_tuning::game_tuning() != nullptr; }
    std::string world_map() override { return local_profile_object_persistence().map; }
    std::uint64_t world_id() override {
        // The session's world in a session, else the native throwdown world (the one native flag
        // placement and the flags echo back).
        const auto world = multiplayer_session_active() ? multiplayer::throwdown_relay_world() : 0;
        return world ? world : multiplayer::native_throwdown_world();
    }
    bool world_barred() override { return multiplayer::throwdown_relay_barred(); }
    std::optional<bool> stance_goofy() override { return profile_runtime::game_stance_goofy(); }
    void trick_feed(std::string_view plugin, bool on) override { tricks::feed::ask(std::string(plugin), on); }
    std::vector<TrickNote> take_trick_notes() override {
        std::vector<TrickNote> out;
        for (auto& n : tricks::feed::take()) out.push_back({n.entry, n.kind, std::move(n.text)});
        return out;
    }
    void prepare_physics() override { physics_tuning::prepare(); }
    InputFocus input_focus() override {
        DWORD process{};
        const auto window = GetForegroundWindow();
        return {window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId(), overlay::interface_open(),
                multiplayer::native_throwdown_gameplay_input_allowed()};
    }
    void spectate(std::uint64_t player) override { multiplayer::spectate_party_member(player); }
    std::vector<std::array<float, 2>> trick_gesture(std::string_view trick) override {
        tricks::prepare_trick_gestures();
        return tricks::trick_gesture(trick);
    }
    // ---- content: <mod>/<folder>/ of every enabled mod (plugin_content.h) --------------------------
    // The enabled mods, read again at most every 2 s: a page may list them every frame.
    std::vector<content::Mod> enabled_mods() {
        const auto now = GetTickCount64();
        if (enabled_read_at_ && now - enabled_read_at_ < 2000) return enabled_mods_;
        enabled_read_at_ = now;
        enabled_mods_.clear();
        const auto list = mods::scan_mods(mods::engine_data_root());
        if (list.issue.empty())
            for (const auto& entry : list.entries)
                if (entry.enabled) enabled_mods_.push_back({entry.mod.name, entry.mod.title.empty() ? entry.mod.name : entry.mod.title, entry.mod.directory});
        return enabled_mods_;
    }
    std::string content_list(std::string_view folder, std::vector<ContentFile>& files) override {
        content::list(enabled_mods(), folder, files);
        return {};
    }
    std::string content_read(std::string_view mod, std::string_view folder, std::string_view path, std::string& text) override {
        return content::read(enabled_mods(), mod, folder, path, text);
    }
    std::string trick_label(std::string_view plugin, std::string_view from, std::string_view to) override {
        return trick_rewrite::label(plugin, from, to);
    }
    std::string strings_set(std::string_view plugin, const std::vector<std::pair<std::string, std::string>>& texts) override {
        return text_overrides::set(plugin, texts);
    }
    std::optional<bool> string_exists(std::string_view key) override { return text_overrides::exists(key); }
    std::string strings_case_rules(std::string_view plugin, std::string_view rules) override {
        return text_overrides::set_case_rules(plugin, rules);
    }
    // A trick recorded as another changes the score: not while a throwdown runs, as trick replacements.
    std::string trick_record_as(std::string_view plugin, std::vector<std::uint32_t> from, std::uint32_t to, int within_ms) override {
        if (multiplayer::local_throwdown_active()) return "not while a throwdown runs";
        return trick_rewrite::record_as(plugin, std::move(from), to, within_ms);
    }
    std::string bone_cam(std::string_view plugin, const std::vector<std::string>& words) override {
        if (words.empty()) return bonecam::bone_cam_setting();
        const auto& setting = words.front();
        if (words.size() == 1 && setting == "status") return bonecam::bone_cam_command({});
        if (words.size() == 1 && setting == "bail") {
            bonecam::bone_cam_bail();
            return {};
        }
        if (words.size() == 1 && setting == "ringing") return bonecam::bone_cam_ringing() ? "1" : "0";
        // "game on|off": this plugin's game asks for the Bone Cam (the "game" setting).
        if (words.size() == 2 && setting == "game" && (words[1] == "on" || words[1] == "off")) {
            bonecam::bone_cam_game(plugin, words[1] == "on");
            return {};
        }
        return bonecam::bone_cam_command(words);
    }
    // ---- the lobby host's authority ------------------------------------------------------------------
    std::string kick(std::uint64_t player, std::string_view why) override { return multiplayer::host_kick(player, why); }
    // The host's own chat, under the plugin's name: a lobby has no server to speak for it.
    std::string announce(std::string_view plugin, std::string_view text) override {
        if (!multiplayer_session_active()) return "not in a session";
        const auto answer = multiplayer::command("chat", "[" + std::string(plugin) + "] " + std::string(text));
        return answer == "Message sent." ? std::string{} : answer;
    }
    std::string move_player(std::uint64_t player, const Vec3& at) override { return multiplayer::host_teleport(player, at); }
    std::string tell(std::string_view, std::uint64_t, std::string_view) override {
        return "a lobby has no private chat: send that player's copy a message (reskate.net.send) and show it there";
    }
    // ---- camera ------------------------------------------------------------------------------------
    std::optional<CameraView> camera_view() override {
        const auto view = plugin_camera::camera_now();
        if (!view || !valid_view_fov(view->vertical_fov)) return std::nullopt;
        const auto& m = view->world;
        const auto free = client_free_camera_view();
        const auto& shift = view->change.shift;
        return CameraView{{m[12], m[13], m[14]}, {-m[8], -m[9], -m[10]}, view->vertical_fov, {m[0], m[1], m[2]}, {m[4], m[5], m[6]},
                          free != 0 && view->camera == free, view->change.zoom, {shift[0], shift[1], shift[2]}};
    }
    std::string set_camera(std::string_view plugin, const std::array<float, 16>& pose, float fov) override {
        if (!camera_holder_.empty() && camera_holder_ != plugin) return camera_holder_ + " has the camera";
        if (!follower_.empty() && follower_ != plugin) return follower_ + " is following a player with it";
        camera_holder_ = plugin;
        camera_pose_ = pose;
        camera_fov_ = fov;
        camera_releasing_ = false;
        return {};
    }
    // The game's own camera after a plugin moved what it follows (Extension/Skater/camera_carry.h).
    // (Not while another plugin has the camera, or follows a player with it: the game's camera is not its to move.)
    std::string camera_cut(std::string_view plugin) override {
        if (!camera_holder_.empty() && camera_holder_ != plugin) return camera_holder_ + " has the camera";
        if (!follower_.empty() && follower_ != plugin) return follower_ + " is following a player with it";
        if (follower_.empty() && multiplayer::party_spectating()) return "Spectate has the camera";
        return camera_carry::cut(base_);
    }
    std::string camera_carry(std::string_view plugin, const std::array<float, 4>& rotation, std::uint32_t hold_ms) override {
        if (!camera_holder_.empty() && camera_holder_ != plugin) return camera_holder_ + " has the camera";
        if (!follower_.empty() && follower_ != plugin) return follower_ + " is following a player with it";
        if (follower_.empty() && multiplayer::party_spectating()) return "Spectate has the camera";
        return camera_carry::carry(base_, rotation, hold_ms, camera_carry::owner_of(plugin));
    }
    std::string follow_player(std::string_view plugin, std::uint64_t player) override {
        if (!camera_holder_.empty() && camera_holder_ != plugin) return camera_holder_ + " has the camera";
        if (!player) {
            if (follower_ == plugin) {
                multiplayer::spectate_party_member(0);
                follower_.clear();
            }
            return {};
        }
        if (!multiplayer_session_active()) return "not in a session";
        if (camera_holder_ == plugin) release_camera(plugin);
        follower_ = plugin;
        multiplayer::spectate_party_member(player);
        return {};
    }
    std::string camera_zoom(std::string_view plugin, float scale) override {
        if (scale != 1.0f && camera_hooks_ == false)
            return "the game's views are not as ReSkate knows them in this build";
        if (scale == 1.0f) zooms_.erase(std::string(plugin));
        else zooms_.insert_or_assign(std::string(plugin), world_views::ViewRequest{{scale, {}}, GetTickCount64()});
        return {};
    }
    std::string camera_shift(std::string_view plugin, const std::array<float, 3>& offset) override {
        const bool none = offset == std::array<float, 3>{};
        if (!none && camera_hooks_ == false)
            return "the game's views are not as ReSkate knows them in this build";
        if (none) shifts_.erase(std::string(plugin));
        else shifts_.insert_or_assign(std::string(plugin), world_views::ViewRequest{{1.0f, offset}, GetTickCount64()});
        return {};
    }
    void release_camera(std::string_view plugin) override {
        if (follower_ == plugin) follow_player(plugin, 0);
        if (camera_holder_ != plugin) return;
        camera_holder_.clear();
        camera_releasing_ = true;
        camera_status_.clear();
    }
    std::optional<ReplayState> replay_state() override {
        const auto s = replay_editor::state(base_);
        if (!s) return std::nullopt;
        ReplayState out;
        out.time = s->time, out.playhead = s->playhead, out.from = s->from, out.to = s->to;
        out.timeline = s->timeline.known;
        out.start = s->timeline.start, out.length = s->timeline.length, out.at = s->at;
        out.trim_from = s->timeline.trim_from, out.trim_to = s->timeline.trim_to;
        out.shown_from = s->timeline.shown_from, out.shown_to = s->timeline.shown_to;
        for (const auto& c : s->timeline.chunks) out.chunks.push_back({c.clock_from, c.clock_to, c.from, c.to});
        out.keys_playing = s->keys_playing, out.exporting = s->exporting, out.ui_hidden = s->ui_hidden;
        out.frame = s->frame, out.fps = s->fps;
        return out;
    }
    std::vector<ReplayKey> replay_keys() override {
        std::vector<ReplayKey> out;
        for (const auto& k : replay_editor::keys(base_)) out.push_back({k.session, k.time, k.camera, k.fov, k.speed});
        return out;
    }
    std::uint64_t replay_copy_keys(std::string_view plugin) override { return replay_editor::copy_keys(base_, plugin); }
    std::string replay_put_keys(std::string_view plugin, std::uint64_t copy, std::size_t& put, bool& unfinished) override {
        const auto done = replay_editor::put_keys(base_, plugin, copy);
        put = done.put;
        unfinished = done.unfinished;
        return done.why;
    }
    std::optional<ReplaySkater> replay_skater() override {
        const auto s = replay_editor::skater(base_);
        if (!s) return std::nullopt;
        return ReplaySkater{s->body, s->upper, s->board};
    }
    std::string camera_status(std::string_view plugin) override {
        if (follower_ == plugin) return multiplayer::party_spectating() ? std::string{} : "Spectate is starting";
        if (camera_holder_ != plugin) return "it does not hold the camera";
        return camera_shown_ ? std::string{} : camera_status_.empty() ? "waiting for the game's camera" : camera_status_;
    }
    void apply_camera(std::uintptr_t base, std::uintptr_t client, bool ready, bool phase, bool world_playing) {
        ambience::tick(base);
        sun::tick(base);
        sun_shadow::tick(base);
        // A plugin's world shader only over a level in play, with no game menu open (world_shader.h); and in the
        // replay editor, Quick Drop and Build Kit, whose picture is the world, though the game counts them menus.
        const bool replay = base && multiplayer::replay_editor_open(base);
        const auto ui = base ? multiplayer::sample_game_ui_state(base) : multiplayer::GameUiState{};
        const bool in_menu = ui.in_menu;
        const auto play = world_shader::detail::play_input(base != 0, world_playing, in_menu, replay, ui.placing);
        world_shader::allow(play.playing, play.menu);
        // (A second view of the world only when the world shaders that show it are drawn: in play, while an object is placed,
        // and in the replay editor; and in a game menu, a plugin's whose world shader is drawn in menus too.)
        world_views::allow(base && ready, play.menu);
        const bool allow_views = base && ready && !play.menu;
        // Expire requests even while a menu owns the view. Hook setup can stall, so do it here on the
        // client tick, outside the calling plugin's time budget, and only if a plugin needs it.
        world_views::view_requests().publish(zooms_, shifts_, allow_views, GetTickCount64, [&] {
            if (!camera_hooks_.has_value()) camera_hooks_ = world_views::prepare_changes(base);
            return *camera_hooks_;
        });
        replay_editor::watch(replay); // (each time the editor opens is a new editor session: put_keys's retries)
        if (multiplayer::party_spectating()) {
            // Spectate has the lease now, and gives the game's camera back itself.
            camera_shown_ = camera_releasing_ = false;
            if (!camera_holder_.empty()) camera_status_ = "Spectate has the camera";
            return;
        }
        std::string detail;
        if (!camera_holder_.empty()) {
            camera_shown_ = update_party_camera(base, client, ready, phase, &camera_pose_, detail, camera_fov_);
            if (!camera_shown_ && !detail.empty()) camera_status_ = detail;
        } else if (camera_releasing_ && update_party_camera(base, client, ready, phase, nullptr, detail)) {
            camera_releasing_ = false;
        }
    }
    std::string skater_surface_sound(std::string_view plugin, std::optional<std::uint32_t> word, std::uint32_t fields) override {
        if (!surfacer_.empty() && surfacer_ != plugin) return "another plugin sets the skater's surface sound";
        multiplayer::set_surface_sound(word.value_or(0), fields);
        if (word) surfacer_ = std::string(plugin);
        else surfacer_.clear();
        return {};
    }
    std::string skater_air_sounds(std::string_view plugin, bool on, bool flicks) override {
        if (on) {
            if (const auto found = air_quieters_.find(plugin); found != air_quieters_.end()) air_quieters_.erase(found);
        } else {
            air_quieters_.insert_or_assign(std::string(plugin), flicks);
        }
        apply_air_sounds();
        return {};
    }
    std::string skater_foot_sounds(std::string_view plugin, bool on) override {
        if (on) {
            if (const auto found = foot_quieters_.find(plugin); found != foot_quieters_.end()) foot_quieters_.erase(found);
        } else {
            foot_quieters_.insert(std::string(plugin));
        }
        multiplayer::set_foot_sounds_quiet(!foot_quieters_.empty());
        return {};
    }
    std::string sun(std::string_view plugin, std::optional<SunChange> change) override {
        if (!change) return sun::set(plugin, std::nullopt);
        return sun::set(plugin, sun::Change{change->direction, change->intensity, change->color});
    }
    std::optional<Sun> sun_state() override {
        const auto now = sun::level();
        return now ? std::optional(Sun{now->toward, now->intensity, now->color}) : std::nullopt;
    }
    std::string ambience_sounds(std::string_view plugin, bool on) override {
        if (on) {
            if (const auto found = ambience_quieters_.find(plugin); found != ambience_quieters_.end()) ambience_quieters_.erase(found);
            (void)ambience::set_quiet(!ambience_quieters_.empty()); // (another plugin's quiet is no word against this one's)
            return {};
        }
        ambience_quieters_.insert(std::string(plugin));
        // (One answered why not stays asked for: what was not found yet may be found later.)
        return ambience::set_quiet(true);
    }
    std::string skater_bushing_sounds(std::string_view plugin, bool on) override {
        if (on) {
            const auto found = bushing_quieters_.find(plugin);
            if (found == bushing_quieters_.end()) return {};
            bushing_quieters_.erase(found);
        } else {
            bushing_quieters_.insert(std::string(plugin));
        }
        multiplayer::set_bushing_sounds_quiet(!bushing_quieters_.empty());
        return {};
    }
    std::string freeze(std::string_view plugin, bool on) override {
        const bool before = !freezers_.empty();
        if (on) {
            if (!before && !session_noclip_allowed()) return "the host has turned noclip off";
            freezers_.insert(std::string(plugin));
        } else freezers_.erase(std::string(plugin));
        // (A velocity the plugin was flying it at is left to run out, 300 ms at most: letting go takes
        // the game a moment, and the skater is to leave the hold moving as it was, not stopped dead.)
        const bool now = !freezers_.empty();
        set_noclip_hold(now);
        if (now == before) return {};
        const auto why = queue(overlay::DebugAction::set_noclip, now);
        hold_asked_ = GetTickCount64();
        if (!why.empty() && now) freezers_.erase(std::string(plugin));
        return why;
    }
    bool frozen() const noexcept { return !freezers_.empty(); }
    // A hold the game dropped is taken again: a teleport ends noclip ("A teleport started; flight
    // stopped"), and so does a level's start, while the plugin still asks for the skater held. Before,
    // a plugin that teleported the skater it held had it loose from then on, and asking again did
    // nothing (it was held already, as far as this knew).
    void keep_hold() {
        if (freezers_.empty() || noclip_active()) return;
        const auto now = GetTickCount64();
        if (now - hold_asked_ < 250) return;
        hold_asked_ = now;
        (void)queue(overlay::DebugAction::set_noclip, true);
    }
    std::vector<WornItem> outfit_worn() override {
        std::vector<WornItem> out;
        for (auto& w : worn_items::worn_outfit()) out.push_back({std::move(w.slot), std::move(w.item), std::move(w.title)});
        return out;
    }
    std::vector<WornItem> board_parts() override {
        std::vector<WornItem> out;
        for (auto& w : worn_items::worn_board()) out.push_back({std::move(w.slot), std::move(w.item), std::move(w.title)});
        return out;
    }
    std::string item_title(std::string_view key) override { return worn_items::item_title(std::string(key)); }
    std::string files_reveal(std::string_view plugin, std::string_view folder) override {
        std::filesystem::path root, at;
        if (auto why = data_file(plugin, folder, root, at); !why.empty()) return why;
        std::error_code error;
        std::filesystem::create_directories(at, error);
        if (error || !std::filesystem::is_directory(at, error)) return "not a folder";
        const auto done = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", at.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        return done > 32 ? std::string{} : std::string("the folder could not be opened");
    }
    bool graphics_apply_tier_setting(std::string_view plugin, std::string_view key,
                                     std::string_view value, std::string& error) override {
        return held_tier_settings::set(plugin, key, value, error);
    }
    std::string graphics_read_tier_setting(std::string_view key) override {
        return dingosdk::read_tier_user_setting(key);
    }
    void graphics_request_tier_rebuild() override {
        dingosdk::request_tier_rebuild(false);
    }
    std::vector<std::string> graphics_presets() override {
        return dingosdk::discovered_graphics_presets();
    }
    bool graphics_monitor_windows_hdr(std::size_t monitor) override {
        return dingosdk::is_monitor_windows_hdr_enabled(monitor);
    }
    void splitscreen_enable(bool on) override { dingosdk::splitscreen::set_enabled(on); }
    bool splitscreen_is_enabled() override { return dingosdk::splitscreen::is_enabled(); }
    void splitscreen_spawn_guest(std::uint32_t slot, std::uint32_t pad_slot) override {
        dingosdk::splitscreen::spawn_guest(slot, pad_slot);
    }
    void splitscreen_despawn_guest(std::uint32_t slot) override { dingosdk::splitscreen::despawn_guest(slot); }
    void splitscreen_despawn_all_guests() override { dingosdk::splitscreen::despawn_all_guests(); }
    bool splitscreen_is_guest_spawned(std::uint32_t slot) override {
        return dingosdk::splitscreen::is_guest_spawned(slot);
    }
    std::uint32_t splitscreen_active_guest_count() override { return dingosdk::splitscreen::active_guest_count(); }
    std::uint32_t splitscreen_active_player_count() override { return dingosdk::splitscreen::active_player_count(); }
    bool splitscreen_is_guest() override { return dingosdk::splitscreen::is_guest(); }
    std::uint32_t splitscreen_guest_slot() override { return dingosdk::splitscreen::guest_slot(); }
    bool splitscreen_is_active() override { return dingosdk::splitscreen::is_splitscreen_active(); }
    void splitscreen_dropout() override { dingosdk::splitscreen::dropout(); }
    void splitscreen_teleport_guest_to_p1(std::uint32_t slot) override {
        dingosdk::splitscreen::teleport_guest_to_p1(slot);
    }
    void splitscreen_set_verbose_logging(std::string_view plugin, bool on) override {
        if (on && verbose_logging_owner_.empty()) {
            verbose_logging_owner_ = std::string(plugin);
            verbose_logging_before_ = dingosdk::splitscreen::is_verbose_logging();
        } else if (!on && verbose_logging_owner_ == plugin) {
            verbose_logging_owner_.clear();
        }
        dingosdk::splitscreen::set_verbose_logging(on);
    }
    bool splitscreen_is_verbose_logging() override { return dingosdk::splitscreen::is_verbose_logging(); }
    void splitscreen_set_layout(std::string_view layout) override {
        if (const auto parsed = dingosdk::splitscreen::parse_layout_strict(layout)) {
            dingosdk::splitscreen::set_layout(*parsed);
        }
    }
    std::string splitscreen_get_layout() override {
        return std::string(dingosdk::splitscreen::layout_name(dingosdk::splitscreen::get_layout()));
    }
    std::size_t splitscreen_monitor_count() override { return dingosdk::splitscreen::monitor_count(); }
    std::vector<SplitscreenMonitorInfo> splitscreen_get_monitors_info() override {
        std::vector<SplitscreenMonitorInfo> out;
        for (const auto& m : dingosdk::splitscreen::get_monitors_info()) {
            out.push_back({m.index, m.name, m.width, m.height, m.is_primary});
        }
        return out;
    }
    void splitscreen_identify_monitors() override { dingosdk::splitscreen::identify_monitors(); }
    std::uint32_t splitscreen_get_primary_monitor() override { return dingosdk::splitscreen::get_primary_monitor(); }
    std::uint32_t splitscreen_get_player_monitor(std::uint32_t slot) override {
        return dingosdk::splitscreen::get_player_monitor(slot);
    }
    void splitscreen_set_player_monitor(std::uint32_t slot, std::uint32_t monitor) override {
        dingosdk::splitscreen::set_player_monitor(slot, monitor);
    }
    std::string splitscreen_get_monitor_layout(std::size_t monitor) override {
        return std::string(dingosdk::splitscreen::layout_name(dingosdk::splitscreen::get_monitor_layout(monitor)));
    }
    void splitscreen_set_monitor_layout(std::size_t monitor, std::string_view layout) override {
        if (const auto parsed = dingosdk::splitscreen::parse_layout_strict(layout)) {
            dingosdk::splitscreen::set_monitor_layout(monitor, *parsed);
        }
    }
    bool splitscreen_is_in_cas() override { return dingosdk::splitscreen::is_in_cas(); }
    std::uint32_t splitscreen_get_player_pad(std::uint32_t slot) override {
        return dingosdk::splitscreen::get_player_pad(slot);
    }
    void splitscreen_set_player_pad(std::uint32_t slot, std::uint32_t pad) override {
        dingosdk::splitscreen::set_player_pad(slot, pad);
    }
    bool splitscreen_is_pad_connected(std::uint32_t pad) override {
        return dingosdk::splitscreen::is_pad_connected(pad);
    }
    bool splitscreen_is_guest_rumble() override { return dingosdk::splitscreen::is_guest_rumble(); }
    void splitscreen_set_guest_rumble(bool on) override { dingosdk::splitscreen::set_guest_rumble(on); }
    void splitscreen_set_audio_mode(std::string_view mode) override {
        if (const auto parsed = dingosdk::splitscreen::parse_audio_mode_strict(mode)) {
            dingosdk::splitscreen::set_audio_mode(*parsed);
        }
    }
    std::string splitscreen_get_audio_mode() override {
        return std::string(dingosdk::splitscreen::audio_mode_name(dingosdk::splitscreen::get_audio_mode()));
    }
    void splitscreen_set_audio_inverted(bool inverted) override {
        dingosdk::splitscreen::set_audio_inverted(inverted);
    }
    bool splitscreen_is_audio_inverted() override { return dingosdk::splitscreen::is_audio_inverted(); }
    void release(std::string_view plugin) override {
        held_tier_settings::release(plugin);
        if (verbose_logging_owner_ == plugin) {
            dingosdk::splitscreen::set_verbose_logging(verbose_logging_before_);
            verbose_logging_owner_.clear();
        }
        native_input_source::release_pad_output(plugin);
        if (muters_.asks(plugin)) game_mute(plugin, false);
        if (const auto found = air_quieters_.find(plugin); found != air_quieters_.end()) {
            air_quieters_.erase(found);
            apply_air_sounds();
        }
        if (const auto found = foot_quieters_.find(plugin); found != foot_quieters_.end()) {
            foot_quieters_.erase(found);
            multiplayer::set_foot_sounds_quiet(!foot_quieters_.empty());
        }
        if (const auto found = ambience_quieters_.find(plugin); found != ambience_quieters_.end()) {
            ambience_quieters_.erase(found);
            (void)ambience::set_quiet(!ambience_quieters_.empty());
        }
        skater_bushing_sounds(plugin, true);
        grind_target::release(plugin);
        input::gameplay_options().release(plugin);
        placement_physics::release(plugin);
        ui_values::release(base_, plugin);
        if (capture_owner_ == plugin) {
            capture::recorder().discard();
            capture_owner_.clear();
        }
        if (hold_owner_ == plugin) (void)skater_hold(plugin, false);
        plugin_feed::release_hidden(std::string(plugin));
        plugin_feed::release_placements(std::string(plugin));
        plugin_feed::release_hidden_items(std::string(plugin));
        world_entities::clear(plugin);
        world_entities::follow(plugin, {});
        throwdown_flag_leave(plugin);
        dialog_close(plugin, {});
        tricks::feed::ask(std::string(plugin), false);
        bonecam::bone_cam_release(plugin);
        if (keys_owner_ == plugin) {
            overlay::hide_game_keys({});
            keys_owner_.clear();
        }
        if (buttons_owner_ == plugin) {
            overlay::hide_game_buttons(0);
            overlay::hold_game_buttons(0);
            buttons_owner_.clear();
        }
        if (free_camera_owner_ == plugin) (void)free_camera(plugin, false);
        zooms_.erase(std::string(plugin));
        shifts_.erase(std::string(plugin));
        if (pad_flight_owner_ == plugin) (void)pad_flight(plugin, false);
        if (competition_owner_ == plugin) competition(plugin, false);
        stop_clip(plugin);
        text_overrides::release(plugin);
        plugin_sound::stop_all(plugin);
        effects::clear(plugin);
        outfit_overlay::clear(plugin);
        item_browser::release_owner(plugin);
        (void)outfit_overlay::set_layers(std::string(plugin), {});
        multiplayer::stand_ins::clear(plugin);
        board_pose::release(plugin);
        board_material::clear(plugin);
        cancel_throwdown(plugin);
        multiplayer::custom_throwdowns::remove_plugin(plugin);
        if (capturer_ == plugin) capturer_.clear();
        if (std::erase_if(replacements_, [&](const auto& r) { return r.second.first == plugin; })) publish_replacements();
        if (recorder_ == plugin) recorder_.clear();
        release_camera(plugin);
        (void)freeze(plugin, false);
        hide_hud(plugin, false);
        xray::prepare(plugin, false);
        xray::hide(plugin, false);
        hud_corner::release(plugin);
        score_line::release(plugin);
        game_speed::ask(plugin, 1.0f);
        held_settings::release(plugin);
        launches::release(plugin);
        pad_hide::release(plugin);
        trick_rewrite::release(plugin);
        trainer::release_plugin_tunes(plugin);
        if (reacher_ == plugin) {
            skater_animation::reach(std::nullopt);
            reacher_.clear();
        }
        if (looker_ == plugin) {
            screen_look::clear();
            looker_.clear();
        }
        if (surfacer_ == plugin) {
            multiplayer::set_surface_sound(0);
            surfacer_.clear();
        }
        screen_shader::clear(plugin);
        world_shader::clear(plugin);
        sun_shadow::want(plugin, false);
        (void)sun::set(plugin, std::nullopt);
        world_views::clear(plugin);
        doorways::end(plugin); // (its pair, and the level opened in it, end with it: none waits out the 300 ms)
        world_detail::release(plugin);
        camera_carry::stop(camera_carry::owner_of(plugin)); // (its own carry alone: its camera.carry's or its doorways')
        // (A warp or velocity it asked and the skater has not had yet, a velocity's hold above all, is not given after it.)
        // (Its own alone: one asked since by another plugin, or by doorways, is left.)
        if (warp_asker_ == plugin) cancel_plugin_warp(warp_sequence_), warp_asker_.clear();
        if (velocity_asker_ == plugin) cancel_plugin_velocity(velocity_sequence_), velocity_asker_.clear();
        replay_editor::forget(plugin);
        if (viewmodeler_ == plugin) {
            stop_rumble();
            input_scene_until_ = 0;
            viewmodel::unload();
            viewmodeler_.clear();
        }
        if (poser_ == plugin) {
            skater_animation::pose({}, 1);
            poser_.clear();
        }
        if (carrier_ == plugin) {
            skater_animation::carry(std::nullopt);
            carrier_.clear();
        }
        if (cycler_ == plugin) {
            first_person::plugin_link.flags.store(0, std::memory_order_release);
            cycler_.clear();
        }
        hide_nametags(plugin, false);
        if (room_owner_ == plugin) room_leave(plugin);
        if (set_owner_ == plugin) (void)room_show(plugin, false, false);
        (void)multiplayer::set_skater_copy(plugin, std::nullopt);
        if (const auto seen = telemetry_seen_.find(plugin); seen != telemetry_seen_.end()) telemetry_seen_.erase(seen);
        plugin_feed::release_tags(std::string(plugin));
        if (std::erase_if(binds_, [&](const auto& item) { return item.first.first == plugin; })) publish_binds();
    }
    void set_storage(const std::filesystem::path& storage) {
        if (!binds_file_.empty() || storage.empty()) return;
        binds_file_ = storage / "binds.json";
        load_overrides();
    }

private:
    // Why no plugin's line may be in skate.'s score HUD now ("" when one may), in this order. Each is
    // checked at the call and every tick while a line is wanted. Where the game's state cannot be told
    // (an activity's player not verified, a challenge's hooks not in) the line is refused, never shown.
    std::string score_line_refusal() {
        if (multiplayer_session_active()) return "never in a multiplayer session";
        if (multiplayer::local_throwdown_active() || multiplayer::local_throwdown_event_active() || throwdowns::kit::match().in_activity ||
            competition_stock_physics())
            return "never during a throwdown or match";
        if (challenge_or_activity()) return "never during a challenge or activity";
        if (multiplayer::replay_editor_open(base_)) return "not in the replay editor";
        if (multiplayer::native_pause_menu_open()) return "not while a menu is open";
        return {};
    }
    // Challenges are checked on every call. Only the game's activity getter waits 250 ms between
    // reads while a line is wanted; an unknown holds the display back and is logged once.
    bool challenge_or_activity() {
        return activity_.running(profile_runtime::local_challenge_attempt_open(), GetTickCount64(), [&] {
            const char* why{};
            const bool active = multiplayer::local_player_in_activity(&why);
            if (why && !std::exchange(activity_unknown_said_, true))
                logging::log(logging::Level::warning, logging::Channel::plugins,
                    "Plugins' score lines stay down: whether the player is in an activity cannot be told ({}).", why);
            return active;
        });
    }
    score_line::ActivityCheck activity_;
    bool activity_unknown_said_{};
    void publish_replacements() {
        std::vector<skater_animation::Replacement> list;
        for (const auto& [key, value] : replacements_) list.push_back(value.second);
        skater_animation::set_replacements(std::move(list));
    }
    std::string player_, recorder_, thrower_, capturer_;
    std::string keys_owner_; // the plugin whose keys the game does not see
    std::string buttons_owner_, free_camera_owner_, pad_flight_owner_, competition_owner_, hold_owner_;
    std::string verbose_logging_owner_;
    bool verbose_logging_before_{};
    std::uint64_t capture_until_{}, flight_read_at_{};
    std::optional<FlightInput> flight_;
    // By (trick, pop): the plugin and its clip.
    std::map<std::pair<std::string, std::string>, std::pair<std::string, skater_animation::Replacement>> replacements_;
    // What each plugin's mod held of variants when last read (variants).
    struct VariantRead {
        std::uint64_t at{};
        bool declared{};
        std::vector<std::string> installed;
    };
    std::map<std::string, VariantRead, std::less<>> variant_reads_;
    std::vector<content::Mod> enabled_mods_;
    std::string reacher_; // the plugin holding the skater's arm (skater_reach)
    std::string poser_;   // the plugin turning the skater's joints (skater_pose)
    std::string mounter_; // the plugin placing the whole board (board_mount)
    std::uint64_t mount_at_{};
    std::string carrier_; // the plugin having the skater carry something (skater_carry)
    std::uint64_t carry_at_{};
    std::set<std::string, std::less<>> nametag_hiders_; // the plugins holding the nametags off (hide_nametags)
    std::string cycler_; // the plugin whose camera is in the camera height cycle (camera_cycle)
    std::uint64_t cycle_at_{};
    std::string room_owner_; // the plugin in the character room (room_open)
    bool room_quiet_{};         // the game's interface is hidden for that room (tick_hud gives it back)
    bool room_ui_was_hidden_{}; // as the interface was before
    std::string set_owner_;  // the plugin that has the room's set shown without the menu (room_show)
    bool set_skater_{};      // and whether its skater is drawn in it
    std::uint64_t pose_at_{};
    std::string looker_;  // the plugin whose look is on the screen (screen_look)
    std::string surfacer_; // the plugin whose surface sound the local skater's sounds have
    std::string warp_asker_, velocity_asker_; // the plugins whose skater.warp and skater.set_velocity were taken last
    std::uint64_t warp_sequence_{}, velocity_sequence_{}; // (and their numbers)
    int rumble_slot_{-1};
    std::uint64_t rumble_until_{}, rumble_next_{}, input_scene_until_{};
    std::string viewmodeler_; // the plugin whose viewmodel is loaded (viewmodel_load)
    std::uint64_t look_at_{};
    std::uint64_t reach_at_{};
    struct MouseReader {
        MouseMotion motion;
        std::uint64_t at{};
    };
    std::map<std::string, MouseReader, std::less<>> mouse_readers_;
    std::uint64_t enabled_read_at_{};
    // The Bone Cam's slam and strike counts each plugin last read with its telemetry.
    std::map<std::string, std::pair<std::uint64_t, std::uint64_t>, std::less<>> telemetry_seen_;
    using BindKey = std::pair<std::string, std::string>;
    struct Bind {
        std::uint32_t own{};
        ControllerComboLatch latch;
    };
    std::uint32_t combo_in_use(const BindKey& key, const Bind& bind) const {
        const auto found = overrides_.find(key);
        return found != overrides_.end() ? found->second : bind.own;
    }
    void publish_binds() {
        std::vector<plugin_ui::Bind> list;
        for (const auto& [key, bind] : binds_) list.push_back({key.first, key.second, bind.own, combo_in_use(key, bind)});
        plugin_ui::publish_binds(std::move(list));
    }
    void apply_rebinds() {
        auto changes = plugin_ui::take_rebinds();
        if (changes.empty()) return;
        for (auto& change : changes) {
            BindKey key{std::move(change.plugin), std::move(change.action)};
            if (!change.combo) overrides_.erase(key);
            else if (!*change.combo || valid_action_binding(*change.combo)) overrides_[std::move(key)] = *change.combo;
        }
        save_overrides();
        publish_binds();
    }
    // binds.json: {"<plugin>": {"<action>": combo}}, the player's choices only.
    void load_overrides() {
        try {
            std::ifstream in(binds_file_, std::ios::binary);
            if (!in) return;
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const auto json = Json::parse(text, {256 * 1024, 4, 4096});
            if (!json.is_object()) return;
            for (const auto& [plugin, actions] : json.items()) {
                if (!actions.is_object()) continue;
                for (const auto& [action, combo] : actions.items())
                    if (combo.is_number_unsigned() && combo.get<std::uint64_t>() <= 0xffffffffu)
                        overrides_[{plugin, action}] = static_cast<std::uint32_t>(combo.get<std::uint64_t>());
            }
        } catch (const std::exception&) {
            overrides_.clear(); // a broken file is the plugins' own binds again
        }
    }
    void save_overrides() {
        if (binds_file_.empty()) return;
        auto json = Json::object();
        for (const auto& [key, combo] : overrides_) {
            if (!json.contains(key.first)) json[key.first] = Json::object();
            json[key.first][key.second] = combo;
        }
        try {
            std::filesystem::create_directories(binds_file_.parent_path());
            auto temporary = std::filesystem::path(binds_file_) += ".tmp";
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                const auto text = json.dump(2);
                if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) return;
            }
            std::filesystem::rename(temporary, binds_file_);
        } catch (const std::exception&) {
        }
    }
    static std::string reply(const std::string& answer) {
        return answer.starts_with("error") || answer.find("not") != std::string::npos ? answer : std::string{};
    }
    std::string world_controls_text() override {
        const auto c = local_profile_world_controls().choices;
        std::string text;
        const auto line = [&](std::string_view key, double value) {
            if (value >= 0) text += std::format("{}={}\n", key, value);
        };
        line("fog", c.fog), line("fog_distance", c.fog_distance), line("sky_brightness", c.sky_brightness), line("clouds", c.clouds);
        line("wind_strength", c.wind_strength), line("wind_direction", c.wind_direction);
        for (const auto& [key, value] : c.atmosphere)
            if (const auto* control = find_atmosphere_control(key)) text += key + "=" + atmosphere_value_text(*control, value) + "\n";
        return text;
    }
    std::string set_atmosphere(const std::vector<std::pair<std::string, std::string>>& values) override {
        for (const auto& [key, value] : values)
            if (!set_local_atmosphere_control(key, value)) return key + " " + value + " was refused (no map, or not that value)";
        return {};
    }
    std::string time_of_day_now() override {
        static constexpr std::array<std::string_view, 8> times{"default", "morning", "noon", "afternoon", "evening", "night",
                                                               "weatherday", "weathernight"};
        const auto world = local_profile_world_layers();
        if (world.map == WorldMap::none) return {};
        unsigned forced{};
        const auto groups = time_of_day_layers(world.map);
        for (unsigned n = 1; n < times.size(); ++n) {
            if (groups[n - 1].empty()) return "default";
            const auto& choice = world.choices[groups[n - 1].front()];
            if (choice == "on") {
                if (forced) return "default";
                forced = n;
            } else if (choice != "off") {
                return "default";
            }
        }
        return std::string(times[forced]);
    }
    // As the console's `tod`: each map has seven time layers, "<map>_tod_<n>_<name>"; one is
    // forced on and the rest off, or all seven go back to the level's own choice. Each lighting
    // tier's seven the level has go with them (time_of_day_layers).
    std::string time_of_day(std::string_view wanted) {
        static constexpr std::array<std::string_view, 8> times{"default", "morning", "noon", "afternoon", "evening", "night",
                                                               "weatherday", "weathernight"};
        const auto found = std::find(times.begin(), times.end(), wanted);
        if (found == times.end()) return "a time of day is default, morning, noon, afternoon, evening, night, weatherday or weathernight";
        const auto slot = static_cast<std::size_t>(found - times.begin());
        const auto world = local_profile_world_layers();
        if (world.controlled_by_host) return "the host chooses the time of day";
        if (world.map == WorldMap::none) return "no map is loaded";
        const auto changes = time_of_day_changes(
            world.map, slot, [&](std::size_t layer) { return layer < world.supported.size() && world.supported[layer]; });
        if (changes.empty()) return "this map has no time of day";
        bool saved = true;
        for (const auto& change : changes) saved = saved && set_local_world_layer(world_layers()[change.layer].key, change.mode);
        return saved ? std::string{} : local_profile_world_layers().feedback;
    }

    std::uintptr_t base_;
    std::string capture_owner_, capture_file_; // the plugin whose capture it is, and where it saved to
    std::string camera_holder_, follower_, camera_status_;
    std::optional<bool> camera_hooks_; // unset until the first request reaches apply_camera
    world_views::Requests zooms_, shifts_;
    std::array<float, 16> camera_pose_{};
    float camera_fov_{};
    bool camera_shown_{}, camera_releasing_{};
    std::set<std::string, std::less<>> freezers_;
    // Quiet while any plugin asks; a flick's sound kept only while every one of them keeps it.
    void apply_air_sounds() {
        bool flicks = true;
        for (const auto& [name, keeps] : air_quieters_) flicks = flicks && keeps;
        multiplayer::set_air_sounds_quiet(!air_quieters_.empty(), flicks);
    }
    std::set<std::string, std::less<>> ambience_quieters_; // the plugins keeping the game's background quiet (ambience_sounds)
    std::set<std::string, std::less<>> bushing_quieters_;
    std::set<std::string, std::less<>> foot_quieters_; // the plugins keeping the footsteps quiet (skater_foot_sounds)
    std::map<std::string, bool, std::less<>> air_quieters_; // the plugins keeping the board quiet in the air, and whether each keeps flicks
    ULONGLONG hold_asked_{}; // when noclip was last asked for, for a hold (keep_hold)
    std::set<std::string, std::less<>> hud_hiders_;
    bool hud_was_hidden_{};
    bool hud_shown_for_menu_{}; // the UI a plugin hid is shown for now: a game menu is up
    bool music_started_{};
    std::map<BindKey, Bind> binds_;
    std::map<BindKey, std::uint32_t> overrides_;
    std::filesystem::path binds_file_;
};
RealGame* the_game{};
}

Game& real_game(std::uintptr_t image_base, const std::filesystem::path& storage) {
    static auto* game = new RealGame(image_base); // the process's lifetime, as the host's
    the_game = game;
    game->set_storage(storage);
    return *game;
}
void apply_plugin_camera(std::uintptr_t image_base, std::uintptr_t client, bool ready, bool phase, bool world_playing) noexcept {
    try {
        if (the_game) the_game->apply_camera(image_base, client, ready, phase, world_playing);
    } catch (...) {}
}
bool plugin_freeze_active() noexcept { return the_game && the_game->frozen(); }
bool plugin_input_capture() noexcept { return the_game && the_game->capturing(); }
void tick_plugin_sounds(std::uintptr_t image_base, std::uintptr_t client, bool ready) noexcept {
    plugin_sound::tick(image_base, client, ready);
    if (the_game) the_game->tick_rumble(ready && client != 0);
    try {
        if (the_game) the_game->tick_hud();
    } catch (...) {}
}
void tick_plugin_animation(std::uintptr_t image_base, std::uintptr_t client) noexcept {
    try {
        if (the_game) the_game->tick_animation(image_base, client);
    } catch (...) {}
}
}
