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

static int ss_enable(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.enable");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_enable(on);
    return 0;
}

static int ss_is_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_enabled");
    lua_pushboolean(L, game(plugin).splitscreen_is_enabled());
    return 1;
}

static int ss_set_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_layout");
    const std::string text = checked_text(L, 1, 32, "the layout name");
    game(plugin).splitscreen_set_layout(text);
    return 0;
}

static int ss_get_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_layout");
    const auto name = game(plugin).splitscreen_get_layout();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int ss_set_preserve_aspect(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_preserve_aspect");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_preserve_aspect(on);
    return 0;
}

static int ss_is_preserve_aspect(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_preserve_aspect");
    lua_pushboolean(L, game(plugin).splitscreen_is_preserve_aspect());
    return 1;
}

static int ss_set_audio_mode(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_audio_mode");
    const std::string text = checked_text(L, 1, 32, "the audio mode name");
    game(plugin).splitscreen_set_audio_mode(text);
    return 0;
}

static int ss_get_audio_mode(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_audio_mode");
    const auto name = game(plugin).splitscreen_get_audio_mode();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int ss_set_audio_inverted(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_audio_inverted");
    const bool inverted = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_audio_inverted(inverted);
    return 0;
}

static int ss_is_audio_inverted(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_audio_inverted");
    lua_pushboolean(L, game(plugin).splitscreen_is_audio_inverted());
    return 1;
}

static int ss_spawn_p2(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.spawn_p2");
    game(plugin).splitscreen_spawn_p2();
    return 0;
}

static int ss_despawn_p2(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.despawn_p2");
    game(plugin).splitscreen_despawn_p2();
    return 0;
}

static int ss_spawn_guest(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.spawn_guest");
    const auto slot = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const auto pad = static_cast<std::uint32_t>(luaL_optinteger(L, 2, 0));
    game(plugin).splitscreen_spawn_guest(slot, pad);
    return 0;
}

static int ss_despawn_guest(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.despawn_guest");
    const auto slot = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    game(plugin).splitscreen_despawn_guest(slot);
    return 0;
}

static int ss_despawn_all_guests(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.despawn_all_guests");
    game(plugin).splitscreen_despawn_all_guests();
    return 0;
}

static int ss_is_guest_spawned(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_guest_spawned");
    const auto slot = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_guest_spawned(slot));
    return 1;
}

static int ss_active_player_count(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.active_player_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_active_player_count()));
    return 1;
}

static int ss_guest_slot(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.guest_slot");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_guest_slot()));
    return 1;
}

static int ss_teleport_guest_to_p1(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.teleport_guest_to_p1");
    const auto slot = static_cast<std::uint32_t>(luaL_optinteger(L, 1, 1));
    game(plugin).splitscreen_teleport_guest_to_p1(slot);
    return 0;
}

static int ss_dropout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.dropout");
    game(plugin).splitscreen_dropout();
    return 0;
}

static int ss_is_p2_spawned(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_p2_spawned");
    lua_pushboolean(L, game(plugin).splitscreen_is_p2_spawned());
    return 1;
}

static int ss_is_active(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_active");
    lua_pushboolean(L, game(plugin).splitscreen_is_active());
    return 1;
}

static int ss_teleport_p2(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.teleport_p2_to_p1");
    game(plugin).splitscreen_teleport_p2_to_p1();
    return 0;
}

static int ss_set_pad(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_pad");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const auto pad = static_cast<std::uint32_t>(luaL_checkinteger(L, 2));
    game(plugin).splitscreen_set_pad(player, pad);
    return 0;
}

static int ss_set_guest_pad(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_guest_pad");
    const auto pad = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    game(plugin).splitscreen_set_pad(game(plugin).splitscreen_guest_slot(), pad);
    return 0;
}

static int ss_get_pad(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_pad");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushinteger(L, game(plugin).splitscreen_get_pad(player));
    return 1;
}

static int ss_is_pad_connected(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_pad_connected");
    const auto pad = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_pad_connected(pad));
    return 1;
}

static int ss_set_verbose_logging(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_verbose_logging");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_verbose_logging(on);
    return 0;
}

static int ss_is_verbose_logging(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_verbose_logging");
    lua_pushboolean(L, game(plugin).splitscreen_is_verbose_logging());
    return 1;
}

static int ss_monitor_count(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.monitor_count");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_monitor_count()));
    return 1;
}

static int ss_is_guest(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_guest");
    lua_pushboolean(L, game(plugin).splitscreen_is_guest());
    return 1;
}

static int ss_status(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.status");
    const auto str = game(plugin).splitscreen_status();
    lua_pushlstring(L, str.data(), str.size());
    return 1;
}

static int ss_is_optimize_graphics(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_optimize_graphics");
    lua_pushboolean(L, game(plugin).splitscreen_is_optimize_graphics());
    return 1;
}

