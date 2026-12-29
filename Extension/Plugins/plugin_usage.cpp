// Writes the plugins' costs to a CSV file, on a thread of its own.
#include "plugin_usage.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/path_text.h"
#include <fstream>
#include <thread>

namespace dingosdk::plugin_usage {
namespace {
std::mutex export_mutex;
Export exported;

void write(const std::filesystem::path& path, const Plugins& plugins) noexcept { // on the export's own thread
    bool written = false;
    try {
        std::ofstream file(path, std::ios::binary);
        file << csv(plugins);
        file.close();
        written = static_cast<bool>(file);
        logging::log(written ? logging::Level::info : logging::Level::error, logging::Channel::plugins, "Plugin costs {} {}",
            written ? "written to" : "could not be written to", path_utf8(path));
    } catch (...) {}
    std::lock_guard lock(export_mutex);
    exported.writing = false;
    exported.failed = !written;
}
}

Export start_export(const std::filesystem::path& folder) {
    std::lock_guard lock(export_mutex);
    if (exported.writing) return exported;
    exported = {.failed = true};
    if (folder.empty()) return exported; // no log folder: never the game's working folder instead
    SYSTEMTIME now{};
    GetLocalTime(&now);
    // To the millisecond, so an export soon after another is a file of its own.
    auto path = folder / std::format("plugins-{:04}{:02}{:02}-{:02}{:02}{:02}-{:03}.csv", now.wYear, now.wMonth, now.wDay, now.wHour,
        now.wMinute, now.wSecond, now.wMilliseconds);
    try {
        std::thread([path, plugins = latest()] { write(path, *plugins); }).detach();
    } catch (...) { return exported; }
    exported = {.path = std::move(path), .writing = true}; // (its thread waits for the lock to say it is done)
    return exported;
}

Export last_export() {
    std::lock_guard lock(export_mutex);
    return exported;
}
}
