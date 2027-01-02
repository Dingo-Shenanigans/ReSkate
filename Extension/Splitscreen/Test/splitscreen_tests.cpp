#include "Engine/Core/Platform/game_instance.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Extension/Splitscreen/splitscreen_model.h"
#include "Extension/Splitscreen/splitscreen_press_latch.h"
#include <Windows.h>
#include <array>
#include <cmath>
#include <cstdint>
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

void test_allowlists() {
    expect(is_valid_graphics_preset("Low") && is_valid_graphics_preset("Medium") &&
           is_valid_graphics_preset("High") && is_valid_graphics_preset("Ultra") &&
           is_valid_graphics_preset("Custom"), "valid presets accepted");
    expect(!is_valid_graphics_preset("Low; -evil") && !is_valid_graphics_preset("low") &&
           !is_valid_graphics_preset(""), "malformed presets rejected");
    expect(canonical_graphics_preset("BadPreset") == "Low", "invalid preset canonicalizes to Low");
    expect(canonical_layout("vert") == "vertical" && canonical_layout("bogus") == "horizontal", "layout canonicalization");
    expect(parse_layout_strict("multi_monitor") == Layout::multi_monitor && !parse_layout_strict("vert"), "strict layout parse");
    expect(canonical_audio_mode("mute") == "mute_guest" && canonical_audio_mode("bad") == "full_both", "audio canonicalization");
    expect(parse_audio_mode_strict("spatial_pan") == AudioMode::spatial_pan && !parse_audio_mode_strict("pan"), "strict audio parse");
}

void test_viewports_and_monitors() {
    const auto v1 = compute_viewports(1, 1920, 1080, Layout::horizontal);
    expect(v1.size() == 1 && v1[0] == ViewportRect{0, 0, 1920, 1080}, "1P fullscreen");
    const auto v2h = compute_viewports(2, 1920, 1080, Layout::horizontal);
    expect(v2h.size() == 2 && v2h[0] == ViewportRect{0, 0, 1920, 540} && v2h[1] == ViewportRect{0, 540, 1920, 540}, "2P horizontal");
    const auto v2v = compute_viewports(2, 1920, 1080, Layout::vertical);
    expect(v2v.size() == 2 && v2v[0] == ViewportRect{0, 0, 960, 1080} && v2v[1] == ViewportRect{960, 0, 960, 1080}, "2P vertical");
    const auto v3 = compute_viewports(3, 1920, 1080, Layout::horizontal);
    expect(v3.size() == 3 && v3[0].width == 1920 && v3[1].width == 960 && v3[2].x == 960, "3P T-split");
    const auto v4 = compute_viewports(4, 1920, 1080, Layout::horizontal);
    expect(v4.size() == 4 && v4[3] == ViewportRect{960, 540, 960, 540}, "4P quadrant");

    const std::vector<ScreenRect> mons{{0, 0, 1920, 1080}, {1920, 0, 3840, 1080}};
    const auto mm = compute_assigned_viewports(mons, {true, true, false, false}, {0, 1, 0, 0}, Layout::multi_monitor);
    expect(mm.size() == 2 && mm[0].monitor_idx == 0 && mm[1].monitor_idx == 1 && mm[1].global_rect.left == 1920, "multi-monitor layout");
    expect(resolve_monitor_index_for_slot(Layout::multi_monitor, 2, {0, 1, 0, 0}, 1) == 1, "resolve monitor for slot");
}

void test_audio_matrix() {
    const auto full = compute_channel_volumes(AudioMode::full_both, 1, {true, true, false, false});
    expect(full == ChannelVolumes{1.0f, 1.0f}, "full_both stereo");
    const auto muted = compute_channel_volumes(AudioMode::mute_guest, 1, {true, true, false, false});
    expect(muted == ChannelVolumes{0.0f, 0.0f}, "mute_guest silences guest");
    const auto p1 = compute_channel_volumes(AudioMode::spatial_pan, 0, {true, true, false, false});
    const auto p2 = compute_channel_volumes(AudioMode::spatial_pan, 1, {true, true, false, false});
    expect(p1 == ChannelVolumes{1.0f, 0.0f} && p2 == ChannelVolumes{0.0f, 1.0f}, "2P spatial pan");
    const auto p2_inv = compute_channel_volumes(AudioMode::spatial_pan, 1, {true, true, false, false}, Layout::horizontal, true);
    expect(p2_inv == ChannelVolumes{1.0f, 0.0f}, "inverted spatial pan");
    float l[2]{1.0f, 0.0f}, r[2]{0.0f, 1.0f};
    downmix_stereo_to_mono(l, r, 2);
    expect(std::fabs(l[0] - 0.5f) < 0.001f && std::fabs(r[1] - 0.5f) < 0.001f, "mono downmix");
}

