#include "shader_choices.h"
#include "screen_shader.h"
#include "world_shader.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/user_data_paths.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace dingosdk::shader_choices {
namespace {
// One line each, its fields apart by tabs (a plugin id may have spaces): "world<TAB>order<TAB>id<TAB>id...",
// "screen<TAB>off<TAB>id...", and "stop_heavy<TAB>0" once the player turned that off.
std::mutex mutex;
std::array<Choices, 2> held;
std::atomic<bool> heavy_stopped{true}; // stop_heavy (written under the mutex)
std::once_flag loaded;

Choices& of(Kind kind) { return held[kind == Kind::world ? 0 : 1]; }
std::filesystem::path file() {
    try { return user_data::root() / L"shader_choices.txt"; }
    catch (...) { return {}; }
}
std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> out;
    std::string field;
    std::istringstream in(line);
    while (std::getline(in, field, '\t'))
        if (!field.empty()) out.push_back(field);
    return out;
}
// Under the mutex.
void read() {
    const auto path = file();
    if (path.empty()) return;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto parts = fields(line);
        if (parts.size() == 2 && parts[0] == "stop_heavy") heavy_stopped.store(parts[1] != "0");
        if (parts.size() < 2 || (parts[0] != "world" && parts[0] != "screen")) continue;
        auto& choices = of(parts[0] == "world" ? Kind::world : Kind::screen);
        std::vector<std::string> ids(parts.begin() + 2, parts.end());
        if (parts[1] == "order") choices.order = std::move(ids);
        else if (parts[1] == "off") choices.off = std::move(ids);
    }
}
// Under the mutex: written whole beside it, then put in its place.
void write() {
    const auto path = file();
    if (path.empty()) return;
    try {
        std::filesystem::create_directories(path.parent_path());
        auto part = path;
        part += L".part";
        {
            std::ofstream out(part, std::ios::trunc);
            for (const auto kind : {Kind::world, Kind::screen}) {
                const char* name = kind == Kind::world ? "world" : "screen";
                const auto line = [&](const char* what, const std::vector<std::string>& ids) {
                    if (ids.empty()) return;
                    out << name << '\t' << what;
                    for (const auto& id : ids) out << '\t' << id;
                    out << '\n';
                };
                line("order", of(kind).order);
                line("off", of(kind).off);
            }
            if (!heavy_stopped.load()) out << "stop_heavy\t0\n";
            out.flush();
            if (!out) throw std::runtime_error("not written");
        }
        std::filesystem::rename(part, path);
    } catch (...) {
        logging::write(logging::Level::warning, logging::Channel::graphics, "The shaders' order and switches could not be saved.");
    }
}
// Outside the mutex: the shaders take their own locks.
void give(Kind kind, Choices choices) {
    if (kind == Kind::world) world_shader::set_choices(std::move(choices.order), std::move(choices.off));
    else screen_shader::set_choices(std::move(choices.order), std::move(choices.off));
}
template <class Change>
void change(Kind kind, Change&& apply) {
    load();
    Choices now;
    {
        std::lock_guard lock(mutex);
        apply(of(kind));
        write();
        now = of(kind);
    }
    give(kind, std::move(now));
}
} // namespace

void load() noexcept {
    try {
        std::call_once(loaded, [] {
            std::array<Choices, 2> now;
            {
                std::lock_guard lock(mutex);
                read();
                now = held;
            }
            give(Kind::world, std::move(now[0]));
            give(Kind::screen, std::move(now[1]));
        });
    } catch (...) {}
}
Choices get(Kind kind) noexcept {
    try {
        load();
        std::lock_guard lock(mutex);
        return of(kind);
    } catch (...) {
        return {};
    }
}
void set_off(Kind kind, std::string_view plugin, bool off) noexcept {
    try {
        change(kind, [&](Choices& c) {
            std::erase(c.off, plugin);
            if (off) c.off.emplace_back(plugin);
        });
    } catch (...) {}
}
void set_order(Kind kind, std::vector<std::string> order) noexcept {
    try {
        change(kind, [&](Choices& c) { c.order = std::move(order); });
    } catch (...) {}
}
void reset(Kind kind) noexcept {
    try {
        change(kind, [](Choices& c) { c = {}; });
    } catch (...) {}
}
bool stop_heavy() noexcept { return heavy_stopped.load(); }
void set_stop_heavy(bool stop) noexcept {
    try {
        load();
        {
            std::lock_guard lock(mutex);
            if (heavy_stopped.load() == stop) return;
            heavy_stopped.store(stop);
            write();
        }
        // (Outside the mutex: the shaders take their own locks.)
        if (!stop) world_shader::allow_heavy(), screen_shader::allow_heavy();
    } catch (...) {}
}
} // namespace dingosdk::shader_choices
