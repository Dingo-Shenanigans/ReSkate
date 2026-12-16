#include "plugin_api.h"
#include "plugin_game.h"
#include "lua.h"
#include "lualib.h"

namespace dingosdk::plugins {

struct SplitscreenApi {
    static Game& game(Plugin& plugin) { return plugin.services_.game(); }
};

namespace {

Game& game(Plugin& plugin) { return SplitscreenApi::game(plugin); }

// ---- reskate.process.* (permission: "process") --------------------------------------------------

static int proc_enable(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.enable");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_enable(on);
    return 0;
}

static int proc_is_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.is_enabled");
    lua_pushboolean(L, game(plugin).splitscreen_is_enabled());
    return 1;
}

static int proc_spawn_p2(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.spawn_p2");
    game(plugin).splitscreen_spawn_p2();
    return 0;
}

static int proc_despawn_p2(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.despawn_p2");
    game(plugin).splitscreen_despawn_p2();
    return 0;
}

static int proc_spawn_guest(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.spawn_guest");
    const auto slot = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const auto pad = static_cast<std::uint32_t>(luaL_optinteger(L, 2, 0));
    game(plugin).splitscreen_spawn_guest(slot, pad);
    return 0;
}

static int proc_despawn_guest(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.despawn_guest");
    const auto slot = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    game(plugin).splitscreen_despawn_guest(slot);
    return 0;
}

static int proc_despawn_all_guests(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.despawn_all_guests");
    game(plugin).splitscreen_despawn_all_guests();
    return 0;
}

static int proc_is_guest_spawned(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.is_guest_spawned");
    const auto slot = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_guest_spawned(slot));
    return 1;
}

static int proc_is_p2_spawned(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.is_p2_spawned");
    lua_pushboolean(L, game(plugin).splitscreen_is_p2_spawned());
    return 1;
}

static int proc_active_player_count(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.active_player_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_active_player_count()));
    return 1;
}

static int proc_is_guest(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.is_guest");
    lua_pushboolean(L, game(plugin).splitscreen_is_guest());
    return 1;
}

static int proc_guest_slot(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.guest_slot");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_guest_slot()));
    return 1;
}

static int proc_is_active(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.is_active");
    lua_pushboolean(L, game(plugin).splitscreen_is_active());
    return 1;
}

static int proc_get_map_switch_status(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.get_map_switch_status");
    const auto st = game(plugin).splitscreen_get_map_switch_status();
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, st.active);
    lua_setfield(L, -2, "active");
    lua_pushinteger(L, static_cast<lua_Integer>(st.active_slot));
    lua_setfield(L, -2, "active_slot");
    lua_pushlstring(L, st.map.data(), st.map.size());
    lua_setfield(L, -2, "map");
    return 1;
}

static int proc_dropout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.dropout");
    game(plugin).splitscreen_dropout();
    return 0;
}

static int proc_teleport_guest_to_p1(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.teleport_guest_to_p1");
    const auto slot = static_cast<std::uint32_t>(luaL_optinteger(L, 1, 1));
    game(plugin).splitscreen_teleport_guest_to_p1(slot);
    return 0;
}

static int proc_teleport_p2(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.teleport_p2_to_p1");
    game(plugin).splitscreen_teleport_p2_to_p1();
    return 0;
}

static int proc_set_verbose_logging(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.set_verbose_logging");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_verbose_logging(on);
    return 0;
}

static int proc_is_verbose_logging(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.is_verbose_logging");
    lua_pushboolean(L, game(plugin).splitscreen_is_verbose_logging());
    return 1;
}

static int proc_status(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "process", "reskate.process.status");
    const auto str = game(plugin).splitscreen_status();
    lua_pushlstring(L, str.data(), str.size());
    return 1;
}

// ---- reskate.window.* (permission: "window") ----------------------------------------------------

static int win_set_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.set_layout");
    const std::string text = checked_text(L, 1, 32, "the layout name");
    game(plugin).splitscreen_set_layout(text);
    return 0;
}

static int win_get_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.get_layout");
    const auto name = game(plugin).splitscreen_get_layout();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int win_set_preserve_aspect(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.set_preserve_aspect");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_preserve_aspect(on);
    return 0;
}

static int win_is_preserve_aspect(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.is_preserve_aspect");
    lua_pushboolean(L, game(plugin).splitscreen_is_preserve_aspect());
    return 1;
}

