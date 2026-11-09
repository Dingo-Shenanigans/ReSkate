#include "Extension/Splitscreen/splitscreen_model.h"
#include "Extension/Splitscreen/splitscreen_internal.h"
#include "Engine/Core/Log/types.h"
#include "Launcher/game_settings.h"
#include <Windows.h>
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
    CHECK(parse_audio_mode("separated") == AudioMode::spatial_pan);
    CHECK(parse_audio_mode("mute_guest") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("mute_p2") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("p1_only") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("mute") == AudioMode::mute_guest);
    CHECK(parse_audio_mode("anything_else") == AudioMode::full_both);

    CHECK(audio_mode_name(AudioMode::full_both) == "full_both");
    CHECK(audio_mode_name(AudioMode::spatial_pan) == "spatial_pan");
    CHECK(audio_mode_name(AudioMode::mute_guest) == "mute_guest");
}

static void test_channel_volume_matrices() {
    // 1. Combined Audio Mode (Default Stereo Mix)
    // Both instances output full stereo (1.0, 1.0), regardless of layout or invert flag
    {
        const auto p1_vols = compute_channel_volumes(AudioMode::full_both, false, Layout::horizontal, false);
        const auto p2_vols = compute_channel_volumes(AudioMode::full_both, true, Layout::horizontal, false);
        CHECK(p1_vols.left == 1.0f && p1_vols.right == 1.0f);
        CHECK(p2_vols.left == 1.0f && p2_vols.right == 1.0f);

        const auto p1_inv = compute_channel_volumes(AudioMode::full_both, false, Layout::vertical, true);
        const auto p2_inv = compute_channel_volumes(AudioMode::full_both, true, Layout::vertical, true);
        CHECK(p1_inv.left == 1.0f && p1_inv.right == 1.0f);
        CHECK(p2_inv.left == 1.0f && p2_inv.right == 1.0f);
    }

    // 2. Mute Guest Mode
    // Instance 1 outputs full stereo (1.0, 1.0), Instance 2 is completely muted (0.0, 0.0)
    {
        const auto p1_vols = compute_channel_volumes(AudioMode::mute_guest, false, Layout::horizontal, false);
        const auto p2_vols = compute_channel_volumes(AudioMode::mute_guest, true, Layout::horizontal, false);
        CHECK(p1_vols.left == 1.0f && p1_vols.right == 1.0f);
        CHECK(p2_vols.left == 0.0f && p2_vols.right == 0.0f);
    }

    // 3. Separated Audio Mode (Normal: P1 Left, P2 Right)
    // Across Vertical, Horizontal, and Multi-Monitor layouts
    for (const auto lay : {Layout::vertical, Layout::horizontal, Layout::multi_monitor}) {
        const auto p1_vols = compute_channel_volumes(AudioMode::spatial_pan, false, lay, false);
        const auto p2_vols = compute_channel_volumes(AudioMode::spatial_pan, true, lay, false);
        CHECK(p1_vols.left == 1.0f && p1_vols.right == 0.0f);
        CHECK(p2_vols.left == 0.0f && p2_vols.right == 1.0f);
    }

    // 4. Separated Audio Mode with Invert (P1 Right, P2 Left)
    for (const auto lay : {Layout::vertical, Layout::horizontal, Layout::multi_monitor}) {
        const auto p1_vols = compute_channel_volumes(AudioMode::spatial_pan, false, lay, true);
        const auto p2_vols = compute_channel_volumes(AudioMode::spatial_pan, true, lay, true);
        CHECK(p1_vols.left == 0.0f && p1_vols.right == 1.0f);
        CHECK(p2_vols.left == 1.0f && p2_vols.right == 0.0f);
    }
}