void test_controllers_and_join_prompt() {
    std::uint32_t out = 0;
    expect(remap_pad_slot_logic(true, true, 0, 0, 2, out) && out == 2, "guest slot 0 -> pad 2");
    expect(!remap_pad_slot_logic(true, true, 1, 0, 2, out), "guest slot 1 disconnected");
    expect(remap_pad_slot_logic(false, false, 1, 0, 2, out) && out == 1, "inactive passthrough");

    std::array<RawGamepadSample, 4> samples{};
    samples[0] = {true, 42, 0x1000, 0, 0, 0, 0, 0, 0};
    samples[1] = samples[0];
    deduplicate_xinput_samples(samples);
    expect(samples[0].connected && !samples[1].connected, "duplicate ghost pad filtered");

    ControllerAssignmentManager mgr;
    std::vector<ControllerTransition> trans;
    mgr.update({true, true, false, false}, {true, true, false, false}, &trans);
    expect(mgr.get_player_pad(0) == 0 && mgr.get_player_pad(1) == 1, "initial 2P pad ownership");
    trans.clear();
    mgr.update({true, true, false, false}, {true, false, false, false}, &trans);
    expect(mgr.get_player_pad(1) == kUnassignedPad && !mgr.is_player_connected(1), "disconnected pad unassigned");
    mgr.update({true, true, false, false}, {true, false, true, false}, &trans);
    expect(mgr.get_player_pad(1) == 2 && mgr.is_player_connected(1), "new pad fills lowest disconnected player");

    JoinPromptStateMachine jp;
    expect(jp.update_slot(1, true, 0x0010, 100, true, 1) == JoinPromptEvent::prompt_arm, "first START arms");
    expect(jp.update_slot(1, true, 0x0010, 200, true, 1) == JoinPromptEvent::none, "held START ignored");
    expect(jp.update_slot(1, true, 0x0000, 300, true, 1) == JoinPromptEvent::none, "release START");
    expect(jp.update_slot(1, true, 0x0010, 400, true, 1) == JoinPromptEvent::confirmed, "second START confirms");
    jp.complete_spawn_dispatch();
    expect(jp.state() == JoinPromptState::idle, "dispatch resets to idle");
    expect(should_poll_start_to_join(true, true, 1, false) && !should_poll_start_to_join(false, true, 1, false), "START poll gating");
}

