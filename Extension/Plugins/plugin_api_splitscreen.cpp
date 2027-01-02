#include "plugin_api.h"
#include "plugin_game.h"
#include "Extension/Splitscreen/splitscreen_model.h"
#include "lua.h"
#include "lualib.h"
#include <cmath>
#include <cstdint>
#include <string>

namespace dingosdk::plugins {
namespace {

constexpr std::int64_t kMaxMonitorIndex = 64;

Plugin& require_splitscreen_client(lua_State* L, const char* permission, const char* fn) {
    auto& plugin = permitted(L, permission, fn);
    if (is_authority(plugin)) luaL_error(L, "%s is client phase only", fn);
    return plugin;
}

std::int64_t checked_int_arg(lua_State* L, int index, std::int64_t low, std::int64_t high, const char* what) {
    luaL_checktype(L, index, LUA_TNUMBER);
    const double raw = lua_tonumber(L, index);
    if (!std::isfinite(raw) || std::floor(raw) != raw ||
        raw < static_cast<double>(low) || raw > static_cast<double>(high)) {
        luaL_argerror(L, index, what);
    }
    return static_cast<std::int64_t>(raw);
}

std::uint32_t checked_guest_slot(lua_State* L, int index) {
    return static_cast<std::uint32_t>(checked_int_arg(L, index, 1, 3, "guest slot must be an integer 1..3"));
}

std::uint32_t checked_player_slot(lua_State* L, int index) {
    return static_cast<std::uint32_t>(checked_int_arg(L, index, 0, 3, "player slot must be an integer 0..3"));
}

std::uint32_t checked_pad_slot(lua_State* L, int index, bool allow_unassigned = false) {
    luaL_checktype(L, index, LUA_TNUMBER);
    const double raw = lua_tonumber(L, index);
    if (std::isfinite(raw) && std::floor(raw) == raw) {
        if (raw >= 0.0 && raw <= 3.0) return static_cast<std::uint32_t>(raw);
        if (allow_unassigned && raw == static_cast<double>(splitscreen::kUnassignedPad)) {
            return splitscreen::kUnassignedPad;
        }
    }
    luaL_argerror(L, index, allow_unassigned ? "pad slot must be an integer 0..3 or 255" : "pad slot must be an integer 0..3");
}

std::size_t checked_monitor_slot(lua_State* L, int index) {
    return static_cast<std::size_t>(checked_int_arg(
        L, index, 0, static_cast<std::int64_t>(splitscreen::kMaxMonitors - 1), "monitor index must be an integer 0..3"));
}

splitscreen::Layout checked_layout(lua_State* L, int index) {
    const std::string text = checked_text(L, index, 32, "the layout");
    const auto parsed = splitscreen::parse_layout_strict(text);
    if (!parsed) luaL_argerror(L, index, "layout must be 'horizontal', 'vertical', or 'multi_monitor'");
    return *parsed;
}

splitscreen::AudioMode checked_audio_mode(lua_State* L, int index) {
    const std::string text = checked_text(L, index, 32, "the audio mode");
    const auto parsed = splitscreen::parse_audio_mode_strict(text);
    if (!parsed) luaL_argerror(L, index, "audio mode must be 'full_both', 'spatial_pan', or 'mute_guest'");
    return *parsed;
}

// ---- reskate.process.* (permission: "process") --------------------------------------------------

static int proc_enable(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.enable");
    game_of(plugin).splitscreen_enable(lua_toboolean(L, 1) != 0);
    return 0;
}

static int proc_is_enabled(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.is_enabled");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_enabled());
    return 1;
}

static int proc_spawn_guest(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.spawn_guest");
    const std::uint32_t slot = checked_guest_slot(L, 1);
    const std::uint32_t pad = lua_isnoneornil(L, 2) ? 0u : checked_pad_slot(L, 2, true);
    game_of(plugin).splitscreen_spawn_guest(slot, pad);
    return 0;
}

static int proc_despawn_guest(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.despawn_guest");
    game_of(plugin).splitscreen_despawn_guest(checked_guest_slot(L, 1));
    return 0;
}

static int proc_despawn_all_guests(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.despawn_all_guests");
    game_of(plugin).splitscreen_despawn_all_guests();
    return 0;
}

static int proc_is_guest_spawned(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.is_guest_spawned");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_guest_spawned(checked_guest_slot(L, 1)));
    return 1;
}

static int proc_active_guest_count(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.active_guest_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_active_guest_count()));
    return 1;
}