static void test_center_mix_downmix() {
    // Stereo audio frames downmixed to mono across both channels
    std::array<float, 4> left = {0.8f, -0.4f, 1.0f, 0.0f};
    std::array<float, 4> right = {0.2f, 0.6f, 0.0f, -0.5f};

    downmix_stereo_to_mono(left.data(), right.data(), left.size());

    // Expected: 0.5 * (0.8 + 0.2) = 0.5
    // 0.5 * (-0.4 + 0.6) = 0.1
    // 0.5 * (1.0 + 0.0) = 0.5
    // 0.5 * (0.0 + -0.5) = -0.25
    CHECK(std::fabs(left[0] - 0.5f) < 0.0001f);
    CHECK(std::fabs(right[0] - 0.5f) < 0.0001f);

    CHECK(std::fabs(left[1] - 0.1f) < 0.0001f);
    CHECK(std::fabs(right[1] - 0.1f) < 0.0001f);

    CHECK(std::fabs(left[2] - 0.5f) < 0.0001f);
    CHECK(std::fabs(right[2] - 0.5f) < 0.0001f);

    CHECK(std::fabs(left[3] - (-0.25f)) < 0.0001f);
    CHECK(std::fabs(right[3] - (-0.25f)) < 0.0001f);
}

static void test_splitscreen_audio_lifecycle() {
    using namespace dingosdk::splitscreen;
    using namespace dingosdk::splitscreen::detail;

    ServiceContext sp_ctx{};
    sp_ctx.is_guest = false;
    sp_ctx.child_process = nullptr;
    sp_ctx.is_spawning.store(false);
    sp_ctx.splitscreen_profile_active = false;
    sp_ctx.audio_mode = AudioMode::spatial_pan; // Separated audio selected

    // 1. In singleplayer, splitscreen is inactive
    CHECK(!is_splitscreen_active_ctx(sp_ctx));

    // 2. When secondary process is spawning
    sp_ctx.is_spawning.store(true);
    CHECK(is_splitscreen_active_ctx(sp_ctx));
    sp_ctx.is_spawning.store(false);

    // 3. When secondary process is running
    sp_ctx.child_process = reinterpret_cast<HANDLE>(0x1234);
    CHECK(is_splitscreen_active_ctx(sp_ctx));

    // 4. On guest instance, splitscreen is always active
    ServiceContext guest_ctx{};
    guest_ctx.is_guest = true;
    CHECK(is_splitscreen_active_ctx(guest_ctx));

    // 5. When child process despawns, returns to singleplayer
    sp_ctx.child_process = nullptr;
    CHECK(!is_splitscreen_active_ctx(sp_ctx));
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

static void test_guest_options_follow_splitscreen_profile() {
    // The host's splitscreen options reach the guest even if the guest container already has options.
    CHECK(guest_options_to_write("Texture Quality;texture_quality_ultra", "Texture Quality;texture_quality_low")
          == "Texture Quality;texture_quality_ultra");
    // Only with no host options does the preset-derived fallback apply.
    CHECK(guest_options_to_write("", "Texture Quality;texture_quality_low") == "Texture Quality;texture_quality_low");
    CHECK(guest_options_to_write("", "").empty());
}

static void test_splitscreen_ipc_state() {
    SplitscreenIPCState ipc{};
    CHECK(ipc.magic == 0x53504C54);
    CHECK(ipc.version == 1);
    CHECK(ipc.sequence == 0);
    CHECK(std::string_view(ipc.graphics_preset) == "Low");
    CHECK(std::string_view(ipc.target_framerate) == "60 FPS");
    CHECK(ipc.optimize_graphics == true);
    CHECK(ipc.monitor_hdr[0] == false);
    CHECK(ipc.monitor_hdr[1] == false);
    CHECK(ipc.host_monitor_index == 0);
    CHECK(ipc.show_fps == false);
    CHECK(ipc.host_session_active == false);
    CHECK(ipc.host_port == 25200);
    CHECK(ipc.host_steam_id == 0);
    CHECK(ipc.host_secret == 0);

    ipc.host_steam_id = 0x0110000100000001ull;
    ipc.host_secret = 0x123456789abcdef0ull;
    ipc.host_port = 25200;
    ipc.host_session_active = true;

    // Sequence increment on update
    ipc.show_fps = true;
    ++ipc.sequence;
    CHECK(ipc.sequence == 1);
    CHECK(ipc.show_fps == true);
    CHECK(ipc.host_session_active == true);
    CHECK(ipc.host_port == 25200);
    CHECK(ipc.host_steam_id == 0x0110000100000001ull);
    CHECK(ipc.host_secret == 0x123456789abcdef0ull);

    ipc.monitor_hdr[0] = true;
    ipc.monitor_hdr[1] = false;
    ++ipc.sequence;
    CHECK(ipc.sequence == 2);
    CHECK(ipc.monitor_hdr[0] == true);
    CHECK(ipc.monitor_hdr[1] == false);

    // Per-monitor HDR resolution across Horizontal, Vertical, and Multi-Monitor layouts
    // Horizontal / Vertical on Monitor 1 (index 0): both P1 and P2 occupy Monitor 0
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 2, 0, false) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 2, 0, true) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::vertical, 2, 0, false) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::vertical, 2, 0, true) == 0);

    // Horizontal / Vertical on Monitor 2 (index 1): both P1 and P2 occupy Monitor 1
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 2, 1, false) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 2, 1, true) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::vertical, 2, 1, false) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::vertical, 2, 1, true) == 1);

    // Multi-Monitor with 2 displays: P1 occupies Monitor 0, P2 occupies Monitor 1
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 2, 0, false) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 2, 0, true) == 1);

    // Multi-Monitor with custom assignments (e.g. P1 on Monitor 1, P2 on Monitor 0)
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 2, 1, 0, false) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 2, 1, 0, true) == 0);

    // Multi-Monitor fallback with 1 display: both P1 and P2 occupy Monitor 0
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 1, 0, false) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 1, 0, true) == 0);

    // Single-display split with custom monitor (e.g. running 50/50 horizontal split on Monitor 1)
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 3, 1, 0, false) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 3, 1, 0, true) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::vertical, 3, 2, 0, false) == 2);
    CHECK(resolve_monitor_index_for_layout(Layout::vertical, 3, 2, 0, true) == 2);

    // Out-of-bounds monitor index falls back safely
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 2, 99, 99, false) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::multi_monitor, 2, 99, 99, true) == 1);
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 2, 99, 0, false) == 0);
    CHECK(resolve_monitor_index_for_layout(Layout::horizontal, 2, 99, 0, true) == 0);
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

