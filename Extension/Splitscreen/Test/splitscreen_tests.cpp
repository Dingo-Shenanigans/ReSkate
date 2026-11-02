#include "Extension/Splitscreen/splitscreen_model.h"
#include "Engine/Core/Log/types.h"
#include "Launcher/game_settings.h"
#include <cstdlib>
#include <iostream>

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::cerr << "Test failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; \
        std::abort(); \
    } \
} while(0)

using namespace dingosdk::splitscreen;

static void test_horizontal_split() {
    auto viewports = compute_viewports_2p(1920, 1080, Layout::horizontal, false);
    CHECK(viewports[0].x == 0);
    CHECK(viewports[0].y == 0);
    CHECK(viewports[0].width == 1920);
    CHECK(viewports[0].height == 540);

    CHECK(viewports[1].x == 0);
    CHECK(viewports[1].y == 540);
    CHECK(viewports[1].width == 1920);
    CHECK(viewports[1].height == 540);
}

static void test_horizontal_split_preserve_16_9() {
    // 1920x1080: 16:9 boxes are 960x540 centered horizontally
    auto viewports_1080 = compute_viewports_2p(1920, 1080, Layout::horizontal, true);
    CHECK(viewports_1080[0].x == 480);
    CHECK(viewports_1080[0].y == 0);
    CHECK(viewports_1080[0].width == 960);
    CHECK(viewports_1080[0].height == 540);

    CHECK(viewports_1080[1].x == 480);
    CHECK(viewports_1080[1].y == 540);
    CHECK(viewports_1080[1].width == 960);
    CHECK(viewports_1080[1].height == 540);

    // 2560x1440: 16:9 boxes are 1280x720 centered horizontally
    auto viewports_1440 = compute_viewports_2p(2560, 1440, Layout::horizontal, true);
    CHECK(viewports_1440[0].x == 640);
    CHECK(viewports_1440[0].y == 0);
    CHECK(viewports_1440[0].width == 1280);
    CHECK(viewports_1440[0].height == 720);

    CHECK(viewports_1440[1].x == 640);
    CHECK(viewports_1440[1].y == 720);
    CHECK(viewports_1440[1].width == 1280);
    CHECK(viewports_1440[1].height == 720);
}

static void test_vertical_split() {
    auto viewports = compute_viewports_2p(1920, 1080, Layout::vertical, false);
    CHECK(viewports[0].x == 0);
    CHECK(viewports[0].y == 0);
    CHECK(viewports[0].width == 960);
    CHECK(viewports[0].height == 1080);

    CHECK(viewports[1].x == 960);
    CHECK(viewports[1].y == 0);
    CHECK(viewports[1].width == 960);
    CHECK(viewports[1].height == 1080);
}

static void test_vertical_split_preserve_16_9() {
    // 2560x1440: 16:9 boxes are 1280x720 centered vertically
    auto viewports_1440 = compute_viewports_2p(2560, 1440, Layout::vertical, true);
    CHECK(viewports_1440[0].x == 0);
    CHECK(viewports_1440[0].y == 360);
    CHECK(viewports_1440[0].width == 1280);
    CHECK(viewports_1440[0].height == 720);

    CHECK(viewports_1440[1].x == 1280);
    CHECK(viewports_1440[1].y == 360);
    CHECK(viewports_1440[1].width == 1280);
    CHECK(viewports_1440[1].height == 720);
}

static void test_odd_dimensions() {
    auto viewports = compute_viewports_2p(1921, 1081, Layout::horizontal, false);
    CHECK(viewports[0].height == 540);
    CHECK(viewports[1].height == 541);
    CHECK(viewports[0].height + viewports[1].height == 1081);

    auto v_ports = compute_viewports_2p(1921, 1081, Layout::vertical, false);
    CHECK(v_ports[0].width == 960);
    CHECK(v_ports[1].width == 961);
    CHECK(v_ports[0].width + v_ports[1].width == 1921);
}

static void test_layout_parsing() {
    CHECK(parse_layout("vertical") == Layout::vertical);
    CHECK(parse_layout("vert") == Layout::vertical);
    CHECK(parse_layout("v") == Layout::vertical);
    CHECK(parse_layout("horizontal") == Layout::horizontal);
    CHECK(parse_layout("horiz") == Layout::horizontal);
    CHECK(parse_layout("multi_monitor") == Layout::multi_monitor);
    CHECK(parse_layout("multi") == Layout::multi_monitor);
    CHECK(parse_layout("dual") == Layout::multi_monitor);
    CHECK(parse_layout("anything_else") == Layout::horizontal);

    CHECK(layout_name(Layout::horizontal) == "horizontal");
    CHECK(layout_name(Layout::vertical) == "vertical");
    CHECK(layout_name(Layout::multi_monitor) == "multi_monitor");
}

