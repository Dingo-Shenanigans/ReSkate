-- Splitscreen Multiplayer Plugin for ReSkate
-- Architecture: Multi-instance Couch Co-Op with Isolated Controller Routing & Dedicated Graphics Profile

local is_guest = reskate.splitscreen.is_guest and reskate.splitscreen.is_guest() or false
local current_tab = 1
local last_ss_active = nil
local session_start_time = 0.0
local sustained_headroom_sec = 0.0
local guest_perf = {avg_ft = 16.6, low_ft = 16.6, last_seen = 0}

-- ============================================================================
-- String Overrides & Native Menu Integration
-- ============================================================================

local graphics_keys = {
    "ID_GRAPHICS",
    "ID_MENU_GRAPHICS",
    "ID_SETTINGS_GRAPHICS",
    "ID_PAUSE_GRAPHICS",
    "ID_OPTIONS_GRAPHICS",
    "GRAPHICS"
}

local function update_graphics_strings(active)
    if not (reskate.strings and reskate.strings.set) then return end
    local title = active and "Splitscreen Graphics" or "Graphics"
    for _, k in ipairs(graphics_keys) do
        reskate.strings.set(k, title)
    end
end

if is_guest and reskate.strings and reskate.strings.set then
    local drop_out_keys = {
        "ID_MENU_QUIT",
        "ID_MENU_QUITGAME",
        "ID_MENU_QUIT_GAME",
        "ID_PAUSE_QUIT",
        "ID_PAUSE_QUIT_GAME",
        "ID_PAUSE_QUITGAME",
        "ID_QUIT_GAME",
        "ID_QUIT",
        "ID_UI_PAUSE_QUIT",
        "ID_UI_PAUSE_QUIT_GAME",
        "ID_UI_QUIT_GAME",
        "ID_UI_QUIT",
        "ID_LEAVE_GAME",
        "ID_EXIT_GAME",
        "ID_PAUSE_MENU_QUIT",
        "ID_PAUSE_MENU_QUIT_GAME",
        "ID_OPTIONS_QUIT",
        "ID_COMMON_QUIT",
        "ID_COMMON_QUIT_GAME",
        "ID_GLOBAL_QUIT",
        "ID_GLOBAL_QUIT_GAME",
        "ID_MAINMENU_QUIT",
        "ID_MAINMENU_QUIT_GAME",
        "ID_GENERIC_QUIT"
    }
    for _, k in ipairs(drop_out_keys) do
        reskate.strings.set(k, "Drop Out")
    end
    reskate.log("Splitscreen guest: Drop Out localization overrides registered.")
end

-- ============================================================================
-- Cross-Instance IPC Messaging (Slice 2.4, Decision 37)
-- ============================================================================

local function log_verbose(msg)
    if reskate.splitscreen.is_verbose_logging and reskate.splitscreen.is_verbose_logging() then
        reskate.log(msg)
    end
end

local function send_ipc(payload)
    if not (reskate.net and reskate.net.send) then return end
    if not (reskate.session and reskate.session.active and reskate.session.active()) then return end
    local ok, text = pcall(reskate.json.encode, payload)
    if not ok then return end
    pcall(function()
        reskate.net.send("all", text)
        log_verbose(string.format("[Splitscreen IPC] Sent %s: %s", tostring(payload.type), text))
    end)
end

reskate.on("message", function(from, text)
    local ok, msg = pcall(reskate.json.decode, text)
    if not ok or type(msg) ~= "table" or not msg.type then return end
    local sender = type(from) == "table" and (from.name or tostring(from.id)) or "peer"
    log_verbose(string.format("[Splitscreen IPC] Received %s from %s: %s", tostring(msg.type), sender, text))

    if msg.type == "layout" then
        if is_guest then
            if msg.layout then reskate.splitscreen.set_layout(msg.layout) end
            if msg.preserve_aspect ~= nil then reskate.splitscreen.set_preserve_aspect_ratio(msg.preserve_aspect) end
        end
    elseif msg.type == "graphics" then
        if is_guest then
            if msg.preset then reskate.splitscreen.set_graphics_preset(msg.preset) end
            if msg.fps then reskate.splitscreen.set_target_framerate(msg.fps) end
            if msg.show_fps ~= nil then reskate.splitscreen.set_show_fps(msg.show_fps) end
            if msg.tier_key and msg.tier_val then
                reskate.splitscreen.apply_tier_setting(msg.tier_key, msg.tier_val)
                reskate.splitscreen.request_tier_rebuild()
            end
        end
    elseif msg.type == "perf" then
        if not is_guest then
            guest_perf.avg_ft = msg.avg_ft or 16.6
            guest_perf.low_ft = msg.low_ft or 16.6
            guest_perf.last_seen = os.clock()
        end
    elseif msg.type == "audio" then
        if is_guest then
            if msg.mode then reskate.splitscreen.set_audio_mode(msg.mode) end
            if msg.inverted ~= nil and reskate.splitscreen.set_audio_inverted then
                reskate.splitscreen.set_audio_inverted(msg.inverted)
            end
        end
    elseif msg.type == "dropout" then
        if not is_guest then
            reskate.log("[Splitscreen IPC] Received dropout notification from Guest. Despawning Player 2.")
            if reskate.splitscreen.is_p2_spawned() then
                reskate.splitscreen.despawn_p2()
                reskate.ui.toast("Player 2 dropped out", "info")
            end
        end
    end
end)

reskate.on("player_joined", function(player)
    local name = type(player) == "table" and (player.name or tostring(player.id)) or "player"
    log_verbose("[Splitscreen] player_joined event: " .. name)
    if not is_guest and reskate.splitscreen.is_p2_spawned() then
        session_start_time = os.clock()
        sustained_headroom_sec = 0.0
        -- Sync current layout, graphics, and audio configuration to the joined guest
        local lay = reskate.splitscreen.get_layout()
        local preserve = reskate.splitscreen.is_preserve_aspect_ratio()
        send_ipc({type = "layout", layout = lay, preserve_aspect = preserve})

        local preset = reskate.splitscreen.get_graphics_preset()
        local fps = reskate.splitscreen.get_target_framerate()
        local show_fps = reskate.splitscreen.is_show_fps()
        send_ipc({type = "graphics", preset = preset, fps = fps, show_fps = show_fps})

        local audio = reskate.splitscreen.get_audio_mode()
        local inverted = reskate.splitscreen.is_audio_inverted and reskate.splitscreen.is_audio_inverted() or false
        send_ipc({type = "audio", mode = audio, inverted = inverted})
    end
end)

-- ============================================================================
-- Options & Mapping Tables
-- ============================================================================

local function get_layout_choices()
    local monitors = reskate.splitscreen.monitor_count()
    if monitors >= 2 then
        return {"Horizontal (Top / Bottom)", "Vertical (Left / Right)", "Multi-Monitor (Dual Screen)"}
    end
    return {"Horizontal (Top / Bottom)", "Vertical (Left / Right)"}
end

local function get_layout_index()
    local lay = reskate.splitscreen.get_layout()
    if lay == "multi_monitor" then return 3 end
    if lay == "vertical" then return 2 end
    return 1
end

local function set_layout_by_index(idx)
    local lay_name = "horizontal"
    if idx == 3 then
        lay_name = "multi_monitor"
    elseif idx == 2 then
        lay_name = "vertical"
    end
    reskate.splitscreen.set_layout(lay_name)
    send_ipc({type = "layout", layout = lay_name, preserve_aspect = reskate.splitscreen.is_preserve_aspect_ratio()})
end

local function get_audio_choices()
    return {"Combined (Default Stereo Mix)", "Separated (L/R Earbud Split)", "Mute Player 2"}
end

local function get_audio_index()
    local mode = reskate.splitscreen.get_audio_mode()
    if mode == "spatial_pan" then return 2 end
    if mode == "mute_guest" then return 3 end
    return 1
end

local function set_audio_by_index(idx)
    local mode = "full_both"
    if idx == 2 then
        mode = "spatial_pan"
    elseif idx == 3 then
        mode = "mute_guest"
    end
    reskate.splitscreen.set_audio_mode(mode)
    local inverted = reskate.splitscreen.is_audio_inverted and reskate.splitscreen.is_audio_inverted() or false
    send_ipc({type = "audio", mode = mode, inverted = inverted})
end

local function get_pad_choices()
    local choices = {}
    for i = 0, 3 do
        local connected = reskate.splitscreen.is_pad_connected(i)
        local status = connected and "Connected" or "Disconnected"
        table.insert(choices, string.format("Gamepad %d (Slot %d) [%s]", i + 1, i, status))
    end
    return choices
end

