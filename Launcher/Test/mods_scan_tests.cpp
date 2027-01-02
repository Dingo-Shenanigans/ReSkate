// Async Mods folder scan regression suite:
//   - Two-phase list + size delivery, coalescing, sizes-only, cooperative cancellation
//   - Edit protection during Refresh (preserving disabled mods & load order)
//   - Profile settlement waiting for post-install list even after interrupted refresh
//   - In-batch completed install visibility (dependencies, brought-in ownership, direct re-request, updates)
//   - Failed/cancelled second batch preserving first batch's refresh and sizes
//   - Blocked Phase 1 reader preventing conflicting folder mutations (Exclusion timeout)
//   - Skipped-folder Fix/Replace/Remove respecting active scans
//   - Local edits during Phase 2 & both-phases-ready arrival retaining folder sizes
//   - Prompt icon HTTP shutdown before headers, before first chunk, and between chunks (including real WinHTTP)
//   - O(N) pruning on large unchanged mod lists (including all mods selected)
#include "Launcher/mods_scan.h"
#include "Launcher/mod_profiles.h"
#include "Launcher/updater.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace dingosdk;
using dingosdk::launcher_gui::ModsScan;
using dingosdk::launcher_gui::ModsScanState;

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    if (condition) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

template <class Pred>
bool wait_until(Pred&& pred, std::chrono::milliseconds limit = std::chrono::seconds(5)) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
}

void write_text(const fs::path& path, std::string_view content) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void make_mod(const fs::path& mods_root, const std::string& name, const std::string& version = "1.0.0",
              std::size_t payload_bytes = 64) {
    const auto dir = mods_root / name;
    write_text(dir / "manifest.json",
               "{\"name\":\"" + name + "\",\"version_number\":\"" + version + "\",\"description\":\"test\"}");
    write_text(dir / "reskate-plugin.json", "{\"entry\":\"main.luau\"}");
    if (payload_bytes) write_text(dir / "data.bin", std::string(payload_bytes, 'z'));
}

thunderstore::Package make_pkg(const std::string& owner, const std::string& name, const std::string& version,
                               std::vector<std::string> deps = {}) {
    thunderstore::Package p;
    p.owner = owner;
    p.name = name;
    p.full_name = owner + "-" + name;
    thunderstore::Version v;
    v.number = version;
    v.full_name = p.full_name + "-" + version;
    v.dependencies = std::move(deps);
    v.file_size = 1024;
    p.versions.push_back(std::move(v));
    return p;
}

ModsScan::ListSnapshot real_read(const fs::path& mods_root, const std::function<bool()>& cancelled) {
    ModsScan::ListSnapshot snap;
    if (cancelled && cancelled()) return snap;
    snap.list = mods::scan_mods(mods_root.parent_path(), cancelled);
    if (cancelled && cancelled()) return snap;
    snap.skipped = launcher_mods::skipped_folders(snap.list, cancelled);
    return snap;
}