static int win_monitor_count(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.monitor_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_monitor_count()));
    return 1;
}

static int win_get_monitors_info(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.get_monitors_info");
    const auto list = game(plugin).splitscreen_get_monitors_info();
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        lua_createtable(L, 0, 5);
        lua_pushinteger(L, static_cast<lua_Integer>(list[static_cast<std::size_t>(i)].index));
        lua_setfield(L, -2, "index");
        lua_pushlstring(L, list[static_cast<std::size_t>(i)].name.data(), list[static_cast<std::size_t>(i)].name.size());
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, static_cast<lua_Integer>(list[static_cast<std::size_t>(i)].width));
        lua_setfield(L, -2, "width");
        lua_pushinteger(L, static_cast<lua_Integer>(list[static_cast<std::size_t>(i)].height));
        lua_setfield(L, -2, "height");
        lua_pushboolean(L, list[static_cast<std::size_t>(i)].is_primary);
        lua_setfield(L, -2, "is_primary");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int win_identify_monitors(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.identify_monitors");
    game(plugin).splitscreen_identify_monitors();
    return 0;
}

static int win_get_primary_monitor(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.get_primary_monitor");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_get_primary_monitor()));
    return 1;
}

static int win_get_player_monitor(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.get_player_monitor");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushinteger(L, game(plugin).splitscreen_get_player_monitor(player));
    return 1;
}

static int win_set_player_monitor(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.set_player_monitor");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const auto monitor = static_cast<std::uint32_t>(luaL_checkinteger(L, 2));
    game(plugin).splitscreen_set_player_monitor(player, monitor);
    return 0;
}

static int win_get_monitor_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.get_monitor_layout");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    const auto name = game(plugin).splitscreen_get_monitor_layout(monitor);
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int win_set_monitor_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.set_monitor_layout");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    const std::string text = checked_text(L, 2, 32, "the layout name");
    game(plugin).splitscreen_set_monitor_layout(monitor, text);
    return 0;
}

static int win_is_in_cas(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "window", "reskate.window.is_in_cas");
    lua_pushboolean(L, game(plugin).splitscreen_is_in_cas());
    return 1;
}

// ---- reskate.input.* extensions (permission: "input") -------------------------------------------

static int inp_set_pad(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "input", "reskate.input.set_player_pad");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const auto pad = static_cast<std::uint32_t>(luaL_checkinteger(L, 2));
    game(plugin).splitscreen_set_pad(player, pad);
    return 0;
}

static int inp_set_guest_pad(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "input", "reskate.input.set_guest_pad");
    const auto pad = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    game(plugin).splitscreen_set_pad(game(plugin).splitscreen_guest_slot(), pad);
    return 0;
}

static int inp_get_pad(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "input", "reskate.input.get_player_pad");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushinteger(L, game(plugin).splitscreen_get_pad(player));
    return 1;
}

static int inp_is_pad_connected(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "input", "reskate.input.is_pad_connected");
    const auto pad = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_pad_connected(pad));
    return 1;
}

static int inp_is_guest_rumble(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "input", "reskate.input.is_guest_rumble");
    lua_pushboolean(L, game(plugin).splitscreen_is_guest_rumble());
    return 1;
}

static int inp_set_guest_rumble(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "input", "reskate.input.set_guest_rumble");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_guest_rumble(on);
    return 0;
}

// ---- reskate.audio.* extensions (permission: "audio") -------------------------------------------

static int aud_set_mode(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "audio", "reskate.audio.set_mode");
    const std::string text = checked_text(L, 1, 32, "the audio mode name");
    game(plugin).splitscreen_set_audio_mode(text);
    return 0;
}

static int aud_get_mode(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "audio", "reskate.audio.get_mode");
    const auto name = game(plugin).splitscreen_get_audio_mode();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int aud_set_inverted(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "audio", "reskate.audio.set_inverted");
    const bool inverted = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_audio_inverted(inverted);
    return 0;
}

static int aud_is_inverted(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "audio", "reskate.audio.is_inverted");
    lua_pushboolean(L, game(plugin).splitscreen_is_audio_inverted());
    return 1;
}

// ---- reskate.graphics.* (permission: "graphics") ------------------------------------------------

static int gfx_is_optimize_graphics(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.is_optimize_graphics");
    lua_pushboolean(L, game(plugin).splitscreen_is_optimize_graphics());
    return 1;
}