static void test_backing_rects() {
    ViewportRect primary{0, 0, 1920, 1080};
    std::vector<ViewportRect> two_monitors = {
        {0, 0, 1920, 1080},
        {1920, 0, 2560, 1440}
    };

    // Single-display Horizontal covers full active monitor (rcMonitor)
    auto horiz = compute_backing_rects(primary, two_monitors, Layout::horizontal);
    CHECK(horiz.size() == 1);
    CHECK(horiz[0] == primary);

    // Single-display Vertical covers full active monitor (rcMonitor)
    auto vert = compute_backing_rects(primary, two_monitors, Layout::vertical);
    CHECK(vert.size() == 1);
    CHECK(vert[0] == primary);

    // Multi-Monitor mode with 2 displays covers both monitors with tiles (Decision 57)
    auto multi = compute_backing_rects(primary, two_monitors, Layout::multi_monitor);
    CHECK(multi.size() == 2);
    CHECK(multi[0] == two_monitors[0]);
    CHECK(multi[1] == two_monitors[1]);

    // Multi-Monitor mode with 1 display falls back to single monitor backing rect
    std::vector<ViewportRect> one_monitor = { primary };
    auto multi_fallback = compute_backing_rects(primary, one_monitor, Layout::multi_monitor);
    CHECK(multi_fallback.size() == 1);
    CHECK(multi_fallback[0] == primary);

    // IPC state layout, aspect ratio, and monitor assignment fields
    SplitscreenIPCState ipc{};
    CHECK(ipc.layout == Layout::horizontal);
    CHECK(ipc.preserve_aspect_ratio == true);
    CHECK(ipc.p1_monitor == 0);
    CHECK(ipc.p2_monitor == 1);
    ipc.layout = Layout::vertical;
    ipc.preserve_aspect_ratio = false;
    ipc.p1_monitor = 1;
    ipc.p2_monitor = 0;
    CHECK(ipc.layout == Layout::vertical);
    CHECK(ipc.preserve_aspect_ratio == false);
    CHECK(ipc.p1_monitor == 1);
    CHECK(ipc.p2_monitor == 0);
}