static void test_multi_monitor_viewports() {
    std::vector<ViewportRect> two_monitors = {
        {0, 0, 1920, 1080},
        {1920, 0, 2560, 1440}
    };
    auto dual = compute_multi_monitor_viewports(two_monitors);
    CHECK(dual[0].x == 0 && dual[0].width == 1920 && dual[0].height == 1080);
    CHECK(dual[1].x == 1920 && dual[1].width == 2560 && dual[1].height == 1440);

    // Single monitor fallback
    std::vector<ViewportRect> one_monitor = {
        {0, 0, 1920, 1080}
    };
    auto single = compute_multi_monitor_viewports(one_monitor);
    CHECK(single[0].x == 0 && single[0].y == 0 && single[0].width == 1920 && single[0].height == 540);
    CHECK(single[1].x == 0 && single[1].y == 540 && single[1].width == 1920 && single[1].height == 540);
}

static void test_xinput_pad_virtualization() {
    std::uint32_t out_pad = 999;

    // Inactive splitscreen on host: pass through 1:1
    CHECK(remap_pad_slot_logic(false, false, 0, 0, 1, out_pad) && out_pad == 0);
    CHECK(remap_pad_slot_logic(false, false, 1, 0, 1, out_pad) && out_pad == 1);
    CHECK(remap_pad_slot_logic(false, false, 2, 0, 1, out_pad) && out_pad == 2);
    CHECK(remap_pad_slot_logic(false, false, 3, 0, 1, out_pad) && out_pad == 3);

    // Active splitscreen on host: P1 is pad 0, P2 is pad 1
    // Pad 0 query routes to physical pad 0
    CHECK(remap_pad_slot_logic(false, true, 0, 0, 1, out_pad) && out_pad == 0);
    // Non-zero pad queries report disconnected
    CHECK(!remap_pad_slot_logic(false, true, 1, 0, 1, out_pad));
    CHECK(!remap_pad_slot_logic(false, true, 2, 0, 1, out_pad));
    CHECK(!remap_pad_slot_logic(false, true, 3, 0, 1, out_pad));

    // Active splitscreen on host with custom pad mapping (e.g. P1 uses physical pad 2):
    CHECK(remap_pad_slot_logic(false, true, 0, 2, 1, out_pad) && out_pad == 2);

    // Guest instance: Pad 0 query routes to assigned guest pad (e.g. physical pad 1)
    CHECK(remap_pad_slot_logic(true, true, 0, 0, 1, out_pad) && out_pad == 1);
    CHECK(!remap_pad_slot_logic(true, true, 1, 0, 1, out_pad));
    CHECK(!remap_pad_slot_logic(true, true, 2, 0, 1, out_pad));
    CHECK(!remap_pad_slot_logic(true, true, 3, 0, 1, out_pad));

    // Guest instance with custom pad 3:
    CHECK(remap_pad_slot_logic(true, true, 0, 0, 3, out_pad) && out_pad == 3);
}

static void test_instance_mutex_naming() {
    const std::string stock_mutex = "Global\\{5C009BF0-B353-4fc3-A37D-CC14511238AC}_Instance_Mutex";
    const std::string redirected = stock_mutex + "_Guest_1";
    CHECK(redirected == "Global\\{5C009BF0-B353-4fc3-A37D-CC14511238AC}_Instance_Mutex_Guest_1");
    CHECK(redirected != stock_mutex);
}

static void test_audio_mode_parsing() {
    CHECK(parse_audio_mode("full_both") == AudioMode::full_both);
    CHECK(parse_audio_mode("spatial_pan") == AudioMode::spatial_pan);
    CHECK(parse_audio_mode("spatial") == AudioMode::spatial_pan);
    CHECK(parse_audio_mode("pan") == AudioMode::spatial_pan);
    CHECK(parse_audio_mode("mute_guest") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("mute_p2") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("p1_only") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("anything_else") == AudioMode::full_both);

    CHECK(audio_mode_name(AudioMode::full_both) == "full_both");
    CHECK(audio_mode_name(AudioMode::spatial_pan) == "spatial_pan");
    CHECK(audio_mode_name(AudioMode::mute_guest) == "mute_guest");
}

