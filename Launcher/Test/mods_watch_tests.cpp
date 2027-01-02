#include "Launcher/home_mods_summary.h"
#include "Launcher/mods_watch.h"
#include "Launcher/thunderstore.h"

#include "Engine/Vfs/mod_list.h"

#include <Windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace mods = dingosdk::mods;
namespace ts = dingosdk::thunderstore;
using dingosdk::launcher_gui::BasicHomeModsSummary;
using dingosdk::launcher_gui::BasicModsWatch;
using dingosdk::launcher_gui::DirIdentity;
using dingosdk::launcher_gui::HomeModsSummary;
using dingosdk::launcher_gui::HomeModsSummaryInput;
using dingosdk::launcher_gui::ModsWatch;
using dingosdk::launcher_gui::WatchEvent;
using dingosdk::launcher_gui::WatchPollStatus;
using dingosdk::launcher_gui::is_relevant_mods_change;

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

WatchEvent wait_for_event(ModsWatch& watch) {
    for (int attempt = 0; attempt < 200; ++attempt) {
        const auto ev = watch.poll_event();
        if (ev != WatchEvent::none) return ev;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return WatchEvent::none;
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

void write_text(const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    expect(static_cast<bool>(out), "failed to write test file");
}

void create_mod(const fs::path& mods_root, const std::string& folder_name, const std::string& version) {
    const auto dir = mods_root / folder_name;
    fs::create_directories(dir);
    write_text(dir / "manifest.json",
               std::string(R"({"name":")") + folder_name + R"(","version_number":")" + version + R"("})");
}

ts::Package make_package(const std::string& owner, const std::string& name, const std::string& version) {
    ts::Package pkg;
    pkg.owner = owner;
    pkg.name = name;
    pkg.full_name = owner + "-" + name;
    ts::Version ver;
    ver.number = version;
    ver.full_name = pkg.full_name + "-" + version;
    pkg.versions.push_back(std::move(ver));
    return pkg;
}

std::size_t count_store_updates(const std::vector<ts::Package>& packages, const ts::Installed& installed) {
    std::size_t total = 0;
    for (const auto& pkg : packages)
        if (ts::update_available(pkg, installed)) ++total;
    return total;
}

// Deterministic fake watch backend for injecting recursive-open failures, creation races, WAIT_FAILED,
// and continuous event streams without relying on wall-clock sleeps.
struct FakeWatchBackend {
    struct ModsHandle {
        int id{};
        bool open{};
    };
    struct ParentHandle {
        int id{};
        bool open{};
    };

    bool parent_exists{true};
    bool mods_exists{true};
    DirIdentity mods_identity{1, 0, 100, true};

    bool fail_open_mods{};
    int fail_open_mods_remaining{};
    bool fail_open_parent{};

    WatchPollStatus next_mods_poll{WatchPollStatus::none};
    WatchPollStatus next_parent_poll{WatchPollStatus::none};
    bool sticky_mods_wait_failed{};
    bool sticky_parent_wait_failed{};

    std::function<void(FakeWatchBackend&)> on_open_parent;

    int open_mods_calls{};
    int open_parent_calls{};
    int close_mods_calls{};
    int close_parent_calls{};
    int next_handle_id{1};

    bool is_directory(const fs::path& path) const noexcept {
        if (path.filename() == "Mods") return mods_exists;
        return parent_exists;
    }

    DirIdentity directory_identity(const fs::path& path) const noexcept {
        if (path.filename() == "Mods" && mods_exists) return mods_identity;
        return {};
    }

    ModsHandle open_mods(const fs::path&, DirIdentity& out_id) noexcept {
        ++open_mods_calls;
        if (!mods_exists || fail_open_mods) {
            out_id = {};
            return {};
        }
        if (fail_open_mods_remaining > 0) {
            --fail_open_mods_remaining;
            out_id = {};
            return {};
        }
        out_id = mods_identity;
        return ModsHandle{next_handle_id++, true};
    }

    void close_mods(ModsHandle& handle) noexcept {
        if (handle.open) ++close_mods_calls;
        handle = {};
    }

    bool mods_valid(const ModsHandle& handle) const noexcept { return handle.open; }

    WatchPollStatus poll_mods(ModsHandle& handle) noexcept {
        if (!handle.open) return WatchPollStatus::failed;
        if (sticky_mods_wait_failed) return WatchPollStatus::failed;
        const auto status = next_mods_poll;
        next_mods_poll = WatchPollStatus::none;
        return status;
    }

    ParentHandle open_parent(const fs::path&) {
        ++open_parent_calls;
        if (!parent_exists || fail_open_parent) return {};
        ParentHandle h{next_handle_id++, true};
        if (on_open_parent) on_open_parent(*this);
        return h;
    }

    void close_parent(ParentHandle& handle) noexcept {
        if (handle.open) ++close_parent_calls;
        handle = {};
    }

    bool parent_valid(const ParentHandle& handle) const noexcept { return handle.open; }

    WatchPollStatus poll_parent(ParentHandle& handle) noexcept {
        if (!handle.open) return WatchPollStatus::failed;
        if (sticky_parent_wait_failed) return WatchPollStatus::failed;
        const auto status = next_parent_poll;
        next_parent_poll = WatchPollStatus::none;
        return status;
    }
};

using FakeWatch = BasicModsWatch<FakeWatchBackend>;
using FakeSummary = BasicHomeModsSummary<FakeWatch>;

void path_filter_ignores_generated_and_staging_but_keeps_real_mods() {
    expect(!is_relevant_mods_change(std::wstring_view(L".reskate_plugin_data\\plugin\\state.json")),
           "plugin data writes should be ignored");
    expect(!is_relevant_mods_change(std::wstring_view(L".reskate-install\\1234-0\\Team-Deck\\manifest.json")),
           "install staging writes should be ignored");
    expect(!is_relevant_mods_change(std::wstring_view(L".reskate\\merged\\layout.toc")),
           "generated cache writes should be ignored");
    expect(!is_relevant_mods_change(std::wstring_view(L".reskate-pending\\queue")),
           "pending queue dot folder should be ignored");
    expect(!is_relevant_mods_change(std::wstring_view(L".reskate-profiles.json")),
           "profiles file does not affect scan_mods");
    expect(is_relevant_mods_change(std::wstring_view(L".reskate-excluded.json")),
           "exclusions file is read by scan_mods and must stay relevant");
    expect(is_relevant_mods_change(std::wstring_view(L"mods.json")),
           "mods.json must stay relevant");
    expect(is_relevant_mods_change(std::wstring_view(L"Team-Deck\\manifest.json")),
           "mod manifest must stay relevant");
    expect(is_relevant_mods_change(std::wstring_view(L"Team-Deck\\.reskate-studio-patch")),
           "dot-file inside a real mod folder must stay relevant");
}

void watches_parent_until_mods_folder_appears_then_tracks_changes() {
    TempDir root("basic");
    const auto mods_dir = root.path / "Mods";

    ModsWatch watch;
    expect(watch.configure(mods_dir), "initial configure should report target change");
    expect(!watch.configure(mods_dir), "repeated configure with same path should be a no-op");
    expect(watch.active() && !watch.watching_mods(), "should watch parent folder before Mods exists");
    expect(!watch.poll(), "idle folder should report no change");

    fs::create_directory(mods_dir);
    expect(wait_for_change(watch), "creating Mods should trigger notification");
    expect(watch.watching_mods(), "watcher should switch to Mods once it exists");
    expect(!watch.poll(), "subsequent poll without changes should stay quiet");

    const auto mod_dir = mods_dir / "Team-Example";
    fs::create_directory(mod_dir);
    expect(wait_for_change(watch), "adding a mod folder should trigger notification");

    write_text(mod_dir / "manifest.json", R"({"version_number":"1.0.0"})");
    expect(wait_for_change(watch), "writing a nested file inside Mods should trigger notification");
    expect(!watch.poll(), "polling again after draining should report no change");

    // Ignored dot-folders should stay quiet on native Windows ReadDirectoryChangesW.
    write_text(mods_dir / ".reskate_plugin_data" / "my_plugin" / "save.json", R"({"ok":true})");
    write_text(mods_dir / ".reskate-install" / "1-0" / "Team-Example" / "temp.bin", "staging");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    expect(!watch.poll(), "writes under .reskate_plugin_data and .reskate-install should be ignored");
}

void path_switch_and_inactive_recovery() {
    TempDir root("recovery");
    const auto missing_parent = root.path / "ModData" / "Default";
    const auto mods_dir = missing_parent / "Mods";

    ModsWatch watch;
    watch.set_retry_interval_for_test(std::chrono::milliseconds(10));
    expect(watch.configure(mods_dir), "configure on missing parent reports target change");
    expect(!watch.active(), "watch is inactive when neither Mods nor its parent exists");
    expect(!watch.poll(), "poll stays quiet while parent is still missing");

    fs::create_directories(mods_dir);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    expect(watch.poll(), "poll reports change when transitioning inactive -> active");
    expect(watch.watching_mods(), "watch attaches directly to Mods once created");
    expect(!watch.poll(), "subsequent idle poll stays quiet");

    const auto other_mods = root.path / "OtherMods";
    fs::create_directory(other_mods);
    expect(watch.configure(other_mods), "configure reports change when switching Mods path");
    expect(watch.watching_mods(), "watcher attaches to switched Mods path");
}

// Regression 1: A same-size Thunderstore refresh updates the badge and PLAY prompt regardless of
// when the worker publishes the result, and a failed fetch preserves the previous update count.
void same_size_thunderstore_refresh_updates_badge_and_play_all_timings() {
    TempDir root("store-refresh");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");

    enum class Timing { before_collect, between_collect_and_summary, after_summary };
    for (const auto timing : {Timing::before_collect, Timing::between_collect_and_summary, Timing::after_summary}) {
        struct SimStore {
            std::vector<ts::Package> packages;
            std::vector<ts::Package> incoming;
            std::string incoming_error;
            bool arrived{};
            bool loading{};
            std::uint64_t listing_generation{};

            void publish_from_worker(std::vector<ts::Package> next, std::string err = {}) {
                incoming = std::move(next);
                incoming_error = std::move(err);
                arrived = true;
                loading = false;
            }

            void collect_listing() {
                if (!arrived) return;
                arrived = false;
                if (incoming_error.empty()) {
                    packages = std::move(incoming);
                    ++listing_generation;
                }
                incoming.clear();
                incoming_error.clear();
            }
        } store;

        store.packages.push_back(make_package("Team", "Deck", "1.0.0"));
        store.listing_generation = 1;

        FakeSummary summary;
        int disk_scans = 0;
        const auto t0 = FakeSummary::Clock::now();
        const auto run_summary = [&](double sim_t, bool mods_open) {
            summary.step(
                HomeModsSummaryInput{sim_t, root.path, mods_open, false, store.listing_generation},
                t0 + std::chrono::milliseconds(static_cast<long long>(sim_t * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++disk_scans;
                    return mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store.packages, inst); });
        };

        // Startup frame: 1 enabled, 0 updates (store has 1.0.0).
        run_summary(0.0, false);
        expect(summary.view().enabled == 1 && summary.view().pending == 0, "initial summary should show 0 updates");
        expect(disk_scans == 1, "initial frame should run one disk scan");

        // User opens Mod Manager, triggers refresh, closes Mod Manager while fetch is still loading.
        store.loading = true;
        run_summary(0.5, true);
        run_summary(1.0, false);
        expect(disk_scans == 2, "closing Mod Manager should run one refresh scan");
        expect(summary.view().pending == 0, "before refresh lands, pending should still be 0");

        std::vector<ts::Package> updated_same_size;
        updated_same_size.push_back(make_package("Team", "Deck", "2.0.0"));

        // Frame where worker finishes in one of the three positions relative to collect_listing and summary.
        if (timing == Timing::before_collect) store.publish_from_worker(updated_same_size);
        store.collect_listing();
        if (timing == Timing::between_collect_and_summary) store.publish_from_worker(updated_same_size);
        run_summary(1.016, false);
        if (timing == Timing::after_summary) store.publish_from_worker(updated_same_size);

        // Next frame runs collect_listing() BEFORE summary and BEFORE PLAY reads pending.
        store.collect_listing();
        run_summary(1.032, false);

        expect(summary.view().pending == 1, "same-size Thunderstore refresh must update pending count");
        expect(summary.view().mark == "1 UPDATE", "tile badge must reflect the new update");
        // Pure Thunderstore listing update should recompute in memory without re-scanning disk!
        expect(disk_scans == 2, "same-size listing refresh should not require an extra disk scan");

        // A failed fetch must keep the previous listing and its update count.
        store.publish_from_worker({}, "network offline");
        store.collect_listing();
        run_summary(2.0, false);
        expect(summary.view().pending == 1 && summary.view().mark == "1 UPDATE",
               "failed fetch must preserve previous listing and update count");
    }
}

// Regression 2: A failed recursive watch with a successful parent watch retries and retains a working fallback.
void failed_recursive_watch_with_parent_retries_and_uses_fallback() {
    TempDir root("failed-recursive");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");

    std::vector<ts::Package> store_pkgs{make_package("Team", "Deck", "2.0.0")};

    // Case A: recursive open fails permanently while parent watch succeeds -> 30 s fallback catches change.
    {
        FakeWatchBackend backend;
        backend.fail_open_mods = true;
        FakeSummary summary(std::in_place, std::move(backend));
        const auto t0 = FakeSummary::Clock::now();
        int scans = 0;

        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
        };

        step_at(0.0);
        expect(!summary.watch().active(), "failed recursive watch with existing Mods must NOT report active");
        expect(summary.watch().watching_parent() && !summary.watch().watching_mods(),
               "parent watch succeeded while recursive watch failed");
        expect(summary.view().enabled == 1 && summary.view().pending == 1, "initial state: 1 enabled, 1 update");

        // Disable Team-Deck through the real mods.json writer.
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "disabling mod in mods.json should succeed");

        // Advance 90 seconds in 1-second steps; recursive watch keeps failing, retries run, and 30 s fallback fires.
        for (int s = 1; s <= 90; ++s) step_at(static_cast<double>(s));
        expect(summary.watch().backend_for_test().open_mods_calls > 10,
               "watcher must keep retrying recursive open on cooldown");
        expect(summary.view().enabled == 0 && summary.view().pending == 0,
               "30 s fallback must pick up disabled mod when recursive watch cannot open");
        expect(scans >= 3 && scans <= 5, "fallback scan count over 90 s should be bounded (~4 scans)");
    }

    // Case B: recursive open fails once, then succeeds on retry -> transitions to active & catches missed change.
    {
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", true), "re-enabling mod should succeed");
        FakeWatchBackend backend;
        backend.fail_open_mods_remaining = 1;
        FakeWatch watch(std::move(backend));
        const auto t0 = FakeWatch::Clock::now();
        expect(watch.configure(mods_dir, t0), "configure should report target change");
        expect(!watch.active() && watch.watching_parent() && !watch.watching_mods(),
               "first recursive open failed -> incomplete coverage");
        expect(watch.poll_event(t0 + std::chrono::seconds(1)) == WatchEvent::none,
               "should wait for retry cooldown before reopening");
        expect(watch.poll_event(t0 + std::chrono::seconds(3)) == WatchEvent::root_changed,
               "retry succeeding should report root_changed so missed edits are scanned");
        expect(watch.active() && watch.watching_mods(), "watch should now be active on Mods");
    }
}

// Regression 3: Creating Mods between existence check and parent watch registration cannot leave the
// watcher attached to the parent indefinitely.
void mods_created_during_parent_registration_attaches_to_mods() {
    const fs::path mods_dir = fs::path("C:/FakeGame/Data/Mods");
    FakeWatchBackend backend;
    backend.parent_exists = true;
    backend.mods_exists = false;
    // Simulate Mods being created right during open_parent()!
    backend.on_open_parent = [](FakeWatchBackend& self) { self.mods_exists = true; };

    FakeWatch watch(std::move(backend));
    const auto t0 = FakeWatch::Clock::now();
    expect(watch.configure(mods_dir, t0), "configure should report target change");
    expect(watch.watching_mods() && watch.active(),
           "Mods created during parent registration must immediately attach recursive watch");
}

// Regression 4: WAIT_FAILED recovers without leaving a permanently active but ineffective handle.
void wait_failed_recovers_and_falls_back_without_sticking_active() {
    TempDir root("wait-failed");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");
    std::vector<ts::Package> store_pkgs{make_package("Team", "Deck", "2.0.0")};

    // Case A: Persistent WAIT_FAILED drops active(), does not scan every 2 s, and 30 s fallback catches edits.
    {
        FakeWatchBackend backend;
        FakeSummary summary(std::in_place, std::move(backend));
        const auto t0 = FakeSummary::Clock::now();
        int scans = 0;
        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
        };

        step_at(0.0);
        expect(summary.watch().active() && summary.watch().watching_mods(), "initially watching Mods");
        expect(summary.view().enabled == 1 && summary.view().pending == 1, "initially 1 enabled, 1 update");

        summary.watch().backend_for_test().sticky_mods_wait_failed = true;
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "disabling mod should succeed");

        step_at(1.0);
        expect(!summary.watch().active() && !summary.watch().watching_mods(),
               "WAIT_FAILED must release the broken handle and mark watch inactive");

        for (int s = 2; s <= 90; ++s) step_at(static_cast<double>(s));
        expect(summary.view().enabled == 0 && summary.view().pending == 0,
               "fallback must catch disabled mod while WAIT_FAILED persists");
        expect(scans <= 5, "persistent WAIT_FAILED must not cause repeated 2-second scan storms");
    }

    // Case B: Transient WAIT_FAILED releases broken handle, retries, recovers, and reports missed change.
    {
        FakeWatchBackend backend;
        FakeWatch watch(std::move(backend));
        const auto t0 = FakeWatch::Clock::now();
        expect(watch.configure(mods_dir, t0), "configure");
        expect(watch.active() && watch.watching_mods(), "active initially");

        watch.backend_for_test().next_mods_poll = WatchPollStatus::failed;
        expect(watch.poll_event(t0 + std::chrono::seconds(1)) == WatchEvent::none,
               "transient WAIT_FAILED closes handle without spurious root_changed");
        expect(!watch.active() && !watch.watching_mods(), "handle closed after WAIT_FAILED");

        // Retry after cooldown reopens handle, then next clean poll delivers the catch-up notification.
        expect(watch.poll_event(t0 + std::chrono::seconds(4)) == WatchEvent::none,
               "retry reopens handle and awaits first clean poll");
        expect(watch.active() && watch.watching_mods(), "recovered after transient WAIT_FAILED");
        expect(watch.poll_event(t0 + std::chrono::seconds(5)) == WatchEvent::content_changed,
               "first clean poll after recovery should emit catch-up change");
        expect(watch.poll_event(t0 + std::chrono::seconds(6)) == WatchEvent::none,
               "subsequent idle polls stay quiet");
    }
}

