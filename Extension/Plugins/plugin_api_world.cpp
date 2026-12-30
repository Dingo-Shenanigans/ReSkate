#include "plugin_api.h"
#include "plugin_game.h"
#include "plugin_bodies.h"
#include "plugin_session_feed.h"
#include "Extension/Multiplayer/Remote/cosmetics.h"
#include "Extension/Multiplayer/Remote/stand_ins.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/native_audio.h"
#include "Engine/Vfs/mod_list.h"
#include "lua.h"
#include "lualib.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <thread>

// The wider set's game parts of the reskate API: the skater's state, control and save points, the
// HUD, park editor objects, the environment, travel, AI skaters, other players' skaters, nametags,
// voice, chat, throwdowns, music, progress, settings, input binds and full-screen screens. Each
// checks its permission, its arguments and its own rate, and the game (plugin_game.h) does the rest
// under the game's own rules (a session's host, the park editor's limits).
namespace dingosdk::plugins {
const char* skater_state_name(std::uint32_t state) {
    if (state >= 100 && state < 200) return "riding";
    if (state >= 200 && state < 300) return "air";
    if (state >= 300 && state < 400) return "wipeout";
    // 701 is a grind too (Engine/Game/Build/20260929/launches.h, other_grind_state).
    if ((state >= 400 && state < 500) || state == 701) return "grinding";
    if (state >= 500 && state < 600) return "off_board";
    if (state == 602) return "planted";
    return state ? "other" : "none";
}

struct WorldApi {
    // ---- events.skater -------------------------------------------------------------------------
    static int state(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "events.skater", "reskate.skater.state");
        const auto now = game_of(plugin).physics_state();
        if (!now) lua_pushnil(L);
        else lua_pushstring(L, skater_state_name(*now));
        return 1;
    }
    // ---- skater.control ------------------------------------------------------------------------
    // surface_sound(word or nil[, fields]): the local skater's sounds as on the surface that physics
    // material word names, wherever the skater is, in the sound's material fields listed in fields
    // (1 to 18; omitted: every one); nil gives each surface its own. Only a surface of the game's own
    // material grid: both of the word's slots (material, bits 6-18; property, bits 19-31) one the root
    // level's grid has (a slot past them is read from other memory, and the game crashes on contact). Its
    // flags (bits 0-5) are not used: each field keeps its own.
    static int surface_sound(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.surface_sound");
        std::optional<std::uint32_t> word;
        if (!lua_isnoneornil(L, 1)) {
            const double value = luaL_checknumber(L, 1);
            if (!(value >= 1 && value <= 4294967295.0) || value != std::floor(value)) luaL_argerror(L, 1, "not a physics material word");
            const auto packed = static_cast<std::uint32_t>(value);
            const std::uint32_t material = (packed >> 6) & 0x1fffU, property = packed >> 19;
            if (material >= addr::native_audio::material_slots || property >= addr::native_audio::material_slots)
                luaL_argerror(L, 1, "not a surface of the game's material grid (its material and property slots are 0 to 115)");
            word = packed;
        }
        std::uint32_t fields = ~0U;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            const int count = lua_objlen(L, 2);
            if (count < 1 || count > 18) luaL_argerror(L, 2, "1 to 18 fields");
            fields = 0;
            for (int i = 1; i <= count; ++i) {
                lua_rawgeti(L, 2, i);
                const double field = luaL_checknumber(L, -1);
                if (!(field >= 1 && field <= 18) || field != std::floor(field)) luaL_argerror(L, 2, "fields are 1 to 18");
                fields |= 1U << (static_cast<int>(field) - 1);
                lua_pop(L, 1);
            }
        }
        return result(L, game_of(plugin).skater_surface_sound(plugin.id(), word, fields));
    }
    // air_sounds(on[, flicks]): false keeps the local skater's board sounds quiet while it is in the air (the bearings
    // spinning, a flick), as long as any plugin asks; with flicks true, all but a flick's (a late flick still sounds);
    // true gives them back. A plugin's ask goes when it stops. Other players in a session hear the skater as it sounds here.
    static int air_sounds(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.air_sounds");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        bool flicks = false;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TBOOLEAN);
            flicks = lua_toboolean(L, 2) != 0;
        }
        return result(L, game_of(plugin).skater_air_sounds(plugin.id(), lua_toboolean(L, 1) != 0, flicks));
    }
    // foot_sounds(on): false keeps the local skater's footsteps quiet as they walk (the game's own steps), as long as any
    // plugin asks; true gives them back. A plugin's ask goes when it stops. Other players in a session hear the skater as it
    // sounds here.
    static int foot_sounds(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.foot_sounds");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        return result(L, game_of(plugin).skater_foot_sounds(plugin.id(), lua_toboolean(L, 1) != 0));
    }
    // bushing_sounds(false) quiets the local board's squeak in turns until every caller releases
    // it with true or stops. Others in a session hear the same sound.
    static int bushing_sounds(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.bushing_sounds");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        return result(L, game_of(plugin).skater_bushing_sounds(plugin.id(), lua_toboolean(L, 1) != 0));
    }
    static int control(lua_State* L, const char* action) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater control");
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).control(action));
    }
    static int noclip(lua_State* L) { return control(L, lua_toboolean(L, 1) ? "noclip_on" : "noclip_off"); }
    static int boost(lua_State* L) {
        const std::string kind = luaL_checkstring(L, 1);
        if (kind == "forward") return control(L, "boost_forward");
        if (kind == "up") return control(L, "boost_up");
        if (kind == "offboard") return control(L, "boost_offboard");
        luaL_argerror(L, 1, "a boost is \"forward\", \"up\" or \"offboard\"");
        return 0;
    }
    static int freeze(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.freeze");
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).freeze(plugin.id(), lua_toboolean(L, 1)));
    }
    // wipeout(force): the skater bails as from a slam of that force (0.5 to 3); four a second at most.
    // (A wipeout asked for stands for a quarter of a second, until the game next picks the skater's
    // state: asked for while the skater is held or being moved, it lapses. One every 2 s left a plugin
    // no way to ask again in time, so the limit is the request's own life: one can be kept standing.)
    static int wipeout(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.wipeout");
        const double force = luaL_optnumber(L, 1, 2.5);
        if (!(force >= 0.5 && force <= 3)) luaL_argerror(L, 1, "a wipeout's force is 0.5 to 3");
        const double now = plugin.services_.now_ms();
        if (now - plugin.wipeout_at_ < 250) return result(L, "four wipeouts a second at most");
        plugin.wipeout_at_ = now;
        return result(L, game_of(plugin).wipeout(static_cast<float>(force)));
    }
    // skydive(): the game's own skydive for a skater falling on foot, which otherwise stays in a plain
    // fall until the player makes an air move. It stands for a quarter of a second: asked every tick
    // for as long as the dive is wanted. On its feet, on the board or once the dive has begun it does
    // nothing; the game ends the dive itself where the body lands.
    static int skydive(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.skydive");
        return result(L, game_of(plugin).skydive());
    }
    // skater.xray(on): the x-ray ready (the renderer followed) while on; d:skeleton draws it.
    static int xray(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "overlay", "reskate.skater.xray");
        return result(L, game_of(plugin).xray(plugin.id(), lua_toboolean(L, 1) != 0));
    }
    // skater.hide(on): the local skater not drawn on this screen while on (nothing: true).
    static int hide_skater(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.hide");
        return result(L, game_of(plugin).hide_skater(plugin.id(), lua_isnone(L, 1) || lua_toboolean(L, 1) != 0));
    }
    // skater.shape_launch(from, shape): the launches out of `from` ("grind", "ollie", "no_comply" or
    // "boneless") from now on, {across =, along =, up =} in m/s, each set if given (across the
    // direction of travel, + its left); nil the game's own.
    static int shape_launch(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.control", "reskate.skater.shape_launch");
        const std::string from = luaL_checkstring(L, 1);
        if (!one_of(launches, from))
            luaL_argerror(L, 1, "a launch is out of \"grind\", \"ollie\", \"no_comply\" or \"boneless\"");
        if (lua_isnoneornil(L, 2)) return result(L, game_of(plugin).shape_launch(plugin.id(), from, std::nullopt));
        luaL_checktype(L, 2, LUA_TTABLE);
        LaunchShape shape;
        const auto speed = [&](const char* field, std::optional<float>& out) {
            lua_getfield(L, 2, field);
            if (!lua_isnil(L, -1)) {
                const double value = luaL_checknumber(L, -1);
                if (!(std::abs(value) <= 50)) luaL_error(L, "a launch's %s speed is -50 to 50 m/s", field);
                out = static_cast<float>(value);
            }
            lua_pop(L, 1);
        };
        speed("across", shape.across);
        speed("along", shape.along);
        speed("up", shape.up);
        if (!shape.across && !shape.along && !shape.up) luaL_argerror(L, 2, "a launch's shape sets across, along or up");
        return result(L, game_of(plugin).shape_launch(plugin.id(), from, shape));
    }
    // board.motion(): the board's velocity and spin in the last physics step, and where it and its deck
    // were last drawn in the world (bone 1, the board's place, is drawn in the world; the deck is bone 3
    // on bone 2 on it), or nil.
    static int board_motion(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.read", "reskate.board.motion");
        const auto v = game_of(plugin).board_velocity();
        if (!v) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        push_position(L, *v);
        lua_setfield(L, -2, "velocity");
        if (const auto spin = game_of(plugin).board_spin()) {
            push_position(L, *spin);
            lua_setfield(L, -2, "spin");
        }
        if (const auto bones = game_of(plugin).board_bones()) {
            const auto push_place = [&](const anim_studio::Joint& at, const char* field) {
                lua_createtable(L, 0, 2);
                push_position(L, at.position);
                lua_setfield(L, -2, "position");
                push_quaternion(L, at.rotation);
                lua_setfield(L, -2, "rotation");
                lua_setfield(L, -2, field);
            };
            const auto joint = [&](int b) {
                const auto& bone = (*bones)[static_cast<std::size_t>(b)];
                anim_studio::Joint j;
                j.position = bone.position;
                j.rotation = anim_studio::normalised(bone.rotation);
                return j;
            };
            // A child placed on its parent: turned by it, and moved by it from its own position.
            const auto on = [](const anim_studio::Joint& parent, const anim_studio::Joint& child) {
                anim_studio::Joint out;
                const auto moved = anim_studio::rotate(parent.rotation, child.position);
                out.position = {parent.position[0] + moved[0], parent.position[1] + moved[1], parent.position[2] + moved[2]};
                out.rotation = anim_studio::normalised(anim_studio::multiply(parent.rotation, child.rotation));
                return out;
            };
            const auto place = joint(1);
            push_place(place, "place");
            push_place(on(on(place, joint(2)), joint(3)), "deck");
        }
        return 1;
    }
    // ---- camera -------------------------------------------------------------------------------------
    static float fov_at(lua_State* L, int index) {
        const double fov = luaL_optnumber(L, index, 0);
        if (!(fov == 0 || (fov >= 10 && fov <= 150))) luaL_argerror(L, index, "a field of view is 10 to 150 degrees (0 or none: the camera's own)");
        return static_cast<float>(fov);
    }
    // look(position, target, fov): the view from position towards target.
    static int camera_look(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.look");
        const auto eye = position_of(L, 1, "the camera's position");
        const auto target = position_of(L, 2, "what the camera looks at");
        const float fov = fov_at(L, 3);
        Vec3 back{eye[0] - target[0], eye[1] - target[1], eye[2] - target[2]};
        const float length = std::sqrt(back[0] * back[0] + back[1] * back[1] + back[2] * back[2]);
        if (!(length > 0.01f)) luaL_error(L, "the camera's position and what it looks at are the same point");
        for (auto& v : back) v /= length;
        Vec3 right{back[2], 0, -back[0]};
        const float flat = std::sqrt(right[0] * right[0] + right[2] * right[2]);
        if (flat > 0.001f) {
            right[0] /= flat;
            right[2] /= flat;
        } else right = {1, 0, 0}; // straight up or down
        const Vec3 up{back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2], back[0] * right[1] - back[1] * right[0]};
        const std::array<float, 16> pose{right[0], right[1], right[2], 0, up[0], up[1], up[2], 0,
                                         back[0], back[1], back[2], 0, eye[0], eye[1], eye[2], 1};
        return result(L, game_of(plugin).set_camera(plugin.id(), pose, fov));
    }
    // set(position, forward, up, fov): the view from position along forward, `up` giving its roll.
    static int camera_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.set");
        const auto eye = position_of(L, 1, "the camera's position");
        const auto forward = position_of(L, 2, "the camera's forward");
        const auto up_hint = position_of(L, 3, "the camera's up");
        const float fov = fov_at(L, 4);
        return result(L, game_of(plugin).set_camera(plugin.id(), camera_pose(L, eye, forward, up_hint), fov));
    }
    // A camera's pose (rows right, up, back and position) from where it is, the way it looks and an up that gives its roll.
    static std::array<float, 16> camera_pose(lua_State* L, const Vec3& eye, const Vec3& forward, const Vec3& up_hint, const char* who = "the camera") {
        const auto length = [](const Vec3& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
        const auto cross = [](const Vec3& a, const Vec3& b) {
            return Vec3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        };
        Vec3 back{-forward[0], -forward[1], -forward[2]};
        const float lb = length(back);
        if (!(lb > 1e-4f)) luaL_error(L, "%s's forward has no length", who);
        for (auto& v : back) v /= lb;
        auto right = cross(up_hint, back);
        const float lr = length(right);
        if (!(lr > 1e-4f)) luaL_error(L, "%s's up is along its forward", who);
        for (auto& v : right) v /= lr;
        const auto up = cross(back, right);
        return {right[0], right[1], right[2], 0, up[0], up[1], up[2], 0, back[0], back[1], back[2], 0, eye[0], eye[1], eye[2], 1};
    }
    static int camera_follow(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.follow");
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).follow_player(plugin.id(), lua_isnoneornil(L, 1) ? 0 : player_id(L, 1, "not a player")));
    }
    static int camera_release(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.release");
        game_of(plugin).release_camera(plugin.id());
        return 0;
    }
    static int camera_held(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.held");
        return result(L, game_of(plugin).camera_status(plugin.id()));
    }
    // camera.cycle(state): the plugin's camera as a step of the camera height button's cycle: nil (out
    // of it), "ready" (in it, off) or "active" (in it, on). For 300 ms, so every tick.
    static int camera_cycle(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.cycle");
        auto state = Game::CycleCamera::out;
        if (!lua_isnoneornil(L, 1)) {
            const std::string_view s = luaL_checkstring(L, 1);
            if (s == "ready") state = Game::CycleCamera::ready;
            else if (s == "active") state = Game::CycleCamera::active;
            else luaL_argerror(L, 1, "a camera's place in the cycle is nil, \"ready\" or \"active\"");
        }
        return result(L, game_of(plugin).camera_cycle(plugin.id(), state));
    }
    // camera.zoom(scale): the view the game draws, with its field of view times `scale`, 0.25 to 2 (under 1 narrower,
    // closer), for 0.3 s, so every tick; nil or 1 lets it go. Every plugin's zoom counts, multiplied. Whichever camera has
    // the view (the game's, a plugin's, Spectate's, Freecam's, first person's) is left as it is, so it goes with a camera
    // another plugin holds; camera.get's fov, and what is placed over the picture, are as drawn. True, or false and why.
    // (Whether this build's views can be changed is found on the client tick after the first ask: until then true means
    // asked for, and an ask after that is false, with why, if they cannot.)
    static int camera_zoom(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.zoom");
        float scale = 1.0f;
        if (!lua_isnoneornil(L, 1)) {
            const double value = luaL_checknumber(L, 1);
            if (!(value >= 0.25 && value <= 2)) luaL_argerror(L, 1, "a zoom is 0.25 to 2 times the field of view");
            scale = static_cast<float>(value);
        }
        return result(L, game_of(plugin).camera_zoom(plugin.id(), scale));
    }
    // camera.shift(offset): the view the game draws moved by `offset` (a vector: metres along the camera's own right, up and
    // back, each -2 to 2), for 0.3 s, so every tick; nil or a zero vector lets it go. Every plugin's shift counts, added.
    // As with camera.zoom, no camera is touched (it goes with a camera another plugin holds), and camera.get, and what is
    // placed over the picture, are as drawn. True, or false and why. (The first ask, as with camera.zoom.)
    static int camera_shift(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.shift");
        std::array<float, 3> offset{};
        if (!lua_isnoneornil(L, 1)) {
            const auto v = position_of(L, 1, "the camera's shift");
            for (std::size_t i = 0; i < 3; ++i) {
                if (!(v[i] >= -2 && v[i] <= 2)) luaL_argerror(L, 1, "a shift is at most 2 m each way");
                offset[i] = v[i];
            }
        }
        return result(L, game_of(plugin).camera_shift(plugin.id(), offset));
    }
    // camera.get(): the view as drawn: {position, forward, right, up, fov, free, zoom, shift}, or nil without a camera.
    // position and fov are with every plugin's zoom and shift (camera.zoom, camera.shift), as the picture is: `zoom` the field
    // of view's scale and `shift` the move (metres along right, up and back) in it now. The camera's own is fov / zoom (at
    // the renderer's limits, near enough), and position - right * shift.x - up * shift.y + forward * shift.z: a plugin
    // holding a camera of its own sets it from that, not from what is drawn, or the zoom and shift are put on twice.
    static int camera_get(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.get");
        const auto view = game_of(plugin).camera_view();
        if (!view) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 3);
        push_position(L, view->position);
        lua_setfield(L, -2, "position");
        push_position(L, view->forward);
        lua_setfield(L, -2, "forward");
        push_position(L, view->right);
        lua_setfield(L, -2, "right");
        push_position(L, view->up);
        lua_setfield(L, -2, "up");
        lua_pushnumber(L, view->fov);
        lua_setfield(L, -2, "fov");
        lua_pushboolean(L, view->free_camera);
        lua_setfield(L, -2, "free");
        lua_pushnumber(L, view->zoom);
        lua_setfield(L, -2, "zoom");
        push_position(L, view->shift);
        lua_setfield(L, -2, "shift");
        return 1;
    }
    // camera.cut(): the game's own camera is where it means to be at its next update, with none of its easing: for
    // a plugin that has just moved the skater. True, or false and why.
    static int camera_cut(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.cut");
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).camera_cut(plugin.id()));
    }
    // camera.carry(rotation, options): the game's own camera turned by `rotation` ({x, y, z, w}; none: no turn) in one
    // update, as the skater it follows was just moved and turned by it, and following on from there: its yaw is turned by
    // as much as `rotation` turns the way it looks, and its place is worked out again about the moved skater (a cut). For a
    // plugin that moves the skater in the same tick (called after skater.warp: then at the first update after the warp's
    // physics step; none when the warp is refused). options: hold_ms (0 to 5000, 0 default: at most that long, until the game's own follow has caught up with the turn, the camera keeps the turn
    // whole instead of swinging back to the heading it had and easing round again). True, or false and why.
    static int camera_carry(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "camera", "reskate.camera.carry");
        const auto rotation = lua_isnoneornil(L, 1) ? std::array<float, 4>{0, 0, 0, 1} : quaternion_at(L, 1);
        std::uint32_t hold_ms = 0;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            hold_ms = static_cast<std::uint32_t>(number_option(L, 2, "hold_ms", 0, 0, 5000, "hold_ms is 0 to 5000"));
        }
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).camera_carry(plugin.id(), rotation, hold_ms));
    }
    // ---- trainer: one save point of the plugin's own -------------------------------------------
    static int set_point(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "trainer", "reskate.trainer.set_point");
        const auto s = plugin.services_.skater();
        if (!s) return result(L, "there is no skater");
        plugin.trainer_point_ = std::pair(s->position, s->heading);
        return result(L, {});
    }
    static int back(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "trainer", "reskate.trainer.back");
        if (!plugin.trainer_point_) return result(L, "no save point is set");
        if (!within(plugin.services_.now_ms(), plugin.teleport_second_, plugin.teleports_, plugin.limits_.teleports_per_second))
            return result(L, "asked more than twice in a second");
        switch (plugin.services_.teleport(plugin.id(), plugin.trainer_point_->first, plugin.trainer_point_->second)) {
        case Teleport::sent: return result(L, {});
        case Teleport::forbidden: return result(L, "the host has turned teleporting off");
        default: return result(L, "teleporting is unavailable now");
        }
    }
    // hold_preset(name, {[id] = number, ...}): the plugin's preset in the trainer, held: every other preset
    // and change is off while it holds, and the player cannot change them; the player's own come back, as
    // they were, on hold_preset(nil) or when the plugin stops. Ids as the trainer's presets name them
    // (tuning values and its settings). Not saved, and not put among the player's presets.
    static int hold_preset(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "trainer", "reskate.trainer.hold_preset");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).trainer_preset(plugin.id(), {}, std::nullopt));
        std::size_t length{};
        const char* name = luaL_checklstring(L, 1, &length);
        if (length == 0 || length > 48) luaL_argerror(L, 1, "a preset's name is 1 to 48 characters");
        luaL_checktype(L, 2, LUA_TTABLE);
        std::map<std::string, double, std::less<>> values;
        lua_pushnil(L);
        while (lua_next(L, 2) != 0) {
            if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "a preset's values are {[id] = number}");
            std::size_t key_length{};
            const char* key = lua_tolstring(L, -2, &key_length);
            const double value = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : NAN;
            if (key_length == 0 || key_length > 200 || !std::isfinite(value)) luaL_error(L, "a preset's values are {[id] = number}, each finite");
            std::string id(key, key_length);
            for (auto& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            values[std::move(id)] = value;
            if (values.size() > 512) luaL_error(L, "a preset holds at most 512 values");
            lua_pop(L, 1);
        }
        if (values.empty()) luaL_argerror(L, 2, "a preset holds at least one value");
        return result(L, game_of(plugin).trainer_preset(plugin.id(), std::string_view(name, length), std::move(values)));
    }
    // ---- hud ---------------------------------------------------------------------------------------
    static int hide_hud(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "hud", "reskate.hud.hide");
        game_of(plugin).hide_hud(plugin.id(), lua_toboolean(L, 1) != 0);
        return 0;
    }
    // hud.corner(hidden): skate.'s bottom left HUD hidden while true; false keeps it ready to hide.
    static int hud_corner(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "hud", "reskate.hud.corner");
        return result(L, game_of(plugin).hud_corner(plugin.id(), lua_toboolean(L, 1) != 0));
    }
    // hud.score_line(line): the plugin's own line in skate.'s score HUD at the bottom left, drawn by
    // skate.'s own widget from a model of the SDK's. Display only: what it shows never counts toward
    // the game's score, challenges, XP or progression, and the SDK's readers (score.current, the trick
    // events) never report it. `line` takes only these keys:
    //   tricks      the line's trick names, newest last: a list of at most 5 names, each 1 to 63 bytes
    //               of UTF-8 without control characters; the HUD draws the newest 3. Default none.
    //               They show once skate. has made a trick row of its own in the level (its first
    //               scored action); until then a line shows without them. A line that opens after a
    //               closed one, or after none, starts its rows again, so a repeated name comes in anew.
    //   trick_ids   optional dense list of the same length as tricks, in the same order: distinct
    //               whole-number ids from 1 to 9007199254740991. Keep an id while its row stays in the
    //               line; a new name or id makes a new row, even if the other is unchanged. Omitted
    //               or nil keeps name-only comparison. Ids may restart after nil, a plugin restart,
    //               or a closed line. After an unavailable UI update, the latest list is compared
    //               with the last rows actually shown; only its retained five rows can be recovered.
    //   points      the current action's points, the big number beside the ring: 0 to 999,999,999,
    //               floored. Default 0.
    //   line        what the line has banked, shown as "LINE: N" while above 0: 0 to 999,999,999,
    //               floored. Default 0.
    //   multiplier  the ring's number, 1 to 99. Default 1.
    //   timer       the ring's time left, 0 to 1. Default 1.
    //   closed      true for the look of a line that has ended: the ring, the big number and the rows
    //               go and "LINE: N" stays. Default false.
    // The line shows while the plugin sets it again at least every 500 ms (one call a tick is the use);
    // nil clears it at once, and it goes when the plugin stops. true, or false and why not: another
    // plugin's line is up, a multiplayer session, a throwdown or match, a challenge or activity, the
    // replay editor or a menu; skate.'s own line is showing (the plugin's yields to it, and comes back
    // 0.5 s after the game's goes idle); the corner is hidden (hud.corner); skate.'s score HUD is not
    // loaded. A key, type or value other than these is an error.
    static int score_line(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "hud.score", "reskate.hud.score_line");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).score_line(plugin.id(), std::nullopt));
        if (!lua_istable(L, 1)) luaL_error(L, "reskate.hud.score_line takes a table, or nil to clear the line");
        static constexpr std::array<std::string_view, 7> keys{"tricks", "trick_ids", "points", "line", "multiplier", "timer", "closed"};
        lua_pushnil(L);
        while (lua_next(L, 1)) {
            if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "reskate.hud.score_line: a line's keys are tricks, trick_ids, points, line, multiplier, timer and closed");
            std::size_t length = 0;
            const char* name = lua_tolstring(L, -2, &length);
            if (std::find(keys.begin(), keys.end(), std::string_view(name, length)) == keys.end()) {
                const std::string shown(name, std::min<std::size_t>(length, 32));
                luaL_error(L, "reskate.hud.score_line: no key \"%s\" (tricks, trick_ids, points, line, multiplier, timer, closed)", shown.c_str());
            }
            lua_pop(L, 1);
        }
        ScoreLine line;
        lua_getfield(L, 1, "tricks");
        const int list = lua_gettop(L);
        if (!lua_isnil(L, list)) {
            constexpr const char* not_list = "reskate.hud.score_line: tricks is a list of names, newest last";
            if (!lua_istable(L, list)) luaL_error(L, "%s", not_list);
            const auto count = static_cast<int>(lua_objlen(L, list));
            int entries = 0;
            lua_pushnil(L);
            while (lua_next(L, list)) {
                ++entries;
                lua_pop(L, 1);
            }
            if (entries != count) luaL_error(L, "%s", not_list);
            if (count > static_cast<int>(score_line::most_tricks)) luaL_error(L, "reskate.hud.score_line: at most 5 tricks");
            for (int index = 1; index <= count; ++index) {
                lua_rawgeti(L, list, index);
                if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "%s", not_list);
                std::size_t length = 0;
                const char* text = lua_tolstring(L, -1, &length);
                const std::string_view trick(text, length);
                if (trick.empty() || trick.size() > score_line::most_trick_bytes)
                    luaL_error(L, "reskate.hud.score_line: a trick's name is 1 to 63 bytes");
                if (const auto why = text_problem(trick)) luaL_error(L, "reskate.hud.score_line: %s", why);
                if (std::any_of(trick.begin(), trick.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }))
                    luaL_error(L, "reskate.hud.score_line: a trick's name holds no control characters");
                line.tricks.emplace_back(trick);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "trick_ids");
        const int ids = lua_gettop(L);
        if (!lua_isnil(L, ids)) {
            constexpr const char* not_list = "reskate.hud.score_line: trick_ids is a dense list matching tricks";
            if (!lua_istable(L, ids)) luaL_error(L, "%s", not_list);
            const auto count = static_cast<int>(line.tricks.size());
            int entries = 0;
            lua_pushnil(L);
            while (lua_next(L, ids)) {
                if (lua_type(L, -2) != LUA_TNUMBER) luaL_error(L, "%s", not_list);
                const double index = lua_tonumber(L, -2);
                if (!std::isfinite(index) || index < 1 || index > count || index != std::floor(index))
                    luaL_error(L, "%s", not_list);
                ++entries;
                lua_pop(L, 1);
            }
            if (entries != count) luaL_error(L, "%s", not_list);
            for (int index = 1; index <= count; ++index) {
                lua_rawgeti(L, ids, index);
                if (lua_type(L, -1) != LUA_TNUMBER)
                    luaL_error(L, "reskate.hud.score_line: trick_ids holds whole numbers from 1 to 9007199254740991");
                const double value = lua_tonumber(L, -1);
                if (!std::isfinite(value) || value < 1 || value > score_line::most_trick_id || value != std::floor(value))
                    luaL_error(L, "reskate.hud.score_line: trick_ids holds whole numbers from 1 to 9007199254740991");
                const auto id = static_cast<std::uint64_t>(value);
                if (std::find(line.trick_ids.begin(), line.trick_ids.end(), id) != line.trick_ids.end())
                    luaL_error(L, "reskate.hud.score_line: trick_ids holds no duplicate ids");
                line.trick_ids.push_back(id);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        // A number field: a Lua number (not a string), finite and within its range.
        const auto number = [&](const char* name, double fallback, double low, double high, const char* range) {
            lua_getfield(L, 1, name);
            double value = fallback;
            if (!lua_isnil(L, -1)) {
                if (lua_type(L, -1) != LUA_TNUMBER) luaL_error(L, "reskate.hud.score_line: %s is a number", name);
                value = lua_tonumber(L, -1);
                if (!(value >= low && value <= high)) luaL_error(L, "reskate.hud.score_line: %s is %s", name, range);
            }
            lua_pop(L, 1);
            return value;
        };
        line.points = std::floor(number("points", 0, 0, score_line::most_points, "0 to 999999999"));
        line.line = std::floor(number("line", 0, 0, score_line::most_points, "0 to 999999999"));
        line.multiplier = static_cast<float>(number("multiplier", 1, score_line::least_multiplier, score_line::most_multiplier, "1 to 99"));
        line.timer = static_cast<float>(number("timer", 1, 0, 1, "0 to 1"));
        lua_getfield(L, 1, "closed");
        if (!lua_isnil(L, -1) && !lua_isboolean(L, -1)) luaL_error(L, "reskate.hud.score_line: closed is true or false");
        line.closed = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        return result(L, game_of(plugin).score_line(plugin.id(), line));
    }
    // time.slow(speed): the game at `speed` (0.05 to 1; 1 or nil gives it back); single player only.
    static int slow(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "game.speed", "reskate.time.slow");
        const double speed = luaL_optnumber(L, 1, 1.0);
        if (!(speed >= 0.05 && speed <= 1)) luaL_argerror(L, 1, "a game speed is 0.05 to 1");
        return result(L, game_of(plugin).game_speed(plugin.id(), static_cast<float>(speed)));
    }
    static int speed(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "game.speed", "reskate.time.speed");
        lua_pushnumber(L, game_of(plugin).game_speed_now());
        return 1;
    }
    // ---- world.objects -----------------------------------------------------------------------------
    static int catalog(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.objects", "reskate.objects.catalog");
        const auto items = game_of(plugin).object_catalog();
        lua_createtable(L, static_cast<int>(items.size()), 0);
        for (std::size_t i = 0; i < items.size(); ++i) {
            lua_createtable(L, 0, 3);
            lua_pushlstring(L, items[i].key.data(), items[i].key.size());
            lua_setfield(L, -2, "key");
            lua_pushlstring(L, items[i].title.data(), items[i].title.size());
            lua_setfield(L, -2, "title");
            lua_pushlstring(L, items[i].category.data(), items[i].category.size());
            lua_setfield(L, -2, "category");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int objects(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.objects", "reskate.objects.list");
        const auto list = game_of(plugin).objects();
        lua_createtable(L, static_cast<int>(list.size()), 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            const auto& o = list[i];
            lua_createtable(L, 0, 5);
            const auto id = std::to_string(o.id);
            lua_pushlstring(L, id.data(), id.size());
            lua_setfield(L, -2, "id");
            lua_pushlstring(L, o.item.data(), o.item.size());
            lua_setfield(L, -2, "item");
            push_position(L, o.position);
            lua_setfield(L, -2, "position");
            // The heading the pose turns to, as the skater's: about world up.
            const float heading = std::atan2(2 * (o.rotation[3] * o.rotation[1] + o.rotation[0] * o.rotation[2]),
                                             1 - 2 * (o.rotation[1] * o.rotation[1] + o.rotation[0] * o.rotation[0]));
            lua_pushnumber(L, heading);
            lua_setfield(L, -2, "heading");
            lua_pushnumber(L, o.scale);
            lua_setfield(L, -2, "scale");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static GameObject pose(lua_State* L, int at, int heading_index, int scale_index) {
        GameObject object;
        object.position = position_of(L, at, "the object's position");
        const double heading = luaL_optnumber(L, heading_index, 0);
        if (!std::isfinite(heading)) luaL_argerror(L, heading_index, "a heading is a finite number of radians");
        object.rotation = {0, static_cast<float>(std::sin(heading / 2)), 0, static_cast<float>(std::cos(heading / 2))};
        if (scale_index) {
            const double scale = luaL_optnumber(L, scale_index, 1);
            if (!(scale >= 0.1 && scale <= 10)) luaL_argerror(L, scale_index, "a scale is 0.1 to 10");
            object.scale = static_cast<float>(scale);
        }
        return object;
    }
    static int edit(lua_State* L, const char* operation, GameObject object) {
        auto& plugin = plugin_of(L);
        if (!within(plugin.services_.now_ms(), plugin.edit_second_, plugin.edits_, 4)) return result(L, "more than 4 edits in a second");
        return result(L, game_of(plugin).edit_object(operation, object));
    }
    // ---- world.entities ----------------------------------------------------------------------------
    // set(id, blueprint, transform, hidden?): the plugin's object `id` (1 to 2^31) is an entity of the
    // world object blueprint at the transform, made, moved or taken away by the game a few a frame.
    // A transform is {position = vector, right = vector, up = vector, forward = vector} (axes carry
    // their scale), {position, yaw, pitch, roll (degrees), scale (number or vector)}, or
    // {matrix = {16 numbers}} (rows right, up, forward, position).
    static std::uint32_t entity_id(lua_State* L, int index) {
        const double id = luaL_checknumber(L, index);
        if (!(id >= 1 && id <= 2147483647.0) || id != std::floor(id)) luaL_argerror(L, index, "an object's id is a whole number from 1");
        return static_cast<std::uint32_t>(id);
    }
    static std::array<float, 3> axis_of(lua_State* L, int table, const char* field) {
        lua_getfield(L, table, field);
        const float* v = luaL_checkvector(L, -1);
        std::array<float, 3> result{v[0], v[1], v[2]};
        lua_pop(L, 1);
        return result;
    }
    static std::array<float, 16> transform_of(lua_State* L, int table) {
        luaL_checktype(L, table, LUA_TTABLE);
        std::array<float, 16> m{};
        lua_getfield(L, table, "matrix");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            if (lua_objlen(L, -1) != 16) luaL_error(L, "a matrix is 16 numbers");
            for (int i = 0; i < 16; ++i) {
                lua_rawgeti(L, -1, i + 1);
                m[i] = static_cast<float>(luaL_checknumber(L, -1));
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            return m;
        }
        lua_pop(L, 1);
        lua_getfield(L, table, "position");
        const auto at = position_of(L, -1, "an object's position");
        lua_pop(L, 1);
        lua_getfield(L, table, "right");
        const bool axes = !lua_isnil(L, -1);
        lua_pop(L, 1);
        std::array<float, 3> right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, 1};
        if (axes) {
            right = axis_of(L, table, "right");
            up = axis_of(L, table, "up");
            forward = axis_of(L, table, "forward");
        } else {
            const auto degrees = [&](const char* field) {
                lua_getfield(L, table, field);
                const double value = luaL_optnumber(L, -1, 0);
                lua_pop(L, 1);
                if (!std::isfinite(value)) luaL_error(L, "%s is a finite number of degrees", field);
                return value * 3.14159265358979323846 / 180;
            };
            const double yaw = degrees("yaw"), pitch = degrees("pitch"), roll = degrees("roll");
            // Yaw about up (forward = sin, 0, cos at zero pitch), then pitch about right, then roll
            // about forward, as the game lays out a world object's axes.
            const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll), sr = std::sin(roll);
            const std::array<double, 3> f{sy * cp, sp, cy * cp}, r0{cy, 0, -sy};
            const std::array<double, 3> u0{f[1] * r0[2] - f[2] * r0[1], f[2] * r0[0] - f[0] * r0[2], f[0] * r0[1] - f[1] * r0[0]};
            for (int i = 0; i < 3; ++i) {
                right[i] = static_cast<float>(r0[i] * cr + u0[i] * sr);
                up[i] = static_cast<float>(u0[i] * cr - r0[i] * sr);
                forward[i] = static_cast<float>(f[i]);
            }
            lua_getfield(L, table, "scale");
            std::array<float, 3> scale{1, 1, 1};
            if (lua_isnumber(L, -1)) scale.fill(static_cast<float>(lua_tonumber(L, -1)));
            else if (lua_isvector(L, -1)) {
                const float* v = lua_tovector(L, -1);
                scale = {v[0], v[1], v[2]};
            } else if (!lua_isnil(L, -1)) luaL_error(L, "a scale is a number or a vector");
            lua_pop(L, 1);
            for (int i = 0; i < 3; ++i) right[i] *= scale[0], up[i] *= scale[1], forward[i] *= scale[2];
        }
        for (int i = 0; i < 3; ++i) m[i] = right[i], m[4 + i] = up[i], m[8 + i] = forward[i], m[12 + i] = at[i];
        m[15] = 1;
        return m;
    }
    static int entities_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.set");
        const auto id = entity_id(L, 1);
        const auto asset = checked_text(L, 2, 200, "a blueprint's name");
        const auto matrix = transform_of(L, 3);
        // entities.set(id, blueprint, transform, hidden?, attach?, options?).
        // attach = {player = id?, joint = number or name, upright = bool?, turn = bool?, ground = metres?, lead = 0 to 1?}: kept on that
        // skater's joint, the transform in the joint's frame (upright: level, turned only by the joint's
        // heading; turn = false: the joint's position only, the transform's rotation in the world).
        std::optional<Game::EntityAttach> attach;
        if (!lua_isnoneornil(L, 5)) {
            luaL_checktype(L, 5, LUA_TTABLE);
            attach.emplace();
            lua_getfield(L, 5, "player");
            if (!lua_isnil(L, -1)) attach->player = player_id(L, lua_gettop(L), "not a player");
            lua_pop(L, 1);
            lua_getfield(L, 5, "joint");
            attach->joint = joint_of(L, lua_gettop(L));
            lua_pop(L, 1);
            lua_getfield(L, 5, "upright");
            attach->upright = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            lua_getfield(L, 5, "turn");
            attach->turn = lua_isnil(L, -1) || lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            // ground = metres (or true: 2 m) below the joint to stand the object on the floor in.
            lua_getfield(L, 5, "ground");
            if (lua_isboolean(L, -1)) attach->ground = lua_toboolean(L, -1) ? 2.0f : 0.0f;
            else if (!lua_isnil(L, -1)) {
                const double reach = luaL_checknumber(L, -1);
                if (!(reach >= 0 && reach <= 50)) luaL_error(L, "an object finds the ground at most 50 m below its joint");
                attach->ground = static_cast<float>(reach);
            }
            lua_pop(L, 1);
            // lead = 0 to 1: your skater's joint, led on by that much of its last motion against you (a hand moving
            // fast in an emote is not trailed by a frame).
            lua_getfield(L, 5, "lead");
            if (!lua_isnil(L, -1)) {
                const double lead = luaL_checknumber(L, -1);
                if (!(lead >= 0 && lead <= 1)) luaL_error(L, "an attached object's lead is 0 to 1");
                attach->lead = static_cast<float>(lead);
            }
            lua_pop(L, 1);
        }
        // options = {solid = false}: skaters go through the object.
        bool solid = true;
        if (!lua_isnoneornil(L, 6)) {
            luaL_checktype(L, 6, LUA_TTABLE);
            lua_getfield(L, 6, "solid");
            solid = lua_isnil(L, -1) || lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).entity_set(plugin.id(), id, asset, matrix, lua_toboolean(L, 4) != 0, attach, solid));
    }
    // skater.copy({position = vector, board = bool?}) or skater.copy(nil): a copy of the local skater,
    // as it is posed and dressed now, drawn with its root there. skater.copy_shown().
    static int skater_copy(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.copy", "reskate.skater.copy");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).skater_copy(plugin.id(), std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::SkaterCopyPlace place;
        lua_getfield(L, 1, "position");
        place.position = position_of(L, -1, "a copy's position");
        lua_pop(L, 1);
        lua_getfield(L, 1, "board");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
            place.board = lua_toboolean(L, -1) != 0;
        }
        lua_pop(L, 1);
        return result(L, game_of(plugin).skater_copy(plugin.id(), place));
    }
    static int skater_copy_shown(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.copy", "reskate.skater.copy_shown");
        lua_pushboolean(L, game_of(plugin).skater_copy_shown());
        return 1;
    }
    // entities.piece(id, prefab, transform): one of the game's own set pieces (a light rig, a menu's
    // backdrop) at a transform; false and why. piece_remove(id). piece_ready(id): in the world now.
    static int entities_piece(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.sets", "reskate.entities.piece");
        const auto id = entity_id(L, 1);
        const auto prefab = checked_text(L, 2, 200, "a prefab's name");
        const auto matrix = transform_of(L, 3);
        return result(L, game_of(plugin).piece_set(plugin.id(), id, prefab, matrix));
    }
    static int entities_piece_remove(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.sets", "reskate.entities.piece_remove");
        game_of(plugin).piece_remove(plugin.id(), entity_id(L, 1));
        return 0;
    }
    static int entities_piece_ready(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.sets", "reskate.entities.piece_ready");
        lua_pushboolean(L, game_of(plugin).piece_ready(plugin.id(), entity_id(L, 1)));
        return 1;
    }
    static int entities_remove(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.remove");
        game_of(plugin).entity_remove(plugin.id(), entity_id(L, 1));
        return 0;
    }
    // set_parameter(id, key, value): one of the object's own shader parameters, a colour {r, g, b} or a
    // number, by its 16 hex digit key (the 64-bit key a material lists it by); nil lets the key go. Only
    // this object draws with it, over its blueprint's materials. The keys it holds are fixed when its
    // first values reach it: give every key at once (one added or let go later has it made again). New values
    // for the same keys keep the object as it is, so they may change every tick. At most 16 keys an object and 64
    // calls a tick. True, or false and why.
    static int entities_set_parameter(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.set_parameter");
        const auto id = entity_id(L, 1);
        std::size_t length{};
        const char* text = luaL_checklstring(L, 2, &length);
        std::uint64_t key{};
        const auto [end, error] = std::from_chars(text, text + length, key, 16);
        if (length != 16 || error != std::errc{} || end != text + length) luaL_argerror(L, 2, "a key is 16 hex digits");
        std::optional<std::array<float, 3>> value;
        bool colour{};
        if (lua_type(L, 3) == LUA_TTABLE) {
            colour = true;
            value.emplace();
            const char* channels[] = {"r", "g", "b"};
            for (std::size_t c = 0; c < 3; ++c) {
                lua_getfield(L, 3, channels[c]);
                if (!lua_isnumber(L, -1)) luaL_argerror(L, 3, "a colour is {r, g, b}");
                (*value)[c] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        } else if (!lua_isnoneornil(L, 3)) {
            value = std::array<float, 3>{static_cast<float>(luaL_checknumber(L, 3)), 0.f, 0.f};
        }
        if (value && !std::all_of(value->begin(), value->end(), [](float v) { return std::abs(v) <= 1e6f; }))
            luaL_argerror(L, 3, "a parameter's value is finite, -1e6 to 1e6");
        if (++plugin.parameter_sets_ > plugin.limits_.parameter_sets_per_tick) return result(L, std::format("asked more than {} times in one tick", plugin.limits_.parameter_sets_per_tick));
        return result(L, game_of(plugin).entity_set_parameter(plugin.id(), id, key, value, colour));
    }
    static int entities_clear(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.clear");
        game_of(plugin).entity_clear(plugin.id());
        return 0;
    }
    static int entities_status(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.status");
        const auto status = game_of(plugin).entity_status(plugin.id(), entity_id(L, 1));
        if (status <= 0 || status > static_cast<int>(std::size(entity_statuses))) lua_pushnil(L);
        else lua_pushlstring(L, entity_statuses[status - 1].data(), entity_statuses[status - 1].size());
        return 1;
    }
    // entities.placed(id): where the object was last put in the world, as it is drawn, in entities.set's form
    // ({position, right, up, forward}, the axes scaled); nil while it is not made or is hidden. For an attached
    // object, where its joint carried it: a shader can find it on screen. Plugins tick before the objects are moved:
    // read in a tick, it is where the last tick put it.
    static int entities_placed(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.placed");
        const auto m = game_of(plugin).entity_placed(plugin.id(), entity_id(L, 1));
        if (!m) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        const auto row = [&](const char* name, int at) {
            lua_pushvector(L, (*m)[at * 4], (*m)[at * 4 + 1], (*m)[at * 4 + 2]);
            lua_setfield(L, -2, name);
        };
        row("right", 0);
        row("up", 1);
        row("forward", 2);
        row("position", 3);
        return 1;
    }
    static int entities_ready(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.ready");
        lua_pushboolean(L, game_of(plugin).entities_ready(plugin.id()));
        return 1;
    }
    // entities.blueprints(prefix?, meshes_only?): the world object blueprints loaded now, sorted;
    // with meshes_only, only those with a loaded mesh (the ones that show).
    static int entities_blueprints(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.blueprints");
        const std::string prefix = lua_isnoneornil(L, 1) ? std::string{} : checked_text(L, 1, 200, "a blueprint name's start");
        push_texts(L, game_of(plugin).entity_blueprints(prefix, lua_toboolean(L, 2) != 0));
        return 1;
    }
    // entities.bounds(blueprint): its mesh box in its own frame, min and max, or nil.
    static int entities_bounds(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.entities", "reskate.entities.bounds");
        const auto box = game_of(plugin).entity_bounds(checked_text(L, 1, 200, "a blueprint's name"));
        if (!box) {
            lua_pushnil(L);
            return 1;
        }
        push_position(L, (*box)[0]);
        push_position(L, (*box)[1]);
        return 2;
    }
    // world.probe(from, to): {status = "unavailable"|"clear"|"hit"}; only a hit has position and
    // fraction. A clear result qualifies this ray, not streaming for a region. No native identity,
    // surface normal or velocity is supplied. Each call is one of the tick's raycasts, like
    // world.raycast and world.pick, and its native casts also count against the VM's native cast
    // budget, which only world.probe and world.physics.probe_batch spend. world.trace(from, to): the same, and a hit has
    // normal_available (and normal, a unit vector, when true), and moving when it could be read: true on something that
    // moves (a dynamic or keyframed physics body: a car, a prop), false on the still level.
    static int world_query(lua_State* L, bool contact) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.raycast", contact ? "reskate.world.trace" : "reskate.world.probe");
        if (lua_gettop(L) != 2) luaL_error(L, "world.%s takes only the ray's start and end", contact ? "trace" : "probe");
        const auto from = position_of(L, 1, "the ray's start");
        const auto to = position_of(L, 2, "the ray's end");
        const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
        const float distance_squared = dx * dx + dy * dy + dz * dz;
        if (std::sqrt(distance_squared) > plugin.limits_.raycast_metres)
            luaL_error(L, "a ray is at most %d m long", static_cast<int>(plugin.limits_.raycast_metres));
        if (++plugin.raycasts_ > plugin.limits_.raycasts_per_tick)
            luaL_error(L, "more than %d raycasts in one tick", plugin.limits_.raycasts_per_tick);
        // The counted native ray refuses segments below this squared length. Do not call it for
        // one, or label a nonexistent direction clear; the request still counts as a raycast.
        const auto allowed = std::min(plugin.native_casts_.remaining(), body_query::casts_per_ray);
        const auto counted = distance_squared < 1e-10f || !allowed ? Game::CountedProbe{} :
            contact ? game_of(plugin).world_trace_bounded(from, to, allowed) : game_of(plugin).world_probe_bounded(from, to, allowed);
        const bool accounted = plugin.native_casts_.consume(counted.native_casts, allowed);
        const auto& probe = counted.probe;
        const bool ran = accounted && counted.native_casts && probe.available;
        // A hit is reported only where it lies on this segment at its fraction.
        const bool hit = ran && probe.hit &&
                         body_query::consistent({from, to}, {body_query::Status::hit, probe.position, probe.fraction});
        const char* status = !ran || (probe.hit && !hit) ? "unavailable" : hit ? "hit" : "clear";
        lua_createtable(L, 0, hit ? 3 : 1);
        lua_pushstring(L, status);
        lua_setfield(L, -2, "status");
        if (hit) {
            push_position(L, probe.position);
            lua_setfield(L, -2, "position");
            lua_pushnumber(L, probe.fraction);
            lua_setfield(L, -2, "fraction");
            if (contact) {
                const auto& n = probe.normal;
                const float size = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
                const bool normal = probe.normal_available && std::isfinite(size) && std::abs(size - 1.0f) < 0.001f;
                lua_pushboolean(L, normal);
                lua_setfield(L, -2, "normal_available");
                if (normal) {
                    push_position(L, n);
                    lua_setfield(L, -2, "normal");
                }
                // (Only when it could be read of the hit: a dynamic or keyframed body, or the still level.)
                if (probe.moving_known) {
                    lua_pushboolean(L, probe.moving);
                    lua_setfield(L, -2, "moving");
                }
            }
        }
        return 1;
    }
    static int world_probe(lua_State* L) { return world_query(L, false); }
    static int world_trace(lua_State* L) { return world_query(L, true); }
    // world.pick(from, to): where the ray meets the world, and the object it meets: {position,
    // object = {blueprint?, position, heading, transform = {matrix}}?}, or nil when it is clear.
    // world.map(): what the game's own map of the loaded level covers, {centre, size} in metres (its
    // right is +x, its top -z; y is 0), or nil where the level has none or it is still being read.
    // The draw handler's d:game_map draws a part of it.
    static int world_map(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "overlay", "reskate.world.map");
        const auto area = game_of(plugin).map_area();
        if (!area) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 2);
        push_position(L, area->centre);
        lua_setfield(L, -2, "centre");
        push_position(L, area->size);
        lua_setfield(L, -2, "size");
        return 1;
    }
    static int world_pick(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.raycast", "reskate.world.pick");
        const auto from = position_of(L, 1, "the ray's start");
        const auto to = position_of(L, 2, "the ray's end");
        const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > plugin.limits_.raycast_metres)
            luaL_error(L, "a ray is at most %d m long", static_cast<int>(plugin.limits_.raycast_metres));
        if (++plugin.raycasts_ > plugin.limits_.raycasts_per_tick)
            luaL_error(L, "more than %d raycasts in one tick", plugin.limits_.raycasts_per_tick);
        const auto pick = game_of(plugin).world_pick(from, to);
        if (!pick) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 2);
        push_position(L, pick->at);
        lua_setfield(L, -2, "position");
        if (pick->object) {
            lua_createtable(L, 0, 4);
            if (!pick->blueprint.empty()) {
                lua_pushlstring(L, pick->blueprint.data(), pick->blueprint.size());
                lua_setfield(L, -2, "blueprint");
            }
            if (const auto& m = pick->matrix) {
                push_position(L, Vec3{(*m)[12], (*m)[13], (*m)[14]});
                lua_setfield(L, -2, "position");
                lua_pushnumber(L, std::atan2((*m)[8], (*m)[10])); // the forward row's heading, as the skater's
                lua_setfield(L, -2, "heading");
                lua_createtable(L, 0, 1);
                lua_createtable(L, 16, 0);
                for (int i = 0; i < 16; ++i) {
                    lua_pushnumber(L, (*m)[i]);
                    lua_rawseti(L, -2, i + 1);
                }
                lua_setfield(L, -2, "matrix");
                lua_setfield(L, -2, "transform");
            }
            lua_setfield(L, -2, "object");
        }
        return 1;
    }
    static int place(lua_State* L) {
        need(L, plugin_of(L), "world.objects", "reskate.objects.place");
        auto object = pose(L, 2, 3, 4);
        object.item = checked_text(L, 1, 200, "an item's key");
        return edit(L, "place", object);
    }
    // move(id, position, heading?, scale?): what is not given stays as the object has it.
    static int move(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.objects", "reskate.objects.move");
        auto object = pose(L, 2, 3, 4);
        object.id = object_id(L, 1);
        if (lua_isnoneornil(L, 3) || lua_isnoneornil(L, 4))
            for (const auto& existing : game_of(plugin).objects())
                if (existing.id == object.id) {
                    if (lua_isnoneornil(L, 3)) object.rotation = existing.rotation;
                    if (lua_isnoneornil(L, 4)) object.scale = existing.scale;
                    break;
                }
        return edit(L, "move", object);
    }
    static int remove(lua_State* L) {
        need(L, plugin_of(L), "world.objects", "reskate.objects.remove");
        GameObject object;
        object.id = object_id(L, 1);
        return edit(L, "delete", object);
    }
    // ---- world.environment -----------------------------------------------------------------------
    static int environment(lua_State* L, const char* kind, const std::string& key, const std::string& value) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world's environment");
        if (!within(plugin.services_.now_ms(), plugin.environment_second_, plugin.environments_, 4))
            return result(L, "more than 4 changes in a second");
        return result(L, game_of(plugin).set_environment(kind, key, value));
    }
    static int set_time(lua_State* L) { return environment(L, "tod", checked_text(L, 1, 20, "a time of day"), {}); }
    // time(): the time of day forced on the map now ("morning" ... "weathernight"), "default" for the
    // level's own, or nil with no map.
    static int time_now(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world.time");
        const auto now = game_of(plugin).time_of_day_now();
        if (now.empty()) lua_pushnil(L);
        else lua_pushlstring(L, now.data(), now.size());
        return 1;
    }
    static int set_control(lua_State* L) {
        const auto key = checked_text(L, 1, 30, "a world control");
        const double value = luaL_checknumber(L, 2);
        if (!std::isfinite(value)) luaL_argerror(L, 2, "a finite number");
        return environment(L, "control", key, std::to_string(value));
    }
    static int set_park(lua_State* L) { return environment(L, "park", checked_text(L, 1, 30, "a lot"), checked_text(L, 2, 40, "a layout")); }
    // controls(): {fog = n, fog_distance = n, sky_brightness = n, clouds = n, wind_strength = n,
    // wind_direction = n, traffic = n, pedestrians = n} as the player's profile holds them (-1: the
    // level's own), or nil without a profile; what set_control changes, so it can be put back.
    static int controls(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world.controls");
        const auto now = game_of(plugin).world_controls();
        if (now.empty()) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, static_cast<int>(now.size()));
        for (const auto& [key, value] : now) {
            lua_pushnumber(L, value);
            lua_setfield(L, -2, key.c_str());
        }
        return 1;
    }
    // controls_text(): the world controls the player has set in ReSkate's menu (fog, sky, wind and the
    // detailed atmosphere values) as text, one "key=value" a line; empty when none is set.
    static int controls_text(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world.controls_text");
        const auto text = game_of(plugin).world_controls_text();
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }
    // set_atmosphere({["Fog.Enable"] = 1, ["Fog.FogColor"] = "0,1450,2500", ...}): atmosphere values (as
    // controls_text names them) set together, each a number, "a,b,c" lanes, or "default" for the level's
    // own; saved in the player's profile as the menu's are. At most 64, one change of the four a second.
    static int set_atmosphere(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world.set_atmosphere");
        luaL_checktype(L, 1, LUA_TTABLE);
        std::vector<std::pair<std::string, std::string>> values;
        lua_pushnil(L);
        while (lua_next(L, 1)) {
            if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "an atmosphere value's key is its name");
            std::size_t key_length{}, value_length{};
            const char* key = lua_tolstring(L, -2, &key_length);
            if (lua_type(L, -1) != LUA_TSTRING && lua_type(L, -1) != LUA_TNUMBER) luaL_error(L, "an atmosphere value is a number or text");
            const char* value = lua_tolstring(L, -1, &value_length); // a number becomes its text here
            if (key_length > 60 || value_length > 120 || values.size() >= 64) luaL_error(L, "at most 64 atmosphere values, each a short name and value");
            values.emplace_back(std::string(key, key_length), std::string(value, value_length));
            lua_pop(L, 1);
        }
        if (!within(plugin.services_.now_ms(), plugin.environment_second_, plugin.environments_, 4)) return result(L, "more than 4 changes in a second");
        return result(L, game_of(plugin).set_atmosphere(values));
    }
    // sun({direction = vector, intensity = n, color = {r, g, b}}): the sun as the game draws it, its light and its shadows,
    // held until replaced or let go of with nil; what is not given is the level's own. `direction` is toward the sun (any
    // length), `intensity` its brightness as sun_state gives the level's, `color` linear. Nothing is saved and the level is
    // not changed. One plugin's at a time. True, or false and why not: whether the game's sun was found is known a moment
    // after the first ask, so one that has to know asks again.
    static int sun(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world.sun");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).sun(plugin.id(), std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::SunChange change;
        lua_getfield(L, 1, "direction");
        if (!lua_isnil(L, -1)) {
            const float* v = lua_tovector(L, -1);
            const double length = v ? std::hypot(static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2])) : 0;
            if (!std::isfinite(length) || length < 1e-6) luaL_error(L, "a sun's direction is a vector toward it, not 0");
            change.direction = Vec3{static_cast<float>(v[0] / length), static_cast<float>(v[1] / length), static_cast<float>(v[2] / length)};
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "intensity");
        if (!lua_isnil(L, -1)) {
            const double value = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : -1;
            if (!(value >= 0 && value <= 1e6)) luaL_error(L, "a sun's intensity is a number from 0 to 1000000");
            change.intensity = static_cast<float>(value);
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "color");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int table = lua_gettop(L);
            change.color.emplace();
            for (int i = 0; i < 3; ++i) {
                lua_rawgeti(L, table, i + 1);
                const double value = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : -1;
                if (!(value >= 0 && value <= 1000)) luaL_error(L, "a sun's color is {r, g, b}, each from 0 to 1000");
                (*change.color)[static_cast<std::size_t>(i)] = static_cast<float>(value);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        return result(L, game_of(plugin).sun(plugin.id(), change));
    }
    // sun_state(): the level's own sun, {direction = vector, intensity = n, color = {r, g, b}}, whether or not a plugin has
    // another on; nil until it is known (some frames after the first time it or `sun` is called, with a level in play).
    static int sun_state(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.environment", "reskate.world.sun_state");
        const auto now = game_of(plugin).sun_state();
        if (!now) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 3);
        lua_pushvector(L, now->direction[0], now->direction[1], now->direction[2]);
        lua_setfield(L, -2, "direction");
        lua_pushnumber(L, now->intensity);
        lua_setfield(L, -2, "intensity");
        lua_createtable(L, 3, 0);
        for (int i = 0; i < 3; ++i) {
            lua_pushnumber(L, now->color[static_cast<std::size_t>(i)]);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "color");
        return 1;
    }
    // ---- travel ------------------------------------------------------------------------------------
    static int locations(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "travel", "reskate.travel.locations");
        const auto list = game_of(plugin).destinations();
        lua_createtable(L, static_cast<int>(list.size()), 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            lua_createtable(L, 0, 3);
            lua_pushlstring(L, list[i].id.data(), list[i].id.size());
            lua_setfield(L, -2, "id");
            lua_pushlstring(L, list[i].name.data(), list[i].name.size());
            lua_setfield(L, -2, "name");
            lua_pushlstring(L, list[i].map.data(), list[i].map.size());
            lua_setfield(L, -2, "map");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int levels(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "travel", "reskate.travel.levels");
        const auto list = game_of(plugin).levels();
        lua_createtable(L, static_cast<int>(list.size()), 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            lua_createtable(L, 0, 3);
            lua_pushlstring(L, list[i].asset.data(), list[i].asset.size());
            lua_setfield(L, -2, "asset");
            lua_pushlstring(L, list[i].name.data(), list[i].name.size());
            lua_setfield(L, -2, "name");
            lua_pushboolean(L, list[i].can_load);
            lua_setfield(L, -2, "can_load");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int travel(lua_State* L, const char* kind) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "travel", "reskate.travel");
        const auto target = checked_text(L, 1, 260, "a destination");
        const double now = plugin.services_.now_ms();
        if (now - plugin.travel_at_ < 5000) return result(L, "one trip every 5 s");
        plugin.travel_at_ = now;
        return result(L, game_of(plugin).travel(kind, target));
    }
    static int go(lua_State* L) { return travel(L, "location"); }
    static int load(lua_State* L) { return travel(L, "level"); }
    // ---- world.ai -----------------------------------------------------------------------------------
    static int ai_spawn(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.ai", "reskate.ai.spawn");
        const auto count = static_cast<int>(luaL_optinteger(L, 1, 1));
        if (count < 1 || count > 8) luaL_argerror(L, 1, "1 to 8 at a time");
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).ai("spawn", count));
    }
    static int ai_clear(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.ai", "reskate.ai.clear");
        return result(L, game_of(plugin).ai("clear", 0));
    }
    static int ai_count(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.ai", "reskate.ai.count");
        lua_pushinteger(L, game_of(plugin).ai_count());
        return 1;
    }
    // ---- session.skaters / session.nametags / voice.control -----------------------------------------
    static int skaters(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.skaters");
        const auto list = game_of(plugin).peer_skaters();
        lua_createtable(L, static_cast<int>(list.size()), 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            lua_createtable(L, 0, 4);
            const auto id = std::to_string(list[i].id);
            lua_pushlstring(L, id.data(), id.size());
            lua_setfield(L, -2, "id");
            push_position(L, list[i].position);
            lua_setfield(L, -2, "position");
            lua_pushnumber(L, list[i].heading);
            lua_setfield(L, -2, "heading");
            lua_pushnumber(L, list[i].age_ms);
            lua_setfield(L, -2, "age_ms");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int tag(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.nametags", "reskate.session.tag");
        const auto player = player_id(L, 1, "not a player");
        std::string text = lua_isnoneornil(L, 2) ? std::string{} : checked_text(L, 2, 16, "a nametag's tag");
        for (const char c : text)
            if (c < 0x20 || c > 0x7e) luaL_error(L, "a nametag's tag is printable text");
        game_of(plugin).set_nametag(plugin.id(), player, std::move(text), colour_at(L, 3, 0xffffffff));
        return 0;
    }
    // session.nametags(shown): false holds the names over the other players off (until true, or the
    // plugin stops); chat bubbles still show.
    static int nametags(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.nametags", "reskate.session.nametags");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        game_of(plugin).hide_nametags(plugin.id(), !lua_toboolean(L, 1));
        return 0;
    }
    // 0xRRGGBBAA from Lua, as the overlay draws it (IM_COL32: 0xAABBGGRR).
    static std::uint32_t colour_at(lua_State* L, int index, std::uint32_t fallback) {
        if (lua_isnoneornil(L, index)) return fallback;
        const double value = luaL_checknumber(L, index);
        if (!(value >= 0 && value <= 4294967295.0) || value != std::floor(value)) luaL_argerror(L, index, "a colour number is 0xRRGGBBAA");
        const auto rgba = static_cast<std::uint32_t>(value);
        return (rgba >> 24) | ((rgba >> 16) & 0xff) << 8 | ((rgba >> 8) & 0xff) << 16 | (rgba & 0xff) << 24;
    }
    static int voice_volume(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "voice.control", "reskate.voice.set_volume");
        const auto player = player_id(L, 1, "not a player");
        const double volume = luaL_checknumber(L, 2);
        if (!(volume >= 0 && volume <= 10)) luaL_argerror(L, 2, "a volume is 0 (muted) to 10");
        if (!within(plugin.services_.now_ms(), plugin.voice_second_, plugin.voices_, 10)) return result(L, "more than 10 changes in a second");
        return result(L, game_of(plugin).voice_volume(player, static_cast<float>(volume)));
    }
    // ---- chat.send ------------------------------------------------------------------------------------
    static int chat_send(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "chat.send", "reskate.chat.send");
        const auto text = checked_text(L, 1, 200, "a chat line");
        if (text.empty() || text.front() == '/') luaL_argerror(L, 1, "a chat line, not empty and not a / command");
        const double now = plugin.services_.now_ms();
        if (now - plugin.chat_at_ < 3000) return result(L, "one line every 3 s");
        plugin.chat_at_ = now;
        return result(L, game_of(plugin).send_chat(text));
    }
    // A line only this player sees, under the plugin's name: no / commands, 5 a second.
    static int chat_local(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "chat.local", "reskate.chat.notice");
        const auto text = checked_text(L, 1, 200, "a chat line");
        if (text.empty()) luaL_argerror(L, 1, "a chat line, not empty");
        for (const unsigned char c : text)
            if (c < 0x20) luaL_argerror(L, 1, "a chat line is one line of text");
        const auto colour = colour_at(L, 2, 0);
        if (!within(plugin.services_.now_ms(), plugin.local_chat_second_, plugin.local_chats_, 5)) return result(L, "more than 5 lines in a second");
        return result(L, game_of(plugin).local_chat(plugin.id(), text, colour));
    }
    // ---- chat.commands --------------------------------------------------------------------------------
    // command(name, help, function, args): "/name ..." typed in chat runs function(text, words) on this
    // PC and is never sent. The chat's own commands and a dedicated server's stay theirs.
    static int chat_command(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "chat.commands", "reskate.chat.command");
        if (plugin.services_.authority()) luaL_error(L, "reskate.chat.command is for a player's game: a server copy hears /commands in the chat event");
        const auto name = checked_text(L, 1, 24, "a chat command's name");
        bool valid = name.size() >= 2 && name.front() >= 'a' && name.front() <= 'z';
        for (const char c : name) valid = valid && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-');
        if (!valid) luaL_error(L, "\"%s\" is not a chat command name: one lowercase word of 2 to 24 a-z, 0-9, _ and -, starting with a letter", name.c_str());
        const auto help = checked_text(L, 2, 120, "a chat command's help");
        luaL_checktype(L, 3, LUA_TFUNCTION);
        const auto args = lua_isnoneornil(L, 4) ? std::string{} : checked_text(L, 4, 60, "a chat command's arguments");
        for (const unsigned char c : help + args)
            if (c < 0x20) luaL_error(L, "a chat command's help and arguments are one line of text");
        if (plugin.chat_commands_.contains(name)) luaL_error(L, "the chat command \"/%s\" is registered already", name.c_str());
        if (plugin.chat_commands_.size() >= plugin.limits_.chat_commands)
            luaL_error(L, "more than %d chat commands", static_cast<int>(plugin.limits_.chat_commands));
        if (const auto refusal = plugin.services_.claim_chat_command(plugin.id(), name); !refusal.empty()) luaL_error(L, "%s", refusal.c_str());
        lua_pushvalue(L, 3);
        plugin.chat_commands_[name] = {args, help, lua_ref(L, -1)};
        lua_pop(L, 1);
        return 0;
    }
    // ---- skater.animation -----------------------------------------------------------------------------
    static std::size_t pose_bytes(const anim_studio::Clip& clip) { return clip.times.size() * clip.joints * 40 + clip.board.size() * 40; }
    // A clip by its path in the package (an Animation Studio clip file, FAS1 to FAS3), "data:<path>" in
    // the plugin's data folder (with files), or one the plugin made: "rec:<n>", "clip:<n>", "edit:<name>".
    static Game::ClipRef clip_at(lua_State* L, Plugin& plugin, int index) {
        const auto name = checked_text(L, index, 200, "a clip");
        if (const auto found = plugin.clips_.find(name); found != plugin.clips_.end()) return found->second;
        if (name.starts_with("rec:") || name.starts_with("clip:") || name.starts_with("edit:")) luaL_error(L, "there is no clip %s", name.c_str());
        const Plugin::Untimed untimed{plugin}; // reading and decoding it (Plugin::Untimed)
        std::string error, bytes;
        // The game's own: read out of its data, not a file.
        if (name.starts_with("game:")) {
            auto clip = game_of(plugin).game_clip(std::string_view(name).substr(5), error);
            if (!clip) luaL_error(L, "the clip %s cannot be read: %s", name.c_str(), error.c_str());
            if (pose_bytes(*clip) + plugin.clip_bytes_ > plugin.limits_.clip_bytes)
                luaL_error(L, "a plugin's clips hold at most %d MB of poses", static_cast<int>(plugin.limits_.clip_bytes >> 20));
            plugin.clip_bytes_ += pose_bytes(*clip);
            return plugin.clips_.emplace(name, std::move(clip)).first->second;
        }
        if (name.starts_with("data:")) {
            need(L, plugin, "files", "a data: clip");
            lua_pushlstring(L, name.data() + 5, name.size() - 5);
            const auto path = data_path(L, lua_gettop(L), false);
            lua_pop(L, 1);
            if (const auto why = game_of(plugin).files_read_bytes(plugin.id(), path, bytes, 64u << 20); !why.empty()) error = why;
        } else {
            bytes = read_package_file(package_file(L, plugin, name), 8u << 20, error);
        }
        if (bytes.empty()) luaL_error(L, "the clip %s cannot be read: %s", name.c_str(), error.empty() ? "it is empty" : error.c_str());
        // Its size as poses, from the header (magic, joints, frames), before anything is made of it.
        if (bytes.size() >= 12) {
            std::uint32_t joints{}, frames{};
            std::memcpy(&joints, bytes.data() + 4, 4);
            std::memcpy(&frames, bytes.data() + 8, 4);
            if (joints > anim_studio::skeleton_joints) luaL_error(L, "the clip %s has more joints than the skater", name.c_str());
            if (std::uint64_t{joints + 1} * frames * 40 + plugin.clip_bytes_ > plugin.limits_.clip_bytes)
                luaL_error(L, "a plugin's clips hold at most %d MB of poses", static_cast<int>(plugin.limits_.clip_bytes >> 20));
        }
        auto clip = decode_clip(bytes, plugin.limits_.clip_bytes, error);
        if (!clip) luaL_error(L, "the clip %s %s", name.c_str(), error.c_str());
        plugin.clip_bytes_ += pose_bytes(*clip);
        return plugin.clips_.emplace(name, std::move(clip)).first->second;
    }
    // A clip file's bytes made a clip, or empty and why ("is not one: ...", to follow "the clip
    // <name> "). Its size as poses, from the header (magic, joints, frames), is held to `most`
    // before anything is made of it. Any thread: a preload decodes on its own.
    static std::shared_ptr<const anim_studio::Clip> decode_clip(const std::string& bytes, std::size_t most, std::string& error) {
        if (bytes.size() >= 12) {
            std::uint32_t joints{}, frames{};
            std::memcpy(&joints, bytes.data() + 4, 4);
            std::memcpy(&frames, bytes.data() + 8, 4);
            if (joints > anim_studio::skeleton_joints) {
                error = "has more joints than the skater";
                return nullptr;
            }
            if (std::uint64_t{joints + 1} * frames * 40 > most) {
                error = std::format("holds more than {} MB of poses", most >> 20);
                return nullptr;
            }
        }
        std::shared_ptr<const anim_studio::Clip> clip;
        try {
            clip = std::make_shared<const anim_studio::Clip>(anim_studio::clip_from_bytes(
                std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())));
        } catch (const std::exception& e) {
            error = std::string("is not one: ") + e.what();
            return nullptr;
        }
        if (clip->empty()) {
            error = "has no frames";
            return nullptr;
        }
        return clip;
    }
    static Plugin& animating(lua_State* L, const char* what) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.animation", what);
        return plugin;
    }
    // play(clip, {speed, blend, loop, at, paused, floor}): the clip on the skater's body from now, in place
    // (with floor: on the floor where he stands, its board's lowest point on it).
    static int animation_play(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.play");
        auto clip = clip_at(L, plugin, 1);
        const float speed = static_cast<float>(number_option(L, 2, "speed", 1, 0.1f, 4)), blend = static_cast<float>(number_option(L, 2, "blend", 0.15f, 0, 2));
        const bool loop = flag_option(L, 2, "loop", false), paused = flag_option(L, 2, "paused", false), floor = flag_option(L, 2, "floor", false);
        const float at = static_cast<float>(number_option(L, 2, "at", 0, 0, clip->duration()));
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).play_clip(plugin.id(), std::move(clip), speed, blend, loop, at, paused, floor));
    }
    // game_clips(containing): the names of the game's own animations that contain it (all with none), at
    // most 40000 (2000 until 2.1.5: the game has about 16,000), each played as "game:<name>"; nil and why
    // while they are still read.
    static int animation_game_clips(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.game_clips");
        const auto containing = lua_isnoneornil(L, 1) ? std::string{} : checked_text(L, 1, 64, "a part of a name");
        std::string why;
        const auto names = game_of(plugin).game_clip_names(containing, 40000, why);
        if (!why.empty()) return failed(L, why);
        push_texts(L, names);
        return 1;
    }
    static int animation_stop(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.stop");
        game_of(plugin).stop_clip(plugin.id());
        return 0;
    }
    static int animation_playing(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.playing");
        lua_pushboolean(L, game_of(plugin).clip_playing(plugin.id()));
        return 1;
    }
    // replace(trick, clip or nil, {pop, speed}): the game's own trick plays as the clip.
    static int animation_replace(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.replace");
        auto trick = checked_text(L, 1, 48, "a trick's name");
        for (auto& c : trick) {
            c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ' ' || c == '-'))
                luaL_argerror(L, 1, "a trick's name is the game's (\"kickflip\", \"ollie\")");
        }
        auto clip = lua_isnoneornil(L, 2) ? Game::ClipRef{} : clip_at(L, plugin, 2);
        std::string pop;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "pop");
            if (!lua_isnil(L, -1)) pop = luaL_checkstring(L, -1);
            lua_pop(L, 1);
            if (!pop.empty() && !one_of(pops, pop)) luaL_argerror(L, 3, "a pop is \"low\", \"mid\" or \"high\"");
        }
        const float speed = static_cast<float>(number_option(L, 3, "speed", 1, 0.1f, 4));
        return result(L, game_of(plugin).replace_trick(plugin.id(), std::move(trick), std::move(pop), std::move(clip), speed));
    }
    // record(seconds): the skater's pose for so long (0.2 to 10 s), as a clip recorded() hands back.
    static int animation_record(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.record");
        const double seconds = luaL_checknumber(L, 1);
        if (!(seconds >= 0.2 && seconds <= 10)) luaL_argerror(L, 1, "a recording is 0.2 to 10 seconds");
        if (plugin.clip_bytes_ + 10u * 60 * 396 * 40 > plugin.limits_.clip_bytes)
            return result(L, "its clips hold too much already (each recording can be 10 s of poses)");
        return result(L, game_of(plugin).record_clip(plugin.id(), static_cast<float>(seconds)));
    }
    // The last recording, once it is done, as a clip's name ("rec:1"), or nil.
    static int animation_recorded(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.recorded");
        auto clip = game_of(plugin).take_recording(plugin.id());
        if (!clip) {
            lua_pushnil(L);
            return 1;
        }
        const auto name = "rec:" + std::to_string(++plugin.recordings_);
        plugin.clip_bytes_ += pose_bytes(*clip);
        plugin.clips_.emplace(name, std::move(clip));
        lua_pushlstring(L, name.data(), name.size());
        return 1;
    }
    // Lets a clip go (its memory with it); one still playing plays on.
    static int animation_forget(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.forget");
        const auto name = checked_text(L, 1, 200, "a clip");
        if (const auto found = plugin.clips_.find(name); found != plugin.clips_.end()) {
            plugin.clip_bytes_ -= std::min(plugin.clip_bytes_, pose_bytes(*found->second));
            plugin.clips_.erase(found);
        }
        return 0;
    }
    // seek(seconds), pause(on), time(): the plugin's playing clip moved, held or let run, and where it is.
    static int animation_seek(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.seek");
        const double t = luaL_checknumber(L, 1);
        if (!std::isfinite(t) || t < 0) luaL_argerror(L, 1, "seconds into the clip, 0 or more");
        game_of(plugin).seek_clip(plugin.id(), static_cast<float>(t));
        return 0;
    }
    static int animation_pause(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.pause");
        game_of(plugin).pause_clip(plugin.id(), lua_isnone(L, 1) || lua_toboolean(L, 1) != 0);
        return 0;
    }
    static int animation_time(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.time");
        if (const auto t = game_of(plugin).clip_time(plugin.id())) lua_pushnumber(L, *t);
        else lua_pushnil(L);
        return 1;
    }
    // A clip's joint, or "board" (the board's mount, relative to the skater's placement).
    static std::uint16_t clip_joint(lua_State* L, int index) {
        if (lua_type(L, index) == LUA_TSTRING && std::string_view(lua_tostring(L, index)) == "board") return anim_studio::board_joint;
        return joint_of(L, index);
    }
    static void push_marks(lua_State* L, float takeoff, float landing) {
        if (takeoff >= 0) {
            lua_pushnumber(L, takeoff);
            lua_setfield(L, -2, "takeoff");
        }
        if (landing >= 0) {
            lua_pushnumber(L, landing);
            lua_setfield(L, -2, "landing");
        }
    }
    // info(clip): {duration, frames, joints, board, takeoff, landing}.
    static int animation_info(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.info");
        const auto clip = clip_at(L, plugin, 1);
        lua_createtable(L, 0, 6);
        lua_pushnumber(L, clip->duration());
        lua_setfield(L, -2, "duration");
        lua_pushinteger(L, static_cast<int>(clip->times.size()));
        lua_setfield(L, -2, "frames");
        lua_pushinteger(L, static_cast<int>(clip->joints));
        lua_setfield(L, -2, "joints");
        lua_pushboolean(L, clip->board.size() == clip->times.size() && !clip->board.empty());
        lua_setfield(L, -2, "board");
        push_marks(L, clip->takeoff, clip->landing);
        if (const auto goofy = game_of(plugin).clip_goofy(clip)) {
            lua_pushstring(L, *goofy ? "goofy" : "regular");
            lua_setfield(L, -2, "stance");
        }
        return 1;
    }
    // mirror(clip): the clip for the other stance, as a new clip ("clip:<n>"); nil and why without one.
    static int animation_mirror(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.mirror");
        const auto source = clip_at(L, plugin, 1);
        std::string why;
        auto clip = game_of(plugin).mirror_clip(source, why);
        if (!clip) return failed(L, why);
        keep_clip(L, plugin, "clip:" + std::to_string(++plugin.recordings_), std::move(clip));
        return 1;
    }
    static void push_joint(lua_State* L, const anim_studio::Joint& joint) {
        lua_createtable(L, 0, 3);
        push_position(L, joint.position);
        lua_setfield(L, -2, "position");
        push_quaternion(L, joint.rotation);
        lua_setfield(L, -2, "rotation");
        lua_pushnumber(L, (joint.scale[0] + joint.scale[1] + joint.scale[2]) / 3);
        lua_setfield(L, -2, "scale");
    }
    // sample(clip, joint, seconds): the joint in its parent's frame at that time, {position, rotation, scale}.
    // sample(clip, {joint, ...}, seconds): {[joint] = {position, rotation, scale}, ...} from one sampling of the
    // clip, keyed by each joint as given; a joint the clip does not hold is left out.
    static int animation_sample(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.sample");
        const auto clip = clip_at(L, plugin, 1);
        const bool many = lua_istable(L, 2);
        std::vector<std::uint16_t> joints;
        if (many) {
            const int count = lua_objlen(L, 2);
            joints.reserve(count);
            for (int i = 1; i <= count; ++i) {
                lua_rawgeti(L, 2, i);
                joints.push_back(clip_joint(L, -1));
                lua_pop(L, 1);
            }
        } else {
            joints.push_back(clip_joint(L, 2));
        }
        const double t = luaL_checknumber(L, 3);
        if (!std::isfinite(t)) luaL_argerror(L, 3, "seconds into the clip");
        const auto at = static_cast<float>(t);
        thread_local std::vector<anim_studio::Joint> pose;
        bool sampled = false, board_sampled = false, has_board = false;
        anim_studio::Joint board;
        // The joint, sampling the clip (or its board) the first time one needs it; false when the clip has none.
        const auto sample = [&](std::uint16_t joint, anim_studio::Joint& out) {
            if (joint == anim_studio::board_joint) {
                if (!board_sampled) {
                    board_sampled = true;
                    has_board = clip->sample_board(at, board);
                }
                out = board;
                return has_board;
            }
            if (joint >= clip->joints) return false;
            if (!sampled) {
                sampled = true;
                pose.resize(clip->joints);
                clip->sample(at, pose);
            }
            out = pose[joint];
            return true;
        };
        anim_studio::Joint out;
        if (!many) {
            if (sample(joints[0], out)) push_joint(L, out);
            else lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, static_cast<int>(joints.size()));
        for (std::size_t i = 0; i < joints.size(); ++i) {
            if (!sample(joints[i], out)) continue;
            lua_rawgeti(L, 2, static_cast<int>(i + 1)); // the key, as the plugin gave it
            push_joint(L, out);
            lua_rawset(L, -3);
        }
        return 1;
    }
    // joints(): the joints an animation editor offers, in order: {joint, label, moves}.
    static int animation_joints(lua_State* L) {
        (void)animating(L, "reskate.animation.joints");
        const auto list = anim_studio::editable_joints();
        lua_createtable(L, static_cast<int>(list.size()), 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            lua_createtable(L, 0, 3);
            if (list[i].index == anim_studio::board_joint) lua_pushstring(L, "board");
            else lua_pushinteger(L, list[i].index);
            lua_setfield(L, -2, "joint");
            lua_pushlstring(L, list[i].label.data(), list[i].label.size());
            lua_setfield(L, -2, "label");
            lua_pushboolean(L, list[i].moves);
            lua_setfield(L, -2, "moves");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    // A clip the plugin made, kept under `name` (one it held under that name before is let go).
    static void keep_clip(lua_State* L, Plugin& plugin, const std::string& name, std::shared_ptr<const anim_studio::Clip> clip) {
        if (const auto found = plugin.clips_.find(name); found != plugin.clips_.end()) {
            plugin.clip_bytes_ -= std::min(plugin.clip_bytes_, pose_bytes(*found->second));
            plugin.clips_.erase(found);
        }
        if (plugin.clip_bytes_ + pose_bytes(*clip) > plugin.limits_.clip_bytes)
            luaL_error(L, "a plugin's clips hold at most %d MB of poses", static_cast<int>(plugin.limits_.clip_bytes >> 20));
        plugin.clip_bytes_ += pose_bytes(*clip);
        plugin.clips_.emplace(name, std::move(clip));
        lua_pushlstring(L, name.data(), name.size());
    }
    // trim(clip, from, to): the frames between those seconds as a new clip ("clip:<n>"), from 0.
    static int animation_trim(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.trim");
        const auto source = clip_at(L, plugin, 1);
        const double from = luaL_checknumber(L, 2), to = luaL_checknumber(L, 3);
        if (!(from >= 0 && to > from)) luaL_error(L, "a trim is from 0 or more to later than that");
        auto clip = std::make_shared<anim_studio::Clip>();
        clip->joints = source->joints;
        clip->turned_only = source->turned_only;
        const bool board = source->board.size() == source->times.size();
        float first = -1;
        for (std::size_t i = 0; i < source->times.size(); ++i) {
            const float t = source->times[i];
            if (t < from || t > to) continue;
            if (first < 0) first = t;
            clip->times.push_back(t - first);
            const auto frame = source->frame(i);
            clip->frames.insert(clip->frames.end(), frame.begin(), frame.end());
            if (board) clip->board.push_back(source->board[i]);
        }
        if (clip->times.size() < 2) luaL_error(L, "a trim keeps at least two frames");
        const auto mark = [&](float t) { return t >= first && t - first <= clip->times.back() ? t - first : -1.0f; };
        clip->takeoff = source->takeoff >= 0 ? mark(source->takeoff) : -1;
        clip->landing = source->landing >= 0 ? mark(source->landing) : -1;
        keep_clip(L, plugin, "clip:" + std::to_string(++plugin.recordings_), std::move(clip));
        return 1;
    }
    // edit(clip, tracks, {name, takeoff, landing}): the clip with keyframed edits on its joints (each
    // turned in its own frame and moved in its parent's), baked into a new clip: "edit:<name>", kept in
    // place of the last one of that name, or "clip:<n>".
    static int animation_edit(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.edit");
        const auto source = clip_at(L, plugin, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        anim_studio::Animation edits;
        const float length = source->duration();
        std::size_t keys = 0;
        const int tracks = static_cast<int>(lua_objlen(L, 2));
        if (tracks > 128) luaL_error(L, "at most 128 tracks");
        for (int t = 1; t <= tracks; ++t) {
            lua_rawgeti(L, 2, t);
            luaL_checktype(L, -1, LUA_TTABLE);
            const int track = lua_gettop(L);
            lua_getfield(L, track, "joint");
            const auto joint = clip_joint(L, lua_gettop(L));
            lua_pop(L, 1);
            if (joint == anim_studio::placement_joint || joint == 0) luaL_error(L, "joints 0 and 1 place the skater: they are not edited");
            if (edits.track(joint)) luaL_error(L, "joint %d has two tracks", static_cast<int>(joint));
            edits.tracks.push_back({joint, {}, false, false});
            auto& out = edits.tracks.back();
            lua_getfield(L, track, "keys");
            luaL_checktype(L, -1, LUA_TTABLE);
            const int list = lua_gettop(L);
            const int count = static_cast<int>(lua_objlen(L, list));
            for (int k = 1; k <= count; ++k) {
                if (++keys > 4096) luaL_error(L, "at most 4096 keys");
                lua_rawgeti(L, list, k);
                luaL_checktype(L, -1, LUA_TTABLE);
                const int at = lua_gettop(L);
                anim_studio::Key key;
                lua_getfield(L, at, "time");
                const double time = luaL_checknumber(L, -1);
                if (!std::isfinite(time)) luaL_error(L, "a key's time is a number");
                key.time = std::clamp(static_cast<float>(time), 0.0f, length);
                lua_pop(L, 1);
                lua_getfield(L, at, "rotation");
                if (!lua_isnil(L, -1)) key.rotation = quaternion_at(L, lua_gettop(L));
                lua_pop(L, 1);
                lua_getfield(L, at, "angles");
                if (!lua_isnil(L, -1)) {
                    const auto a = position_of(L, lua_gettop(L), "a key's angles");
                    key.rotation = anim_studio::from_euler({a[0], a[1], a[2]});
                }
                lua_pop(L, 1);
                lua_getfield(L, at, "offset");
                if (!lua_isnil(L, -1)) {
                    key.offset = position_of(L, lua_gettop(L), "a key's offset");
                    for (const auto v : key.offset)
                        if (std::abs(v) > 10) luaL_error(L, "a key's offset is at most 10 m on each axis");
                }
                lua_pop(L, 1);
                lua_getfield(L, at, "ease");
                if (!lua_isnil(L, -1)) {
                    const std::string ease = luaL_checkstring(L, -1);
                    if (ease == "linear") key.ease = anim_studio::Ease::linear;
                    else if (ease == "step") key.ease = anim_studio::Ease::step;
                    else if (ease != "smooth") luaL_error(L, "a key's ease is \"smooth\", \"linear\" or \"step\"");
                }
                lua_pop(L, 1);
                const auto place = std::upper_bound(out.keys.begin(), out.keys.end(), key.time, [](float v, const anim_studio::Key& e) { return v < e.time; });
                out.keys.insert(place, key);
                lua_pop(L, 1);
            }
            lua_pop(L, 2);
        }
        std::string name;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "name");
            if (!lua_isnil(L, -1)) {
                name = checked_text(L, lua_gettop(L), 48, "an edit's name");
                if (name.empty() || anim_studio::file_safe(name) != name) luaL_error(L, "an edit's name is letters, digits, space, - and _");
            }
            lua_pop(L, 1);
        }
        auto clip = std::make_shared<anim_studio::Clip>(*source);
        clip->takeoff = static_cast<float>(number_option(L, 3, "takeoff", source->takeoff, -1, length));
        clip->landing = static_cast<float>(number_option(L, 3, "landing", source->landing, -1, length));
        const bool board = clip->board.size() == clip->times.size();
        const auto* board_track = edits.track(anim_studio::board_joint);
        for (std::size_t i = 0; i < clip->times.size(); ++i) {
            const float t = clip->times[i];
            anim_studio::apply_edits(edits, t, std::span<anim_studio::Joint>(clip->frames.data() + i * clip->joints, clip->joints));
            if (board && board_track && !board_track->keys.empty() && !board_track->hidden) {
                const auto e = anim_studio::evaluate(*board_track, t);
                auto& b = clip->board[i];
                b.rotation = anim_studio::normalised(anim_studio::multiply(b.rotation, e.rotation));
                for (std::size_t a = 0; a < 3; ++a) b.position[a] += e.offset[a];
            }
        }
        keep_clip(L, plugin, name.empty() ? "clip:" + std::to_string(++plugin.recordings_) : "edit:" + name, std::move(clip));
        return 1;
    }
    // save(clip, path): the clip as a clip file (FAS3) in the plugin's data folder, at most 64 MB (8 MB until
    // 2.1.5), as any file there.
    static int animation_save(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.save");
        need(L, plugin, "files", "reskate.animation.save");
        const auto clip = clip_at(L, plugin, 1);
        const auto path = data_path(L, 2, false);
        const auto bytes = anim_studio::clip_bytes(*clip);
        if (bytes.size() > (64u << 20)) return result(L, "a clip file is at most 64 MB");
        return result(L, game_of(plugin).files_write_bytes(plugin.id(), path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), 64u << 20));
    }
    static int animation_trick(lua_State* L) {
        auto& plugin = animating(L, "reskate.animation.trick");
        const auto name = game_of(plugin).current_trick();
        if (name.empty()) lua_pushnil(L);
        else lua_pushlstring(L, name.data(), name.size());
        return 1;
    }
    // ---- board: the local skateboard's 16 bones as drawn -----------------------------------------------------
    static int bone_number(lua_State* L, int index) {
        const double b = luaL_checknumber(L, index);
        if (!(b >= 2 && b <= 15) || b != std::floor(b)) luaL_argerror(L, index, "a board's bone is 2 to 15 (0 and 1 place the board)");
        return static_cast<int>(b);
    }
    static std::vector<int> bone_list(lua_State* L, int index) {
        luaL_checktype(L, index, LUA_TTABLE);
        std::vector<int> out;
        const int count = lua_objlen(L, index);
        if (count > 16) luaL_argerror(L, index, "a board has 16 bones");
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, index, i);
            out.push_back(bone_number(L, lua_gettop(L)));
            lua_pop(L, 1);
        }
        return out;
    }
    // A `shown` field: who sees a pose, a carry or a reach ("everyone", "others" or "me").
    static Game::Shown shown_field(lua_State* L, int table, const char* what) {
        lua_getfield(L, table, "shown");
        Game::Shown shown = Game::Shown::everyone;
        if (!lua_isnil(L, -1)) {
            const std::string_view s = luaL_checkstring(L, -1);
            if (s == "others") shown = Game::Shown::others;
            else if (s == "me") shown = Game::Shown::me;
            else if (s != "everyone") luaL_error(L, "%s's shown is \"everyone\", \"others\" or \"me\"", what);
        }
        lua_pop(L, 1);
        return shown;
    }
    // skater.carry({at = vector, rotation = {x, y, z, w}, hand, both, support, support_grip, exact, look_at, look_weight, front, grip, weight,
    // crouch, hunch, twist, hips, still, turn, step, step_phase, push_straightens, hand_out, body_room, elbow,
    // support_elbow, head, shown}):
    // something held out in the hands and aimed, its front at `at`; for 0.3 s, so every tick. nil lets it go. `support` (a vector,
    // at most 0.6 m each way): with both, the other hand moved from where it takes the item, in the item's
    // frame. `support_grip` ({rotation, offset}, as `grip`; nothing without both): with both, the other hand turned on the item as
    // that says, its grip at the support point (palm up under a long item's front, say); without it that hand
    // keeps its own turn. `exact`: the front held at `at` itself (kept out of the body and in the arm's reach) instead of
    // where the aim puts it, for a plugin that sweeps it itself. `look_at` (a point in the world, within 3 m
    // of `at`): the neck and head turned so the face looks at it; `look_weight` (0 to 1, 1 if none) of the way there, so
    // a plugin can ease the look in and out. `twist` (0 to 1.5, 1 if none; with a hunch): how
    // far the hips, back and shoulders turn toward the way it points, times its turn from the way the body faces:
    // over 1 they turn past it, so a hand holding it off to the far side does not reach across the chest. `hips`
    // (0 to 1, 0.25 if none; with a hunch): the hips' share of that turn, the back, shoulders and head the rest; at 0 the
    // legs and feet stay as the animation has them (riding, the feet on the board) unless a crouch, a turn or a step moves them. `hand_out` (0 to 0.5 m, 0.24 if none): the
    // holding hand kept about this far out in front of the shoulder at least, along the aim (less aimed up, and toward
    // its own side). `body_room` (0 to 0.4 m, 0.24 if
    // none; 0 for none): the arms kept out of a column through the hips and chest this wide (inside the shoulders), so a
    // thing can be held in close. `elbow` (a vector: out to the arm's own side, down, back; each -2 to 2, {0.8, 0.45,
    // 0.35} if none; not all 0): which way the elbows bend, as weights (down and back for a relaxed hold low in front of
    // the hips).
    // `support_elbow` (as `elbow`; with both): the other arm's, when it reaches across the body another way. `head` (0 to 1,
    // 1 if none; with a hunch): how much of its bend and turn the neck and head take (low: the chest turned to the aim,
    // the head not turned or tipped past it).
    static int carry(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.animation", "reskate.skater.carry");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).skater_carry(plugin.id(), std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::Carry goal;
        lua_getfield(L, 1, "hand");
        if (!lua_isnil(L, -1)) {
            const std::string hand = luaL_checkstring(L, -1);
            if (hand != "right" && hand != "left") luaL_error(L, "a carry's hand is \"right\" or \"left\"");
            goal.left = hand == "left";
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "both");
        goal.both = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "support");
        if (!lua_isnil(L, -1)) {
            goal.support = position_of(L, lua_gettop(L), "a carry's support");
            for (const auto v : goal.support)
                if (!(std::abs(v) <= 0.6f)) luaL_error(L, "a carry's support is at most 0.6 m on each axis");
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "exact");
        goal.exact = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "at");
        goal.front = position_of(L, lua_gettop(L), "the carry's point");
        lua_pop(L, 1);
        lua_getfield(L, 1, "look_at");
        if (!lua_isnil(L, -1)) {
            const auto look = position_of(L, lua_gettop(L), "a carry's look_at");
            const float dx = look[0] - goal.front[0], dy = look[1] - goal.front[1], dz = look[2] - goal.front[2];
            if (!(dx * dx + dy * dy + dz * dz <= 9.0f)) luaL_error(L, "a carry's look_at is within 3 m of its point");
            goal.look_at = look;
        }
        lua_pop(L, 1);
        goal.look_weight = static_cast<float>(number_option(L, 1, "look_weight", 1, 0, 1, "a carry's look_weight is 0 to 1"));
        lua_getfield(L, 1, "rotation");
        if (lua_isnil(L, -1)) luaL_error(L, "a carry needs a rotation {x, y, z, w}: the way the thing held points");
        goal.aim = quaternion_at(L, lua_gettop(L));
        lua_pop(L, 1);
        lua_getfield(L, 1, "front");
        if (!lua_isnil(L, -1)) {
            goal.front_from_grip = position_of(L, lua_gettop(L), "a carry's front");
            for (const auto v : goal.front_from_grip)
                if (std::abs(v) > 1) luaL_error(L, "a carry's front is at most 1 m from its grip on each axis");
        }
        lua_pop(L, 1);
        // (A grip table, `grip` or `support_grip`: {rotation, offset}.)
        const auto grip_at = [&](const char* field) -> std::optional<std::pair<std::array<float, 4>, Vec3>> {
            lua_getfield(L, 1, field);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                return std::nullopt;
            }
            luaL_checktype(L, -1, LUA_TTABLE);
            const int grip = lua_gettop(L);
            std::pair<std::array<float, 4>, Vec3> worn{{0, 0, 0, 1}, {}};
            lua_getfield(L, grip, "rotation");
            if (!lua_isnil(L, -1)) worn.first = quaternion_at(L, lua_gettop(L));
            lua_pop(L, 1);
            lua_getfield(L, grip, "offset");
            if (!lua_isnil(L, -1)) {
                worn.second = position_of(L, lua_gettop(L), "a grip's offset");
                for (const auto v : worn.second)
                    if (std::abs(v) > 0.5f) luaL_error(L, "a grip's offset is at most 0.5 m from the hand on each axis");
            }
            lua_pop(L, 2);
            return worn;
        };
        if (const auto worn = grip_at("grip")) goal.worn = worn;
        goal.support_worn = grip_at("support_grip");
        goal.weight = static_cast<float>(number_option(L, 1, "weight", 1, 0, 1, "a carry's weight is 0 to 1"));
        goal.crouch = static_cast<float>(number_option(L, 1, "crouch", 0, 0, 0.6, "a carry's crouch is 0 to 0.6 m"));
        goal.hunch = static_cast<float>(number_option(L, 1, "hunch", 0, 0, 1.2, "a carry's hunch is 0 to 1.2 radians"));
        goal.twist = static_cast<float>(number_option(L, 1, "twist", 1, 0, 1.5, "a carry's twist is 0 to 1.5"));
        goal.hips = static_cast<float>(number_option(L, 1, "hips", 0.25, 0, 1, "a carry's hips is 0 to 1"));
        goal.turn = static_cast<float>(number_option(L, 1, "turn", 0, -3.2, 3.2, "a carry's turn is -pi to pi radians"));
        goal.step = static_cast<float>(number_option(L, 1, "step", 0, 0, 1, "a carry's step is 0 to 1"));
        goal.step_phase = static_cast<float>(number_option(L, 1, "step_phase", 0, -1e6, 1e6, "a carry's step_phase is a finite number"));
        goal.hand_out = static_cast<float>(number_option(L, 1, "hand_out", 0.24, 0, 0.5, "a carry's hand_out is 0 to 0.5 m"));
        goal.body_room = static_cast<float>(number_option(L, 1, "body_room", 0.24, 0, 0.4, "a carry's body_room is 0 to 0.4 m"));
        // (An elbow's way: each axis -2 to 2, not all 0.)
        const auto elbow_at = [&](const char* field, const char* what) -> std::optional<Vec3> {
            lua_getfield(L, 1, field);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                return std::nullopt;
            }
            const float* given = luaL_checkvector(L, lua_gettop(L));
            const Vec3 way{given[0], given[1], given[2]};
            float sum = 0;
            for (const auto v : way) {
                if (!(std::abs(v) <= 2.0f)) luaL_error(L, "%s is -2 to 2 on each axis", what);
                sum += std::abs(v);
            }
            if (sum < 0.01f) luaL_error(L, "%s needs a way to bend (not all 0)", what);
            lua_pop(L, 1);
            return way;
        };
        if (const auto way = elbow_at("elbow", "a carry's elbow")) goal.elbow = *way;
        goal.support_elbow = elbow_at("support_elbow", "a carry's support_elbow");
        goal.head = static_cast<float>(number_option(L, 1, "head", 1, 0, 1, "a carry's head is 0 to 1"));
        lua_getfield(L, 1, "still");
        goal.still = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "push_straightens");
        goal.push_straightens = lua_toboolean(L, -1);
        lua_pop(L, 1);
        goal.shown = shown_field(L, 1, "a carry");
        return result(L, game_of(plugin).skater_carry(plugin.id(), goal));
    }
    // skater.reach({hand = "right"|"left", at = vector, rotation = {x, y, z, w}?, weight = 0..1, shown}):
    // the hand joint taken to `at` in the world (turned to `rotation`), in the pose drawn and sent (or
    // one of them); for 0.3 s, so every tick. nil lets the arm go.
    static int reach(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.animation", "reskate.skater.reach");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).skater_reach(plugin.id(), std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::Reach goal;
        lua_getfield(L, 1, "hand");
        if (!lua_isnil(L, -1)) {
            const std::string hand = luaL_checkstring(L, -1);
            if (hand != "right" && hand != "left") luaL_error(L, "a reach's hand is \"right\" or \"left\"");
            goal.left = hand == "left";
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "at");
        goal.at = position_of(L, lua_gettop(L), "the reach's point");
        lua_pop(L, 1);
        lua_getfield(L, 1, "rotation");
        if (!lua_isnil(L, -1)) goal.rotation = quaternion_at(L, lua_gettop(L));
        lua_pop(L, 1);
        lua_getfield(L, 1, "weight");
        if (!lua_isnil(L, -1)) {
            const double w = luaL_checknumber(L, -1);
            if (!(w >= 0 && w <= 1)) luaL_error(L, "a reach's weight is 0 to 1");
            goal.weight = static_cast<float>(w);
        }
        lua_pop(L, 1);
        goal.shown = shown_field(L, 1, "a reach");
        return result(L, game_of(plugin).skater_reach(plugin.id(), goal));
    }
    // A skater's joint: a number 0..394 of the animation skeleton, or one of a few names.
    static std::uint16_t joint_of(lua_State* L, int index) {
        if (lua_type(L, index) == LUA_TSTRING) {
            static constexpr std::pair<std::string_view, std::uint16_t> named[] = {
                {"right_hand", 49}, {"left_hand", 278}, {"head", 103}, {"hips", 7}, {"spine", 42}, {"root", 1}};
            const std::string_view name = lua_tostring(L, index);
            const auto at = std::find_if(std::begin(named), std::end(named), [&](const auto& n) { return n.first == name; });
            if (at == std::end(named)) luaL_error(L, "a joint is a number 0 to 394, or right_hand, left_hand, head, hips, spine or root");
            return at->second;
        }
        const double joint = luaL_checknumber(L, index);
        if (!(joint >= 0 && joint <= 394) || joint != static_cast<int>(joint)) luaL_error(L, "a joint is a number 0 to 394, or right_hand, left_hand, head, hips, spine or root");
        return static_cast<std::uint16_t>(joint);
    }
    static int push_joint(lua_State* L, const std::optional<Game::JointPlace>& at, std::uint16_t joint) {
        if (!at) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        // Its parent in the skeleton (none for the root): for turning it about another frame.
        if (const auto parent = anim_studio::parent(joint); parent >= 0) {
            lua_pushinteger(L, parent);
            lua_setfield(L, -2, "parent");
        }
        push_position(L, at->position);
        lua_setfield(L, -2, "position");
        push_quaternion(L, at->rotation);
        lua_setfield(L, -2, "rotation");
        lua_pushnumber(L, at->scale);
        lua_setfield(L, -2, "scale");
        return 1;
    }
    // A joint's place in a pose: {position = vector, rotation = {x, y, z, w} | angles = vector (degrees),
    // relative_to = joint | "skater" | "world"}, any part left out as the animation has it; relative to
    // its own parent when no relative_to is given.
    static pose_place::Place place_of(lua_State* L, int index) {
        luaL_checktype(L, index, LUA_TTABLE);
        pose_place::Place place;
        lua_getfield(L, index, "position");
        if (!lua_isnil(L, -1)) place.position = position_of(L, lua_gettop(L), "a joint's place");
        lua_pop(L, 1);
        lua_getfield(L, index, "rotation");
        if (!lua_isnil(L, -1)) place.rotation = quaternion_at(L, lua_gettop(L));
        lua_pop(L, 1);
        lua_getfield(L, index, "angles");
        if (!lua_isnil(L, -1)) {
            const auto a = position_of(L, lua_gettop(L), "a joint's place's angles");
            place.rotation = anim_studio::from_euler({a[0], a[1], a[2]});
        }
        lua_pop(L, 1);
        lua_getfield(L, index, "relative_to");
        if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "skater") place.frame = pose_place::Frame::skater;
        else if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "world") place.frame = pose_place::Frame::world;
        else if (!lua_isnil(L, -1)) {
            place.frame = pose_place::Frame::joint;
            place.joint = joint_of(L, lua_gettop(L));
        }
        lua_pop(L, 1);
        if (!place.position && !place.rotation) luaL_error(L, "a joint's place has a position, a rotation or both");
        return place;
    }
    // skater.pose({[joint] = {rotation = {x, y, z, w} | angles = vector (degrees), scale = n, offset = vector,
    // place = {...}, keep_children = true}, ...}, weight): joints turned in their own frame, scaled and
    // moved on top of the animation, or set to a place (place_of), for 0.3 s; nil ends it. keep_children:
    // the joint's children stay where they were in the world. A place's `scale` sets the joint's scale
    // where the joint's own `scale` multiplies it.
    // skater.pose(buffer, weight): a whole pose (as read_pose gives one: 40 bytes a joint, 2 to 395
    // joints): every joint from 2 is set to it, scale, rotation and position in its parent's frame.
    static int skater_pose(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.animation", "reskate.skater.pose");
        std::vector<Game::JointOffset> offsets;
        if (lua_isbuffer(L, 1)) {
            std::size_t size = 0;
            const auto* bytes = static_cast<const char*>(lua_tobuffer(L, 1, &size));
            if (size % 40 != 0 || size < 3 * 40 || size > 395 * 40) luaL_error(L, "a whole pose is 40 bytes a joint, for 3 to 395 joints");
            offsets.reserve(size / 40 - 2);
            for (std::size_t joint = 2; joint < size / 40; ++joint) {
                std::array<float, 10> v;
                std::memcpy(v.data(), bytes + joint * 40, 40);
                for (const auto f : v)
                    if (!std::isfinite(f)) luaL_error(L, "joint %d of the pose has a number that is not finite", static_cast<int>(joint));
                const double length = std::sqrt(double{v[3]} * v[3] + double{v[4]} * v[4] + double{v[5]} * v[5] + double{v[6]} * v[6]);
                if (!(length > 1e-4)) luaL_error(L, "joint %d of the pose has a rotation of no length", static_cast<int>(joint));
                for (std::size_t a = 0; a < 3; ++a) {
                    if (!(v[a] >= 0 && v[a] <= 10)) luaL_error(L, "joint %d of the pose has a scale outside 0 to 10", static_cast<int>(joint));
                    if (std::abs(v[7 + a]) > 100) luaL_error(L, "joint %d of the pose is more than 100 m from its parent", static_cast<int>(joint));
                }
                Game::JointOffset o;
                o.joint = static_cast<std::uint16_t>(joint);
                o.scale_to = Vec3{v[0], v[1], v[2]};
                pose_place::Place place;
                place.rotation = anim_studio::Quat{static_cast<float>(v[3] / length), static_cast<float>(v[4] / length), static_cast<float>(v[5] / length),
                                                   static_cast<float>(v[6] / length)};
                place.position = anim_studio::Vec3{v[7], v[8], v[9]};
                o.place = place;
                offsets.push_back(o); // (in joint order: a joint's parent comes before it in the skeleton)
            }
        } else if (!lua_isnoneornil(L, 1)) {
            luaL_checktype(L, 1, LUA_TTABLE);
            lua_pushnil(L);
            while (lua_next(L, 1)) {
                Game::JointOffset o;
                o.joint = joint_of(L, -2);
                if (o.joint < 2) luaL_error(L, "joints 0 and 1 place the skater in the world: they cannot be posed");
                luaL_checktype(L, -1, LUA_TTABLE);
                const int at = lua_gettop(L);
                lua_getfield(L, at, "rotation");
                if (!lua_isnil(L, -1)) o.rotation = quaternion_at(L, lua_gettop(L));
                lua_pop(L, 1);
                lua_getfield(L, at, "angles");
                if (!lua_isnil(L, -1)) {
                    const auto a = position_of(L, lua_gettop(L), "a joint's angles");
                    o.rotation = anim_studio::from_euler({a[0], a[1], a[2]});
                }
                lua_pop(L, 1);
                // A number for every axis alike, or a vector: each of the joint's own axes.
                lua_getfield(L, at, "scale");
                if (lua_isnumber(L, -1)) {
                    const double s = lua_tonumber(L, -1);
                    if (!(s >= 0 && s <= 10)) luaL_error(L, "a joint's scale is 0 to 10");
                    o.scale = {static_cast<float>(s), static_cast<float>(s), static_cast<float>(s)};
                } else if (!lua_isnil(L, -1)) {
                    o.scale = position_of(L, lua_gettop(L), "a joint's scale");
                    for (const auto v : o.scale)
                        if (!(v >= 0 && v <= 10)) luaL_error(L, "a joint's scale is 0 to 10 on each axis");
                }
                lua_pop(L, 1);
                lua_getfield(L, at, "offset");
                if (!lua_isnil(L, -1)) {
                    o.offset = position_of(L, lua_gettop(L), "a joint's offset");
                    for (const auto v : o.offset)
                        if (std::abs(v) > 2) luaL_error(L, "a joint's offset is at most 2 m on each axis");
                }
                lua_pop(L, 1);
                lua_getfield(L, at, "place");
                if (!lua_isnil(L, -1)) {
                    // Its scale, set (the joint's own `scale` multiplies what the animation has).
                    luaL_checktype(L, -1, LUA_TTABLE);
                    lua_getfield(L, -1, "scale");
                    if (lua_isnumber(L, -1)) {
                        const double s = lua_tonumber(L, -1);
                        if (!(s >= 0 && s <= 10)) luaL_error(L, "a place's scale is 0 to 10");
                        o.scale_to = Vec3{static_cast<float>(s), static_cast<float>(s), static_cast<float>(s)};
                    } else if (!lua_isnil(L, -1)) {
                        o.scale_to = position_of(L, lua_gettop(L), "a place's scale");
                        for (const auto v : *o.scale_to)
                            if (!(v >= 0 && v <= 10)) luaL_error(L, "a place's scale is 0 to 10 on each axis");
                    }
                    lua_pop(L, 1);
                    // (A place of only a scale has no position or rotation to hand on.)
                    lua_getfield(L, -1, "position");
                    lua_getfield(L, -2, "rotation");
                    lua_getfield(L, -3, "angles");
                    const bool placed = !lua_isnil(L, -1) || !lua_isnil(L, -2) || !lua_isnil(L, -3);
                    lua_pop(L, 3);
                    if (placed || !o.scale_to) o.place = place_of(L, lua_gettop(L));
                }
                lua_pop(L, 1);
                lua_getfield(L, at, "keep_children");
                if (!lua_isnil(L, -1)) {
                    luaL_checktype(L, -1, LUA_TBOOLEAN);
                    o.keep_children = lua_toboolean(L, -1) != 0;
                }
                lua_pop(L, 1);
                if (std::any_of(offsets.begin(), offsets.end(), [&](const auto& e) { return e.joint == o.joint; }))
                    luaL_error(L, "joint %d is posed twice", static_cast<int>(o.joint));
                // (128 until 2.1.5: an avatar with its proportions and its own physics bones needs about 70,
                // a pose worked out joint by joint all of them.)
                if (offsets.size() >= 393) luaL_error(L, "at most 393 joints are posed at once");
                offsets.push_back(o);
                lua_pop(L, 1);
            }
            // Each joint after the joints it hangs from and the joint it is placed relative to.
            std::vector<std::uint16_t> joints;
            std::vector<int> relative_to;
            for (const auto& o : offsets) {
                joints.push_back(o.joint);
                relative_to.push_back(o.place && o.place->frame == pose_place::Frame::joint ? o.place->joint : -1);
            }
            std::vector<std::size_t> order;
            if (const auto why = pose_place::order(joints, relative_to, order); !why.empty()) luaL_error(L, "%s", why.c_str());
            std::vector<Game::JointOffset> ordered;
            for (const auto i : order) ordered.push_back(offsets[i]);
            offsets = std::move(ordered);
        }
        const double weight = luaL_optnumber(L, 2, 1);
        if (!(weight >= 0 && weight <= 1)) luaL_argerror(L, 2, "a weight is 0 to 1");
        // options = {shown = "everyone" | "others" | "me", still = true: the game's animation held under the pose}
        auto shown = Game::Shown::everyone;
        bool still = false;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            shown = shown_field(L, 3, "a pose");
            lua_getfield(L, 3, "still");
            if (!lua_isnil(L, -1)) {
                luaL_checktype(L, -1, LUA_TBOOLEAN);
                still = lua_toboolean(L, -1) != 0;
            }
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).skater_pose(plugin.id(), offsets, static_cast<float>(weight), shown, still));
    }
    // skater.pose_others(joints, weight): a pose for the other players alone, kept beside pose()'s: a
    // first-person plugin draws its own arms on its own screen (pose, shown "me") and sends the others
    // a whole body with this. The same joints table as pose takes; nil lets it go. (A call of its own,
    // so that a plugin can tell a ReSkate that keeps the two apart: pose with shown "others" on an older
    // one took the place of the pose drawn.)
    static int skater_pose_others(lua_State* L) {
        lua_settop(L, 2);
        lua_createtable(L, 0, 1);
        lua_pushstring(L, "others");
        lua_setfield(L, -2, "shown");
        return skater_pose(L);
    }
    // skater.read_pose(when): the local skater's whole pose as the game animated it this update ("animated",
    // the default), or as it last went to the screen, after the game's body physics ("drawn"), before any
    // plugin's clip or pose: a buffer of 40 bytes a joint (10 floats: scale, rotation x y z w, position,
    // in the parent's frame, as a clip file holds a joint), or nil.
    static int skater_read_pose(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.read", "reskate.skater.read_pose");
        const std::string when = lua_isnoneornil(L, 1) ? "animated" : luaL_checkstring(L, 1);
        if (when != "animated" && when != "drawn") luaL_argerror(L, 1, "\"animated\" or \"drawn\"");
        const auto pose = when == "drawn" ? game_of(plugin).skater_drawn_pose() : game_of(plugin).skater_local_pose();
        if (pose.empty()) return 0;
        void* out = lua_newbuffer(L, pose.size() * sizeof(float));
        std::memcpy(out, pose.data(), pose.size() * sizeof(float));
        return 1;
    }
    // skater.joint(joint): {position, rotation, scale} of one of the local skater's joints, or nil.
    static int skater_joint(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.read", "reskate.skater.joint");
        const auto joint = joint_of(L, 1);
        return push_joint(L, game_of(plugin).skater_joint(0, joint), joint);
    }
    // session.joint(player, joint): the same of another player's skater, as this game draws it.
    static int session_joint(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.joint");
        const auto player = player_id(L, 1, "not a player");
        const auto joint = joint_of(L, 2);
        return push_joint(L, game_of(plugin).skater_joint(player, joint), joint);
    }
    // session.touch(on, reach): "touch" and "touch_end" events while on, for contact within `reach`
    // metres (0 to 1, 0.05 when not given) between the local skater's body and another player's.
    static int session_touch(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.touch");
        if (!lua_isnone(L, 1) && !lua_toboolean(L, 1)) {
            plugin.touch_reach_.reset();
            plugin.contacts_.clear();
            return 0;
        }
        const double reach = luaL_optnumber(L, 2, 0.05);
        if (!(reach >= 0 && reach <= 1)) luaL_argerror(L, 2, "a reach is 0 to 1 m");
        plugin.touch_reach_ = static_cast<float>(reach);
        (void)game_of(plugin).bodies(); // they are read from now on
        return 0;
    }
    static void push_part(lua_State* L, std::uint8_t part, const char* field) {
        lua_pushstring(L, body_part_names[part]);
        lua_setfield(L, -2, field);
    }
    // session.touching(): the players touched now, {player, part, their_part, distance, position} each.
    static int session_touching(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.touching");
        lua_createtable(L, static_cast<int>(plugin.contacts_.size()), 0);
        int n = 0;
        for (const auto& [player, c] : plugin.contacts_) {
            lua_createtable(L, 0, 5);
            const auto id = std::to_string(player);
            lua_pushlstring(L, id.data(), id.size());
            lua_setfield(L, -2, "player");
            push_part(L, c.part, "part");
            push_part(L, c.their_part, "their_part");
            lua_pushnumber(L, std::max(c.gap, 0.f));
            lua_setfield(L, -2, "distance");
            push_position(L, c.at);
            lua_setfield(L, -2, "position");
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }
    // session.hide(player, hidden): that player's skater not drawn on this screen (true or nothing), or
    // drawn again (false).
    static int session_hide(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.hide");
        const auto player = player_id(L, 1, "not a player");
        return result(L, game_of(plugin).hide_player(plugin.id(), player, lua_isnone(L, 2) || lua_toboolean(L, 2)));
    }
    // session.place(player, {position = vector, rotation = {x, y, z, w}, joint = joint, board = false}):
    // that player's skater drawn somewhere else on this screen, its board with it (board = false: without
    // its board): turned to `rotation` (left out: as it is) and moved so that `joint` (left out: where it
    // stands) is at `position`; their name and map marker go with it. Until place(player, nil) or the
    // plugin stops. Only what this screen draws changes: where the player is stays theirs.
    static int session_place(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.place");
        const auto player = player_id(L, 1, "not a player");
        std::optional<Game::SkaterPlacement> placement;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            placement.emplace();
            lua_getfield(L, 2, "position");
            placement->position = position_of(L, lua_gettop(L), "where the skater is drawn");
            lua_pop(L, 1);
            lua_getfield(L, 2, "rotation");
            if (!lua_isnil(L, -1)) placement->rotation = quaternion_at(L, lua_gettop(L));
            lua_pop(L, 1);
            lua_getfield(L, 2, "joint");
            if (!lua_isnil(L, -1)) placement->joint = joint_of(L, lua_gettop(L));
            lua_pop(L, 1);
            lua_getfield(L, 2, "board");
            if (!lua_isnil(L, -1)) placement->board = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).place_player(plugin.id(), player, std::move(placement)));
    }
    // session.outfit(player): {skater = {names}, board = {names}}, the items that player wears as their
    // game sent them; nil before their outfit arrives, or for a player not in the session.
    static int session_outfit(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.read", "reskate.session.outfit");
        const auto player = player_id(L, 1, "not a player");
        const auto& session = plugin.services_.session();
        const auto present = std::ranges::any_of(session.players, [&](const SessionPlayer& p) { return p.id == player && !p.me; });
        const auto outfit = present ? game_of(plugin).player_outfit(player) : std::nullopt;
        if (!outfit) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 2);
        push_texts(L, outfit->skater);
        lua_setfield(L, -2, "skater");
        push_texts(L, outfit->board);
        lua_setfield(L, -2, "board");
        return 1;
    }
    // session.hide_items({items = {names}, players = {[player] = {names}}}): those items shown on other
    // players (on everyone, or on the players named) as items this PC does not have are: a stand-in
    // (reskate.outfit.stand_ins), the default or nothing. The plugin's whole list, replacing the one
    // before; hide_items(nil) shows them again. Only this screen changes. true, or false and why not.
    static int session_hide_items(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.hide_items");
        Game::HiddenItems wanted;
        std::size_t total = 0;
        // A list of item names at the top of the stack, into `out`.
        const auto names = [&](const char* what, std::vector<std::string>& out) {
            if (!lua_istable(L, -1)) luaL_error(L, "%s is a list of item names", what);
            const int count = lua_objlen(L, -1);
            for (int i = 1; i <= count; ++i) {
                lua_rawgeti(L, -1, i);
                std::size_t length = 0;
                const char* item = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;
                if (!item || !length || length > multiplayer::max_cosmetic_asset) luaL_error(L, "%s is a list of item names", what);
                if (++total > plugin_feed::max_hidden_items) luaL_error(L, "at most %d item names", static_cast<int>(plugin_feed::max_hidden_items));
                out.emplace_back(item, length);
                lua_pop(L, 1);
            }
        };
        if (!lua_isnoneornil(L, 1)) {
            luaL_checktype(L, 1, LUA_TTABLE);
            lua_getfield(L, 1, "items");
            if (!lua_isnil(L, -1)) names("items", wanted.everyone);
            lua_pop(L, 1);
            lua_getfield(L, 1, "players");
            if (!lua_isnil(L, -1)) {
                if (!lua_istable(L, -1)) luaL_error(L, "players is a table of players' items");
                lua_pushnil(L);
                while (lua_next(L, -2)) {
                    if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "players is keyed by player ids");
                    lua_pushvalue(L, -2);
                    const auto player = player_id(L, lua_gettop(L), "not a player");
                    lua_pop(L, 1);
                    if (wanted.players.size() >= plugin_feed::max_hidden_item_players)
                        luaL_error(L, "items of at most %d players", static_cast<int>(plugin_feed::max_hidden_item_players));
                    names("a player's items", wanted.players.emplace_back(player, std::vector<std::string>{}).second);
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
        // Every change dresses the players you see again, which is heavy: not every frame.
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).hide_items(plugin.id(), std::move(wanted)));
    }
    static int session_hidden(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.hidden");
        const auto list = game_of(plugin).hidden_players(plugin.id());
        lua_createtable(L, static_cast<int>(list.size()), 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            const auto id = std::to_string(list[i]);
            lua_pushlstring(L, id.data(), id.size());
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    // session.raycast(from, to, {world = true}): the first other player's body the ray enters,
    // {player, part, position, distance}, or nil; with `world`, nil when the world is in the way.
    static int session_raycast(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "session.skaters", "reskate.session.raycast");
        const auto from = position_of(L, 1, "the ray's start");
        const auto to = position_of(L, 2, "the ray's end");
        bool world = true;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "world");
            if (!lua_isnil(L, -1)) world = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > plugin.limits_.raycast_metres)
            luaL_error(L, "a ray is at most %d m long", static_cast<int>(plugin.limits_.raycast_metres));
        if (++plugin.raycasts_ > plugin.limits_.raycasts_per_tick)
            luaL_error(L, "more than %d raycasts in one tick", plugin.limits_.raycasts_per_tick);
        const auto hit = bodies::ray_hit(game_of(plugin).bodies(), from, to);
        // The world in the way: anything it hits more than 0.4 m before the player (their own
        // collision capsule, when players are solid, stands about that far out from their body).
        bool blocked = false;
        if (hit && world)
            if (const auto wall = plugin.services_.raycast(from, hit->position)) {
                const float wx = (*wall)[0] - from[0], wy = (*wall)[1] - from[1], wz = (*wall)[2] - from[2];
                blocked = std::sqrt(wx * wx + wy * wy + wz * wz) < hit->distance - 0.4f;
            }
        if (!hit || blocked) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        const auto id = std::to_string(hit->player);
        lua_pushlstring(L, id.data(), id.size());
        lua_setfield(L, -2, "player");
        push_part(L, hit->part, "part");
        push_position(L, hit->position);
        lua_setfield(L, -2, "position");
        lua_pushnumber(L, hit->distance);
        lua_setfield(L, -2, "distance");
        return 1;
    }
    // skater.hand(side): {position, rotation} of that hand joint in the world as last drawn, or nil.
    static int hand(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.read", "reskate.skater.hand");
        const std::string side = luaL_optstring(L, 1, "right");
        if (side != "right" && side != "left") luaL_argerror(L, 1, "\"right\" or \"left\"");
        const auto placed = game_of(plugin).skater_hand(side == "left");
        if (!placed) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 2);
        push_position(L, placed->position);
        lua_setfield(L, -2, "position");
        push_quaternion(L, placed->rotation);
        lua_setfield(L, -2, "rotation");
        return 1;
    }
    static std::array<float, 4> quaternion_at(lua_State* L, int index) {
        luaL_checktype(L, index, LUA_TTABLE);
        // (Normalised in double: a huge component would make a float's length infinite, the rotation zeros or NaN.)
        std::array<double, 4> d{};
        for (int i = 0; i < 4; ++i) {
            lua_rawgeti(L, index, i + 1);
            const double v = luaL_checknumber(L, -1);
            if (!(std::abs(v) <= 1e6)) luaL_error(L, "a rotation is 4 finite numbers {x, y, z, w}, each at most 1e6");
            d[static_cast<std::size_t>(i)] = v;
            lua_pop(L, 1);
        }
        const double n = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] + d[3] * d[3]);
        if (!(n > 1e-4)) luaL_error(L, "a rotation {x, y, z, w} has a length");
        std::array<float, 4> q{};
        for (std::size_t i = 0; i < 4; ++i) q[i] = static_cast<float>(d[i] / n);
        return q;
    }
    // bones(): {[0] = {position, rotation = {x, y, z, w}, scale}, ... [15]} as last drawn, or nil.
    static int board_bones(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.bones");
        const auto bones = game_of(plugin).board_bones();
        if (!bones) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 15, 1);
        for (int i = 0; i < 16; ++i) {
            const auto& b = (*bones)[static_cast<std::size_t>(i)];
            lua_createtable(L, 0, 3);
            push_position(L, b.position);
            lua_setfield(L, -2, "position");
            push_quaternion(L, b.rotation);
            lua_setfield(L, -2, "rotation");
            push_position(L, b.scale);
            lua_setfield(L, -2, "scale");
            lua_rawseti(L, -2, i);
        }
        return 1;
    }
    // set(bone, {position, rotation, space = "local" or "world"}).
    static int board_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.set");
        const int bone = bone_number(L, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        Game::BoardBone value;
        lua_getfield(L, 2, "position");
        value.position = position_of(L, lua_gettop(L), "a bone's position");
        lua_pop(L, 1);
        lua_getfield(L, 2, "rotation");
        if (!lua_isnil(L, -1)) value.rotation = quaternion_at(L, lua_gettop(L));
        lua_pop(L, 1);
        lua_getfield(L, 2, "space");
        const std::string space = lua_isnil(L, -1) ? "local" : luaL_checkstring(L, -1);
        lua_pop(L, 1);
        if (!one_of(spaces, space)) luaL_argerror(L, 2, "space is \"local\" or \"world\"");
        return result(L, game_of(plugin).board_set(plugin.id(), bone, value, space == "world"));
    }
    // board.mount({position, rotation, relative_to = "world" | "skater", bones = {[bone] = {position, rotation}}} or nil,
    // weight): the whole board drawn with its deck's mount there, `weight` of the way from where the game has it, for
    // 0.3 s; nil ends it. `bones`: bones under the mount (3 to 15) placed in their parent's frame meanwhile.
    static int board_mount(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.mount");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).board_mount(plugin.id(), std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::BoardMount mount;
        lua_getfield(L, 1, "position");
        mount.position = position_of(L, lua_gettop(L), "a mount's position");
        lua_pop(L, 1);
        lua_getfield(L, 1, "rotation");
        if (!lua_isnil(L, -1)) mount.rotation = quaternion_at(L, lua_gettop(L));
        lua_pop(L, 1);
        lua_getfield(L, 1, "relative_to");
        const std::string frame = lua_isnil(L, -1) ? "world" : luaL_checkstring(L, -1);
        lua_pop(L, 1);
        if (frame != "world" && frame != "skater") luaL_argerror(L, 1, "relative_to is \"world\" or \"skater\"");
        mount.with_skater = frame == "skater";
        // (Under the skater it is a place about his body; in the world, anywhere a board's bone may be.)
        const double reach = std::sqrt(double{mount.position[0]} * mount.position[0] + double{mount.position[1]} * mount.position[1] +
                                     double{mount.position[2]} * mount.position[2]);
        if (mount.with_skater && reach > 20) luaL_argerror(L, 1, "a mount under the skater is within 20 m of him");
        lua_getfield(L, 1, "bones");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int bones = lua_gettop(L);
            lua_pushnil(L);
            while (lua_next(L, bones) != 0) {
                Game::BoardMount::Bone bone;
                const double index = lua_isnumber(L, -2) ? lua_tonumber(L, -2) : -1;
                if (!(index >= 3 && index <= 15) || index != std::floor(index)) luaL_argerror(L, 1, "a mount's bones are numbered 3 to 15");
                bone.bone = static_cast<int>(index);
                luaL_checktype(L, -1, LUA_TTABLE);
                const int entry = lua_gettop(L);
                lua_getfield(L, entry, "position");
                if (!lua_isnil(L, -1)) {
                    bone.position = position_of(L, lua_gettop(L), "a bone's position");
                    // (In its parent's frame: a part of a board, never further from its parent than a board is long.)
                    for (const float v : *bone.position)
                        if (std::fabs(v) > 2) luaL_argerror(L, 1, "a mount's bone is within 2 m of its parent");
                }
                lua_pop(L, 1);
                lua_getfield(L, entry, "rotation");
                if (!lua_isnil(L, -1)) bone.rotation = quaternion_at(L, lua_gettop(L));
                lua_pop(L, 1);
                if (!bone.position && !bone.rotation) luaL_argerror(L, 1, "a mount's bone has a position, a rotation or both");
                mount.bones.push_back(bone);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        const double weight = luaL_optnumber(L, 2, 1);
        if (!(weight >= 0 && weight <= 1)) luaL_argerror(L, 2, "a weight is 0 to 1");
        mount.weight = static_cast<float>(weight);
        return result(L, game_of(plugin).board_mount(plugin.id(), mount));
    }
    static int board_hide(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.hide");
        // options = {others = true}: hidden from the other players too
        bool everyone = false;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            lua_getfield(L, 2, "others");
            everyone = lua_toboolean(L, -1);
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).board_hide(plugin.id(), bone_number(L, 1), everyone));
    }
    static int board_clear(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.clear");
        game_of(plugin).board_clear(plugin.id(), lua_isnoneornil(L, 1) ? -1 : bone_number(L, 1));
        return 0;
    }
    // scale(bone, size): the bone drawn this much bigger over its animation, which still turns and places
    // it; a number for every axis or a vector, 0.25 to 4 each, on this screen and to the other players
    // within the session's bone scale limit. scale(bone) ends it.
    static int board_scale(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.scale");
        const int bone = bone_number(L, 1);
        if (lua_isnoneornil(L, 2)) return result(L, game_of(plugin).board_scale(plugin.id(), bone, std::nullopt));
        Vec3 size;
        if (lua_type(L, 2) == LUA_TNUMBER) {
            const auto k = static_cast<float>(lua_tonumber(L, 2));
            size = {k, k, k};
        } else size = position_of(L, 2, "a bone's size");
        return result(L, game_of(plugin).board_scale(plugin.id(), bone, size));
    }
    // Which boards a list or a fit is for: the name of one of the mod's variants, as its folder has it, or none.
    static std::string board_variant(lua_State* L, int index) {
        return lua_isnoneornil(L, index) ? std::string{} : ascii_lower(checked_text(L, index, mods::maximum_mod_name, "a variant's name"));
    }
    // park({12, 13, 14, 15}[, variant]): these bones out of sight on every board, other players' too. While the
    // variants of the plugin's own mod are all in the game together (reskate.package.variants().together), the boards are
    // not all alike: then it is on those that have the variant named, or the one in play when none is. Each variant has a
    // list of its own, and an empty one ends it.
    static int board_park(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.park");
        const auto variant = board_variant(L, 2);
        game_of(plugin).board_park(plugin.id(), bone_list(L, 1), variant);
        return 0;
    }
    // fit({plates = bool, axle = 0.8 to 1.6}[, variant]): how the boards are fitted, for a deck model that is
    // not the game's own: the baseplates held on the deck, the wheels' spread. For the same boards as a list of
    // park's, and one for each variant too. fit(nil[, variant]) ends it.
    static int board_fit(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.fit");
        const auto variant = board_variant(L, 2);
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).board_fit(plugin.id(), std::nullopt, variant));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::BoardFit fit;
        lua_getfield(L, 1, "plates");
        fit.plates = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "axle");
        if (!lua_isnil(L, -1)) fit.axle = static_cast<float>(luaL_checknumber(L, -1));
        lua_pop(L, 1);
        return result(L, game_of(plugin).board_fit(plugin.id(), fit, variant));
    }
    // toss({bones}, {velocity, spin, ground}): a piece of the board comes off and falls.
    static int board_toss(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.toss");
        auto bones = bone_list(L, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "velocity");
        const auto velocity = position_of(L, lua_gettop(L), "the piece's velocity");
        lua_pop(L, 1);
        lua_getfield(L, 2, "spin");
        const auto spin = lua_isnil(L, -1) ? Vec3{} : position_of(L, lua_gettop(L), "the piece's spin");
        lua_pop(L, 1);
        lua_getfield(L, 2, "ground");
        const double ground = luaL_checknumber(L, -1);
        lua_pop(L, 1);
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).board_toss(plugin.id(), std::move(bones), velocity, spin, static_cast<float>(ground)));
    }
    // ---- board parameters: the shader values of a part of the local board (board_material.h) ---------------
    static constexpr std::array<std::string_view, 4> board_parts{"deck", "grip", "trucks", "wheels"};
    // The two colours known by what they colour (board_material.h graphic_colour and base_colour).
    static constexpr std::array<std::pair<std::string_view, std::uint64_t>, 2> named_board_parameters{{
        {"graphic", 0x873f48af36e50d59ULL}, {"base", 0x8c46cd354b18a9e2ULL}}};
    static int board_part(lua_State* L, int index) {
        const std::string_view name = luaL_checkstring(L, index);
        for (std::size_t i = 0; i < board_parts.size(); ++i)
            if (name == board_parts[i]) return static_cast<int>(i);
        luaL_argerror(L, index, "a part is \"deck\", \"grip\", \"trucks\" or \"wheels\"");
        return 0;
    }
    // Preview material access needs the room permission as well as board, and never selects an actor by pointer.
    static int board_parameter_scopes(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.parameter_scopes");
        lua_createtable(L, 2, 0);
        lua_pushstring(L, "gameplay"); lua_rawseti(L, -2, 1);
        lua_pushstring(L, "preview"); lua_rawseti(L, -2, 2);
        return 1;
    }
    static bool board_preview(lua_State* L, Plugin& plugin, int index) {
        if (lua_isnoneornil(L, index)) return false;
        const std::string_view scope = luaL_checkstring(L, index);
        if (scope == "gameplay") return false;
        if (scope != "preview") luaL_argerror(L, index, "scope is \"gameplay\" or \"preview\"");
        need(L, plugin, "room", "preview board parameters");
        return true;
    }
    static std::uint64_t board_parameter_key(lua_State* L, int index) {
        std::size_t length{};
        const char* text = luaL_checklstring(L, index, &length);
        for (const auto& [name, key] : named_board_parameters)
            if (std::string_view(text, length) == name) return key;
        std::uint64_t key{};
        const auto [end, error] = std::from_chars(text, text + length, key, 16);
        if (length != 16 || error != std::errc{} || end != text + length) luaL_argerror(L, index, "a key is 16 hex digits, \"graphic\" or \"base\"");
        return key;
    }
    // Scope defaults to gameplay; preview requires room permission and the observed preview item's own declarations.
    // parameters(part [, scope]): {{key = "873f48af36e50d59", name = "graphic", type = "colour", value = {r, g, b}}, ...}
    // as the part's material holds them now, or nil without a board. A number's value is a number, an
    // integer's an integer, a switch's true or false. A colour or a number the equipped item's mod
    // declares (reskate-materials.json) that the material does not hold yet comes with inherited =
    // true and its shader's default as its value; set_parameter adds a declared colour.
    static int board_parameters(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.parameters");
        const auto found = game_of(plugin).board_parameters(board_part(L, 1), board_preview(L, plugin, 2));
        if (!found) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, static_cast<int>(found->size()), 0);
        int at = 0;
        for (const auto& p : *found) {
            lua_createtable(L, 0, 4);
            const auto key = std::format("{:016x}", p.key);
            lua_pushlstring(L, key.data(), key.size());
            lua_setfield(L, -2, "key");
            for (const auto& [name, known] : named_board_parameters)
                if (known == p.key) {
                    lua_pushlstring(L, name.data(), name.size());
                    lua_setfield(L, -2, "name");
                }
            lua_pushlstring(L, p.type.data(), p.type.size());
            lua_setfield(L, -2, "type");
            if (p.type == "colour") {
                lua_createtable(L, 0, 3);
                const char* channels[] = {"r", "g", "b"};
                for (std::size_t c = 0; c < 3; ++c) {
                    lua_pushnumber(L, p.value[c]);
                    lua_setfield(L, -2, channels[c]);
                }
                lua_setfield(L, -2, "value");
            } else if (p.type == "number") {
                lua_pushnumber(L, p.value[0]);
                lua_setfield(L, -2, "value");
            } else if (p.type == "integer") {
                lua_pushinteger(L, p.integer);
                lua_setfield(L, -2, "value");
            } else if (p.type == "switch") {
                lua_pushboolean(L, p.integer != 0);
                lua_setfield(L, -2, "value");
            }
            if (p.inherited) {
                lua_pushboolean(L, 1);
                lua_setfield(L, -2, "inherited");
            }
            lua_rawseti(L, -2, ++at);
        }
        return 1;
    }
    // set_parameter(part, key, value [, scope]): a colour {r, g, b} (0 to 1) or a number held on the part until
    // cleared, on this screen; an integer or a switch is only read. A colour the equipped item's mod
    // declares is added to the material and goes back to its declared default when let go, or when
    // that item is no longer on the board.
    static int board_set_parameter(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.set_parameter");
        const int part = board_part(L, 1);
        const auto key = board_parameter_key(L, 2);
        std::array<float, 3> value{};
        bool colour{};
        if (lua_type(L, 3) == LUA_TTABLE) {
            colour = true;
            const char* channels[] = {"r", "g", "b"};
            for (std::size_t c = 0; c < 3; ++c) {
                lua_getfield(L, 3, channels[c]);
                if (!lua_isnumber(L, -1)) luaL_argerror(L, 3, "a colour is {r, g, b}, each 0 to 1");
                value[c] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        } else {
            value[0] = static_cast<float>(luaL_checknumber(L, 3));
        }
        if (!std::all_of(value.begin(), value.end(), [](float v) { return std::isfinite(v); })) luaL_argerror(L, 3, "a value is finite");
        return result(L, game_of(plugin).board_set_parameter(plugin.id(), part, key, value, colour, board_preview(L, plugin, 4)));
    }
    // clear_parameter([part [, key [, scope]]]): what the plugin holds there put back (every part, every key).
    static int board_clear_parameter(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "board", "reskate.board.clear_parameter");
        const int part = lua_isnoneornil(L, 1) ? -1 : board_part(L, 1);
        std::optional<std::uint64_t> key;
        if (!lua_isnoneornil(L, 2)) key = board_parameter_key(L, 2);
        game_of(plugin).board_clear_parameter(plugin.id(), part, key, board_preview(L, plugin, 3));
        return 0;
    }
    // ---- outfit ------------------------------------------------------------------------------------------
    // set(slot, item, {placement = {...}, covers = bool}): the item worn over the outfit in that slot.
    static int outfit_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "outfit", "reskate.outfit.set");
        const auto slot = checked_text(L, 1, 48, "a slot's name");
        const auto item = checked_text(L, 2, 200, "an item's name");
        // Only the face and skin layers, eyewear and hand wear (Extension/Skater/outfit_overlay.h): the
        // game has no menu for hand wear, so a camera or a glove a plugin puts in the hand goes there.
        std::string lowered = slot;
        for (auto& c : lowered) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        if (lowered.find("tattoo") == std::string::npos && lowered.find("moles") == std::string::npos && lowered.find("eyewear") == std::string::npos &&
            lowered.find("hand") == std::string::npos)
            return result(L, "only tattoo, moles, eyewear and hand wear slots");
        std::vector<float> placement;
        bool covers{};
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "covers");
            covers = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            lua_getfield(L, 3, "placement");
            if (!lua_isnil(L, -1)) {
                luaL_checktype(L, -1, LUA_TTABLE);
                const int count = lua_objlen(L, -1);
                if (count > 8) luaL_error(L, "a placement is at most 8 numbers");
                for (int i = 1; i <= count; ++i) {
                    lua_rawgeti(L, -1, i);
                    placement.push_back(static_cast<float>(luaL_checknumber(L, -1)));
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).outfit_set(plugin.id(), slot, item, std::move(placement), covers));
    }
    static int outfit_clear(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "outfit", "reskate.outfit.clear");
        game_of(plugin).outfit_clear(plugin.id(), lua_isnoneornil(L, 1) ? std::string{} : checked_text(L, 1, 48, "a slot's name"));
        return 0;
    }
    // find(ending): the installed item whose name ends so (any case), or nil.
    static int outfit_find(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "outfit", "reskate.outfit.find");
        const auto name = game_of(plugin).outfit_find(checked_text(L, 1, 200, "an item's name"));
        if (name.empty()) lua_pushnil(L);
        else lua_pushlstring(L, name.data(), name.size());
        return 1;
    }
    static int outfit_slots(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "outfit", "reskate.outfit.slots");
        const auto slots = game_of(plugin).outfit_slots();
        lua_createtable(L, static_cast<int>(slots.size()), 0);
        for (std::size_t i = 0; i < slots.size(); ++i) {
            lua_createtable(L, 0, 3);
            lua_pushlstring(L, slots[i].name.data(), slots[i].name.size());
            lua_setfield(L, -2, "slot");
            lua_pushlstring(L, slots[i].item.data(), slots[i].item.size());
            lua_setfield(L, -2, "item");
            lua_createtable(L, static_cast<int>(slots[i].parameters.size()), 0);
            for (std::size_t k = 0; k < slots[i].parameters.size(); ++k) {
                lua_pushnumber(L, std::isfinite(slots[i].parameters[k]) ? slots[i].parameters[k] : 0.0f);
                lua_rawseti(L, -2, static_cast<int>(k + 1));
            }
            lua_setfield(L, -2, "parameters");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    // stand_ins({pick = "first" | "random", parts = "both" | "skater" | "board", items = {...}, exclude = {...}, seed = n}):
    // what this PC shows in place of other players' items it does not have (their cosmetics mods).
    // No items: every installed item that fits the slot. exclude: never these (names, "*" for any run
    // of characters; up to 4096 names, 64 of them with a "*"), though a player who really wears one still shows it. Never a paid store item. stand_ins(nil): the
    // game's defaults again. Only what you see changes. true, or false and why not.
    static int outfit_stand_ins(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "outfit.stand_ins", "reskate.outfit.stand_ins");
        std::optional<Game::StandIns> wanted;
        if (!lua_isnoneornil(L, 1)) {
            luaL_checktype(L, 1, LUA_TTABLE);
            Game::StandIns s;
            const auto word = [&](const char* field, std::initializer_list<const char*> choices) -> int {
                lua_getfield(L, 1, field);
                int chosen = 0;
                if (!lua_isnil(L, -1)) {
                    if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "%s is a word", field);
                    const std::string_view value = lua_tostring(L, -1);
                    chosen = -1;
                    int at = 0;
                    for (const auto* choice : choices) {
                        if (value == choice) chosen = at;
                        ++at;
                    }
                    if (chosen < 0) luaL_error(L, "%s is not one this knows", field);
                }
                lua_pop(L, 1);
                return chosen;
            };
            s.random = word("pick", {"first", "random"}) == 1;
            s.parts = word("parts", {"both", "skater", "board"});
            lua_getfield(L, 1, "seed");
            if (!lua_isnil(L, -1)) {
                if (!lua_isnumber(L, -1)) luaL_error(L, "seed is a number");
                const double seed = lua_tonumber(L, -1);
                if (!(seed >= 0 && seed <= 4294967295.0)) luaL_error(L, "seed is 0 to 4294967295");
                s.seed = static_cast<std::uint32_t>(seed);
            }
            lua_pop(L, 1);
            // A list of at most `limit` item names (exclude: with "*" for any run of characters).
            const auto names = [&](const char* field, std::size_t limit, std::vector<std::string>& out) {
                lua_getfield(L, 1, field);
                if (!lua_isnil(L, -1)) {
                    if (!lua_istable(L, -1)) luaL_error(L, "%s is a list of item names", field);
                    const int count = lua_objlen(L, -1);
                    if (count > static_cast<int>(limit)) luaL_error(L, "%s has at most %d names", field, static_cast<int>(limit));
                    for (int i = 1; i <= count; ++i) {
                        lua_rawgeti(L, -1, i);
                        std::size_t length = 0;
                        const char* item = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;
                        if (!item || !length || length > multiplayer::max_cosmetic_asset || (length == 1 && *item == '*'))
                            luaL_error(L, "%s is a list of item names", field);
                        out.emplace_back(item, length);
                        lua_pop(L, 1);
                    }
                }
                lua_pop(L, 1);
            };
            names("items", multiplayer::stand_ins::max_items, s.items);
            names("exclude", multiplayer::stand_ins::max_exclude_names, s.exclude);
            // Rules with a "*" are matched against every candidate, so few of them; plain names are looked up.
            if (const auto stars = std::count_if(s.exclude.begin(), s.exclude.end(),
                                                 [](const std::string& rule) { return rule.find('*') != std::string::npos; });
                stars > static_cast<std::ptrdiff_t>(multiplayer::stand_ins::max_exclude))
                luaL_error(L, "exclude has at most %d names with \"*\"", static_cast<int>(multiplayer::stand_ins::max_exclude));
            wanted = std::move(s);
        }
        // Every change dresses the players you see again, which is heavy: not every frame.
        if (!within(plugin.services_.now_ms(), plugin.control_second_, plugin.controls_, Plugin::control_budget)) return result(L, "asked more than 20 times in a second");
        return result(L, game_of(plugin).outfit_stand_ins(plugin.id(), std::move(wanted)));
    }
    static int outfit_status(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "outfit", "reskate.outfit.status");
        const auto status = game_of(plugin).outfit_status();
        lua_pushlstring(L, status.data(), status.size());
        return 1;
    }
    // ---- audio --------------------------------------------------------------------------------------------
    static std::size_t wave_bytes(const Wave& wave) { return wave.samples.size() * sizeof(std::int16_t); }
    // A plugin plays any number of different waves over a run, but holds at most limits_.sounds of
    // them and limits_.sound_bytes together. To make room it lets go of the wave played longest ago
    // that no sound plays now: a playing voice holds its own reference, so a use count of 1 is only
    // this cache's. References are only taken on the plugin's thread, so a 1 read here stays 1.
    static std::shared_ptr<const Wave> wave_at(lua_State* L, Plugin& plugin, const std::string& path) {
        if (const auto found = plugin.waves_.find(path); found != plugin.waves_.end()) {
            found->second.played = ++plugin.wave_plays_;
            return found->second.wave;
        }
        const Plugin::Untimed untimed{plugin}; // reading and decoding it (Plugin::Untimed)
        std::string error;
        const auto bytes = read_package_file(package_file(L, plugin, path), 8u << 20, error);
        if (bytes.empty()) luaL_error(L, "the sound %s cannot be read: %s", path.c_str(), error.empty() ? "it is empty" : error.c_str());
        auto wave = decode_wave(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()), 30, error);
        if (!wave) luaL_error(L, "the sound %s cannot be played: %s", path.c_str(), error.c_str());
        if (const auto why = hold_wave(plugin, path, wave); !why.empty()) luaL_error(L, "%s", why.c_str());
        return wave;
    }
    // The wave into the plugin's own, letting go of others as wave_at says; empty, or why not.
    static std::string hold_wave(Plugin& plugin, const std::string& path, const std::shared_ptr<const Wave>& wave) {
        const auto size = wave_bytes(*wave);
        while (plugin.waves_.size() >= plugin.limits_.sounds || plugin.wave_bytes_ + size > plugin.limits_.sound_bytes) {
            auto oldest = plugin.waves_.end();
            for (auto it = plugin.waves_.begin(); it != plugin.waves_.end(); ++it)
                if (it->second.wave.use_count() == 1 && (oldest == plugin.waves_.end() || it->second.played < oldest->second.played)) oldest = it;
            if (oldest == plugin.waves_.end())
                return std::format("a plugin holds at most {} different sounds ({} MB) at once, and all it holds are playing", plugin.limits_.sounds,
                                   plugin.limits_.sound_bytes >> 20);
            plugin.wave_bytes_ -= std::min(plugin.wave_bytes_, wave_bytes(*oldest->second.wave));
            plugin.waves_.erase(oldest);
        }
        plugin.wave_bytes_ += size;
        plugin.waves_.emplace(path, Plugin::CachedWave{wave, ++plugin.wave_plays_});
        return {};
    }
    // ---- preloads ----------------------------------------------------------------------------------------
    // preload(path, fn): a clip (animation) or sound (audio) in the plugin's own package read and
    // decoded on a thread of its own, so play, sample and info find it held instead of reading it
    // in the call that wants it (on a hard disk that read can take longer than a tick allows).
    // fn(ok, why) comes in a later tick, once it's held or can't be. One held already is not read
    // again (fn still comes, next tick), and a path being read is read once. False and why with
    // limits_.preloads reads going on.
    static int preload(lua_State* L, Plugin& plugin, bool sound) {
        const auto path = checked_text(L, 1, 200, sound ? "a sound" : "a clip");
        if (!lua_isnoneornil(L, 2)) luaL_checktype(L, 2, LUA_TFUNCTION);
        if (sound ? path == "motor" : (path.starts_with("game:") || path.starts_with("data:") || path.starts_with("rec:") ||
                                       path.starts_with("clip:") || path.starts_with("edit:")))
            luaL_error(L, "%s: only a file in the plugin's own package is preloaded", path.c_str());
        const auto file = package_file(L, plugin, path);
        if (plugin.preloads_.size() >= plugin.limits_.preloads)
            return result(L, std::format("it reads {} clips and sounds already", plugin.limits_.preloads));
        std::shared_ptr<Plugin::Preloaded> job;
        for (const auto& going : plugin.preloads_)
            if (going.sound == sound && going.path == path) job = going.result;
        if (!job) {
            job = std::make_shared<Plugin::Preloaded>();
            if (sound ? plugin.waves_.contains(path) : plugin.clips_.contains(path)) {
                job->done = true;
            } else {
                // Each on a thread of its own, as net.http's requests are: it holds only the job.
                std::thread([file, sound, most = plugin.limits_.clip_bytes, job] {
                    std::string error;
                    const auto bytes = read_package_file(file, 8u << 20, error);
                    if (bytes.empty()) {
                        job->error = "it cannot be read: " + (error.empty() ? std::string("it is empty") : error);
                    } else if (sound) {
                        job->wave = decode_wave(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()), 30, error);
                        if (!job->wave) job->error = "it cannot be played: " + error;
                    } else {
                        job->clip = decode_clip(bytes, most, error);
                        if (!job->clip) job->error = "it " + error;
                    }
                    job->done.store(true, std::memory_order_release);
                }).detach();
            }
        }
        int callback = 0;
        if (!lua_isnoneornil(L, 2)) {
            lua_pushvalue(L, 2);
            callback = lua_ref(L, -1);
            lua_pop(L, 1);
        }
        plugin.preloads_.push_back({path, sound, callback, std::move(job)});
        lua_pushboolean(L, 1);
        return 1;
    }
    static int animation_preload(lua_State* L) { return preload(L, animating(L, "reskate.animation.preload"), false); }
    static int audio_preload(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio", "reskate.audio.preload");
        return preload(L, plugin, true);
    }
    // The reads that are done, in the order they were asked for: into clips_ or waves_ (under their
    // limits), then each one's fn(ok, why).
    static void deliver(Plugin& plugin) {
        while (plugin.state_ == State::running) {
            const auto done = std::find_if(plugin.preloads_.begin(), plugin.preloads_.end(),
                                           [](const Plugin::Preload& p) { return p.result->done.load(std::memory_order_acquire); });
            if (done == plugin.preloads_.end()) return;
            const auto taken = std::move(*done);
            plugin.preloads_.erase(done);
            auto& job = *taken.result;
            std::string why;
            if (taken.sound ? plugin.waves_.contains(taken.path) : plugin.clips_.contains(taken.path)) {
                // Held already: read in the meantime, or by an earlier preload of the same path.
            } else if (!job.error.empty()) {
                why = job.error;
            } else if (taken.sound && job.wave) {
                why = hold_wave(plugin, taken.path, std::exchange(job.wave, nullptr)); // (only the cache holds it now)
            } else if (!taken.sound && job.clip) {
                if (plugin.clip_bytes_ + pose_bytes(*job.clip) > plugin.limits_.clip_bytes) {
                    why = std::format("a plugin's clips hold at most {} MB of poses", plugin.limits_.clip_bytes >> 20);
                } else {
                    plugin.clip_bytes_ += pose_bytes(*job.clip);
                    plugin.clips_.emplace(taken.path, std::exchange(job.clip, nullptr));
                }
            }
            if (!taken.callback) continue;
            lua_getref(plugin.L_, taken.callback);
            lua_unref(plugin.L_, taken.callback);
            lua_pushboolean(plugin.L_, why.empty());
            if (why.empty()) lua_pushnil(plugin.L_);
            else lua_pushlstring(plugin.L_, why.data(), why.size());
            plugin.call(2, "its preload callback", plugin.limits_.call_ms);
        }
    }
    // volume, pitch, range, throttle, speed, loop, position (a vector, "skater", or "listener": at
    // the camera itself, as loud as its volume wherever the camera is, for the player's own sounds).
    static void sound_options(lua_State* L, int index, SoundStart* start, SoundChange* change) {
        if (lua_isnoneornil(L, index)) return;
        luaL_checktype(L, index, LUA_TTABLE);
        const auto number = [&](const char* name, float least, float most, auto&& set) {
            lua_getfield(L, index, name);
            if (!lua_isnil(L, -1)) {
                const double v = luaL_checknumber(L, -1);
                if (!(v >= least && v <= most)) luaL_error(L, "%s is %g to %g", name, static_cast<double>(least), static_cast<double>(most));
                set(static_cast<float>(v));
            }
            lua_pop(L, 1);
        };
        number("volume", 0, 1, [&](float v) { if (start) start->volume = v; else change->volume = v; });
        number("pitch", 0.25f, 4, [&](float v) { if (start) start->pitch = v; else change->pitch = v; });
        number("range", 1, 500, [&](float v) { if (start) start->range = v; else change->range = v; });
        number("throttle", 0, 1, [&](float v) { if (start) start->throttle = v; else change->throttle = v; });
        number("speed", 0, 200, [&](float v) { if (start) start->speed = v; else change->speed = v; });
        if (start) {
            lua_getfield(L, index, "loop");
            start->loop = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        lua_getfield(L, index, "position");
        if (!lua_isnil(L, -1)) {
            std::optional<Vec3> at;
            const std::string_view word = lua_isstring(L, -1) ? std::string_view(lua_tostring(L, -1)) : std::string_view{};
            const bool listener = word == "listener";
            if (listener || word == "skater") at = std::nullopt;
            else at = position_of(L, lua_gettop(L), "a sound's position");
            if (start) start->position = at, start->listener = listener;
            else change->position = at, change->listener = listener;
        }
        lua_pop(L, 1);
    }
    // play(path or "motor", options): a sound in the game where it is, or at the skater; its id. A path is a WAVE or an Ogg
    // Vorbis file in the plugin's package; `stream = true` plays a long one (16-bit if a WAVE) from disk as music.
    static int audio_play(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio", "reskate.audio.play");
        const auto what = checked_text(L, 1, 200, "a sound");
        SoundStart start;
        sound_options(L, 2, &start, nullptr);
        bool stream = false;
        if (lua_istable(L, 2)) {
            lua_getfield(L, 2, "stream");
            if (!lua_isnil(L, -1)) stream = luaL_checkboolean(L, -1) != 0;
            lua_pop(L, 1);
            lua_getfield(L, 2, "clear");
            if (!lua_isnil(L, -1)) start.clear = luaL_checkboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        if (stream && what == "motor") luaL_error(L, "a stream plays a packaged music file");
        if ((stream || start.clear) && start.position) luaL_error(L, "direct audio plays at the listener");
        if (start.clear && what == "motor") luaL_error(L, "clear playback requires a packaged sound");
        if (!stream && what != "motor") start.wave = wave_at(L, plugin, what);
        if (!within(plugin.services_.now_ms(), plugin.wave_second_, plugin.wave_starts_, 60)) return result(L, "more than 60 sounds in a second");
        if (stream || start.clear) {
            const auto seconds = [&](const char* key) -> std::optional<double> {
                lua_getfield(L, 2, key);
                std::optional<double> value;
                if (!lua_isnil(L, -1)) {
                    const double n = luaL_checknumber(L, -1);
                    if (!(n >= 0 && n <= 1200)) luaL_error(L, "%s must be between 0 and 1200 seconds", key);
                    value = n;
                }
                lua_pop(L, 1);
                return value;
            };
            const auto from = seconds(stream ? "loop_from" : "from"), length = seconds(stream ? "loop_length" : "length");
            if (stream) {
                if ((from || length) && !start.loop) luaL_error(L, "loop points require loop=true");
                std::string why;
                start.stream = open_stream_wave(package_file(L, plugin, what), why);
                if (!start.stream) return result(L, why);
            }
            if (!stream || from || length) {
                const auto rate = stream ? start.stream->rate : wave_rate;
                const auto frames = static_cast<std::uint32_t>(stream ? start.stream->frames() : start.wave->samples.size());
                const auto at = static_cast<std::uint32_t>(std::llround(from.value_or(0) * rate));
                if (at >= frames) return result(L, "range starts outside the sound");
                const auto count = length ? static_cast<std::uint32_t>(std::llround(*length * rate)) : frames - at;
                if (!count || count > frames - at) return result(L, "range length is outside the sound");
                (stream ? start.music_loop : start.sample_range) = {at, count};
            }
            start.listener = true;
        }
        const auto id = game_of(plugin).play_sound(plugin.id(), std::move(start));
        if (!id) return result(L, stream ? "no music voice available" : "it plays 128 sounds already, or there is no level");
        lua_pushnumber(L, static_cast<double>(id));
        return 1;
    }
    static std::uint64_t sound_id(lua_State* L, int index) {
        const double id = luaL_checknumber(L, index);
        if (!(id >= 1 && id < 9007199254740992.0) || id != std::floor(id)) luaL_argerror(L, index, "not a sound's id");
        return static_cast<std::uint64_t>(id);
    }
    static int audio_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio", "reskate.audio.set");
        const auto id = sound_id(L, 1);
        SoundChange change;
        sound_options(L, 2, nullptr, &change);
        lua_pushboolean(L, game_of(plugin).change_sound(plugin.id(), id, change));
        return 1;
    }
    static int audio_stop(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio", "reskate.audio.stop");
        game_of(plugin).stop_sound(plugin.id(), sound_id(L, 1));
        return 0;
    }
    static int audio_playing(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio", "reskate.audio.playing");
        lua_pushboolean(L, game_of(plugin).sound_playing(plugin.id(), sound_id(L, 1)));
        return 1;
    }
    // audio.ambience(on): false keeps the game's own background sounds quiet (the city's and the parks' hum and wind, water,
    // weather, what is placed in the world to be heard), as long as any plugin asks: for a place of the plugin's own that
    // should not sound like the city. Music, voices, menus, skaters and boards, and what plugins play, sound as they did, and
    // the player's sound settings are left alone. It goes and comes over about half a second; true gives them back, and a
    // plugin's ask goes when it stops. True, or false and why not: whether the game's sounds were found is known a moment
    // after the first ask, so one that has to know asks again. (They are looked for as long as quiet is asked for.)
    static int audio_ambience(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio", "reskate.audio.ambience");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        return result(L, game_of(plugin).ambience_sounds(plugin.id(), lua_toboolean(L, 1) != 0));
    }
    // ---- server: what only the session's authority does ----------------------------------------------
    static Plugin& authority(lua_State* L, const char* what, const char* permission = "server") {
        auto& plugin = plugin_of(L);
        need(L, plugin, permission, what);
        if (!plugin.services_.authority())
            luaL_error(L, "%s is for the plugin's server copy (reskate.side is \"server\": \"side\" \"server\" or \"both\" in reskate-plugin.json)", what);
        if (!within(plugin.services_.now_ms(), plugin.server_second_, plugin.server_calls_, 20)) luaL_error(L, "more than 20 server calls in a second");
        return plugin;
    }
    static int server_kick(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.kick");
        const auto player = player_id(L, 1, "not a player");
        const auto why = lua_isnoneornil(L, 2) ? std::string{} : checked_text(L, 2, 120, "why");
        return result(L, game_of(plugin).kick(player, why));
    }
    static int server_say(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.say");
        const auto text = checked_text(L, 1, 200, "a chat line");
        if (text.empty() || text.front() == '/') luaL_argerror(L, 1, "a chat line, not empty and not a / command");
        const double now = plugin.services_.now_ms();
        if (now - plugin.chat_at_ < 1000) return result(L, "one line a second");
        plugin.chat_at_ = now;
        return result(L, game_of(plugin).announce(plugin.channel_name(), text));
    }
    static int server_tell(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.tell");
        const auto player = player_id(L, 1, "not a player");
        const auto text = checked_text(L, 2, 200, "a chat line");
        if (text.empty()) luaL_argerror(L, 2, "a chat line, not empty");
        return result(L, game_of(plugin).tell(plugin.channel_name(), player, text));
    }
    static int server_move(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.move");
        const auto player = player_id(L, 1, "not a player");
        return result(L, game_of(plugin).move_player(player, position_of(L, 2, "where the player goes")));
    }
    static int server_ban(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.ban");
        return result(L, game_of(plugin).ban(player_id(L, 1, "not a player")));
    }
    static int server_unban(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.unban");
        return result(L, game_of(plugin).unban(player_id(L, 1, "not a player")));
    }
    // ---- cards and polls on players' screens ---------------------------------------------------------
    // Who a card or poll is for: "all" (empty: everyone on the server), one player (an id or a player
    // table) or a list of them, 1 to 128.
    static std::vector<std::uint64_t> players_of(lua_State* L, int index) {
        if (lua_isstring(L, index) && std::string_view(lua_tostring(L, index)) == "all") return {};
        if (!lua_istable(L, index)) return {player_id(L, index, "not a player")};
        lua_getfield(L, index, "id");
        const bool one = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (one) return {player_id(L, index, "not a player")};
        const int count = lua_objlen(L, index);
        if (count < 1 || count > 128) luaL_argerror(L, index, "a player, a list of 1 to 128 players, or \"all\"");
        std::vector<std::uint64_t> players;
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, index, i);
            const auto id = player_id(L, lua_gettop(L), "not a player");
            if (std::find(players.begin(), players.end(), id) == players.end()) players.push_back(id);
            lua_pop(L, 1);
        }
        return players;
    }
    // As the roster carries an announcement and a vote (Extension/Multiplayer/Net/protocol.h:
    // max_vote_label, max_vote_answers, max_vote_answer).
    static constexpr std::size_t card_text = 120, poll_answers = 6, poll_answer = 48;
    static std::string line_of(lua_State* L, int index, std::size_t most, const char* what) {
        auto text = checked_text(L, index, most, what);
        if (text.empty()) luaL_error(L, "%s is empty", what);
        return text;
    }
    // server.card(players, text, seconds?): up for 1 to 60 s (none: long enough to read).
    static int server_card(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.card");
        const auto players = players_of(L, 1);
        const auto text = line_of(L, 2, card_text, "a card's text");
        const auto seconds = lua_isnoneornil(L, 3) ? 0 : luaL_checkinteger(L, 3);
        if (!lua_isnoneornil(L, 3) && (seconds < 1 || seconds > 60)) luaL_argerror(L, 3, "seconds, 1 to 60 (none: long enough to read)");
        return result(L, game_of(plugin).server_card(plugin.id(), players, text, static_cast<unsigned>(seconds)));
    }
    // server.poll(players, question, answers, {seconds}?): the poll's id, or nil and why. 2 to 6
    // answers; it runs 5 to 300 s (none: the server's poll time).
    static int server_poll(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.poll");
        const auto players = players_of(L, 1);
        const auto question = line_of(L, 2, card_text, "a poll's question");
        luaL_checktype(L, 3, LUA_TTABLE);
        const int count = lua_objlen(L, 3);
        if (count < 2 || count > static_cast<int>(poll_answers)) luaL_argerror(L, 3, "2 to 6 answers");
        std::vector<std::string> answers;
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, 3, i);
            answers.push_back(line_of(L, lua_gettop(L), poll_answer, "a poll's answer"));
            lua_pop(L, 1);
        }
        lua_Integer seconds = 0;
        if (!lua_isnoneornil(L, 4)) {
            luaL_checktype(L, 4, LUA_TTABLE);
            if (lua_getfield(L, 4, "seconds") != LUA_TNIL) {
                seconds = luaL_checkinteger(L, -1);
                if (seconds < 5 || seconds > 300) luaL_argerror(L, 4, "seconds, 5 to 300 (none: the server's poll time)");
            }
            lua_pop(L, 1);
        }
        std::uint32_t id = 0;
        if (const auto why = game_of(plugin).server_poll(plugin.id(), players, question, answers, static_cast<unsigned>(seconds), id); !why.empty())
            return failed(L, why);
        lua_pushnumber(L, static_cast<double>(id));
        return 1;
    }
    static int server_poll_close(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.poll_close");
        const double id = luaL_checknumber(L, 1);
        if (!(id >= 1 && id <= 4294967295.0) || id != std::floor(id)) luaL_argerror(L, 1, "a poll's id");
        return result(L, game_of(plugin).server_poll_close(plugin.id(), static_cast<std::uint32_t>(id)));
    }
    // ---- hiding a player from others ----------------------------------------------------------------
    // server.hide(target, viewers, {skater, name, voice, sound}?): each true unless said. The name
    // goes with the skater (a game has no skater without its player); without them, only the voice
    // and/or the sound is held back.
    static int server_hide(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.hide");
        const auto target = player_id(L, 1, "not a player");
        if (lua_isnoneornil(L, 2)) luaL_argerror(L, 2, "who they are hidden from: a player, a list of players, or \"all\"");
        const auto viewers = players_of(L, 2);
        Game::Hiding what;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            std::optional<bool> skater, name, voice, sound;
            lua_pushnil(L);
            while (lua_next(L, 3)) {
                const std::string_view key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "";
                auto* field = key == "skater" ? &skater : key == "name" ? &name : key == "voice" ? &voice : key == "sound" ? &sound : nullptr;
                if (!field) luaL_argerror(L, 3, "only skater, name, voice and sound");
                if (!lua_isboolean(L, -1)) luaL_argerror(L, 3, "skater, name, voice and sound are true or false");
                *field = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
            }
            if (skater && name && *skater != *name) luaL_argerror(L, 3, "the name goes with the skater: both true or both false");
            what.skater = skater.value_or(name.value_or(true));
            what.voice = voice.value_or(true);
            what.sound = sound.value_or(true);
            if (what.skater && (!what.voice || !what.sound)) luaL_argerror(L, 3, "a hidden skater's voice and sound are hidden too");
            if (!what.skater && !what.voice && !what.sound) luaL_argerror(L, 3, "nothing to hide: the skater, the voice or the sound");
        }
        return result(L, game_of(plugin).server_hide(plugin.id(), target, viewers, what));
    }
    // server.unhide(target, viewers?): shown again to them (none: to everyone this plugin hid them from).
    static int server_unhide(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.unhide");
        const auto target = player_id(L, 1, "not a player");
        const auto viewers = lua_isnoneornil(L, 2) ? std::vector<std::uint64_t>{} : players_of(L, 2);
        return result(L, game_of(plugin).server_unhide(plugin.id(), target, viewers));
    }
    // ---- server.parks: a dedicated server's park mods -----------------------------------------------
    // parks(): {name, map, here (fits the map running now), spawned, objects, minutes_left}[];
    // park_spawn(name, minutes?): for that long (1-1440), or until removed; park_remove(name).
    static std::string park_name(lua_State* L, int index) {
        const std::string name = luaL_checkstring(L, index);
        const bool ok = !name.empty() && name.size() <= 16 && std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
        if (!ok) luaL_argerror(L, index, "a park mod's name: 1 to 16 of a-z 0-9 - _");
        return name;
    }
    static int server_parks(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.parks", "server.parks");
        const auto parks = game_of(plugin).server_parks();
        lua_createtable(L, static_cast<int>(parks.size()), 0);
        for (std::size_t i = 0; i < parks.size(); ++i) {
            const auto& p = parks[i];
            lua_createtable(L, 0, 6);
            lua_pushlstring(L, p.name.data(), p.name.size());
            lua_setfield(L, -2, "name");
            lua_pushlstring(L, p.map.data(), p.map.size());
            lua_setfield(L, -2, "map");
            lua_pushboolean(L, p.here);
            lua_setfield(L, -2, "here");
            lua_pushboolean(L, p.spawned);
            lua_setfield(L, -2, "spawned");
            lua_pushinteger(L, static_cast<int>(p.objects));
            lua_setfield(L, -2, "objects");
            lua_pushinteger(L, static_cast<int>(p.minutes_left));
            lua_setfield(L, -2, "minutes_left");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int server_park_spawn(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.park_spawn", "server.parks");
        const auto name = park_name(L, 1);
        const auto minutes = lua_isnoneornil(L, 2) ? 0 : luaL_checkinteger(L, 2);
        if (!lua_isnoneornil(L, 2) && (minutes < 1 || minutes > 1440)) luaL_argerror(L, 2, "minutes, 1 to 1440 (none: until removed)");
        return result(L, game_of(plugin).spawn_park(plugin.id(), name, static_cast<unsigned>(minutes)));
    }
    static int server_park_remove(lua_State* L) {
        auto& plugin = authority(L, "reskate.server.park_remove", "server.parks");
        return result(L, game_of(plugin).remove_park(plugin.id(), park_name(L, 1)));
    }
    // A player's permissions: player.permissions is what the server holds for them now, read-only;
    // permissions:clone() is a copy to change; player:apply_permissions(copy) makes it theirs.
    static constexpr std::array<std::pair<const char*, bool Game::Permissions::*>, 6> permission_fields{{
        {"noclip", &Game::Permissions::noclip}, {"nobail", &Game::Permissions::nobail}, {"boosts", &Game::Permissions::boosts},
        {"tuning", &Game::Permissions::tuning}, {"objects", &Game::Permissions::objects}, {"ollies", &Game::Permissions::ollies}}};
    static void push_permissions(lua_State* L, const Game::Permissions& permissions, bool readonly) {
        lua_createtable(L, 0, static_cast<int>(permission_fields.size()));
        for (const auto& [name, field] : permission_fields) {
            lua_pushboolean(L, permissions.*field);
            lua_setfield(L, -2, name);
        }
        lua_getfield(L, LUA_REGISTRYINDEX, "reskate.permissions");
        lua_setmetatable(L, -2);
        if (readonly) lua_setreadonly(L, -1, true);
    }
    // Every permission, each true or false, and nothing else: a clone, so none is left out by mistake.
    static Game::Permissions permissions_of(lua_State* L, int index) {
        luaL_checktype(L, index, LUA_TTABLE);
        Game::Permissions permissions;
        for (const auto& [name, field] : permission_fields) {
            lua_getfield(L, index, name);
            if (!lua_isboolean(L, -1)) luaL_error(L, "permission \"%s\" must be true or false (clone the player's permissions to change them)", name);
            permissions.*field = lua_toboolean(L, -1);
            lua_pop(L, 1);
        }
        lua_pushnil(L);
        while (lua_next(L, index)) {
            const char* key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
            const bool known = key && std::any_of(permission_fields.begin(), permission_fields.end(),
                                                  [&](const auto& f) { return std::string_view(f.first) == key; });
            if (!known) luaL_error(L, "there is no permission \"%s\"", key ? key : "(not a name)");
            lua_pop(L, 1);
        }
        return permissions;
    }
    static int permissions_clone(lua_State* L) {
        push_permissions(L, permissions_of(L, 1), false);
        return 1;
    }
    static int player_apply_permissions(lua_State* L) {
        auto& plugin = authority(L, "player:apply_permissions");
        const auto player = player_id(L, 1, "not a player");
        return result(L, game_of(plugin).apply_permissions(plugin.id(), player, permissions_of(L, 2)));
    }
    // player.role: {name, rank, staff}, read-only, or nil for a player with no role.
    static int player_role(lua_State* L) {
        auto& plugin = authority(L, "player.role");
        const auto role = game_of(plugin).role(player_id(L, 1, "not a player"));
        if (!role) return 0;
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, role->name.data(), role->name.size());
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, role->rank);
        lua_setfield(L, -2, "rank");
        lua_pushboolean(L, role->staff);
        lua_setfield(L, -2, "staff");
        lua_setreadonly(L, -1, true);
        return 1;
    }
    // A player table's own names: permissions and role (read when asked, so always the server's
    // now) and apply_permissions. Anything else a player table does not have is nil.
    static int player_index(lua_State* L) {
        const char* key = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : "";
        if (std::string_view(key) == "apply_permissions") {
            lua_pushcfunction(L, player_apply_permissions, "apply_permissions");
            return 1;
        }
        if (std::string_view(key) == "role") return player_role(L);
        if (std::string_view(key) != "permissions") return 0;
        auto& plugin = authority(L, "player.permissions");
        const auto permissions = game_of(plugin).permissions(player_id(L, 1, "not a player"));
        if (!permissions) return 0;
        push_permissions(L, *permissions, true);
        return 1;
    }
    // ---- throwdowns -------------------------------------------------------------------------------------
    // host(mode, players, {max}): a drop where the skater stands for these players ("jam",
    // "spot_battle" or "skate"); it starts once they all join. One every 5 s.
    static int throwdown_host(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "throwdowns", "reskate.throwdowns.host");
        const std::string mode = luaL_checkstring(L, 1);
        const char* series = mode == "jam" || mode == "JamSession" ? "JamSession"
                           : mode == "spot_battle" || mode == "SpotBattle" ? "SpotBattle"
                           : mode == "skate" || mode == "ThrowdownSkate" ? "ThrowdownSkate" : nullptr;
        if (!series) luaL_argerror(L, 1, "a throwdown is \"jam\", \"spot_battle\" or \"skate\"");
        luaL_checktype(L, 2, LUA_TTABLE);
        std::vector<std::uint64_t> players;
        const int count = lua_objlen(L, 2);
        if (count < 1 || count > 7) luaL_argerror(L, 2, "a drop is for 1 to 7 other players");
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, 2, i);
            const auto player = player_id(L, lua_gettop(L), "not a player");
            lua_pop(L, 1);
            if (std::find(players.begin(), players.end(), player) == players.end()) players.push_back(player);
        }
        int most = 0;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "max");
            if (!lua_isnil(L, -1)) most = static_cast<int>(luaL_checkinteger(L, -1));
            lua_pop(L, 1);
            if (most != 0 && (most < 2 || most > 8)) luaL_argerror(L, 3, "max is 2 to 8 players");
        }
        const double now = plugin.services_.now_ms();
        if (now - plugin.host_at_ < 5000) return result(L, "one drop every 5 s");
        plugin.host_at_ = now;
        return result(L, game_of(plugin).host_throwdown(plugin.id(), series, std::move(players), most));
    }
    static int throwdown_cancel(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "throwdowns", "reskate.throwdowns.cancel");
        game_of(plugin).cancel_throwdown(plugin.id());
        return 0;
    }
    static int throwdown_hosting(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "throwdowns", "reskate.throwdowns.hosting");
        const auto status = game_of(plugin).throwdown_status(plugin.id());
        if (status.empty()) lua_pushnil(L);
        else lua_pushlstring(L, status.data(), status.size());
        return 1;
    }
    // mode{id, name, description, art, color, card, replaces, order, flag, cursor_height,
    // players = {min, max, default}}: the mode's card on the Throwdowns page (cloned from the stock
    // `card`: "skate", "spot" or "jam") and its native flag's preview prefab; cursor_height (metres)
    // lets its flag's placement cursor rise onto anything that high. Its setup page is the plugin's
    // `setup` document (throwdowns.ui). Again with the same id updates it.
    static int int_field(lua_State* L, int table, const char* name, int fallback) {
        lua_getfield(L, table, name);
        const int value = lua_isnil(L, -1) ? fallback : static_cast<int>(luaL_checkinteger(L, -1));
        lua_pop(L, 1);
        return value;
    }
    static int throwdown_mode(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "throwdowns", "reskate.throwdowns.mode");
        luaL_checktype(L, 1, LUA_TTABLE);
        ThrowdownMode mode;
        mode.id = text_field(L, 1, "id");
        mode.name = text_field(L, 1, "name");
        mode.description = text_field(L, 1, "description");
        mode.art = text_field(L, 1, "art");
        mode.flag = text_field(L, 1, "flag");
        mode.replaces = text_field(L, 1, "replaces");
        mode.card = text_field(L, 1, "card");
        if (mode.card.empty()) mode.card = "spot";
        mode.order = int_field(L, 1, "order", 0);
        lua_getfield(L, 1, "color");
        if (lua_isnumber(L, -1)) {
            const double c = lua_tonumber(L, -1);
            if (!(c >= 0 && c <= 4294967295.0)) luaL_argerror(L, 1, "color is 0xAABBGGRR");
            mode.color = static_cast<std::uint32_t>(c);
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "cursor_height");
        if (!lua_isnil(L, -1)) {
            const double h = luaL_checknumber(L, -1);
            if (!(h >= 0 && h <= 100000)) luaL_argerror(L, 1, "cursor_height is 0 to 100000 metres");
            mode.cursor_height = static_cast<float>(h);
        }
        lua_pop(L, 1);
        const auto stock = [](const std::string& tile) { return one_of(throwdown_cards, tile); };
        if (!mode.replaces.empty() && !stock(mode.replaces)) luaL_argerror(L, 1, "replaces is \"skate\", \"spot\" or \"jam\"");
        if (!stock(mode.card)) luaL_argerror(L, 1, "card is \"skate\", \"spot\" or \"jam\"");
        if (mode.flag.size() > 256 || mode.art.size() > 256) luaL_argerror(L, 1, "art and flag are at most 256 characters");
        // An asset path: letters, digits, _ - . and /.
        for (const char c : mode.flag)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '/' && c != '-' && c != '.')
                luaL_argerror(L, 1, "flag is an asset path: letters, digits, _, -, . and /");
        lua_getfield(L, 1, "players");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int at = lua_gettop(L);
            mode.min_players = int_field(L, at, "min", 1);
            mode.max_players = int_field(L, at, "max", 6);
            mode.players = int_field(L, at, "default", std::min(4, mode.max_players));
        }
        lua_pop(L, 1);
        return result(L, game_of(plugin).set_throwdown_mode(plugin.id(), mode));
    }
    static int throwdown_remove_mode(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "throwdowns", "reskate.throwdowns.remove_mode");
        game_of(plugin).remove_throwdown_mode(plugin.id(), luaL_checkstring(L, 1));
        return 0;
    }
    static int throwdown_state(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "throwdowns", "reskate.throwdowns.state");
        const auto t = game_of(plugin).throwdowns();
        lua_createtable(L, 0, 3);
        lua_pushboolean(L, t.active);
        lua_setfield(L, -2, "active");
        lua_pushboolean(L, t.host);
        lua_setfield(L, -2, "host");
        lua_createtable(L, static_cast<int>(t.skate.size()), 0);
        for (std::size_t i = 0; i < t.skate.size(); ++i) {
            lua_createtable(L, 0, 4);
            lua_pushlstring(L, t.skate[i].name.data(), t.skate[i].name.size());
            lua_setfield(L, -2, "name");
            lua_pushinteger(L, t.skate[i].letters);
            lua_setfield(L, -2, "letters");
            lua_pushboolean(L, t.skate[i].up);
            lua_setfield(L, -2, "up");
            lua_pushboolean(L, t.skate[i].out);
            lua_setfield(L, -2, "out");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        lua_setfield(L, -2, "skate");
        return 1;
    }
    // ---- music -------------------------------------------------------------------------------------------
    static void push_track(lua_State* L, const Track& t) {
        lua_createtable(L, 0, 7);
        lua_pushlstring(L, t.app.data(), t.app.size());
        lua_setfield(L, -2, "app");
        lua_pushlstring(L, t.title.data(), t.title.size());
        lua_setfield(L, -2, "title");
        lua_pushlstring(L, t.artist.data(), t.artist.size());
        lua_setfield(L, -2, "artist");
        lua_pushlstring(L, t.album.data(), t.album.size());
        lua_setfield(L, -2, "album");
        lua_pushboolean(L, t.playing);
        lua_setfield(L, -2, "playing");
        // (In seconds; each left out when the player does not say.)
        if (t.position) {
            lua_pushnumber(L, *t.position);
            lua_setfield(L, -2, "position");
        }
        if (t.duration) {
            lua_pushnumber(L, *t.duration);
            lua_setfield(L, -2, "duration");
        }
    }
    static int current(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music", "reskate.music.current");
        const auto t = game_of(plugin).track();
        if (!t.available) lua_pushnil(L);
        else push_track(L, t);
        return 1;
    }
    static int music(lua_State* L, const char* command) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music", "reskate.music");
        if (!within(plugin.services_.now_ms(), plugin.music_second_, plugin.musics_, 2)) return result(L, "more than 2 a second");
        return result(L, game_of(plugin).music(command));
    }
    static int play(lua_State* L) { return music(L, "play"); }
    static int pause(lua_State* L) { return music(L, "pause"); }
    static int next(lua_State* L) { return music(L, "next"); }
    // The game's own soundtrack: what it plays on the player's headphones, and a skip.
    static int game_current(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music", "reskate.music.game");
        const auto t = game_of(plugin).game_track();
        if (!t) lua_pushnil(L);
        else push_track(L, *t);
        return 1;
    }
    static int game_next(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music", "reskate.music.game_next");
        if (!within(plugin.services_.now_ms(), plugin.music_second_, plugin.musics_, 2)) return result(L, "asked more than twice in a second");
        return result(L, game_of(plugin).game_music("next"));
    }
    static int previous(lua_State* L) { return music(L, "previous"); }
    // ---- music.listen ------------------------------------------------------------------------------------
    // The music as the game plays it, analysed once for every plugin that asks: the station's sound while
    // it goes through the game, else the game's own songs; nil while neither is heard. Each one asked keeps
    // the analysis running for 2 s.
    static int music_levels(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music.listen", "reskate.music.levels");
        const auto levels = game_of(plugin).music_levels();
        if (!levels) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        lua_pushnumber(L, levels->left);
        lua_setfield(L, -2, "left");
        lua_pushnumber(L, levels->right);
        lua_setfield(L, -2, "right");
        lua_pushnumber(L, levels->peak);
        lua_setfield(L, -2, "peak");
        lua_pushnumber(L, levels->rms);
        lua_setfield(L, -2, "rms");
        return 1;
    }
    static int music_spectrum(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music.listen", "reskate.music.spectrum");
        const auto bands = luaL_optinteger(L, 1, 32);
        if (bands < 8 || bands > 64) luaL_error(L, "reskate.music.spectrum takes 8 to 64 bands");
        const auto spectrum = game_of(plugin).music_spectrum(static_cast<int>(bands));
        if (spectrum.empty()) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, static_cast<int>(spectrum.size()), 0);
        for (std::size_t i = 0; i < spectrum.size(); ++i) {
            lua_pushnumber(L, spectrum[i]);
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int music_beat(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music.listen", "reskate.music.beat");
        const auto beat = game_of(plugin).music_beat();
        if (!beat) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        if (beat->bpm) {
            lua_pushnumber(L, *beat->bpm);
            lua_setfield(L, -2, "bpm");
        }
        lua_pushnumber(L, beat->confidence);
        lua_setfield(L, -2, "confidence");
        lua_pushnumber(L, beat->phase);
        lua_setfield(L, -2, "phase");
        if (beat->since) {
            lua_pushnumber(L, *beat->since);
            lua_setfield(L, -2, "since");
        }
        return 1;
    }
    // The sound's newest frames (-1 to 1) as a buffer of float32s: `count` points spread across the
    // newest `frames` frames (all of them when the two are the same), mono, or with "stereo" each point
    // as left then right (2 * count float32s).
    static int music_samples(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "music.listen", "reskate.music.samples");
        const auto count = luaL_optinteger(L, 1, 256);
        if (count < 16 || count > 2048) luaL_error(L, "reskate.music.samples takes 16 to 2048 points");
        const auto frames = luaL_optinteger(L, 2, std::max<lua_Integer>(count, 1024));
        if (frames < count || frames > 2048) luaL_error(L, "reskate.music.samples spreads them across count to 2048 frames");
        const std::string_view channels = luaL_optstring(L, 3, "mono");
        if (channels != "mono" && channels != "stereo") luaL_error(L, "reskate.music.samples gives \"mono\" or \"stereo\"");
        const auto samples = game_of(plugin).music_samples(static_cast<int>(count), static_cast<int>(frames), channels == "stereo");
        if (samples.empty()) {
            lua_pushnil(L);
            return 1;
        }
        void* out = lua_newbuffer(L, samples.size() * sizeof(float));
        std::memcpy(out, samples.data(), samples.size() * sizeof(float));
        return 1;
    }
    // ---- game.listen -------------------------------------------------------------------------------------
    // All of the game's sound as it is played, voice chat included, analysed apart from the music: the
    // same as music.listen's, but never the sound itself (no samples), and a coarse spectrum. Each one
    // asked keeps the capture running for 2 s.
    static int audio_levels(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "game.listen", "reskate.audio.levels");
        const auto levels = game_of(plugin).game_audio_levels();
        if (!levels) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        lua_pushnumber(L, levels->left);
        lua_setfield(L, -2, "left");
        lua_pushnumber(L, levels->right);
        lua_setfield(L, -2, "right");
        lua_pushnumber(L, levels->peak);
        lua_setfield(L, -2, "peak");
        lua_pushnumber(L, levels->rms);
        lua_setfield(L, -2, "rms");
        return 1;
    }
    static int audio_spectrum(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "game.listen", "reskate.audio.spectrum");
        const auto bands = luaL_optinteger(L, 1, 16);
        if (bands < 8 || bands > 16) luaL_error(L, "reskate.audio.spectrum takes 8 to 16 bands");
        const auto spectrum = game_of(plugin).game_audio_spectrum(static_cast<int>(bands));
        if (spectrum.empty()) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, static_cast<int>(spectrum.size()), 0);
        for (std::size_t i = 0; i < spectrum.size(); ++i) {
            lua_pushnumber(L, spectrum[i]);
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 1;
    }
    static int audio_beat(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "game.listen", "reskate.audio.beat");
        const auto beat = game_of(plugin).game_audio_beat();
        if (!beat) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        if (beat->bpm) {
            lua_pushnumber(L, *beat->bpm);
            lua_setfield(L, -2, "bpm");
        }
        lua_pushnumber(L, beat->confidence);
        lua_setfield(L, -2, "confidence");
        lua_pushnumber(L, beat->phase);
        lua_setfield(L, -2, "phase");
        if (beat->since) {
            lua_pushnumber(L, *beat->since);
            lua_setfield(L, -2, "since");
        }
        return 1;
    }
    // ---- progression.read / settings.read -------------------------------------------------------------
    static int progress(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "progression.read", "reskate.progression.get");
        const auto p = game_of(plugin).progress();
        if (!p.available) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 5);
        lua_createtable(L, static_cast<int>(p.districts.size()), 0);
        for (std::size_t i = 0; i < p.districts.size(); ++i) {
            lua_createtable(L, 0, 3);
            lua_pushlstring(L, p.districts[i].id.data(), p.districts[i].id.size());
            lua_setfield(L, -2, "id");
            lua_pushlstring(L, p.districts[i].name.data(), p.districts[i].name.size());
            lua_setfield(L, -2, "name");
            lua_pushinteger(L, p.districts[i].rank);
            lua_setfield(L, -2, "rank");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        lua_setfield(L, -2, "districts");
        lua_createtable(L, static_cast<int>(p.challenges.size()), 0);
        for (std::size_t i = 0; i < p.challenges.size(); ++i) {
            const auto& c = p.challenges[i];
            lua_createtable(L, 0, 6);
            lua_pushlstring(L, c.id.data(), c.id.size());
            lua_setfield(L, -2, "id");
            lua_pushlstring(L, c.type.data(), c.type.size());
            lua_setfield(L, -2, "type");
            lua_pushlstring(L, c.neighborhood.data(), c.neighborhood.size());
            lua_setfield(L, -2, "neighborhood");
            lua_pushinteger(L, c.attempts);
            lua_setfield(L, -2, "attempts");
            lua_pushinteger(L, c.completed_goals);
            lua_setfield(L, -2, "completed_goals");
            lua_pushinteger(L, c.goal_count);
            lua_setfield(L, -2, "goal_count");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        lua_setfield(L, -2, "challenges");
        lua_pushnumber(L, p.score);
        lua_setfield(L, -2, "score");
        lua_pushnumber(L, p.score_cap);
        lua_setfield(L, -2, "score_cap");
        lua_pushinteger(L, p.score_level);
        lua_setfield(L, -2, "score_level");
        return 1;
    }
    static int setting(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "settings.read", "reskate.settings.game");
        const auto value = game_of(plugin).setting(checked_text(L, 1, 120, "a setting's name"));
        if (value) lua_pushlstring(L, value->data(), value->size());
        else lua_pushnil(L);
        return 1;
    }
    // settings.set(name, value): a game setting held at `value` while the plugin keeps it; nil lets go.
    // Whether a game setting is about sound: how loud the game, its music, its voices and its
    // speakers are. No plugin changes those: a plugin that turned every volume up to scare the
    // player is why (plugin_listing.h).
    static bool sound_setting(std::string_view name) {
        std::string lower(name);
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const char* word : {"volume", "audio", "sound", "mute", "loud", "speaker", "voip", "voice", "sfx", "dynamicrange"})
            if (lower.find(word) != std::string::npos) return true;
        return false;
    }
    static int setting_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "settings.write", "reskate.settings.set");
        const auto name = checked_text(L, 1, 120, "a setting's name");
        if (sound_setting(name)) return result(L, "sound settings are the player's: no plugin changes how loud the game is");
        std::optional<std::string> value;
        if (lua_type(L, 2) == LUA_TBOOLEAN) value = lua_toboolean(L, 2) ? "true" : "false";
        else if (lua_type(L, 2) == LUA_TNUMBER) value = std::format("{}", lua_tonumber(L, 2));
        else if (!lua_isnoneornil(L, 2)) value = checked_text(L, 2, 200, "a setting's value");
        return result(L, game_of(plugin).set_setting(plugin.id(), name, std::move(value)));
    }
    static int setting_names(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "settings.read", "reskate.settings.names");
        push_texts(L, game_of(plugin).setting_names());
        return 1;
    }
    // ---- input -------------------------------------------------------------------------------------------
    // bind(action, "F7" | "Ctrl+K" | "Pad.LB+Pad.RB"): the "action" event names it on each press,
    // while the game itself has the input (no menu, console or text box open).
    static int bind(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.bind");
        const auto action = checked_text(L, 1, 48, "an action's name");
        if (action.empty()) luaL_argerror(L, 1, "an action needs a name");
        // nil: no key of its own; the player can put it on one in the Binds page.
        const auto key = lua_isnoneornil(L, 2) ? std::string{} : checked_text(L, 2, 60, "a key");
        const auto combo = key.empty() ? 0u : combo_of(key);
        if (!key.empty() && !combo) luaL_error(L, "\"%s\" is not a key: 0-9, A-Z, Space, F1-F12 with Ctrl, Shift or Alt; or Pad.A, Pad.LB+Pad.RB...", key.c_str());
        if (!plugin.binds_.contains(action) && plugin.binds_.size() >= 16) luaL_error(L, "at most 16 actions");
        if (const auto why = game_of(plugin).bind(plugin.id(), action, combo); !why.empty()) return result(L, why);
        plugin.binds_.insert(action);
        return result(L, {});
    }
    static int input_flight(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.flight");
        const auto in = game_of(plugin).flight_input(plugin.id());
        if (!in) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 6);
        const std::pair<const char*, float> fields[] = {{"right", in->right}, {"up", in->up}, {"forward", in->forward},
                                                         {"look_x", in->look_x}, {"look_y", in->look_y}};
        for (const auto& [name, value] : fields) {
            lua_pushnumber(L, value);
            lua_setfield(L, -2, name);
        }
        lua_pushboolean(L, in->boost);
        lua_setfield(L, -2, "boost");
        return 1;
    }
    static void push_buttons(lua_State* L, std::uint32_t bits, const std::pair<const char*, std::uint32_t>* names, std::size_t count) {
        lua_createtable(L, 0, static_cast<int>(count));
        for (std::size_t i = 0; i < count; ++i) {
            lua_pushboolean(L, (bits & names[i].second) != 0);
            lua_setfield(L, -2, names[i].first);
        }
    }
    static int input_gamepad(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.gamepad");
        int controller = -1;
        if (lua_type(L, 1) == LUA_TSTRING) {
            if (std::string_view(lua_tostring(L, 1)) != "playstation") luaL_error(L, "controller is 0 to 3, or playstation");
            controller = 4;
        } else if (!lua_isnoneornil(L, 1)) {
            const double n = luaL_checknumber(L, 1);
            if (!std::isfinite(n) || n < 0 || n > 3 || n != std::floor(n)) luaL_error(L, "controller is 0 to 3, or playstation");
            controller = static_cast<int>(n);
        }
        const auto pad = game_of(plugin).gamepad(controller);
        if (!pad) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 10);
        const std::pair<const char*, float> axes[] = {{"left_x", pad->left_x}, {"left_y", pad->left_y}, {"right_x", pad->right_x},
                                                       {"right_y", pad->right_y}, {"left_trigger", pad->left_trigger}, {"right_trigger", pad->right_trigger}};
        for (const auto& [name, value] : axes) {
            lua_pushnumber(L, value);
            lua_setfield(L, -2, name);
        }
        // XInput's button bits.
        static constexpr std::pair<const char*, std::uint32_t> names[] = {
            {"up", 0x1}, {"down", 0x2}, {"left", 0x4}, {"right", 0x8}, {"start", 0x10}, {"back", 0x20}, {"left_stick", 0x40},
            {"right_stick", 0x80}, {"lb", 0x100}, {"rb", 0x200}, {"a", 0x1000}, {"b", 0x2000}, {"x", 0x4000}, {"y", 0x8000}};
        push_buttons(L, pad->buttons, names, std::size(names));
        lua_setfield(L, -2, "buttons");
        lua_pushboolean(L, pad->playstation);
        lua_setfield(L, -2, "playstation");
        return 1;
    }
    // A whole replacement for a real controller, in the same units as input.gamepad().
    static int input_write(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input.write", "reskate.input.write");
        unsigned controller = 0;
        if (lua_type(L, 2) == LUA_TSTRING) {
            if (std::string_view(lua_tostring(L, 2)) != "playstation") luaL_error(L, "controller is 0 to 3, or playstation");
            controller = 4;
        } else if (!lua_isnoneornil(L, 2)) {
            const double n = luaL_checknumber(L, 2);
            if (!std::isfinite(n) || n < 0 || n > 3 || n != std::floor(n)) luaL_error(L, "controller is 0 to 3, or playstation");
            controller = static_cast<unsigned>(n);
        }
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).write_pad(plugin.id(), controller, std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        const auto axis = [&](const char* name, double low) {
            lua_getfield(L, 1, name);
            double value = 0;
            if (!lua_isnil(L, -1)) {
                if (lua_type(L, -1) != LUA_TNUMBER) luaL_error(L, "%s must be a number", name);
                value = lua_tonumber(L, -1);
                if (!std::isfinite(value) || value < low || value > 1) luaL_error(L, "%s is outside its range", name);
            }
            lua_pop(L, 1);
            return static_cast<float>(value);
        };
        PadInput pad;
        pad.left_x = axis("left_x", -1); pad.left_y = axis("left_y", -1);
        pad.right_x = axis("right_x", -1); pad.right_y = axis("right_y", -1);
        pad.left_trigger = axis("left_trigger", 0); pad.right_trigger = axis("right_trigger", 0);
        lua_getfield(L, 1, "buttons");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            static constexpr std::pair<const char*, std::uint32_t> names[] = {
                {"up", 1}, {"down", 2}, {"left", 4}, {"right", 8}, {"start", 16}, {"back", 32},
                {"left_stick", 64}, {"right_stick", 128}, {"lb", 256}, {"rb", 512},
                {"a", 4096}, {"b", 8192}, {"x", 16384}, {"y", 32768}};
            for (const auto& [name, bit] : names) {
                lua_getfield(L, -1, name);
                if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "buttons.%s must be boolean", name);
                if (lua_toboolean(L, -1)) pad.buttons |= bit;
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        return result(L, game_of(plugin).write_pad(plugin.id(), controller, pad));
    }
    // joystick(): the first controller (a radio first); joystick(device): that one, a number
    // joysticks() lists.
    static int input_joystick(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.joystick");
        int device = -1;
        if (!lua_isnoneornil(L, 1)) {
            const double wanted = luaL_checknumber(L, 1);
            if (!(wanted >= 0 && wanted < 16) || wanted != static_cast<double>(static_cast<int>(wanted)))
                luaL_argerror(L, 1, "a controller's number, as reskate.input.joysticks() lists it");
            device = static_cast<int>(wanted);
        }
        const auto stick = game_of(plugin).joystick(device);
        if (!stick) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 4);
        lua_createtable(L, static_cast<int>(stick->axes.size()), 0);
        for (int i = 0; i < static_cast<int>(stick->axes.size()); ++i) {
            lua_pushnumber(L, stick->axes[static_cast<std::size_t>(i)]);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "axes");
        lua_createtable(L, 32, 0);
        for (int i = 0; i < 32; ++i) {
            lua_pushboolean(L, (stick->buttons >> i) & 1);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "buttons");
        lua_pushlstring(L, stick->name.data(), stick->name.size());
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, stick->device);
        lua_setfield(L, -2, "device");
        return 1;
    }
    // joysticks(): {{device = n, name = "..."}, ...}, every controller plugged in.
    static int input_joysticks(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.joysticks");
        const auto found = game_of(plugin).joysticks();
        lua_createtable(L, static_cast<int>(found.size()), 0);
        int n = 0;
        for (const auto& stick : found) {
            lua_createtable(L, 0, 2);
            lua_pushinteger(L, stick.device);
            lua_setfield(L, -2, "device");
            lua_pushlstring(L, stick.name.data(), stick.name.size());
            lua_setfield(L, -2, "name");
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }
    // rumble(low, high, milliseconds): a bounded pulse on the local XInput pad.
    static int input_rumble(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.rumble");
        const auto low = luaL_checknumber(L, 1), high = luaL_checknumber(L, 2), ms = luaL_checknumber(L, 3);
        if (!(low >= 0 && low <= 1 && high >= 0 && high <= 1 && ms >= 0 && ms <= 250))
            luaL_error(L, "rumble motors are 0 to 1 and duration is 0 to 250 ms");
        return result(L, game_of(plugin).rumble_pad(plugin.id(), static_cast<float>(low), static_cast<float>(high), static_cast<unsigned>(ms)));
    }
    static int input_capture(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.capture");
        return result(L, game_of(plugin).capture_input(plugin.id(), lua_toboolean(L, 1) != 0));
    }
    // input.hide({left_trigger = true, right_trigger = true, left_x = "grinding", chords = {{"lb", "start"}}}): those kept
    // from the game while asked; nil or {} gives them back. chords: up to four, of two to four buttons each: one pressed
    // while the rest of its chord is held is kept from the game until it is let go of, given back or not (Start too:
    // pressed alone, or before the rest, it reaches the game as ever). All plugins' chords together are at most 16.
    static int input_hide(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.hide");
        Game::PadHidden hidden;
        if (!lua_isnoneornil(L, 1)) {
            luaL_checktype(L, 1, LUA_TTABLE);
            const auto flag = [&](const char* name) {
                lua_getfield(L, 1, name);
                const bool on = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
                return on;
            };
            hidden.left_trigger = flag("left_trigger");
            hidden.right_trigger = flag("right_trigger");
            hidden.right_stick = flag("right_stick");
            hidden.left_stick_click = flag("left_stick_click");
            hidden.right_stick_click = flag("right_stick_click");
            lua_getfield(L, 1, "left_x");
            if (!lua_isnil(L, -1)) {
                if (lua_type(L, -1) != LUA_TSTRING || std::string_view(lua_tostring(L, -1)) != "grinding")
                    luaL_error(L, "left_x is hidden only while grinding: left_x = \"grinding\"");
                hidden.left_x_grinding = true;
            }
            lua_pop(L, 1);
            // buttons = {"y", "b"}: those read to the game as up. Start is not offered: it is the
            // player's way to the pause menu, as Escape is on the keyboard.
            lua_getfield(L, 1, "buttons");
            if (!lua_isnil(L, -1)) {
                constexpr std::array<std::pair<std::string_view, std::uint16_t>, 11> names{{
                    {"up", 0x1}, {"down", 0x2}, {"left", 0x4}, {"right", 0x8}, {"back", 0x20},
                    {"lb", 0x100}, {"rb", 0x200}, {"a", 0x1000}, {"b", 0x2000}, {"x", 0x4000}, {"y", 0x8000},
                }};
                if (!lua_istable(L, -1)) luaL_error(L, "buttons is a list of names: buttons = {\"y\", \"b\"}");
                const int count = lua_objlen(L, -1);
                for (int i = 1; i <= count; ++i) {
                    lua_rawgeti(L, -1, i);
                    const std::string_view name = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
                    const auto found = std::find_if(names.begin(), names.end(), [&](const auto& n) { return n.first == name; });
                    if (found == names.end()) luaL_error(L, "a hidden button is a, b, x, y, lb, rb, up, down, left, right or back");
                    hidden.buttons = static_cast<std::uint16_t>(hidden.buttons | found->second);
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
            lua_getfield(L, 1, "chords");
            if (!lua_isnil(L, -1)) {
                constexpr std::array<std::pair<std::string_view, std::uint32_t>, 16> names{{
                    {"up", 0x1}, {"down", 0x2}, {"left", 0x4}, {"right", 0x8}, {"start", 0x10}, {"back", 0x20},
                    {"left_stick_click", 0x40}, {"right_stick_click", 0x80}, {"lb", 0x100}, {"rb", 0x200},
                    {"a", 0x1000}, {"b", 0x2000}, {"x", 0x4000}, {"y", 0x8000},
                    {"left_trigger", 0x10000}, {"right_trigger", 0x20000}, // (as pad_hide.h has them)
                }};
                constexpr const char* chords_are = "chords is a list of up to four chords, each a list of two to four buttons: chords = {{\"lb\", \"start\"}}";
                if (!lua_istable(L, -1)) luaL_error(L, "%s", chords_are);
                const int count = lua_objlen(L, -1);
                if (count > static_cast<int>(hidden.chords.size())) luaL_error(L, "%s", chords_are);
                for (int i = 1; i <= count; ++i) {
                    lua_rawgeti(L, -1, i);
                    const int size = lua_istable(L, -1) ? lua_objlen(L, -1) : 0;
                    if (size < 2 || size > 4) luaL_error(L, "%s", chords_are);
                    std::uint32_t chord = 0;
                    for (int k = 1; k <= size; ++k) {
                        lua_rawgeti(L, -1, k);
                        const std::string_view name = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
                        const auto found = std::find_if(names.begin(), names.end(), [&](const auto& n) { return n.first == name; });
                        if (found == names.end())
                            luaL_error(L, "a chord's button is a, b, x, y, lb, rb, up, down, left, right, start, back, left_stick_click, "
                                          "right_stick_click, left_trigger or right_trigger");
                        if (chord & found->second) luaL_error(L, "a chord names each button once");
                        chord |= found->second;
                        lua_pop(L, 1);
                    }
                    hidden.chords[static_cast<std::size_t>(i - 1)] = chord;
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).hide_pad(plugin.id(), hidden));
    }
    // screen.look({bend, fov, bars, hood, grade, soft, scanlines, grain, age, dropouts, head_switching,
    // tracking, smear, iris, rolling, text, strengths, edge_blur, edge_start}): a camcorder look over the
    // game's picture for 0.3 s, so every tick; nil ends it. One plugin at a time. edge_blur (0 to 1) is
    // by itself too: the picture sharp in the middle and soft towards its edges, from edge_start of the
    // way out to the corners (0 to 0.95, 0.45 when not given). `strengths` = {bars = 0..1, hood, grade, soft,
    // scanlines, grain, dropouts, head_switching, smear}: how strongly each is drawn while it is on (1
    // when not given; one that is off stays off).
    static int screen_look(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "overlay", "reskate.screen.look");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).screen_look(plugin.id(), std::nullopt));
        luaL_checktype(L, 1, LUA_TTABLE);
        Game::ScreenLook look;
        const auto flag = [&](const char* name) {
            lua_getfield(L, 1, name);
            const bool on = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            return on;
        };
        const auto number = [&](const char* name, double fallback, double low, double high, const char* why) {
            lua_getfield(L, 1, name);
            double v = fallback;
            if (!lua_isnil(L, -1)) {
                v = luaL_checknumber(L, -1);
                if (!(v >= low && v <= high)) luaL_error(L, "%s", why);
            }
            lua_pop(L, 1);
            return v;
        };
        look.bars = flag("bars"), look.hood = flag("hood"), look.grade = flag("grade"), look.soft = flag("soft");
        look.scanlines = flag("scanlines"), look.grain = flag("grain"), look.dropouts = flag("dropouts");
        look.head_switching = flag("head_switching"), look.tracking = flag("tracking"), look.smear = flag("smear"), look.iris = flag("iris");
        look.bend = static_cast<float>(number("bend", 0, 0, 1, "a look's bend is 0 to 1"));
        look.fov = static_cast<float>(number("fov", 60, 5, 170, "a look's fov is 5 to 170 degrees"));
        look.age = static_cast<float>(number("age", 0, 0, 1, "a look's tape age is 0 to 1"));
        look.edge_blur = static_cast<float>(number("edge_blur", 0, 0, 1, "a look's edge blur is 0 to 1"));
        look.edge_start = static_cast<float>(number("edge_start", 0.45, 0, 0.95, "a look's edge blur starts 0 to 0.95 of the way out"));
        look.rolling = number("rolling", -1, 0, 1e7, "a look's rolling is the seconds since the tape started, 0 or more");
        // tone = {dark = 0xRRGGBB, bright = 0xRRGGBB, curve = 0.2..5, noise = 0..1}: the picture by its
        // brightness alone, from `dark` (black, when not given) to `bright` (white).
        lua_getfield(L, 1, "tone");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int tone = lua_gettop(L);
            const auto colour = [&](const char* name, std::array<float, 3>& into) {
                lua_getfield(L, tone, name);
                if (!lua_isnil(L, -1)) {
                    const double v = luaL_checknumber(L, -1);
                    if (!(v >= 0 && v <= 16777215.0) || v != std::floor(v)) luaL_error(L, "a tone's %s is a colour, 0xRRGGBB", name);
                    const auto rgb = static_cast<std::uint32_t>(v);
                    into = {static_cast<float>(rgb >> 16) / 255.0f, static_cast<float>((rgb >> 8) & 0xff) / 255.0f, static_cast<float>(rgb & 0xff) / 255.0f};
                }
                lua_pop(L, 1);
            };
            const auto amount = [&](const char* name, double fallback, double low, double high, const char* why) {
                lua_getfield(L, tone, name);
                double v = fallback;
                if (!lua_isnil(L, -1)) {
                    v = luaL_checknumber(L, -1);
                    if (!(v >= low && v <= high)) luaL_error(L, "%s", why);
                }
                lua_pop(L, 1);
                return static_cast<float>(v);
            };
            look.tone = true;
            colour("dark", look.tone_dark), colour("bright", look.tone_bright);
            look.tone_curve = amount("curve", 1, 0.2, 5, "a tone's curve is 0.2 to 5");
            look.tone_noise = amount("noise", 0, 0, 1, "a tone's noise is 0 to 1");
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "strengths");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int strengths = lua_gettop(L);
            const auto strength = [&](const char* name, float& into) {
                lua_getfield(L, strengths, name);
                if (!lua_isnil(L, -1)) {
                    const double v = luaL_checknumber(L, -1);
                    if (!(v >= 0 && v <= 1)) luaL_error(L, "a look's %s strength is 0 to 1", name);
                    into = static_cast<float>(v);
                }
                lua_pop(L, 1);
            };
            strength("bars", look.bars_strength), strength("hood", look.hood_strength), strength("grade", look.grade_strength);
            strength("soft", look.soft_strength), strength("scanlines", look.scanlines_strength), strength("grain", look.grain_strength);
            strength("dropouts", look.dropouts_strength), strength("head_switching", look.head_switching_strength), strength("smear", look.smear_strength);
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "text");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            if (lua_objlen(L, -1) > 5) luaL_error(L, "a look's text is at most 5 lines");
            for (int line = 0; line < 5; ++line) {
                lua_rawgeti(L, -1, line + 1);
                if (!lua_isnil(L, -1)) {
                    std::string text = luaL_checkstring(L, -1);
                    if (text.size() > 12) luaL_error(L, "a look's text line is at most 12 characters");
                    for (auto& c : text) {
                        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                        if (c < 0x20 || c > 0x5f) luaL_error(L, "a look's text is letters, digits, spaces and !\"#$%%&'()*+,-./:;<=>?@[\\]^_");
                    }
                    look.text[static_cast<std::size_t>(line)] = std::move(text);
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        return result(L, game_of(plugin).screen_look(plugin.id(), look));
    }
    // screen.shader(file, values): the plugin's own pixel shader (a file in its package: .hlsl, or a compiled .cso,
    // .dxbc or .dxil; Extension/UI/Overlay/screen_shader_file.h says what it is given) over the game's picture for
    // 0.3 s, so every tick; nil ends it. `values`: up to 48 numbers, the shader's reskate_values (four to a float4).
    // Up to four plugins' at once, each drawn over the frame the one before it left (screen.shader's `layer` below).
    // True, or false and why it is not drawn (four others are on, or this one did not compile, was refused or took too
    // long on the GPU, which keeps it off for the run). A file that is not a screen shader at all, or values that are not
    // numbers, are an error.
    // A shader's numbers (screen.shader's and world.shader's values): up to 48, finite.
    static void shader_values(lua_State* L, int index, std::array<float, screen_shader::value_count>& values, const char* what) {
        if (lua_isnoneornil(L, index)) return;
        luaL_checktype(L, index, LUA_TTABLE);
        const auto count = lua_objlen(L, index);
        if (count > static_cast<int>(screen_shader::value_count))
            luaL_error(L, "a %s takes at most %d values", what, static_cast<int>(screen_shader::value_count));
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, index, i);
            if (lua_type(L, -1) != LUA_TNUMBER) luaL_error(L, "a %s's values are numbers", what);
            const double v = lua_tonumber(L, -1);
            if (!std::isfinite(v) || std::abs(v) > 1e30) luaL_error(L, "a %s's values are finite numbers", what);
            values[static_cast<std::size_t>(i - 1)] = static_cast<float>(v);
            lua_pop(L, 1);
        }
    }
    // A shader file of the plugin's package, read and checked once (screen_shader::check_file), kept with a few others.
    static const Plugin::CachedShader& shader_file(lua_State* L, Plugin& plugin, const std::string& path, const char* what) {
        auto found = plugin.shader_files_.find(path);
        if (found == plugin.shader_files_.end()) {
            const Plugin::Untimed untimed{plugin}; // reading it
            std::string error;
            auto bytes = read_package_file(package_file(L, plugin, path), screen_shader::most_compiled_bytes, error);
            if (bytes.empty()) luaL_error(L, "the %s %s cannot be read: %s", what, path.c_str(), error.empty() ? "it is empty" : error.c_str());
            screen_shader::Kind kind{};
            if (const auto why = screen_shader::check_file(path, bytes, kind); !why.empty())
                luaL_error(L, "the %s %s cannot be used: %s", what, path.c_str(), why.c_str());
            if (plugin.shader_files_.size() >= 8) plugin.shader_files_.clear(); // a few kept, not every one ever used
            found = plugin.shader_files_.emplace(path, Plugin::CachedShader{std::make_shared<const std::string>(std::move(bytes)), kind}).first;
        }
        return found->second;
    }
    // A shader's layer (screen.shader's and world.shader's `layer`, at `index`): a whole number from -1000 to 1000, 0 when
    // not given. Lower is drawn first, under the others' (more than one plugin's can be on at once).
    static int shader_layer(lua_State* L, int index, const char* what) {
        if (lua_isnoneornil(L, index)) return 0;
        const double layer = lua_type(L, index) == LUA_TNUMBER ? lua_tonumber(L, index) : 0.5;
        if (!(layer >= screen_shader::lowest_layer && layer <= screen_shader::highest_layer) || std::floor(layer) != layer)
            luaL_error(L, "a %s's layer is a whole number from %d to %d", what, screen_shader::lowest_layer, screen_shader::highest_layer);
        return static_cast<int>(layer);
    }
    // The plugins' shaders on (world.shaders, screen.shaders): a table a shader, in the order they are drawn.
    static int push_shader_layers(lua_State* L, const std::vector<Game::ShaderLayer>& layers) {
        lua_createtable(L, static_cast<int>(layers.size()), 0);
        int i = 0;
        for (const auto& l : layers) {
            lua_createtable(L, 0, 5);
            lua_pushstring(L, l.plugin.c_str());
            lua_setfield(L, -2, "plugin");
            lua_pushstring(L, l.file.c_str());
            lua_setfield(L, -2, "file");
            lua_pushinteger(L, l.layer);
            lua_setfield(L, -2, "layer");
            if (l.cost_ms) {
                lua_pushnumber(L, *l.cost_ms);
                lua_setfield(L, -2, "cost");
            }
            lua_pushstring(L, l.state.c_str());
            lua_setfield(L, -2, "state");
            lua_rawseti(L, -2, ++i);
        }
        return 1;
    }
    // screen.shaders(): the plugins' screen shaders on, in the order they are drawn: {plugin, file, layer, cost (ms a
    // frame on the GPU, once known), state ("compiling", "ready", "refused", "no_room": on and waiting for a place, or
    // "off": the player turned it off in the menu)} each.
    static int screen_shaders(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "screen.shader", "reskate.screen.shaders");
        return push_shader_layers(L, game_of(plugin).screen_shaders());
    }
    // world.shaders(): the plugins' world shaders on, the same way.
    static int world_shaders(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.shader", "reskate.world.shaders");
        return push_shader_layers(L, game_of(plugin).world_shaders());
    }
    // screen.shader(file, values, {layer = n}): as above; `layer` its place among the plugins' screen shaders on.
    static int screen_shader(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "screen.shader", "reskate.screen.shader");
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).screen_shader(plugin.id(), std::nullopt));
        const std::string path = luaL_checkstring(L, 1);
        Game::ScreenShader shader;
        shader.file = path;
        shader_values(L, 2, shader.values, "screen shader");
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "layer");
            shader.layer = shader_layer(L, lua_gettop(L), "screen shader");
            lua_pop(L, 1);
        }
        const auto& file = shader_file(L, plugin, path, "screen shader");
        shader.bytes = file.bytes;
        shader.kind = file.kind;
        return result(L, game_of(plugin).screen_shader(plugin.id(), std::move(shader)));
    }
    // world.shader(file, {values = {...}, heights = bool, body = bool, data_most = bytes, layer = n, memory = bool,
    // follow = {...}, sun_shadow = bool, menus = bool}): the plugin's own
    // pixel shader in the game's lit picture of the world, before its UI (Extension/UI/Overlay/world_shader.h says what it
    // is given), on until nil. Up to four plugins' at once, each drawn over the picture the one before it left: `layer`
    // its place among them (lower first; -1000 to 1000, 0 unless asked; of the same layer, the one turned on first).
    // `heights`: the ground heights round the camera are measured for it (t3). `body`: the local skater's body coordinates
    // are drawn for it (t5; needs "skater.read"). `data_most`: the room for its data (world.shader_data), whole float4s,
    // 64 KB unless asked, 256 KB at most (512 KB is shared by all those on). `memory`: what it writes through SV_Target1 is
    // kept and given back to it next frame (t7), its own. `sun_shadow`: the game's picture of the sun's shadows is given to it
    // (t12). `menus`: it goes on being drawn while a game menu is open over the level in play (the others rest then, their
    // memories let go of), and so do its plugin's world views; a menu's own scene, such as the character room, is drawn
    // into as the world is. True, or false and why it is not drawn; a file that is not a shader at all, or options that
    // are not as said, are an error.
    static int world_shader_set(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.shader", "reskate.world.shader");
        if (lua_isnoneornil(L, 1)) {
            plugin.world_data_most_ = screen_shader::world_data_most_bytes;
            return result(L, game_of(plugin).world_shader(plugin.id(), std::nullopt));
        }
        const std::string path = luaL_checkstring(L, 1);
        Game::WorldShader shader;
        shader.file = path;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            lua_getfield(L, 2, "values");
            shader_values(L, lua_gettop(L), shader.values, "world shader");
            lua_pop(L, 1);
            lua_getfield(L, 2, "heights");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a world shader's heights is true or false");
            shader.heights = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            // `body`: where each pixel of the local skater is on their body (t5). It shows the skater's pose, so it needs
            // "skater.read" too.
            lua_getfield(L, 2, "body");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a world shader's body is true or false");
            shader.body = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            if (shader.body) need(L, plugin, "skater.read", "reskate.world.shader's body");
            // `view`: the game's own camera planes and jitter (reskate_view, reskate_jitter) without drawing the skater
            // body pass (t5/t6). Implied by `body`.
            lua_getfield(L, 2, "view");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a world shader's view is true or false");
            shader.view = lua_toboolean(L, -1) != 0 || shader.body;
            lua_pop(L, 1);
            lua_getfield(L, 2, "data_most");
            if (!lua_isnil(L, -1)) {
                const double most = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : -1;
                if (!(most >= 16 && most <= static_cast<double>(screen_shader::world_data_largest_bytes)) || std::floor(most) != most ||
                    static_cast<std::size_t>(most) % 16 != 0)
                    luaL_error(L, "a world shader's data_most is bytes of whole float4s (16 each), at most 262144 (256 KB)");
                shader.data_most = static_cast<std::size_t>(most);
            }
            lua_pop(L, 1);
            // `follow`: objects of the plugin's own (reskate.entities) it draws on, at most 8, {object = id, at = n} each:
            // each tick, once the objects are moved, where the object is goes to its data at float4 n (reskate_data):
            // [n] its place, w 1 while it is there (0 while it is not made, hidden or taken away), [n + 1] to [n + 3]
            // its right, up and forward as placed (scaled). So what the shader draws on it is where it is drawn, not a
            // tick behind (a plugin ticks before the objects are moved). The plugin keeps its own data off those float4s.
            lua_getfield(L, 2, "follow");
            if (!lua_isnil(L, -1)) {
                need(L, plugin, "world.entities", "reskate.world.shader's follow");
                luaL_checktype(L, -1, LUA_TTABLE);
                const int list = lua_gettop(L);
                const int count = static_cast<int>(lua_objlen(L, list));
                if (count > 8) luaL_error(L, "a world shader follows at most 8 objects");
                const std::size_t room = shader.data_most / 16;
                for (int i = 1; i <= count; ++i) {
                    lua_rawgeti(L, list, i);
                    if (!lua_istable(L, -1)) luaL_error(L, "a world shader's follow is {object = id, at = n} each");
                    lua_getfield(L, -1, "object");
                    const double object = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : 0;
                    if (!(object >= 1 && object <= 2147483647.0) || std::floor(object) != object)
                        luaL_error(L, "a followed object's object is an id, a whole number from 1");
                    const auto id = static_cast<std::uint32_t>(object);
                    lua_pop(L, 1);
                    lua_getfield(L, -1, "at");
                    const double at = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : -1;
                    if (!(at >= 0 && at + 4 <= static_cast<double>(room)) || std::floor(at) != at)
                        luaL_error(L, "a followed object's at is a float4's place, from 0, its four within the data's room (%d float4s)", static_cast<int>(room));
                    lua_pop(L, 2);
                    const auto place = static_cast<std::size_t>(at);
                    for (const auto& [_, other] : shader.follow)
                        if (place < other + 4 && other < place + 4) luaL_error(L, "two followed objects' four float4s overlap (at %d and %d)", static_cast<int>(other), static_cast<int>(place));
                    shader.follow.emplace_back(id, place);
                }
            }
            lua_pop(L, 1);
            lua_getfield(L, 2, "layer");
            shader.layer = shader_layer(L, lua_gettop(L), "world shader");
            lua_pop(L, 1);
            lua_getfield(L, 2, "memory");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a world shader's memory is true or false");
            shader.memory = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            lua_getfield(L, 2, "sun_shadow");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a world shader's sun_shadow is true or false");
            shader.sun_shadow = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            lua_getfield(L, 2, "menus");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a world shader's menus is true or false");
            shader.menus = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        const auto& file = shader_file(L, plugin, path, "world shader");
        shader.bytes = file.bytes;
        shader.kind = file.kind;
        const auto data_most = shader.data_most;
        auto why = game_of(plugin).world_shader(plugin.id(), std::move(shader));
        if (why.empty()) plugin.world_data_most_ = data_most; // (one not taken leaves the room as it was)
        return result(L, std::move(why));
    }
    // world.shader_data(buffer | nil, at?): the plugin's data for its world shader (t2): a buffer of float4s (16 bytes
    // each, little-endian floats, as buffer.writef32 writes them), at most 64 KB unless world.shader's data_most gave it
    // more room; kept until replaced. With `at` (a float4's place, 0 the first, as the shader indexes reskate_data), only
    // the float4s from there on are replaced and the rest kept: the data grows to take them, any float4s between its end
    // and `at` being 0.
    static int world_shader_data(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.shader", "reskate.world.shader_data");
        std::shared_ptr<const std::string> bytes;
        std::optional<std::size_t> at;
        const std::size_t room = plugin.world_data_most_;
        if (!lua_isnoneornil(L, 2)) {
            const double place = lua_type(L, 2) == LUA_TNUMBER ? lua_tonumber(L, 2) : -1;
            if (!(place >= 0 && place <= static_cast<double>(room / 16)) || std::floor(place) != place)
                luaL_error(L, "a world shader's data's at is a float4's place, from 0, within its room (%d float4s)", static_cast<int>(room / 16));
            at = static_cast<std::size_t>(place);
        }
        if (!lua_isnoneornil(L, 1)) {
            if (!lua_isbuffer(L, 1)) luaL_argerror(L, 1, "a buffer of float4s");
            std::size_t length = 0;
            const void* data = lua_tobuffer(L, 1, &length);
            if (length % 16 != 0 || length > room - (at ? *at * 16 : 0))
                luaL_error(L, "a world shader's data is whole float4s (16 bytes each), within its room of %d KB (data_most)", static_cast<int>(room / 1024));
            bytes = std::make_shared<const std::string>(static_cast<const char*>(data), length);
        } else if (at) {
            luaL_error(L, "a world shader's data's at needs a buffer");
        }
        return result(L, game_of(plugin).world_shader_data(plugin.id(), std::move(bytes), at));
    }
    // world.shader_anchor(position | nil): where the world's depth's scale is measured, for 0.3 s (so every tick): a
    // place on screen the plugin knows, standing about two metres tall over it (the skater's place).
    static int world_shader_anchor(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.shader", "reskate.world.shader_anchor");
        if (lua_isnoneornil(L, 1)) game_of(plugin).world_shader_anchor(plugin.id(), std::nullopt);
        else game_of(plugin).world_shader_anchor(plugin.id(), position_of(L, 1, "the anchor"));
        return 0;
    }
    // world.shader_cost(): the plugin's world shader's average time a frame on the GPU (ms), or nil until known.
    // world.shader_clock(): the world shader's clock (its reskate_clock.x), seconds from 0 again every 1000, to stamp
    // the plugin's data with (when a mark was made) for its shader to work out how long ago, frame by frame.
    static int world_shader_clock(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.shader", "reskate.world.shader_clock");
        lua_pushnumber(L, game_of(plugin).world_shader_clock());
        return 1;
    }
    static int world_shader_cost(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.shader", "reskate.world.shader_cost");
        if (const auto ms = game_of(plugin).world_shader_cost(plugin.id())) lua_pushnumber(L, *ms);
        else lua_pushnil(L);
        return 1;
    }
    static int screen_slap(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "overlay", "reskate.screen.slap");
        return result(L, game_of(plugin).screen_slap(plugin.id()));
    }
    // ---- world.view --------------------------------------------------------------------------------------
    static int view_slot(lua_State* L) {
        const double slot = lua_type(L, 1) == LUA_TNUMBER ? lua_tonumber(L, 1) : 0;
        if (!(slot >= 1 && slot <= Game::world_view_slots) || std::floor(slot) != slot) luaL_argerror(L, 1, "a world view is 1 or 2");
        return static_cast<int>(slot) - 1;
    }
    static Vec3 vector_field(lua_State* L, int table, const char* name, const char* what) {
        lua_getfield(L, table, name);
        const auto v = position_of(L, lua_gettop(L), what);
        lua_pop(L, 1);
        return v;
    }
    // A direction (or a side's length along one), not a place: said as one when it is not finite.
    static Vec3 direction_field(lua_State* L, int table, const char* name, const char* what) {
        lua_getfield(L, table, name);
        const float* v = luaL_checkvector(L, lua_gettop(L));
        for (int i = 0; i < 3; ++i)
            if (!(std::fabs(v[i]) <= 1e5f)) luaL_error(L, "%s must be a finite vector, each part at most 1e5", what);
        const Vec3 out{v[0], v[1], v[2]};
        lua_pop(L, 1);
        return out;
    }
    // world.view(slot, {camera = {position, forward, up, fov} | through = {from, to, rotation}, clip = {point, normal},
    // scale = n} | nil): another view of the world, drawn by the game each frame beside its own, for 0.3 s (so every
    // tick), until nil. `slot`: 1 or 2. `camera`: a camera of the plugin's own (`up` straight up and `fov`, 1 to 150
    // degrees, the game's camera's unless given or 0). `through`: the game's own camera of each frame, carried through the rigid move that takes
    // `from` to `to` turned by `rotation` ({x, y, z, w}; a point p goes to to + rotation * (p - from)): what is seen
    // through a doorway at `from` that opens at `to`. Its picture then lies over the game's own, a screen position going to
    // its picture's through reskate_view_*_fit (world_shader.h): a few rows fewer than the screen's, not one for one. With
    // `opening = {right, up}` in it (the doorway's half width and half height at `to`, as vectors, each 0.05 to 50 m long) the view takes in
    // only that opening, all its picture's pixels going to it and no more of the world drawn: a shader then finds a
    // pixel's place in the picture by the pixel's direction and the view's camera, not by the screen's position.
    // `clip`: only what is in front of the plane through `point` is drawn, `normal` pointing at what is: the view's near
    // plane is brought out to the plane where the view's edges meet it nearest, so nothing in front of it is lost and some
    // of what is behind it may still be drawn where it is seen slantwise; with `strict = true` (a through with an opening
    // only) it is brought out to the opening's farthest point instead: nothing behind the plane is drawn in the opening,
    // and what is in front of it nearer than that point is left out (the back of a wall behind a doorway's far side seen
    // slantwise, and so also what stands by the far side close up, such as a skater). `scale`: its picture's size against
    // the game's (0.125 to 1; 0.5 unless given; both views together at most the screen's size, their scales' squares
    // adding up to 1 at most). `keep_ms`: how long its texture is kept after it was last drawn (0 to
    // 120000; 5000 unless given), for a view that comes and goes to come back without the game making it anew (the
    // scene's depth is lost to the world shaders for a moment each time it is). For its cost a view may leave
    // out: `shadows` (0 to 1: how far its sun shadows reach against the game's own view's, 0 none) and `seen_through`
    // (false: no particles, glass or flares in it). `depth` (false unless given): the depth it was drawn with given to the
    // world shaders too, as reskate_view_a_depth (t10) and reskate_view_b_depth (t11): how far off what each of its pixels
    // shows is, for a shadow cast from a light the view is drawn from, or anything placed in the view's world. The
    // plugins' world shaders read view 1 as
    // reskate_view_a (t8) and view 2 as reskate_view_b (t9), with the cameras they were drawn with
    // (Extension/UI/Overlay/world_shader.h). At most eight calls a tick, both places together (nil, letting one go,
    // always). True, or false and why it is not drawn.
    static int world_view(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.view", "reskate.world.view");
        const int slot = view_slot(L);
        if (lua_isnoneornil(L, 2)) return result(L, game_of(plugin).world_view(plugin.id(), slot, std::nullopt));
        luaL_checktype(L, 2, LUA_TTABLE);
        Game::WorldView view;
        lua_getfield(L, 2, "camera");
        const bool own = !lua_isnil(L, -1);
        if (own) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int camera = lua_gettop(L);
            const auto eye = vector_field(L, camera, "position", "the view's camera's position");
            const auto forward = direction_field(L, camera, "forward", "the view's camera's forward");
            Vec3 up{0, 1, 0};
            lua_getfield(L, camera, "up");
            const bool up_given = !lua_isnil(L, -1);
            lua_pop(L, 1);
            if (up_given) up = direction_field(L, camera, "up", "the view's camera's up");
            view.pose = camera_pose(L, eye, forward, up, "the view's camera");
            // (0 as none, the game camera's own, as camera.set's and camera.look's fov.)
            view.fov = static_cast<float>(number_option(L, camera, "fov", 0, 0, 150, "a view's camera's fov is 1 to 150 degrees (0 or none: the game's camera's)"));
            if (view.fov != 0 && view.fov < 1) luaL_error(L, "a view's camera's fov is 1 to 150 degrees (0 or none: the game's camera's)");
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "through");
        if (!lua_isnil(L, -1)) {
            if (own) luaL_error(L, "a world view has a camera or a through, not both");
            luaL_checktype(L, -1, LUA_TTABLE);
            const int through = lua_gettop(L);
            view.through = true;
            view.from = vector_field(L, through, "from", "where the view's move is from");
            view.to = vector_field(L, through, "to", "where the view's move is to");
            lua_getfield(L, through, "rotation");
            if (!lua_isnil(L, -1)) view.rotation = quaternion_at(L, lua_gettop(L));
            lua_pop(L, 1);
            lua_getfield(L, through, "opening");
            if (!lua_isnil(L, -1)) {
                luaL_checktype(L, -1, LUA_TTABLE);
                const int opening = lua_gettop(L);
                view.opening = true;
                view.opening_right = direction_field(L, opening, "right", "the opening's half width");
                view.opening_up = direction_field(L, opening, "up", "the opening's half height");
                for (const auto* side : {&view.opening_right, &view.opening_up}) {
                    const float length = std::sqrt((*side)[0] * (*side)[0] + (*side)[1] * (*side)[1] + (*side)[2] * (*side)[2]);
                    if (!(length >= 0.05f && length <= 50.0f)) luaL_error(L, "an opening's half width and half height are 0.05 to 50 m long");
                }
            }
            lua_pop(L, 1);
        } else if (!own) {
            luaL_error(L, "a world view needs a camera or a through");
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "clip");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int clip = lua_gettop(L);
            view.clipped = true;
            view.clip_point = vector_field(L, clip, "point", "a point of the view's clip plane");
            view.clip_normal = direction_field(L, clip, "normal", "the view's clip plane's normal");
            auto& n = view.clip_normal;
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (!(length > 1e-4f)) luaL_error(L, "the view's clip plane's normal has no length");
            for (auto& v : n) v /= length;
            lua_getfield(L, clip, "strict");
            view.clip_strict = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            if (view.clip_strict && !view.opening) luaL_error(L, "a strict clip needs a through with an opening");
        }
        lua_pop(L, 1);
        view.scale = static_cast<float>(number_option(L, 2, "scale", 0.5, 0.125, 1, "a world view's scale is 0.125 to 1 of the game's picture"));
        view.shadows = static_cast<float>(number_option(L, 2, "shadows", 1, 0, 1, "a world view's shadows are 0 (none) to 1 (as far as the game's own)"));
        view.keep_ms = static_cast<std::uint32_t>(number_option(L, 2, "keep_ms", 5000, 0, 120000, "a world view's keep_ms is 0 to 120000"));
        lua_getfield(L, 2, "seen_through"); // (as every flag of the plugins' options: nil the default, else as Lua tells true)
        if (!lua_isnil(L, -1)) view.seen_through = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 2, "depth");
        view.depth = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        if (++plugin.view_calls_ > plugin.limits_.view_calls_per_tick) return result(L, std::format("asked more than {} times in one tick", plugin.limits_.view_calls_per_tick));
        return result(L, game_of(plugin).world_view(plugin.id(), slot, std::move(view)));
    }
    // doorways({a, b}, options) or doorways(nil): two doorways linked to each other, for 300 ms a call (so every tick):
    // the skater going into one comes out of the other as it was, its speed and its facing turned as the doorways turn,
    // the camera with it; ReSkate tells the crossing itself in each physics step (Extension/World/doorways.h): the
    // skater's centre passing an end's surface inside its rectangle, whatever way the end faces. Each end: {point (its
    // middle, on the surface), normal (out of the surface), right (along it; the end's up is normal x right, and right
    // on one end is carried to left on the other), half_width and half_height (0.2 to 5 m, its rectangle along right and
    // up), least_out (m/s along its normal, 0 to 40: what comes out of it is at least this fast that way; 0 default,
    // none), most_out (m/s, 0 to 60: else at most this fast; 0 default, no limit)}. The two are at least 0.5 m apart.
    // options (each, unless given, as in brackets below: holes, room_check and carry on, the numbers as given, every
    // other off): holes (true: the level's collision opened in the
    // openings near the skater, so it reaches the surface, and no footplant comes down on one, nor on an object left solid in it),
    // floor_fall (false: true, the ground under a skater on foot is open in the openings too, so it falls into a floor's as anything else does; else the game stands it on the
    // floor across the opening), objects (false: true, with holes objects placed in the level are opened in the openings
    // too, an object the park editor placed or a plugin's own entities; else the level's own collision alone), floor_angle (30: within this many degrees, 0 to 60, of facing up an end is a floor's),
    // reenter_ms (150, 0 to 5000: an end is not gone into again this soon after something came out of it), exit_solid_ms
    // (600, 0 to 5000: put out in front of the way out, not exact, its surface is solid this long, so nothing is pulled
    // back into it), room_check (true: an end whose way out has no room for the skater stays solid, and a skater on foot
    // come out of a wall's onto the ground found in front of it has its speed held level for a few steps; without it,
    // gravity takes that speed as it does out in the air), level_out (0: a half-life in
    // seconds, 0 to 1; a skater on its board come out leaning is brought upright, every physics step by what is left of
    // the lean times 1 - 2^(-dt / level_out), at least 10 degrees a second; 0.125 is quick), exact (false: true, the skater comes out exactly
    // where going through carries it, the level opened at the way out before it gets there, and on its board or as a
    // ragdoll every body's velocity its own, turned; false, put out in front of the way out), camera_hold_ms (0, 0 to 5000: as
    // camera.carry's hold_ms), bail_grace_ms (0, 0 to 1000: after a crossing, what the move itself makes of the skater's
    // contacts and pose is not a bail this long, as if nothing were solid while it is moved through), loop_gain (1, 0.9 to 1.1: the fall in the part of the step after the crossing, taken out before the speed
    // is turned, is given back times this; over 1 a fall between two floors' doorways loses a little speed every pass;
    // 1.008 keeps a fall's loop from running away), exit_centring (0, 0 to 40 m/s: coming out faster than this along the way out's normal,
    // or out of a slope's at any speed, the skater is moved toward the middle of the way out until every body of it is
    // exit_margin inside its rectangle, so a skater flung out clears its edges; 0, never), exit_margin (0.1, 0 to 1
    // m), unstick (false: true, a body that would come out inside what is beside the way out moves the skater away from
    // it along the surface first, its centre kept in front, before it is pushed out along the normal), keep_floor (false:
    // true, the ground behind a wall's doorway below its opening stays solid, so wheels rolling into a doorway at the
    // ground keep their support until the skater goes through; not for an end with a `behind`), keep_loaded (false: true, the game loads the world round
    // each end as round a player, collision and all, as its own teleport loads where it is going first: a far end is
    // there to come out into; two places of the game's sixteen), carry (true: false, a crossing is told by doorway_state
    // but the skater is not moved, turned or carried with the camera, for the plugin to move it its own way; the openings
    // stay open as ever, so it goes into the surface first; nor is the board). The skater's centre is its pelvis and its
    // speed its bodies' own. On its board or in a ragdoll the skater is turned whole; on its feet, about the upright
    // (rolling_turn, an option before, is not read now: turned whole, a skater on its board comes out as it went in). With
    // carry, the skater's board goes through on its own too while the skater is off it and away from it (dropped,
    // rolling or falling loose; gone in by the skater, it goes through once away from them, unless the skater's own
    // crossing took it along), its speed held to the way out's least_out and most_out as the skater's. Refused in a
    // session whose host turned teleporting or boosts off (as skater.set_velocity is), in a
    // competition, and while a throwdown runs. An end may also have `behind`: a guarded collision copy of this plugin's
    // (world.physics.copy_collision), what is beyond the other end put behind this one, solid while the skater goes
    // into this end. At most four calls a tick (nil, letting the pair go, always). True, or false and why.
    static int world_doorways(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.teleport", "reskate.world.doorways");
        need(L, plugin, "skater.control", "reskate.world.doorways");
        Game::DoorwayOptions options;
        if (lua_isnoneornil(L, 1)) return result(L, game_of(plugin).doorways(plugin.id(), std::nullopt, options));
        luaL_checktype(L, 1, LUA_TTABLE);
        std::array<Game::Doorway, 2> pair{};
        for (int i = 0; i < 2; ++i) {
            lua_rawgeti(L, 1, i + 1);
            if (!lua_istable(L, -1)) luaL_error(L, "doorways are two tables, {point, normal, right, half_width, half_height}");
            const int end = lua_gettop(L);
            auto& d = pair[static_cast<std::size_t>(i)];
            d.point = vector_field(L, end, "point", "a doorway's point");
            d.normal = direction_field(L, end, "normal", "a doorway's normal");
            d.right = direction_field(L, end, "right", "a doorway's right");
            for (const char* size : {"half_width", "half_height"}) {
                lua_getfield(L, end, size);
                if (!lua_isnumber(L, -1)) luaL_error(L, "a doorway's %s is a number (m)", size);
                lua_pop(L, 1);
            }
            d.half_width = static_cast<float>(number_option(L, end, "half_width", 0, 0.2, 5, "a doorway's half_width is 0.2 to 5 m"));
            d.half_height = static_cast<float>(number_option(L, end, "half_height", 0, 0.2, 5, "a doorway's half_height is 0.2 to 5 m"));
            d.least_out = static_cast<float>(number_option(L, end, "least_out", 0, 0, 40, "a doorway's least_out is 0 to 40 m/s"));
            d.most_out = static_cast<float>(number_option(L, end, "most_out", 0, 0, 60, "a doorway's most_out is 0 to 60 m/s"));
            // behind: a guarded collision copy of this plugin's (world.physics.copy_collision), what is beyond the other end
            // put behind this one: solid while the skater goes into this end, inside it, as what it is going into.
            lua_getfield(L, end, "behind");
            if (!lua_isnil(L, -1)) {
                const auto* value = static_cast<const collision_copy::CopyValue*>(luaL_checkudata(L, lua_gettop(L), collision_copy::type));
                if (value->owner != plugin.instance()) luaL_error(L, "a doorway's behind is a collision copy of this plugin");
                d.behind_owner = value->owner;
                d.behind = value->handle;
            }
            lua_pop(L, 2);
        }
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            const auto flag = [&](const char* name, bool& value) {
                lua_getfield(L, 2, name);
                if (!lua_isnil(L, -1)) value = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
            };
            flag("holes", options.holes);
            flag("floor_fall", options.floor_fall);
            flag("objects", options.objects);
            flag("room_check", options.room_check);
            flag("exact", options.exact);
            options.floor_angle = static_cast<float>(number_option(L, 2, "floor_angle", 30, 0, 60, "floor_angle is 0 to 60 degrees"));
            options.reenter_ms = static_cast<std::uint32_t>(number_option(L, 2, "reenter_ms", 150, 0, 5000, "reenter_ms is 0 to 5000"));
            options.exit_solid_ms = static_cast<std::uint32_t>(number_option(L, 2, "exit_solid_ms", 600, 0, 5000, "exit_solid_ms is 0 to 5000"));
            options.camera_hold_ms = static_cast<std::uint32_t>(number_option(L, 2, "camera_hold_ms", 0, 0, 5000, "camera_hold_ms is 0 to 5000"));
            options.level_out = static_cast<float>(number_option(L, 2, "level_out", 0, 0, 1, "level_out is 0 to 1 second"));
            options.bail_grace_ms = static_cast<std::uint32_t>(number_option(L, 2, "bail_grace_ms", 0, 0, 1000, "bail_grace_ms is 0 to 1000"));
            options.loop_gain = static_cast<float>(number_option(L, 2, "loop_gain", 1, 0.9, 1.1, "loop_gain is 0.9 to 1.1"));
            options.exit_centring = static_cast<float>(number_option(L, 2, "exit_centring", 0, 0, 40, "exit_centring is 0 to 40 m/s"));
            options.exit_margin = static_cast<float>(number_option(L, 2, "exit_margin", 0.1, 0, 1, "exit_margin is 0 to 1 m"));
            flag("unstick", options.unstick);
            flag("keep_floor", options.keep_floor);
            flag("keep_loaded", options.keep_loaded);
            flag("carry", options.carry);
        }
        if (++plugin.doorway_calls_ > plugin.limits_.doorway_calls_per_tick) return result(L, std::format("asked more than {} times in one tick", plugin.limits_.doorway_calls_per_tick));
        return result(L, game_of(plugin).doorways(plugin.id(), pair, options));
    }
    // doorway_state(): {held, holes (the level opened near the skater now), crossings (since ReSkate started), last_from
    // (1 or 2: the end the last crossing went into), last_ago_ms, why (the last crossing not made, or the opening): those
    // four only to the plugin holding the pair, carry (the held pair's carry option; true when none is held)}.
    static int world_doorway_state(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "skater.teleport", "reskate.world.doorway_state");
        const auto s = game_of(plugin).doorway_state(plugin.id());
        lua_createtable(L, 0, 7);
        lua_pushboolean(L, s.held);
        lua_setfield(L, -2, "held");
        lua_pushboolean(L, s.carry);
        lua_setfield(L, -2, "carry");
        lua_pushboolean(L, s.holes);
        lua_setfield(L, -2, "holes");
        field_number(L, "crossings", s.crossings);
        if (s.last_from) {
            field_number(L, "last_from", s.last_from);
            field_number(L, "last_ago_ms", s.last_ago_ms);
        }
        if (!s.why.empty()) field_text(L, "why", s.why);
        return 1;
    }
    // world.view_state(slot): {state = "off" | "waiting" (asked for, no picture yet) | "drawn" | "refused", why (when
    // refused, or what a waiting view waits for), width, height (its picture's, once known), age_ms (how old its newest picture is, once there is one),
    // fitted (drawn of its opening alone now, not whole), depth (drawn with its depth for the world shaders)}.
    static int world_view_state(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "world.view", "reskate.world.view_state");
        const auto s = game_of(plugin).world_view_state(plugin.id(), view_slot(L));
        lua_createtable(L, 0, 6);
        field_text(L, "state", s.state);
        if (!s.why.empty()) field_text(L, "why", s.why);
        if (s.width > 0 && s.height > 0) {
            field_number(L, "width", s.width);
            field_number(L, "height", s.height);
        }
        if (s.age_ms >= 0) field_number(L, "age_ms", s.age_ms);
        lua_pushboolean(L, s.fitted);
        lua_setfield(L, -2, "fitted");
        lua_pushboolean(L, s.depth);
        lua_setfield(L, -2, "depth");
        return 1;
    }
    // ---- ui.screen ---------------------------------------------------------------------------------------
    // screen(title, build): a full-screen screen, drawn while open() has it open; Esc closes it.
    static int screen(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "ui.screen", "reskate.ui.screen");
        std::size_t length = 0;
        const char* text = luaL_checklstring(L, 1, &length);
        const std::string title(text, length);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        if (title.empty() || title.size() > 40) luaL_argerror(L, 1, "a screen's title is 1 to 40 characters");
        if (plugin.screens_.size() >= 4) luaL_error(L, "at most 4 screens");
        for (const auto& entry : plugin.screens_)
            if (entry.title == title) luaL_error(L, "the screen \"%s\" is there already", title.c_str());
        // {dock = "left" | "right", width = 0.2 to 0.6}: beside the game instead of over it. {covers = true}: it covers the
        // whole window, so ReSkate's nametags, chat bubbles and S.K.A.T.E. board are not drawn while it is open, as in the
        // game's menus (not with a dock).
        int dock = 0;
        float width = 0.3f;
        bool covers = false;
        if (!lua_isnoneornil(L, 3)) {
            luaL_checktype(L, 3, LUA_TTABLE);
            lua_getfield(L, 3, "dock");
            if (!lua_isnil(L, -1)) {
                const std::string side = luaL_checkstring(L, -1);
                if (side == "left") dock = 1;
                else if (side == "right") dock = 2;
                else luaL_error(L, "a screen docks \"left\" or \"right\"");
            }
            lua_pop(L, 1);
            lua_getfield(L, 3, "panel");
            if (!lua_isnil(L, -1) && !lua_toboolean(L, -1)) {
                if (dock) luaL_error(L, "a screen without a panel has no dock");
                dock = 3;
            }
            lua_pop(L, 1);
            lua_getfield(L, 3, "width");
            if (!lua_isnil(L, -1)) {
                const double w = luaL_checknumber(L, -1);
                if (!(w >= 0.2 && w <= 0.6)) luaL_error(L, "a docked screen's width is 0.2 to 0.6 of the window");
                width = static_cast<float>(w);
            }
            lua_pop(L, 1);
            lua_getfield(L, 3, "covers");
            if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TBOOLEAN) luaL_error(L, "a screen's covers is true or false");
            covers = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            if (covers && (dock == 1 || dock == 2)) luaL_error(L, "a docked screen does not cover the window");
        }
        lua_pushvalue(L, 2);
        plugin.screens_.push_back({title, lua_ref(L, -1), dock, width, covers});
        lua_pop(L, 1);
        return 0;
    }
    // input.text(capture): what was typed since the last call while this plugin's screen is open; with
    // capture, the typing stays the plugin's (and Esc with it) for 300 ms more.
    static int input_text(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.text");
        const bool capture = lua_isnone(L, 1) || lua_toboolean(L, 1) != 0;
        const auto typed = plugin.open_screen_.empty() ? game_of(plugin).typed_text(false) : game_of(plugin).typed_text(capture);
        if (plugin.open_screen_.empty()) {
            lua_pushliteral(L, "");
            return 1;
        }
        lua_pushlstring(L, typed.data(), typed.size());
        return 1;
    }
    // room.open(), leave(), state(): the game menu's character room, the local skater shown in it.
    static int room_open(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "room", "reskate.room.open");
        // options = {quiet = true}: the game's own interface is not drawn while the plugin has the room.
        bool quiet = false;
        if (!lua_isnoneornil(L, 1)) {
            luaL_checktype(L, 1, LUA_TTABLE);
            lua_getfield(L, 1, "quiet");
            if (!lua_isnil(L, -1)) {
                luaL_checktype(L, -1, LUA_TBOOLEAN);
                quiet = lua_toboolean(L, -1) != 0;
            }
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).room_open(plugin.id(), quiet));
    }
    static int room_leave(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "room", "reskate.room.leave");
        game_of(plugin).room_leave(plugin.id());
        return 0;
    }
    // room.show(on, {skater = true}): the room's set and lights without the game's menu; the local
    // skater drawn in it unless skater = false. room.place(): where the room is.
    static int room_show(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "room", "reskate.room.show");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        bool skater = true;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            lua_getfield(L, 2, "skater");
            if (!lua_isnil(L, -1)) {
                luaL_checktype(L, -1, LUA_TBOOLEAN);
                skater = lua_toboolean(L, -1) != 0;
            }
            lua_pop(L, 1);
        }
        return result(L, game_of(plugin).room_show(plugin.id(), lua_toboolean(L, 1) != 0, skater));
    }
    static int room_place(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "room", "reskate.room.place");
        const auto at = game_of(plugin).room_place();
        lua_pushvector(L, at[0], at[1], at[2]);
        return 1;
    }
    static int room_state(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "room", "reskate.room.state");
        const auto s = game_of(plugin).room_state(plugin.id());
        lua_pushlstring(L, s.state.data(), s.state.size());
        if (s.why.empty()) return 1;
        lua_pushlstring(L, s.why.data(), s.why.size());
        return 2;
    }
    // input.cursor(): the mouse over the game window while this plugin's screen is open, or nil.
    static int input_cursor(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "input", "reskate.input.cursor");
        const auto c = plugin.open_screen_.empty() ? std::nullopt : game_of(plugin).cursor();
        if (!c) {
            lua_pushnil(L);
            return 1;
        }
        lua_createtable(L, 0, 7);
        lua_pushvector(L, c->x, c->y, 0);
        lua_setfield(L, -2, "position");
        lua_pushboolean(L, c->left);
        lua_setfield(L, -2, "left");
        lua_pushboolean(L, c->right);
        lua_setfield(L, -2, "right");
        lua_pushboolean(L, c->middle);
        lua_setfield(L, -2, "middle");
        lua_pushnumber(L, c->wheel);
        lua_setfield(L, -2, "wheel");
        lua_pushboolean(L, c->over_screen);
        lua_setfield(L, -2, "over_screen");
        return 1;
    }
    static int open(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "ui.screen", "reskate.ui.open");
        const std::string title = luaL_checkstring(L, 1);
        if (std::none_of(plugin.screens_.begin(), plugin.screens_.end(), [&](const auto& e) { return e.title == title; }))
            luaL_error(L, "there is no screen \"%s\"", title.c_str());
        plugin.open_screen_ = title;
        return 0;
    }
    static int close(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "ui.screen", "reskate.ui.close");
        plugin.open_screen_.clear();
        return 0;
    }

    static void install(Plugin& plugin, lua_State* L);
};

