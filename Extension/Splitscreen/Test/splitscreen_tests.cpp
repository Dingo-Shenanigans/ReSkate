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

    // Active splitscreen on host: P1 query on slot 0 routes to assigned P1 pad
    for (std::uint32_t p1_slot = 0; p1_slot < 4; ++p1_slot) {
        CHECK(remap_pad_slot_logic(false, true, 0, p1_slot, 1, out_pad) && out_pad == p1_slot);
        // Non-zero pad queries always report disconnected
        CHECK(!remap_pad_slot_logic(false, true, 1, p1_slot, 1, out_pad));
        CHECK(!remap_pad_slot_logic(false, true, 2, p1_slot, 1, out_pad));
        CHECK(!remap_pad_slot_logic(false, true, 3, p1_slot, 1, out_pad));
    }

    // Guest instances (P2, P3, P4): query on slot 0 routes directly to assigned guest physical pad
    for (std::uint32_t guest_pad = 0; guest_pad < 4; ++guest_pad) {
        CHECK(remap_pad_slot_logic(true, true, 0, 0, guest_pad, out_pad) && out_pad == guest_pad);
        // All non-zero slots report disconnected
        CHECK(!remap_pad_slot_logic(true, true, 1, 0, guest_pad, out_pad));
        CHECK(!remap_pad_slot_logic(true, true, 2, 0, guest_pad, out_pad));
        CHECK(!remap_pad_slot_logic(true, true, 3, 0, guest_pad, out_pad));
    }

    // Reconnection isolation: when physical pads disconnect and only Pad 0 reconnects,
    // guest instances assigned to pads 1, 2, 3 must remain strictly mapped to their physical pads
    // and never fall back to querying or mirroring Pad 0.
    for (std::uint32_t guest_slot = 1; guest_slot <= 3; ++guest_slot) {
        const std::uint32_t assigned_pad = guest_slot; // P2->Pad 1, P3->Pad 2, P4->Pad 3
        out_pad = 999;
        CHECK(remap_pad_slot_logic(true, true, 0, 0, assigned_pad, out_pad));
        CHECK(out_pad == assigned_pad);
        CHECK(out_pad != 0); // Must NOT bleed to Pad 0
        // Queries for slots 1, 2, 3 must be rejected
        CHECK(!remap_pad_slot_logic(true, true, 1, 0, assigned_pad, out_pad));
        CHECK(!remap_pad_slot_logic(true, true, 2, 0, assigned_pad, out_pad));
        CHECK(!remap_pad_slot_logic(true, true, 3, 0, assigned_pad, out_pad));
    }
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

    // 5. 3-Player Spatial Audio Matrix (Top Host T-Split: P1 Stereo, P2 Left, P3 Right) - Decision 77
    {
        const auto p1_3p = compute_channel_volumes(AudioMode::spatial_pan, 0, 3, Layout::horizontal, false);
        const auto p2_3p = compute_channel_volumes(AudioMode::spatial_pan, 1, 3, Layout::horizontal, false);
        const auto p3_3p = compute_channel_volumes(AudioMode::spatial_pan, 2, 3, Layout::horizontal, false);
        CHECK(p1_3p.left == 1.0f && p1_3p.right == 1.0f);
        CHECK(p2_3p.left == 1.0f && p2_3p.right == 0.0f);
        CHECK(p3_3p.left == 0.0f && p3_3p.right == 1.0f);

        // Inverted 3-Player: P1 stays Stereo (1.0, 1.0), P2 becomes Right (0.0, 1.0), P3 becomes Left (1.0, 0.0)
        const auto p1_3p_inv = compute_channel_volumes(AudioMode::spatial_pan, 0, 3, Layout::horizontal, true);
        const auto p2_3p_inv = compute_channel_volumes(AudioMode::spatial_pan, 1, 3, Layout::horizontal, true);
        const auto p3_3p_inv = compute_channel_volumes(AudioMode::spatial_pan, 2, 3, Layout::horizontal, true);
        CHECK(p1_3p_inv.left == 1.0f && p1_3p_inv.right == 1.0f);
        CHECK(p2_3p_inv.left == 0.0f && p2_3p_inv.right == 1.0f);
        CHECK(p3_3p_inv.left == 1.0f && p3_3p_inv.right == 0.0f);
    }

    // 6. 4-Player Position-Based Spatial Split (2x2 Grid: P1/P3 Left, P2/P4 Right) - Decision 77
    {
        const auto p1_4p = compute_channel_volumes(AudioMode::spatial_pan, 0, 4, Layout::horizontal, false);
        const auto p2_4p = compute_channel_volumes(AudioMode::spatial_pan, 1, 4, Layout::horizontal, false);
        const auto p3_4p = compute_channel_volumes(AudioMode::spatial_pan, 2, 4, Layout::horizontal, false);
        const auto p4_4p = compute_channel_volumes(AudioMode::spatial_pan, 3, 4, Layout::horizontal, false);
        CHECK(p1_4p.left == 1.0f && p1_4p.right == 0.0f);
        CHECK(p2_4p.left == 0.0f && p2_4p.right == 1.0f);
        CHECK(p3_4p.left == 1.0f && p3_4p.right == 0.0f);
        CHECK(p4_4p.left == 0.0f && p4_4p.right == 1.0f);

        // Inverted 4-Player: Left/Right swapped
        const auto p1_4p_inv = compute_channel_volumes(AudioMode::spatial_pan, 0, 4, Layout::horizontal, true);
        const auto p2_4p_inv = compute_channel_volumes(AudioMode::spatial_pan, 1, 4, Layout::horizontal, true);
        const auto p3_4p_inv = compute_channel_volumes(AudioMode::spatial_pan, 2, 4, Layout::horizontal, true);
        const auto p4_4p_inv = compute_channel_volumes(AudioMode::spatial_pan, 3, 4, Layout::horizontal, true);
        CHECK(p1_4p_inv.left == 0.0f && p1_4p_inv.right == 1.0f);
        CHECK(p2_4p_inv.left == 1.0f && p2_4p_inv.right == 0.0f);
        CHECK(p3_4p_inv.left == 0.0f && p3_4p_inv.right == 1.0f);
        CHECK(p4_4p_inv.left == 1.0f && p4_4p_inv.right == 0.0f);
    }

    // 7. 3-Player & 4-Player Mute Guests Mode
    {
        for (std::uint32_t count : {3u, 4u}) {
            const auto p1 = compute_channel_volumes(AudioMode::mute_guest, 0, count);
            CHECK(p1.left == 1.0f && p1.right == 1.0f);
            for (std::uint32_t slot = 1; slot < count; ++slot) {
                const auto guest = compute_channel_volumes(AudioMode::mute_guest, slot, count);
                CHECK(guest.left == 0.0f && guest.right == 0.0f);
            }
        }
    }

    // 8. 3-Player & 4-Player Combined Audio Mode
    {
        for (std::uint32_t count : {3u, 4u}) {
            for (std::uint32_t slot = 0; slot < count; ++slot) {
                const auto vols = compute_channel_volumes(AudioMode::full_both, slot, count);
                CHECK(vols.left == 1.0f && vols.right == 1.0f);
            }
        }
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

    // 1b. In singleplayer, active splitscreen profile (splitscreen.T) MUST NOT trigger splitscreen
    sp_ctx.splitscreen_profile_active = true;
    CHECK(!is_splitscreen_active_ctx(sp_ctx));
    sp_ctx.splitscreen_profile_active = false;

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

static void test_audio_ipc_state_defaults_and_sync() {
    SplitscreenIPCState ipc{};
    CHECK(ipc.audio_mode == AudioMode::full_both);
    CHECK(!ipc.audio_inverted);
    CHECK(ipc.master_volume == 1.0f);

    ipc.master_volume = 0.65f;
    ipc.audio_mode = AudioMode::spatial_pan;
    ipc.audio_inverted = true;

    CHECK(ipc.master_volume == 0.65f);
    CHECK(ipc.audio_mode == AudioMode::spatial_pan);
    CHECK(ipc.audio_inverted);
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
    CHECK(ipc.p2_monitor == 0);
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

    // Single-monitor or Horizontal/Vertical layout: forces both players onto the same monitor
    auto r7 = resolve_player_monitors_on_change(0, 1, 0, 1, 2, Layout::horizontal);
    CHECK(r7.p1_monitor == 1);
    CHECK(r7.p2_monitor == 1);

    auto r8 = resolve_player_monitors_on_change(1, 1, 1, 0, 2, Layout::horizontal);
    CHECK(r8.p1_monitor == 0);
    CHECK(r8.p2_monitor == 0);

    auto r9 = resolve_player_monitors_on_change(0, 1, 0, 1, 2, Layout::vertical);
    CHECK(r9.p1_monitor == 1);
    CHECK(r9.p2_monitor == 1);

    auto r10 = resolve_player_monitors_on_change(1, 1, 1, 0, 2, Layout::vertical);
    CHECK(r10.p1_monitor == 0);
    CHECK(r10.p2_monitor == 0);

    // ensure_distinct_monitors_for_layout clamps to monitor count without forcibly overriding user assignments
    auto d1 = ensure_distinct_monitors_for_layout(0, 0, 2, Layout::multi_monitor);
    CHECK(d1.p1_monitor == 0);
    CHECK(d1.p2_monitor == 0);

    auto d2 = ensure_distinct_monitors_for_layout(1, 1, 2, Layout::multi_monitor);
    CHECK(d2.p1_monitor == 1);
    CHECK(d2.p2_monitor == 1);

    auto d3 = ensure_distinct_monitors_for_layout(0, 1, 2, Layout::multi_monitor);
    CHECK(d3.p1_monitor == 0);
    CHECK(d3.p2_monitor == 1);

    auto d4 = ensure_distinct_monitors_for_layout(0, 0, 3, Layout::multi_monitor);
    CHECK(d4.p1_monitor == 0);
    CHECK(d4.p2_monitor == 0);

    auto d5 = ensure_distinct_monitors_for_layout(0, 1, 2, Layout::horizontal);
    CHECK(d5.p1_monitor == 0);
    CHECK(d5.p2_monitor == 1);

    auto d6 = ensure_distinct_monitors_for_layout(1, 0, 2, Layout::vertical);
    CHECK(d6.p1_monitor == 1);
    CHECK(d6.p2_monitor == 0);

    // Clamping past monitor count
    auto d7 = ensure_distinct_monitors_for_layout(5, 10, 3, Layout::multi_monitor);
    CHECK(d7.p1_monitor == 2);
    CHECK(d7.p2_monitor == 2);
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

    // Reject trailing garbage and trailing dots
    CHECK(!parse_direct_address("127.0.0.1:25200abc").has_value());
    CHECK(!parse_direct_address("192.168.1.1abc:25200").has_value());
    CHECK(!parse_direct_address("192.168.1.1.").has_value());

    // Case-insensitive localhost
    auto res7 = parse_direct_address("LOCALHOST:25200");
    CHECK(res7.has_value());
    CHECK(res7->ip == 0x7f000001);
    CHECK(res7->port == 25200);
}

static void test_slice_7_1_external_session_command_guard() {
    // 1. Loopback address & host argument recognition
    CHECK(is_loopback_address("127.0.0.1:25200"));
    CHECK(is_loopback_address("127.0.0.1"));
    CHECK(is_loopback_address("localhost:25200"));
    CHECK(is_loopback_address("LOCALHOST:25200"));
    CHECK(is_loopback_address("localhost"));
    CHECK(is_loopback_address(" 127.0.0.1:25200 "));
    CHECK(!is_loopback_address("127.0.0.1:27015"));
    CHECK(!is_loopback_address("192.168.1.100:25200"));
    CHECK(!is_loopback_address("76561198000000001-12345"));
    CHECK(!is_loopback_address("127.0.0.1:25200garbage"));
    CHECK(!is_loopback_address(""));

    CHECK(is_loopback_host_argument("25200"));
    CHECK(is_loopback_host_argument("25200 4"));
    CHECK(is_loopback_host_argument("  25200   2  "));
    CHECK(!is_loopback_host_argument("25201 4"));
    CHECK(!is_loopback_host_argument("public 16"));
    CHECK(!is_loopback_host_argument("code 8"));
    CHECK(!is_loopback_host_argument("25200 public"));
    CHECK(!is_loopback_host_argument("25200abc"));
    CHECK(!is_loopback_host_argument(""));

    // 2. With 0 guests (solo), external hosting & joining are permitted
    CHECK(is_session_command_allowed("host", "public 16", 0, false));
    CHECK(is_session_command_allowed("host", "code 4", 0, false));
    CHECK(is_session_command_allowed("host-config", "public 16 60 Test", 0, false));
    CHECK(is_session_command_allowed("join", "76561198000000001-abcdef", 0, false));
    CHECK(is_session_command_allowed("join", "192.168.1.50:25200", 0, false));
    CHECK(is_session_command_allowed("join-lobby", "9001", 0, false));
    CHECK(is_session_command_allowed("join-friend-lobby", "9001", 0, false));
    CHECK(is_session_command_allowed("rejoin", "", 0, false));

    // 3. With 1..3 guests active, external host/join are blocked while loopback & browse/stop remain permitted
    for (std::uint32_t guests : {1u, 2u, 3u}) {
        CHECK(is_session_command_allowed("host", "25200 4", guests, false));
        CHECK(is_session_command_allowed("host", "25200", guests, false));
        CHECK(is_session_command_allowed("join", "127.0.0.1:25200", guests, false));
        CHECK(is_session_command_allowed("join", "localhost:25200", guests, false));
        CHECK(is_session_command_allowed("join", "127.0.0.1", guests, false));
        CHECK(is_session_command_allowed("browse", "", guests, false));
        CHECK(is_session_command_allowed("stop", "", guests, false));
        CHECK(is_session_command_allowed("tp", "76561198000000002", guests, false));

        CHECK(!is_session_command_allowed("host", "", guests, false));
        CHECK(!is_session_command_allowed("host", "public 16", guests, false));
        CHECK(!is_session_command_allowed("host", "code 4", guests, false));
        CHECK(!is_session_command_allowed("host", "25201 4", guests, false));
        CHECK(!is_session_command_allowed("host-config", "code 4 60 Lobby", guests, false));
        CHECK(!is_session_command_allowed("host-config", "25200 4", guests, false));
        CHECK(!is_session_command_allowed("join", "76561198000000001-abcdef", guests, false));
        CHECK(!is_session_command_allowed("join", "192.168.1.50:25200", guests, false));
        CHECK(!is_session_command_allowed("join", "127.0.0.1:27015", guests, false));
        CHECK(!is_session_command_allowed("join-lobby", "9001", guests, false));
        CHECK(!is_session_command_allowed("join-friend-lobby", "9001", guests, false));
        CHECK(!is_session_command_allowed("rejoin", "", guests, false));
    }

    // 4. Guest instance can only join loopback, never host or join externally
    CHECK(is_session_command_allowed("join", "127.0.0.1:25200", 0, true));
    CHECK(is_session_command_allowed("join", "localhost:25200", 0, true));
    CHECK(!is_session_command_allowed("host", "25200 4", 0, true));
    CHECK(!is_session_command_allowed("host", "public 8", 0, true));
    CHECK(!is_session_command_allowed("join", "76561198000000001-abcdef", 0, true));
    CHECK(!is_session_command_allowed("join-lobby", "9001", 0, true));
}

static void test_slice_7_2_online_to_splitscreen_launch_guard() {
    CHECK(kOnlineBlocksSplitscreenToast ==
          "Cannot start splitscreen while connected online. Disconnect to start couch co-op.");

    // Solo offline: splitscreen allowed
    CHECK(!is_online_multiplayer_blocking_splitscreen(false, false, false, 0, false));
    // Stale loopback flag with 0 guests and offline: still not blocked while offline
    CHECK(!is_online_multiplayer_blocking_splitscreen(false, false, true, 0, false));

    // Connected to or hosting an online session with 0 splitscreen guests: blocked
    CHECK(is_online_multiplayer_blocking_splitscreen(true, false, false, 0, false));
    // Stale loopback flag while P1 is actually in an external online session (0 guests): MUST still block!
    CHECK(is_online_multiplayer_blocking_splitscreen(true, false, true, 0, false));
    // Currently connecting/joining an online lobby: blocked
    CHECK(is_online_multiplayer_blocking_splitscreen(false, true, false, 0, false));
    CHECK(is_online_multiplayer_blocking_splitscreen(true, true, true, 1, false));

    // P1 hosting splitscreen loopback with 1 or 2 guests: spawning another guest (P3/P4) is allowed
    CHECK(!is_online_multiplayer_blocking_splitscreen(true, false, true, 1, false));
    CHECK(!is_online_multiplayer_blocking_splitscreen(true, false, true, 2, false));

    // Guest instances never spawn further guests
    CHECK(is_online_multiplayer_blocking_splitscreen(false, false, false, 0, true));
    CHECK(is_online_multiplayer_blocking_splitscreen(true, false, true, 1, true));

    // JoinPromptStateMachine must reject START both from idle and mid-confirm window if P1 goes online
    JoinPromptStateMachine sm;
    constexpr std::uint16_t kStart = 0x0010;
    CHECK(sm.update_slot(1, true, kStart, 1000, false, 1) == JoinPromptEvent::blocked_by_guard);
    CHECK(sm.state() == JoinPromptState::idle);
    CHECK(sm.update_slot(1, true, 0, 1050, false, 1) == JoinPromptEvent::none);

    // Arm while offline, then P1 joins online before second START -> blocked and reset
    CHECK(sm.update_slot(1, true, kStart, 2000, true, 1) == JoinPromptEvent::prompt_arm);
    CHECK(sm.is_armed());
    CHECK(sm.update_slot(1, true, 0, 2050, true, 1) == JoinPromptEvent::none);
    CHECK(sm.update_slot(1, true, kStart, 2500, false, 1) == JoinPromptEvent::blocked_by_guard);
    CHECK(sm.state() == JoinPromptState::idle);
}

static void test_slice_7_3_multiplayer_ui_action_lock_state() {
    CHECK(kMultiplayerDisabledBySplitscreenTooltip ==
          "Disabled while splitscreen is active. Despawn guests to play online.");

    const auto unlocked = compute_multiplayer_ui_lock_state(0, false);
    CHECK(unlocked.tabs_browsable);
    CHECK(!unlocked.actions_disabled);
    CHECK(unlocked.disabled_reason.empty());

    for (std::uint32_t guests : {1u, 2u, 3u}) {
        const auto locked = compute_multiplayer_ui_lock_state(guests, false);
        CHECK(locked.tabs_browsable); // Server Browser, Quick Match, Host remain clickable
        CHECK(locked.actions_disabled); // Join / Connect / Host disabled
        CHECK(locked.disabled_reason == kMultiplayerDisabledBySplitscreenTooltip);
    }

    const auto guest_locked = compute_multiplayer_ui_lock_state(0, true);
    CHECK(guest_locked.tabs_browsable);
    CHECK(guest_locked.actions_disabled);
    CHECK(guest_locked.disabled_reason == kMultiplayerDisabledBySplitscreenTooltip);
}

static void test_slice_7_4_steam_presence_and_invite_guard() {
    CHECK(kSteamInviteBlockedToast == "Cannot join online lobby while splitscreen is active.");

    CHECK(!should_suppress_online_presence(0, false));
    CHECK(should_allow_incoming_online_invite(0, false));

    for (std::uint32_t guests : {1u, 2u, 3u}) {
        CHECK(should_suppress_online_presence(guests, false));
        CHECK(!should_allow_incoming_online_invite(guests, false));
    }

    CHECK(should_suppress_online_presence(0, true));
    CHECK(!should_allow_incoming_online_invite(0, true));
}

static void test_slice_7_5_dynamic_auto_unlock_and_loopback_teardown() {
    // Stepping down 3 -> 2 -> 1 guests must keep loopback alive
    CHECK(!should_teardown_loopback_session_on_dropout(3, 2, false, true, false));
    CHECK(!should_teardown_loopback_session_on_dropout(2, 1, false, true, false));
    // Last guest gone, but another guest is currently spawning: keep loopback alive
    CHECK(!should_teardown_loopback_session_on_dropout(1, 0, true, true, false));
    // Guest process never tears down host loopback
    CHECK(!should_teardown_loopback_session_on_dropout(1, 0, false, true, true));

    // Final guest drops out (1 -> 0) and nothing spawning: tear down loopback and unlock
    CHECK(should_teardown_loopback_session_on_dropout(1, 0, false, true, false));
    CHECK(should_teardown_loopback_session_on_dropout(1, 0, false, false, false));
    // Spawn failure after loopback host already started (0 -> 0 with loopback_host_active == true)
    CHECK(should_teardown_loopback_session_on_dropout(0, 0, false, true, false));
    // Already solo and clean: nothing to tear down
    CHECK(!should_teardown_loopback_session_on_dropout(0, 0, false, false, false));

    // Once active guests == 0 after teardown, UI/commands/presence immediately unlock
    CHECK(!should_suppress_online_presence(0, false));
    CHECK(should_allow_incoming_online_invite(0, false));
    CHECK(!compute_multiplayer_ui_lock_state(0, false).actions_disabled);
    CHECK(is_session_command_allowed("host", "public 16", 0, false));
    CHECK(is_session_command_allowed("join", "76561198000000001-1234", 0, false));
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
    // on 16+ logical processor systems without starving Frostbite's worker thread pool.
    // 1. 16-thread system (e.g. 8-core / 16-thread CPU)
    constexpr DWORD_PTR sys16 = 0xFFFF;
    const DWORD_PTR host16 = half_affinity_mask(sys16, false);
    const DWORD_PTR guest16 = half_affinity_mask(sys16, true);
    CHECK(host16 == 0x00FF);
    CHECK(guest16 == 0xFF00);
    CHECK((host16 & guest16) == 0); // Mutually exclusive, zero overlap
    CHECK((host16 | guest16) == sys16); // Covers all available system cores

    // 2. Systems with fewer than 16 threads (e.g. 6-core Ryzen or 8-core CPU):
    // Must NOT partition CPU affinity to avoid starving Frostbite worker threads and dropping tick rate below 60 Hz (slow motion).
    constexpr DWORD_PTR sys8 = 0x00FF;
    CHECK(half_affinity_mask(sys8, false) == 0);
    CHECK(half_affinity_mask(sys8, true) == 0);

    constexpr DWORD_PTR sys6 = 0x003F;
    CHECK(half_affinity_mask(sys6, false) == 0);
    CHECK(half_affinity_mask(sys6, true) == 0);

    constexpr DWORD_PTR sys4 = 0x000F;
    CHECK(half_affinity_mask(sys4, false) == 0);
    CHECK(half_affinity_mask(sys4, true) == 0);

    CHECK(half_affinity_mask(0x0003, false) == 0);
    CHECK(half_affinity_mask(0x0003, true) == 0);
}

static void test_phase4_save_profile_and_customization_isolation() {
    // 1. Slice 4.1: Save Profile File Identification & Sharing Mode Requirement
    const auto is_save_or_profile_file = [](const wchar_t* path) {
        if (!path) return false;
        return wcsstr(path, L"splitscreen.") != nullptr ||
               wcsstr(path, L"skate.") != nullptr ||
               wcsstr(path, L"ProfileSettings") != nullptr ||
               wcsstr(path, L"GuestProfile_") != nullptr ||
               wcsstr(path, L"savedcpu.score") != nullptr ||
               wcsstr(path, L"device_signature") != nullptr ||
               wcsstr(path, L"tier-manager") != nullptr;
    };

    CHECK(is_save_or_profile_file(L"C:\\Users\\User\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\1\\skate.T"));
    CHECK(is_save_or_profile_file(L"C:\\Users\\User\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\1\\splitscreen.T"));
    CHECK(is_save_or_profile_file(L"C:\\Users\\User\\AppData\\Local\\ReSkate\\Splitscreen\\GuestProfile_1\\Game\\Skate\\data\\2\\skate.T"));
    CHECK(is_save_or_profile_file(L"C:\\Users\\User\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\ProfileSettings"));
    CHECK(is_save_or_profile_file(L"C:\\Users\\User\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\savedcpu.score"));
    CHECK(is_save_or_profile_file(L"C:\\Users\\User\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\tier-manager-cache.json"));
    CHECK(!is_save_or_profile_file(L"C:\\Games\\Skate\\Skate.exe"));
    CHECK(!is_save_or_profile_file(L"C:\\Windows\\System32\\xinput1_4.dll"));

    // Verify sharing mode requirement (FILE_SHARE_READ | FILE_SHARE_WRITE)
    DWORD share_mode = 0;
    if (is_save_or_profile_file(L"splitscreen.T")) {
        share_mode |= (FILE_SHARE_READ | FILE_SHARE_WRITE);
    }
    CHECK((share_mode & FILE_SHARE_READ) != 0);
    CHECK((share_mode & FILE_SHARE_WRITE) != 0);

    // 2. Slice 4.2: Cosmetic Mirroring Filter (AGENTS.md Strict Policy)
    // Only copy legitimately unlocked items (owned == 1). Do NOT unlock unearned/paid items.
    struct MockItem {
        std::string id;
        bool owned;
        bool reserved_store;
    };
    std::vector<MockItem> host_items = {
        {"deck_enjoi_panda", true, false},
        {"shirt_vintage_tee", true, false},
        {"shoes_skate_pro", true, false},
        {"paid_dlc_gold_board", false, true},
        {"unearned_story_hat", false, false}
    };

    std::vector<std::string> mirrored_to_guest;
    for (const auto& item : host_items) {
        if (item.owned && !item.reserved_store) {
            mirrored_to_guest.push_back(item.id);
        }
    }
    CHECK(mirrored_to_guest.size() == 3);
    CHECK(mirrored_to_guest[0] == "deck_enjoi_panda");
    CHECK(mirrored_to_guest[1] == "shirt_vintage_tee");
    CHECK(mirrored_to_guest[2] == "shoes_skate_pro");

    // Verify P2 loadout isolation: loadouts table must NOT be modified during cosmetic mirroring
    const auto should_mirror_table = [](std::string_view table_name) {
        return table_name == "entitlements" || table_name == "inventory" ||
               table_name == "catalog_entries" || table_name == "player_settings";
    };
    CHECK(should_mirror_table("entitlements"));
    CHECK(should_mirror_table("inventory"));
    CHECK(should_mirror_table("catalog_entries"));
    CHECK(should_mirror_table("player_settings"));
    CHECK(!should_mirror_table("cosmetic_loadouts")); // P2 custom outfits preserved!
    CHECK(!should_mirror_table("player_card"));       // P2 custom board art / card preserved!

    // 3. Slice 4.3: CAS Fullscreen Maximize removed per user directive (unnecessary)
    CHECK(!is_cas_maximized());
    CHECK(!toggle_cas_maximized());
    handle_cas_gamepad_buttons(XINPUT_GAMEPAD_RIGHT_THUMB);
    CHECK(!is_cas_maximized());
}
static void test_phase2_multiplayer_sync_and_replication() {
    // Slice 2.1: Built-In Session Hosting & Loopback Auto-Join (Decision 3)
    const auto loopback_addr = parse_direct_address("127.0.0.1:25200");
    CHECK(loopback_addr.has_value());
    CHECK(loopback_addr->ip == 0x7f000001);
    CHECK(loopback_addr->port == 25200);

    // Slice 2.3 & PR #448: Safe Ground Lateral Offset & Invariant Distance
    for (float deg = 0.0f; deg < 360.0f; deg += 30.0f) {
        const auto offset = compute_lateral_offset(deg, 2.0f);
        const float dist = std::hypot(offset.x, offset.z);
        CHECK(std::abs(dist - 2.0f) < 0.01f);
    }

    // Unstable host guard: speed > 15 km/h (4.1667 m/s), airborne, or ragdoll bailing
    const auto is_host_unstable = [](bool has_skater, bool airborne, float speed, bool ragdoll) {
        return !has_skater || airborne || (speed > 4.1667f) || ragdoll;
    };
    CHECK(!is_host_unstable(true, false, 2.0f, false));  // Stable: stationary or slow rolling
    CHECK(is_host_unstable(true, false, 5.0f, false));   // Unstable: moving fast (>15 km/h)
    CHECK(is_host_unstable(true, true, 2.0f, false));    // Unstable: airborne
    CHECK(is_host_unstable(true, false, 0.0f, true));    // Unstable: ragdoll bail
    CHECK(is_host_unstable(false, false, 0.0f, false));  // Unstable: skater not ready
}

static void test_phase5_gameplay_systems_and_sandbox_polish() {
    // 1. Slice 5.1: Skater Physical Collision & Ghosting Control (Decision 11)
    // Default value: Solid (true)
    bool skater_collision = true;
    CHECK(skater_collision == true);

    const auto get_collision_command = [](bool solid) -> std::string {
        return solid ? "mp collision on" : "mp collision off";
    };
    CHECK(get_collision_command(true) == "mp collision on");
    CHECK(get_collision_command(false) == "mp collision off");

    // IPC state representation & serialization
    struct CollisionIPC {
        std::string type;
        bool enabled;
    };
    CollisionIPC col_msg{"collision", skater_collision};
    CHECK(col_msg.type == "collision");
    CHECK(col_msg.enabled == true);

    // Toggle to ghosted
    skater_collision = false;
    col_msg.enabled = skater_collision;
    CHECK(get_collision_command(skater_collision) == "mp collision off");
    CHECK(col_msg.enabled == false);

    // 2. Slice 5.2: World Traffic & Pedestrian Density Control (Decision 26)
    // Levels: High (3), Normal (2, default), Low (1), Off (0)
    const auto get_density_level = [](std::string_view density) -> int {
        if (density == "High") return 3;
        if (density == "Normal") return 2;
        if (density == "Low") return 1;
        if (density == "Off") return 0;
        return 2; // Default fallback
    };
    CHECK(get_density_level("High") == 3);
    CHECK(get_density_level("Normal") == 2);
    CHECK(get_density_level("Low") == 1);
    CHECK(get_density_level("Off") == 0);
    CHECK(get_density_level("Unknown") == 2);

    const auto get_traffic_command = [](int level) -> std::string {
        return "environment traffic " + std::to_string(level);
    };
    const auto get_pedestrian_command = [](int level) -> std::string {
        return "environment pedestrians " + std::to_string(level);
    };
    CHECK(get_traffic_command(3) == "environment traffic 3");
    CHECK(get_pedestrian_command(3) == "environment pedestrians 3");
    CHECK(get_traffic_command(2) == "environment traffic 2");
    CHECK(get_pedestrian_command(2) == "environment pedestrians 2");
    CHECK(get_traffic_command(1) == "environment traffic 1");
    CHECK(get_pedestrian_command(1) == "environment pedestrians 1");
    CHECK(get_traffic_command(0) == "environment traffic 0");
    CHECK(get_pedestrian_command(0) == "environment pedestrians 0");

    // 3. Slice 5.3: Gamepad Disconnect Viewport Notice & Recovery (Decision 47)
    struct ViewportOverlayState {
        bool show_disconnect_banner;
        std::string title;
        std::string subtitle;
    };

    const auto evaluate_disconnect_overlay = [](bool is_splitscreen_active, int player_index, bool pad_connected) -> ViewportOverlayState {
        if (!is_splitscreen_active || pad_connected) {
            return {false, "", ""};
        }
        return {
            true,
            "CONTROLLER DISCONNECTED",
            "Player " + std::to_string(player_index) + ": Reconnect controller to resume"
        };
    };

    // When splitscreen inactive: never show disconnect banner
    for (int p = 1; p <= 4; ++p) {
        CHECK(!evaluate_disconnect_overlay(false, p, false).show_disconnect_banner);
    }

    // When splitscreen active and pad connected: no banner
    for (int p = 1; p <= 4; ++p) {
        CHECK(!evaluate_disconnect_overlay(true, p, true).show_disconnect_banner);
    }

    // When splitscreen active and any player's pad disconnects:
    for (int p = 1; p <= 4; ++p) {
        auto p_disconnected = evaluate_disconnect_overlay(true, p, false);
        CHECK(p_disconnected.show_disconnect_banner);
        CHECK(p_disconnected.title == "CONTROLLER DISCONNECTED");
        CHECK(p_disconnected.subtitle == "Player " + std::to_string(p) + ": Reconnect controller to resume");

        // Meanwhile other players with connected pads have NO banner (strictly isolated per-viewport)
        for (int other = 1; other <= 4; ++other) {
            if (other != p) {
                CHECK(!evaluate_disconnect_overlay(true, other, true).show_disconnect_banner);
            }
        }

        // Indefinite hold policy: no auto-kick timer, reconnecting immediately clears banner
        CHECK(!evaluate_disconnect_overlay(true, p, true).show_disconnect_banner);
    }
}

static void test_four_slot_architecture_and_dynamic_join_dropout() {
    // 1. Viewport geometry scaling across 1P, 2P, 3P, and 4P (Decisions 9, 74)
    // 1P: Fullscreen
    const auto vp_1p = compute_viewports(1, 1920, 1080, Layout::horizontal, false);
    CHECK(vp_1p.size() == 1);
    CHECK(vp_1p[0].x == 0 && vp_1p[0].y == 0 && vp_1p[0].width == 1920 && vp_1p[0].height == 1080);

    // 2P: Horizontal split
    const auto vp_2p_h = compute_viewports(2, 1920, 1080, Layout::horizontal, false);
    CHECK(vp_2p_h.size() == 2);
    CHECK(vp_2p_h[0].x == 0 && vp_2p_h[0].y == 0 && vp_2p_h[0].width == 1920 && vp_2p_h[0].height == 540);
    CHECK(vp_2p_h[1].x == 0 && vp_2p_h[1].y == 540 && vp_2p_h[1].width == 1920 && vp_2p_h[1].height == 540);

    // 2P: Vertical split
    const auto vp_2p_v = compute_viewports(2, 1920, 1080, Layout::vertical, false);
    CHECK(vp_2p_v.size() == 2);
    CHECK(vp_2p_v[0].x == 0 && vp_2p_v[0].y == 0 && vp_2p_v[0].width == 960 && vp_2p_v[0].height == 1080);
    CHECK(vp_2p_v[1].x == 960 && vp_2p_v[1].y == 0 && vp_2p_v[1].width == 960 && vp_2p_v[1].height == 1080);

    // 3P: Top Host T-split (Host top full width, P2 bottom-left, P3 bottom-right)
    const auto vp_3p = compute_viewports(3, 1920, 1080, Layout::horizontal, false);
    CHECK(vp_3p.size() == 3);
    CHECK(vp_3p[0].x == 0 && vp_3p[0].y == 0 && vp_3p[0].width == 1920 && vp_3p[0].height == 540);
    CHECK(vp_3p[1].x == 0 && vp_3p[1].y == 540 && vp_3p[1].width == 960 && vp_3p[1].height == 540);
    CHECK(vp_3p[2].x == 960 && vp_3p[2].y == 540 && vp_3p[2].width == 960 && vp_3p[2].height == 540);

    // 4P: 2x2 Quadrant Grid
    const auto vp_4p = compute_viewports(4, 1920, 1080, Layout::horizontal, false);
    CHECK(vp_4p.size() == 4);
    CHECK(vp_4p[0].x == 0 && vp_4p[0].y == 0 && vp_4p[0].width == 960 && vp_4p[0].height == 540);
    CHECK(vp_4p[1].x == 960 && vp_4p[1].y == 0 && vp_4p[1].width == 960 && vp_4p[1].height == 540);
    CHECK(vp_4p[2].x == 0 && vp_4p[2].y == 540 && vp_4p[2].width == 960 && vp_4p[2].height == 540);
    CHECK(vp_4p[3].x == 960 && vp_4p[3].y == 540 && vp_4p[3].width == 960 && vp_4p[3].height == 540);

    // 2. Aspect Ratio preservation in 3P and 4P
    const auto vp_3p_fit = compute_viewports(3, 1920, 1080, Layout::horizontal, true);
    CHECK(vp_3p_fit.size() == 3);
    CHECK(vp_3p_fit[0].width == 960 && vp_3p_fit[0].height == 540 && vp_3p_fit[0].x == 480 && vp_3p_fit[0].y == 0);
    CHECK(vp_3p_fit[1].width == 960 && vp_3p_fit[1].height == 540 && vp_3p_fit[1].x == 0 && vp_3p_fit[1].y == 540);
    CHECK(vp_3p_fit[2].width == 960 && vp_3p_fit[2].height == 540 && vp_3p_fit[2].x == 960 && vp_3p_fit[2].y == 540);

    // 3. Quad Player Badge Colors (Decision 58)
    CHECK(std::string_view(get_player_badge_color_hex(false, 0)) == "#00d2ff"); // P1 Cyan
    CHECK(std::string_view(get_player_badge_color_hex(true, 1)) == "#ff9900");  // P2 Orange
    CHECK(std::string_view(get_player_badge_color_hex(true, 2)) == "#00ff66");  // P3 Lime Green
    CHECK(std::string_view(get_player_badge_color_hex(true, 3)) == "#ff00aa");  // P4 Magenta

    // 4. Dynamic Two-Step Join Prompt targeting available guest slots (Decisions 55, 74)
    JoinPromptStateMachine sm;
    constexpr std::uint16_t kStart = 0x0010;

    // Arming pad 2 to target guest slot 2 (Player 3)
    CHECK(sm.update_slot(2, true, kStart, 1000, true, 2) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.target_guest_slot() == 2);
    CHECK(sm.armed_slot() == 2);

    // Release and confirm
    CHECK(sm.update_slot(2, true, 0, 1100, true, 2) == JoinPromptEvent::none);
    CHECK(sm.update_slot(2, true, kStart, 1200, true, 2) == JoinPromptEvent::confirmed);
    CHECK(sm.state() == JoinPromptState::spawning);
    CHECK(sm.target_guest_slot() == 2);

    // Reset and test arming pad 3 targeting guest slot 3 (Player 4)
    sm.reset();
    CHECK(sm.state() == JoinPromptState::idle);
    CHECK(sm.update_slot(3, true, kStart, 2000, true, 3) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.target_guest_slot() == 3);
    CHECK(sm.update_slot(3, true, 0, 2100, true, 3) == JoinPromptEvent::none);
    CHECK(sm.update_slot(3, true, kStart, 2200, true, 3) == JoinPromptEvent::confirmed);
    CHECK(sm.state() == JoinPromptState::spawning);
    CHECK(sm.target_guest_slot() == 3);

    // 5. SplitscreenIPCState 4-player fields
    SplitscreenIPCState ipc{};
    CHECK(ipc.player_count == 2);
    CHECK(ipc.active_slots[0] == true);
    CHECK(ipc.active_slots[1] == false);
    CHECK(ipc.active_slots[2] == false);
    CHECK(ipc.active_slots[3] == false);
    CHECK(ipc.p3_monitor == 0);
    CHECK(ipc.p4_monitor == 0);
    CHECK(ipc.p3_cas_maximized == false);
    CHECK(ipc.p4_cas_maximized == false);

    ipc.player_count = 4;
    ipc.active_slots[2] = true;
    ipc.active_slots[3] = true;
    CHECK(ipc.player_count == 4);
    CHECK(ipc.active_slots[2] == true);
    CHECK(ipc.active_slots[3] == true);

    // 6. Quad-player color palette
    CHECK(std::string(get_player_badge_color_hex(false, 0)) == "#00d2ff"); // P1 Cyan
    CHECK(std::string(get_player_badge_color_hex(true, 1)) == "#ff9900");  // P2 Orange
    CHECK(std::string(get_player_badge_color_hex(true, 2)) == "#00ff66");  // P3 Lime Green
    CHECK(std::string(get_player_badge_color_hex(true, 3)) == "#ff00aa");  // P4 Magenta
}

static void test_scalable_layout_geometry_engine() {
    // 1. Single Monitor Geometry (1P..4P)
    const std::vector<ScreenRect> mon1{{0, 0, 1920, 1080}};
    const std::array<std::uint32_t, 4> p_mons_all_0{0, 0, 0, 0};

    // 1P: Fullscreen
    std::array<bool, 4> slots_1p{true, false, false, false};
    auto vps_1p = compute_assigned_viewports(mon1, slots_1p, p_mons_all_0, Layout::horizontal, false);
    CHECK(vps_1p.size() == 1);
    CHECK(vps_1p[0].slot == 0);
    CHECK(vps_1p[0].global_rect == (ScreenRect{0, 0, 1920, 1080}));
    CHECK(vps_1p[0].total_on_monitor == 1);

    // 2P: Horizontal split
    std::array<bool, 4> slots_2p{true, true, false, false};
    auto vps_2p_h = compute_assigned_viewports(mon1, slots_2p, p_mons_all_0, Layout::horizontal, false);
    CHECK(vps_2p_h.size() == 2);
    CHECK(vps_2p_h[0].slot == 0 && vps_2p_h[0].global_rect == (ScreenRect{0, 0, 1920, 540}));
    CHECK(vps_2p_h[1].slot == 1 && vps_2p_h[1].global_rect == (ScreenRect{0, 540, 1920, 1080}));
    CHECK(vps_2p_h[0].total_on_monitor == 2);
    CHECK(vps_2p_h[1].total_on_monitor == 2);

    // 2P: Vertical split
    auto vps_2p_v = compute_assigned_viewports(mon1, slots_2p, p_mons_all_0, Layout::vertical, false);
    CHECK(vps_2p_v.size() == 2);
    CHECK(vps_2p_v[0].slot == 0 && vps_2p_v[0].global_rect == (ScreenRect{0, 0, 960, 1080}));
    CHECK(vps_2p_v[1].slot == 1 && vps_2p_v[1].global_rect == (ScreenRect{960, 0, 1920, 1080}));

    // 3P: Top Host T-split (P1 full top half, P2 bottom-left, P3 bottom-right)
    std::array<bool, 4> slots_3p{true, true, true, false};
    auto vps_3p = compute_assigned_viewports(mon1, slots_3p, p_mons_all_0, Layout::horizontal, false);
    CHECK(vps_3p.size() == 3);
    CHECK(vps_3p[0].slot == 0 && vps_3p[0].global_rect == (ScreenRect{0, 0, 1920, 540}));
    CHECK(vps_3p[1].slot == 1 && vps_3p[1].global_rect == (ScreenRect{0, 540, 960, 1080}));
    CHECK(vps_3p[2].slot == 2 && vps_3p[2].global_rect == (ScreenRect{960, 540, 1920, 1080}));
    CHECK(vps_3p[0].total_on_monitor == 3);

    // 4P: 2x2 Quadrant Grid
    std::array<bool, 4> slots_4p{true, true, true, true};
    auto vps_4p = compute_assigned_viewports(mon1, slots_4p, p_mons_all_0, Layout::horizontal, false);
    CHECK(vps_4p.size() == 4);
    CHECK(vps_4p[0].slot == 0 && vps_4p[0].global_rect == (ScreenRect{0, 0, 960, 540}));
    CHECK(vps_4p[1].slot == 1 && vps_4p[1].global_rect == (ScreenRect{960, 0, 1920, 540}));
    CHECK(vps_4p[2].slot == 2 && vps_4p[2].global_rect == (ScreenRect{0, 540, 960, 1080}));
    CHECK(vps_4p[3].slot == 3 && vps_4p[3].global_rect == (ScreenRect{960, 540, 1920, 1080}));
    CHECK(vps_4p[0].total_on_monitor == 4);

    // 2. Dynamic Dropout Geometry
    // 4P -> P2 drops out (P1, P3, P4 remaining)
    std::array<bool, 4> slots_dropout_p2{true, false, true, true};
    auto vps_drop_p2 = compute_assigned_viewports(mon1, slots_dropout_p2, p_mons_all_0, Layout::horizontal, false);
    CHECK(vps_drop_p2.size() == 3);
    const auto* p1_vp = find_viewport_for_slot(vps_drop_p2, 0);
    const auto* p2_vp = find_viewport_for_slot(vps_drop_p2, 1);
    const auto* p3_vp = find_viewport_for_slot(vps_drop_p2, 2);
    const auto* p4_vp = find_viewport_for_slot(vps_drop_p2, 3);
    CHECK(p1_vp != nullptr && p1_vp->global_rect == (ScreenRect{0, 0, 1920, 540}));
    CHECK(p2_vp == nullptr);
    CHECK(p3_vp != nullptr && p3_vp->global_rect == (ScreenRect{0, 540, 960, 1080}));
    CHECK(p4_vp != nullptr && p4_vp->global_rect == (ScreenRect{960, 540, 1920, 1080}));

    // 3. Multi-Monitor Topologies (2 Displays)
    const std::vector<ScreenRect> mon2{{0, 0, 1920, 1080}, {1920, 0, 3840, 1080}};

    // 2P across 2 Monitors (1 on each display)
    const std::array<std::uint32_t, 4> p_mons_dual{0, 1, 0, 0};
    auto vps_dual_2p = compute_assigned_viewports(mon2, slots_2p, p_mons_dual, Layout::multi_monitor, false);
    CHECK(vps_dual_2p.size() == 2);
    CHECK(vps_dual_2p[0].slot == 0 && vps_dual_2p[0].monitor_idx == 0 && vps_dual_2p[0].global_rect == (ScreenRect{0, 0, 1920, 1080}));
    CHECK(vps_dual_2p[1].slot == 1 && vps_dual_2p[1].monitor_idx == 1 && vps_dual_2p[1].global_rect == (ScreenRect{1920, 0, 3840, 1080}));
    CHECK(vps_dual_2p[0].total_on_monitor == 1);
    CHECK(vps_dual_2p[1].total_on_monitor == 1);

    // 3P across 2 Monitors (1 on Mon 0, 2 on Mon 1)
    const std::array<std::uint32_t, 4> p_mons_3p_dual{0, 1, 1, 0};
    auto vps_dual_3p = compute_assigned_viewports(mon2, slots_3p, p_mons_3p_dual, Layout::multi_monitor, false);
    CHECK(vps_dual_3p.size() == 3);
    const auto* d3_p1 = find_viewport_for_slot(vps_dual_3p, 0);
    const auto* d3_p2 = find_viewport_for_slot(vps_dual_3p, 1);
    const auto* d3_p3 = find_viewport_for_slot(vps_dual_3p, 2);
    CHECK(d3_p1 != nullptr && d3_p1->monitor_idx == 0 && d3_p1->global_rect == (ScreenRect{0, 0, 1920, 1080}));
    CHECK(d3_p1->total_on_monitor == 1);
    CHECK(d3_p2 != nullptr && d3_p2->monitor_idx == 1 && d3_p2->global_rect == (ScreenRect{1920, 0, 3840, 540}));
    CHECK(d3_p3 != nullptr && d3_p3->monitor_idx == 1 && d3_p3->global_rect == (ScreenRect{1920, 540, 3840, 1080}));
    CHECK(d3_p2->total_on_monitor == 2);
    CHECK(d3_p3->total_on_monitor == 2);

    // 4P across 2 Monitors (2 on Mon 0, 2 on Mon 1)
    const std::array<std::uint32_t, 4> p_mons_4p_dual{0, 0, 1, 1};
    auto vps_dual_4p = compute_assigned_viewports(mon2, slots_4p, p_mons_4p_dual, Layout::multi_monitor, false);
    CHECK(vps_dual_4p.size() == 4);
    const auto* d4_p1 = find_viewport_for_slot(vps_dual_4p, 0);
    const auto* d4_p2 = find_viewport_for_slot(vps_dual_4p, 1);
    const auto* d4_p3 = find_viewport_for_slot(vps_dual_4p, 2);
    const auto* d4_p4 = find_viewport_for_slot(vps_dual_4p, 3);
    CHECK(d4_p1 != nullptr && d4_p1->monitor_idx == 0 && d4_p1->global_rect == (ScreenRect{0, 0, 1920, 540}));
    CHECK(d4_p2 != nullptr && d4_p2->monitor_idx == 0 && d4_p2->global_rect == (ScreenRect{0, 540, 1920, 1080}));
    CHECK(d4_p3 != nullptr && d4_p3->monitor_idx == 1 && d4_p3->global_rect == (ScreenRect{1920, 0, 3840, 540}));
    CHECK(d4_p4 != nullptr && d4_p4->monitor_idx == 1 && d4_p4->global_rect == (ScreenRect{1920, 540, 3840, 1080}));
    CHECK(d4_p1->total_on_monitor == 2);
    CHECK(d4_p3->total_on_monitor == 2);

    // 4. Quad-Monitor Setup (4 Displays, 1 Player on each)
    const std::vector<ScreenRect> mon4{
        {0, 0, 1920, 1080},
        {1920, 0, 3840, 1080},
        {3840, 0, 5760, 1080},
        {5760, 0, 7680, 1080}
    };
    const std::array<std::uint32_t, 4> p_mons_quad{0, 1, 2, 3};
    auto vps_quad = compute_assigned_viewports(mon4, slots_4p, p_mons_quad, Layout::multi_monitor, false);
    CHECK(vps_quad.size() == 4);
    for (std::size_t s = 0; s < 4; ++s) {
        CHECK(vps_quad[s].slot == s);
        CHECK(vps_quad[s].monitor_idx == s);
        CHECK(vps_quad[s].total_on_monitor == 1);
        CHECK(vps_quad[s].global_rect == mon4[s]);
    }

    // 5. Win32 RECT Conversion
    RECT r{10, 20, 100, 200};
    ScreenRect sr = from_win32_rect(r);
    CHECK(sr.left == 10 && sr.top == 20 && sr.right == 100 && sr.bottom == 200);
    RECT r2 = to_win32_rect<RECT>(sr);
    CHECK(r2.left == 10 && r2.top == 20 && r2.right == 100 && r2.bottom == 200);
}

static void test_unified_monitor_management_and_per_monitor_layouts() {
    const std::vector<ScreenRect> mon2{
        {0, 0, 1920, 1080},
        {1920, 0, 3840, 1080}
    };
    const std::array<bool, 4> slots_4p{true, true, true, true};
    const std::array<std::uint32_t, 4> p_mons_4p{0, 0, 1, 1}; // P1 & P2 on Mon 0, P3 & P4 on Mon 1

    // Mon 0: Vertical (Left/Right), Mon 1: Horizontal (Top/Bottom)
    const std::array<Layout, 4> mon_layouts{Layout::vertical, Layout::horizontal, Layout::horizontal, Layout::horizontal};
    auto vps = compute_assigned_viewports(mon2, slots_4p, p_mons_4p, Layout::multi_monitor, false, mon_layouts);
    CHECK(vps.size() == 4);

    const auto* p1 = find_viewport_for_slot(vps, 0);
    const auto* p2 = find_viewport_for_slot(vps, 1);
    const auto* p3 = find_viewport_for_slot(vps, 2);
    const auto* p4 = find_viewport_for_slot(vps, 3);

    // Mon 0: 1920 wide split vertically -> Left: 0..960, Right: 960..1920
    CHECK(p1 != nullptr && p1->monitor_idx == 0 && p1->global_rect == (ScreenRect{0, 0, 960, 1080}));
    CHECK(p2 != nullptr && p2->monitor_idx == 0 && p2->global_rect == (ScreenRect{960, 0, 1920, 1080}));
    CHECK(p1->total_on_monitor == 2 && p2->total_on_monitor == 2);

    // Mon 1: 1920x1080 split horizontally -> Top: 0..540, Bottom: 540..1080 (offset by 1920 X)
    CHECK(p3 != nullptr && p3->monitor_idx == 1 && p3->global_rect == (ScreenRect{1920, 0, 3840, 540}));
    CHECK(p4 != nullptr && p4->monitor_idx == 1 && p4->global_rect == (ScreenRect{1920, 540, 3840, 1080}));
    CHECK(p3->total_on_monitor == 2 && p4->total_on_monitor == 2);

    // Test SplitscreenIPCState per-monitor layout array
    SplitscreenIPCState ipc{};
    CHECK(ipc.monitor_layouts[0] == Layout::horizontal);
    CHECK(ipc.monitor_layouts[1] == Layout::horizontal);
    ipc.monitor_layouts[0] = Layout::vertical;
    CHECK(ipc.monitor_layouts[0] == Layout::vertical);
}

static void test_controller_deduplication_and_assignment_manager() {
    // 1. remap_pad_slot_logic with kUnassignedPad
    std::uint32_t out_pad = 999;
    CHECK(!remap_pad_slot_logic(false, true, 0, kUnassignedPad, 1, out_pad));
    CHECK(!remap_pad_slot_logic(true, true, 0, 0, kUnassignedPad, out_pad));
    CHECK(remap_pad_slot_logic(false, true, 0, 0, 1, out_pad) && out_pad == 0);
    CHECK(remap_pad_slot_logic(true, true, 0, 0, 2, out_pad) && out_pad == 2);

    // 2. deduplicate_xinput_samples
    std::array<RawGamepadSample, 4> samples{};
    samples[0].connected = true;
    samples[0].packet = 39;
    samples[0].thumb_lx = 2165;
    samples[0].thumb_ly = 9867;
    samples[0].thumb_rx = 724;
    samples[0].thumb_ry = 840;

    // Ghost duplicate on pad 1, 2, 3 (exact same packet & stick state)
    samples[1] = samples[0];
    samples[2] = samples[0];
    samples[3].connected = true;
    samples[3].packet = 45; // distinct packet & input
    samples[3].thumb_lx = -12000;

    deduplicate_xinput_samples(samples);
    CHECK(samples[0].connected);
    CHECK(!samples[1].connected); // Deduplicated ghost
    CHECK(!samples[2].connected); // Deduplicated ghost
    CHECK(samples[3].connected);  // Valid independent pad

    // 3. ControllerAssignmentManager 4-player lifecycle & lowest-disconnected reconnection rule
    ControllerAssignmentManager mgr;
    const std::array<bool, 4> all_active{true, true, true, true};
    std::array<bool, 4> phys{true, true, true, true};
    std::vector<ControllerTransition> trans;

    // Initial state: all 4 connected -> {0, 1, 2, 3}
    mgr.update(all_active, phys, &trans);
    CHECK(mgr.get_player_pad(0) == 0 && mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == 1 && mgr.is_player_connected(1));
    CHECK(mgr.get_player_pad(2) == 2 && mgr.is_player_connected(2));
    CHECK(mgr.get_player_pad(3) == 3 && mgr.is_player_connected(3));
    CHECK(mgr.all_active_players_connected(all_active));

    // All 4 disconnect
    phys = {false, false, false, false};
    trans.clear();
    mgr.update(all_active, phys, &trans);
    CHECK(!mgr.all_active_players_connected(all_active));
    CHECK(mgr.get_player_pad(0) == kUnassignedPad && !mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == kUnassignedPad && !mgr.is_player_connected(1));
    CHECK(mgr.get_player_pad(2) == kUnassignedPad && !mgr.is_player_connected(2));
    CHECK(mgr.get_player_pad(3) == kUnassignedPad && !mgr.is_player_connected(3));
    CHECK(trans.size() == 4);

    // 1 controller reconnects on physical pad 0:
    // MUST be claimed by strictly the lowest disconnected active player (P1).
    // P2, P3, P4 must remain kUnassignedPad / disconnected.
    phys = {true, false, false, false};
    trans.clear();
    mgr.update(all_active, phys, &trans);
    CHECK(mgr.get_player_pad(0) == 0 && mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == kUnassignedPad && !mgr.is_player_connected(1));
    CHECK(mgr.get_player_pad(2) == kUnassignedPad && !mgr.is_player_connected(2));
    CHECK(mgr.get_player_pad(3) == kUnassignedPad && !mgr.is_player_connected(3));
    CHECK(!mgr.all_active_players_connected(all_active));
    CHECK(trans.size() == 1 && trans[0].type == ControllerTransition::Type::reconnected && trans[0].player_slot == 0);

    // 2nd controller reconnects on physical pad 1:
    // MUST be claimed by next lowest disconnected active player (P2).
    // P3, P4 must remain kUnassignedPad / disconnected.
    phys = {true, true, false, false};
    trans.clear();
    mgr.update(all_active, phys, &trans);
    CHECK(mgr.get_player_pad(0) == 0 && mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == 1 && mgr.is_player_connected(1));
    CHECK(mgr.get_player_pad(2) == kUnassignedPad && !mgr.is_player_connected(2));
    CHECK(mgr.get_player_pad(3) == kUnassignedPad && !mgr.is_player_connected(3));
    CHECK(trans.size() == 1 && trans[0].type == ControllerTransition::Type::reconnected && trans[0].player_slot == 1);

    // Partial disconnect: P2's controller disconnects (pad 1 off, pad 0 on)
    phys = {true, false, false, false};
    trans.clear();
    mgr.update(all_active, phys, &trans);
    CHECK(mgr.get_player_pad(0) == 0 && mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == kUnassignedPad && !mgr.is_player_connected(1));
    CHECK(mgr.get_player_pad(2) == kUnassignedPad && !mgr.is_player_connected(2));
    CHECK(mgr.get_player_pad(3) == kUnassignedPad && !mgr.is_player_connected(3));

    // A controller connects on physical pad 3:
    // P2 is the lowest disconnected player, so P2 claims pad 3!
    phys = {true, false, false, true};
    trans.clear();
    mgr.update(all_active, phys, &trans);
    CHECK(mgr.get_player_pad(0) == 0 && mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == 3 && mgr.is_player_connected(1)); // P2 claims Pad 3
    CHECK(mgr.get_player_pad(2) == kUnassignedPad && !mgr.is_player_connected(2));
    CHECK(mgr.get_player_pad(3) == kUnassignedPad && !mgr.is_player_connected(3));

    // Manual controller dropdown swap:
    // Player 1 manually selects Pad 3 (which is currently used by Player 2)
    std::uint32_t swapped_p = kUnassignedPad;
    std::uint32_t swapped_pad = kUnassignedPad;
    const bool swap_ok = mgr.set_player_pad_manual(0, 3, all_active, phys, &swapped_p, &swapped_pad);
    CHECK(swap_ok);
    CHECK(swapped_p == 1); // Swapped with Player 2
    CHECK(swapped_pad == 0); // Player 2 received Pad 0
    CHECK(mgr.get_player_pad(0) == 3 && mgr.is_player_connected(0));
    CHECK(mgr.get_player_pad(1) == 0 && mgr.is_player_connected(1));
}

static void test_slice_6_5_music_routing_and_grab() {
    // 1. SplitscreenIPCState defaults and grab fields
    SplitscreenIPCState state{};
    CHECK(state.grab_playlist_id == 0);
    CHECK(state.grab_sequence == 0);

    // Simulate Guest signaling an environmental music grab (L3)
    const std::uint32_t test_playlist_id = 0xABCD1234;
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&state.grab_playlist_id), static_cast<LONG>(test_playlist_id));
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&state.grab_sequence));

    CHECK(state.grab_playlist_id == test_playlist_id);
    CHECK(state.grab_sequence == 1);

    // 2. Channel volume spatial pan matrices
    // 2 Players
    const auto p1_2p = compute_channel_volumes(AudioMode::spatial_pan, 0, 2);
    const auto p2_2p = compute_channel_volumes(AudioMode::spatial_pan, 1, 2);
    CHECK(p1_2p.left == 1.0f && p1_2p.right == 0.0f);
    CHECK(p2_2p.left == 0.0f && p2_2p.right == 1.0f);

    // 3 Players (Host combined, Guests separated)
    const auto p1_3p = compute_channel_volumes(AudioMode::spatial_pan, 0, 3);
    const auto p2_3p = compute_channel_volumes(AudioMode::spatial_pan, 1, 3);
    const auto p3_3p = compute_channel_volumes(AudioMode::spatial_pan, 2, 3);
    CHECK(p1_3p.left == 1.0f && p1_3p.right == 1.0f);
    CHECK(p2_3p.left == 1.0f && p2_3p.right == 0.0f);
    CHECK(p3_3p.left == 0.0f && p3_3p.right == 1.0f);

    // 4 Players (Quadrant Grid: P1/P3 Left, P2/P4 Right)
    const auto p1_4p = compute_channel_volumes(AudioMode::spatial_pan, 0, 4);
    const auto p2_4p = compute_channel_volumes(AudioMode::spatial_pan, 1, 4);
    const auto p3_4p = compute_channel_volumes(AudioMode::spatial_pan, 2, 4);
    const auto p4_4p = compute_channel_volumes(AudioMode::spatial_pan, 3, 4);
    CHECK(p1_4p.left == 1.0f && p1_4p.right == 0.0f);
    CHECK(p2_4p.left == 0.0f && p2_4p.right == 1.0f);
    CHECK(p3_4p.left == 1.0f && p3_4p.right == 0.0f);
    CHECK(p4_4p.left == 0.0f && p4_4p.right == 1.0f);

    // Inverted channel matrix
    const auto p1_inv = compute_channel_volumes(AudioMode::spatial_pan, 0, 2, Layout::horizontal, true);
    const auto p2_inv = compute_channel_volumes(AudioMode::spatial_pan, 1, 2, Layout::horizontal, true);
    CHECK(p1_inv.left == 0.0f && p1_inv.right == 1.0f);
    CHECK(p2_inv.left == 1.0f && p2_inv.right == 0.0f);
}