-- Preset mappings
local preset_names = {"Low", "Medium", "High", "Ultra", "Custom"}
local preset_tier_keys = {
    Low = "global_graphics_quality_low",
    Medium = "global_graphics_quality_medium",
    High = "global_graphics_quality_high",
    Ultra = "global_graphics_quality_ultra"
}

-- Frame rate mappings
local fps_names = {"30 FPS", "60 FPS", "120 FPS", "Unlimited"}
local fps_tier_keys = {
    ["30 FPS"] = "target_30_present_tltr",
    ["60 FPS"] = "target_60_present_tltr",
    ["120 FPS"] = "target_120_present",
    ["Unlimited"] = "target_uncapped_present_tltr"
}

-- VSync mappings
local vsync_names = {"Off", "On", "Every 2nd refresh", "Every 3rd refresh", "Every 4th refresh"}
local vsync_tier_keys = {
    ["Off"] = "v_sync_off",
    ["On"] = "v_sync_on",
    ["Every 2nd refresh"] = "v_sync_1_2",
    ["Every 3rd refresh"] = "v_sync_1_3",
    ["Every 4th refresh"] = "v_sync_1_4"
}

-- Resolution scaling
local scale_names = {"50%", "60%", "70%", "80%", "90%", "100%"}
local scale_tier_keys = {
    ["50%"] = "resolution_scale_0_5_to_1",
    ["60%"] = "resolution_scale_0_6_to_1",
    ["70%"] = "resolution_scale_0_7_to_1",
    ["80%"] = "resolution_scale_0_8_to_1",
    ["90%"] = "resolution_scale_0_9_to_1",
    ["100%"] = "resolution_scale_1"
}

-- Upscaling modes
local upscaler_names = {"Off", "NVIDIA DLSS", "AMD FSR", "Intel XeSS"}
local upscaler_tier_keys = {
    ["Off"] = "frame_synthesis_mode_none",
    ["NVIDIA DLSS"] = "frame_synthesis_mode_dlss",
    ["AMD FSR"] = "frame_synthesis_mode_fsr",
    ["Intel XeSS"] = "frame_synthesis_mode_xe_ss"
}

-- DLSS quality
local dlss_names = {"Ultra Performance", "Performance", "Balanced", "Quality", "DLAA (native)"}
local dlss_tier_keys = {
    ["Ultra Performance"] = "frame_synthesis_quality_dlss_ultra_performance",
    ["Performance"] = "frame_synthesis_quality_dlss_performance",
    ["Balanced"] = "frame_synthesis_quality_dlss_balanced",
    ["Quality"] = "frame_synthesis_quality_dlss_quality",
    ["DLAA (native)"] = "frame_synthesis_quality_dlss_dlaa"
}

-- FSR quality
local fsr_names = {"Performance", "Balanced", "Quality", "Ultra Quality", "Native"}
local fsr_tier_keys = {
    ["Performance"] = "frame_synthesis_quality_fsr3_performance",
    ["Balanced"] = "frame_synthesis_quality_fsr3_balanced",
    ["Quality"] = "frame_synthesis_quality_fsr3_quality",
    ["Ultra Quality"] = "frame_synthesis_quality_fsr3_ultra_quality",
    ["Native"] = "frame_synthesis_quality_fsr3_native"
}

-- XeSS quality
local xess_names = {"Ultra Performance", "Performance", "Balanced", "Quality", "Ultra Quality", "Ultra Quality Plus", "Native"}
local xess_tier_keys = {
    ["Ultra Performance"] = "frame_synthesis_quality_xe_ss_ultra_performance",
    ["Performance"] = "frame_synthesis_quality_xe_ss_performance",
    ["Balanced"] = "frame_synthesis_quality_xe_ss_balanced",
    ["Quality"] = "frame_synthesis_quality_xe_ss_quality",
    ["Ultra Quality"] = "frame_synthesis_quality_xe_ss_ultra_quality",
    ["Ultra Quality Plus"] = "frame_synthesis_quality_xe_ss_ultra_quality_plus",
    ["Native"] = "frame_synthesis_quality_xe_ss_native"
}

-- Anti-aliasing (when Upscaler is Off)
local aa_names = {"Off", "FXAA", "SMAA", "TAA"}
local aa_tier_keys = {
    ["Off"] = "antialiasing_off",
    ["FXAA"] = "antialiasing_fxaa_medium",
    ["SMAA"] = "antialiasing_smaa",
    ["TAA"] = "antialiasing_temporal"
}

-- Ray-traced GI (GIBS)
local gibs_names = {"Off", "On"}
local gibs_tier_keys = {
    ["Off"] = "gibs_off",
    ["On"] = "gibs_on"
}

-- Global Illumination Grid (GI Grid)
local gi_grid_names = {"Low", "Medium", "High", "Ultra"}

-- Standard 4-level quality options (Low, Medium, High, Ultra)
local std_quality_names = {"Low", "Medium", "High", "Ultra"}

-- Performance sampler & dynamic auto-optimizer state (Slice 1.16, Decision 66)
local perf_samples = {}
local perf_sample_head = 1
local max_perf_samples = 90
local last_draw_time = nil
local last_eval_time = 0.0
local last_step_time = 0.0
local last_guest_report_time = 0.0
local last_p2_spawned = false

local function ensure_custom_preset()
    if reskate.splitscreen.get_graphics_preset() ~= "Custom" then
        reskate.splitscreen.set_graphics_preset("Custom")
    end
end

local function record_frame_time(dt_ms)
    perf_samples[perf_sample_head] = dt_ms
    perf_sample_head = (perf_sample_head % max_perf_samples) + 1
end

local function compute_rolling_perf()
    local count = #perf_samples
    if count < 5 then return 16.66, 16.66 end
    local sum = 0.0
    local sorted = {}
    for i = 1, count do
        local v = perf_samples[i]
        sum = sum + v
        sorted[i] = v
    end
    table.sort(sorted)
    local avg_ft = sum / count
    local p99_idx = math.max(1, math.floor(count * 0.99))
    local low_ft = sorted[p99_idx] or avg_ft
    return avg_ft, low_ft
end

local function get_tier_level(setting_key, prefix)
    local val = reskate.splitscreen.read_tier_setting(setting_key)
    for idx, name in ipairs(std_quality_names) do
        if val == (prefix .. "_" .. string.lower(name)) then
            return idx, name
        end
    end
    return 2, "Medium"
end

local function set_tier_level(setting_key, prefix, level_idx)
    if level_idx < 1 then level_idx = 1 elseif level_idx > 4 then level_idx = 4 end
    local name = std_quality_names[level_idx]
    local val = prefix .. "_" .. string.lower(name)
    reskate.splitscreen.apply_tier_setting(setting_key, val)
    send_ipc({type = "graphics", tier_key = setting_key, tier_val = val, preset = "Custom"})
    return name
end