static int gfx_set_optimize_graphics(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.set_optimize_graphics");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_optimize_graphics(on);
    return 0;
}

static int gfx_get_graphics_preset(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.get_graphics_preset");
    const auto name = game(plugin).splitscreen_get_graphics_preset();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int gfx_set_graphics_preset(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.set_graphics_preset");
    const std::string text = checked_text(L, 1, 32, "the graphics preset");
    game(plugin).splitscreen_set_graphics_preset(text);
    return 0;
}

static int gfx_get_graphics_presets(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.get_graphics_presets");
    const auto presets = game(plugin).splitscreen_get_graphics_presets();
    lua_createtable(L, static_cast<int>(presets.size()), 0);
    for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
        lua_pushlstring(L, presets[static_cast<std::size_t>(i)].data(), presets[static_cast<std::size_t>(i)].size());
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int gfx_get_target_framerate(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.get_target_framerate");
    const auto fps = game(plugin).splitscreen_get_target_framerate();
    lua_pushlstring(L, fps.data(), fps.size());
    return 1;
}

static int gfx_set_target_framerate(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.set_target_framerate");
    const std::string text = checked_text(L, 1, 32, "the target framerate");
    game(plugin).splitscreen_set_target_framerate(text);
    return 0;
}

static int gfx_is_show_fps(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.is_show_fps");
    lua_pushboolean(L, game(plugin).splitscreen_is_show_fps());
    return 1;
}

static int gfx_set_show_fps(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.set_show_fps");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_show_fps(on);
    return 0;
}

static int gfx_is_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.is_hdr_enabled");
    lua_pushboolean(L, game(plugin).splitscreen_is_hdr_enabled());
    return 1;
}

static int gfx_is_splitscreen_profile_active(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.is_splitscreen_profile_active");
    lua_pushboolean(L, game(plugin).splitscreen_is_splitscreen_profile_active());
    return 1;
}

static int gfx_set_splitscreen_profile_active(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.set_splitscreen_profile_active");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_splitscreen_profile_active(on);
    return 0;
}

static int gfx_is_monitor_windows_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.is_monitor_windows_hdr_enabled");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_monitor_windows_hdr(monitor));
    return 1;
}

static int gfx_is_monitor_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.is_monitor_hdr_enabled");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_monitor_hdr(monitor));
    return 1;
}

static int gfx_set_monitor_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.set_monitor_hdr_enabled");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    const bool on = lua_toboolean(L, 2) != 0;
    game(plugin).splitscreen_set_monitor_hdr(monitor, on);
    return 0;
}

static int gfx_apply_tier_setting(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.apply_tier_setting");
    const std::string key = checked_text(L, 1, 64, "the setting key");
    const std::string value = checked_text(L, 2, 64, "the setting value");
    lua_pushboolean(L, game(plugin).splitscreen_apply_tier_setting(key, value));
    return 1;
}

static int gfx_read_tier_setting(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.read_tier_setting");
    const std::string key = checked_text(L, 1, 64, "the setting key");
    const auto val = game(plugin).splitscreen_read_tier_setting(key);
    lua_pushlstring(L, val.data(), val.size());
    return 1;
}

static int gfx_request_tier_rebuild(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.request_tier_rebuild");
    game(plugin).splitscreen_request_tier_rebuild();
    return 0;
}

static int gfx_get_frame_work_ms(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.get_frame_work_ms");
    const auto stats = game(plugin).splitscreen_get_frame_work_ms();
    if (!stats.valid) {
        lua_pushnumber(L, 0.0);
        lua_pushnumber(L, 0.0);
        return 2;
    }
    lua_pushnumber(L, static_cast<lua_Number>(stats.avg_ms));
    lua_pushnumber(L, static_cast<lua_Number>(stats.p99_ms));
    return 2;
}

static int gfx_get_frame_present_ms(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "graphics", "reskate.graphics.get_frame_present_ms");
    const auto stats = game(plugin).splitscreen_get_frame_present_ms();
    if (!stats.valid) {
        lua_pushnumber(L, 0.0);
        lua_pushnumber(L, 0.0);
        return 2;
    }
    lua_pushnumber(L, static_cast<lua_Number>(stats.avg_ms));
    lua_pushnumber(L, static_cast<lua_Number>(stats.p99_ms));
    return 2;
}

} // namespace

