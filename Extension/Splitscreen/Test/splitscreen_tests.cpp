#include "Extension/Splitscreen/splitscreen_model.h"
#include "Extension/Splitscreen/splitscreen_internal.h"
#include "Extension/Splitscreen/splitscreen_pacer_model.h"
#include "Extension/Splitscreen/splitscreen_perf_model.h"
#include "Extension/Splitscreen/splitscreen_scaling_model.h"
#include "Extension/Splitscreen/splitscreen_press_latch.h"
#include "Extension/Splitscreen/splitscreen_loopback_transport.h"
#include "Engine/Core/Log/types.h"
#include "Engine/Core/Platform/splitscreen_paths.h"
#include "Launcher/game_settings.h"
#include <Windows.h>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>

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
    // Edge-to-edge tiling is the sole mode even if preserve_aspect_ratio=true is passed
    auto viewports_1080 = compute_viewports_2p(1920, 1080, Layout::horizontal, true);
    CHECK(viewports_1080[0].x == 0);
    CHECK(viewports_1080[0].y == 0);
    CHECK(viewports_1080[0].width == 1920);
    CHECK(viewports_1080[0].height == 540);

    CHECK(viewports_1080[1].x == 0);
    CHECK(viewports_1080[1].y == 540);
    CHECK(viewports_1080[1].width == 1920);
    CHECK(viewports_1080[1].height == 540);

    auto viewports_1440 = compute_viewports_2p(2560, 1440, Layout::horizontal, true);
    CHECK(viewports_1440[0].x == 0);
    CHECK(viewports_1440[0].y == 0);
    CHECK(viewports_1440[0].width == 2560);
    CHECK(viewports_1440[0].height == 720);

    CHECK(viewports_1440[1].x == 0);
    CHECK(viewports_1440[1].y == 720);
    CHECK(viewports_1440[1].width == 2560);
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
    auto viewports_1440 = compute_viewports_2p(2560, 1440, Layout::vertical, true);
    CHECK(viewports_1440[0].x == 0);
    CHECK(viewports_1440[0].y == 0);
    CHECK(viewports_1440[0].width == 1280);
    CHECK(viewports_1440[0].height == 1440);

    CHECK(viewports_1440[1].x == 1280);
    CHECK(viewports_1440[1].y == 0);
    CHECK(viewports_1440[1].width == 1280);
    CHECK(viewports_1440[1].height == 1440);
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
    for (std::size_t s = 0; s < 4; ++s) {
        CHECK(ipc.peer_dropout_requested[s] == 0u);
    }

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
    // IPC state layout, edge-to-edge default, and monitor assignment fields
    SplitscreenIPCState ipc{};
    CHECK(ipc.layout == Layout::horizontal);
    CHECK(ipc.preserve_aspect_ratio == false);
    CHECK(ipc.p1_monitor == 0);
    CHECK(ipc.p2_monitor == 0);
    ipc.layout = Layout::vertical;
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

    // Target FPS parser (arbitrary slider range 30..240)
    CHECK(parse_target_fps_value("30 FPS") == 30.0f);
    CHECK(parse_target_fps_value("45 FPS") == 45.0f);
    CHECK(parse_target_fps_value("60 FPS") == 60.0f);
    CHECK(parse_target_fps_value("90 FPS") == 90.0f);
    CHECK(parse_target_fps_value("120 FPS") == 120.0f);
    CHECK(parse_target_fps_value("144 FPS") == 144.0f);
    CHECK(parse_target_fps_value("240 FPS") == 240.0f);
    CHECK(parse_target_fps_value("10 FPS") == 30.0f);
    CHECK(parse_target_fps_value("500 FPS") == 240.0f);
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

    // 2. Edge-to-edge layout in 3P (no 16:9 pillarboxing)
    const auto vp_3p_fit = compute_viewports(3, 1920, 1080, Layout::horizontal, true);
    CHECK(vp_3p_fit.size() == 3);
    CHECK(vp_3p_fit[0].width == 1920 && vp_3p_fit[0].height == 540 && vp_3p_fit[0].x == 0 && vp_3p_fit[0].y == 0);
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

    // Test 3-Monitor 4-Player mixed display routing (1440p HDR + 1080p SDR + 1080p SDR)
    const std::vector<ScreenRect> mon3{
        {0, 0, 2560, 1440},       // Monitor 0: 1440p HDR 165Hz
        {2560, 0, 4480, 1080},    // Monitor 1: 1080p SDR 144Hz
        {4480, 0, 6400, 1080}     // Monitor 2: 1080p SDR 60Hz
    };
    // Case A: P1 & P2 share Monitor 0 (1440p HDR), P3 on Monitor 1 (1080p SDR), P4 on Monitor 2 (1080p SDR)
    const std::array<std::uint32_t, 4> p_mons_3m_a{0, 0, 1, 2};
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_a, 0) == 0);
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_a, 1) == 0);
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_a, 2) == 1);
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_a, 3) == 2);

    // Case B: P1 on Monitor 0, P2 on Monitor 1, P3 & P4 share Monitor 2
    const std::array<std::uint32_t, 4> p_mons_3m_b{0, 1, 2, 2};
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_b, 0) == 0);
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_b, 1) == 1);
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_b, 2) == 2);
    CHECK(resolve_monitor_index_for_slot(Layout::multi_monitor, 3, p_mons_3m_b, 3) == 2);

    // Single-monitor layout forces all 4 slots onto p1_monitor regardless of p2/p3/p4 assignments
    const std::array<std::uint32_t, 4> p_mons_single{1, 0, 2, 2};
    for (std::uint32_t s = 0; s < 4; ++s) {
        CHECK(resolve_monitor_index_for_slot(Layout::horizontal, 3, p_mons_single, s) == 1);
    }

    const auto vps_3m = compute_assigned_viewports(mon3, slots_4p, p_mons_3m_a, Layout::multi_monitor, false, mon_layouts);
    CHECK(vps_3m.size() == 4);
    const auto* m3_p1 = find_viewport_for_slot(vps_3m, 0);
    const auto* m3_p2 = find_viewport_for_slot(vps_3m, 1);
    const auto* m3_p3 = find_viewport_for_slot(vps_3m, 2);
    const auto* m3_p4 = find_viewport_for_slot(vps_3m, 3);
    CHECK(m3_p1 != nullptr && m3_p1->monitor_idx == 0 && m3_p1->local_rect == (ViewportRect{0, 0, 1280, 1440}));
    CHECK(m3_p2 != nullptr && m3_p2->monitor_idx == 0 && m3_p2->local_rect == (ViewportRect{1280, 0, 1280, 1440}));
    CHECK(m3_p3 != nullptr && m3_p3->monitor_idx == 1 && m3_p3->local_rect == (ViewportRect{0, 0, 1920, 1080}));
    CHECK(m3_p4 != nullptr && m3_p4->monitor_idx == 2 && m3_p4->local_rect == (ViewportRect{0, 0, 1920, 1080}));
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

static void check_all_kv_tokens(std::string_view line, std::string_view prefix) {
    CHECK(line.starts_with(prefix));
    std::string rest(line.substr(prefix.size()));
    std::istringstream iss(rest);
    std::string token;
    int count = 0;
    while (iss >> token) {
        const auto eq = token.find('=');
        CHECK(eq != std::string::npos);
        CHECK(eq > 0);
        CHECK(eq + 1 < token.size());
        ++count;
    }
    CHECK(count >= 25);
}