local function update_auto_optimizer(now_clock)
    if is_guest then return end

    local is_spawned = reskate.splitscreen.is_p2_spawned and reskate.splitscreen.is_p2_spawned()
    if not is_spawned then
        sustained_headroom_sec = 0.0
        last_p2_spawned = false
        return
    end

    if not last_p2_spawned then
        last_p2_spawned = true
        session_start_time = now_clock
        sustained_headroom_sec = 0.0
        return
    end

    -- If multiplayer session isn't active or guest is still booting/connecting, keep warmup active
    if reskate.session and reskate.session.active and not reskate.session.active() then
        session_start_time = now_clock
        sustained_headroom_sec = 0.0
        return
    end

    -- Warmup grace period: allow 8 seconds after P2 spawn or join before dynamic optimization engages
    if (now_clock - session_start_time) < 8.0 then
        return
    end

    if not (reskate.splitscreen.is_optimize_graphics and reskate.splitscreen.is_optimize_graphics()) then
        sustained_headroom_sec = 0.0
        return
    end

    if (now_clock - last_eval_time) < 1.0 then return end
    last_eval_time = now_clock

    local target_fps_str = reskate.splitscreen.get_target_framerate and reskate.splitscreen.get_target_framerate() or "60 FPS"
    local target_fps = 60.0
    if target_fps_str:find("30") then target_fps = 30.0
    elseif target_fps_str:find("120") then target_fps = 120.0
    elseif target_fps_str:find("Unlimited") or target_fps_str:find("Uncapped") then
        return
    end

    local budget_ms = 1000.0 / target_fps
    local step_down_thresh = budget_ms / 0.95
    local headroom_thresh = budget_ms * 0.85

    local host_avg, host_low = compute_rolling_perf()
    local effective_avg = host_avg
    local effective_low = host_low

    if reskate.splitscreen.is_p2_spawned() and (now_clock - guest_perf.last_seen) < 3.0 then
        effective_avg = math.max(host_avg, guest_perf.avg_ft)
        effective_low = math.max(host_low, guest_perf.low_ft)
    end

    local is_over_budget = (effective_avg > step_down_thresh) or (effective_low > (budget_ms * 1.30))

    if is_over_budget then
        sustained_headroom_sec = 0.0
        if (now_clock - last_step_time) < 2.0 then return end

        -- 1. Dynamic resolution scaling engages (scales down toward minimum threshold)
        local dyn_res_on = reskate.splitscreen.read_tier_setting("Resolution Scale Enable") == "resolution_scaling_on"
        if not dyn_res_on then
            reskate.splitscreen.apply_tier_setting("Resolution Scale Enable", "resolution_scaling_on")
            reskate.splitscreen.apply_tier_setting("Resolution", "resolution_scale_0_9_to_1")
            ensure_custom_preset()
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Resolution Scale Enable", tier_val = "resolution_scaling_on", preset = "Custom"})
            send_ipc({type = "graphics", tier_key = "Resolution", tier_val = "resolution_scale_0_9_to_1", preset = "Custom"})
            last_step_time = now_clock
            log_verbose("[Auto-Optimizer] Step Down: Engaged Dynamic Resolution Scaling (90%)")
            return
        end

        local cur_scale = reskate.splitscreen.read_tier_setting("Resolution")
        local scale_order = {"resolution_scale_1", "resolution_scale_0_9_to_1", "resolution_scale_0_8_to_1", "resolution_scale_0_7_to_1", "resolution_scale_0_6_to_1", "resolution_scale_0_5_to_1"}
        local cur_s_idx = 1
        for i, k in ipairs(scale_order) do
            if cur_scale == k then cur_s_idx = i; break end
        end
        if cur_s_idx < #scale_order then
            local next_s = scale_order[cur_s_idx + 1]
            reskate.splitscreen.apply_tier_setting("Resolution", next_s)
            ensure_custom_preset()
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Resolution", tier_val = next_s, preset = "Custom"})
            last_step_time = now_clock
            log_verbose("[Auto-Optimizer] Step Down: Lowered Dynamic Resolution floor")
            return
        end

        -- 2. Shadows and Ambient Occlusion step down
        local sh_lvl = get_tier_level("Shadows", "shadows")
        if sh_lvl > 1 then
            set_tier_level("Shadows", "shadows", sh_lvl - 1)
            local cur_ao = reskate.splitscreen.read_tier_setting("Ambient Occlusion")
            if cur_ao == "ambient_occlusion_gtao_full" then
                reskate.splitscreen.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_gtao_half")
                send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_gtao_half", preset = "Custom"})
            elseif cur_ao == "ambient_occlusion_gtao_half" then
                reskate.splitscreen.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_ssao")
                send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_ssao", preset = "Custom"})
            elseif cur_ao == "ambient_occlusion_ssao" then
                reskate.splitscreen.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_off")
                send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_off", preset = "Custom"})
            end
            ensure_custom_preset()
            reskate.splitscreen.request_tier_rebuild()
            last_step_time = now_clock
            log_verbose("[Auto-Optimizer] Step Down: Reduced Shadows and Ambient Occlusion")
            return
        end

        -- 3. Volumetric lighting and effects quality step down
        local lt_lvl = get_tier_level("Lighting", "lighting")
        local fx_lvl = get_tier_level("Effects Quality", "effects_quality")
        if lt_lvl > 1 or fx_lvl > 1 then
            if lt_lvl > 1 then set_tier_level("Lighting", "lighting", lt_lvl - 1) end
            if fx_lvl > 1 then set_tier_level("Effects Quality", "effects_quality", fx_lvl - 1) end
            ensure_custom_preset()
            reskate.splitscreen.request_tier_rebuild()
            last_step_time = now_clock
            log_verbose("[Auto-Optimizer] Step Down: Reduced Lighting and Effects Quality")
            return
        end

        -- 4. Mesh LOD distances adjust
        local mesh_lvl = get_tier_level("Mesh Quality", "mesh_quality")
        if mesh_lvl > 1 then
            set_tier_level("Mesh Quality", "mesh_quality", mesh_lvl - 1)
            ensure_custom_preset()
            reskate.splitscreen.request_tier_rebuild()
            last_step_time = now_clock
            log_verbose("[Auto-Optimizer] Step Down: Reduced Mesh Quality")
            return
        end

        -- 5. Post-processing steps down
        local pp_lvl = get_tier_level("Post Process", "post_process")
        if pp_lvl > 1 then
            set_tier_level("Post Process", "post_process", pp_lvl - 1)
            ensure_custom_preset()
            reskate.splitscreen.request_tier_rebuild()
            last_step_time = now_clock
            log_verbose("[Auto-Optimizer] Step Down: Reduced Post-Processing")
            return
        end

    elseif (effective_avg < headroom_thresh) and (effective_low <= (budget_ms * 1.05)) then
        sustained_headroom_sec = sustained_headroom_sec + 1.0
        if sustained_headroom_sec >= 5.0 then
            sustained_headroom_sec = 0.0
            if (now_clock - last_step_time) < 3.0 then return end

            -- 1. Post-processing steps up
            local pp_lvl = get_tier_level("Post Process", "post_process")
            if pp_lvl < 4 then
                set_tier_level("Post Process", "post_process", pp_lvl + 1)
                ensure_custom_preset()
                reskate.splitscreen.request_tier_rebuild()
                last_step_time = now_clock
                log_verbose("[Auto-Optimizer] Step Up: Increased Post-Processing")
                return
            end

            -- 2. Mesh quality steps up
            local mesh_lvl = get_tier_level("Mesh Quality", "mesh_quality")
            if mesh_lvl < 4 then
                set_tier_level("Mesh Quality", "mesh_quality", mesh_lvl + 1)
                ensure_custom_preset()
                reskate.splitscreen.request_tier_rebuild()
                last_step_time = now_clock
                log_verbose("[Auto-Optimizer] Step Up: Increased Mesh Quality")
                return
            end

            -- 3. Volumetric lighting and effects quality step up
            local lt_lvl = get_tier_level("Lighting", "lighting")
            local fx_lvl = get_tier_level("Effects Quality", "effects_quality")
            if lt_lvl < 4 or fx_lvl < 4 then
                if lt_lvl < 4 then set_tier_level("Lighting", "lighting", lt_lvl + 1) end
                if fx_lvl < 4 then set_tier_level("Effects Quality", "effects_quality", fx_lvl + 1) end
                ensure_custom_preset()
                reskate.splitscreen.request_tier_rebuild()
                last_step_time = now_clock
                log_verbose("[Auto-Optimizer] Step Up: Increased Lighting and Effects Quality")
                return
            end

            -- 4. Shadows and Ambient Occlusion step up
            local sh_lvl = get_tier_level("Shadows", "shadows")
            if sh_lvl < 4 then
                set_tier_level("Shadows", "shadows", sh_lvl + 1)
                local cur_ao = reskate.splitscreen.read_tier_setting("Ambient Occlusion")
                if cur_ao == "ambient_occlusion_off" then
                    reskate.splitscreen.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_ssao")
                    send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_ssao", preset = "Custom"})
                elseif cur_ao == "ambient_occlusion_ssao" then
                    reskate.splitscreen.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_gtao_half")
                    send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_gtao_half", preset = "Custom"})
                elseif cur_ao == "ambient_occlusion_gtao_half" then
                    reskate.splitscreen.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_gtao_full")
                    send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_gtao_full", preset = "Custom"})
                end
                ensure_custom_preset()
                reskate.splitscreen.request_tier_rebuild()
                last_step_time = now_clock
                log_verbose("[Auto-Optimizer] Step Up: Increased Shadows and Ambient Occlusion")
                return
            end

            -- 5. Dynamic resolution floor scales up or turns off
            local cur_scale = reskate.splitscreen.read_tier_setting("Resolution")
            local scale_order = {"resolution_scale_1", "resolution_scale_0_9_to_1", "resolution_scale_0_8_to_1", "resolution_scale_0_7_to_1", "resolution_scale_0_6_to_1", "resolution_scale_0_5_to_1"}
            local cur_s_idx = 1
            for i, k in ipairs(scale_order) do
                if cur_scale == k then cur_s_idx = i; break end
            end
            if cur_s_idx > 1 then
                local next_s = scale_order[cur_s_idx - 1]
                reskate.splitscreen.apply_tier_setting("Resolution", next_s)
                ensure_custom_preset()
                reskate.splitscreen.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Resolution", tier_val = next_s, preset = "Custom"})
                last_step_time = now_clock
                log_verbose("[Auto-Optimizer] Step Up: Raised Dynamic Resolution floor")
                return
            else
                local dyn_res_on = reskate.splitscreen.read_tier_setting("Resolution Scale Enable") == "resolution_scaling_on"
                if dyn_res_on then
                    reskate.splitscreen.apply_tier_setting("Resolution Scale Enable", "resolution_scaling_off")
                    ensure_custom_preset()
                    reskate.splitscreen.request_tier_rebuild()
                    send_ipc({type = "graphics", tier_key = "Resolution Scale Enable", tier_val = "resolution_scaling_off", preset = "Custom"})
                    last_step_time = now_clock
                    log_verbose("[Auto-Optimizer] Step Up: Disabled Dynamic Resolution Scaling (native resolution attained)")
                    return
                end
            end
        end
    else
        sustained_headroom_sec = 0.0
    end
