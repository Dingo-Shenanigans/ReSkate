#include "plugin_api.h"
#include "plugin_game.h"
#include "lua.h"
#include "lualib.h"
#include <cmath>

namespace dingosdk::plugins {
namespace {

bool valid_setting_token(std::string_view value, bool allow_spaces) noexcept {
    if (value.empty() || value.size() > 64) return false;
    for (const unsigned char ch : value) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-' ||
                        (allow_spaces && ch == ' ');
        if (!ok) return false;
    }
    return true;
}

Plugin& require_graphics_client(lua_State* L, const char* fn) {
    auto& plugin = permitted(L, "graphics", fn);
    if (is_authority(plugin)) luaL_error(L, "reskate.graphics is client phase only");
    return plugin;
}

static int apply_tier_setting(lua_State* L) {
    auto& plugin = require_graphics_client(L, "reskate.graphics.apply_tier_setting");
    const std::string key = checked_text(L, 1, 64, "the setting key");
    const std::string value = checked_text(L, 2, 64, "the setting value");
    if (!valid_setting_token(key, true)) luaL_argerror(L, 1, "invalid setting key");
    if (!valid_setting_token(value, false)) luaL_argerror(L, 2, "invalid setting value");
    std::string error;
    const bool ok = game_of(plugin).graphics_apply_tier_setting(plugin.id(), key, value, error);
    if (!error.empty()) luaL_error(L, "%s", error.c_str());
    lua_pushboolean(L, ok);
    return 1;
}

static int read_tier_setting(lua_State* L) {
    auto& plugin = require_graphics_client(L, "reskate.graphics.read_tier_setting");
    const std::string key = checked_text(L, 1, 64, "the setting key");
    if (!valid_setting_token(key, true)) luaL_argerror(L, 1, "invalid setting key");
    const auto value = game_of(plugin).graphics_read_tier_setting(key);
    lua_pushlstring(L, value.data(), value.size());
    return 1;
}

static int request_tier_rebuild(lua_State* L) {
    auto& plugin = require_graphics_client(L, "reskate.graphics.request_tier_rebuild");
    game_of(plugin).graphics_request_tier_rebuild();
    return 0;
}

static int get_graphics_presets(lua_State* L) {
    auto& plugin = require_graphics_client(L, "reskate.graphics.get_graphics_presets");
    const auto presets = game_of(plugin).graphics_presets();
    push_texts(L, presets);
    return 1;
}

static int is_monitor_windows_hdr_enabled(lua_State* L) {
    auto& plugin = require_graphics_client(L, "reskate.graphics.is_monitor_windows_hdr_enabled");
    luaL_checktype(L, 1, LUA_TNUMBER);
    const double raw = lua_tonumber(L, 1);
    if (!std::isfinite(raw) || raw < 0.0 || raw >= 16.0 || std::floor(raw) != raw) {
        luaL_argerror(L, 1, "monitor index must be an integer from 0 to 15");
    }
    lua_pushboolean(L, game_of(plugin).graphics_monitor_windows_hdr(static_cast<std::size_t>(raw)));
    return 1;
}

} // namespace

void install_graphics_api([[maybe_unused]] Plugin& plugin, lua_State* L) {
    add_functions(L, "graphics", {
        {"apply_tier_setting", apply_tier_setting},
        {"read_tier_setting", read_tier_setting},
        {"request_tier_rebuild", request_tier_rebuild},
        {"get_graphics_presets", get_graphics_presets},
        {"is_monitor_windows_hdr_enabled", is_monitor_windows_hdr_enabled},
    });
}

} // namespace dingosdk::plugins