static int ss_set_optimize_graphics(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_optimize_graphics");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_optimize_graphics(on);
    return 0;
}

static int ss_get_graphics_preset(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_graphics_preset");
    const auto name = game(plugin).splitscreen_get_graphics_preset();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int ss_set_graphics_preset(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_graphics_preset");
    const std::string text = checked_text(L, 1, 32, "the graphics preset");
    game(plugin).splitscreen_set_graphics_preset(text);
    return 0;
}

static int ss_get_graphics_presets(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_graphics_presets");
    const auto presets = game(plugin).splitscreen_get_graphics_presets();
    lua_createtable(L, static_cast<int>(presets.size()), 0);
    for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
        lua_pushlstring(L, presets[static_cast<std::size_t>(i)].data(), presets[static_cast<std::size_t>(i)].size());
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int ss_get_target_framerate(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_target_framerate");
    const auto fps = game(plugin).splitscreen_get_target_framerate();
    lua_pushlstring(L, fps.data(), fps.size());
    return 1;
}

static int ss_set_target_framerate(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_target_framerate");
    const std::string text = checked_text(L, 1, 32, "the target framerate");
    game(plugin).splitscreen_set_target_framerate(text);
    return 0;
}

static int ss_is_show_fps(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_show_fps");
    lua_pushboolean(L, game(plugin).splitscreen_is_show_fps());
    return 1;
}

static int ss_set_show_fps(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_show_fps");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_show_fps(on);
    return 0;
}

static int ss_is_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_hdr_enabled");
    lua_pushboolean(L, game(plugin).splitscreen_is_hdr_enabled());
    return 1;
}

static int ss_is_splitscreen_profile_active(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_splitscreen_profile_active");
    lua_pushboolean(L, game(plugin).splitscreen_is_splitscreen_profile_active());
    return 1;
}

static int ss_set_splitscreen_profile_active(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_splitscreen_profile_active");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_splitscreen_profile_active(on);
    return 0;
}

static int ss_get_monitors_info(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_monitors_info");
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

static int ss_identify_monitors(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.identify_monitors");
    game(plugin).splitscreen_identify_monitors();
    return 0;
}

static int ss_get_primary_monitor(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_primary_monitor");
    lua_pushinteger(L, static_cast<lua_Integer>(game(plugin).splitscreen_get_primary_monitor()));
    return 1;
}

static int ss_get_player_monitor(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_player_monitor");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushinteger(L, game(plugin).splitscreen_get_player_monitor(player));
    return 1;
}

static int ss_set_player_monitor(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_player_monitor");
    const auto player = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const auto monitor = static_cast<std::uint32_t>(luaL_checkinteger(L, 2));
    game(plugin).splitscreen_set_player_monitor(player, monitor);
    return 0;
}

static int ss_get_monitor_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.get_monitor_layout");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    const auto name = game(plugin).splitscreen_get_monitor_layout(monitor);
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

static int ss_set_monitor_layout(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_monitor_layout");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    const std::string text = checked_text(L, 2, 32, "the layout name");
    game(plugin).splitscreen_set_monitor_layout(monitor, text);
    return 0;
}

static int ss_is_monitor_windows_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_monitor_windows_hdr_enabled");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_monitor_windows_hdr(monitor));
    return 1;
}

static int ss_is_monitor_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_monitor_hdr_enabled");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, game(plugin).splitscreen_is_monitor_hdr(monitor));
    return 1;
}

static int ss_set_monitor_hdr_enabled(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_monitor_hdr_enabled");
    const auto monitor = static_cast<std::size_t>(luaL_checkinteger(L, 1));
    const bool on = lua_toboolean(L, 2) != 0;
    game(plugin).splitscreen_set_monitor_hdr(monitor, on);
    return 0;
}

static int ss_apply_tier_setting(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.apply_tier_setting");
    const std::string key = checked_text(L, 1, 64, "the setting key");
    const std::string value = checked_text(L, 2, 64, "the setting value");
    lua_pushboolean(L, game(plugin).splitscreen_apply_tier_setting(key, value));
    return 1;
}

static int ss_read_tier_setting(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.read_tier_setting");
    const std::string key = checked_text(L, 1, 64, "the setting key");
    const auto val = game(plugin).splitscreen_read_tier_setting(key);
    lua_pushlstring(L, val.data(), val.size());
    return 1;
}

static int ss_request_tier_rebuild(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.request_tier_rebuild");
    game(plugin).splitscreen_request_tier_rebuild();
    return 0;
}

static int ss_is_in_cas(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_in_cas");
    lua_pushboolean(L, game(plugin).splitscreen_is_in_cas());
    return 1;
}

static int ss_is_cas_maximized(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_cas_maximized");
    lua_pushboolean(L, game(plugin).splitscreen_is_cas_maximized());
    return 1;
}

static int ss_set_cas_maximized(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_cas_maximized");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_cas_maximized(on);
    return 0;
}