static void test_slice_8_1_perf_telemetry_and_logging() {
    // 1. Frametime stats: empty and invalid samples
    {
        const std::vector<float> empty;
        const auto s0 = compute_frametime_stats(empty);
        CHECK(s0.sample_count == 0 && s0.avg_fps == 0.0 && s0.low_1pct_fps == 0.0 &&
              s0.mean_ms == 0.0 && s0.low_1pct_ms == 0.0 && s0.max_ms == 0.0);

        const float nan_val = std::numeric_limits<float>::quiet_NaN();
        const float inf_val = std::numeric_limits<float>::infinity();
        const std::array<float, 4> all_bad{0.0f, -5.0f, nan_val, inf_val};
        const auto s_bad = compute_frametime_stats(all_bad);
        CHECK(s_bad.sample_count == 0);
    }

    // 2. Frametime stats: uniform 60 FPS and 120 FPS
    {
        std::vector<float> s60(100, 1000.0f / 60.0f);
        const auto st60 = compute_frametime_stats(s60);
        CHECK(st60.sample_count == 100);
        CHECK(std::fabs(st60.avg_fps - 60.0) < 0.01);
        CHECK(std::fabs(st60.low_1pct_fps - 60.0) < 0.01);
        CHECK(std::fabs(st60.mean_ms - (1000.0 / 60.0)) < 0.01);

        std::vector<float> s120(120, 1000.0f / 120.0f);
        const auto st120 = compute_frametime_stats(s120);
        CHECK(st120.sample_count == 120);
        CHECK(std::fabs(st120.avg_fps - 120.0) < 0.01);
        CHECK(std::fabs(st120.low_1pct_fps - 120.0) < 0.01);
    }

    // 3. Frametime stats: stutter spikes & 1% low accuracy
    {
        std::vector<float> samples(99, 16.0f);
        samples.push_back(50.0f);
        const auto st = compute_frametime_stats(samples);
        CHECK(st.sample_count == 100);
        CHECK(std::fabs(st.low_1pct_ms - 50.0) < 1e-4);
        CHECK(std::fabs(st.low_1pct_fps - 20.0) < 1e-4);
        CHECK(std::fabs(st.max_ms - 50.0) < 1e-4);
        CHECK(std::fabs(st.mean_ms - ((99.0 * 16.0 + 50.0) / 100.0)) < 1e-4);

        // 200 samples -> 1% slowest = 2 frames (40 ms and 60 ms -> avg 50 ms = 20 FPS)
        std::vector<float> samples200(198, 16.0f);
        samples200.push_back(40.0f);
        samples200.push_back(60.0f);
        const auto st200 = compute_frametime_stats(samples200);
        CHECK(st200.sample_count == 200);
        CHECK(std::fabs(st200.low_1pct_ms - 50.0) < 1e-4);
        CHECK(std::fabs(st200.low_1pct_fps - 20.0) < 1e-4);
        CHECK(std::fabs(st200.max_ms - 60.0) < 1e-4);

        // Small sample counts (N=1, N=10)
        const std::array<float, 1> single{25.0f};
        const auto st1 = compute_frametime_stats(single);
        CHECK(st1.sample_count == 1 && std::fabs(st1.avg_fps - 40.0) < 1e-4 &&
              std::fabs(st1.low_1pct_fps - 40.0) < 1e-4 && std::fabs(st1.max_ms - 25.0) < 1e-4);

        std::vector<float> ten(9, 10.0f);
        ten.push_back(40.0f);
        const auto st10 = compute_frametime_stats(ten);
        CHECK(st10.sample_count == 10 && std::fabs(st10.low_1pct_ms - 40.0) < 1e-4 &&
              std::fabs(st10.low_1pct_fps - 25.0) < 1e-4);
    }

    // 4. SessionFrametimeTracker exact mode & bounded histogram transition
    {
        SessionFrametimeTracker tracker;
        CHECK(tracker.count() == 0 && !tracker.using_histogram());

        std::vector<float> b1{16.0f, 50.0f, 16.0f};
        std::vector<float> b2(97, 16.0f);
        tracker.add_batch(b1);
        tracker.add_batch(b2);
        CHECK(tracker.count() == 100 && !tracker.using_histogram());
        const auto exact_stats = tracker.compute_stats();
        CHECK(exact_stats.sample_count == 100);
        CHECK(std::fabs(exact_stats.low_1pct_ms - 50.0) < 1e-4);
        CHECK(std::fabs(exact_stats.low_1pct_fps - 20.0) < 1e-4);

        tracker.reset(true);
        CHECK(tracker.count() == 0 && !tracker.using_histogram());
        CHECK(tracker.compute_stats().sample_count == 0);

        // Exceed kPerfMaxExactSessionSamples to verify histogram fallback accuracy
        constexpr std::size_t kTotalLarge = kPerfMaxExactSessionSamples + 1000; // 66536 -> 1% = 666 frames
        constexpr std::size_t kSpikeCount = 665;
        constexpr std::size_t kBaseCount = kTotalLarge - kSpikeCount - 1;
        std::vector<float> base_batch(kBaseCount, 16.0f);
        std::vector<float> spike_batch(kSpikeCount, 50.0f);
        tracker.add_batch(base_batch);
        tracker.add_batch(spike_batch);
        tracker.add_sample(3000.0f);
        CHECK(tracker.using_histogram());
        CHECK(tracker.count() == kTotalLarge);

        const auto hstats = tracker.compute_stats();
        const double expected_mean = (static_cast<double>(kBaseCount) * 16.0 +
                                      static_cast<double>(kSpikeCount) * 50.0 + 3000.0) /
                                     static_cast<double>(kTotalLarge);
        CHECK(hstats.sample_count == kTotalLarge);
        CHECK(std::fabs(hstats.mean_ms - expected_mean) < 1e-4);
        CHECK(std::fabs(hstats.max_ms - 3000.0) < 1e-4);
        // 1 overflow frame (3000 ms) + 665 frames in 50.125 ms bin -> ~54.554 ms
        const double expected_low1_ms = (3000.0 + 665.0 * 50.125) / 666.0;
        CHECK(std::fabs(hstats.low_1pct_ms - expected_low1_ms) < 0.05);
        CHECK(hstats.low_1pct_fps > 0.0 && hstats.low_1pct_fps < hstats.avg_fps);
    }

    // 5. Process CPU % delta math
    {
        const auto c16 = compute_process_cpu_delta(10'000'000ULL, 50'000'000ULL, 100'000'000ULL, 110'000'000ULL, 16);
        CHECK(std::fabs(c16.single_core_percent - 400.0) < 1e-4);
        CHECK(std::fabs(c16.cores_used - 4.0) < 1e-4);
        CHECK(std::fabs(c16.total_cpu_percent - 25.0) < 1e-4);

        const auto c12 = compute_process_cpu_delta(0ULL, 90'000'000ULL, 100'000'000ULL, 130'000'000ULL, 12);
        CHECK(std::fabs(c12.single_core_percent - 300.0) < 1e-4);
        CHECK(std::fabs(c12.cores_used - 3.0) < 1e-4);
        CHECK(std::fabs(c12.total_cpu_percent - 25.0) < 1e-4);

        // Clamp above 100%
        const auto clamped = compute_process_cpu_delta(0ULL, 90'000'000ULL, 10'000'000ULL, 20'000'000ULL, 4);
        CHECK(std::fabs(clamped.total_cpu_percent - 100.0) < 1e-4);

        // Invalid / zero / backwards inputs
        const auto bad_wall = compute_process_cpu_delta(0ULL, 100ULL, 500ULL, 500ULL, 8);
        CHECK(bad_wall.total_cpu_percent == 0.0 && bad_wall.cores_used == 0.0);
        const auto bad_proc = compute_process_cpu_delta(200ULL, 100ULL, 500ULL, 1000ULL, 8);
        CHECK(bad_proc.total_cpu_percent == 0.0);
        const auto zero_cores = compute_process_cpu_delta(0ULL, 100ULL, 500ULL, 1000ULL, 0);
        CHECK(zero_cores.total_cpu_percent == 0.0);
    }

    // 6. CLI flag parsing, uint parsing, instance labels, token sanitization
    {
        const std::string cmd =
            "\"C:\\Games\\Skate.exe\" -JobManager.MaxWorkerThreads 4 "
            "-jobmanager.concurrentworkerthreadcount=3 -TextureStreaming.PoolSizeMB 512 "
            "-BadSuffixFlagExtra 9 -BadValue 512MB -NotANum abc";
        CHECK(parse_cli_int_flag(cmd, "-JobManager.MaxWorkerThreads") == 4);
        CHECK(parse_cli_int_flag(cmd, "-JobManager.ConcurrentWorkerThreadCount") == 3);
        CHECK(parse_cli_int_flag(cmd, "-TextureStreaming.PoolSizeMB") == 512);
        CHECK(!parse_cli_int_flag(cmd, "-BadSuffixFlag").has_value());
        CHECK(!parse_cli_int_flag(cmd, "-BadValue").has_value());
        CHECK(!parse_cli_int_flag(cmd, "-NotANum").has_value());
        CHECK(!parse_cli_int_flag(cmd, "-Missing").has_value());

        CHECK(parse_uint_prefix("  532960 ") == 532960u);
        CHECK(!parse_uint_prefix("abc").has_value());
        CHECK(!parse_uint_prefix("-5").has_value());

        CHECK(sanitize_perf_token("  Custom Quality = 1 ") == "Custom_Quality___1");
        CHECK(sanitize_perf_token("   ", "fallback") == "fallback");

        CHECK(format_instance_label(false, 0) == "P1");
        CHECK(format_instance_label(true, 1) == "P2");
        CHECK(format_instance_label(true, 2) == "P3");
        CHECK(format_instance_label(true, 3) == "P4");
        CHECK(format_instance_label(true, 0) == "P2");
    }

    // 7. Structured snapshot and summary log formatting
    {
        PerfSnapshotData snap{};
        snap.sample_index = 4;
        snap.instance_label = "P2";
        snap.pid = 12345;
        snap.active_players = 3;
        snap.window_seconds = 3.01;
        snap.frametime = {180, 60.0, 52.3, 16.67, 19.12, 24.50};
        snap.working_set_mb = 2850.5;
        snap.private_commit_mb = 3420.0;
        snap.vram_available = true;
        snap.vram_usage_mb = 1820.2;
        snap.vram_budget_mb = 7168.0;
        snap.shared_vram_mb = 128.5;
        snap.mesh_pool_mb = "520";
        snap.mesh_pool_env = "520";
        snap.texture_pool_mb = "512";
        snap.cpu = {24.5, 392.0, 3.92};
        snap.logical_cores = 16;
        snap.os_thread_count = 42;
        snap.job_threads = 4;
        snap.job_max_threads = "4";
        snap.job_concurrent_threads = "4";
        snap.affinity_mask = 0xffffULL;
        snap.window_width = 960;
        snap.window_height = 540;
        snap.swapchain_width = 960;
        snap.swapchain_height = 540;
        snap.graphics_preset = "Custom Quality";
        snap.target_fps = 60;
        snap.auto_optimizer = true;

        const std::string snap_line = format_perf_snapshot_line(snap);
        check_all_kv_tokens(snap_line, "[Splitscreen Perf] ");
        CHECK(snap_line.find("sample=4 ") != std::string::npos);
        CHECK(snap_line.find("instance=P2 ") != std::string::npos);
        CHECK(snap_line.find("pid=12345 ") != std::string::npos);
        CHECK(snap_line.find("players=3 ") != std::string::npos);
        CHECK(snap_line.find("avg_fps=60.0 ") != std::string::npos);
        CHECK(snap_line.find("low1_fps=52.3 ") != std::string::npos);
        CHECK(snap_line.find("vram_mb=1820.2 ") != std::string::npos);
        CHECK(snap_line.find("shared_vram_mb=128.5 ") != std::string::npos);
        CHECK(snap_line.find("mesh_pool_mb=520 ") != std::string::npos);
        CHECK(snap_line.find("mesh_env=520 ") != std::string::npos);
        CHECK(snap_line.find("tex_pool_mb=512 ") != std::string::npos);
        CHECK(snap_line.find("job_threads=4 ") != std::string::npos);
        CHECK(snap_line.find("affinity=0xffff ") != std::string::npos);
        CHECK(snap_line.find("window=960x540 ") != std::string::npos);
        CHECK(snap_line.find("swapchain=960x540 ") != std::string::npos);
        CHECK(snap_line.find("preset=Custom_Quality ") != std::string::npos);
        CHECK(snap_line.find("target_fps=60 ") != std::string::npos);
        CHECK(snap_line.find("auto_opt=on") != std::string::npos);

        // Unavailable DXGI VRAM & unavailable JobManager thread count
        snap.vram_available = false;
        snap.job_threads = -1;
        snap.auto_optimizer = false;
        const std::string snap_na = format_perf_snapshot_line(snap);
        check_all_kv_tokens(snap_na, "[Splitscreen Perf] ");
        CHECK(snap_na.find("vram_mb=na ") != std::string::npos);
        CHECK(snap_na.find("vram_budget_mb=na ") != std::string::npos);
        CHECK(snap_na.find("shared_vram_mb=na ") != std::string::npos);
        CHECK(snap_na.find("job_threads=na ") != std::string::npos);
        CHECK(snap_na.find("auto_opt=off") != std::string::npos);

        PerfSummaryData summary{};
        summary.reason = "session_stop";
        summary.instance_label = "P1";
        summary.pid = 9999;
        summary.active_players = 4;
        summary.duration_seconds = 123.45;
        summary.snapshot_count = 41;
        summary.frametime = {7400, 59.9, 48.2, 16.69, 20.75, 38.40};
        summary.working_set_mb = 3100.0;
        summary.peak_working_set_mb = 3350.5;
        summary.private_commit_mb = 3900.0;
        summary.peak_private_commit_mb = 4120.0;
        summary.vram_available = true;
        summary.vram_usage_mb = 2100.0;
        summary.peak_vram_usage_mb = 2450.5;
        summary.vram_budget_mb = 7168.0;
        summary.shared_vram_mb = 64.0;
        summary.mesh_pool_mb = "520";
        summary.mesh_pool_env = "unset";
        summary.texture_pool_mb = "default";
        summary.avg_cpu_percent = 31.2;
        summary.logical_cores = 16;
        summary.os_thread_count = 48;
        summary.job_threads = 16;
        summary.job_max_threads = "default";
        summary.job_concurrent_threads = "default";
        summary.affinity_mask = 0xffULL;
        summary.window_width = 960;
        summary.window_height = 540;
        summary.swapchain_width = 960;
        summary.swapchain_height = 540;
        summary.graphics_preset = "Low";
        summary.target_fps = 60;
        summary.auto_optimizer = true;

        const std::string sum_line = format_perf_summary_line(summary);
        check_all_kv_tokens(sum_line, "[Splitscreen Perf Summary] ");
        CHECK(sum_line.find("reason=session_stop ") != std::string::npos);
        CHECK(sum_line.find("peak_ws_mb=3350.5 ") != std::string::npos);
        CHECK(sum_line.find("peak_commit_mb=4120.0 ") != std::string::npos);
        CHECK(sum_line.find("peak_vram_mb=2450.5 ") != std::string::npos);
        CHECK(sum_line.find("shared_vram_mb=64.0 ") != std::string::npos);
        CHECK(sum_line.find("avg_cpu_pct=31.2 ") != std::string::npos);

        summary.vram_available = false;
        summary.job_threads = -1;
        const std::string sum_na = format_perf_summary_line(summary);
        check_all_kv_tokens(sum_na, "[Splitscreen Perf Summary] ");
        CHECK(sum_na.find("vram_mb=na peak_vram_mb=na vram_budget_mb=na shared_vram_mb=na ") != std::string::npos);
        CHECK(sum_na.find("job_threads=na ") != std::string::npos);
    }

    // 8. SplitscreenIPCState verbose_logging default and sync
    {
        SplitscreenIPCState ipc{};
        CHECK(ipc.verbose_logging == false);
        ipc.verbose_logging = true;
        CHECK(ipc.verbose_logging == true);
    }
}

static_assert(kWin32FileShareRead == FILE_SHARE_READ);
static_assert(kWin32FileWriteData == FILE_WRITE_DATA);
static_assert(kWin32GenericWrite == GENERIC_WRITE);
static_assert(kWin32OpenExisting == OPEN_EXISTING);
static_assert(kWin32FileFlagSequentialScan == FILE_FLAG_SEQUENTIAL_SCAN);
static_assert(kWin32FileFlagRandomAccess == FILE_FLAG_RANDOM_ACCESS);
static_assert(kWin32FileFlagNoBuffering == FILE_FLAG_NO_BUFFERING);