end

local function find_choice_index(choices, val)
    for i, choice in ipairs(choices) do
        if choice == val then return i end
    end
    return 1
end

-- ============================================================================
-- Native Menu Page: SPLITSCREEN
-- ============================================================================

reskate.menu.page("Splitscreen", function(ui)
    if is_guest then
        ui:card("Splitscreen Multiplayer", "Player 2 (Guest View)")

        ui:card("Guest Actions")
        if ui:button("btn_tp", "Teleport to Player 1") then
            reskate.splitscreen.teleport_p2_to_p1()
            reskate.ui.toast("Teleported to Player 1", "info")
        end
        if ui:button("btn_dropout", "Drop Out") then
            send_ipc({type = "dropout"})
            reskate.splitscreen.dropout()
        end

        ui:card("My Player Settings")
        local cur_stance = reskate.storage.get("guest_stance") or "Regular"
        local new_stance = ui:dropdown("guest_stance", "Stance", {"Regular", "Goofy"}, cur_stance == "Goofy" and 2 or 1)
        local stance_val = (new_stance == 2) and "Goofy" or "Regular"
        if stance_val ~= cur_stance then
            reskate.storage.set("guest_stance", stance_val)
        end

        local cur_inv = reskate.storage.get("guest_invert_y") == true
        local new_inv = ui:toggle("guest_invert_y", "Invert Y-Axis", cur_inv)
        if new_inv ~= cur_inv then
            reskate.storage.set("guest_invert_y", new_inv)
        end

        local cur_rumble = reskate.storage.get("guest_rumble") ~= false
        local new_rumble = ui:toggle("guest_rumble", "Controller Vibration", cur_rumble)
        if new_rumble ~= cur_rumble then
            reskate.storage.set("guest_rumble", new_rumble)
        end

        ui:card("My UI & HUD")
        local show_badge = reskate.storage.get("show_badge") ~= false
        local new_badge = ui:toggle("show_badge", "Show Viewport Badge", show_badge)
        if new_badge ~= show_badge then
            reskate.storage.set("show_badge", new_badge)
        end
        ui:note("Display layout, audio mode, and graphics presets are governed strictly by Player 1.")
        return
    end

    -- Host Menu with Settings and Graphics Tabs
    current_tab = ui:tabs("ss_main_tabs", {"Settings", "Graphics"}, current_tab)

    -- ------------------------------------------------------------------------
    -- TAB 1: Settings
    -- ------------------------------------------------------------------------
    if current_tab == 1 then
        ui:card("Splitscreen Multiplayer", "Local 2-Player Co-Op & Versus")

        -- Hardware Gamepad Status Diagnostic Card
        local connected_count = 0
        local status_line = ""
        for i = 0, 3 do
            local is_conn = reskate.splitscreen.is_pad_connected(i)
            if is_conn then connected_count = connected_count + 1 end
            local tag = is_conn and "[O] Connected" or "[X] Disconnected"
            status_line = status_line .. string.format("Pad %d: %s   ", i + 1, tag)
        end
        ui:info("Hardware Gamepads", status_line)

        if connected_count < 2 then
            ui:note("Notice: Connect a 2nd controller to play splitscreen co-op.")
        else
            ui:note("Ready: Press START on Controller 2 anytime in singleplayer freeskate to join!")
        end

        ui:separator()

        local is_enabled = reskate.splitscreen.is_enabled()
        local is_spawned = reskate.splitscreen.is_p2_spawned()

        -- Enable / Disable Toggle
        local new_enabled = ui:toggle("ss_toggle", "Enable Splitscreen", is_enabled, "Turn 2-player splitscreen mode on or off")
        if new_enabled ~= is_enabled then
            reskate.splitscreen.enable(new_enabled)
            reskate.ui.toast(new_enabled and "Splitscreen enabled" or "Splitscreen disabled", "info")
        end

        -- Layout Dropdown
        local layout_choices = get_layout_choices()
        local current_layout_idx = get_layout_index()
        if current_layout_idx > #layout_choices then current_layout_idx = 1 end
        local new_layout_idx = ui:dropdown("ss_layout", "Display Layout", layout_choices, current_layout_idx, "Screen split direction or dual monitor")
        if new_layout_idx ~= current_layout_idx then
            set_layout_by_index(new_layout_idx)
        end

        -- Aspect Ratio Toggle
        local is_preserve = reskate.splitscreen.is_preserve_aspect_ratio()
        local new_preserve = ui:toggle("ss_preserve_aspect", "Preserve 16:9 Aspect Ratio (Undistorted)", is_preserve, "Enables 16:9 pillarboxing/letterboxing instead of edge-to-edge stretching")
        if new_preserve ~= is_preserve then
            reskate.splitscreen.set_preserve_aspect_ratio(new_preserve)
            reskate.ui.toast(new_preserve and "16:9 aspect ratio preserved" or "Edge-to-edge full width enabled", "info")
            send_ipc({type = "layout", layout = reskate.splitscreen.get_layout(), preserve_aspect = new_preserve})
        end

        -- Audio Mode Dropdown
        local audio_choices = get_audio_choices()
        local current_audio_idx = get_audio_index()
        local new_audio_idx = ui:dropdown("ss_audio_mode", "Audio Mode", audio_choices, current_audio_idx, "Simultaneous stereo mix, L/R earbud split, or mute Player 2")
        if new_audio_idx ~= current_audio_idx then
            set_audio_by_index(new_audio_idx)
        end

        if current_audio_idx == 2 and reskate.splitscreen.is_audio_inverted and reskate.splitscreen.set_audio_inverted then
            local is_inverted = reskate.splitscreen.is_audio_inverted()
            local new_inverted = ui:toggle("ss_audio_invert", "Invert Left / Right Channels", is_inverted, "Swap earbud channel assignments (Player 1 = Right, Player 2 = Left)")
            if new_inverted ~= is_inverted then
                reskate.splitscreen.set_audio_inverted(new_inverted)
                local cur_mode = reskate.splitscreen.get_audio_mode()
                send_ipc({type = "audio", mode = cur_mode, inverted = new_inverted})
                reskate.ui.toast(new_inverted and "Audio inverted (P1 Right, P2 Left)" or "Audio normal (P1 Left, P2 Right)", "info")
            end
        end

        if not is_spawned and not is_guest then
            ui:note("Notice: Splitscreen audio routing takes effect when co-op is active; singleplayer remains standard stereo.")
        end

        ui:separator()

        -- Player 2 Management
        ui:card("Player 2 Management")
        if ui:button("btn_spawn", is_spawned and "Respawn Player 2" or "Spawn Player 2", not is_spawned) then
            reskate.splitscreen.spawn_p2()
            reskate.ui.toast("Player 2 spawned!", "info")
        end

        if is_spawned then
            if ui:button("btn_teleport", "Teleport P2 to P1") then
                reskate.splitscreen.teleport_p2_to_p1()
                reskate.ui.toast("Player 2 teleported to Player 1", "info")
            end

            if ui:button("btn_despawn", "Despawn Player 2") then
                reskate.splitscreen.despawn_p2()
                reskate.ui.toast("Player 2 despawned", "info")
            end
        end

        ui:separator()

        -- Controller Routing
        ui:card("Controller Routing")
        local pad_choices_dyn = get_pad_choices()
        local p1_pad = reskate.splitscreen.get_player_pad(0)
        local p2_pad = reskate.splitscreen.get_player_pad(1)

        local new_p1_pad_idx = ui:dropdown("p1_pad_drop", "Player 1 Controller", pad_choices_dyn, p1_pad + 1)
        if (new_p1_pad_idx - 1) ~= p1_pad then
            local chosen_slot = new_p1_pad_idx - 1
            if chosen_slot == 0 or reskate.splitscreen.is_pad_connected(chosen_slot) then
                reskate.splitscreen.set_player_pad(0, chosen_slot)
                reskate.ui.toast(string.format("Player 1 assigned to Gamepad %d", chosen_slot + 1), "info")
            else
                reskate.ui.toast(string.format("Gamepad %d is not connected!", chosen_slot + 1), "warning")
            end
        end

        local new_p2_pad_idx = ui:dropdown("p2_pad_drop", "Player 2 Controller", pad_choices_dyn, p2_pad + 1)
        if (new_p2_pad_idx - 1) ~= p2_pad then
            local chosen_slot = new_p2_pad_idx - 1
            if chosen_slot == 0 or reskate.splitscreen.is_pad_connected(chosen_slot) then
                reskate.splitscreen.set_player_pad(1, chosen_slot)
                reskate.ui.toast(string.format("Player 2 assigned to Gamepad %d", chosen_slot + 1), "info")
            else
                reskate.ui.toast(string.format("Gamepad %d is not connected!", chosen_slot + 1), "warning")
            end
        end

        -- Multi-Monitor Controls (Slice 1.14, Decision 64)
        local monitors = reskate.splitscreen.get_monitors_info()
        if #monitors >= 2 or reskate.splitscreen.get_layout() == "multi_monitor" then
            ui:separator()
            ui:card("Multi-Monitor Configuration")
            if ui:button("btn_identify_mon", "Identify Displays") then
                reskate.splitscreen.identify_monitors()
            end

            local mon_choices = {}
            for _, m in ipairs(monitors) do
                table.insert(mon_choices, string.format("%d: %s (%dx%d)%s", m.index + 1, m.name or "Display", m.width, m.height, m.is_primary and " [Primary]" or ""))
            end

            local p1_mon = reskate.splitscreen.get_player_monitor(0)
            local p2_mon = reskate.splitscreen.get_player_monitor(1)

            local new_p1_mon = ui:dropdown("p1_mon_drop", "Player 1 Display", mon_choices, p1_mon + 1, "Select physical display for Player 1")
            if (new_p1_mon - 1) ~= p1_mon then
                reskate.splitscreen.set_player_monitor(0, new_p1_mon - 1)
                reskate.ui.toast(string.format("Player 1 assigned to Display %d", new_p1_mon), "info")
            end

            local new_p2_mon = ui:dropdown("p2_mon_drop", "Player 2 Display", mon_choices, p2_mon + 1, "Select physical display for Player 2")
            if (new_p2_mon - 1) ~= p2_mon then
                reskate.splitscreen.set_player_monitor(1, new_p2_mon - 1)
                reskate.ui.toast(string.format("Player 2 assigned to Display %d", new_p2_mon), "info")
            end
        end

        ui:separator()

        -- Diagnostics
        ui:card("Diagnostics")
        local verbose_log = reskate.splitscreen.is_verbose_logging()
        local new_verbose_log = ui:toggle("ss_verbose_log", "Verbose Diagnostic Logging", verbose_log, "Write detailed Player 1, Player 2, and PadManager diagnostics to ReSkate.log")
        if new_verbose_log ~= verbose_log then
            reskate.splitscreen.set_verbose_logging(new_verbose_log)
            reskate.ui.toast(new_verbose_log and "Verbose logging enabled" or "Verbose logging disabled", "info")
        end

        ui:info("Status", reskate.splitscreen.status_string())
        ui:note("Controller Isolation: Gamepad 0 and Gamepad 1 are assigned independent game slots without input bleed.")

    -- ------------------------------------------------------------------------
    -- TAB 2: Dedicated Splitscreen Graphics Page
    -- ------------------------------------------------------------------------
    elseif current_tab == 2 then
        local is_spawned = reskate.splitscreen.is_p2_spawned()
        ui:card("Splitscreen Graphics", "Independent Graphics Profile (splitscreen.T)")
        ui:info("Profile Status", is_spawned and "Active (Couch Co-Op Mode)" or "Configuring (Applied during Splitscreen)")
        ui:note("Settings configured here are saved independently to splitscreen.T and will not alter your singleplayer graphics preferences.")

        ui:separator()

        -- Display & HDR Section (Slice 1.15, Decision 65)
        ui:card("Display & HDR")
        local monitors = reskate.splitscreen.get_monitors_info()
        for _, m in ipairs(monitors) do
            local win_hdr = reskate.splitscreen.is_monitor_windows_hdr_enabled(m.index)
            local mon_hdr = reskate.splitscreen.is_monitor_hdr_enabled(m.index)
            local toggle_id = string.format("mon_%d_hdr", m.index)
            local toggle_label = string.format("Display %d: %s HDR (%s)", m.index + 1, m.name or "Display", win_hdr and "Supported" or "Disabled in Windows")
            local toggle_tip = win_hdr and "Enable High Dynamic Range (HDR10) rendering for this display" or "Windows HDR is disabled in Windows Settings for this display"
            local new_hdr = ui:toggle(toggle_id, toggle_label, mon_hdr, toggle_tip)
            if new_hdr ~= mon_hdr then
                if not win_hdr and new_hdr then
                    reskate.ui.toast(string.format("Windows HDR is disabled for %s! Turn on HDR in Windows Settings first.", m.name or "this display"), "warn")
                else
                    reskate.splitscreen.set_monitor_hdr_enabled(m.index, new_hdr)
                    reskate.ui.toast(string.format("Display %d HDR %s", m.index + 1, new_hdr and "enabled" or "disabled"), "info")
                end
            end
            if not win_hdr then
                ui:note(string.format("Notice: Windows HDR is turned off in Windows Settings for %s. Turn on HDR in Windows Settings first to enable HDR.", m.name or "this display"))
            end
        end

        ui:separator()

        -- Preset, Frame Rate & Performance (Slice 1.13, Slice 1.16)
        ui:card("Performance & Presets")
        local cur_preset = reskate.splitscreen.get_graphics_preset()
        local cur_preset_idx = find_choice_index(preset_names, cur_preset)
        local new_preset_idx = ui:dropdown("ss_gfx_preset", "Graphics Preset", preset_names, cur_preset_idx, "Overall visual fidelity target")
        if new_preset_idx ~= cur_preset_idx then
            local chosen_preset = preset_names[new_preset_idx]
            reskate.splitscreen.set_graphics_preset(chosen_preset)
            if chosen_preset ~= "Custom" and preset_tier_keys[chosen_preset] then
                reskate.splitscreen.apply_tier_setting("Global Graphics Quality", preset_tier_keys[chosen_preset])
                reskate.splitscreen.request_tier_rebuild()
            end
            reskate.ui.toast(string.format("Preset set to %s", chosen_preset), "info")
            send_ipc({
                type = "graphics",
                preset = chosen_preset,
                fps = reskate.splitscreen.get_target_framerate and reskate.splitscreen.get_target_framerate() or "60 FPS",
                show_fps = reskate.splitscreen.is_show_fps()
            })
        end

        -- Target Framerate
        local cur_tf = reskate.splitscreen.get_target_framerate and reskate.splitscreen.get_target_framerate() or "60 FPS"
        if cur_tf == "Uncapped" then cur_tf = "Unlimited" end
        local cur_fps_idx = find_choice_index(fps_names, cur_tf)
        local new_fps_idx = ui:dropdown("ss_target_fps", "Target Frame Rate", fps_names, cur_fps_idx, "Select target frame rate cap and auto-optimization budget")
        if new_fps_idx ~= cur_fps_idx then
            local chosen_fps = fps_names[new_fps_idx]
            if reskate.splitscreen.set_target_framerate then
                reskate.splitscreen.set_target_framerate(chosen_fps)
            end
            reskate.splitscreen.apply_tier_setting("Target Framerate", fps_tier_keys[chosen_fps])
            reskate.splitscreen.request_tier_rebuild()
            reskate.ui.toast(string.format("Target frame rate set to %s", chosen_fps), "info")
            send_ipc({
                type = "graphics",
                preset = reskate.splitscreen.get_graphics_preset(),
                fps = chosen_fps,
                show_fps = reskate.splitscreen.is_show_fps()
            })
        end

        -- Dynamic Auto-Optimization Toggle (Slice 1.16, Decision 66)
        local is_opt = reskate.splitscreen.is_optimize_graphics and reskate.splitscreen.is_optimize_graphics() or false
        local new_opt = ui:toggle("ss_auto_opt", "Automatically Optimize Graphics", is_opt, "Dynamically adjust graphics settings in real time to lock target frame rate")
        if new_opt ~= is_opt then
            reskate.splitscreen.set_optimize_graphics(new_opt)
            reskate.ui.toast(new_opt and "Auto-optimizer enabled" or "Auto-optimizer disabled", "info")
        end

        if is_opt then
            local avg_ft, low_ft = compute_rolling_perf()
            local cur_live_fps = avg_ft > 0 and (1000.0 / avg_ft) or 60.0
            local cur_live_low = low_ft > 0 and (1000.0 / low_ft) or 60.0
            ui:info("Auto-Optimizer", string.format("Active | Target: %s | Live: %.1f FPS (1%% Low: %.1f FPS)", cur_tf, cur_live_fps, cur_live_low))
        end

        -- FPS Counter
        local cur_show_fps = reskate.splitscreen.is_show_fps()
        local new_show_fps = ui:toggle("ss_show_fps", "Show FPS Counter", cur_show_fps, "Display real-time performance overlay")
        if new_show_fps ~= cur_show_fps then
            reskate.splitscreen.set_show_fps(new_show_fps)
            send_ipc({
                type = "graphics",
                preset = reskate.splitscreen.get_graphics_preset(),
                fps = reskate.splitscreen.get_target_framerate and reskate.splitscreen.get_target_framerate() or "60 FPS",
                show_fps = new_show_fps
            })
        end

        -- VSync
        local cur_vsync = reskate.splitscreen.read_tier_setting("VSync")
        local cur_vsync_name = "Off"
        for name, key in pairs(vsync_tier_keys) do
            if key == cur_vsync then cur_vsync_name = name; break end
        end
        local cur_vsync_idx = find_choice_index(vsync_names, cur_vsync_name)
        local new_vsync_idx = ui:dropdown("ss_vsync", "Vertical Sync (VSync)", vsync_names, cur_vsync_idx, "Prevent screen tearing by synchronizing with monitor refresh rate")
        if new_vsync_idx ~= cur_vsync_idx then
            local chosen_vsync = vsync_names[new_vsync_idx]
            reskate.splitscreen.apply_tier_setting("VSync", vsync_tier_keys[chosen_vsync])
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "VSync", tier_val = vsync_tier_keys[chosen_vsync], preset = reskate.splitscreen.get_graphics_preset()})
        end

        ui:separator()

        -- Resolution Scaling (Slice 1.13)
        ui:card("Resolution Scaling")
        local cur_scaling = reskate.splitscreen.read_tier_setting("Resolution Scale Enable") == "resolution_scaling_on"
        local new_scaling = ui:toggle("ss_scale_enable", "Dynamic Resolution Scaling", cur_scaling, "Dynamically adjust internal render resolution to maintain target framerate")
        if new_scaling ~= cur_scaling then
            local scale_val = new_scaling and "resolution_scaling_on" or "resolution_scaling_off"
            reskate.splitscreen.apply_tier_setting("Resolution Scale Enable", scale_val)
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Resolution Scale Enable", tier_val = scale_val, preset = reskate.splitscreen.get_graphics_preset()})
        end

        local cur_res = reskate.splitscreen.read_tier_setting("Resolution")
        local cur_res_name = "100%"
        for name, key in pairs(scale_tier_keys) do
            if key == cur_res then cur_res_name = name; break end
        end
        local cur_res_idx = find_choice_index(scale_names, cur_res_name)
        local new_res_idx = ui:dropdown("ss_scale_range", "Lowest Resolution Scale", scale_names, cur_res_idx, "Minimum scaling floor when dynamic resolution is active (50% to 100%)")
        if new_res_idx ~= cur_res_idx then
            local chosen_scale = scale_names[new_res_idx]
            reskate.splitscreen.apply_tier_setting("Resolution", scale_tier_keys[chosen_scale])
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Resolution", tier_val = scale_tier_keys[chosen_scale], preset = reskate.splitscreen.get_graphics_preset()})
        end

        ui:separator()

        -- Upscaling / Frame Synthesis (Slice 1.13)
        ui:card("Upscaling & Anti-Aliasing")
        local cur_upscaler = reskate.splitscreen.read_tier_setting("Frame Synthesis Mode")
        local cur_upscaler_name = "Off"
        for name, key in pairs(upscaler_tier_keys) do
            if key == cur_upscaler then cur_upscaler_name = name; break end
        end
        local cur_up_idx = find_choice_index(upscaler_names, cur_upscaler_name)
        local new_up_idx = ui:dropdown("ss_upscaler", "Upscaling Method", upscaler_names, cur_up_idx, "Reconstruction and upscaling technology")
        if new_up_idx ~= cur_up_idx then
            local chosen_up = upscaler_names[new_up_idx]
            reskate.splitscreen.apply_tier_setting("Frame Synthesis Mode", upscaler_tier_keys[chosen_up])
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Mode", tier_val = upscaler_tier_keys[chosen_up], preset = reskate.splitscreen.get_graphics_preset()})
            cur_upscaler_name = chosen_up
        end

        -- Upscaling Sharpness Slider
        local cur_sharp = reskate.storage.get("upscale_sharpness") or 50.0
        local new_sharp = ui:slider("ss_sharpness", "Upscaling Sharpness", cur_sharp, 0, 100, "%d%%")
        if math.abs(new_sharp - cur_sharp) >= 1.0 then
            reskate.storage.set("upscale_sharpness", new_sharp)
            local sharp_val = string.format("%.2f", new_sharp / 100.0)
            reskate.splitscreen.apply_tier_setting("Frame Synthesis Sharpness", sharp_val)
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Sharpness", tier_val = sharp_val, preset = reskate.splitscreen.get_graphics_preset()})
        end

        if cur_upscaler_name == "NVIDIA DLSS" then
            local cur_dlss = reskate.splitscreen.read_tier_setting("Frame Synthesis Quality DLSS")
            local cur_dlss_name = "Balanced"
            for name, key in pairs(dlss_tier_keys) do
                if key == cur_dlss then cur_dlss_name = name; break end
            end
            local cur_dlss_idx = find_choice_index(dlss_names, cur_dlss_name)
            local new_dlss_idx = ui:dropdown("ss_dlss_q", "DLSS Quality", dlss_names, cur_dlss_idx)
            if new_dlss_idx ~= cur_dlss_idx then
                local val = dlss_tier_keys[dlss_names[new_dlss_idx]]
                reskate.splitscreen.apply_tier_setting("Frame Synthesis Quality DLSS", val)
                reskate.splitscreen.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality DLSS", tier_val = val, preset = reskate.splitscreen.get_graphics_preset()})
            end
        elseif cur_upscaler_name == "AMD FSR" then
            local cur_fsr = reskate.splitscreen.read_tier_setting("Frame Synthesis Quality FSR")
            local cur_fsr_name = "Balanced"
            for name, key in pairs(fsr_tier_keys) do
                if key == cur_fsr then cur_fsr_name = name; break end
            end
            local cur_fsr_idx = find_choice_index(fsr_names, cur_fsr_name)
            local new_fsr_idx = ui:dropdown("ss_fsr_q", "FSR Quality", fsr_names, cur_fsr_idx)
            if new_fsr_idx ~= cur_fsr_idx then
                local val = fsr_tier_keys[fsr_names[new_fsr_idx]]
                reskate.splitscreen.apply_tier_setting("Frame Synthesis Quality FSR", val)
                reskate.splitscreen.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality FSR", tier_val = val, preset = reskate.splitscreen.get_graphics_preset()})
            end
        elseif cur_upscaler_name == "Intel XeSS" then
            local cur_xess = reskate.splitscreen.read_tier_setting("Frame Synthesis Quality XeSS")
            local cur_xess_name = "Balanced"
            for name, key in pairs(xess_tier_keys) do
                if key == cur_xess then cur_xess_name = name; break end
            end
            local cur_xess_idx = find_choice_index(xess_names, cur_xess_name)
            local new_xess_idx = ui:dropdown("ss_xess_q", "XeSS Quality", xess_names, cur_xess_idx)
            if new_xess_idx ~= cur_xess_idx then
                local val = xess_tier_keys[xess_names[new_xess_idx]]
                reskate.splitscreen.apply_tier_setting("Frame Synthesis Quality XeSS", val)
                reskate.splitscreen.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality XeSS", tier_val = val, preset = reskate.splitscreen.get_graphics_preset()})
            end
        else
            -- Native Anti-aliasing (when Upscaler is Off)
            local cur_aa = reskate.splitscreen.read_tier_setting("Antialiasing")
            local cur_aa_name = "TAA"
            for name, key in pairs(aa_tier_keys) do
                if key == cur_aa then cur_aa_name = name; break end
            end
            local cur_aa_idx = find_choice_index(aa_names, cur_aa_name)
            local new_aa_idx = ui:dropdown("ss_native_aa", "Anti-Aliasing", aa_names, cur_aa_idx, "Smoothing and edge reconstruction method")
            if new_aa_idx ~= cur_aa_idx then
                local chosen_aa = aa_names[new_aa_idx]
                local val = aa_tier_keys[chosen_aa]
                reskate.splitscreen.apply_tier_setting("Antialiasing", val)
                reskate.splitscreen.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Antialiasing", tier_val = val, preset = reskate.splitscreen.get_graphics_preset()})
            end
        end

        ui:separator()

        -- All 12 Quality Subsystems (Slice 1.13)
        ui:card("Individual Quality Details", "Fine-tune individual graphics options (automatically switches preset to Custom)")

        local function quality_dropdown(ui_id, label, setting_key, prefix)
            local cur_val = reskate.splitscreen.read_tier_setting(setting_key)
            local cur_name = "Medium"
            for _, q in ipairs(std_quality_names) do
                if cur_val == (prefix .. "_" .. string.lower(q)) then
                    cur_name = q
                    break
                end
            end
            local cur_idx = find_choice_index(std_quality_names, cur_name)
            local new_idx = ui:dropdown(ui_id, label, std_quality_names, cur_idx)
            if new_idx ~= cur_idx then
                local chosen = std_quality_names[new_idx]
                local val = prefix .. "_" .. string.lower(chosen)
                ensure_custom_preset()
                reskate.splitscreen.apply_tier_setting(setting_key, val)
                reskate.splitscreen.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = setting_key, tier_val = val, preset = "Custom"})
            end
        end

        -- 1. Texture Quality
        quality_dropdown("ss_tex_q", "Texture Quality", "Texture Quality", "texture_quality")

        -- 2. Texture Filtering
        quality_dropdown("ss_tex_filt", "Texture Filtering", "Texture Filtering", "texture_filtering")

        -- 3. Ray-traced Global Illumination (GIBS)
        local cur_gibs = reskate.splitscreen.read_tier_setting("GIBS")
        local cur_gibs_name = (cur_gibs == "gibs_on") and "On" or "Off"
        local cur_gibs_idx = find_choice_index(gibs_names, cur_gibs_name)
        local new_gibs_idx = ui:dropdown("ss_gibs", "Ray-traced Global Illumination", gibs_names, cur_gibs_idx, "Hardware-accelerated ray traced bounce lighting")
        if new_gibs_idx ~= cur_gibs_idx then
            local chosen = gibs_names[new_gibs_idx]
            local val = gibs_tier_keys[chosen]
            ensure_custom_preset()
            reskate.splitscreen.apply_tier_setting("GIBS", val)
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "GIBS", tier_val = val, preset = "Custom"})
        end

        -- 4. Global Illumination Grid (GI Grid)
        quality_dropdown("ss_gi_grid", "Global Illumination Grid", "GI Grid", "gi_grid")

        -- 5. Lighting
        quality_dropdown("ss_lighting", "Lighting", "Lighting", "lighting")

        -- 6. Shadows
        quality_dropdown("ss_shadows", "Shadows", "Shadows", "shadows")

        -- 7. Mesh Quality
        quality_dropdown("ss_mesh", "Mesh Quality", "Mesh Quality", "mesh_quality")

        -- 8. Effects Quality
        quality_dropdown("ss_effects", "Effects Quality", "Effects Quality", "effects_quality")

        -- 9. Post-Processing
        quality_dropdown("ss_postproc", "Post-Processing", "Post Process", "post_process")

        -- 10. Ambient Occlusion
        local ao_choices = {"Off", "SSAO", "GTAO (Half)", "GTAO (Full)"}
        local ao_keys = {
            ["Off"] = "ambient_occlusion_off",
            ["SSAO"] = "ambient_occlusion_ssao",
            ["GTAO (Half)"] = "ambient_occlusion_gtao_half",
            ["GTAO (Full)"] = "ambient_occlusion_gtao_full"
        }
        local cur_ao = reskate.splitscreen.read_tier_setting("Ambient Occlusion")
        local cur_ao_name = "SSAO"
        for name, key in pairs(ao_keys) do
            if key == cur_ao then cur_ao_name = name; break end
        end
        local cur_ao_idx = find_choice_index(ao_choices, cur_ao_name)
        local new_ao_idx = ui:dropdown("ss_ao", "Ambient Occlusion", ao_choices, cur_ao_idx)
        if new_ao_idx ~= cur_ao_idx then
            local chosen = ao_choices[new_ao_idx]
            local val = ao_keys[chosen]
            ensure_custom_preset()
            reskate.splitscreen.apply_tier_setting("Ambient Occlusion", val)
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = val, preset = "Custom"})
        end

        -- 11. Depth of Field
        local dof_choices = {"Off", "Low", "Medium", "High"}
        local cur_dof = reskate.splitscreen.read_tier_setting("Depth of Field")
        local cur_dof_name = "Medium"
        for _, name in ipairs(dof_choices) do
            if cur_dof == ("depth_of_field_" .. string.lower(name)) then cur_dof_name = name; break end
        end
        local cur_dof_idx = find_choice_index(dof_choices, cur_dof_name)
        local new_dof_idx = ui:dropdown("ss_dof", "Depth of Field", dof_choices, cur_dof_idx)
        if new_dof_idx ~= cur_dof_idx then
            local chosen = dof_choices[new_dof_idx]
            local val = "depth_of_field_" .. string.lower(chosen)
            ensure_custom_preset()
            reskate.splitscreen.apply_tier_setting("Depth of Field", val)
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Depth of Field", tier_val = val, preset = "Custom"})
        end

        -- 12. Motion Blur
        local mb_choices = {"Off", "Low", "Medium", "High", "Ultra"}
        local cur_mb = reskate.splitscreen.read_tier_setting("Motion Blur")
        local cur_mb_name = "Off"
        for _, name in ipairs(mb_choices) do
            if cur_mb == ("motion_blur_" .. string.lower(name)) then cur_mb_name = name; break end
        end
        local cur_mb_idx = find_choice_index(mb_choices, cur_mb_name)
        local new_mb_idx = ui:dropdown("ss_mb", "Motion Blur", mb_choices, cur_mb_idx)
        if new_mb_idx ~= cur_mb_idx then
            local chosen = mb_choices[new_mb_idx]
            local val = "motion_blur_" .. string.lower(chosen)
            ensure_custom_preset()
            reskate.splitscreen.apply_tier_setting("Motion Blur", val)
            reskate.splitscreen.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Motion Blur", tier_val = val, preset = "Custom"})
        end

        ui:separator()

        if ui:button("btn_force_rebuild", "Rebuild & Synchronize Graphics") then
            reskate.splitscreen.request_tier_rebuild()
            reskate.ui.toast("Graphics pipeline synchronized", "info")
        end
    end