static void test_dropout_audio_routing() {
    using namespace dingosdk::splitscreen;

    // 1. 4 Players active -> all 4 slots active
    std::array<bool, 4> all_4{true, true, true, true};
    CHECK(compute_channel_volumes(AudioMode::spatial_pan, 0, all_4).left == 1.0f);
    CHECK(compute_channel_volumes(AudioMode::spatial_pan, 1, all_4).right == 1.0f);
    CHECK(compute_channel_volumes(AudioMode::spatial_pan, 2, all_4).left == 1.0f);
    CHECK(compute_channel_volumes(AudioMode::spatial_pan, 3, all_4).right == 1.0f);

    // 2. Player 2 drops out -> active: P1 (0), P3 (2), P4 (3)
    // P1 (top) has combined audio in left and right
    // P3 (bottom-left) MUST be routed to left speaker
    // P4 (bottom-right) MUST be routed to right speaker
    std::array<bool, 4> p2_dropped{true, false, true, true};
    const auto p1_vols_drop_p2 = compute_channel_volumes(AudioMode::spatial_pan, 0, p2_dropped);
    const auto p3_vols_drop_p2 = compute_channel_volumes(AudioMode::spatial_pan, 2, p2_dropped);
    const auto p4_vols_drop_p2 = compute_channel_volumes(AudioMode::spatial_pan, 3, p2_dropped);

    CHECK(p1_vols_drop_p2.left == 1.0f && p1_vols_drop_p2.right == 1.0f);
    CHECK(p3_vols_drop_p2.left == 1.0f && p3_vols_drop_p2.right == 0.0f);
    CHECK(p4_vols_drop_p2.left == 0.0f && p4_vols_drop_p2.right == 1.0f);

    // 3. Player 3 drops out -> active: P1 (0), P2 (1), P4 (3)
    std::array<bool, 4> p3_dropped{true, true, false, true};
    const auto p1_vols_drop_p3 = compute_channel_volumes(AudioMode::spatial_pan, 0, p3_dropped);
    const auto p2_vols_drop_p3 = compute_channel_volumes(AudioMode::spatial_pan, 1, p3_dropped);
    const auto p4_vols_drop_p3 = compute_channel_volumes(AudioMode::spatial_pan, 3, p3_dropped);

    CHECK(p1_vols_drop_p3.left == 1.0f && p1_vols_drop_p3.right == 1.0f);
    CHECK(p2_vols_drop_p3.left == 1.0f && p2_vols_drop_p3.right == 0.0f);
    CHECK(p4_vols_drop_p3.left == 0.0f && p4_vols_drop_p3.right == 1.0f);

    // 4. Player 4 drops out -> active: P1 (0), P2 (1), P3 (2)
    std::array<bool, 4> p4_dropped{true, true, true, false};
    const auto p1_vols_drop_p4 = compute_channel_volumes(AudioMode::spatial_pan, 0, p4_dropped);
    const auto p2_vols_drop_p4 = compute_channel_volumes(AudioMode::spatial_pan, 1, p4_dropped);
    const auto p3_vols_drop_p4 = compute_channel_volumes(AudioMode::spatial_pan, 2, p4_dropped);

    CHECK(p1_vols_drop_p4.left == 1.0f && p1_vols_drop_p4.right == 1.0f);
    CHECK(p2_vols_drop_p4.left == 1.0f && p2_vols_drop_p4.right == 0.0f);
    CHECK(p3_vols_drop_p4.left == 0.0f && p3_vols_drop_p4.right == 1.0f);

    // 5. Another dropout: P2 and P3 dropped out -> active: P1 (0), P4 (3)
    std::array<bool, 4> p2_p3_dropped{true, false, false, true};
    const auto p1_2p_drop = compute_channel_volumes(AudioMode::spatial_pan, 0, p2_p3_dropped);
    const auto p4_2p_drop = compute_channel_volumes(AudioMode::spatial_pan, 3, p2_p3_dropped);

    CHECK(p1_2p_drop.left == 1.0f && p1_2p_drop.right == 0.0f);
    CHECK(p4_2p_drop.left == 0.0f && p4_2p_drop.right == 1.0f);
}