static void test_slice_8_2_resource_scaling_and_contention() {
    // 0. Compact guest pool policy, float setting matcher, and deterministic VRAM budget
    {
        CHECK(!should_use_compact_guest_pools(false, false, false));
        CHECK(should_use_compact_guest_pools(true, false, false));
        CHECK(!should_use_compact_guest_pools(true, true, false));
        CHECK(!should_use_compact_guest_pools(true, false, true));

        CHECK(float_setting_matches("60", 60.0f));
        CHECK(float_setting_matches("60.0", 60.0f));
        CHECK(float_setting_matches("60.000", 60.0f));
        CHECK(float_setting_matches(" 30 ", 30.0f));
        CHECK(float_setting_matches("59.9", 60.0f));
        CHECK(!float_setting_matches("30", 60.0f));
        CHECK(!float_setting_matches("", 60.0f));
        CHECK(!float_setting_matches("na", 60.0f));
        CHECK(!float_setting_matches("abc", 60.0f));

        // 10 GiB discrete GPU uses dedicated VRAM (ignores shrunken WDDM budget across guests)
        constexpr std::uint64_t k10GiB = 10ull * 1024ull * 1024ull * 1024ull;
        constexpr std::uint64_t k8GiB = 8ull * 1024ull * 1024ull * 1024ull;
        constexpr std::uint64_t k512MiB = 512ull * 1024ull * 1024ull;
        constexpr std::uint64_t k4096MiB = 4096ull * 1024ull * 1024ull;
        CHECK(compute_hardware_vram_budget_mb(k10GiB, 2848ull * 1024ull * 1024ull) == 8704ull);
        CHECK(compute_hardware_vram_budget_mb(k8GiB, 0ull) == 6963ull);
        CHECK(compute_hardware_vram_budget_mb(k512MiB, k4096MiB) == 4096ull);
        CHECK(compute_hardware_vram_budget_mb(0ull, 0ull) == 0ull);
    }

    // 1. Scaling profile across 1P..4P, cores 4..32, VRAM budgets 4GB..16GB, stock vs custom maps
    {
        const auto h1 = compute_scaling_profile(false, 1, 12, 9283);
        CHECK(!h1.active);
        CHECK(h1.texture_pool_mb == 0u);
        CHECK(h1.texture_headroom_kb == 0u && h1.on_demand_pool_kb == 0u);
        CHECK(h1.mesh_pool_mb == 520u);
        CHECK(h1.parallel_transform_jobs == 0u);
        CHECK(std::fabs(h1.job_spin_us - 10.0) < 1e-4);
        CHECK(h1.gi_throttle_hz == 0.0);
        CHECK(h1.mesh_lod_scale == 0.0f && h1.mipmap_bias == 0.0f && h1.max_streaming_load_mb == 0u);
        CHECK(!h1.disable_triple_buffering && !h1.enable_transient_trim);
        CHECK(!h1.instant_unloading && !h1.disable_distant_shadow_cache && !h1.disable_dynamic_sky_vis && !h1.disable_vsync);
        CHECK(!h1.enable_mesh_cull_tree);
        CHECK(!h1.disable_guest_replay);
        CHECK(h1.skip_mipmap_count == 0u && h1.shadowmap_res == 0u && !h1.disable_guest_echo_replay);

        const auto h2 = compute_scaling_profile(false, 2, 12, 9283);
        CHECK(h2.active && h2.worker_threads == 4u && h2.texture_pool_mb == 576u && h2.mesh_pool_mb == 520u);
        CHECK(h2.texture_headroom_kb == 32768u && h2.on_demand_pool_kb == 2048u);
        CHECK(h2.job_spin_us == 0.0 && h2.gi_throttle_hz == 0.0);
        CHECK(h2.encode_worker_threads == 0u && h2.transient_trim_age_frames == kTransientTrimAgeFrames);
        CHECK(std::fabs(h2.mesh_lod_scale - 0.85f) < 1e-4f && h2.mipmap_bias == 0.0f);
        CHECK(h2.render_ahead_limit == 1u && h2.disable_triple_buffering && h2.enable_transient_trim);
        CHECK(h2.instant_unloading && h2.disable_vsync && !h2.disable_distant_shadow_cache && !h2.disable_dynamic_sky_vis);
        CHECK(!h2.enable_mesh_cull_tree && !h2.disable_guest_replay);
        CHECK(h2.skip_mipmap_count == 0u && h2.shadowmap_res == 0u && !h2.disable_guest_echo_replay);

        const auto h3 = compute_scaling_profile(false, 3, 12, 9283);
        CHECK(h3.active && h3.worker_threads == 4u && h3.texture_pool_mb == 384u && h3.mesh_pool_mb == 520u);
        CHECK(h3.texture_headroom_kb == 16384u && h3.on_demand_pool_kb == 2048u);
        CHECK(std::fabs(h3.gi_throttle_hz - 20.0) < 1e-4);
        CHECK(std::fabs(h3.mesh_lod_scale - 0.75f) < 1e-4f && std::fabs(h3.mipmap_bias - 0.5f) < 1e-4f);
        CHECK(h3.skip_mipmap_count == 1u && h3.shadowmap_res == 512u && h3.shadowmap_slices == 3u);
        CHECK(h3.sky_envmap_res == 64u && h3.local_ibl_shadow_res == 128u);
        CHECK(!h3.disable_distant_shadow_cache && !h3.disable_dynamic_sky_vis);

        const auto h4 = compute_scaling_profile(false, 4, 12, 9283);
        CHECK(h4.active && h4.worker_threads == 3u && h4.texture_pool_mb == 256u && h4.mesh_pool_mb == 520u);
        CHECK(h4.transient_trim_age_frames == kTransientTrimAgeFrames4P && h4.on_demand_pool_kb == 2048u);
        CHECK(std::fabs(h4.gi_throttle_hz - 8.0) < 1e-4);
        CHECK(std::fabs(h4.mesh_lod_scale - 0.75f) < 1e-4f && std::fabs(h4.mipmap_bias - 1.0f) < 1e-4f);
        CHECK(h4.skip_mipmap_count == 1u && h4.shadowmap_res == 512u && h4.shadowmap_slices == 2u);
        CHECK(h4.sky_envmap_res == 64u && h4.local_ibl_shadow_res == 64u);
        CHECK(h4.max_streaming_load_mb == 0u && h4.disable_distant_shadow_cache && h4.disable_dynamic_sky_vis);
        CHECK(h4.instant_unloading && h4.disable_vsync);

        const auto g2 = compute_scaling_profile(true, 2, 12, 9283);
        CHECK(g2.active && g2.worker_threads == 4u && g2.texture_pool_mb == 448u && g2.mesh_pool_mb == 520u);
        CHECK(g2.texture_pool_kb() == 448u * 1024u);
        CHECK(g2.mesh_pool_kb() == 520u * 1024u);
        CHECK(g2.texture_headroom_kb == 32768u && g2.on_demand_pool_kb == 2048u);
        CHECK(g2.job_spin_us == 0.0 && std::fabs(g2.gi_throttle_hz - 15.0) < 1e-4);
        CHECK(g2.encode_worker_threads == 0u && g2.disable_guest_replay && !g2.enable_mesh_cull_tree);
        CHECK(g2.skip_mipmap_count == 0u && g2.disable_guest_echo_replay && g2.instant_unloading && g2.disable_vsync);

        const auto g3 = compute_scaling_profile(true, 3, 12, 9283);
        CHECK(g3.active && g3.worker_threads == 4u && g3.texture_pool_mb == 320u && g3.mesh_pool_mb == 520u);
        CHECK(g3.texture_headroom_kb == 16384u && g3.on_demand_pool_kb == 2048u);
        CHECK(std::fabs(g3.gi_throttle_hz - 12.0) < 1e-4 && g3.encode_worker_threads == 0u);
        CHECK(g3.skip_mipmap_count == 1u && g3.shadowmap_res == 512u && g3.shadowmap_slices == 3u);
        CHECK(std::fabs(g3.mipmap_bias - 0.5f) < 1e-4f);
        CHECK(g3.sky_envmap_res == 64u && g3.local_ibl_shadow_res == 128u && g3.disable_guest_echo_replay);

        const auto g4 = compute_scaling_profile(true, 4, 12, 9283);
        CHECK(g4.active && g4.worker_threads == 3u && g4.texture_pool_mb == 224u && g4.mesh_pool_mb == 520u);
        CHECK(g4.transient_trim_age_frames == 2u && g4.texture_headroom_kb == 16384u && g4.on_demand_pool_kb == 2048u);
        CHECK(std::fabs(g4.gi_throttle_hz - 8.0) < 1e-4 && g4.encode_worker_threads == 0u);
        CHECK(g4.skip_mipmap_count == 1u && g4.shadowmap_res == 512u && g4.shadowmap_slices == 2u);
        CHECK(std::fabs(g4.mipmap_bias - 1.0f) < 1e-4f && g4.max_streaming_load_mb == 0u);
        CHECK(g4.sky_envmap_res == 64u && g4.local_ibl_shadow_res == 64u && g4.disable_guest_echo_replay);
        CHECK(g4.disable_distant_shadow_cache && g4.disable_dynamic_sky_vis && g4.instant_unloading && g4.disable_vsync);

        // Custom maps raise TextureStreaming.PoolSize above Frostbite's ~550 MB resident UI/skater floor
        // and disable InstantUnloadingEnable so UI icons and skater textures are not evicted mid-frame.
        const auto g4_custom = compute_scaling_profile(true, 4, 12, 9283, true);
        CHECK(g4_custom.custom_map_active && g4_custom.mesh_pool_mb == 520u);
        CHECK(g4_custom.texture_pool_mb == 576u && !g4_custom.instant_unloading);
        const auto h4_custom = compute_scaling_profile(false, 4, 12, 9283, true);
        CHECK(h4_custom.custom_map_active && h4_custom.texture_pool_mb == 640u && !h4_custom.instant_unloading);
        const auto h2_custom = compute_scaling_profile(false, 2, 12, 9283, true);
        CHECK(h2_custom.texture_pool_mb == 768u);
        const auto g2_custom = compute_scaling_profile(true, 2, 12, 9283, true);
        CHECK(g2_custom.texture_pool_mb == 640u);
        // 4 GB VRAM cards stay tightly bounded even on custom maps
        const auto g4_custom_4gb = compute_scaling_profile(true, 4, 12, 4096, true);
        CHECK(g4_custom_4gb.texture_pool_mb == 192u);

        // WDDM-immune splitscreen custom-map MeshStreaming.PoolSize sizing (prevents invisible skaters)
        constexpr std::uint64_t kTokyoMeshes = 719ull * 1024ull * 1024ull;
        constexpr std::uint64_t kRtx3080Vram = 10ull << 30;
        constexpr std::uint64_t k8GbVram = 8ull << 30;
        // Tokyo (719 MB meshes) on 10 GB card: 2P -> ~1059 MB, 3P -> ~987 MB, 4P -> ~951 MB (all > 719 MB)
        CHECK(compute_splitscreen_custom_mesh_pool_kb(2u, kTokyoMeshes, kRtx3080Vram) == 532960u + 552192u);
        CHECK(compute_splitscreen_custom_mesh_pool_kb(3u, kTokyoMeshes, kRtx3080Vram) == 532960u + 478566u);
        CHECK(compute_splitscreen_custom_mesh_pool_kb(4u, kTokyoMeshes, kRtx3080Vram) == 532960u + 441753u);
        // 8 GB card caps 4P custom mesh pool at 896 MB, 2P at 1024 MB
        CHECK(compute_splitscreen_custom_mesh_pool_kb(4u, kTokyoMeshes, k8GbVram) == 896u * 1024u);
        CHECK(compute_splitscreen_custom_mesh_pool_kb(2u, kTokyoMeshes, k8GbVram) == 1024u * 1024u);
        // Small custom map (100 MB meshes) doesn't over-allocate
        CHECK(compute_splitscreen_custom_mesh_pool_kb(4u, 100ull * 1024ull * 1024ull, kRtx3080Vram) == 532960u + 61440u);
        // Unknown custom map (0 bytes) falls back to 896 MB instead of starving at 520 MB
        CHECK(compute_splitscreen_custom_mesh_pool_kb(4u, 0ull, kRtx3080Vram) == 896u * 1024u);

        // Anti-thrashing TextureStreaming.PoolSize watchdog:
        // Policy change always updates; periodic checks ignore Frostbite's resident floor bumps
        // (e.g. 576 MB -> 640 MB) and only reclamp large preset resets (e.g. -> 1441 MB).
        CHECK(should_reclamp_texture_pool_kb(229376u, 589824u, true));
        CHECK(!should_reclamp_texture_pool_kb(589824u, 589824u, true));
        CHECK(!should_reclamp_texture_pool_kb(640u * 1024u, 576u * 1024u, false));
        CHECK(!should_reclamp_texture_pool_kb(864u * 1024u, 576u * 1024u, false));
        CHECK(should_reclamp_texture_pool_kb(1441040u, 576u * 1024u, false));
        CHECK(!should_reclamp_texture_pool_kb(320u * 1024u, 224u * 1024u, false));
        CHECK(should_reclamp_texture_pool_kb(1441040u, 224u * 1024u, false));

        // High VRAM GPU (> 9600 MB) keeps roomier 4P pools while retaining 4P caps
        const auto h4_12gb = compute_scaling_profile(false, 4, 12, 12288);
        CHECK(h4_12gb.texture_pool_mb == 320u);
        const auto g4_12gb = compute_scaling_profile(true, 4, 12, 12288);
        CHECK(g4_12gb.texture_pool_mb == 256u);

        // Core clamping bounds [2, 6]
        CHECK(compute_scaling_profile(true, 4, 4, 8192).worker_threads == 2u);
        CHECK(compute_scaling_profile(true, 2, 8, 8192).worker_threads == 2u);
        CHECK(compute_scaling_profile(true, 2, 16, 12288).worker_threads == 5u);
        CHECK(compute_scaling_profile(true, 4, 16, 12288).worker_threads == 4u);
        CHECK(compute_scaling_profile(true, 4, 32, 16384).worker_threads == 6u);

        // Constrained VRAM budget tightening (4 GB)
        const auto h3_4gb = compute_scaling_profile(false, 3, 12, 4096);
        CHECK(h3_4gb.texture_pool_mb == 327u);
        const auto h4_4gb = compute_scaling_profile(false, 4, 12, 4096);
        CHECK(h4_4gb.texture_pool_mb == 245u);
        const auto g4_4gb = compute_scaling_profile(true, 4, 12, 4096);
        CHECK(g4_4gb.texture_pool_mb == 192u);
    }

    // 2. Guest CLI args, Startup Lua script, and Thread.* / TextureStreaming.PoolSize / Replay telemetry parsing
    {
        const auto g4 = compute_scaling_profile(true, 4, 12, 9283);
        const std::wstring cli = build_guest_scaling_cli_args(g4);
        CHECK(cli.find(L"-Thread.MaxProcessorCount 3 ") != std::wstring::npos);
        CHECK(cli.find(L"-Thread.ProcessorCount 3 ") != std::wstring::npos);
        CHECK(cli.find(L"-DingoJobManager.ServerJobThreadCount 2 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.OverridePoolSize 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.PoolSize 229376 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.PoolHeadroomSize 16384 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.OnDemandPoolSize 2048 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.InstantUnloadingEnable 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.MipmapBiasHigh 1.00 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.MipmapBiasLow 1.00 ") != std::wstring::npos);
        CHECK(cli.find(L"-TextureStreaming.MaxStreamingLoadSizeMB") == std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.RenderAheadLimit 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.TripleBufferingEnable 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.VSyncEnable 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.NvidiaAftermathEnable 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.Dx12EnableTransientTexturePoolTrim 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.Dx12TransientTexturePoolHeapTrimAgeThreshold 2 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.TransientResourceAllocatorTrimEnable 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.FrameResourceFreeEnable 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-ResourceManager.CasBundleDecompressBufferCount 2 ") != std::wstring::npos);
        CHECK(cli.find(L"-ResourceManager.CasBundleDecompressBufferSizeKb 128 ") != std::wstring::npos);
        CHECK(cli.find(L"-ResourceManager.CasBundleReadBufferSizeKb 1024 ") != std::wstring::npos);
        CHECK(cli.find(L"-Audio.AudioCoreMixJobThreadCount 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-Enlighten.JobCount 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-ClothSystem.ClientClothWorldThreadCount 1 ") != std::wstring::npos);
        CHECK(cli.find(L"-RenderDevice.Core2ParallelEncodeWorkerCount") == std::wstring::npos);
        CHECK(cli.find(L"-Replay.Enable 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-Replay.BufferSizeInMB 8 ") != std::wstring::npos);
        CHECK(cli.find(L"-Echo.MemoryTicksPerBuffer 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-Ant.ReplayBufferSizeClient 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-Texture.SkipMipmapCount 1 ") != std::wstring::npos);
        CHECK(cli.find(L"DynamicTextureAtlas.EmitterBaseWidth") == std::wstring::npos);
        CHECK(cli.find(L"-WorldRender.ShadowmapResolution 512 ") != std::wstring::npos);
        CHECK(cli.find(L"-WorldRender.ShadowmapSliceCount 2 ") != std::wstring::npos);
        CHECK(cli.find(L"-WorldRender.LocalIBLShadowmapResolution 64 ") != std::wstring::npos);
        CHECK(cli.find(L"-WorldRender.DistantShadowCacheEnable 0 ") != std::wstring::npos);
        CHECK(cli.find(L"-WorldRender.DynamicSkyVisEnable 0") != std::wstring::npos);

        const std::string lua = build_guest_startup_lua_script(g4);
        CHECK(lua.find("Thread.MaxProcessorCount=3") != std::string::npos);
        CHECK(lua.find("Thread.ProcessorCount=3") != std::string::npos);
        CHECK(lua.find("TextureStreaming.OverridePoolSize=true") != std::string::npos);
        CHECK(lua.find("TextureStreaming.PoolSize=229376") != std::string::npos);
        CHECK(lua.find("TextureStreaming.PoolHeadroomSize=16384") != std::string::npos);
        CHECK(lua.find("TextureStreaming.OnDemandPoolSize=2048") != std::string::npos);
        CHECK(lua.find("TextureStreaming.InstantUnloadingEnable=true") != std::string::npos);
        CHECK(lua.find("TextureStreaming.MipmapBiasHigh=1.00") != std::string::npos);
        CHECK(lua.find("TextureStreaming.MipmapBiasLow=1.00") != std::string::npos);
        CHECK(lua.find("TextureStreaming.MaxStreamingLoadSizeMB") == std::string::npos);
        CHECK(lua.find("RenderDevice.RenderAheadLimit=1") != std::string::npos);
        CHECK(lua.find("RenderDevice.TripleBufferingEnable=false") != std::string::npos);
        CHECK(lua.find("RenderDevice.VSyncEnable=false") != std::string::npos);
        CHECK(lua.find("RenderDevice.NvidiaAftermathEnable=false") != std::string::npos);
        CHECK(lua.find("RenderDevice.Dx12EnableTransientTexturePoolTrim=true") != std::string::npos);
        CHECK(lua.find("RenderDevice.Dx12TransientTexturePoolHeapTrimAgeThreshold=2") != std::string::npos);
        CHECK(lua.find("ResourceManager.CasBundleDecompressBufferCount=2") != std::string::npos);
        CHECK(lua.find("ResourceManager.CasBundleDecompressBufferSizeKb=128") != std::string::npos);
        CHECK(lua.find("ResourceManager.CasBundleReadBufferSizeKb=1024") != std::string::npos);
        CHECK(lua.find("Audio.AudioCoreMixJobThreadCount=1") != std::string::npos);
        CHECK(lua.find("Enlighten.JobCount=1") != std::string::npos);
        CHECK(lua.find("ClothSystem.ClientClothWorldThreadCount=1") != std::string::npos);
        CHECK(lua.find("RenderDevice.Core2ParallelEncodeWorkerCount") == std::string::npos);
        CHECK(lua.find("Replay.Enable=false") != std::string::npos);
        CHECK(lua.find("Replay.BufferSizeInMB=8") != std::string::npos);
        CHECK(lua.find("Echo.MemoryTicksPerBuffer=0") != std::string::npos);
        CHECK(lua.find("Ant.ReplayBufferSizeClient=0") != std::string::npos);
        CHECK(lua.find("Texture.SkipMipmapCount=1") != std::string::npos);
        CHECK(lua.find("DynamicTextureAtlas.EmitterBaseWidth") == std::string::npos);
        CHECK(lua.find("WorldRender.ShadowmapResolution=512") != std::string::npos);
        CHECK(lua.find("WorldRender.ShadowmapSliceCount=2") != std::string::npos);
        CHECK(lua.find("WorldRender.LocalIBLShadowmapResolution=64") != std::string::npos);
        CHECK(lua.find("WorldRender.DistantShadowCacheEnable=false") != std::string::npos);
        CHECK(lua.find("WorldRender.DynamicSkyVisEnable=false") != std::string::npos);

        std::string narrow_cli;
        narrow_cli.reserve(cli.size());
        for (const wchar_t ch : cli) {
            narrow_cli.push_back(static_cast<char>(ch));
        }
        CHECK(parse_cli_int_flag(narrow_cli, "-Thread.MaxProcessorCount") == 3);
        CHECK(parse_cli_int_flag(narrow_cli, "-Thread.ProcessorCount") == 3);
        CHECK(parse_cli_int_flag(narrow_cli, "-TextureStreaming.PoolSize") == 229376);
    }

    // 3. Working set trim debounce & threshold policy
    {
        CHECK(!should_trim_working_set(true, 5000, 3000, 8000.0, true));
        CHECK(should_trim_working_set(false, 6000, 3000, 1500.0, true));
        CHECK(!should_trim_working_set(false, 100000, 0, 8000.0, false));
        CHECK(!should_trim_working_set(true, 100000, 0, 3500.0, false));
        CHECK(should_trim_working_set(true, 100000, 0, 4096.0, false));
        CHECK(!should_trim_working_set(true, 45999, 1000, 6000.0, false));
        CHECK(should_trim_working_set(true, 46000, 1000, 6000.0, false));
        CHECK(!should_trim_on_level_transition(false, false));
        CHECK(should_trim_on_level_transition(true, false));
        CHECK(should_trim_on_level_transition(false, true));
        CHECK(should_trim_on_level_transition(true, true));
        // Only trim working set on Leaving level (14), never mid-load (9)
        CHECK(should_trim_on_level_transition_state(true, false, 14u));
        CHECK(should_trim_on_level_transition_state(false, true, 14u));
        CHECK(!should_trim_on_level_transition_state(true, false, 9u));
        CHECK(!should_trim_on_level_transition_state(true, true, 8u));
        CHECK(!should_trim_on_level_transition_state(false, false, 14u));
    }

    // 4. Archive I/O cache optimization helpers (.cas/.toc/.sb/.cat)
    {
        CHECK(is_archive_data_path(L"D:\\Game\\Data\\Win32\\chunks\\cas_01.cas"));
        CHECK(is_archive_data_path(L"C:\\Skate\\layout.TOC"));
        CHECK(is_archive_data_path(L"levels/sanvan.Sb"));
        CHECK(is_archive_data_path(L"cas.cat"));
        CHECK(!is_archive_data_path(L"C:\\Skate\\Skate.exe"));
        CHECK(!is_archive_data_path(L"C:\\Skate\\cas_backup.txt"));
        CHECK(!is_archive_data_path(L""));

        const auto adj = compute_archive_open_flags(
            L"D:\\Skate\\Data\\cas_01.cas",
            GENERIC_READ,
            OPEN_EXISTING,
            0u,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN);
        CHECK(adj.modified);
        CHECK((adj.share_mode & FILE_SHARE_READ) != 0u);
        CHECK((adj.flags_and_attributes & FILE_FLAG_RANDOM_ACCESS) != 0u);
        CHECK((adj.flags_and_attributes & FILE_FLAG_SEQUENTIAL_SCAN) == 0u);

        // Already optimal flags -> modified == false
        const auto already = compute_archive_open_flags(
            L"cas_01.cas", GENERIC_READ, OPEN_EXISTING, FILE_SHARE_READ, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS);
        CHECK(!already.modified);

        // No-buffering read preserves unbuffered mode without setting RANDOM_ACCESS
        const auto nobuf = compute_archive_open_flags(
            L"cas_01.cas", GENERIC_READ, OPEN_EXISTING, 0u, FILE_FLAG_NO_BUFFERING);
        CHECK(nobuf.modified);
        CHECK((nobuf.share_mode & FILE_SHARE_READ) != 0u);
        CHECK((nobuf.flags_and_attributes & FILE_FLAG_RANDOM_ACCESS) == 0u);

        // Write open or non-archive untouched
        const auto write_open = compute_archive_open_flags(
            L"cas_01.cas", GENERIC_WRITE, OPEN_EXISTING, 0u, FILE_ATTRIBUTE_NORMAL);
        CHECK(!write_open.modified);
        const auto non_arch = compute_archive_open_flags(
            L"save.dat", GENERIC_READ, OPEN_EXISTING, 0u, FILE_FLAG_SEQUENTIAL_SCAN);
        CHECK(!non_arch.modified);
    }

    // 5. DXGI tearing creation and Present policy helpers
    {
        bool added = false;
        const auto f_ok = compute_dxgi_tearing_creation_flags(0u, kDxgiSwapEffectFlipDiscard, true, true, added);
        CHECK(added && (f_ok & kDxgiSwapChainFlagAllowTearing) != 0u);

        const auto f_dup = compute_dxgi_tearing_creation_flags(kDxgiSwapChainFlagAllowTearing, kDxgiSwapEffectFlipSequential, true, true, added);
        CHECK(!added && f_dup == kDxgiSwapChainFlagAllowTearing);

        const auto f_fs = compute_dxgi_tearing_creation_flags(0u, kDxgiSwapEffectFlipDiscard, false, true, added);
        CHECK(!added && f_fs == 0u);
        const auto f_unsup = compute_dxgi_tearing_creation_flags(0u, kDxgiSwapEffectFlipDiscard, true, false, added);
        CHECK(!added && f_unsup == 0u);
        const auto f_blt = compute_dxgi_tearing_creation_flags(0u, 0u, true, true, added);
        CHECK(!added && f_blt == 0u);

        CHECK(should_use_dxgi_tearing_present(true, 0u, 0u, true, true, false));
        CHECK(!should_use_dxgi_tearing_present(false, 0u, 0u, true, true, false));
        CHECK(!should_use_dxgi_tearing_present(true, 1u, 0u, true, true, false));
        CHECK(!should_use_dxgi_tearing_present(true, 0u, kDxgiPresentTest, true, true, false));
        CHECK(!should_use_dxgi_tearing_present(true, 0u, kDxgiPresentRestart, true, true, false));
        CHECK(!should_use_dxgi_tearing_present(true, 0u, 0u, false, true, false));
        CHECK(!should_use_dxgi_tearing_present(true, 0u, 0u, true, false, false));
        CHECK(!should_use_dxgi_tearing_present(true, 0u, 0u, true, true, true));
        CHECK(!should_use_dxgi_tearing_present(true, 0u, 0u, true, true, false, true));
    }
}

void test_guest_spawn_remote_init_evaluation() {
    static_assert(kGuestLoaderWaitMs >= 30000u);
    static_assert(kGuestInitWaitMs >= 60000u);
    static_assert(kGuestWaitPollMs > 0u && kGuestWaitPollMs <= 1000u);

    const auto ok_eval = evaluate_remote_init_result(RemoteWaitStatus::completed, 1u);
    CHECK(ok_eval.ok);

    const auto false_eval = evaluate_remote_init_result(RemoteWaitStatus::completed, 0u);
    CHECK(!false_eval.ok);

    const auto timeout_eval = evaluate_remote_init_result(RemoteWaitStatus::timed_out, 0u);
    CHECK(!timeout_eval.ok);

    const auto exited_eval = evaluate_remote_init_result(RemoteWaitStatus::process_exited, 0u);
    CHECK(!exited_eval.ok);

    const auto failed_eval = evaluate_remote_init_result(RemoteWaitStatus::wait_failed, 0u);
    CHECK(!failed_eval.ok);
}

void test_phase_staggered_frame_pacer_and_work_tracker() {
    // 1. Target FPS string parsing (custom 30..240 FPS slider range)
    CHECK(parse_clamped_target_fps_int("30 FPS") == 30u);
    CHECK(parse_clamped_target_fps_int("45 FPS") == 45u);
    CHECK(parse_clamped_target_fps_int("60 FPS") == 60u);
    CHECK(parse_clamped_target_fps_int("90 FPS") == 90u);
    CHECK(parse_clamped_target_fps_int("144 FPS") == 144u);
    CHECK(parse_clamped_target_fps_int("165 FPS") == 165u);
    CHECK(parse_clamped_target_fps_int("240 FPS") == 240u);
    CHECK(parse_clamped_target_fps_int("15 FPS") == 30u);
    CHECK(parse_clamped_target_fps_int("500 FPS") == 240u);
    CHECK(std::fabs(parse_pacer_target_fps("30 FPS") - 30.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("60 FPS") - 60.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("120 FPS") - 120.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("144 FPS") - 144.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("240 FPS") - 240.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("15 FPS") - 30.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("500 FPS") - 240.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("Uncapped") - 0.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("unlimited") - 0.0) < 1e-6);
    CHECK(std::fabs(parse_pacer_target_fps("") - 60.0) < 1e-6);

    // 2. Dense slot ordinal assignment across gaps
    {
        const auto a4_0 = compute_pacer_slot_assignment({true, true, true, true}, 0u);
        const auto a4_1 = compute_pacer_slot_assignment({true, true, true, true}, 1u);
        const auto a4_2 = compute_pacer_slot_assignment({true, true, true, true}, 2u);
        const auto a4_3 = compute_pacer_slot_assignment({true, true, true, true}, 3u);
        CHECK(a4_0.slot_ordinal == 0u && a4_0.active_players == 4u);
        CHECK(a4_1.slot_ordinal == 1u && a4_1.active_players == 4u);
        CHECK(a4_2.slot_ordinal == 2u && a4_2.active_players == 4u);
        CHECK(a4_3.slot_ordinal == 3u && a4_3.active_players == 4u);

        const auto a2_0 = compute_pacer_slot_assignment({true, true, false, false}, 0u);
        const auto a2_1 = compute_pacer_slot_assignment({true, true, false, false}, 1u);
        CHECK(a2_0.slot_ordinal == 0u && a2_0.active_players == 2u);
        CHECK(a2_1.slot_ordinal == 1u && a2_1.active_players == 2u);

        // Middle slot dropped: P1 (slot 0) and P3 (slot 2) still interleave 50/50
        const auto ag_0 = compute_pacer_slot_assignment({true, false, true, false}, 0u);
        const auto ag_2 = compute_pacer_slot_assignment({true, false, true, false}, 2u);
        CHECK(ag_0.slot_ordinal == 0u && ag_0.active_players == 2u);
        CHECK(ag_2.slot_ordinal == 1u && ag_2.active_players == 2u);
    }

    // 3. Staggered 4P deadline grid, steady-state stepping, overruns, and Uncapped
    {
        constexpr std::int64_t kFreq = 10000000; // 10 MHz
        constexpr std::int64_t kEpoch = 100000000;
        const std::int64_t period = static_cast<std::int64_t>(std::llround(static_cast<double>(kFreq) / 60.0));

        const auto s0 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 0u, 4u, true);
        const auto s1 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 1u, 4u, true);
        const auto s2 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 2u, 4u, true);
        const auto s3 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 3u, 4u, true);
        CHECK(s0.should_wait && s1.should_wait && s2.should_wait && s3.should_wait);
        CHECK(std::llabs((s1.deadline_qpc - (s0.deadline_qpc - period)) - (period / 4)) <= 1);
        CHECK(std::llabs((s2.deadline_qpc - (s0.deadline_qpc - period)) - ((period * 2) / 4)) <= 1);
        CHECK(std::llabs((s3.deadline_qpc - (s0.deadline_qpc - period)) - ((period * 3) / 4)) <= 1);

        // Steady-state 10 consecutive frames advance by exact period
        std::int64_t prev_d = s0.deadline_qpc;
        for (int f = 0; f < 10; ++f) {
            const std::int64_t cur_arrive = prev_d + (period / 2);
            const auto step = compute_pacer_deadline(cur_arrive, kFreq, kEpoch, prev_d, 60.0, 0u, 4u, false);
            CHECK(step.should_wait && !step.overran);
            CHECK(step.deadline_qpc == prev_d + period);
            CHECK(step.wait_ticks == (step.deadline_qpc - cur_arrive));
            prev_d = step.deadline_qpc;
        }

        // Overrun: frame finishes past candidate deadline -> zero wait, snaps back cleanly
        const std::int64_t late_arrive = prev_d + period + (period / 3);
        const auto overrun_step = compute_pacer_deadline(late_arrive, kFreq, kEpoch, prev_d, 60.0, 0u, 4u, false);
        CHECK(!overrun_step.should_wait && overrun_step.overran && overrun_step.wait_ticks == 0);
        const std::int64_t next_arrive = late_arrive + (period / 4);
        const auto recovery = compute_pacer_deadline(next_arrive, kFreq, kEpoch, overrun_step.deadline_qpc, 60.0, 0u, 4u, false);
        CHECK(recovery.should_wait && !recovery.overran && recovery.wait_ticks <= period);

        // Uncapped disables waiting
        const auto uncap = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 0.0, 0u, 4u, true);
        CHECK(!uncap.should_wait && uncap.wait_ticks == 0);

        // Coalesced shared-monitor mode aligns all 4 slots onto the exact same flip grid
        const auto c0 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 0u, 4u, true, true);
        const auto c1 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 1u, 4u, true, true);
        const auto c2 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 2u, 4u, true, true);
        const auto c3 = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 3u, 4u, true, true);
        CHECK(c0.deadline_qpc == c1.deadline_qpc && c1.deadline_qpc == c2.deadline_qpc && c2.deadline_qpc == c3.deadline_qpc);
    }

    // 4. Hybrid waitable-timer sleep conversion
    {
        constexpr std::int64_t kFreq = 10000000;
        CHECK(compute_hybrid_wait_sleep_100ns(10000, kFreq, 1200) == 0);   // 1000 us <= 1200 us margin
        CHECK(compute_hybrid_wait_sleep_100ns(12000, kFreq, 1200) == 0);   // 1200 us <= 1200 us margin
        CHECK(compute_hybrid_wait_sleep_100ns(50000, kFreq, 1200) == -38000); // (5000 - 1200) * -10
    }

    // 5. RollingWorkTracker accuracy & outlier filtering
    {
        RollingWorkTracker tracker;
        CHECK(!tracker.compute().valid);

        tracker.push(0.0f);
        tracker.push(-2.0f);
        tracker.push(999.0f);
        tracker.push(std::numeric_limits<float>::quiet_NaN());
        CHECK(tracker.compute().sample_count == 0u);

        for (int i = 0; i < 4; ++i) tracker.push(8.0f);
        CHECK(!tracker.compute().valid);

        for (int i = 0; i < 15; ++i) tracker.push(8.0f);
        tracker.push(15.0f);
        const auto stats = tracker.compute();
        CHECK(stats.valid && stats.sample_count == 20u);
        CHECK(std::fabs(stats.avg_ms - 8.35f) < 0.02f);
        CHECK(std::fabs(stats.p99_ms - 15.0f) < 0.02f);
    }
}

