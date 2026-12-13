#include "Launcher/mods_watch.h"

#include <Windows.h>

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
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (watch.poll()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

struct TempDir {
    fs::path path;
    explicit TempDir(const char* suffix) {
        path = fs::temp_directory_path() / ("reskate-mods-watch-test-" + std::string(suffix) + "-" +
                                            std::to_string(GetCurrentProcessId()));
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
    TempDir root("basic");
    const auto mods = root.path / "Mods";

    ModsWatch watch;
    expect(watch.configure(mods), "initial configure should report target change");
    expect(!watch.configure(mods), "repeated configure with same path should be a no-op");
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

void path_switch_and_inactive_recovery() {
    TempDir root("recovery");
    const auto missing_parent = root.path / "ModData" / "Default";
    const auto mods = missing_parent / "Mods";

    ModsWatch watch;
    watch.set_retry_interval_for_test(std::chrono::milliseconds(10));
    expect(watch.configure(mods), "configure on missing parent reports target change");
    expect(!watch.active(), "watch is inactive when neither Mods nor its parent exists");
    expect(!watch.poll(), "poll stays quiet while parent is still missing");

    fs::create_directories(mods);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    expect(watch.poll(), "poll reports change when transitioning inactive -> active");
    expect(watch.watching_mods(), "watch attaches directly to Mods once created");
    expect(!watch.poll(), "subsequent idle poll stays quiet");

    const auto other_mods = root.path / "OtherMods";
    fs::create_directory(other_mods);
    expect(watch.configure(other_mods), "configure reports change when switching Mods path");
    expect(watch.watching_mods(), "watcher attaches to switched Mods path");
}

} // namespace

int main() {
    try {
        watches_parent_until_mods_folder_appears_then_tracks_changes();
        path_switch_and_inactive_recovery();
        std::cout << "Launcher ModsWatch tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
