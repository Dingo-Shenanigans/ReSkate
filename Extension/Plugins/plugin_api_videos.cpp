#include "plugin_api.h"
#include "lualib.h"

// reskate.videos (permission "videos"): the videos the game exports from its replay editor, by their files' names,
// moved for the plugin into a folder the player picks (Windows' folder picker; ReSkate keeps it for the plugin). A
// plugin never has a path, the folder's included (it is told its name alone): it cannot read, write or move any other
// file. For client-only plugins (client_permitted): a plugin of side "server" or "both" runs on a lobby's host too, whose
// game would otherwise lend its pickers, File Explorer and videos to the session's plugins. (Extension/Rendering/
// export_videos.h)
namespace dingosdk::plugins {
namespace {
// A folder's own name, never its path (which names the Windows user, as C:\Users\<name>\... does): "Clips" for
// D:\Videos\Clips, and a drive's root its drive ("D:").
std::string folder_name(std::string_view path) {
    while (path.size() > 1 && (path.back() == '\\' || path.back() == '/')) path.remove_suffix(1);
    const auto cut = path.find_last_of("\\/");
    return std::string(cut == std::string_view::npos ? path : path.substr(cut + 1));
}
// videos.list(): {{name, bytes, written (seconds since 1970), ready (the game has let it go)}, ...}, newest first.
int videos_list(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.list");
    const auto videos = game_of(plugin).exported_videos();
    lua_createtable(L, static_cast<int>(videos.size()), 0);
    int n = 0;
    for (const auto& video : videos) {
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, video.name.data(), video.name.size());
        lua_setfield(L, -2, "name");
        lua_pushnumber(L, static_cast<double>(video.bytes));
        lua_setfield(L, -2, "bytes");
        lua_pushnumber(L, video.written);
        lua_setfield(L, -2, "written");
        lua_pushboolean(L, video.ready);
        lua_setfield(L, -2, "ready");
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
// videos.folder(): the name of the folder the player picked for this plugin's videos, to show ("Clips", never its
// path); nil while there is none.
int videos_folder(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.folder");
    const auto folder = folder_name(game_of(plugin).video_folder(plugin.id()));
    if (folder.empty()) lua_pushnil(L);
    else lua_pushlstring(L, folder.data(), folder.size());
    return 1;
}
// videos.pick_folder([title]): Windows' folder picker opens over the game; the folder the player picks becomes this
// plugin's (videos.folder() says it once picked). One at a time, and not again until 5 seconds after the plugin's last
// one closed. true, or false and why it did not open.
int videos_pick_folder(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.pick_folder");
    const std::string title = lua_isnoneornil(L, 1) ? std::string() : checked_text(L, 1, 120, "a picker's title");
    const auto why = game_of(plugin).pick_video_folder(plugin.id(), title);
    lua_pushboolean(L, why.empty());
    if (why.empty()) return 1;
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}
// videos.forget_folder(): videos stay where the game puts them again.
int videos_forget_folder(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.forget_folder");
    game_of(plugin).forget_video_folder(plugin.id());
    return 0;
}
// videos.open_folder(): File Explorer opens on the plugin's folder (the game's Videos folder while it has none), at most
// once every 5 seconds. true, or false and why it did not open.
int videos_open_folder(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.open_folder");
    const auto why = game_of(plugin).open_video_folder(plugin.id());
    lua_pushboolean(L, why.empty());
    if (why.empty()) return 1;
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}
// videos.move(name): one of the game's videos (a name videos.list gave, ready) moved into the plugin's folder, on a
// thread of its own; videos.moved() says how it ended. true, or false and why it cannot start.
int videos_move(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.move");
    const auto name = checked_text(L, 1, 260, "a video's name");
    const auto why = game_of(plugin).move_video(plugin.id(), name);
    lua_pushboolean(L, why.empty());
    if (why.empty()) return 1;
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}
// videos.moved(): how the plugin's moves have ended since it last asked: {{name, to (its name in the folder), why (what
// went wrong)}, ...}: one of the two, or both when it was copied there but the game's file could not be deleted (the game
// lists it still, and moving it again would make a " (2)" copy).
int videos_moved(lua_State* L) {
    auto& plugin = client_permitted(L, "videos", "reskate.videos.moved");
    const auto moves = game_of(plugin).video_moves(plugin.id());
    lua_createtable(L, static_cast<int>(moves.size()), 0);
    int n = 0;
    for (const auto& move : moves) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, move.name.data(), move.name.size());
        lua_setfield(L, -2, "name");
        if (!move.to.empty()) {
            lua_pushlstring(L, move.to.data(), move.to.size());
            lua_setfield(L, -2, "to");
        }
        if (!move.why.empty()) {
            lua_pushlstring(L, move.why.data(), move.why.size());
            lua_setfield(L, -2, "why");
        }
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
} // namespace

void install_videos_api(Plugin& /*plugin*/, lua_State* L) {
    add_functions(L, "videos", {{"list", videos_list}, {"folder", videos_folder}, {"pick_folder", videos_pick_folder},
                                {"forget_folder", videos_forget_folder}, {"open_folder", videos_open_folder}, {"move", videos_move},
                                {"moved", videos_moved}});
}
} // namespace dingosdk::plugins