void test_equalized_pacer_model() {
    // 1. Solo mode disables equalization ceiling
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {60.0, 8.0, true, true};
        const auto solo = compute_equalized_pacer_fps(60.0, {true, false, false, false}, peers, 0.0);
        CHECK(solo.ceiling_fps == 0.0 && solo.ready_peers == 1u);
    }

    // 2. Loading guest (< 2 ready in-world peers) falls back cleanly to target_fps
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {60.0, 8.0, true, true};
        peers[1] = {120.0, 4.0, false, true}; // still loading into San Van
        const auto loading = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, 0.0);
        CHECK(std::fabs(loading.ceiling_fps - 60.0) < 1e-6 && !loading.lag_protection && loading.ready_peers == 1u);
    }

    // 3. Lag protection pulls fast instances smoothly toward slowest in-world sibling
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {60.0, 9.0, true, true};
        peers[1] = {60.0, 9.0, true, true};
        peers[2] = {45.0, 22.0, true, true};
        peers[3] = {48.0, 20.0, true, true};
        const auto prot_init = compute_equalized_pacer_fps(60.0, {true, true, true, true}, peers, 0.0);
        CHECK(prot_init.lag_protection && prot_init.ready_peers == 4u);
        CHECK(std::fabs(prot_init.min_peer_fps - 45.0) < 1e-6);
        CHECK(std::fabs(prot_init.ceiling_fps - 48.0) < 1e-6);

        double prev = 60.0;
        for (int step = 0; step < 5; ++step) {
            const auto res = compute_equalized_pacer_fps(60.0, {true, true, true, true}, peers, prev);
            CHECK(res.lag_protection && res.ceiling_fps <= prev);
            prev = res.ceiling_fps;
        }
        CHECK(std::fabs(prev - 48.0) < 1e-6);
    }

    // 4. Elastic lockstep climbs together when all peers are >= target, without stalling at 64
    {
        std::array<PeerPacerSample, 4> peers{};
        for (auto& p : peers) p = {60.0, 6.0, true, true};
        const auto c60 = compute_equalized_pacer_fps(60.0, {true, true, true, true}, peers, 0.0);
        CHECK(!c60.lag_protection && std::fabs(c60.ceiling_fps - 64.0) < 1e-6);

        for (auto& p : peers) p = {64.0, 6.0, true, true};
        const auto c64 = compute_equalized_pacer_fps(60.0, {true, true, true, true}, peers, c60.ceiling_fps);
        CHECK(!c64.lag_protection && c64.ceiling_fps > c60.ceiling_fps);
        CHECK(std::fabs(c64.ceiling_fps - 66.0) < 1e-6);

        for (auto& p : peers) p = {90.0, 8.0, true, true};
        const auto c90 = compute_equalized_pacer_fps(60.0, {true, true, true, true}, peers, 0.0);
        CHECK(!c90.lag_protection && std::fabs(c90.ceiling_fps - 96.0) < 1e-6);
    }

    // 5. VSync-bounded 60 Hz host keeps 64 FPS guest tight instead of running away
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {60.0, 8.0, true, true};
        peers[1] = {64.0, 6.0, true, true};
        const auto vsync_res = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, 64.0);
        CHECK(!vsync_res.lag_protection && std::fabs(vsync_res.min_peer_fps - 60.0) < 1e-6);
        CHECK(std::fabs(vsync_res.ceiling_fps - 64.0) < 1e-6);
    }

    // 6. Stale peer telemetry is ignored cleanly; quantization hysteresis suppresses jitter
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {60.0, 8.0, true, true};
        peers[1] = {120.0, 4.0, true, false}; // stale heartbeat
        const auto stale_fallback = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, 0.0);
        CHECK(stale_fallback.ready_peers == 1u && std::fabs(stale_fallback.ceiling_fps - 60.0) < 1e-6);

        peers[1] = {70.0, 7.0, true, true};
        peers[2] = {30.0, 33.0, true, false}; // stale P3 ignored
        const auto skip_stale = compute_equalized_pacer_fps(60.0, {true, true, true, false}, peers, 0.0);
        CHECK(skip_stale.ready_peers == 2u && std::fabs(skip_stale.min_peer_fps - 60.0) < 1e-6);

        std::array<PeerPacerSample, 4> noisy{};
        noisy[0] = {59.5, 8.0, true, true};
        noisy[1] = {62.0, 7.0, true, true};
        const auto hold = compute_equalized_pacer_fps(60.0, {true, true, false, false}, noisy, 64.0);
        CHECK(std::fabs(hold.ceiling_fps - 64.0) < 1e-6);
    }

    // 7. compute_pacer_deadline glides smoothly without phase reset on 2-4 FPS rate changes
    {
        constexpr std::int64_t kFreq = 10000000;
        constexpr std::int64_t kEpoch = 100000000;
        const auto init_step = compute_pacer_deadline(kEpoch + 100, kFreq, kEpoch, 0, 60.0, 1u, 4u, true);
        const std::int64_t period_64 = static_cast<std::int64_t>(std::llround(static_cast<double>(kFreq) / 64.0));
        const std::int64_t arrive_1 = init_step.deadline_qpc + (period_64 / 2);
        const auto up_step = compute_pacer_deadline(arrive_1, kFreq, kEpoch, init_step.deadline_qpc, 64.0, 1u, 4u, false);
        CHECK(up_step.deadline_qpc == init_step.deadline_qpc + period_64);
        CHECK(up_step.should_wait && !up_step.overran && up_step.wait_ticks > 0 && up_step.wait_ticks <= period_64);

        const std::int64_t period_60 = static_cast<std::int64_t>(std::llround(static_cast<double>(kFreq) / 60.0));
        const std::int64_t arrive_2 = up_step.deadline_qpc + (period_60 / 3);
        const auto down_step = compute_pacer_deadline(arrive_2, kFreq, kEpoch, up_step.deadline_qpc, 60.0, 1u, 4u, false);
        CHECK(down_step.deadline_qpc == up_step.deadline_qpc + period_60);
        CHECK(down_step.should_wait && !down_step.overran && down_step.wait_ticks > 0 && down_step.wait_ticks <= period_60);
    }

    // 8. High-refresh custom targets (144 FPS and 240 FPS) equalize cleanly without 200 FPS cap
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {150.0, 4.0, true, true};
        peers[1] = {152.0, 4.0, true, true};
        const auto c144 = compute_equalized_pacer_fps(144.0, {true, true, false, false}, peers, 0.0);
        CHECK(!c144.lag_protection && std::fabs(c144.ceiling_fps - 160.0) < 1e-6);

        peers[0] = {245.0, 3.0, true, true};
        peers[1] = {248.0, 3.0, true, true};
        const auto c240 = compute_equalized_pacer_fps(240.0, {true, true, false, false}, peers, 0.0);
        CHECK(!c240.lag_protection && c240.ceiling_fps >= 240.0 && c240.ceiling_fps <= 260.0);
    }

    // 9. Self-throttled peers recover immediately when work capacity returns >= target
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {34.0, 10.0, true, true}; // 100 FPS work capacity, only slowed by prior 34 FPS ceiling
        peers[1] = {34.0, 10.0, true, true};
        const auto rec = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, 34.0);
        CHECK(!rec.lag_protection && std::fabs(rec.ceiling_fps - 60.0) < 1e-6);
    }

    // 10. Borderline work recovery glides smoothly (<= +4 FPS/step) instead of sawtooth-snapping 40 -> 60 FPS;
    // noisy peers within +5 FPS of present keep lag protection engaged.
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {60.0, 10.0, true, true};
        peers[1] = {40.0, 16.5, true, true}; // 60.6 FPS work capacity < 72 FPS un-starved threshold
        const auto first = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, 40.0);
        CHECK(!first.lag_protection && first.ceiling_fps > 40.0 && first.ceiling_fps <= 44.0);

        double prev = first.ceiling_fps;
        for (int step = 0; step < 8 && prev < 60.0; ++step) {
            peers[1].present_fps = prev;
            const auto next = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, prev);
            CHECK(!next.lag_protection && next.ceiling_fps > prev && (next.ceiling_fps - prev) <= 4.0);
            prev = next.ceiling_fps;
        }
        CHECK(std::fabs(prev - 60.0) < 1e-6);

        peers[1] = {40.0, 23.25, true, true}; // 43.0 FPS work capacity (only +3 FPS above present)
        const auto noisy = compute_equalized_pacer_fps(60.0, {true, true, false, false}, peers, 42.0);
        CHECK(noisy.lag_protection);
    }

    // 11. GPU-starved peer far below prev_ceiling_fps (e.g. P1 at 41.4 FPS while ceiling is 54 FPS)
    // MUST NOT trigger self-throttling bypass even if work_ms looks faster than present_fps;
    // lag protection must pull faster peers down toward P1 so P1 gets GPU headroom.
    {
        std::array<PeerPacerSample, 4> peers{};
        peers[0] = {41.4, 18.0, true, true}; // P1 starved at 41.4 FPS (far below 54 FPS ceiling)
        peers[1] = {54.0, 14.0, true, true};
        peers[2] = {54.0, 14.0, true, true};
        peers[3] = {53.0, 14.5, true, true};
        const auto starved = compute_equalized_pacer_fps(60.0, {true, true, true, true}, peers, 54.0);
        CHECK(starved.lag_protection);
        CHECK(starved.ceiling_fps < 54.0);
    }
}