void install_world_api(Plugin& plugin, lua_State* L) { WorldApi::install(plugin, L); }
void deliver_preloads(Plugin& plugin) { WorldApi::deliver(plugin); }

void WorldApi::install(Plugin& plugin, lua_State* L) {
    (void)plugin;
    // The metatables of player tables (push_player) and of permissions; their own stay hidden.
    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, player_index, "player");
    lua_setfield(L, -2, "__index");
    lua_pushstring(L, "locked");
    lua_setfield(L, -2, "__metatable");
    lua_setfield(L, LUA_REGISTRYINDEX, "reskate.player");
    lua_createtable(L, 0, 2);
    lua_createtable(L, 0, 1);
    lua_pushcfunction(L, permissions_clone, "clone");
    lua_setfield(L, -2, "clone");
    lua_setreadonly(L, -1, true);
    lua_setfield(L, -2, "__index");
    lua_pushstring(L, "locked");
    lua_setfield(L, -2, "__metatable");
    lua_setfield(L, LUA_REGISTRYINDEX, "reskate.permissions");
    add_functions(L, "skater", {{"state", state}, {"surface_sound", surface_sound}, {"air_sounds", air_sounds}, {"foot_sounds", foot_sounds},
                                {"bushing_sounds", bushing_sounds}, {"noclip", noclip}, {"boost", boost}, {"freeze", freeze}, {"wipeout", wipeout}, {"skydive", skydive}, {"xray", xray},
                                {"shape_launch", shape_launch}, {"hide", hide_skater}, {"reach", reach}, {"carry", carry}, {"hand", hand}, {"joint", skater_joint}, {"pose", skater_pose}, {"pose_others", skater_pose_others},
                                {"read_pose", skater_read_pose}});
    add_functions(L, "board", {{"motion", board_motion}, {"bones", board_bones}, {"set", board_set}, {"mount", board_mount}, {"hide", board_hide}, {"clear", board_clear}, {"scale", board_scale},
                               {"park", board_park}, {"fit", board_fit}, {"toss", board_toss}, {"parameters", board_parameters},
                               {"set_parameter", board_set_parameter}, {"clear_parameter", board_clear_parameter}, {"parameter_scopes", board_parameter_scopes}});
    add_functions(L, "camera", {{"look", camera_look}, {"set", camera_set}, {"follow", camera_follow}, {"release", camera_release}, {"held", camera_held}, {"get", camera_get}, {"cycle", camera_cycle},
                                {"cut", camera_cut}, {"carry", camera_carry}, {"zoom", camera_zoom}, {"shift", camera_shift}});
    add_functions(L, "trainer", {{"set_point", set_point}, {"back", back}, {"hold_preset", hold_preset}});
    add_functions(L, "hud", {{"hide", hide_hud}, {"corner", hud_corner}, {"score_line", score_line}});
    add_functions(L, "time", {{"slow", slow}, {"speed", speed}});
    add_functions(L, "objects", {{"catalog", catalog}, {"list", objects}, {"place", place}, {"move", move}, {"remove", remove}});
    add_functions(L, "skater", {{"copy", skater_copy}, {"copy_shown", skater_copy_shown}});
    add_functions(L, "entities", {{"piece", entities_piece}, {"piece_remove", entities_piece_remove}, {"piece_ready", entities_piece_ready}});
    add_functions(L, "entities", {{"set", entities_set}, {"remove", entities_remove}, {"set_parameter", entities_set_parameter}, {"clear", entities_clear}, {"status", entities_status}, {"placed", entities_placed},
                                  {"ready", entities_ready}, {"blueprints", entities_blueprints},
                                  {"bounds", entities_bounds}});
    add_functions(L, "world", {{"set_time", set_time}, {"time", time_now}, {"set_control", set_control}, {"set_park", set_park}, {"controls", controls},
                               {"controls_text", controls_text}, {"set_atmosphere", set_atmosphere}, {"sun", sun}, {"sun_state", sun_state}, {"pick", world_pick}, {"probe", world_probe}, {"trace", world_trace}, {"map", world_map},
                               {"shader", world_shader_set}, {"shaders", world_shaders}, {"shader_data", world_shader_data}, {"shader_anchor", world_shader_anchor},
                               {"shader_cost", world_shader_cost}, {"shader_clock", world_shader_clock}, {"view", world_view}, {"view_state", world_view_state},
                               {"doorways", world_doorways}, {"doorway_state", world_doorway_state}});
    add_functions(L, "travel", {{"locations", locations}, {"levels", levels}, {"go", go}, {"load", load}});
    add_functions(L, "ai", {{"spawn", ai_spawn}, {"clear", ai_clear}, {"count", ai_count}});
    add_functions(L, "session", {{"skaters", skaters}, {"tag", tag}, {"nametags", nametags}, {"joint", session_joint}, {"touch", session_touch},
                                 {"touching", session_touching}, {"hide", session_hide}, {"hidden", session_hidden}, {"place", session_place},
                                 {"outfit", session_outfit}, {"hide_items", session_hide_items},
                                 {"raycast", session_raycast}});
    add_functions(L, "voice", {{"set_volume", voice_volume}});
    add_functions(L, "chat", {{"send", chat_send}, {"notice", chat_local}, {"command", chat_command}});
    add_functions(L, "animation", {{"play", animation_play}, {"stop", animation_stop}, {"playing", animation_playing}, {"replace", animation_replace},
                                   {"record", animation_record}, {"recorded", animation_recorded}, {"forget", animation_forget}, {"trick", animation_trick},
                                   {"seek", animation_seek}, {"pause", animation_pause}, {"time", animation_time}, {"info", animation_info},
                                   {"sample", animation_sample}, {"joints", animation_joints}, {"trim", animation_trim}, {"edit", animation_edit},
                                   {"save", animation_save}, {"game_clips", animation_game_clips},
                                   {"mirror", animation_mirror}, {"preload", animation_preload}});
    add_functions(L, "outfit", {{"set", outfit_set}, {"clear", outfit_clear}, {"find", outfit_find}, {"slots", outfit_slots}, {"status", outfit_status}, {"stand_ins", outfit_stand_ins}});
    add_functions(L, "audio", {{"play", audio_play}, {"set", audio_set}, {"stop", audio_stop}, {"playing", audio_playing}, {"preload", audio_preload},
                               {"levels", audio_levels}, {"spectrum", audio_spectrum}, {"beat", audio_beat}, {"ambience", audio_ambience}});
    add_functions(L, "server", {{"kick", server_kick}, {"say", server_say}, {"tell", server_tell}, {"move", server_move},
                                {"ban", server_ban}, {"unban", server_unban}, {"parks", server_parks}, {"park_spawn", server_park_spawn},
                                {"park_remove", server_park_remove}, {"card", server_card}, {"poll", server_poll}, {"poll_close", server_poll_close},
                                {"hide", server_hide}, {"unhide", server_unhide}});
    add_functions(L, "throwdowns", {{"state", throwdown_state}, {"host", throwdown_host}, {"cancel", throwdown_cancel}, {"hosting", throwdown_hosting},
                                    {"mode", throwdown_mode}, {"remove_mode", throwdown_remove_mode}});
    add_functions(L, "music", {{"current", current}, {"play", play}, {"pause", pause}, {"next", next}, {"previous", previous},
                               {"game", game_current}, {"game_next", game_next}, {"levels", music_levels}, {"spectrum", music_spectrum},
                               {"beat", music_beat}, {"samples", music_samples}});
    add_functions(L, "progression", {{"get", progress}});
    add_functions(L, "settings", {{"game", setting}, {"names", setting_names}, {"set", setting_set}});
    add_functions(L, "input", {{"bind", bind}, {"flight", input_flight}, {"gamepad", input_gamepad}, {"joystick", input_joystick}, {"joysticks", input_joysticks}, {"capture", input_capture}, {"rumble", input_rumble},
                               {"write", input_write}, {"hide", input_hide}, {"cursor", input_cursor}, {"text", input_text}});
    add_functions(L, "room", {{"open", room_open}, {"leave", room_leave}, {"state", room_state}, {"show", room_show}, {"place", room_place}});
    add_functions(L, "ui", {{"screen", screen}, {"open", open}, {"close", close}});
    add_functions(L, "screen", {{"look", screen_look}, {"slap", screen_slap}, {"shader", screen_shader}, {"shaders", screen_shaders}});
}