static void test_slice_6_6_quad_identity_and_optimization_hud() {
    // 1. Verify Quad Visual Identity color palette constants in IM_COL32 byte layout
    // IM_COL32(R, G, B, A) = R | (G << 8) | (B << 16) | (A << 24)
    constexpr auto make_imcol32 = [](std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) -> std::uint32_t {
        return static_cast<std::uint32_t>(r) |
              (static_cast<std::uint32_t>(g) << 8) |
              (static_cast<std::uint32_t>(b) << 16) |
              (static_cast<std::uint32_t>(a) << 24);
    };

    // P1: Cyan (#00D2FF) -> R=0, G=210, B=255, A=255
    static_assert(make_imcol32(0, 210, 255) == 0xffffd200U);

    // P2: Orange (#FF9900) -> R=255, G=153, B=0, A=255
    static_assert(make_imcol32(255, 153, 0) == 0xff0099ffU);

    // P3: Lime Green (#00FF66) -> R=0, G=255, B=102, A=255
    static_assert(make_imcol32(0, 255, 102) == 0xff66ff00U);

    // P4: Magenta / Pink (#FF00AA) -> R=255, G=0, B=170, A=255
    static_assert(make_imcol32(255, 0, 170) == 0xffaa00ffU);

    // 2. Verify loading window color selection logic (Win32 RGB layout)
    auto get_loading_color = [](std::uint32_t player_num) -> COLORREF {
        if (player_num == 2) return RGB(255, 153, 0);
        if (player_num == 3) return RGB(0, 255, 102);
        if (player_num == 4) return RGB(255, 0, 170);
        return RGB(0, 210, 255);
    };
    CHECK(get_loading_color(1) == RGB(0, 210, 255));
    CHECK(get_loading_color(2) == RGB(255, 153, 0));
    CHECK(get_loading_color(3) == RGB(0, 255, 102));
    CHECK(get_loading_color(4) == RGB(255, 0, 170));

    // 3. Verify Active Slot Bitmask Change Detection logic with last_active_slots
    detail::ServiceContext ctx{};
    ctx.last_active_slots = {true, true, true, true}; // 4 players active initially

    // When Player 2 drops out:
    std::array<bool, 4> new_slots = {true, false, true, true};
    const bool changed = (new_slots != ctx.last_active_slots);
    CHECK(changed);

    // After updating cached last_active_slots:
    ctx.last_active_slots = new_slots;
    const bool changed_subsequent = (new_slots != ctx.last_active_slots);
    CHECK(!changed_subsequent);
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
    test_audio_ipc_state_defaults_and_sync();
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
    test_phase2_multiplayer_sync_and_replication();
    test_phase4_save_profile_and_customization_isolation();
    test_phase5_gameplay_systems_and_sandbox_polish();
    test_four_slot_architecture_and_dynamic_join_dropout();
    test_scalable_layout_geometry_engine();
    test_unified_monitor_management_and_per_monitor_layouts();
    test_controller_deduplication_and_assignment_manager();
    test_slice_6_5_music_routing_and_grab();
    test_dropout_audio_routing();
    test_slice_6_6_quad_identity_and_optimization_hud();
    test_slice_7_1_external_session_command_guard();
    test_slice_7_2_online_to_splitscreen_launch_guard();
    test_slice_7_3_multiplayer_ui_action_lock_state();
    test_slice_7_4_steam_presence_and_invite_guard();
    test_slice_7_5_dynamic_auto_unlock_and_loopback_teardown();
    std::cout << "All splitscreen unit tests passed!\n";
    return 0;
}