// Regression 5: Renaming, deleting, and replacing Mods at the same path updates the summary and watches
// the replacement (exercised LIVE on native Windows NTFS with real ModsWatch + real mods::scan_mods).
void rename_delete_and_replace_mods_on_ntfs() {
    TempDir root("ntfs-replace");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    const auto old_mods_dir = data_root / "Mods.old";
    create_mod(mods_dir, "Team-Deck", "1.0.0");

    std::vector<ts::Package> store_pkgs{make_package("Team", "Deck", "2.0.0")};
    HomeModsSummary summary;
    double sim_time = 0.0;
    const auto step_now = [&] {
        summary.step(
            HomeModsSummaryInput{sim_time, root.path, false, false, 1},
            HomeModsSummary::Clock::now(),
            [&](const fs::path&) { return mods_dir; },
            [](const fs::path& d) { return mods::scan_mods(d); },
            [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
    };

    step_now();
    expect(summary.watch().watching_mods() && summary.watch().watching_parent(),
           "native NTFS watch should attach to both Mods and its parent");
    expect(summary.view().enabled == 1 && summary.view().pending == 1,
           "initial NTFS state: 1 enabled, 1 update");

    // 1. Rename Mods -> Mods.old (keeping Mods.old alive on disk).
    fs::rename(mods_dir, old_mods_dir);
    for (int i = 0; i < 50 && summary.view().enabled != 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        sim_time += 0.05;
        step_now();
    }
    expect(summary.view().enabled == 0 && summary.view().pending == 0,
           "renaming Mods away must update summary to 0 enabled, 0 updates");
    expect(!summary.watch().watching_mods() && summary.watch().active(),
           "after rename away, watcher should fall back to watching parent for replacement");

    // 2. Put a replacement Mods folder at the original path with Team-Deck 2.0.0 installed.
    create_mod(mods_dir, "Team-Deck", "2.0.0");
    for (int i = 0; i < 50 && summary.view().enabled != 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        sim_time += 0.05;
        step_now();
    }
    expect(summary.view().enabled == 1 && summary.view().pending == 0,
           "replacement Mods with 2.0.0 must show 1 enabled, 0 updates");
    expect(summary.watch().watching_mods(), "watcher must attach to the replacement Mods folder");

    // 3. Disable Team-Deck in the replacement Mods folder -> replacement watch must catch it.
    expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "disabling mod in replacement Mods");
    for (int i = 0; i < 80 && summary.view().enabled != 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        sim_time += 0.1;
        step_now();
    }
    expect(summary.view().enabled == 0 && summary.view().pending == 0,
           "disabling mod in replacement Mods must update summary");

    // 4. Simultaneous rename + replace BEFORE poll() (tests DirIdentity mismatch detection on NTFS).
    const auto old_mods_dir2 = data_root / "Mods.old2";
    const auto staged_mods = data_root / "Mods.new";
    create_mod(staged_mods, "Team-Deck", "1.0.0");
    fs::rename(mods_dir, old_mods_dir2);
    fs::rename(staged_mods, mods_dir);
    for (int i = 0; i < 50 && summary.view().enabled != 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        sim_time += 0.05;
        step_now();
    }
    expect(summary.view().enabled == 1 && summary.view().pending == 1,
           "atomic rename+replace at same path must be detected via directory identity");

    // 5. Deleting Mods while watched must also update the summary cleanly.
    fs::remove_all(mods_dir);
    for (int i = 0; i < 50 && summary.view().enabled != 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        sim_time += 0.05;
        step_now();
    }
    expect(summary.view().enabled == 0 && summary.view().pending == 0,
           "deleting Mods must update summary to 0 enabled, 0 updates");
}

// Regression 6: Receiving a listing while Mod Manager remains open doesn't cause a filesystem
// lookup every frame.
void listing_while_mod_manager_open_does_not_probe_every_frame() {
    TempDir root("mm-open");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");

    FakeSummary summary;
    const auto t0 = FakeSummary::Clock::now();
    int root_calls = 0;
    int scan_calls = 0;
    std::uint64_t store_gen = 0;
    std::vector<ts::Package> store_pkgs;

    const auto step_frame = [&](double sec, bool mods_open) {
        summary.step(
            HomeModsSummaryInput{sec, root.path, mods_open, false, store_gen},
            t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
            [&](const fs::path&) {
                ++root_calls;
                return mods_dir;
            },
            [&](const fs::path& d) {
                ++scan_calls;
                return mods::scan_mods(d);
            },
            [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
    };

    // Initial home frame.
    step_frame(0.0, false);
    expect(root_calls == 1 && scan_calls == 1, "startup frame calls root & scan once");

    // Open Mod Manager before Thunderstore listing arrives, then listing arrives on frame 60,
    // and Mod Manager stays open for 600 frames (10 s at 60 Hz).
    const int root_before = root_calls;
    const int scan_before = scan_calls;
    for (int f = 1; f <= 600; ++f) {
        if (f == 60) {
            store_pkgs.push_back(make_package("Team", "Deck", "2.0.0"));
            ++store_gen;
        }
        step_frame(f / 60.0, true);
    }
    expect(root_calls == root_before, "Mod Manager open with listing arrival must make 0 mods_root() calls");
    expect(scan_calls == scan_before, "Mod Manager open with listing arrival must make 0 home scan_mods() calls");

    // Closing Mod Manager refreshes immediately and shows the pending update.
    step_frame(10.1, false);
    expect(root_calls == root_before + 1 && scan_calls == scan_before + 1,
           "closing Mod Manager should trigger one immediate refresh");
    expect(summary.view().pending == 1, "pending update from listing that arrived while open must appear");
}

// Regression 7: Continuous unrelated writes cannot indefinitely postpone a change to mods.json,
// nor cause more full scans than the old 5-second poll.
void continuous_writes_bounded_wait_and_rate_limit() {
    TempDir root("continuous-writes");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");

    // Case A: Every 200 ms for 60 s (even unfiltered events) cannot postpone a mods.json change forever.
    {
        FakeSummary summary;
        const auto t0 = FakeSummary::Clock::now();
        int scans = 0;
        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return mods::scan_mods(d);
                },
                [](const ts::Installed&) { return std::size_t{0}; });
        };

        step_at(0.0);
        expect(summary.view().enabled == 1, "initially 1 enabled");
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "disable mod");

        for (int step = 1; step <= 300; ++step) {
            summary.watch().backend_for_test().next_mods_poll = WatchPollStatus::relevant_change;
            step_at(step * 0.2);
        }
        expect(summary.view().enabled == 0,
               "continuous 200 ms writes must NOT postpone mods.json change indefinitely");
        expect(scans <= 14, "continuous 200 ms writes should stay rate-limited (~12 scans/min)");
    }

    // Case B: Every 1 s for 60 s must stay rate-limited instead of running 61 full scans.
    {
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", true), "re-enable mod");
        FakeSummary summary;
        const auto t0 = FakeSummary::Clock::now();
        int scans = 0;
        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return mods::scan_mods(d);
                },
                [](const ts::Installed&) { return std::size_t{0}; });
        };

        step_at(0.0);
        for (int sec = 1; sec <= 60; ++sec) {
            summary.watch().backend_for_test().next_mods_poll = WatchPollStatus::relevant_change;
            step_at(static_cast<double>(sec));
            step_at(static_cast<double>(sec) + 0.4);
        }
        expect(scans <= 14, "1-second sustained writes must stay bounded (<=14 scans/min, not 61)");
    }
}