static void test_player_badges() {
    // Labels and colors (Decision 51, Decision 58)
    CHECK(std::string_view(get_player_badge_number(false, 0)) == "1");
    CHECK(std::string_view(get_player_badge_number(true, 1)) == "2");
    CHECK(std::string_view(get_player_badge_number(true, 2)) == "3");
    CHECK(std::string_view(get_player_badge_number(true, 3)) == "4");

    CHECK(std::string_view(get_player_badge_color_hex(false)) == "#00d2ff"); // Cyan for P1
    CHECK(std::string_view(get_player_badge_color_hex(true)) == "#ff9900");  // Orange for P2

    // Viewport geometry scaling across full-height (1080p, vertical) and half-height (540p, horizontal)
    auto g_1080 = compute_player_badge_geometry(1920.0f, 1080.0f);
    CHECK(g_1080.font_size == 36.0f);
    CHECK(g_1080.x == 24.0f); // Top-left position
    CHECK(g_1080.y == 24.0f);

    auto g_540 = compute_player_badge_geometry(1920.0f, 540.0f);
    // At half height (540p), scale is sqrt(540/1080) ~ 0.7071
    CHECK(g_540.font_size < g_1080.font_size);
    CHECK(g_540.font_size >= 24.0f);
    CHECK(g_540.x > 0.0f);
    CHECK(g_540.y > 0.0f);

    // Invalid screen bounds return zeroed geometry
    auto g_zero = compute_player_badge_geometry(0.0f, 0.0f);
    CHECK(g_zero.font_size == 0.0f);
    CHECK(g_zero.x == 0.0f);
    CHECK(g_zero.y == 0.0f);
}

static void test_guest_menus_and_localization() {
    // Decision 59: Pause menu tab filtering
    // Allowed tabs for guests
    CHECK(is_tab_allowed_for_guest("Map", false) == true);
    CHECK(is_tab_allowed_for_guest("ID_MENU_MAP", false) == true);
    CHECK(is_tab_allowed_for_guest("World", false) == true);
    CHECK(is_tab_allowed_for_guest("Skater", false) == true);
    CHECK(is_tab_allowed_for_guest("Skater Customization", false) == true);
    CHECK(is_tab_allowed_for_guest("ID_MENU_SKATER", false) == true);
    CHECK(is_tab_allowed_for_guest("Splitscreen", true) == true);

    // Disallowed tabs for guests
    CHECK(is_tab_allowed_for_guest("Hub", false) == false);
    CHECK(is_tab_allowed_for_guest("ID_MENU_HUB", false) == false);
    CHECK(is_tab_allowed_for_guest("Store", false) == false);
    CHECK(is_tab_allowed_for_guest("ID_MENU_STORE", false) == false);
    CHECK(is_tab_allowed_for_guest("Social", false) == false);
    CHECK(is_tab_allowed_for_guest("ID_MENU_SOCIAL", false) == false);
    CHECK(is_tab_allowed_for_guest("Mod Options", false) == false);
    CHECK(is_tab_allowed_for_guest("Mod Manager", false) == false);

    // Decision 59: Additional settings menu rows (only Skatepedia and Drop Out)
    CHECK(is_settings_row_allowed_for_guest("Skatepedia") == true);
    CHECK(is_settings_row_allowed_for_guest("Drop Out") == true);
    CHECK(is_settings_row_allowed_for_guest("Dropout") == true);
    CHECK(is_settings_row_allowed_for_guest("Quit Game") == true);

    CHECK(is_settings_row_allowed_for_guest("Settings") == false);
    CHECK(is_settings_row_allowed_for_guest("Audio") == false);
    CHECK(is_settings_row_allowed_for_guest("Display") == false);
    CHECK(is_settings_row_allowed_for_guest("Graphics") == false);
    CHECK(is_settings_row_allowed_for_guest("Online") == false);
    CHECK(is_settings_row_allowed_for_guest("Help") == false);
}