static int ss_toggle_cas_maximized(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.toggle_cas_maximized");
    lua_pushboolean(L, game(plugin).splitscreen_toggle_cas_maximized());
    return 1;
}

static int ss_is_guest_rumble(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.is_guest_rumble");
    lua_pushboolean(L, game(plugin).splitscreen_is_guest_rumble());
    return 1;
}

static int ss_set_guest_rumble(lua_State* L) {
    auto& plugin = plugin_of(L);
    need(L, plugin, "splitscreen", "reskate.splitscreen.set_guest_rumble");
    const bool on = lua_toboolean(L, 1) != 0;
    game(plugin).splitscreen_set_guest_rumble(on);
    return 0;
}

} // namespace

void install_splitscreen_api([[maybe_unused]] Plugin& plugin, lua_State* L) {
    add_functions(L, "splitscreen", {
        {"enable", ss_enable},
        {"is_enabled", ss_is_enabled},
        {"set_layout", ss_set_layout},
        {"get_layout", ss_get_layout},
        {"set_preserve_aspect", ss_set_preserve_aspect},
        {"is_preserve_aspect", ss_is_preserve_aspect},
        {"set_audio_mode", ss_set_audio_mode},
        {"get_audio_mode", ss_get_audio_mode},
        {"set_audio_inverted", ss_set_audio_inverted},
        {"is_audio_inverted", ss_is_audio_inverted},
        {"spawn_p2", ss_spawn_p2},
        {"despawn_p2", ss_despawn_p2},
        {"spawn_guest", ss_spawn_guest},
        {"despawn_guest", ss_despawn_guest},
        {"despawn_all_guests", ss_despawn_all_guests},
        {"is_guest_spawned", ss_is_guest_spawned},
        {"active_player_count", ss_active_player_count},
        {"guest_slot", ss_guest_slot},
        {"teleport_guest_to_p1", ss_teleport_guest_to_p1},
        {"dropout", ss_dropout},
        {"is_p2_spawned", ss_is_p2_spawned},
        {"is_active", ss_is_active},
        {"teleport_p2_to_p1", ss_teleport_p2},
        {"set_pad", ss_set_pad},
        {"get_pad", ss_get_pad},
        {"is_pad_connected", ss_is_pad_connected},
        {"set_verbose_logging", ss_set_verbose_logging},
        {"is_verbose_logging", ss_is_verbose_logging},
        {"monitor_count", ss_monitor_count},
        {"is_guest", ss_is_guest},
        {"status", ss_status},
        {"is_optimize_graphics", ss_is_optimize_graphics},
        {"set_optimize_graphics", ss_set_optimize_graphics},
        {"get_graphics_preset", ss_get_graphics_preset},
        {"set_graphics_preset", ss_set_graphics_preset},
        {"get_graphics_presets", ss_get_graphics_presets},
        {"get_target_framerate", ss_get_target_framerate},
        {"set_target_framerate", ss_set_target_framerate},
        {"is_show_fps", ss_is_show_fps},
        {"set_show_fps", ss_set_show_fps},
        {"is_hdr_enabled", ss_is_hdr_enabled},
                {"is_splitscreen_profile_active", ss_is_splitscreen_profile_active},
        {"set_splitscreen_profile_active", ss_set_splitscreen_profile_active},
        {"get_monitors_info", ss_get_monitors_info},
        {"identify_monitors", ss_identify_monitors},
        {"get_primary_monitor", ss_get_primary_monitor},
        {"get_player_monitor", ss_get_player_monitor},
        {"set_player_monitor", ss_set_player_monitor},
        {"get_monitor_layout", ss_get_monitor_layout},
        {"set_monitor_layout", ss_set_monitor_layout},
        {"is_monitor_windows_hdr_enabled", ss_is_monitor_windows_hdr_enabled},
        {"is_monitor_hdr_enabled", ss_is_monitor_hdr_enabled},
        {"set_monitor_hdr_enabled", ss_set_monitor_hdr_enabled},
        {"apply_tier_setting", ss_apply_tier_setting},
        {"read_tier_setting", ss_read_tier_setting},
        {"request_tier_rebuild", ss_request_tier_rebuild},
        {"is_in_cas", ss_is_in_cas},
        {"is_cas_maximized", ss_is_cas_maximized},
        {"set_cas_maximized", ss_set_cas_maximized},
        {"toggle_cas_maximized", ss_toggle_cas_maximized},
        {"is_guest_rumble", ss_is_guest_rumble},
        {"set_guest_rumble", ss_set_guest_rumble},
        {"is_preserve_aspect_ratio", ss_is_preserve_aspect},
        {"set_preserve_aspect_ratio", ss_set_preserve_aspect},
        {"get_player_pad", ss_get_pad},
        {"set_player_pad", ss_set_pad},
        {"set_guest_pad", ss_set_guest_pad},
        {"status_string", ss_status}
    });
}

} // namespace dingosdk::plugins