void install_splitscreen_api([[maybe_unused]] Plugin& plugin, lua_State* L) {
    add_functions(L, "process", {
        {"enable", proc_enable},
        {"is_enabled", proc_is_enabled},
        {"spawn_p2", proc_spawn_p2},
        {"despawn_p2", proc_despawn_p2},
        {"spawn_guest", proc_spawn_guest},
        {"despawn_guest", proc_despawn_guest},
        {"despawn_all_guests", proc_despawn_all_guests},
        {"is_guest_spawned", proc_is_guest_spawned},
        {"is_p2_spawned", proc_is_p2_spawned},
        {"active_player_count", proc_active_player_count},
        {"is_guest", proc_is_guest},
        {"guest_slot", proc_guest_slot},
        {"is_active", proc_is_active},
        {"get_map_switch_status", proc_get_map_switch_status},
        {"dropout", proc_dropout},
        {"teleport_guest_to_p1", proc_teleport_guest_to_p1},
        {"teleport_p2_to_p1", proc_teleport_p2},
        {"set_verbose_logging", proc_set_verbose_logging},
        {"is_verbose_logging", proc_is_verbose_logging},
        {"status", proc_status},
        {"status_string", proc_status}
    });

    add_functions(L, "window", {
        {"set_layout", win_set_layout},
        {"get_layout", win_get_layout},
        {"set_preserve_aspect", win_set_preserve_aspect},
        {"is_preserve_aspect", win_is_preserve_aspect},
        {"set_preserve_aspect_ratio", win_set_preserve_aspect},
        {"is_preserve_aspect_ratio", win_is_preserve_aspect},
        {"monitor_count", win_monitor_count},
        {"get_monitors_info", win_get_monitors_info},
        {"identify_monitors", win_identify_monitors},
        {"get_primary_monitor", win_get_primary_monitor},
        {"get_player_monitor", win_get_player_monitor},
        {"set_player_monitor", win_set_player_monitor},
        {"get_monitor_layout", win_get_monitor_layout},
        {"set_monitor_layout", win_set_monitor_layout},
        {"is_in_cas", win_is_in_cas}
    });

    add_functions(L, "input", {
        {"set_pad", inp_set_pad},
        {"get_pad", inp_get_pad},
        {"get_player_pad", inp_get_pad},
        {"set_player_pad", inp_set_pad},
        {"set_guest_pad", inp_set_guest_pad},
        {"is_pad_connected", inp_is_pad_connected},
        {"is_guest_rumble", inp_is_guest_rumble},
        {"set_guest_rumble", inp_set_guest_rumble}
    });

    add_functions(L, "audio", {
        {"set_mode", aud_set_mode},
        {"get_mode", aud_get_mode},
        {"set_audio_mode", aud_set_mode},
        {"get_audio_mode", aud_get_mode},
        {"set_inverted", aud_set_inverted},
        {"is_inverted", aud_is_inverted},
        {"set_audio_inverted", aud_set_inverted},
        {"is_audio_inverted", aud_is_inverted}
    });

    add_functions(L, "graphics", {
        {"is_optimize_graphics", gfx_is_optimize_graphics},
        {"set_optimize_graphics", gfx_set_optimize_graphics},
        {"get_graphics_preset", gfx_get_graphics_preset},
        {"set_graphics_preset", gfx_set_graphics_preset},
        {"get_graphics_presets", gfx_get_graphics_presets},
        {"get_target_framerate", gfx_get_target_framerate},
        {"set_target_framerate", gfx_set_target_framerate},
        {"is_show_fps", gfx_is_show_fps},
        {"set_show_fps", gfx_set_show_fps},
        {"is_hdr_enabled", gfx_is_hdr_enabled},
        {"is_splitscreen_profile_active", gfx_is_splitscreen_profile_active},
        {"set_splitscreen_profile_active", gfx_set_splitscreen_profile_active},
        {"is_monitor_windows_hdr_enabled", gfx_is_monitor_windows_hdr_enabled},
        {"is_monitor_hdr_enabled", gfx_is_monitor_hdr_enabled},
        {"set_monitor_hdr_enabled", gfx_set_monitor_hdr_enabled},
        {"apply_tier_setting", gfx_apply_tier_setting},
        {"read_tier_setting", gfx_read_tier_setting},
        {"request_tier_rebuild", gfx_request_tier_rebuild},
        {"get_frame_work_ms", gfx_get_frame_work_ms},
        {"get_frame_present_ms", gfx_get_frame_present_ms}
    });
}

} // namespace dingosdk::plugins