static void test_two_step_join_prompt() {
    JoinPromptStateMachine sm;
    CHECK(sm.state() == JoinPromptState::idle);
    CHECK(!sm.is_armed());
    CHECK(!sm.is_spawning());

    constexpr std::uint16_t kStart = 0x0010;
    constexpr std::uint16_t kButtonA = 0x1000;

    // 1. Guard blocked: START pressed while guard is false (not singleplayer freeskate)
    CHECK(sm.update_slot(1, true, kStart, 1000, false) == JoinPromptEvent::blocked_by_guard);
    CHECK(sm.state() == JoinPromptState::idle);
    // Release START
    CHECK(sm.update_slot(1, true, 0, 1050, true) == JoinPromptEvent::none);

    // 2. Guard allowed: First START arms confirm window
    CHECK(sm.update_slot(1, true, kStart, 1100, true) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.armed_slot() == 1);
    CHECK(sm.is_armed());

    // 3. Holding START on next tick does not confirm prematurely
    CHECK(sm.update_slot(1, true, kStart, 1116, true) == JoinPromptEvent::none);
    CHECK(sm.state() == JoinPromptState::armed);

    // 4. Release START: remains armed
    CHECK(sm.update_slot(1, true, 0, 1200, true) == JoinPromptEvent::none);
    CHECK(sm.state() == JoinPromptState::armed);

    // 5. Cancel by another button on the armed pad
    CHECK(sm.update_slot(1, true, kButtonA, 1300, true) == JoinPromptEvent::cancelled);
    CHECK(sm.state() == JoinPromptState::idle);
    CHECK(!sm.is_armed());

    // 6. Timeout: arm again and verify 5000ms expiration
    CHECK(sm.update_slot(2, true, kStart, 2000, true) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.armed_slot() == 2);
    CHECK(sm.update_slot(2, true, 0, 2100, true) == JoinPromptEvent::none);

    // Within window: no timeout
    CHECK(sm.check_timeout(6999) == JoinPromptEvent::none);
    CHECK(sm.state() == JoinPromptState::armed);

    // Window expired: timeout
    CHECK(sm.check_timeout(7001) == JoinPromptEvent::timeout);
    CHECK(sm.state() == JoinPromptState::idle);

    // 7. Successful confirmation: arm -> release -> press START again -> confirmed
    CHECK(sm.update_slot(1, true, kStart, 8000, true) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.update_slot(1, true, 0, 8100, true) == JoinPromptEvent::none);
    CHECK(sm.update_slot(1, true, kStart, 8300, true) == JoinPromptEvent::confirmed);
    CHECK(sm.state() == JoinPromptState::spawning);
    CHECK(sm.is_spawning());

    // 8. Controller disconnect cancels armed state
    sm.reset();
    CHECK(sm.state() == JoinPromptState::idle);
    CHECK(sm.update_slot(3, true, kStart, 9000, true) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.update_slot(3, false, 0, 9100, true) == JoinPromptEvent::cancelled);
    CHECK(sm.state() == JoinPromptState::idle);
}