// Regression 8: Installation staging activity doesn't repeatedly scan the Mods tree from the home screen.
void install_staging_does_not_repeatedly_scan_from_home() {
    TempDir root("install-staging");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");

    FakeSummary summary;
    const auto t0 = FakeSummary::Clock::now();
    int scans = 0;
    const auto step_at = [&](double sec, bool busy) {
        summary.step(
            HomeModsSummaryInput{sec, root.path, false, busy, 1},
            t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
            [&](const fs::path&) { return mods_dir; },
            [&](const fs::path& d) {
                ++scans;
                return mods::scan_mods(d);
            },
            [](const ts::Installed&) { return std::size_t{0}; });
    };

    step_at(0.0, false);
    expect(scans == 1, "initial startup scan");

    // Installation runs for 12 s on the home screen (Mod Manager closed) with watch events every second.
    for (int sec = 1; sec <= 12; ++sec) {
        summary.watch().backend_for_test().next_mods_poll = WatchPollStatus::relevant_change;
        step_at(static_cast<double>(sec), true);
        step_at(static_cast<double>(sec) + 0.5, true);
    }
    expect(scans == 1, "0 home-screen scans should run while mods_busy is true");

    // Install completes: add second mod and clear mods_busy -> 1 immediate scan picks it up.
    create_mod(mods_dir, "Team-Second", "1.0.0");
    step_at(13.0, false);
    expect(scans == 2, "finishing install should run one immediate scan");
    expect(summary.view().enabled == 2, "newly installed mod should appear once install settles");
}