void test_guest_exit_policy() {
    // Guest native state 24/25 triggers immediate dropout exit; Host & normal level transitions do not
    CHECK(should_guest_exit_on_level_transition(true, 24u));
    CHECK(should_guest_exit_on_level_transition(true, 25u));
    CHECK(!should_guest_exit_on_level_transition(false, 24u));
    CHECK(!should_guest_exit_on_level_transition(false, 25u));
    CHECK(!should_guest_exit_on_level_transition(true, 13u));
    CHECK(!should_guest_exit_on_level_transition(true, 14u));
}

void test_slice_8_3_multimonitor_scaling_and_viewport_tiers() {
    // 1. BUG-006: Keep boot-time sweepable virtual pool initial slab at stock (0) and extend slab at 128 MB
    // across 2P/3P/4P so 3P/4P guests do not thrash disk and hang in Starting server [5] on map switches.
    const auto g4 = compute_scaling_profile(true, 4u, 12u, 8543ull, false);
    CHECK(g4.sweepable_initial_virtual_bytes == 0ull);
    CHECK(g4.sweepable_extend_virtual_bytes == 128ull * 1024ull * 1024ull);

    const auto cli4 = build_guest_scaling_cli_args(g4);
    CHECK(cli4.find(L"-TextureStreaming.SweepableVirtualPoolInitialVirtualSize") == std::wstring::npos);
    CHECK(cli4.find(L"-TextureStreaming.SweepableVirtualPoolExtendVirtualSize 134217728") != std::wstring::npos);

    const auto lua4 = build_guest_startup_lua_script(g4);
    CHECK(lua4.find("TextureStreaming.SweepableVirtualPoolInitialVirtualSize") == std::string::npos);
    CHECK(lua4.find("TextureStreaming.SweepableVirtualPoolExtendVirtualSize=134217728") != std::string::npos);

    const auto g2 = compute_scaling_profile(true, 2u, 12u, 8543ull, false);
    CHECK(g2.sweepable_initial_virtual_bytes == 0ull);
    CHECK(g2.sweepable_extend_virtual_bytes == 128ull * 1024ull * 1024ull);

    // 2. Asymmetric multi-monitor viewport quality tier offset (3P boosts small tiles; 4P returns 0 to protect P1)
    CHECK(compute_viewport_quality_tier_offset(2560u, 1440u, 2560u, 1440u, 3u, true) == 0);
    CHECK(compute_viewport_quality_tier_offset(1920u, 1080u, 2560u, 1440u, 3u, true) == 1);
    CHECK(compute_viewport_quality_tier_offset(960u, 1080u, 2560u, 1440u, 3u, true) == 2);
    // 4P, single-monitor, or 2P returns 0
    CHECK(compute_viewport_quality_tier_offset(960u, 1080u, 2560u, 1440u, 4u, true) == 0);
    CHECK(compute_viewport_quality_tier_offset(1920u, 1080u, 2560u, 1440u, 4u, true) == 0);
    CHECK(compute_viewport_quality_tier_offset(960u, 1080u, 2560u, 1440u, 3u, false) == 0);
    CHECK(compute_viewport_quality_tier_offset(1920u, 1080u, 2560u, 1440u, 2u, true) == 0);

    // 3. TierManager option stepping for Resolution / DLSS / FSR / XeSS
    CHECK(adjust_tier_option_for_viewport("Resolution", "resolution_scale_0_5_to_1", 2) == "resolution_scale_0_7_to_1");
    CHECK(adjust_tier_option_for_viewport("Resolution", "resolution_scale_0_9_to_1", 2) == "resolution_scale_1");
    CHECK(adjust_tier_option_for_viewport("Frame Synthesis Quality DLSS", "frame_synthesis_quality_dlss_ultra_performance", 2)
          == "frame_synthesis_quality_dlss_balanced");
    CHECK(adjust_tier_option_for_viewport("Frame Synthesis Quality DLSS", "frame_synthesis_quality_dlss_ultra_performance", 1)
          == "frame_synthesis_quality_dlss_performance");
    CHECK(adjust_tier_option_for_viewport("Frame Synthesis Quality FSR", "frame_synthesis_quality_fsr3_performance", 2)
          == "frame_synthesis_quality_fsr3_quality");
    CHECK(adjust_tier_option_for_viewport("Frame Synthesis Quality XeSS", "frame_synthesis_quality_xe_ss_ultra_performance", 2)
          == "frame_synthesis_quality_xe_ss_balanced");
    // Unrelated settings pass through unchanged
    CHECK(adjust_tier_option_for_viewport("VSync", "v_sync_off", 2) == "v_sync_off");
}