static void test_graphics_presets() {
    const auto presets = default_graphics_presets();
    CHECK(presets.size() == 4);
    CHECK(presets[0] == "Low");
    CHECK(presets[1] == "Medium");
    CHECK(presets[2] == "High");
    CHECK(presets[3] == "Ultra");

    // Standard preset cycling (Decision 56)
    CHECK(next_graphics_preset("Low", presets) == "Medium");
    CHECK(next_graphics_preset("Medium", presets) == "High");
    CHECK(next_graphics_preset("High", presets) == "Ultra");
    CHECK(next_graphics_preset("Ultra", presets) == "Low");
    CHECK(next_graphics_preset("Custom", presets) == "Low");
    CHECK(next_graphics_preset("NonExistent", presets) == "Low");

    // Empty list fallback
    const std::vector<std::string> empty_presets;
    CHECK(next_graphics_preset("Low", empty_presets) == "Low");

    // Custom discovered presets (e.g. from game's tier manager)
    const std::vector<std::string> custom = {"Performance", "Quality", "Ultra Quality"};
    CHECK(next_graphics_preset("Performance", custom) == "Quality");
    CHECK(next_graphics_preset("Quality", custom) == "Ultra Quality");
    CHECK(next_graphics_preset("Ultra Quality", custom) == "Performance");

    // Level conversion & tier options application
    CHECK(preset_to_level("Low") == 0);
    CHECK(preset_to_level("low") == 0);
    CHECK(preset_to_level("Minimum") == 0);
    CHECK(preset_to_level("Medium") == 1);
    CHECK(preset_to_level("High") == 2);
    CHECK(preset_to_level("Ultra") == 3);

    const std::string sample = "Post Process;post_process_ultra|Ambient Occlusion;ambient_occlusion_gtao_full|Texture Quality;texture_quality_ultra|Global Graphics Quality;Custom";
    const std::string low_applied = dingosdk::launcher_game_settings::preset_options(sample, 0);
    CHECK(low_applied.find("Global Graphics Quality;global_graphics_quality_low") != std::string::npos);
    CHECK(low_applied.find("Texture Quality;texture_quality_low") != std::string::npos);
    CHECK(low_applied.find("Post Process;post_process_low") != std::string::npos);
    CHECK(low_applied.find("Ambient Occlusion;ambient_occlusion_off") != std::string::npos);

    const std::string ultra_applied = dingosdk::launcher_game_settings::preset_options(low_applied, 3);
    CHECK(ultra_applied.find("Global Graphics Quality;global_graphics_quality_ultra") != std::string::npos);
    CHECK(ultra_applied.find("Texture Quality;texture_quality_ultra") != std::string::npos);
}

static void test_splitscreen_ipc_state() {
    SplitscreenIPCState ipc{};
    CHECK(ipc.magic == 0x53504C54);
    CHECK(ipc.version == 1);
    CHECK(ipc.sequence == 0);
    CHECK(std::string_view(ipc.graphics_preset) == "Low");
    CHECK(ipc.optimize_graphics == true);
    CHECK(ipc.hdr_enabled == false);
    CHECK(ipc.show_fps == false);

    // Sequence increment on update
    ipc.show_fps = true;
    ++ipc.sequence;
    CHECK(ipc.sequence == 1);
    CHECK(ipc.show_fps == true);

    ipc.hdr_enabled = true;
    ++ipc.sequence;
    CHECK(ipc.sequence == 2);
    CHECK(ipc.hdr_enabled == true);
}

static void test_is_expected_game_executable() {
    CHECK(is_expected_game_executable(L"Skate.exe"));
    CHECK(is_expected_game_executable(L"skate.exe"));
    CHECK(is_expected_game_executable(L"SKATE.EXE"));
    CHECK(is_expected_game_executable(L"C:\\Games\\Skate\\Skate.exe"));
    CHECK(is_expected_game_executable(L"D:/Games/SteamLibrary/steamapps/common/Skate/skate.exe"));

    // Long path (> 260 chars) ending with Skate.exe
    std::wstring long_path = L"C:\\";
    for (int i = 0; i < 30; ++i) {
        long_path += L"VeryLongDirectoryName\\";
    }
    long_path += L"Skate.exe";
    CHECK(long_path.size() > 300);
    CHECK(is_expected_game_executable(long_path));

    // Non-game executables (launchers, wrappers, debuggers)
    CHECK(!is_expected_game_executable(L""));
    CHECK(!is_expected_game_executable(L"ReSkateLauncher.exe"));
    CHECK(!is_expected_game_executable(L"C:\\Games\\Skate\\ReSkateLauncher.exe"));
    CHECK(!is_expected_game_executable(L"C:\\Games\\Skate\\wrapper.exe"));
    CHECK(!is_expected_game_executable(L"C:\\Games\\Skate\\Skate.dll"));
    CHECK(!is_expected_game_executable(L"NotSkate.exe"));
}