std::uint32_t combo_of(std::string_view name) {
    constexpr std::array<std::pair<std::string_view, std::uint32_t>, 16> pad{{
        {"up", 0x1}, {"down", 0x2}, {"left", 0x4}, {"right", 0x8}, {"start", 0x10}, {"back", 0x20}, {"l3", 0x40}, {"r3", 0x80},
        {"lb", 0x100}, {"rb", 0x200}, {"a", 0x1000}, {"b", 0x2000}, {"x", 0x4000}, {"y", 0x8000}, {"lt", 0x10000}, {"rt", 0x20000},
    }};
    std::array<std::uint64_t, 4> keys{};
    std::uint32_t buttons = 0;
    bool keyboard = false, controller = false;
    std::size_t start = 0;
    while (start <= name.size()) {
        const auto end = std::min(name.find('+', start), name.size());
        std::string part(name.substr(start, end - start));
        for (auto& c : part) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        start = end + 1;
        if (part.starts_with("pad.")) {
            const auto button = std::string_view(part).substr(4);
            const auto found = std::find_if(pad.begin(), pad.end(), [&](const auto& p) { return p.first == button; });
            if (found == pad.end()) return 0;
            buttons |= found->second;
            controller = true;
            continue;
        }
        unsigned key = 0;
        if (part == "ctrl") key = 0x11;
        else if (part == "shift") key = 0x10;
        else if (part == "alt") key = 0x12;
        else if (part == "space") key = 0x20;
        else if (part.size() == 1 && ((part[0] >= 'a' && part[0] <= 'z') || (part[0] >= '0' && part[0] <= '9')))
            key = part[0] >= 'a' ? static_cast<unsigned>(part[0] - 32) : static_cast<unsigned>(part[0]);
        else if (part.size() >= 2 && part[0] == 'f') {
            unsigned n = 0;
            if (std::from_chars(part.data() + 1, part.data() + part.size(), n).ec != std::errc{} || n < 1 || n > 12) return 0;
            key = 0x70 + n - 1;
        } else return 0;
        keys[key / 64] |= std::uint64_t{1} << (key % 64);
        keyboard = true;
    }
    if (keyboard == controller) return 0; // a key or a pad combo, not both, and not nothing
    if (controller) return buttons;
    std::uint32_t value = 0x40000000u; // as controller_bindings.h's keyboard_binding_from_keys
    unsigned count = 0;
    const auto id_of = [](unsigned key) -> unsigned {
        if (key >= '0' && key <= '9') return key - '0' + 1;
        if (key >= 'A' && key <= 'Z') return key - 'A' + 11;
        if (key == 0x20) return 37;
        if (key >= 0x70 && key <= 0x7b) return key - 0x70 + 38;
        if (key == 0x11) return 50;
        if (key == 0x10) return 51;
        if (key == 0x12) return 52;
        return 0;
    };
    unsigned single = 0;
    for (unsigned key = 0; key < 256; ++key) {
        if (!(keys[key / 64] & (std::uint64_t{1} << (key % 64)))) continue;
        if (count == 5) return 0;
        single = key;
        ++count;
    }
    if (count == 1) return 0x80000000u | single;
    // Chord ids go in ascending order.
    std::vector<unsigned> ids;
    for (unsigned key = 0; key < 256; ++key)
        if (keys[key / 64] & (std::uint64_t{1} << (key % 64))) ids.push_back(id_of(key));
    std::sort(ids.begin(), ids.end());
    for (std::size_t i = 0; i < ids.size(); ++i) value |= ids[i] << (i * 6);
    return value;
}
}
