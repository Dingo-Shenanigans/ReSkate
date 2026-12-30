#include "Engine/Core/Platform/game_instance.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Extension/Splitscreen/splitscreen_model.h"
#include <Windows.h>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace dingosdk::splitscreen;
namespace paths = dingosdk::splitscreen_paths;
namespace gi = dingosdk::game_instance;

void expect(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void test_paths_and_env() {
    expect(!paths::parse_guest_slot(L"Skate.exe").has_value(), "host cmdline has no guest slot");
    expect(!paths::parse_guest_slot(L"\"C:\\Games\\-splitscreen-guest\\Skate.exe\"").has_value(),
           "install path containing -splitscreen-guest must not classify host as guest");
    expect(!paths::parse_guest_slot(L"\"C:\\Games\\Skate.exe\" -splitscreen-guest-extra -slot 2").has_value(),
           "flag prefix match must be rejected");
    expect(paths::parse_guest_slot(L"\"C:\\Games\\Skate.exe\" -splitscreen-guest -slot 2") == 2,
           "parse guest slot 2");
    expect(paths::parse_guest_slot(L"Skate.exe -splitscreen-guest -slot 99") == 3,
           "clamp guest slot to max 3");
    expect(paths::parse_guest_slot(L"Skate.exe -splitscreen-guest -slot 2abc") == 1,
           "malformed slot falls back to min slot");
    expect(paths::guest_game_root(L"C:\\Data", 2) ==
               std::filesystem::path(L"C:\\Data\\Splitscreen\\GuestProfile_2\\Game"),
           "guest game root");

    expect(paths::parse_guest_env_flag(L"1"), "exact '1' env flag accepted");
    expect(!paths::parse_guest_env_flag(L"10"), "'10' env flag rejected");
    expect(!paths::parse_guest_env_flag(L"1false"), "'1false' env flag rejected");
    expect(!paths::parse_guest_env_flag(L"0"), "'0' env flag rejected");
    expect(!paths::parse_guest_env_flag(L""), "empty env flag rejected");
}

void test_game_instance_leases_and_guards() {
    const auto dir = std::filesystem::path(L"C:\\ReSkateTest\\Instance_") / std::to_wstring(GetCurrentProcessId());
    expect(!gi::host_running(dir) && !gi::running(dir) && !gi::mods_ready(dir), "initial state clean");

    {
        auto host = gi::claim_lease(dir);
        expect(static_cast<bool>(host), "host lease acquired");
        expect(gi::host_running(dir) && gi::running(dir), "host reported running");
        expect(!gi::claim_lease(dir), "duplicate host lease rejected");

        auto ready = gi::mark_mods_ready_lease(dir);
        expect(static_cast<bool>(ready) && gi::mods_ready(dir), "mods ready lease published");
    }
    expect(!gi::host_running(dir) && !gi::running(dir) && !gi::mods_ready(dir), "host and mods ready released");

    {
        auto g1 = gi::claim_guest_lease(dir, 1);
        expect(static_cast<bool>(g1), "guest slot 1 acquired");
        expect(!gi::host_running(dir) && gi::guest_running(dir, 1) && gi::running(dir),
               "running() stays true when only guest is alive");
        expect(!gi::claim_guest_lease(dir, 1), "duplicate guest slot 1 rejected");
        expect(!gi::claim_lease(dir), "new host blocked while guest is alive");

        auto g2 = gi::claim_guest_lease(dir, 2);
        expect(static_cast<bool>(g2) && gi::guest_running(dir, 2), "guest slot 2 acquired concurrently");
        expect(!gi::claim_guest_lease(dir, 0) && !gi::claim_guest_lease(dir, 4), "out-of-range slots rejected");
    }
    expect(!gi::running(dir), "all guest leases released");

    {
        gi::MergeGuard first(dir, 0);
        expect(static_cast<bool>(first), "first merge guard acquired");
        bool second_acquired = true;
        std::thread worker([&] {
            gi::MergeGuard second(dir, 0);
            second_acquired = static_cast<bool>(second);
        });
        worker.join();
        expect(!second_acquired, "second merge guard blocked across threads while held");
    }
    {
        gi::MergeGuard after(dir, 0);
        expect(static_cast<bool>(after), "merge guard acquired after release");
    }
}

void test_guest_menu_lockdown() {
    expect(!is_tab_allowed_for_guest("", false), "empty tab label fails closed");
    expect(is_tab_allowed_for_guest("MAP") && is_tab_allowed_for_guest("ID_MENU_MAP") &&
               is_tab_allowed_for_guest("SKATER") && is_tab_allowed_for_guest("ID_MENU_MYSTUFF") &&
               is_tab_allowed_for_guest("Customize"),
           "guest tab filter allows map and customization");
    expect(!is_tab_allowed_for_guest("STORE") && !is_tab_allowed_for_guest("ID_MENU_STORE") &&
               !is_tab_allowed_for_guest("SOCIAL") && !is_tab_allowed_for_guest("ID_MENU_SOCIAL") &&
               !is_tab_allowed_for_guest("HUB") && !is_tab_allowed_for_guest("ID_MENU_HUB") &&
               !is_tab_allowed_for_guest("Multiplayer") && !is_tab_allowed_for_guest("Mod Options") &&
               !is_tab_allowed_for_guest("Mod Manager") && !is_tab_allowed_for_guest("Splitscreen") &&
               !is_tab_allowed_for_guest("SkatePass"),
           "guest tab filter blocks store, social, hub, and host tabs");
    expect(is_tab_allowed_for_guest("Custom Hub", true), "guest tab filter allows plugin tabs");

    const std::vector<std::string> empty_infos(5);
    expect(find_stock_customization_tab_index(
               {"Map", "ID_MENU_HUB", "", "ID_MENU_STORE", "ID_MENU_SOCIAL"}, empty_infos) == 2u,
           "stock 5-tab customization index detected at 2");
    expect(!find_stock_customization_tab_index(
                {"Map", "Other", "", "ID_MENU_STORE", "ID_MENU_SOCIAL"}, empty_infos).has_value(),
           "missing Hub anchor rejects stock customization detection");
    expect(!find_stock_customization_tab_index(
                {"", "ID_MENU_HUB", "", "ID_MENU_STORE", "ID_MENU_SOCIAL"}, empty_infos).has_value(),
           "multiple empty labels reject stock customization detection");

    const std::vector<std::vector<std::string>> english_side_menu{
        {"Skatepedia"}, {"Settings"}, {"Quit"},
    };
    expect(is_side_menu_list(english_side_menu), "English side menu recognized");

    const std::vector<std::vector<std::string>> localized_side_menu{
        {"ID_MENU_SKATEPEDIA"}, {"ID_SETTINGS_MAIN", "Parametres"}, {"ID_MENU_QUIT", "Quitter"},
    };
    expect(is_side_menu_list(localized_side_menu), "Localized side menu recognized via ID keys");

    const std::vector<std::vector<std::string>> settings_subpage{
        {"ID_SETTINGS_GRAPHICS"}, {"ID_SETTINGS_AUDIO"},
    };
    expect(!is_side_menu_list(settings_subpage), "Settings subpage without anchor is not misidentified");

    expect(!is_guest_side_menu_row_blocked({"Skatepedia"}), "Skatepedia allowed");
    expect(!is_guest_side_menu_row_blocked({"Drop Out"}), "Drop Out allowed");
    expect(!is_guest_side_menu_row_blocked({"ID_DROP_OUT", "Abandonner"}), "localized Drop Out allowed");
    expect(!is_guest_side_menu_row_blocked({"Quit"}), "Quit allowed");
    expect(is_guest_side_menu_row_blocked({"Settings"}), "English Settings blocked");
    expect(is_guest_side_menu_row_blocked({"Parametres"}), "French Settings blocked via allowlist");
    expect(is_guest_side_menu_row_blocked({"Einstellungen"}), "German Settings blocked via allowlist");
}

void test_cursor_and_pointer() {
    expect(guest_blocks_cursor_mutation(true) && !guest_blocks_cursor_mutation(false),
           "guest cursor mutation guard");
    expect(pointer_moved_in_viewport(10, 10, 100, 100, 1, 0), "in-viewport move accepted");
    expect(!pointer_moved_in_viewport(-1, 10, 100, 100, 1, 0), "out-of-viewport move ignored");
}

} // namespace

int main() {
    try {
        test_paths_and_env();
        test_game_instance_leases_and_guards();
        test_guest_menu_lockdown();
        test_cursor_and_pointer();
        std::cout << "All splitscreen unit tests passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
