#include "Launcher/mods_watch.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;
using dingosdk::launcher_gui::ModsWatch;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool wait_for_change(ModsWatch& watch) {
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (watch.poll()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / ("reskate-mods-watch-test-" + std::to_string(GetCurrentProcessId()));
        std::error_code error;
        fs::remove_all(path, error);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

void watches_parent_until_mods_folder_appears_then_tracks_changes() {
    TempDir root;
    const auto mods = root.path / "Mods";

    ModsWatch watch;
    watch.configure(mods);
    expect(watch.active() && !watch.watching_mods(), "should watch parent folder before Mods exists");
    expect(!watch.poll(), "idle folder should report no change");

    fs::create_directory(mods);
    expect(wait_for_change(watch), "creating Mods should trigger notification");
    expect(watch.watching_mods(), "watcher should switch to Mods once it exists");
    expect(!watch.poll(), "subsequent poll without changes should stay quiet");

    const auto mod_dir = mods / "Team-Example";
    fs::create_directory(mod_dir);
    expect(wait_for_change(watch), "adding a mod folder should trigger notification");

    {
        std::ofstream out(mod_dir / "manifest.json", std::ios::trunc);
        out << R"({"version_number":"1.0.0"})";
    }
    expect(wait_for_change(watch), "writing a nested file inside Mods should trigger notification");
    expect(!watch.poll(), "polling again after draining should report no change");
}

} // namespace

int main() {
    try {
        watches_parent_until_mods_folder_appears_then_tracks_changes();
        std::cout << "Launcher ModsWatch tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