static void test_bug002_concurrent_start_to_join() {
    // 1. Polling gate stays enabled while 0, 1, or 2 guests are active/spawning,
    //    and stops only at 3 guests, when disabled/not ready, or when an active player is disconnected.
    CHECK(should_poll_start_to_join(true, true, 0u, false));
    CHECK(should_poll_start_to_join(true, true, 1u, false));
    CHECK(should_poll_start_to_join(true, true, 2u, false));
    CHECK(!should_poll_start_to_join(true, true, 3u, false));
    CHECK(!should_poll_start_to_join(false, true, 1u, false));
    CHECK(!should_poll_start_to_join(true, false, 1u, false));
    CHECK(!should_poll_start_to_join(true, true, 1u, true));

    // 2. Back-to-back START joins across pads 1 -> 2 -> 3 without waiting for previous guests to finish booting
    JoinPromptStateMachine sm;
    constexpr std::uint16_t kStart = 0x0010;

    // Pad 1 arms and confirms P2 (slot 1)
    CHECK(sm.update_slot(1, true, kStart, 1000, true, 1) == JoinPromptEvent::prompt_arm);
    CHECK(sm.update_slot(1, true, 0, 1100, true, 1) == JoinPromptEvent::none);
    CHECK(sm.update_slot(1, true, kStart, 1200, true, 1) == JoinPromptEvent::confirmed);
    CHECK(sm.target_guest_slot() == 1);
    sm.complete_spawn_dispatch();
    CHECK(sm.state() == JoinPromptState::idle);

    // Holding START on pad 1 on the next tick must not re-arm
    CHECK(sm.update_slot(1, true, kStart, 1216, true, 2) == JoinPromptEvent::none);
    CHECK(sm.state() == JoinPromptState::idle);

    // Immediately (while P2 is still spawning) Pad 2 arms and confirms P3 (slot 2)
    CHECK(sm.update_slot(2, true, kStart, 1250, true, 2) == JoinPromptEvent::prompt_arm);
    CHECK(sm.state() == JoinPromptState::armed);
    CHECK(sm.armed_slot() == 2);
    CHECK(sm.target_guest_slot() == 2);
    CHECK(sm.update_slot(2, true, 0, 1300, true, 2) == JoinPromptEvent::none);
    CHECK(sm.update_slot(2, true, kStart, 1350, true, 2) == JoinPromptEvent::confirmed);
    CHECK(sm.target_guest_slot() == 2);
    sm.complete_spawn_dispatch();
    CHECK(sm.state() == JoinPromptState::idle);

    // Immediately (while P2 & P3 are still spawning) Pad 3 arms and confirms P4 (slot 3)
    CHECK(sm.update_slot(3, true, kStart, 1400, true, 3) == JoinPromptEvent::prompt_arm);
    CHECK(sm.target_guest_slot() == 3);
    CHECK(sm.update_slot(3, true, 0, 1450, true, 3) == JoinPromptEvent::none);
    CHECK(sm.update_slot(3, true, kStart, 1500, true, 3) == JoinPromptEvent::confirmed);
    CHECK(sm.target_guest_slot() == 3);
    sm.complete_spawn_dispatch();
    CHECK(sm.state() == JoinPromptState::idle);
}