end)

-- ============================================================================
-- Chat Slash Commands (/splitscreen, /ss, /tp, /dropout)
-- ============================================================================

local function handle_splitscreen_command(_text, words)
    local sub = words and words[1] and string.lower(words[1]) or ""
    if sub == "spawn" then
        if not reskate.splitscreen.is_p2_spawned() then
            reskate.splitscreen.spawn_p2()
            reskate.ui.toast("Splitscreen Player 2 spawned!", "info")
        else
            reskate.ui.toast("Player 2 is already spawned", "warn")
        end
    elseif sub == "despawn" or sub == "stop" then
        if reskate.splitscreen.is_p2_spawned() then
            reskate.splitscreen.despawn_p2()
            reskate.ui.toast("Player 2 despawned", "info")
        else
            reskate.ui.toast("No Player 2 currently spawned", "warn")
        end
    elseif sub == "layout" then
        local mode = words and words[2] and string.lower(words[2]) or ""
        if mode == "horizontal" or mode == "horiz" or mode == "h" then
            reskate.splitscreen.set_layout("horizontal")
            reskate.ui.toast("Layout set to Horizontal (Top/Bottom)", "info")
        elseif mode == "vertical" or mode == "vert" or mode == "v" then
            reskate.splitscreen.set_layout("vertical")
            reskate.ui.toast("Layout set to Vertical (Left/Right)", "info")
        elseif mode == "multi" or mode == "dual" or mode == "monitors" then
            reskate.splitscreen.set_layout("multi_monitor")
            reskate.ui.toast("Layout set to Multi-Monitor", "info")
        else
            reskate.ui.toast("Usage: /ss layout [horizontal|vertical|multi]", "info")
        end
    elseif sub == "audio" then
        local mode = words and words[2] and string.lower(words[2]) or ""
        if mode == "both" or mode == "combined" or mode == "full" then
            reskate.splitscreen.set_audio_mode("full_both")
            local inv = reskate.splitscreen.is_audio_inverted and reskate.splitscreen.is_audio_inverted() or false
            send_ipc({type = "audio", mode = "full_both", inverted = inv})
            reskate.ui.toast("Audio set to Combined (Default Stereo Mix)", "info")
        elseif mode == "pan" or mode == "separated" or mode == "split" or mode == "spatial" then
            reskate.splitscreen.set_audio_mode("spatial_pan")
            local inv = reskate.splitscreen.is_audio_inverted and reskate.splitscreen.is_audio_inverted() or false
            send_ipc({type = "audio", mode = "spatial_pan", inverted = inv})
            reskate.ui.toast("Audio set to Separated (L/R Earbud Split)", "info")
        elseif mode == "mute" or mode == "p2" or mode == "guest" or mode == "p1" then
            reskate.splitscreen.set_audio_mode("mute_guest")
            local inv = reskate.splitscreen.is_audio_inverted and reskate.splitscreen.is_audio_inverted() or false
            send_ipc({type = "audio", mode = "mute_guest", inverted = inv})
            reskate.ui.toast("Audio set to Mute Player 2", "info")
        elseif mode == "invert" or mode == "flip" then
            if reskate.splitscreen.is_audio_inverted and reskate.splitscreen.set_audio_inverted then
                local new_inv = not reskate.splitscreen.is_audio_inverted()
                reskate.splitscreen.set_audio_inverted(new_inv)
                local cur_mode = reskate.splitscreen.get_audio_mode()
                send_ipc({type = "audio", mode = cur_mode, inverted = new_inv})
                reskate.ui.toast(new_inv and "Audio inverted (P1 Right, P2 Left)" or "Audio normal (P1 Left, P2 Right)", "info")
            end
        else
            reskate.ui.toast("Usage: /ss audio [combined|separated|mute|invert]", "info")
        end
    elseif sub == "tp" then
        if reskate.splitscreen.is_p2_spawned() or is_guest then
            reskate.splitscreen.teleport_p2_to_p1()
            reskate.ui.toast("Teleported Player 2 to Player 1", "info")
        else
            reskate.ui.toast("Splitscreen is not active", "warn")
        end
    elseif sub == "dropout" then
        if is_guest then
            send_ipc({type = "dropout"})
            reskate.splitscreen.dropout()
        elseif reskate.splitscreen.is_p2_spawned() then
            reskate.splitscreen.despawn_p2()
            reskate.ui.toast("Player 2 despawned", "info")
        else
            reskate.ui.toast("No splitscreen session active", "warn")
        end
    else
        -- Default: toggle or report status
        if not reskate.splitscreen.is_p2_spawned() then
            reskate.splitscreen.spawn_p2()
            reskate.ui.toast("Splitscreen Player 2 spawned!", "info")
        else
            reskate.ui.toast("Splitscreen active: Pause > Multiplayer > Splitscreen", "info")
        end
    end