static void test_multi_monitor_rotation_and_collision() {
    // 2 monitors: when count == player count (2), selection rotates them
    auto r1 = resolve_player_monitors_on_change(0, 1, 0, 1, 2, Layout::multi_monitor);
    CHECK(r1.p1_monitor == 1);
    CHECK(r1.p2_monitor == 0);

    auto r2 = resolve_player_monitors_on_change(1, 0, 0, 0, 2, Layout::multi_monitor);
    CHECK(r2.p1_monitor == 0);
    CHECK(r2.p2_monitor == 1);

    auto r3 = resolve_player_monitors_on_change(0, 1, 1, 0, 2, Layout::multi_monitor);
    CHECK(r3.p1_monitor == 1);
    CHECK(r3.p2_monitor == 0);

    auto r4 = resolve_player_monitors_on_change(1, 0, 1, 1, 2, Layout::multi_monitor);
    CHECK(r4.p1_monitor == 0);
    CHECK(r4.p2_monitor == 1);

    // 3 monitors: avoiding collision
    // P1 on 0, P2 on 1. P1 switches to 1 -> P2 rotates to 2.
    auto r5 = resolve_player_monitors_on_change(0, 1, 0, 1, 3, Layout::multi_monitor);
    CHECK(r5.p1_monitor == 1);
    CHECK(r5.p2_monitor == 2);

    // P1 on 0, P2 on 1. P1 switches to 2 -> P2 remains on 1.
    auto r6 = resolve_player_monitors_on_change(0, 1, 0, 2, 3, Layout::multi_monitor);
    CHECK(r6.p1_monitor == 2);
    CHECK(r6.p2_monitor == 1);

    // Single-monitor or Horizontal/Vertical layout: no rotation
    auto r7 = resolve_player_monitors_on_change(0, 1, 0, 1, 2, Layout::horizontal);
    CHECK(r7.p1_monitor == 1);
    CHECK(r7.p2_monitor == 1);

    // ensure_distinct_monitors_for_layout
    auto d1 = ensure_distinct_monitors_for_layout(0, 0, 2, Layout::multi_monitor);
    CHECK(d1.p1_monitor == 0);
    CHECK(d1.p2_monitor == 1);

    auto d2 = ensure_distinct_monitors_for_layout(1, 1, 2, Layout::multi_monitor);
    CHECK(d2.p1_monitor == 1);
    CHECK(d2.p2_monitor == 0);

    auto d3 = ensure_distinct_monitors_for_layout(0, 1, 2, Layout::multi_monitor);
    CHECK(d3.p1_monitor == 0);
    CHECK(d3.p2_monitor == 1);

    auto d4 = ensure_distinct_monitors_for_layout(0, 0, 3, Layout::multi_monitor);
    CHECK(d4.p1_monitor == 0);
    CHECK(d4.p2_monitor == 1);
}

static void test_chat_slash_commands_and_shortcuts() {
    // Decision 62: Chat slash commands
    CHECK(is_valid_splitscreen_command("splitscreen") == true);
    CHECK(is_valid_splitscreen_command("ss") == true);
    CHECK(is_valid_splitscreen_command("tp") == true);
    CHECK(is_valid_splitscreen_command("dropout") == true);

    CHECK(is_valid_splitscreen_command("split") == false);
    CHECK(is_valid_splitscreen_command("s") == false);
    CHECK(is_valid_splitscreen_command("teleport") == false);
    CHECK(is_valid_splitscreen_command("quit") == false);
    CHECK(is_valid_splitscreen_command("") == false);
}