// Regression 9: A temporary failure reading mods.json recovers after the file becomes readable again
// without needing another content change, and a persistent malformed file never becomes a per-frame retry.
void temporary_and_persistent_mods_json_read_failures() {
    TempDir root("mods-json-issue");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    create_mod(mods_dir, "Team-Deck", "1.0.0");
    expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "write disabled Team-Deck");
    std::vector<ts::Package> store_pkgs{make_package("Team", "Deck", "2.0.0")};

    const auto make_unreadable_recovery_list = [&] {
        auto list = mods::scan_mods(data_root);
        // Simulate scan_mods()'s recovery behaviour when mods.json cannot be read:
        // sets list.issue and lists all discovered folders as enabled.
        list.issue = "mods.json could not be opened";
        for (auto& entry : list.entries) entry.enabled = true;
        return list;
    };

    // Case A: Failed read on startup -> must NOT present recovery list as confirmed enabled,
    // and must recover once readable without any new filesystem notification.
    {
        FakeSummary summary;
        const auto t0 = FakeSummary::Clock::now();
        bool unreadable = true;
        int scans = 0;

        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return unreadable ? make_unreadable_recovery_list() : mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
        };

        step_at(0.0);
        expect(summary.view().enabled == 0 && summary.view().pending == 0,
               "startup mods.json failure must not present recovery list as confirmed enabled/updates");
        expect(summary.view().mark_bad && summary.issue_retry_active(),
               "startup failure should flag bad state and arm bounded retry");

        // Restore read access without modifying file contents or emitting a watch notification.
        unreadable = false;
        step_at(0.5);
        expect(scans == 1, "retry must respect backoff cooldown");
        step_at(1.1);
        expect(scans == 2, "retry should run once cooldown expires");
        expect(!summary.issue_retry_active() && !summary.view().mark_bad,
               "successful retry should clear issue state");
        expect(summary.view().enabled == 0 && summary.view().pending == 0,
               "recovered startup summary should match disabled Team-Deck");
    }

    // Case B: Failed read after a change notification -> preserves last good summary until readable,
    // then recovers without needing another content change.
    {
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", true), "start with Team-Deck enabled");
        FakeSummary summary;
        const auto t0 = FakeSummary::Clock::now();
        bool unreadable = false;
        int scans = 0;

        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return unreadable ? make_unreadable_recovery_list() : mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
        };

        step_at(0.0);
        expect(summary.view().enabled == 1 && summary.view().pending == 1, "good baseline: 1 enabled, 1 update");

        // Mod gets disabled on disk, watch fires, but mods.json is temporarily unreadable during scan.
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "disable mod on disk");
        unreadable = true;
        summary.watch().backend_for_test().next_mods_poll = WatchPollStatus::relevant_change;
        step_at(1.0);
        step_at(1.4);
        expect(scans == 2 && summary.issue_retry_active(), "failed rescan should schedule retry");
        expect(summary.view().enabled == 1 && summary.view().pending == 1 &&
                   summary.view().mark_bad && summary.view().mark == "CHECK MODS",
               "failed rescan should preserve last good count while surfacing CHECK MODS");

        // Restore read access without emitting another watch notification.
        unreadable = false;
        step_at(2.5);
        expect(scans == 3 && !summary.issue_retry_active() && !summary.view().mark_bad,
               "bounded retry should recover cleanly and clear CHECK MODS");
        expect(summary.view().enabled == 0 && summary.view().pending == 0,
               "recovered summary should reflect disabled Team-Deck");
    }

    // Case C: Persistent malformed mods.json must back off and NEVER bypass debounce/rate-limit,
    // even when relevant watch notifications fire on every single step.
    {
        write_text(mods_dir / "mods.json", "{ broken json");
        FakeSummary summary;
        const auto t0 = FakeSummary::Clock::now();
        int scans = 0;
        for (int step = 0; step <= 300; ++step) {
            const double sec = step * 0.2; // 60 s at 200 ms cadence
            if (step > 0) summary.watch().backend_for_test().next_mods_poll = WatchPollStatus::relevant_change;
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
        }
        expect(scans <= 14,
               "malformed mods.json with 200 ms watch events over 60 s must stay within healthy rate limit (<=14 scans)");
        expect(summary.view().enabled == 0 && summary.view().pending == 0 &&
                   summary.view().mark_bad && summary.view().mark == "CHECK MODS",
               "persistent malformed mods.json must not report recovery list as enabled");
    }

    // Case D: Active watch that silently misses external edits (Wine/Proton/macOS or network share)
    // still picks up changes via the 30 s safety fallback without requiring Mod Manager to open.
    {
        std::error_code ec;
        fs::remove(mods_dir / "mods.json", ec);
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", true), "restore readable mods.json");
        FakeSummary summary;
        const auto t0 = FakeSummary::Clock::now();
        int scans = 0;
        const auto step_at = [&](double sec) {
            summary.step(
                HomeModsSummaryInput{sec, root.path, false, false, 1},
                t0 + std::chrono::milliseconds(static_cast<long long>(sec * 1000.0)),
                [&](const fs::path&) { return mods_dir; },
                [&](const fs::path& d) {
                    ++scans;
                    return mods::scan_mods(d);
                },
                [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
        };

        step_at(0.0);
        expect(summary.watch().active() && summary.view().enabled == 1 && scans == 1,
               "active watch starts with 1 enabled mod");

        // Edit mods.json without delivering any watch notification (simulating Wine/macOS/SMB).
        expect(mods::set_mod_enabled(mods_dir, "Team-Deck", false), "disable mod silently");
        step_at(10.0);
        expect(scans == 1, "active watch should not rescan within 10 s when silent");
        step_at(30.1);
        expect(scans == 2 && summary.view().enabled == 0,
               "30 s safety fallback should catch missed edits even when watch reports active");
    }
}

// Native Windows verification with a populated Mods folder (30 mods): verifies idle home-screen
// and Mod-Manager-open filesystem operation counts alongside live NTFS rename/replacement.
void native_windows_populated_mods_check() {
    TempDir root("populated-ntfs");
    const auto data_root = root.path / "Data";
    const auto mods_dir = data_root / "Mods";
    for (int i = 0; i < 30; ++i) {
        create_mod(mods_dir, "Author-Mod" + std::to_string(i), "1.0.0");
    }
    expect(mods::set_mod_enabled(mods_dir, "Author-Mod0", false), "disable one mod");
    // Enumerate the freshly created temp fixture once so NTFS flushes initial directory metadata
    // before the launcher starts watching (matching an existing populated Mods folder on disk).
    (void)mods::scan_mods(data_root);

    std::vector<ts::Package> store_pkgs;
    for (int i = 0; i < 30; ++i) {
        store_pkgs.push_back(make_package("Author", "Mod" + std::to_string(i), i < 3 ? "2.0.0" : "1.0.0"));
    }

    HomeModsSummary summary;
    int root_calls = 0;
    int scan_calls = 0;
    std::string scan_frames;
    std::uint64_t store_gen = 0;
    int current_frame = -1;

    const auto step_at = [&](double sec, bool mods_open) {
        summary.step(
            HomeModsSummaryInput{sec, root.path, mods_open, false, store_gen},
            HomeModsSummary::Clock::now(),
            [&](const fs::path&) {
                ++root_calls;
                return mods_dir;
            },
            [&](const fs::path& d) {
                ++scan_calls;
                if (!scan_frames.empty()) scan_frames += ",";
                scan_frames += std::to_string(current_frame);
                return mods::scan_mods(d);
            },
            [&](const ts::Installed& inst) { return count_store_updates(store_pkgs, inst); });
    };

    // 1. Sit idle on home screen for 600 simulated frames (10 s at 60 Hz); listing arrives at frame 30.
    for (int f = 0; f < 600; ++f) {
        current_frame = f;
        if (f == 30) store_gen = 1;
        step_at(f / 60.0, false);
    }
    expect(summary.view().installed == 30 && summary.view().enabled == 29 && summary.view().pending == 2,
           "populated folder summary should show 29/30 enabled and 2 updates (Mod0 is disabled)");
    if (scan_calls != 1) {
        throw std::runtime_error("expected 1 scan_mods() while idle on home screen, got " +
                                 std::to_string(scan_calls) + " at frames [" + scan_frames + "] (root_calls=" +
                                 std::to_string(root_calls) + ")");
    }
    expect(root_calls <= 3, "sitting idle on home screen for 10 s should call mods_root() at most 3 times (5 s cadence)");

    // 2. Open Mod Manager for 600 frames (10 s at 60 Hz) while a new listing arrives mid-way.
    const int mm_root_before = root_calls;
    const int mm_scan_before = scan_calls;
    for (int f = 0; f < 600; ++f) {
        if (f == 120) {
            store_pkgs[3].versions[0].number = "2.0.0";
            store_pkgs[3].versions[0].full_name = "Author-Mod3-2.0.0";
            ++store_gen;
        }
        step_at(10.0 + f / 60.0, true);
    }
    expect(root_calls == mm_root_before, "Mod Manager open for 10 s after listing arrival should make 0 mods_root() calls");
    expect(scan_calls == mm_scan_before, "Mod Manager open for 10 s after listing arrival should make 0 scan_mods() calls");

    std::cout << "[populated NTFS check: 30 mods] home 10s (600 frames): mods_root=" << mm_root_before
              << ", scan_mods=" << mm_scan_before
              << " | Mod Manager open 10s (600 frames, listing arrived): mods_root=" << (root_calls - mm_root_before)
              << ", scan_mods=" << (scan_calls - mm_scan_before) << '\n';
}

} // namespace

int main() {
    try {
        path_filter_ignores_generated_and_staging_but_keeps_real_mods();
        watches_parent_until_mods_folder_appears_then_tracks_changes();
        path_switch_and_inactive_recovery();
        same_size_thunderstore_refresh_updates_badge_and_play_all_timings();
        failed_recursive_watch_with_parent_retries_and_uses_fallback();
        mods_created_during_parent_registration_attaches_to_mods();
        wait_failed_recovers_and_falls_back_without_sticking_active();
        rename_delete_and_replace_mods_on_ntfs();
        listing_while_mod_manager_open_does_not_probe_every_frame();
        continuous_writes_bounded_wait_and_rate_limit();
        install_staging_does_not_repeatedly_scan_from_home();
        temporary_and_persistent_mods_json_read_failures();
        native_windows_populated_mods_check();
        std::cout << "Launcher ModsWatch and HomeModsSummary tests passed (13/13)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
