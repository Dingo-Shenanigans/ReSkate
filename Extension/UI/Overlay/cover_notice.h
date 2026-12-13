#pragma once
#include <string_view>

// The line that names a plugin drawing over most of the screen (plugin_overlay.cpp), so a mod hiding a jumpscare or a
// flash behind something harmless is known and can be switched off: the player may hide it for a plugin they trust
// (PLUGINS, in its details). Only the line: the flash guard and Ctrl+Shift+End stay for every plugin.
// Only the player sets it (no plugin API, console command or plugin-writable file reaches it). It is kept by plugin id
// with the fingerprint of the plugin's files then (cover_notice_hidden.txt, in the user data folder), as its approval is:
// an update, or another mod later in the same folder, shows the line again until the player hides it again (in plugin
// developer mode the choice carries over, as an approval does). Any thread.
namespace dingosdk::cover_notice {
bool hidden(std::string_view plugin) noexcept;
void set_hidden(std::string_view plugin, bool hide) noexcept;
} // namespace dingosdk::cover_notice