static int proc_active_player_count(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.active_player_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_active_player_count()));
    return 1;
}

static int proc_is_guest(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.is_guest");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_guest());
    return 1;
}

static int proc_guest_slot(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.guest_slot");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_guest_slot()));
    return 1;
}

static int proc_is_active(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.is_active");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_active());
    return 1;
}

static int proc_dropout(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.dropout");
    game_of(plugin).splitscreen_dropout();
    return 0;
}

static int proc_teleport_guest_to_p1(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.teleport_guest_to_p1");
    game_of(plugin).splitscreen_teleport_guest_to_p1(checked_guest_slot(L, 1));
    return 0;
}

static int proc_set_verbose_logging(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.set_verbose_logging");
    game_of(plugin).splitscreen_set_verbose_logging(plugin.id(), lua_toboolean(L, 1) != 0);
    return 0;
}

static int proc_is_verbose_logging(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "process", "reskate.process.is_verbose_logging");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_verbose_logging());
    return 1;
}

// ---- reskate.window.* (permission: "window") ----------------------------------------------------

static int win_set_layout(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.set_layout");
    game_of(plugin).splitscreen_set_layout(splitscreen::layout_name(checked_layout(L, 1)));
    return 0;
}

static int win_get_layout(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.get_layout");
    const auto layout = game_of(plugin).splitscreen_get_layout();
    lua_pushlstring(L, layout.data(), layout.size());
    return 1;
}

static int win_monitor_count(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.monitor_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_monitor_count()));
    return 1;
}

static int win_get_monitors_info(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.get_monitors_info");
    const auto monitors = game_of(plugin).splitscreen_get_monitors_info();
    lua_createtable(L, static_cast<int>(monitors.size()), 0);
    for (std::size_t i = 0; i < monitors.size(); ++i) {
        const auto& m = monitors[i];
        lua_createtable(L, 0, 5);
        lua_pushinteger(L, static_cast<lua_Integer>(m.index));
        lua_setfield(L, -2, "index");
        lua_pushlstring(L, m.name.data(), m.name.size());
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, static_cast<lua_Integer>(m.width));
        lua_setfield(L, -2, "width");
        lua_pushinteger(L, static_cast<lua_Integer>(m.height));
        lua_setfield(L, -2, "height");
        lua_pushboolean(L, m.is_primary);
        lua_setfield(L, -2, "is_primary");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

static int win_identify_monitors(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.identify_monitors");
    game_of(plugin).splitscreen_identify_monitors();
    return 0;
}

static int win_get_primary_monitor(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.get_primary_monitor");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_get_primary_monitor()));
    return 1;
}

static int win_get_player_monitor(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.get_player_monitor");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_get_player_monitor(checked_player_slot(L, 1))));
    return 1;
}

static int win_set_player_monitor(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.set_player_monitor");
    const std::uint32_t slot = checked_player_slot(L, 1);
    const auto mon = static_cast<std::uint32_t>(
        checked_int_arg(L, 2, 0, kMaxMonitorIndex, "monitor index must be an integer 0..64"));
    game_of(plugin).splitscreen_set_player_monitor(slot, mon);
    return 0;
}

static int win_get_monitor_layout(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.get_monitor_layout");
    const std::size_t mon = checked_monitor_slot(L, 1);
    const auto layout = game_of(plugin).splitscreen_get_monitor_layout(mon);
    lua_pushlstring(L, layout.data(), layout.size());
    return 1;
}

static int win_set_monitor_layout(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.set_monitor_layout");
    const std::size_t mon = checked_monitor_slot(L, 1);
    game_of(plugin).splitscreen_set_monitor_layout(mon, splitscreen::layout_name(checked_layout(L, 2)));
    return 0;
}

static int win_is_in_cas(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "window", "reskate.window.is_in_cas");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_in_cas());
    return 1;
}

// ---- reskate.input.* (permission: "input") ------------------------------------------------------