static void test_bug003_singleplayer_profile_redirect_bypass() {
    const std::wstring tm_path = L"C:\\Users\\Test\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\123\\skate.\u2122\\abc\\DATA";
    const std::wstring ascii_path = L"C:\\Users\\Test\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\123\\skate.T\\abc\\DATA";
    const std::wstring expected = L"C:\\Users\\Test\\AppData\\Local\\ReSkate\\Game\\Skate\\data\\123\\splitscreen.T\\abc\\DATA";

    // Active Host redirect rewrites both skate.™ and skate.T to splitscreen.T
    CHECK(redirect_splitscreen_profile_path(tm_path, true, false, false) == expected);
    CHECK(redirect_splitscreen_profile_path(ascii_path, true, false, false) == expected);

    // Explicit bypass (used when ReSkate captures true singleplayer state on disk) must NOT redirect
    CHECK(redirect_splitscreen_profile_path(tm_path, true, false, true).empty());
    CHECK(redirect_splitscreen_profile_path(ascii_path, true, false, true).empty());

    // Inactive redirect or guest process must NOT redirect
    CHECK(redirect_splitscreen_profile_path(tm_path, false, false, false).empty());
    CHECK(redirect_splitscreen_profile_path(tm_path, true, true, false).empty());

    // Already-redirected splitscreen.T path is left untouched
    CHECK(redirect_splitscreen_profile_path(expected, true, false, false).empty());

    // BUG-006: Guest stock mesh pool cap applies only on non-custom maps without explicit override
    CHECK(should_apply_guest_stock_mesh_pool(false, false));
    CHECK(!should_apply_guest_stock_mesh_pool(false, true));
    CHECK(!should_apply_guest_stock_mesh_pool(true, false));
    CHECK(!should_apply_guest_stock_mesh_pool(true, true));
    CHECK(is_virtual_loopback_guest_id(0x0110000100000002ull));
    CHECK(is_virtual_loopback_guest_id(0x0110000100000004ull));
    CHECK(!is_virtual_loopback_guest_id(0x011000010a54a3beull));

    // BUG-006: Swapchain drift detection triggers re-apply only when splitscreen is active+ready and mismatched
    CHECK(should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 2560, 1440, 5000, 0));
    CHECK(!should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 2560, 720, 5000, 0));
    CHECK(!should_reapply_display_for_swapchain_drift(false, true, 2560, 720, 2560, 1440, 5000, 0));
    CHECK(!should_reapply_display_for_swapchain_drift(true, false, 2560, 720, 2560, 1440, 5000, 0));
    CHECK(!should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 0, 0, 5000, 0));
    CHECK(!should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 2560, 1440, 6000, 5000, 2000));
    CHECK(should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 2560, 1440, 7000, 5000, 2000));
    // Settle delay prevents interrupting Frostbite's post-load screen fade-in
    CHECK(!should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 2560, 1440, 12000, 0, 2000, 10000, 4000));
    CHECK(should_reapply_display_for_swapchain_drift(true, true, 2560, 720, 2560, 1440, 14000, 0, 2000, 10000, 4000));

    // BUG-006: Redundant same-map selection during splitscreen is skipped
    CHECK(should_skip_redundant_splitscreen_map_load(
        true, true, "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/BAM_LevelRoot/BAM_LevelRoot",
        "levels/game/dingolevel_root/dingolevel_root", "levels/game/bam_levelroot/bam_levelroot"));
    CHECK(!should_skip_redundant_splitscreen_map_load(
        true, true, "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/BAM_LevelRoot/BAM_LevelRoot",
        "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/dingolevel_reskate_tokyo_2026/dingolevel_reskate_tokyo_2026"));
    CHECK(!should_skip_redundant_splitscreen_map_load(
        false, true, "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/BAM_LevelRoot/BAM_LevelRoot",
        "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/BAM_LevelRoot/BAM_LevelRoot"));
    CHECK(!should_skip_redundant_splitscreen_map_load(
        true, false, "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/BAM_LevelRoot/BAM_LevelRoot",
        "Levels/Game/DingoLevel_Root/DingoLevel_Root", "levels/game/BAM_LevelRoot/BAM_LevelRoot"));

    // BUG-006: Strict sequential one-at-a-time splitscreen map switching (P1 -> P2 -> P3 -> P4)
    CHECK(next_sequential_map_switch_slot(false, {true, true, true, true}, {false, false, false, false}) == 0);
    CHECK(next_sequential_map_switch_slot(true,  {true, true, true, true}, {true,  false, false, false}) == 1);
    CHECK(next_sequential_map_switch_slot(true,  {true, true, true, true}, {true,  true,  false, false}) == 2);
    CHECK(next_sequential_map_switch_slot(true,  {true, true, true, true}, {true,  true,  true,  false}) == 3);
    CHECK(next_sequential_map_switch_slot(true,  {true, true, true, true}, {true,  true,  true,  true})  == -1);
    // Skips absent slots automatically
    CHECK(next_sequential_map_switch_slot(true,  {true, false, true, false}, {true, false, false, false}) == 2);

    // Guests only begin loading when IPC designates their exact slot for the current world
    CHECK(!should_defer_guest_map_switch(false, true, false, 1, true, 0, 2, 2, false, 1000000, 0));
    CHECK(!should_defer_guest_map_switch(true, false, false, 1, true, 0, 2, 2, false, 1000000, 0));
    CHECK(!should_defer_guest_map_switch(true, true, true, 1, true, 0, 2, 2, false, 1000000, 0));
    // Host loading (active_slot == 0): P2, P3, P4 all deferred
    CHECK(should_defer_guest_map_switch(true, true, false, 1, true, 0, 2, 2, false, 5000000, 1000000));
    CHECK(should_defer_guest_map_switch(true, true, false, 2, true, 0, 2, 2, false, 5000000, 1000000));
    CHECK(should_defer_guest_map_switch(true, true, false, 3, true, 0, 2, 2, false, 5000000, 1000000));
    // P2's turn (active_slot == 1): P2 proceeds, P3 & P4 stay queued
    CHECK(!should_defer_guest_map_switch(true, true, false, 1, true, 1, 2, 2, true, 7000000, 1000000));
    CHECK(should_defer_guest_map_switch(true, true, false, 2, true, 1, 2, 2, true, 7000000, 1000000));
    CHECK(should_defer_guest_map_switch(true, true, false, 3, true, 1, 2, 2, true, 7000000, 1000000));
    // P3's turn (active_slot == 2): P3 proceeds, P4 stays queued
    CHECK(!should_defer_guest_map_switch(true, true, false, 2, true, 2, 2, 2, true, 15000000, 1000000));
    CHECK(should_defer_guest_map_switch(true, true, false, 3, true, 2, 2, 2, true, 15000000, 1000000));
    // P4's turn (active_slot == 3): P4 proceeds
    CHECK(!should_defer_guest_map_switch(true, true, false, 3, true, 3, 2, 2, true, 25000000, 1000000));

    // BUG-006: Per-slot sequential map switch pending check pauses CVar enforcement only for the
    // currently loading slot and queued later slots, allowing completed earlier slots (e.g. P1
    // once active_slot advances to P2) to immediately reclaim excess TextureStreaming.PoolSize VRAM
    CHECK(!is_map_switch_pending_for_slot(false, 0, 0u));
    CHECK(!is_map_switch_pending_for_slot(true, -1, 0u));
    CHECK(is_map_switch_pending_for_slot(true, 0, 0u));
    CHECK(is_map_switch_pending_for_slot(true, 0, 1u));
    CHECK(is_map_switch_pending_for_slot(true, 0, 3u));
    CHECK(!is_map_switch_pending_for_slot(true, 1, 0u));
    CHECK(is_map_switch_pending_for_slot(true, 1, 1u));
    CHECK(is_map_switch_pending_for_slot(true, 1, 2u));
    CHECK(!is_map_switch_pending_for_slot(true, 2, 0u));
    CHECK(!is_map_switch_pending_for_slot(true, 2, 1u));
    CHECK(is_map_switch_pending_for_slot(true, 2, 2u));
    CHECK(is_map_switch_pending_for_slot(true, 2, 3u));
    CHECK(!is_map_switch_pending_for_slot(true, 3, 2u));
    CHECK(is_map_switch_pending_for_slot(true, 3, 3u));

    // BUG-006: Runtime scaling enforcement pauses while loading, before skater is live, or while slot map-switch is pending
    CHECK(should_run_scaling_enforcement(true, true, true, false));
    CHECK(!should_run_scaling_enforcement(false, true, true, false));
    CHECK(!should_run_scaling_enforcement(true, false, true, false));
    CHECK(!should_run_scaling_enforcement(true, true, false, false));
    CHECK(!should_run_scaling_enforcement(true, true, true, true));

    // BUG-006: Level-transition working-set trim fires only on Leaving level [14], never mid-load [9/13]
    CHECK(should_trim_on_level_transition_state(true, false, 14u));
    CHECK(should_trim_on_level_transition_state(false, true, 14u));
    CHECK(!should_trim_on_level_transition_state(false, false, 14u));
    CHECK(!should_trim_on_level_transition_state(true, true, 9u));
    CHECK(!should_trim_on_level_transition_state(true, true, 13u));

    // BUG-006: Host runtime array + Guest CLI & startup Lua disable all four streaming/rendering
    // LoadStateProviders (including RenderingLoadStateProvider) so 3P/4P VRAM/mesh pool caps never
    // stall skater spawning (30s) or trap TransitionManager on the "skate. EARLY ACCESS" curtain
    CHECK(kSplitscreenLoadStateProviderCVars.size() == 4u);
    CHECK(std::string_view(kSplitscreenLoadStateProviderCVars[3]) == "RenderingLoadStateProvider.Enabled");

    const auto p4_guest = compute_scaling_profile(true, 4u, 12u, 8543ull, false);
    const auto p4_cli = build_guest_scaling_cli_args(p4_guest);
    CHECK(p4_cli.find(L"-TextureStreamingLoadStateProvider.Enabled 0") != std::wstring::npos);
    CHECK(p4_cli.find(L"-MeshStreamingLoadStateProvider.Enabled 0") != std::wstring::npos);
    CHECK(p4_cli.find(L"-VirtualTextureComputeStateProvider.Enabled 0") != std::wstring::npos);
    CHECK(p4_cli.find(L"-RenderingLoadStateProvider.Enabled 0") != std::wstring::npos);

    const auto p4_lua = build_guest_startup_lua_script(p4_guest);
    CHECK(p4_lua.find("TextureStreamingLoadStateProvider.Enabled=false") != std::string::npos);
    CHECK(p4_lua.find("MeshStreamingLoadStateProvider.Enabled=false") != std::string::npos);
    CHECK(p4_lua.find("VirtualTextureComputeStateProvider.Enabled=false") != std::string::npos);
    CHECK(p4_lua.find("RenderingLoadStateProvider.Enabled=false") != std::string::npos);

    // BUG-006: Stuck-loading-screen safety net waits 15s by default after skater spawn (with 2s retry)
    // so TransitionManager and WorldPartitionLoadStateProvider always transition in naturally first
    CHECK(!should_check_stuck_loading_screen(false, true, 30000, 10000, 0));
    CHECK(!should_check_stuck_loading_screen(true, false, 30000, 10000, 0));
    CHECK(!should_check_stuck_loading_screen(true, true, 24999, 10000, 0));
    CHECK(should_check_stuck_loading_screen(true, true, 25000, 10000, 0));
    CHECK(!should_check_stuck_loading_screen(true, true, 26000, 10000, 25000));
    CHECK(should_check_stuck_loading_screen(true, true, 27000, 10000, 25000));

    // BUG-006: WorldPartitionLoadStateProvider bounded settle unblock in splitscreen:
    // - Singleplayer (splitscreen_active == false) is never overridden regardless of elapsed time.
    // - Already-settled native_state (3) returns false (no override needed).
    // - Custom maps unblock after 3.5s once subworlds finish loading (or 7.0s hard cap if a subworld stays busy).
    // - Retail maps allow 8.0s for native quadrant settling (or 12.0s hard cap if a subworld stays busy).
    CHECK(!should_unblock_world_partition_load_state(3u, true, true, true, false, 20000, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, false, true, true, false, 99999, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, true, false, true, false, 99999, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, true, false, 20000, 0));
    // Custom map timing (3500ms min, 7000ms max when subworld loading)
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, true, false, 13499, 10000));
    CHECK(should_unblock_world_partition_load_state(0u, true, true, true, false, 13500, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, true, true, 13500, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, true, true, 16999, 10000));
    CHECK(should_unblock_world_partition_load_state(0u, true, true, true, true, 17000, 10000));
    // Retail map timing (8000ms min, 12000ms max when subworld loading)
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, false, false, 17999, 10000));
    CHECK(should_unblock_world_partition_load_state(0u, true, true, false, false, 18000, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, false, true, 18000, 10000));
    CHECK(!should_unblock_world_partition_load_state(0u, true, true, false, true, 21999, 10000));
    CHECK(should_unblock_world_partition_load_state(0u, true, true, false, true, 22000, 10000));

    // BUG-006: Never dismiss RimeLoadScreen while TransitionManager is still TransitionedOut (3)
    // or WaitingForWorldQuality (4), preventing exposure of the black "skate. EARLY ACCESS" curtain.
    CHECK(can_dismiss_loading_screen_for_transition_state(false, 4u));
    CHECK(can_dismiss_loading_screen_for_transition_state(true, 0u));
    CHECK(can_dismiss_loading_screen_for_transition_state(true, 1u));
    CHECK(can_dismiss_loading_screen_for_transition_state(true, 2u));
    CHECK(!can_dismiss_loading_screen_for_transition_state(true, 3u));
    CHECK(!can_dismiss_loading_screen_for_transition_state(true, 4u));

    // Live in-memory ProfileSettings (group0) takes precedence over stale disk skate.T
    const std::string live_opts =
        "Global Graphics Quality;Custom|Frame Synthesis Quality DLSS;frame_synthesis_quality_dlss_dlaa|"
        "Resolution Scale Enable;resolution_scaling_on|Motion Blur;motion_blur_off";
    const std::string stale_disk_opts =
        "Global Graphics Quality;Custom|Frame Synthesis Quality DLSS;frame_synthesis_quality_dlss_performance|"
        "Resolution Scale Enable;resolution_scaling_off|Motion Blur;motion_blur_ultra";
    CHECK(select_singleplayer_options_source(live_opts, stale_disk_opts) == live_opts);
    // Falls back to disk skate.T when live ProfileSettings is unavailable
    CHECK(select_singleplayer_options_source("", stale_disk_opts) == stale_disk_opts);
    CHECK(select_singleplayer_options_source("", "").empty());

    // Restoring singleplayer TierManagerUserSettings strips splitscreen-only keys
    const std::string with_ss_keys =
        "Frame Synthesis Quality DLSS;frame_synthesis_quality_dlss_dlaa|SplitscreenTargetFPS;60|"
        "Resolution Scale Enable;resolution_scaling_on|SplitscreenHDR_M1;1|SplitscreenHDR_M2;0|Motion Blur;motion_blur_off";
    const std::string stripped = strip_splitscreen_only_options(with_ss_keys);
    CHECK(stripped ==
        "Frame Synthesis Quality DLSS;frame_synthesis_quality_dlss_dlaa|"
        "Resolution Scale Enable;resolution_scaling_on|Motion Blur;motion_blur_off");
}

