#include "cover_notice.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include "Extension/Plugins/plugin_runtime.h"
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

namespace dingosdk::cover_notice {
namespace {
std::mutex mutex;
// Plugin id -> the fingerprint of its files when the player hid its line; a line each in the file, "id<TAB>fingerprint".
std::map<std::string, std::string, std::less<>> quiet;
bool loaded = false;

std::filesystem::path file() {
    try { return user_data::root() / L"cover_notice_hidden.txt"; }
    catch (...) { return {}; }
}
// Under the mutex.
void load() {
    if (loaded) return;
    loaded = true;
    const auto path = file();
    if (path.empty()) return;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto tab = line.find('\t');
        if (tab == std::string::npos || tab == 0 || tab + 1 == line.size()) continue; // (no fingerprint: not kept)
        quiet[line.substr(0, tab)] = line.substr(tab + 1);
    }
}
// Under the mutex: written whole beside it, then put in its place.
void save() {
    const auto path = file();
    if (path.empty()) return;
    try {
        std::filesystem::create_directories(path.parent_path());
        auto part = path;
        part += L".part";
        {
            std::ofstream out(part, std::ios::trunc);
            for (const auto& [id, fingerprint] : quiet) out << id << '\t' << fingerprint << '\n';
            out.flush();
            if (!out) throw std::runtime_error("not written");
        }
        std::filesystem::rename(part, path);
    } catch (...) {
        logging::write(logging::Level::warning, logging::Channel::plugins, "The plugins whose screen notice is hidden could not be saved.");
    }
}
} // namespace

bool hidden(std::string_view plugin) noexcept {
    try {
        const auto now = plugins::fingerprint_of(plugin); // (outside the mutex: it takes the plugins' own lock)
        if (now.empty()) return false;
        const bool developer = plugins::developer_mode();
        std::lock_guard lock(mutex);
        load();
        const auto found = quiet.find(plugin);
        if (found == quiet.end()) return false;
        if (found->second == now) return true;
        // Its files changed since. In plugin developer mode the choice carries over, as its approval does; otherwise the
        // line shows again, and the player is asked afresh.
        if (developer) {
            found->second = now;
            save();
            return true;
        }
        quiet.erase(found);
        save();
        logging::write(logging::Level::info, logging::Channel::plugins,
                       "Plugin " + std::string(plugin) + " changed since its covering-screen notice was hidden: it shows again.");
        return false;
    } catch (...) {
        return false;
    }
}
void set_hidden(std::string_view plugin, bool hide) noexcept {
    try {
        const auto now = plugins::fingerprint_of(plugin);
        std::lock_guard lock(mutex);
        load();
        if (hide && !now.empty()) quiet[std::string(plugin)] = now;
        else if (const auto found = quiet.find(plugin); found != quiet.end()) quiet.erase(found);
        else return;
        save();
    } catch (...) {}
}
} // namespace dingosdk::cover_notice