static void test_parse_direct_address() {
    auto res1 = parse_direct_address("127.0.0.1:25200");
    CHECK(res1.has_value());
    CHECK(res1->ip == 0x7f000001);
    CHECK(res1->port == 25200);

    auto res2 = parse_direct_address("127.0.0.1");
    CHECK(res2.has_value());
    CHECK(res2->ip == 0x7f000001);
    CHECK(res2->port == 0);

    auto res3 = parse_direct_address("192.168.1.100:9001");
    CHECK(res3.has_value());
    CHECK(res3->ip == ((192u << 24) | (168u << 16) | (1u << 8) | 100u));
    CHECK(res3->port == 9001);

    auto res4 = parse_direct_address("localhost:25200");
    CHECK(res4.has_value());
    CHECK(res4->ip == 0x7f000001);
    CHECK(res4->port == 25200);

    auto res4_inv = parse_direct_address("not_an_ip");
    CHECK(!res4_inv.has_value());

    auto res5 = parse_direct_address("127.0.0.1:99999");
    CHECK(!res5.has_value());

    auto res6 = parse_direct_address("300.0.0.1:25200");
    CHECK(!res6.has_value());
}

static void test_compute_lateral_offset() {
    // Heading 0 deg (facing +Z): lateral right (+X) is +2.0m, Z offset ~0.0m
    auto off0 = compute_lateral_offset(0.0f, 2.0f);
    CHECK(std::abs(off0.x - 2.0f) < 0.01f);
    CHECK(std::abs(off0.z - 0.0f) < 0.01f);

    // Heading 90 deg (facing +X): lateral right is -Z (-2.0m), X offset ~0.0m
    auto off90 = compute_lateral_offset(90.0f, 2.0f);
    CHECK(std::abs(off90.x - 0.0f) < 0.01f);
    CHECK(std::abs(off90.z - (-2.0f)) < 0.01f);

    // Heading 180 deg (facing -Z): lateral right is -X (-2.0m), Z offset ~0.0m
    auto off180 = compute_lateral_offset(180.0f, 2.0f);
    CHECK(std::abs(off180.x - (-2.0f)) < 0.01f);
    CHECK(std::abs(off180.z - 0.0f) < 0.01f);

    // Heading 270 deg (facing -X): lateral right is +Z (+2.0m), X offset ~0.0m
    auto off270 = compute_lateral_offset(270.0f, 2.0f);
    CHECK(std::abs(off270.x - 0.0f) < 0.01f);
    CHECK(std::abs(off270.z - 2.0f) < 0.01f);
}

static void test_auto_optimizer_target_framerate_scaler() {
    // Decision 66: Dynamic "Automatically Optimize" Target Framerate Scaler
    auto cfg60 = make_auto_optimizer_config(60.0f);
    CHECK(std::abs(cfg60.budget_ms - 16.6667f) < 0.01f);
    CHECK(cfg60.step_down_threshold_ms > 17.5f);
    CHECK(cfg60.headroom_threshold_ms < 14.2f);

    // Normal healthy frame time: no action
    CHECK(evaluate_performance_scaler(16.0f, 18.0f, 2.0f, cfg60) == ScalerAction::none);

    // Frame time exceeds budget (>17.54ms): step down immediately
    CHECK(evaluate_performance_scaler(18.5f, 22.0f, 0.0f, cfg60) == ScalerAction::step_down);

    // 1% low stutter spike (>1.3x budget = 21.66ms): step down immediately
    CHECK(evaluate_performance_scaler(15.5f, 23.0f, 0.0f, cfg60) == ScalerAction::step_down);

    // Headroom sustained but less than 5 seconds: no step up yet
    CHECK(evaluate_performance_scaler(12.0f, 15.0f, 3.5f, cfg60) == ScalerAction::none);

    // Headroom sustained for >= 5 seconds without 1% low spikes: step up
    CHECK(evaluate_performance_scaler(12.0f, 15.0f, 5.2f, cfg60) == ScalerAction::step_up);

    // Headroom for 5s but with 1% low spike: no step up
    CHECK(evaluate_performance_scaler(12.0f, 18.5f, 5.5f, cfg60) == ScalerAction::none);

    // Test 30 FPS and 120 FPS configs
    auto cfg30 = make_auto_optimizer_config(30.0f);
    CHECK(std::abs(cfg30.budget_ms - 33.3333f) < 0.01f);
    CHECK(evaluate_performance_scaler(36.0f, 40.0f, 0.0f, cfg30) == ScalerAction::step_down);

    auto cfg120 = make_auto_optimizer_config(120.0f);
    CHECK(std::abs(cfg120.budget_ms - 8.3333f) < 0.01f);
    CHECK(evaluate_performance_scaler(9.0f, 10.0f, 0.0f, cfg120) == ScalerAction::step_down);

    // Target FPS parser
    CHECK(parse_target_fps_value("30 FPS") == 30.0f);
    CHECK(parse_target_fps_value("60 FPS") == 60.0f);
    CHECK(parse_target_fps_value("120 FPS") == 120.0f);
    CHECK(parse_target_fps_value("target_30_present_tltr") == 30.0f);
    CHECK(parse_target_fps_value("target_120_present") == 120.0f);
}