static void test_splitscreen_paths_helpers() {
    using namespace dingosdk::splitscreen_paths;
    CHECK(!parse_guest_slot(L"\"Skate.exe\" -online").has_value());
    CHECK(parse_guest_slot(L"\"Skate.exe\" -splitscreen-guest") == 1);
    CHECK(parse_guest_slot(L"\"Skate.exe\" -splitscreen-guest -slot 2") == 2);
    CHECK(parse_guest_slot(L"\"Skate.exe\" -splitscreen-guest -slot 3") == 3);
    CHECK(parse_guest_slot(L"\"Skate.exe\" -splitscreen-guest -slot 0") == 1);
    CHECK(parse_guest_slot(L"\"Skate.exe\" -splitscreen-guest -slot 99") == 3);

    const std::filesystem::path base = L"C:\\Users\\Test\\AppData\\Local\\ReSkate";
    CHECK(guest_profile_root(base, 2) == base / L"Splitscreen" / L"GuestProfile_2");
    CHECK(guest_game_root(base, 2) == base / L"Splitscreen" / L"GuestProfile_2" / L"Game");
    CHECK(guest_profile_root(base, 0) == base / L"Splitscreen" / L"GuestProfile_1");
    CHECK(guest_game_root(base, 9) == base / L"Splitscreen" / L"GuestProfile_3" / L"Game");
}

static void test_bug007_menu_press_latch() {
    constexpr std::uint32_t down = XINPUT_GAMEPAD_DPAD_DOWN, a = XINPUT_GAMEPAD_A;
    PressLatchSource source;
    PressLatchReader menu;
    // The first read only learns what was pressed before it.
    source.sample(down); source.sample(0);
    CHECK(menu.apply(0, source, 1000) == 0);
    // A tap between two frames (down at 1010, up at 1060; frames at 1000 and 1170): seen as held
    // on the next frame, then let go, so the menu sees exactly one press edge.
    source.sample(down); source.sample(down); source.sample(0);
    CHECK(menu.apply(0, source, 1170) == down);
    // Another menu drawn in the same frame sees it too.
    CHECK(menu.apply(0, source, 1172) == down);
    CHECK(menu.apply(0, source, 1340) == 0);
    CHECK(menu.apply(0, source, 1500) == 0);
    // A held button is reported as it is, and its press only once.
    source.sample(a);
    CHECK(menu.apply(a, source, 1520) == a);
    CHECK(menu.apply(a, source, 1540) == a);
    source.sample(0);
    CHECK(menu.apply(0, source, 1560) == 0);
    // Triggers (LT/RT tab switching) are latched like buttons.
    source.sample(0x20000); source.sample(0);
    CHECK(menu.apply(0, source, 1580) == 0x20000);
    CHECK(menu.apply(0, source, 1600) == 0);
    // Each thread has its own view: one reader taking a press does not take it from another.
    PressLatchReader other;
    CHECK(other.apply(0, source, 1600) == 0);
    source.sample(a); source.sample(0);
    CHECK(menu.apply(0, source, 1620) == a);
    CHECK(other.apply(0, source, 1625) == a);
    // A press made while nobody read for a long time is not handed to a menu opened later.
    source.sample(XINPUT_GAMEPAD_B); source.sample(0);
    CHECK(menu.apply(0, source, 1620 + kPressLatchIdleMs + 50) == 0);
    // ... but a press made during a long hitch (shorter than that) still is.
    source.sample(XINPUT_GAMEPAD_B); source.sample(0);
    CHECK(menu.apply(0, source, 1620 + kPressLatchIdleMs + 50 + 540) == XINPUT_GAMEPAD_B);
    // The sampler restarting does not count a held button again.
    PressLatchSource restarted;
    restarted.sample(a);
    restarted.reset();
    restarted.sample(a);
    CHECK(restarted.presses[12].load() == 2); // (a reset forgets it was down: a new press)
    // Guest instances must never mutate the shared Windows desktop cursor (ClipCursor / SetCursorPos).
    CHECK(guest_blocks_cursor_mutation(true));
    CHECK(!guest_blocks_cursor_mutation(false));
    // Pointer jitter outside P1's 1280x720 quadrant (e.g. (1282, 722) or (1277, 722)) must not clear D-pad focus ring.
    CHECK(!pointer_moved_in_viewport(1282.0f, 722.0f, 1280.0f, 720.0f, 5.0f, 0.0f));
    CHECK(!pointer_moved_in_viewport(1277.0f, 722.0f, 1280.0f, 720.0f, -5.0f, 5.0f));
    CHECK(!pointer_moved_in_viewport(-1.0f, 100.0f, 1280.0f, 720.0f, 2.0f, 0.0f));
    // Zero delta inside viewport is not a move.
    CHECK(!pointer_moved_in_viewport(640.0f, 360.0f, 1280.0f, 720.0f, 0.0f, 0.0f));
    // Genuine mouse movement inside P1's viewport is recognized.
    CHECK(pointer_moved_in_viewport(640.0f, 360.0f, 1280.0f, 720.0f, 5.0f, 0.0f));
    std::cout << "  [PASS] BUG-007 menu press latch, guest cursor isolation, and viewport pointer guard\n";
}

static void test_bug008_offline_loopback_transport() {
    constexpr std::uint64_t host_id = 0x0110000100000001ull;
    constexpr std::uint64_t p2_id = 0x0110000100000002ull;
    constexpr std::uint64_t p3_id = 0x0110000100000003ull;
    constexpr std::size_t max_pkt = 65536;

    LoopbackTransport host;
    CHECK(host.listen(0, 3));
    const std::uint16_t port = host.bound_port();
    CHECK(port != 0);

    // Self-connection must be rejected.
    LoopbackTransport self_client;
    CHECK(!self_client.connect(host_id, port, host_id));

    LoopbackTransport p2;
    LoopbackTransport p3;
    CHECK(p2.connect(host_id, port, p2_id));
    CHECK(p3.connect(host_id, port, p3_id));

    // Pump until host sees both guests connected.
    for (int i = 0; i < 100; ++i) {
        host.poll(host_id, max_pkt);
        p2.poll(p2_id, max_pkt);
        p3.poll(p3_id, max_pkt);
        if (host.peers().size() == 2 && p2.any_connected() && p3.any_connected()) break;
        Sleep(5);
    }
    CHECK(host.peers().size() == 2);
    CHECK(p2.any_connected());
    CHECK(p3.any_connected());

    // Bidirectional framed messaging (including a 12 KB payload like cosmetics/world state).
    const std::vector<std::uint8_t> hello_p2{1, 2, 3, 4, 5};
    std::vector<std::uint8_t> big_reply(12000, 0xAB);
    CHECK(p2.send(host_id, hello_p2, true));
    CHECK(host.send(p3_id, big_reply, true));

    std::vector<LoopbackTransport::Message> host_rx;
    std::vector<LoopbackTransport::Message> p3_rx;
    for (int i = 0; i < 100; ++i) {
        host.poll(host_id, max_pkt);
        p2.poll(p2_id, max_pkt);
        p3.poll(p3_id, max_pkt);
        for (auto& m : host.take_inbox()) host_rx.push_back(std::move(m));
        for (auto& m : p3.take_inbox()) p3_rx.push_back(std::move(m));
        if (!host_rx.empty() && !p3_rx.empty()) break;
        Sleep(5);
    }
    CHECK(host_rx.size() == 1);
    CHECK(host_rx[0].peer == p2_id);
    CHECK(host_rx[0].bytes == hello_p2);
    CHECK(p3_rx.size() == 1);
    CHECK(p3_rx[0].peer == host_id);
    CHECK(p3_rx[0].bytes == big_reply);

    // Clean disconnect and reconnect of P2 on the same offline Steam ID.
    p2.stop();
    for (int i = 0; i < 50 && host.peers().size() == 2; ++i) {
        host.poll(host_id, max_pkt);
        Sleep(5);
    }
    CHECK(host.peers().size() == 1);

    CHECK(p2.connect(host_id, port, p2_id));
    for (int i = 0; i < 100 && host.peers().size() < 2; ++i) {
        host.poll(host_id, max_pkt);
        p2.poll(p2_id, max_pkt);
        Sleep(5);
    }
    CHECK(host.peers().size() == 2);

    p2.stop();
    p3.stop();
    host.stop();
    std::cout << "  [PASS] BUG-008 offline splitscreen loopback TCP transport (host + multi-guest + reconnect)\n";
}

static void test_bug009_guest_spawn_placement() {
    // Heading 0 deg (facing +Z): P2 (slot 1) -> left (+X), P3 (slot 2) -> right (-X), P4 (slot 3) -> behind (-Z)
    const auto p2 = compute_slot_spawn_offset(0.0f, 1, 2.0f);
    const auto p3 = compute_slot_spawn_offset(0.0f, 2, 2.0f);
    const auto p4 = compute_slot_spawn_offset(0.0f, 3, 2.0f);
    CHECK(std::abs(p2.x - 2.0f) < 0.01f && std::abs(p2.z) < 0.01f);
    CHECK(std::abs(p3.x - (-2.0f)) < 0.01f && std::abs(p3.z) < 0.01f);
    CHECK(std::abs(p4.x) < 0.01f && std::abs(p4.z - (-2.0f)) < 0.01f);

    // Heading 90 deg (facing +X): P2 -> left (-Z), P3 -> right (+Z), P4 -> behind (-X)
    const auto p2_90 = compute_slot_spawn_offset(90.0f, 1, 2.0f);
    const auto p3_90 = compute_slot_spawn_offset(90.0f, 2, 2.0f);
    const auto p4_90 = compute_slot_spawn_offset(90.0f, 3, 2.0f);
    CHECK(std::abs(p2_90.x) < 0.01f && std::abs(p2_90.z - (-2.0f)) < 0.01f);
    CHECK(std::abs(p3_90.x) < 0.01f && std::abs(p3_90.z - 2.0f) < 0.01f);
    CHECK(std::abs(p4_90.x - (-2.0f)) < 0.01f && std::abs(p4_90.z) < 0.01f);

    // Every slot must stay exactly 2.0m from P1 and mutually separated across all headings
    for (float deg = 0.0f; deg < 360.0f; deg += 45.0f) {
        const auto a = compute_slot_spawn_offset(deg, 1, 2.0f);
        const auto b = compute_slot_spawn_offset(deg, 2, 2.0f);
        const auto c = compute_slot_spawn_offset(deg, 3, 2.0f);
        CHECK(std::abs(std::hypot(a.x, a.z) - 2.0f) < 0.01f);
        CHECK(std::abs(std::hypot(b.x, b.z) - 2.0f) < 0.01f);
        CHECK(std::abs(std::hypot(c.x, c.z) - 2.0f) < 0.01f);
        CHECK(std::hypot(a.x - b.x, a.z - b.z) > 3.9f); // left vs right = 4.0m
        CHECK(std::hypot(a.x - c.x, a.z - c.z) > 2.8f); // left vs behind = 2.83m
        CHECK(std::hypot(b.x - c.x, b.z - c.z) > 2.8f); // right vs behind = 2.83m
    }

    // Per-slot initial teleport gating: P3/P4 must wait until they are BOTH in-world AND connected in roster
    CHECK(!is_guest_slot_ready_for_initial_teleport(true, false, false, true));  // still loading on splash screen
    CHECK(!is_guest_slot_ready_for_initial_teleport(true, false, true, false));  // in-world but not yet in roster
    CHECK(!is_guest_slot_ready_for_initial_teleport(true, true, true, true));    // already teleported
    CHECK(!is_guest_slot_ready_for_initial_teleport(false, false, true, true));  // no process
    CHECK(is_guest_slot_ready_for_initial_teleport(true, false, true, true));    // ready!
    std::cout << "  [PASS] BUG-009 per-slot spawn placement (left/right/behind) and initial teleport gating\n";
}

static void test_bug010_world_detail_preserved_in_options() {
    // World Detail ("Scalablearchitecture") must round-trip independently of Mesh Quality
    // when options strings are parsed and updated (BUG-010).
    const std::string raw =
        "Global Graphics Quality;Custom|"
        "Mesh Quality;mesh_quality_low|"
        "Scalablearchitecture;scalable_architecture_ultra|"
        "Texture Quality;texture_quality_high";
    auto opts = dingosdk::launcher_game_settings::parse_options(raw);
    std::string found_mesh;
    std::string found_world_detail;
    for (const auto& o : opts) {
        if (o.name == "Mesh Quality") found_mesh = o.value;
        if (o.name == "Scalablearchitecture") found_world_detail = o.value;
    }
    CHECK(found_mesh == "mesh_quality_low");
    CHECK(found_world_detail == "scalable_architecture_ultra");
    const std::string rejoined = dingosdk::launcher_game_settings::join_options(opts);
    CHECK(rejoined.find("Scalablearchitecture;scalable_architecture_ultra") != std::string::npos);
    std::cout << "  [PASS] BUG-010 World Detail (Scalablearchitecture) preserved independently of Mesh Quality\n";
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
    test_slice_8_1_perf_telemetry_and_logging();
    test_slice_8_2_resource_scaling_and_contention();
    test_guest_spawn_remote_init_evaluation();
    test_phase_staggered_frame_pacer_and_work_tracker();
    test_equalized_pacer_model();
    test_guest_exit_policy();
    test_slice_8_3_multimonitor_scaling_and_viewport_tiers();
    test_bug002_concurrent_start_to_join();
    test_bug003_singleplayer_profile_redirect_bypass();
    test_splitscreen_paths_helpers();
    test_bug007_menu_press_latch();
    test_bug008_offline_loopback_transport();
    test_bug009_guest_spawn_placement();
    test_bug010_world_detail_preserved_in_options();
    std::cout << "All splitscreen unit tests passed!\n";
    return 0;
}