end

if reskate.chat and reskate.chat.command then
    reskate.chat.command("splitscreen", "Configure splitscreen co-op or spawn Player 2", handle_splitscreen_command)
    reskate.chat.command("ss", "Short alias for /splitscreen", handle_splitscreen_command)

    reskate.chat.command("dropout", "Despawn Player 2 or drop out of co-op session", function(_text, _words)
        if is_guest then
            send_ipc({type = "dropout"})
            reskate.splitscreen.dropout()
        elseif reskate.splitscreen.is_p2_spawned() then
            reskate.splitscreen.despawn_p2()
            reskate.ui.toast("Player 2 despawned", "info")
        else
            reskate.ui.toast("No splitscreen session active", "warn")
        end
    end)

    reskate.log("Splitscreen chat commands registered (/splitscreen, /ss, /tp, /dropout).")
end

-- Periodic telemetry & auto-optimization tick (Slice 1.16, Decision 66)
-- Kept in a lightweight 1-second timer to avoid render thread draw spikes
reskate.time.every(1000, function()
    local now_clock = os.clock()
    if is_guest then
        if reskate.splitscreen.is_guest() then
            local g_avg, g_low = compute_rolling_perf()
            send_ipc({type = "perf", avg_ft = g_avg, low_ft = g_low})
        end
    else
        update_auto_optimizer(now_clock)
    end
end)