static void test_cpu_affinity_partitioning() {
    using detail::half_affinity_mask;
    // Decision 61 & CPU partitioning: Host and Guest must receive disjoint halves of system processors
    // 1. 16-thread system (e.g. 8-core / 16-thread CPU)
    constexpr DWORD_PTR sys16 = 0xFFFF;
    const DWORD_PTR host16 = half_affinity_mask(sys16, false);
    const DWORD_PTR guest16 = half_affinity_mask(sys16, true);
    CHECK(host16 == 0x00FF);
    CHECK(guest16 == 0xFF00);
    CHECK((host16 & guest16) == 0); // Mutually exclusive, zero overlap
    CHECK((host16 | guest16) == sys16); // Covers all available system cores

    // 2. 8-thread system (e.g. 8-core CPU or 4-core / 8-thread CPU)
    constexpr DWORD_PTR sys8 = 0x00FF;
    const DWORD_PTR host8 = half_affinity_mask(sys8, false);
    const DWORD_PTR guest8 = half_affinity_mask(sys8, true);
    CHECK(host8 == 0x000F);
    CHECK(guest8 == 0x00F0);
    CHECK((host8 & guest8) == 0);
    CHECK((host8 | guest8) == sys8);

    // 3. 4-thread system (minimum required)
    constexpr DWORD_PTR sys4 = 0x000F;
    const DWORD_PTR host4 = half_affinity_mask(sys4, false);
    const DWORD_PTR guest4 = half_affinity_mask(sys4, true);
    CHECK(host4 == 0x0003);
    CHECK(guest4 == 0x000C);
    CHECK((host4 & guest4) == 0);
    CHECK((host4 | guest4) == sys4);

    // 4. Fewer than 4 threads: cannot safely partition
    CHECK(half_affinity_mask(0x0003, false) == 0);
    CHECK(half_affinity_mask(0x0003, true) == 0);

    // 5. Verify regression: if guest affinity was computed from host's already-partitioned mask
    // instead of system_mask, guest was starved on host's cores with 100% overlap
    const DWORD_PTR buggy_guest8 = half_affinity_mask(host8, true);
    CHECK((buggy_guest8 & host8) != 0); // Overlaps with host!
    CHECK(buggy_guest8 == 0x000C);      // Guest only got 2 cores instead of 4, colliding with host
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
    test_channel_volume_matrices();
    test_center_mix_downmix();
    test_splitscreen_audio_lifecycle();
    test_two_step_join_prompt();
    test_graphics_presets();
    test_guest_options_follow_splitscreen_profile();
    test_splitscreen_ipc_state();
    test_is_expected_game_executable();
    test_parse_environment_block();
    test_splitscreen_profile_container();
    test_engine_logging_channel();
    test_backing_rects();
    test_player_badges();
    test_guest_menus_and_localization();
    test_multi_monitor_rotation_and_collision();
    test_chat_slash_commands_and_shortcuts();
    test_parse_direct_address();
    test_compute_lateral_offset();
    test_auto_optimizer_target_framerate_scaler();
    test_cpu_affinity_partitioning();
    std::cout << "All splitscreen unit tests passed!\n";
    return 0;
}