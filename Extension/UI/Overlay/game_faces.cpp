#include "game_faces.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/ui_textures.h"
#include "Engine/Vfs/content_cache.h"
#include "Engine/Vfs/game_bundles.h"
#include "Extension/Plugins/plugin_font.h"
#include "Extension/Plugins/plugin_ui.h"
#include "Extension/Skater/xray_skeleton.h"
#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace dingosdk::overlay::game_faces {
namespace {
namespace ui = addr::ui_textures;
namespace fb = dingosdk::frostbite;
namespace fs = std::filesystem;
static_assert(ui::faces.size() == plugin_ui::game_faces.size());
std::atomic<bool> started{};

// A TrueType file (its version 1.0) or an OpenType one ("OTTO").
bool font_file(const std::vector<std::byte>& bytes) {
    return bytes.size() >= 12 && ((bytes[0] == std::byte{0} && bytes[1] == std::byte{1}) || (bytes[0] == std::byte{'O'} && bytes[1] == std::byte{'T'}));
}
// Builds before the faces were held in memory kept them as files in ReSkate's cache: <cache>/fonts/<face>.ttf,
// written beside it as .part first. Those go, and the folder with them when nothing else is in it.
void delete_old_files() {
    std::error_code error;
    const auto folder = content_cache::directory() / "fonts";
    for (const auto name : plugin_ui::game_faces) {
        const auto file = folder / (std::string(name) + ".ttf");
        auto part = file;
        part += L".part";
        for (const auto& one : {file, part})
            if (fs::remove(one, error))
                logging::log(logging::Level::info, logging::Channel::graphics, "The game's face kept as a file by an earlier build is deleted: {}.", one.string());
    }
    if (fs::is_empty(folder, error) && !error) fs::remove(folder, error);
}
void read_faces() {
    try {
        delete_old_files();
    } catch (const std::exception&) {
        // (No cache folder: nothing was kept in it.)
    }
    vfs::GameData data(xray::game_folder());
    const auto toc = data.read_toc(ui::face_toc);
    const auto bundle = data.read_bundle(toc, ui::face_bundle);
    if (!bundle) throw std::runtime_error("the bundle of its faces is missing");
    std::size_t held = 0;
    for (std::size_t face = 0; face < ui::faces.size(); ++face) {
        std::size_t index{};
        const auto* asset = bundle->find(fb::AssetKind::resource, ui::faces[face], &index);
        const auto* payload = asset ? bundle->payload(fb::AssetKind::resource, index) : nullptr;
        if (!payload) {
            logging::log(logging::Level::warning, logging::Channel::graphics, "The game's face {} is missing.", ui::faces[face]);
            continue;
        }
        const auto bytes = data.read(*payload);
        if (!font_file(bytes)) {
            logging::log(logging::Level::warning, logging::Channel::graphics, "The game's face {} is not a font file.", ui::faces[face]);
            continue;
        }
        // Held in memory alone: Windows reads it from there (plugin_font.h), and it is never on disk.
        plugins::font::hold_memory_font(key(face), std::make_shared<const std::string>(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        ++held;
    }
    logging::log(logging::Level::info, logging::Channel::graphics, "The game's faces are held in memory for plugins ({} of {}).", held, ui::faces.size());
}
}

std::string key(std::size_t face) {
    if (face >= plugin_ui::game_faces.size()) return {};
    return std::string(plugins::font::memory_scheme) + std::string(plugin_ui::game_faces[face]);
}

void prepare() noexcept {
    if (started.exchange(true)) return;
    try {
        std::thread([] {
            // (Nothing may leave a thread of its own: the game would close.)
            try {
                read_faces();
            } catch (const std::exception& error) {
                logging::log(logging::Level::warning, logging::Channel::graphics, "The game's faces are unavailable: {}.", error.what());
            } catch (...) {
            }
        }).detach();
    } catch (...) {
    }
}
}