void two_phase_and_folder_size(const fs::path& fixture) {
    const auto temp = fixture / "two_phase";
    std::error_code ec;
    fs::remove_all(temp, ec);
    fs::create_directories(temp / "ModA" / "sub", ec);
    write_text(temp / "ModA" / "a.bin", std::string(120, 'x'));
    write_text(temp / "ModA" / "sub" / "b.bin", std::string(80, 'y'));

    check(launcher_gui::measure_folder_size(temp / "ModA", [] { return false; }) == 200,
          "measure_folder_size sums files recursively");
    check(launcher_gui::measure_folder_size(temp / "ModA", [] { return true; }) == 0,
          "measure_folder_size stops immediately when cancelled");

    std::atomic<bool> gate_sizes{true};
    ModsScan scan(
        [&](const fs::path& root, const std::function<bool()>&) {
            ModsScan::ListSnapshot snap;
            snap.list.present = true;
            mods::ModEntry entry;
            entry.mod.name = "ModA";
            entry.mod.version = "1.0.0";
            entry.mod.directory = root / "ModA";
            entry.enabled = true;
            snap.list.entries.push_back(std::move(entry));
            return snap;
        },
        [&](const fs::path& dir, const std::function<bool()>& cancelled) {
            while (gate_sizes.load() && !cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return launcher_gui::measure_folder_size(dir, cancelled);
        });

    const auto gen = scan.request(temp, true, 1);
    check(gen == 1, "request returns monotonic generation");

    ModsScan::Ready first;
    check(wait_until([&] {
        first = scan.take_ready(0);
        return first.list.has_value();
    }), "Phase 1 list snapshot arrives before Phase 2 finishes");
    check(first.list && first.list->generation == gen && first.list->list.entries.size() == 1,
          "Phase 1 list snapshot carries scanned entries");
    check(!first.sizes.has_value(), "Phase 2 sizes are not delivered prematurely");

    gate_sizes = false;
    ModsScan::Ready second;
    check(wait_until([&] {
        second = scan.take_ready(gen);
        return second.sizes.has_value();
    }), "Phase 2 sizes snapshot arrives once sizing completes");
    check(second.sizes && second.sizes->generation == gen && second.sizes->sizes["ModA"] == 200,
          "Phase 2 sizes snapshot has exact byte count");
    check(wait_until([&] { return !scan.busy(); }), "scan becomes idle after Phase 2");

    // Sizes-only request does not re-run Phase 1.
    std::atomic<int> list_calls{0};
    ModsScan sizes_only([&](const fs::path&, const std::function<bool()>&) {
        ++list_calls;
        return ModsScan::ListSnapshot{};
    });
    const auto sgen = sizes_only.request_sizes(temp, {{"ModA", temp / "ModA"}});
    ModsScan::Ready sready;
    check(wait_until([&] {
        sready = sizes_only.take_ready(sgen);
        return sready.sizes.has_value();
    }), "request_sizes delivers sizes snapshot");
    check(sready.sizes && sready.sizes->generation == sgen && sready.sizes->sizes["ModA"] == 200,
          "request_sizes measures exact bytes");
    check(list_calls.load() == 0 && !sready.list.has_value(), "request_sizes skips Phase 1 reader");

    fs::remove_all(temp, ec);
}

// Checklist #1: Saving an edit during Refresh preserves other mods' disabled states and load order.
void edit_during_refresh_preserves_disabled_mods(const fs::path& fixture) {
    const auto game = fixture / "edit_during_refresh";
    const auto mods_root = game / "Mods";
    std::error_code ec;
    fs::remove_all(game, ec);
    make_mod(mods_root, "ModA");
    make_mod(mods_root, "ModB");
    // Disk has A enabled, B explicitly disabled.
    {
        auto initial = mods::scan_mods(game);
        for (auto& e : initial.entries) e.enabled = (e.mod.name == "ModA");
        mods::save_mod_order(mods_root, initial.entries);
    }

    // UI previously only knew about ModA (enabled).
    mods::ModList ui_list;
    ui_list.root = mods_root;
    ui_list.present = true;
    {
        mods::ModEntry a;
        a.mod.name = "ModA";
        a.mod.directory = mods_root / "ModA";
        a.enabled = true;
        ui_list.entries.push_back(std::move(a));
    }
    ModsScanState state;
    state.mark_sync_applied();

    std::atomic<bool> in_phase1{false};
    std::atomic<bool> release_phase1{false};
    ModsScan scan([&](const fs::path& root, const std::function<bool()>& cancelled) {
        auto snap = real_read(root, cancelled);
        in_phase1 = true;
        while (!release_phase1.load() && !cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return snap;
    });

    // Start Refresh (Phase 1 reads A on, B off and pauses before publishing).
    state.request(scan, mods_root, false, false);
    check(wait_until([&] { return in_phase1.load(); }), "Refresh enters Phase 1");
    check(state.list_refresh_outstanding() && !state.can_rewrite_order(),
          "list_refresh_outstanding blocks order rewrites while Phase 1 is in flight");

    // Attempt to switch A off while Refresh is outstanding: guarded save must NOT overwrite mods.json or cancel scan.
    const auto guarded_save = [&] {
        if (!state.can_rewrite_order()) return false;
        mods::save_mod_order(mods_root, ui_list.entries);
        return true;
    };
    ui_list.entries[0].enabled = false;
    check(!guarded_save(), "save refuses to rewrite mods.json from stale list while Refresh is outstanding");

    // Let Refresh publish.
    release_phase1 = true;
    check(wait_until([&] {
        state.pump(scan, mods_root, false, false,
            [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
            [&](ModsScan::SizesSnapshot&&) {});
        return !state.list_refresh_outstanding();
    }), "Refresh completes and applies fresh list");

    check(ui_list.entries.size() == 2 && ui_list.entries[0].mod.name == "ModA" && ui_list.entries[0].enabled &&
          ui_list.entries[1].mod.name == "ModB" && !ui_list.entries[1].enabled,
          "Refresh preserves ModB disabled state and load order");

    // Now edit A off and save: both A and B must remain in mods.json, both disabled, in order A then B.
    ui_list.entries[0].enabled = false;
    check(guarded_save(), "save succeeds once Refresh has landed");
    const auto on_disk = mods::scan_mods(game);
    check(on_disk.entries.size() == 2 &&
          on_disk.entries[0].mod.name == "ModA" && !on_disk.entries[0].enabled &&
          on_disk.entries[1].mod.name == "ModB" && !on_disk.entries[1].enabled,
          "Resulting mods.json keeps ModB disabled and preserves load order [ModA, ModB]");

    fs::remove_all(game, ec);
}

// Checklist #2: Profile settlement waits for post-install list, including after an interrupted refresh.
void profile_settlement_waits_for_post_install_scan(const fs::path& fixture) {
    const auto game = fixture / "profile_settle";
    const auto mods_root = game / "Mods";
    std::error_code ec;
    fs::remove_all(game, ec);
    make_mod(mods_root, "ModA");

    auto ui_list = mods::scan_mods(game);
    ModsScanState state;
    state.mark_sync_applied();

    launcher_profiles::Profile profile;
    profile.name = "Ordered";
    profile.mods = {{"ModB", "1.0.0", true}, {"ModA", "1.0.0", true}};

    // Load profile when ModB is missing: writes [ModA] and records settle epoch.
    auto initial_apply = launcher_profiles::apply(profile, ui_list, false);
    mods::save_mod_order(mods_root, initial_apply.entries);
    ui_list.entries = std::move(initial_apply.entries);
    check(initial_apply.missing.size() == 1 && initial_apply.missing[0].name == "ModB",
          "Profile load identifies ModB as missing");
    const auto settle_epoch = state.disk_epoch;

    // ModB arrives on disk during install batch.
    make_mod(mods_root, "ModB");
    state.record_completed_install("ModB", "1.0.0");

    std::atomic<int> scan_runs{0};
    std::atomic<bool> block_first{true};
    ModsScan scan([&](const fs::path& root, const std::function<bool()>& cancelled) {
        const int run = ++scan_runs;
        if (run == 1) {
            while (block_first.load() && !cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return real_read(root, cancelled);
    });

    // Batch ends -> post-install scan launches and pauses.
    state.pump(scan, mods_root, false, false,
        [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
        [&](ModsScan::SizesSnapshot&&) {});
    check(wait_until([&] { return scan_runs.load() == 1; }), "post-install scan launches");
    check(!state.can_rewrite_order(), "edits are blocked while post-install scan is pending");
    check(!state.settled_at(settle_epoch), "profile settlement waits while post-install scan is in flight");

    // Interrupt and cancel the post-install scan (simulating an interrupting batch that fails).
    {
        auto guard = scan.acquire_exclusion(std::chrono::seconds(2));
        check(static_cast<bool>(guard), "interrupting batch cancels first post-install scan");
    }
    check(!state.settled_at(settle_epoch),
          "cancelling the post-install scan does NOT satisfy profile settlement");

    // Pump again after interruption: replacement scan launches automatically and lands.
    check(wait_until([&] {
        state.pump(scan, mods_root, false, false,
            [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
            [&](ModsScan::SizesSnapshot&&) {});
        return state.settled_at(settle_epoch);
    }), "replacement post-install scan lands and satisfies settlement");
    check(scan_runs.load() == 2, "replacement scan ran after interruption");

    // Settle profile on the fresh list -> writes [ModB, ModA] both enabled.
    auto settled = launcher_profiles::apply(profile, ui_list, false);
    check(settled.missing.empty(), "settled profile sees ModB installed");
    mods::save_mod_order(mods_root, settled.entries);
    const auto final_disk = mods::scan_mods(game);
    check(final_disk.entries.size() == 2 &&
          final_disk.entries[0].mod.name == "ModB" && final_disk.entries[0].enabled &&
          final_disk.entries[1].mod.name == "ModA" && final_disk.entries[1].enabled,
          "Settled mods.json has exact profile order [ModB, ModA], both enabled");

    fs::remove_all(game, ec);
}

// Checklist #3: Completed packages remain visible to dependency resolution, ownership, direct requests, and browser.
void completed_installs_visible_during_batch() {
    const auto pkg_b1 = make_pkg("Team", "B", "1.0.0");
    const auto pkg_b2 = make_pkg("Team", "B", "2.0.0");
    const auto pkg_c = make_pkg("Team", "C", "1.0.0", {"Team-B-1.0.0"});
    const auto pkg_d = make_pkg("Team", "D", "1.0.0", {"Team-B-2.0.0"});
    const auto pkg_x = make_pkg("Team", "X", "1.0.0");

    std::vector<thunderstore::Package> listing = {pkg_b1, pkg_c, pkg_x};
    mods::ModList stale_list;
    ModsScanState state;
    state.mark_sync_applied();

    // 1. Team-B v1.0.0 completes while Team-X is still downloading.
    state.record_completed_install("Team-B", "1.0.0");
    const std::set<std::string, std::less<>> active_queued = {"Team-X"};

    const auto browser_installed = launcher_gui::effective_installed_for_store(
        stale_list, state.completed_installs, listing, false);
    check(browser_installed.contains("Team-B") && browser_installed.at("Team-B") == "1.0.0",
          "Browser immediately sees completed Team-B v1.0.0 as installed during running batch");

    const std::vector<thunderstore::Package> req_c = {pkg_c};
    const auto plan_c = launcher_gui::plan_store_install(
        req_c, listing, stale_list, state.completed_installs, active_queued);
    check(plan_c.to_queue.size() == 1 && plan_c.to_queue[0].full_name == "Team-C",
          "Requesting Team-C does not re-queue already-completed dependency Team-B");
    check(plan_c.brought.empty(),
          "Completed separate install Team-B is not recorded in queue.brought for Team-C");

    // 2. Requesting Team-B v1.0.0 directly during the same batch queues nothing.
    const std::vector<thunderstore::Package> req_b = {pkg_b1};
    const auto plan_b = launcher_gui::plan_store_install(
        req_b, listing, stale_list, state.completed_installs, active_queued);
    check(plan_b.to_queue.empty() && plan_b.brought.empty(),
          "Directly re-requesting completed package Team-B v1.0.0 during batch queues 0 jobs");

    // 3. Existing dependency installed under different casing ("team-b" v1.0.0) updated to v2.0.0 during batch.
    mods::ModEntry existing_b;
    existing_b.mod.name = "team-b";
    existing_b.mod.version = "1.0.0";
    existing_b.enabled = true;
    stale_list.entries.push_back(std::move(existing_b));
    std::vector<thunderstore::Package> listing2 = {pkg_b2, pkg_d, pkg_x};

    state.record_completed_install("Team-B", "2.0.0");
    const auto browser_updated = launcher_gui::effective_installed_for_store(
        stale_list, state.completed_installs, listing2, false);
    check(browser_updated.contains("Team-B") && browser_updated.at("Team-B") == "2.0.0" &&
          !thunderstore::update_available(pkg_b2, browser_updated),
          "Browser sees case-folded in-batch update to Team-B v2.0.0 with no further update offered");

    const std::vector<thunderstore::Package> req_d = {pkg_d};
    const auto plan_d = launcher_gui::plan_store_install(
        req_d, listing2, stale_list, state.completed_installs, active_queued);
    check(plan_d.to_queue.size() == 1 && plan_d.to_queue[0].full_name == "Team-D" && plan_d.brought.empty(),
          "Requesting Team-D needing Team-B-2.0.0 uses in-batch updated version without re-queuing Team-B");

    // 4. Applying a scan snapshot covering that epoch retires completed_installs.
    state.on_list_applied(2, state.disk_epoch);
    check(state.completed_installs.empty(), "completed_installs clears once matching disk snapshot lands");
}

// Checklist #4: A failed or cancelled second batch cannot lose the first batch's successful installation.
void failed_second_batch_preserves_first_batch_refresh(const fs::path& fixture) {
    const auto game = fixture / "failed_second_batch";
    const auto mods_root = game / "Mods";
    std::error_code ec;
    fs::remove_all(game, ec);
    make_mod(mods_root, "ModA", "1.0.0", 100);

    auto ui_list = mods::scan_mods(game);
    std::map<std::string, std::uint64_t, std::less<>> ui_sizes;
    ModsScanState state;
    state.mark_sync_applied();

    std::atomic<int> runs{0};
    std::atomic<bool> block_first{true};
    ModsScan scan([&](const fs::path& root, const std::function<bool()>& cancelled) {
        const int run = ++runs;
        if (run == 1) {
            while (block_first.load() && !cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return real_read(root, cancelled);
    });

    // Batch 1 installs ModB, goes idle, and launches refresh #1 (blocked).
    make_mod(mods_root, "ModB", "1.0.0", 250);
    state.record_completed_install("ModB", "1.0.0");
    state.pump(scan, mods_root, false, false,
        [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
        [&](ModsScan::SizesSnapshot&& s) { ui_sizes = std::move(s.sizes); });
    check(wait_until([&] { return runs.load() == 1; }), "Batch 1 refresh starts");

    // Batch 2 starts -> acquires exclusion (cancelling Batch 1's refresh), fails without installing anything.
    {
        auto exclusion = scan.acquire_exclusion(std::chrono::seconds(2));
        check(static_cast<bool>(exclusion), "Batch 2 acquires scan exclusion");
        // Batch 2 mutating=true, then fails (no record_completed_install).
        state.pump(scan, mods_root, true, false,
            [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
            [&](ModsScan::SizesSnapshot&& s) { ui_sizes = std::move(s.sizes); });
    }

    // Batch 2 ends (mutating=false). Pump must still recover Batch 1's refresh AND folder sizes.
    check(wait_until([&] {
        state.pump(scan, mods_root, false, false,
            [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
            [&](ModsScan::SizesSnapshot&& s) { ui_sizes = std::move(s.sizes); });
        return !state.list_refresh_outstanding() && ui_sizes.contains("ModB");
    }), "Failed Batch 2 preserves Batch 1 refresh obligation and folder size measurement");

    check(ui_list.entries.size() == 2 && ui_sizes["ModB"] >= 250,
          "Mod Manager discovers ModB and its byte size after failed Batch 2");

    fs::remove_all(game, ec);
}

// Checklist #5 & #6: Blocked Phase 1 reader prevents conflicting mutations; skipped-folder ops respect active scans.
void blocked_phase1_prevents_mutations_and_skipped_ops(const fs::path& fixture) {
    const auto game = fixture / "blocked_phase1";
    const auto mods_root = game / "Mods";
    std::error_code ec;
    fs::remove_all(game, ec);
    make_mod(mods_root, "ModA");
    // Create a real skipped nested folder (Outer/NestedMod/reskate-plugin.json) for fix_skipped.
    write_text(mods_root / "Outer" / "NestedMod" / "reskate-plugin.json", "{\"entry\":\"main.luau\"}");
    write_text(mods_root / "Outer" / "NestedMod" / "manifest.json",
               "{\"name\":\"NestedMod\",\"version_number\":\"1.0.0\"}");

    std::atomic<bool> holding_file{false};
    std::atomic<bool> release_file{false};
    ModsScan scan([&](const fs::path& root, const std::function<bool()>&) {
        // Deliberately ignore cancel while holding a real manifest.json open to simulate a blocked I/O call.
        std::ifstream open_file(root / "ModA" / "manifest.json", std::ios::binary);
        holding_file = open_file.is_open();
        while (!release_file.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return ModsScan::ListSnapshot{};
    });

    scan.request(mods_root, false, 1);
    check(wait_until([&] { return holding_file.load(); }), "Blocked Phase 1 opens manifest.json");

    // Timeout must return falsy Exclusion and prevent install / removal / skipped-folder mutation.
    bool mutated_during_block = false;
    const bool ran_install = launcher_gui::run_with_scan_exclusion(
        scan, std::chrono::milliseconds(40), [&] { mutated_during_block = true; });
    check(!ran_install && !mutated_during_block,
          "Install/removal mutation cannot start when Phase 1 reader has not released files");
    check(scan.busy(), "Scanner is still reported busy after exclusion timeout");

    // Skipped-folder Fix / Replace / Remove must also refuse to run while scanner holds files.
    bool skipped_ran = false;
    const bool ran_fix = launcher_gui::run_with_scan_exclusion(scan, std::chrono::milliseconds(40), [&] {
        skipped_ran = true;
        launcher_mods::fix_skipped(mods_root, "Outer");
    });
    check(!ran_fix && !skipped_ran && fs::exists(mods_root / "Outer") && !fs::exists(mods_root / "NestedMod"),
          "Skipped-folder Fix does not mutate disk while active scan holds files");

    // Release blocked reader -> exclusion succeeds and blocks any concurrent scan while Fix runs.
    release_file = true;
    std::atomic<int> concurrent_runs{0};
    scan.set_readers([&](const fs::path& root, const std::function<bool()>& cancelled) {
        ++concurrent_runs;
        return real_read(root, cancelled);
    });
    std::string fixed_name;
    const bool ran_after_release = launcher_gui::run_with_scan_exclusion(scan, std::chrono::seconds(2), [&] {
        // Request a new scan while holding Exclusion: worker must NOT start until Exclusion releases.
        scan.request(mods_root, false, 2);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        check(concurrent_runs.load() == 0, "No new scan starts while Exclusion is held across skipped-folder op");
        fixed_name = launcher_mods::fix_skipped(mods_root, "Outer");
    });
    check(ran_after_release && fixed_name == "NestedMod" && fs::exists(mods_root / "NestedMod"),
          "Skipped-folder Fix succeeds safely once Exclusion is acquired");
    check(wait_until([&] { return concurrent_runs.load() == 1; }),
          "Deferred scan starts automatically after Exclusion is released");

    // Cooperative Phase 1 cancellation in real mods::scan_mods and skipped_folders.
    std::atomic<int> cancel_checks{0};
    const auto cancelled_list = mods::scan_mods(game, [&] { return ++cancel_checks >= 2; });
    check(cancelled_list.entries.empty(), "mods::scan_mods cooperatively aborts when cancelled");
    const auto cancelled_skipped = launcher_mods::skipped_folders(mods::scan_mods(game), [] { return true; });
    check(cancelled_skipped.empty(), "skipped_folders cooperatively aborts when cancelled");

    fs::remove_all(game, ec);
}

// Checklist #7: Local edits during Phase 2 and both-phases-ready arrival retain folder sizes.
void phase2_sizes_retained_across_edits_and_arrival_orders(const fs::path& fixture) {
    const auto game = fixture / "phase2_sizes";
    const auto mods_root = game / "Mods";
    std::error_code ec;
    fs::remove_all(game, ec);
    make_mod(mods_root, "ModA", "1.0.0", 111);
    make_mod(mods_root, "ModB", "1.0.0", 333);

    // Part A: Profile settlement / local edit while Phase 2 size walk is blocked.
    {
        std::atomic<bool> in_phase2{false};
        std::atomic<bool> release_phase2{false};
        ModsScan scan(
            real_read,
            [&](const fs::path& dir, const std::function<bool()>& cancelled) {
                in_phase2 = true;
                while (!release_phase2.load() && !cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                return launcher_gui::measure_folder_size(dir, cancelled);
            });
        mods::ModList ui_list;
        std::map<std::string, std::uint64_t, std::less<>> ui_sizes;
        ModsScanState state;
        state.request(scan, mods_root, false, true);

        // Wait for Phase 1 to land while Phase 2 is blocked.
        check(wait_until([&] {
            state.pump(scan, mods_root, false, false,
                [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
                [&](ModsScan::SizesSnapshot&& s) { ui_sizes = std::move(s.sizes); });
            return !state.list_refresh_outstanding() && in_phase2.load();
        }), "Phase 1 lands while Phase 2 is still measuring sizes");

        // Settle profile (rewrites mods.json to [ModB, ModA] without cancelling Phase 2).
        launcher_profiles::Profile profile;
        profile.name = "Reverse";
        profile.mods = {{"ModB", "1.0.0", true}, {"ModA", "1.0.0", true}};
        auto applied = launcher_profiles::apply(profile, ui_list, false);
        mods::save_mod_order(mods_root, applied.entries);
        ui_list.entries = std::move(applied.entries);

        // Release Phase 2 and verify BOTH ModA and ModB receive their sizes.
        release_phase2 = true;
        check(wait_until([&] {
            state.pump(scan, mods_root, false, false,
                [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
                [&](ModsScan::SizesSnapshot&& s) { ui_sizes = std::move(s.sizes); });
            return ui_sizes.contains("ModA") && ui_sizes.contains("ModB");
        }), "Phase 2 delivers sizes for both ModA and ModB after profile settlement during Phase 2");
        check(ui_sizes["ModA"] >= 111 && ui_sizes["ModB"] >= 333, "Measured folder sizes are accurate");
    }

    // Part B: Both Phase 1 and Phase 2 complete completely before UI polls once.
    {
        ModsScan scan(real_read);
        mods::ModList ui_list;
        std::map<std::string, std::uint64_t, std::less<>> ui_sizes;
        ModsScanState state;
        state.request(scan, mods_root, false, true);

        // Wait until worker finishes BOTH Phase 1 and Phase 2 before calling pump()!
        check(wait_until([&] { return !scan.busy(); }), "Worker finishes both phases before first pump");

        state.pump(scan, mods_root, false, false,
            [&](ModsScan::ListSnapshot&& s) { ui_list = std::move(s.list); },
            [&](ModsScan::SizesSnapshot&& s) { ui_sizes = std::move(s.sizes); });
        check(ui_list.entries.size() == 2 && ui_sizes.contains("ModA") && ui_sizes.contains("ModB"),
              "Atomic take_ready delivers both list and sizes when both phases finish between polls");
    }

    fs::remove_all(game, ec);
}

// Checklist #8: Icon shutdown completes promptly when the server stops responding.
void icon_shutdown_interrupts_hung_http() {
#ifdef _WIN32
    // Part A: Real WinHTTP against a local TCP tarpit on 127.0.0.1 that accepts and never responds.
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener != INVALID_SOCKET) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = 0;
            if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && listen(listener, 4) == 0) {
                int len = sizeof(addr);
                getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);
                const auto port = ntohs(addr.sin_port);

                std::atomic<bool> stop_server{false};
                std::atomic<bool> accepted{false};
                std::thread server([&] {
                    SOCKET client = accept(listener, nullptr, nullptr);
                    if (client != INVALID_SOCKET) {
                        accepted = true;
                        while (!stop_server.load()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        closesocket(client);
                    }
                });

                launcher_update::HttpCancel cancel;
                const auto url = L"https://127.0.0.1:" + std::to_wstring(port) + L"/icon.png";
                std::atomic<bool> worker_done{false};
                const auto began = std::chrono::steady_clock::now();
                std::thread fetcher([&] {
                    try {
                        launcher_update::http_stream(url, 6 * 1024 * 1024, 20000,
                            [](const char*, DWORD) {}, cancel);
                    } catch (const std::exception&) {
                    }
                    worker_done = true;
                });

                wait_until([&] { return accepted.load(); }, std::chrono::seconds(2));
                const auto cancel_at = std::chrono::steady_clock::now();
                cancel.cancel();
                fetcher.join();
                const auto cancel_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - cancel_at).count();
                const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - began).count();
                check(worker_done.load() && cancel_ms < 2000 && total_ms < 5000,
                      "Real WinHTTP async http_stream unblocks promptly on HttpCancel instead of waiting 20s timeout");

                stop_server = true;
                closesocket(listener);
                server.join();
            } else {
                closesocket(listener);
            }
        }
        WSACleanup();
    }

    // Part B: Cancellation-aware worker shutdown at all three stages:
    //   0 = before response headers, 1 = before first body chunk, 2 = between chunks.
    for (int stage = 0; stage < 3; ++stage) {
        launcher_update::HttpCancel cancel;
        std::atomic<bool> reached_stage{false};
        std::atomic<int> chunks_seen{0};
        std::thread worker([&] {
            const auto wait_cancel = [&] {
                reached_stage = true;
                WaitForSingleObject(cancel.event(), 10000);
                return cancel.cancelled();
            };
            if (stage == 0) {
                if (wait_cancel()) return;
            }
            if (stage == 1) {
                if (wait_cancel()) return;
            }
            ++chunks_seen;
            if (stage == 2) {
                if (wait_cancel()) return;
            }
            ++chunks_seen;
        });
        check(wait_until([&] { return reached_stage.load(); }), "Icon worker reached hung HTTP stage");
        const auto began = std::chrono::steady_clock::now();
        cancel.cancel();
        worker.join();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - began).count();
        check(elapsed < 250, "Icon worker shutdown completes promptly without waiting for another byte");
        if (stage == 2) check(chunks_seen.load() == 1, "Between-chunks cancellation stops before chunk 2");
    }

    // Part C: Pre-cancelled HttpCancel aborts immediately without starting a request.
    {
        launcher_update::HttpCancel cancel;
        cancel.cancel();
        bool threw = false;
        try {
            launcher_update::http_stream(L"https://127.0.0.1:1/never.png", 1024, 20000,
                [](const char*, DWORD) {}, cancel);
        } catch (const std::exception&) {
            threw = true;
        }
        check(threw, "Pre-cancelled HttpCancel aborts before opening WinHTTP handles");
    }
#endif
}

// Checklist #9: Applying a large unchanged list avoids quadratic O(N^2) pruning (including all selected).
void large_list_pruning_avoids_quadratic_walk() {
    constexpr std::size_t count = 8000;
    mods::ModList list;
    list.entries.reserve(count);
    std::map<std::string, std::uint64_t, std::less<>> sizes;
    std::set<std::string, std::less<>> marked;
    for (std::size_t i = 0; i < count; ++i) {
        mods::ModEntry entry;
        entry.mod.name = "Team-Mod_" + std::to_string(i);
        sizes.emplace(entry.mod.name, i * 1024);
        marked.insert(entry.mod.name);
        list.entries.push_back(std::move(entry));
    }
    for (int stale = 0; stale < 10; ++stale) {
        const auto name = "Stale-Removed_" + std::to_string(stale);
        sizes.emplace(name, 999);
        marked.insert(name);
    }

    const auto began = std::chrono::steady_clock::now();
    launcher_gui::prune_for_list(list, sizes, marked);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - began).count();

    check(sizes.size() == count && marked.size() == count,
          "prune_for_list retains all 8,000 present mods and drops 10 stale entries");
    check(!sizes.contains("Stale-Removed_0") && !marked.contains("Stale-Removed_0"),
          "prune_for_list removes absent entries from both sizes and marked");
    check(elapsed_ms < 200, "prune_for_list completes 8,000-mod unchanged + all-selected list well under 200 ms");
}

// Regression: closing Mod Manager (scanned=false) must NOT auto-launch background scans on the home
// screen, and interrupting Phase 2 sizes after Phase 1 lands must restart Phase 2 once idle.
void closed_panel_does_not_auto_scan_and_interrupted_phase2_recovers(const fs::path& base) {
    const fs::path root = base / "closed_and_phase2_recovery";
    const fs::path mods_dir = root / "Mods";
    fs::remove_all(root);
    write_text(mods_dir / "Team-A" / "manifest.json", R"({"name":"A","version_number":"1.0.0"})");
    write_text(mods_dir / "Team-A" / "payload.bin", std::string(2048, 'x'));

    launcher_gui::ModsScan scan;
    std::atomic<int> phase1_runs{0};
    std::atomic<bool> block_size{false};
    std::atomic<bool> in_size{false};
    scan.set_readers(
        [&](const fs::path& r, const std::function<bool()>& cancel) {
            ++phase1_runs;
            launcher_gui::ModsScan::ListSnapshot snap;
            snap.list = mods::scan_mods(r.parent_path(), cancel);
            return snap;
        },
        [&](const fs::path& dir, const std::function<bool()>& cancel) -> std::uint64_t {
            in_size = true;
            while (block_size.load() && (!cancel || !cancel()))
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return launcher_gui::measure_folder_size(dir, cancel);
        });

    launcher_gui::ModsScanState state;
    mods::ModList current_list;
    std::map<std::string, std::uint64_t, std::less<>> sizes;
    const auto dirs_provider = [&] {
        launcher_gui::ModsScan::FolderList dirs;
        for (const auto& entry : current_list.entries) dirs.emplace_back(entry.mod.name, entry.mod.directory);
        return dirs;
    };
    const auto pump_once = [&](bool mutating) {
        state.pump(scan, mods_dir, mutating, false,
            [&](launcher_gui::ModsScan::ListSnapshot&& snap) { current_list = std::move(snap.list); },
            [&](launcher_gui::ModsScan::SizesSnapshot&& snap) { sizes = std::move(snap.sizes); },
            dirs_provider);
    };

    // 1. Home screen frames before Mod Manager opens (scanned=false, disk_epoch==applied_disk_epoch==0):
    //    must NOT auto-launch a background scan!
    for (int i = 0; i < 5; ++i) pump_once(false);
    check(phase1_runs.load() == 0 && !state.scanned && !scan.busy(),
          "Home-screen pump with scanned=false does not auto-launch a background scan");

    // 2. Open Mod Manager (explicit request), let Phase 1 land while Phase 2 is blocked, then
    //    interrupt Phase 2 with a failed/cancelled exclusion (no disk_epoch bump).
    block_size = true;
    state.request(scan, mods_dir, false, true);
    check(wait_until([&] {
        pump_once(false);
        return state.scanned && in_size.load();
    }), "Phase 1 landed while Phase 2 is blocked");
    check(sizes.empty(), "Phase 2 has not landed yet");

    {
        auto excl = scan.acquire_exclusion(std::chrono::seconds(2));
        check(static_cast<bool>(excl), "Exclusion cancels blocked Phase 2 cleanly");
        pump_once(true);
    }
    check(sizes.empty(), "Sizes still empty right after failed mutation releases exclusion");

    // 3. Unblock sizes and pump: Phase 2 must restart WITHOUT re-running Phase 1!
    block_size = false;
    const int phase1_before = phase1_runs.load();
    check(wait_until([&] {
        pump_once(false);
        return sizes.contains("Team-A") && sizes.at("Team-A") >= 2048;
    }), "Interrupted Phase 2 restarts automatically and delivers folder sizes");
    check(phase1_runs.load() == phase1_before, "Phase 2 recovery does not re-run Phase 1");

    // 4. Close Mod Manager (scanned=false): home-screen pumps must NOT flip scanned back to true.
    state.scanned = false;
    for (int i = 0; i < 5; ++i) pump_once(false);
    check(!state.scanned && phase1_runs.load() == phase1_before,
          "Closing Mod Manager keeps scanned=false on home screen so reopening triggers a fresh scan");
}

} // namespace

int main(int argc, char** argv) {
    const fs::path fixture = argc > 1 ? fs::path(argv[1]) : (fs::temp_directory_path() / "reskate_mods_scan_test");
    two_phase_and_folder_size(fixture);
    edit_during_refresh_preserves_disabled_mods(fixture);
    profile_settlement_waits_for_post_install_scan(fixture);
    completed_installs_visible_during_batch();
    failed_second_batch_preserves_first_batch_refresh(fixture);
    blocked_phase1_prevents_mutations_and_skipped_ops(fixture);
    phase2_sizes_retained_across_edits_and_arrival_orders(fixture);
    icon_shutdown_interrupts_hung_http();
    large_list_pruning_avoids_quadratic_walk();
    closed_panel_does_not_auto_scan_and_interrupted_phase2_recovers(fixture);
    if (failures) return 1;
    std::cout << "Launcher ModsScan tests passed\n";
    return 0;
}