static void test_parse_environment_block() {
    std::wstring key, val;

    // Normal entry
    CHECK(parse_environment_entry(L"NORMAL_VAR=hello_world", key, val));
    CHECK(key == L"NORMAL_VAR");
    CHECK(val == L"hello_world");

    // Per-drive working directory entry (=C:=C:\Games\Skate)
    CHECK(parse_environment_entry(L"=C:=C:\\Games\\Skate", key, val));
    CHECK(key == L"=C:");
    CHECK(val == L"C:\\Games\\Skate");

    // Hidden drive root (=::=::\)
    CHECK(parse_environment_entry(L"=::=::\\", key, val));
    CHECK(key == L"=::");
    CHECK(val == L"::\\");

    // Empty value
    CHECK(parse_environment_entry(L"EMPTY_VAL=", key, val));
    CHECK(key == L"EMPTY_VAL");
    CHECK(val == L"");

    // Empty value on drive variable (=D:=)
    CHECK(parse_environment_entry(L"=D:=", key, val));
    CHECK(key == L"=D:");
    CHECK(val == L"");

    // No equals at all (malformed entry)
    CHECK(!parse_environment_entry(L"NOEQUALS", key, val));

    // Starts with = but no second = (malformed drive entry)
    CHECK(!parse_environment_entry(L"=MALFORMED", key, val));

    // Completely empty entry
    CHECK(!parse_environment_entry(L"", key, val));

    // Per-process exit code entries (must be skipped)
    CHECK(!parse_environment_entry(L"=ExitCode=00000000", key, val));
    CHECK(!parse_environment_entry(L"=exitcode=0", key, val));
    CHECK(!parse_environment_entry(L"=ExitCodeAscii=0", key, val));
    CHECK(!parse_environment_entry(L"=EXITCODEASCII=00", key, val));

    // Double-NUL terminated sample block
    // Entries: PATH=C:\bin, =C:=C:\dir, EMPTY=, NOEQUALS, =ExitCode=0
    std::vector<wchar_t> block;
    auto append_entry = [&](const std::wstring& s) {
        block.insert(block.end(), s.begin(), s.end());
        block.push_back(L'\0');
    };
    append_entry(L"PATH=C:\\bin");
    append_entry(L"=C:=C:\\dir");
    append_entry(L"EMPTY=");
    append_entry(L"NOEQUALS");
    append_entry(L"=ExitCode=0");
    block.push_back(L'\0'); // Double-NUL terminator

    auto env_map = parse_environment_block(block.data());
    CHECK(env_map.size() == 3);
    CHECK(env_map.contains(L"=C:"));
    CHECK(env_map.at(L"=C:") == L"C:\\dir");
    CHECK(env_map.contains(L"PATH"));
    CHECK(env_map.at(L"PATH") == L"C:\\bin");
    CHECK(env_map.contains(L"EMPTY"));
    CHECK(env_map.at(L"EMPTY") == L"");
    CHECK(!env_map.contains(L"NOEQUALS"));
    CHECK(!env_map.contains(L"=ExitCode"));

    // Case-insensitive lookup and override
    CHECK(env_map.contains(L"path"));
    CHECK(env_map.at(L"path") == L"C:\\bin");
    env_map[L"path"] = L"C:\\new_bin";
    CHECK(env_map.size() == 3);
    CHECK(env_map.at(L"PATH") == L"C:\\new_bin");

    // Map iteration order must place '=' keys before letters ('=' < 'A')
    auto it = env_map.begin();
    CHECK(it->first == L"=C:");
    ++it;
    CHECK(it->first == L"EMPTY");
    ++it;
    CHECK(it->first == L"PATH");
}

static void test_splitscreen_profile_container() {
    SplitscreenIPCState ipc{};
    CHECK(!ipc.splitscreen_profile_active);
    ipc.splitscreen_profile_active = true;
    CHECK(ipc.splitscreen_profile_active);

    // Verify launcher_game_settings::load on a standalone container path
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path() / "reskate_test_container";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    // Empty container
    auto loaded_empty = dingosdk::launcher_game_settings::load(temp_dir);
    CHECK(loaded_empty.folders.empty());

    std::filesystem::remove_all(temp_dir, ec);
}

static void test_engine_logging_channel() {
    using namespace dingosdk::logging;
    CHECK(name(Channel::engine) == "Engine");
    CHECK(default_context(Channel::engine) == Context::engine);
    CHECK(name(Context::engine) == "Native(E)");
}

int main() {
    test_horizontal_split();
    test_horizontal_split_preserve_16_9();
    test_vertical_split();
    test_vertical_split_preserve_16_9();
    test_odd_dimensions();
    test_layout_parsing();
    test_multi_monitor_viewports();
    test_xinput_pad_virtualization();
    test_instance_mutex_naming();
    test_audio_mode_parsing();
    test_two_step_join_prompt();
    test_graphics_presets();
    test_splitscreen_ipc_state();
    test_is_expected_game_executable();
    test_parse_environment_block();
    test_splitscreen_profile_container();
    test_engine_logging_channel();
    std::cout << "All splitscreen unit tests passed!\n";
    return 0;
}