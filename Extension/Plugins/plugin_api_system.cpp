#include "plugin_api.h"
#include "plugin_secrets.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "lualib.h"
#include <algorithm>

// What reaches outside the game: a web page opened in the player's browser (links), the game's own
// sound muted (audio.game_mute) and sign-ins kept for web requests (secrets).
namespace dingosdk::plugins {
struct SystemApi {
    // Each of these is the player's own PC's (its browser, its sound, its Windows account): never a server
    // copy's, which on a game the player hosts runs on the same PC, and on a dedicated server has no player.
    static void players_own(lua_State* L, Plugin& plugin, const char* what) {
        if (plugin.services_.authority()) luaL_error(L, "%s is for a player's game, not a server copy", what);
    }
    // ---- links -----------------------------------------------------------------------------------
    // ui.open_url(url): an https page of a site in "domains", in the player's browser. Only while the
    // plugin's own screen, page or panel is built with a press of one of its buttons in it (ui:button
    // or ui:buttons), after that press: a browser window opens in answer to what the player did, not
    // out of nowhere. The press is the overlay's, so a mouse, keyboard or controller press all count,
    // and no plugin can make one. One page a press, one in 3 s, said in a toast. true, or false and why.
    static int open_url(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "links", "reskate.ui.open_url");
        players_own(L, plugin, "reskate.ui.open_url");
        const auto url = checked_text(L, 1, plugin.limits_.http_url_bytes, "a web page's url");
        const auto host = https_host(L, url);
        const auto& domains = plugin.manifest().domains;
        if (std::find(domains.begin(), domains.end(), host) == domains.end())
            luaL_error(L, "%s is not in reskate-plugin.json's \"domains\"", host.c_str());
        if (!plugin.building_) return result(L, "a web page opens only from the plugin's own screen or menu page");
        const double now = plugin.services_.now_ms();
        if (now - plugin.opened_url_ms_ < 3000) return result(L, "a web page was just opened");
        if (!plugin.pressed_) return result(L, "a web page opens only when the player presses one of the plugin's buttons");
        const auto why = game_of(plugin).open_url(plugin.id(), url);
        if (why.empty()) {
            plugin.pressed_ = false;
            plugin.opened_url_ms_ = now;
            plugin.services_.toast(plugin.id(), LogLevel::info, "Opened " + host + " in your browser");
        }
        return result(L, why);
    }
    // The host of an https url with no user, password or other port; a Lua error for anything else.
    static std::string https_host(lua_State* L, std::string_view url) {
        constexpr std::string_view scheme = "https://";
        if (!url.starts_with(scheme)) luaL_error(L, "a web page's url starts with https://");
        for (const char c : url)
            if (c <= 0x20 || c > 0x7e || c == '"' || c == '\\') luaL_error(L, "a url is printable text with no spaces or quotes");
        const auto rest = url.substr(scheme.size());
        std::string host(rest.substr(0, rest.find_first_of("/?#")));
        if (host.ends_with(":443")) host.resize(host.size() - 4);
        for (auto& c : host)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if (!host_name(host))
            luaL_error(L, "a url's host is a name from \"domains\", with no user, password or other port");
        return host;
    }