void test_press_latch_and_cursor() {
    PressLatchSource src;
    PressLatchReader reader;
    expect(reader.apply(0, src, 100) == 0, "prime reader");
    src.sample(0x0010);
    src.sample(0);
    expect(reader.apply(0, src, 120) == 0x0010, "quick tap preserved across frames");
    expect(reader.apply(0, src, 130) == 0, "tap clears after hold_ms");
    expect(guest_blocks_cursor_mutation(true) && !guest_blocks_cursor_mutation(false), "guest cursor mutation guard");
    expect(pointer_moved_in_viewport(10, 10, 100, 100, 1, 0), "in-viewport move accepted");
    expect(!pointer_moved_in_viewport(-1, 10, 100, 100, 1, 0), "out-of-viewport move ignored");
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

void test_paths_guards_and_helpers() {
    expect(!paths::parse_guest_slot(L"Skate.exe").has_value(), "host cmdline has no guest slot");
    expect(!paths::parse_guest_slot(L"\"C:\\Games\\-splitscreen-guest\\Skate.exe\"").has_value(),
           "install path containing -splitscreen-guest must not classify host as guest");
    expect(!paths::parse_guest_slot(L"\"C:\\Games\\Skate.exe\" -splitscreen-guest-extra -slot 2").has_value(),
           "flag prefix match must be rejected");
    expect(paths::parse_guest_slot(L"\"C:\\Games\\Skate.exe\" -splitscreen-guest -slot 2") == 2,
           "parse guest slot 2");
    expect(paths::parse_guest_slot(L"Skate.exe -splitscreen-guest -slot 99") == 3, "clamp guest slot to max 3");
    expect(paths::parse_guest_slot(L"Skate.exe -splitscreen-guest -slot 2abc") == 1,
           "malformed slot falls back to min slot");
    expect(paths::guest_game_root(L"C:\\Data", 2) == std::filesystem::path(L"C:\\Data\\Splitscreen\\GuestProfile_2\\Game"), "guest game root");
    expect(paths::parse_guest_env_flag(L"1"), "exact '1' env flag accepted");
    expect(!paths::parse_guest_env_flag(L"10"), "'10' env flag rejected");
    expect(!paths::parse_guest_env_flag(L"1false"), "'1false' env flag rejected");
    expect(!paths::parse_guest_env_flag(L"0"), "'0' env flag rejected");
    expect(!paths::parse_guest_env_flag(L""), "empty env flag rejected");

    const auto off1 = compute_slot_spawn_offset(0.0f, 1, 2.0f);
    const auto off2 = compute_slot_spawn_offset(0.0f, 2, 2.0f);
    const auto off3 = compute_slot_spawn_offset(0.0f, 3, 2.0f);
    expect(std::fabs(off1.x - 2.0f) < 0.01f && std::fabs(off2.x + 2.0f) < 0.01f && std::fabs(off3.z + 2.0f) < 0.01f, "slot spawn offsets");
    expect(!is_tab_allowed_for_guest("", false), "empty tab label fails closed");
    expect(is_tab_allowed_for_guest("MAP") && is_tab_allowed_for_guest("ID_MENU_MAP") &&
               is_tab_allowed_for_guest("SKATER") && is_tab_allowed_for_guest("ID_MENU_MYSTUFF") &&
               is_tab_allowed_for_guest("ID_MENU_EXTRAS") && is_tab_allowed_for_guest("Customize"),
           "guest tab filter allows map and customization");
    expect(!is_tab_allowed_for_guest("STORE") && !is_tab_allowed_for_guest("ID_MENU_STORE") &&
               !is_tab_allowed_for_guest("SOCIAL") && !is_tab_allowed_for_guest("ID_MENU_SOCIAL") &&
               !is_tab_allowed_for_guest("HUB") && !is_tab_allowed_for_guest("ID_MENU_HUB") &&
               !is_tab_allowed_for_guest("Multiplayer") && !is_tab_allowed_for_guest("Mod Options") &&
               !is_tab_allowed_for_guest("Mod Manager") && !is_tab_allowed_for_guest("Splitscreen") &&
               !is_tab_allowed_for_guest("SkatePass"),
           "guest tab filter blocks store, social, hub, and host tabs");
    expect(is_tab_allowed_for_guest("Custom Hub", true), "guest tab filter allows plugin tabs");
    expect(is_settings_row_allowed_for_guest("Drop Out") && !is_settings_row_allowed_for_guest("Account"), "guest settings filter");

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

    expect(is_expected_game_executable(L"C:\\Games\\Skate\\Skate.exe") && !is_expected_game_executable(L"C:\\evil.exe"), "exe check");
    expect(half_affinity_mask(0xFFull, false) == 0, "no affinity split under 16 threads");
    expect(half_affinity_mask(0xFFFFull, false) == 0x00FFull && half_affinity_mask(0xFFFFull, true) == 0xFF00ull, "16-thread split");
    expect(evaluate_remote_init_result(RemoteWaitStatus::completed, 1).ok, "remote init ok");
    expect(!evaluate_remote_init_result(RemoteWaitStatus::completed, 0).ok, "remote init false fails");
    expect(!evaluate_remote_init_result(RemoteWaitStatus::timed_out, 1).ok, "remote init timeout fails");
    expect(is_virtual_loopback_guest_id(0x0110000100000002ull) && !is_virtual_loopback_guest_id(76561198000000000ull), "virtual loopback id");
    expect(should_teardown_loopback_session_on_dropout(1, 0, false, true, false), "teardown loopback on last dropout");
    expect(is_online_multiplayer_blocking_splitscreen(true, false, false, 0, false), "online session blocks splitscreen");
    expect(!is_online_multiplayer_blocking_splitscreen(true, false, true, 1, false), "own loopback host does not block");
    expect(should_guest_exit_on_level_transition(true, 24u) && !should_guest_exit_on_level_transition(false, 24u), "guest exit on shutdown state");

    const wchar_t raw_env[] = L"=C:=C:\\foo\0=ExitCode=00000000\0FOO=BAR\0\0";
    const auto parsed = parse_environment_block(raw_env);
    expect(parsed.count(L"=C:") == 1 && parsed.count(L"=ExitCode") == 0 && parsed.at(L"FOO") == L"BAR", "env block parsing");
}

} // namespace

int main() {
    try {
        test_allowlists();
        test_viewports_and_monitors();
        test_audio_matrix();
        test_controllers_and_join_prompt();
        test_press_latch_and_cursor();
        test_game_instance_leases_and_guards();
        test_paths_guards_and_helpers();
        std::cout << "All splitscreen unit tests passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