-- ============================================================================
-- HUD Badges, Join Prompts & Borders (reskate.on("draw"))
-- ============================================================================

reskate.on("draw", function(d)
    local screen = d:size()
    if screen.x <= 0 or screen.y <= 0 then return end

    -- Frame render time monitoring (strictly lightweight sampling only)
    local now_clock = os.clock()
    if last_draw_time then
        local dt_ms = (now_clock - last_draw_time) * 1000.0
        if dt_ms > 0.0 and dt_ms < 500.0 then
            record_frame_time(dt_ms)
        end
    end
    last_draw_time = now_clock

    local is_spawned = reskate.splitscreen.is_p2_spawned()
    local is_active = is_spawned or is_guest

    -- Synchronize native menu title string overrides with splitscreen active state
    if is_active ~= last_ss_active then
        last_ss_active = is_active
        update_graphics_strings(is_active)
    end

    -- CASE 1: Splitscreen Active (Host or Guest Viewport)
    if is_active then
        -- Viewport badge (number "1" for Host, "2" for Guest)
        if reskate.storage.get("show_badge") ~= false then
            local badge_text = is_guest and "2" or "1"
            local badge_color = is_guest and "#ff9900" or "#00d2ff"

            -- Scale dynamically with viewport height
            local scale = math.sqrt(screen.y / 1080.0)
            if scale < 0.55 then scale = 0.55 end
            if scale > 1.4 then scale = 1.4 end

            local font_sz = math.floor(36.0 * scale + 0.5)
            local margin = math.floor(24.0 * scale + 0.5)

            d:text(vector.create(margin, margin, 0), badge_text, {
                colour = badge_color,
                size = font_sz,
                font = "bold",
                shadow = true
            })
        end

        -- Visual dividing borders along window edges where instances meet
        local lay = reskate.splitscreen.get_layout()
        if lay == "horizontal" then
            if not is_guest then
                -- Host is top window: draw 2px border along bottom edge
                d:line(vector.create(0, screen.y - 1, 0), vector.create(screen.x, screen.y - 1, 0), {colour = 0x000000ff, thickness = 2})
            else
                -- Guest is bottom window: draw 2px border along top edge
                d:line(vector.create(0, 0, 0), vector.create(screen.x, 0, 0), {colour = 0x000000ff, thickness = 2})
            end
        elseif lay == "vertical" then
            if not is_guest then
                -- Host is left window: draw 2px border along right edge
                d:line(vector.create(screen.x - 1, 0, 0), vector.create(screen.x - 1, screen.y, 0), {colour = 0x000000ff, thickness = 2})
            else
                -- Guest is right window: draw 2px border along left edge
                d:line(vector.create(0, 0, 0), vector.create(0, screen.y, 0), {colour = 0x000000ff, thickness = 2})
            end
        end

    -- CASE 2: Singleplayer Freeskate Join Prompt (Slice 1.7, Decision 55)
    else
        -- Only display the on-screen prompt during the two-step confirm window after first START
        if reskate.splitscreen.is_enabled() then
            local status = reskate.splitscreen.status_string()
            local is_armed = status:find("Armed") ~= nil

            if is_armed then
                local title_text = "Splitscreen"
                local prompt_text = "Player 2: Press START again to join!"
                local text_w = 380
                if d and d.measure then
                    local ok, measured = pcall(function()
                        return d:measure(prompt_text, {size = 16, font = "bold"})
                    end)
                    if ok and measured and measured.x then
                        text_w = math.max(text_w, math.ceil(measured.x))
                    end
                end
                local pw = math.max(440, text_w + 32)
                local ph = 54
                local px = 24
                local py = 24

                -- Subtle translucent backing pill in top-left
                d:rect(vector.create(px, py, 0), vector.create(px + pw, py + ph, 0), {
                    colour = 0x000000bb,
                    rounding = 6,
                    fill = true
                })

                d:text(vector.create(px + 14, py + 8, 0), title_text, {
                    colour = "#ffffff",
                    size = 14,
                    font = "bold",
                    shadow = true
                })

                d:text(vector.create(px + 14, py + 28, 0), prompt_text, {
                    colour = "#ffcc00",
                    size = 16,
                    font = "bold",
                    shadow = true
                })
            end
        end
    end
end)

-- ============================================================================
-- Unload Cleanup
-- ============================================================================

reskate.on("unload", function()
    if reskate.splitscreen.is_p2_spawned() then
        reskate.splitscreen.despawn_p2()
    end
    if reskate.splitscreen.is_splitscreen_profile_active() then
        reskate.splitscreen.set_splitscreen_profile_active(false)
    end
    update_graphics_strings(false)
end)

reskate.log("Splitscreen plugin loaded successfully.")