    // ---- audio.game_mute -------------------------------------------------------------------------
    // audio.game_mute(on): the game's sound (voice chat too) muted on this PC until the plugin says
    // otherwise or stops. true, or false and why.
    static int game_mute(lua_State* L) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "audio.game_mute", "reskate.audio.game_mute");
        players_own(L, plugin, "reskate.audio.game_mute");
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        const bool on = lua_toboolean(L, 1) != 0;
        const double now = plugin.services_.now_ms();
        const bool change = on != plugin.muting_;
        if (change && now - plugin.muted_ms_ < 1000) return result(L, "the game's sound changes once a second");
        const auto why = game_of(plugin).game_mute(plugin.id(), on);
        // (Only a change that was made counts towards the next: a refusal, under Wine, is not one.)
        if (why.empty() && change) {
            plugin.muted_ms_ = now;
            if (on) plugin.services_.toast(plugin.id(), LogLevel::info, "The game's sound is muted");
        }
        if (why.empty()) plugin.muting_ = on;
        return result(L, why);
    }

    // ---- secrets ---------------------------------------------------------------------------------
    // Each touches a file, so they share reskate.files' calls a second.
    static bool file_call(Plugin& plugin) {
        return within(plugin.services_.now_ms(), plugin.files_second_, plugin.file_calls_, plugin.limits_.file_calls_per_second);
    }
    // For has and fingerprint, whose false and nil mean there is no sign-in: past the limit is a Lua
    // error, so a plugin never takes it for being signed out.
    static void file_call_or_error(lua_State* L, Plugin& plugin) {
        if (!file_call(plugin)) luaL_error(L, "too many file calls in a second");
    }
    static std::filesystem::path file(Plugin& plugin) {
        return plugin.services_.storage_file(plugin.id()).parent_path() / "secrets.json";
    }
    static std::string name_of(lua_State* L, int index) {
        const auto name = checked_text(L, index, 32, "a sign-in's name");
        const bool plain = !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        });
        if (!plain) luaL_error(L, "a sign-in's name is 1 to 32 of a to z, 0 to 9, _ and -");
        return name;
    }
    static Plugin& keeper(lua_State* L, const char* what) {
        auto& plugin = plugin_of(L);
        need(L, plugin, "secrets", what);
        players_own(L, plugin, what);
        return plugin;
    }
    // secrets.set(name, value, hosts): keeps `value` to be sent to `hosts` (from "domains") and
    // nowhere else. true, or false and why.
    static int set(lua_State* L) {
        auto& plugin = keeper(L, "reskate.secrets.set");
        const auto name = name_of(L, 1);
        secrets::Secret secret;
        secret.value = checked_text(L, 2, secrets::most_value, "a sign-in");
        if (secret.value.empty()) luaL_error(L, "a sign-in is not empty");
        for (const char c : secret.value)
            if (c < 0x20 || c > 0x7e) luaL_error(L, "a sign-in is printable text");
        luaL_checktype(L, 3, LUA_TTABLE);
        const int count = lua_objlen(L, 3);
        if (count < 1 || count > static_cast<int>(secrets::most_hosts)) luaL_error(L, "a sign-in is kept for 1 to 4 hosts");
        const auto& domains = plugin.manifest().domains;
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, 3, i);
            auto host = checked_text(L, -1, 253, "a sign-in's host");
            lua_pop(L, 1);
            for (auto& c : host)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
            if (std::find(domains.begin(), domains.end(), host) == domains.end())
                luaL_error(L, "%s is not in reskate-plugin.json's \"domains\"", host.c_str());
            secret.hosts.push_back(std::move(host));
        }
        if (!file_call(plugin)) return result(L, "too many file calls in a second");
        return result(L, secrets::set(file(plugin), plugin.id(), name, secret));
    }
    static int has(lua_State* L) {
        auto& plugin = keeper(L, "reskate.secrets.has");
        const auto name = name_of(L, 1);
        file_call_or_error(L, plugin);
        lua_pushboolean(L, secrets::get(file(plugin), plugin.id(), name).has_value());
        return 1;
    }
    static int forget(lua_State* L) {
        auto& plugin = keeper(L, "reskate.secrets.forget");
        const auto name = name_of(L, 1);
        if (!file_call(plugin)) return result(L, "too many file calls in a second");
        return result(L, secrets::forget(file(plugin), name));
    }
    // secrets.fingerprint(name): 16 hex digits that stay the same while the sign-in does, so a plugin
    // can tell a new one from the one it checked before; nil when there is none.
    static int fingerprint(lua_State* L) {
        auto& plugin = keeper(L, "reskate.secrets.fingerprint");
        const auto name = name_of(L, 1);
        file_call_or_error(L, plugin);
        const auto secret = secrets::get(file(plugin), plugin.id(), name);
        if (!secret) {
            lua_pushnil(L);
            return 1;
        }
        // (Of the sign-in as it is sealed, which DPAPI salts: never something a guess could be checked against.)
        const auto digest = launcher::sha256_bytes("ReSkate plugin sign-in fingerprint\n" + secret->sealed);
        lua_pushlstring(L, digest.data(), std::min<std::size_t>(16, digest.size()));
        return 1;
    }
};

void install_system_api(Plugin&, lua_State* L) {
    add_functions(L, "ui", {{"open_url", SystemApi::open_url}});
    add_functions(L, "audio", {{"game_mute", SystemApi::game_mute}});
    add_functions(L, "secrets", {{"set", SystemApi::set}, {"has", SystemApi::has}, {"forget", SystemApi::forget},
                                 {"fingerprint", SystemApi::fingerprint}});
}
}