static int inp_get_player_pad(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "input", "reskate.input.get_player_pad");
    lua_pushinteger(L, static_cast<lua_Integer>(game_of(plugin).splitscreen_get_player_pad(checked_player_slot(L, 1))));
    return 1;
}

static int inp_set_player_pad(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "input", "reskate.input.set_player_pad");
    const std::uint32_t slot = checked_player_slot(L, 1);
    const std::uint32_t pad = checked_pad_slot(L, 2, false);
    game_of(plugin).splitscreen_set_player_pad(slot, pad);
    return 0;
}

static int inp_is_pad_connected(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "input", "reskate.input.is_pad_connected");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_pad_connected(checked_pad_slot(L, 1, false)));
    return 1;
}

static int inp_is_guest_rumble(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "input", "reskate.input.is_guest_rumble");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_guest_rumble());
    return 1;
}

static int inp_set_guest_rumble(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "input", "reskate.input.set_guest_rumble");
    game_of(plugin).splitscreen_set_guest_rumble(lua_toboolean(L, 1) != 0);
    return 0;
}

// ---- reskate.audio.* (permission: "audio") ------------------------------------------------------

static int aud_set_mode(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "audio", "reskate.audio.set_mode");
    game_of(plugin).splitscreen_set_audio_mode(splitscreen::audio_mode_name(checked_audio_mode(L, 1)));
    return 0;
}

static int aud_get_mode(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "audio", "reskate.audio.get_mode");
    const auto mode = game_of(plugin).splitscreen_get_audio_mode();
    lua_pushlstring(L, mode.data(), mode.size());
    return 1;
}

static int aud_set_inverted(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "audio", "reskate.audio.set_inverted");
    game_of(plugin).splitscreen_set_audio_inverted(lua_toboolean(L, 1) != 0);
    return 0;
}

static int aud_is_inverted(lua_State* L) {
    auto& plugin = require_splitscreen_client(L, "audio", "reskate.audio.is_inverted");
    lua_pushboolean(L, game_of(plugin).splitscreen_is_audio_inverted());
    return 1;
}

} // namespace

void install_splitscreen_api([[maybe_unused]] Plugin& plugin, lua_State* L) {
    add_functions(L, "process", {
        {"enable", proc_enable},
        {"is_enabled", proc_is_enabled},
        {"spawn_guest", proc_spawn_guest},
        {"despawn_guest", proc_despawn_guest},
        {"despawn_all_guests", proc_despawn_all_guests},
        {"is_guest_spawned", proc_is_guest_spawned},
        {"active_guest_count", proc_active_guest_count},
        {"active_player_count", proc_active_player_count},
        {"is_guest", proc_is_guest},
        {"guest_slot", proc_guest_slot},
        {"is_active", proc_is_active},
        {"dropout", proc_dropout},
        {"teleport_guest_to_p1", proc_teleport_guest_to_p1},
        {"set_verbose_logging", proc_set_verbose_logging},
        {"is_verbose_logging", proc_is_verbose_logging},
    });

    add_functions(L, "window", {
        {"set_layout", win_set_layout},
        {"get_layout", win_get_layout},
        {"monitor_count", win_monitor_count},
        {"get_monitors_info", win_get_monitors_info},
        {"identify_monitors", win_identify_monitors},
        {"get_primary_monitor", win_get_primary_monitor},
        {"get_player_monitor", win_get_player_monitor},
        {"set_player_monitor", win_set_player_monitor},
        {"get_monitor_layout", win_get_monitor_layout},
        {"set_monitor_layout", win_set_monitor_layout},
        {"is_in_cas", win_is_in_cas},
    });

    add_functions(L, "input", {
        {"get_player_pad", inp_get_player_pad},
        {"set_player_pad", inp_set_player_pad},
        {"is_pad_connected", inp_is_pad_connected},
        {"is_guest_rumble", inp_is_guest_rumble},
        {"set_guest_rumble", inp_set_guest_rumble},
    });

    add_functions(L, "audio", {
        {"set_mode", aud_set_mode},
        {"get_mode", aud_get_mode},
        {"set_inverted", aud_set_inverted},
        {"is_inverted", aud_is_inverted},
    });
}

} // namespace dingosdk::plugins
