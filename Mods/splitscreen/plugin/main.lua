-- Splitscreen Multiplayer Plugin for ReSkate
-- Provides local 2-player splitscreen with isolated controller routing

local function get_layout_choices()
    local monitors = reskate.splitscreen.monitor_count()
    if monitors >= 2 then
        return {"Horizontal (Top / Bottom)", "Vertical (Left / Right)", "Multi-Monitor (Dual Screen)"}
    end
    return {"Horizontal (Top / Bottom)", "Vertical (Left / Right)"}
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

local function get_layout_index()
    local lay = reskate.splitscreen.get_layout()
    if lay == "multi_monitor" then return 3 end
    if lay == "vertical" then return 2 end
    return 1
end

local function set_layout_by_index(idx)
    if idx == 3 then
        reskate.splitscreen.set_layout("multi_monitor")
    elseif idx == 2 then
        reskate.splitscreen.set_layout("vertical")
    else
        reskate.splitscreen.set_layout("horizontal")
    end
end

local function get_audio_choices()
    return {"Full Audio (Both Instances)", "Spatial Pan (P1 Left, P2 Right)", "Player 1 Only (Mute P2)"}
end

local function get_audio_index()
    if not reskate.splitscreen.get_audio_mode then return 1 end
    local mode = reskate.splitscreen.get_audio_mode()
    if mode == "spatial_pan" then return 2 end
    if mode == "mute_guest" then return 3 end
    return 1
end

local function set_audio_by_index(idx)
    if not reskate.splitscreen.set_audio_mode then return end
    if idx == 2 then
        reskate.splitscreen.set_audio_mode("spatial_pan")
    elseif idx == 3 then
        reskate.splitscreen.set_audio_mode("mute_guest")
    else
        reskate.splitscreen.set_audio_mode("full_both")
    end
end

-- Panel in ReSkate's PLUGINS menu
reskate.menu.panel("Splitscreen", function(ui)
    local is_guest = reskate.splitscreen.is_guest and reskate.splitscreen.is_guest() or false

    if is_guest then
        ui:card("Splitscreen Multiplayer", "Player 2 (Guest View)")

        -- Guest Session Status Card
        local p2_pad = reskate.splitscreen.get_pad(1)
        ui:info("Assigned Controller", string.format("Gamepad %d (Slot %d)", p2_pad + 1, p2_pad))
        ui:info("Display Layout", reskate.splitscreen.get_layout() .. " (Managed by Host)")
        ui:info("Session Mode", "Local Loopback Co-Op (127.0.0.1:25200)")

        ui:separator()

        -- Guest Viewport Preferences
        ui:card("Player 2 Preferences")

        -- Aspect Ratio Toggle
        local is_preserve = true
        if reskate.splitscreen.is_preserve_aspect then
            is_preserve = reskate.splitscreen.is_preserve_aspect()
        end
        local new_preserve = ui:toggle("ss_guest_preserve_aspect", "Preserve 16:9 Aspect Ratio (Undistorted)", is_preserve, "Enables 16:9 pillarboxing/letterboxing instead of edge-to-edge stretching")
        if new_preserve ~= is_preserve then
            reskate.splitscreen.set_preserve_aspect(new_preserve)
            reskate.ui.toast(new_preserve and "16:9 aspect ratio preserved" or "Edge-to-edge full width enabled", "info")
        end

        -- Audio Mode Dropdown
        local audio_choices = get_audio_choices()
        local current_audio_idx = get_audio_index()
        local new_audio_idx = ui:dropdown("ss_guest_audio_mode", "Audio Mode", audio_choices, current_audio_idx, "Simultaneous audio, spatial L/R pan, or mute Player 2")
        if new_audio_idx ~= current_audio_idx then
            set_audio_by_index(new_audio_idx)
        end

        local verbose_log = reskate.splitscreen.is_verbose_logging()
        local new_verbose_log = ui:toggle("ss_guest_verbose_log", "Verbose Diagnostic Logging", verbose_log, "Write detailed Player 2 diagnostics to ReSkate_Guest.log")
        if new_verbose_log ~= verbose_log then
            reskate.splitscreen.set_verbose_logging(new_verbose_log)
            reskate.ui.toast(new_verbose_log and "Verbose logging enabled" or "Verbose logging disabled", "info")
        end

        ui:separator()
        ui:card("Host Session")
        ui:note("Player 2 lifecycle (spawn/despawn) and primary session options are controlled by Player 1 (Host).")
        if ui:button("Dropout (Leave Session)") then
            reskate.splitscreen.dropout()
        end
        return
    end

    ui:card("Splitscreen Multiplayer", "Local 2-Player Co-Op & Versus")

    -- Hardware Gamepad Status Diagnostic Card (Decision 29)
    local connected_count = 0
    local status_line = ""
    for i = 0, 3 do
        local is_conn = reskate.splitscreen.is_pad_connected(i)
        if is_conn then connected_count = connected_count + 1 end
        local tag = is_conn and "[O]" or "[X]"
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
        if new_enabled then
            reskate.ui.toast("Splitscreen enabled", "info")
        else
            reskate.ui.toast("Splitscreen disabled", "info")
        end
    end

    -- Layout Dropdown
    local layout_choices = get_layout_choices()
    local current_layout_idx = get_layout_index()
    if current_layout_idx > #layout_choices then current_layout_idx = 1 end
    local new_layout_idx = ui:dropdown("ss_layout", "Display Layout", layout_choices, current_layout_idx, "Screen split direction or dual monitor")
    if new_layout_idx ~= current_layout_idx then
        set_layout_by_index(new_layout_idx)
    end

    -- Aspect Ratio Toggle (Default: 16:9 Preserved / Pillarboxed)
    local is_preserve = true
    if reskate.splitscreen.is_preserve_aspect then
        is_preserve = reskate.splitscreen.is_preserve_aspect()
    end
    local new_preserve = ui:toggle("ss_preserve_aspect", "Preserve 16:9 Aspect Ratio (Undistorted)", is_preserve, "Enables 16:9 pillarboxing/letterboxing instead of edge-to-edge stretching")
    if new_preserve ~= is_preserve then
        reskate.splitscreen.set_preserve_aspect(new_preserve)
        reskate.ui.toast(new_preserve and "16:9 aspect ratio preserved" or "Edge-to-edge full width enabled", "info")
    end

    -- Audio Mode Dropdown
    local audio_choices = get_audio_choices()
    local current_audio_idx = get_audio_index()
    local new_audio_idx = ui:dropdown("ss_audio_mode", "Audio Mode", audio_choices, current_audio_idx, "Simultaneous audio, spatial L/R pan, or mute Player 2")
    if new_audio_idx ~= current_audio_idx then
        set_audio_by_index(new_audio_idx)
    end

    ui:separator()

    -- Graphics & Performance
    ui:card("Graphics & Performance")
    local is_opt = reskate.splitscreen.is_optimize_graphics and reskate.splitscreen.is_optimize_graphics() or false
    local new_opt = ui:toggle("ss_opt_graphics", "Optimize Graphics when Splitscreen", is_opt, "Applies graphics quality preset override across both instances")
    if new_opt ~= is_opt and reskate.splitscreen.set_optimize_graphics then
        reskate.splitscreen.set_optimize_graphics(new_opt)
    end

    if is_opt and reskate.splitscreen.get_graphics_presets then
        local presets = reskate.splitscreen.get_graphics_presets()
        local cur_preset = reskate.splitscreen.get_graphics_preset()
        local cur_idx = 1
        for i, p in ipairs(presets) do
            if p == cur_preset then cur_idx = i break end
        end
        local new_preset_idx = ui:dropdown("ss_preset", "Graphics Preset", presets, cur_idx, "Runtime preset applied to all instances")
        if new_preset_idx ~= cur_idx and reskate.splitscreen.set_graphics_preset then
            reskate.splitscreen.set_graphics_preset(presets[new_preset_idx])
        end
    end

    local is_fps = reskate.splitscreen.is_show_fps and reskate.splitscreen.is_show_fps() or false
    local new_fps = ui:toggle("ss_show_fps", "Show FPS Counter", is_fps, "Displays in-game frame rate in top-right corner of each instance")
    if new_fps ~= is_fps and reskate.splitscreen.set_show_fps then
        reskate.splitscreen.set_show_fps(new_fps)
    end

    ui:separator()

    -- Player 2 Controls & Actions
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

    -- Controller Mapping
    ui:card("Controller Routing")
    local pad_choices_dyn = get_pad_choices()
    local p1_pad = reskate.splitscreen.get_pad(0)
    local p2_pad = reskate.splitscreen.get_pad(1)

    local new_p1_pad_idx = ui:dropdown("p1_pad_drop", "Player 1 Controller", pad_choices_dyn, p1_pad + 1)
    if (new_p1_pad_idx - 1) ~= p1_pad then
        local chosen_slot = new_p1_pad_idx - 1
        if chosen_slot == 0 or reskate.splitscreen.is_pad_connected(chosen_slot) then
            reskate.splitscreen.set_pad(0, chosen_slot)
            reskate.ui.toast(string.format("Player 1 assigned to Gamepad %d", chosen_slot + 1), "info")
        else
            reskate.ui.toast(string.format("Gamepad %d is not connected!", chosen_slot + 1), "warning")
        end
    end

    local new_p2_pad_idx = ui:dropdown("p2_pad_drop", "Player 2 Controller", pad_choices_dyn, p2_pad + 1)
    if (new_p2_pad_idx - 1) ~= p2_pad then
        local chosen_slot = new_p2_pad_idx - 1
        if chosen_slot == 0 or reskate.splitscreen.is_pad_connected(chosen_slot) then
            reskate.splitscreen.set_pad(1, chosen_slot)
            reskate.ui.toast(string.format("Player 2 assigned to Gamepad %d", chosen_slot + 1), "info")
        else
            reskate.ui.toast(string.format("Gamepad %d is not connected!", chosen_slot + 1), "warning")
        end
    end

    local verbose_log = reskate.splitscreen.is_verbose_logging()
    local new_verbose_log = ui:toggle("ss_verbose_log", "Verbose Diagnostic Logging", verbose_log, "Write detailed Player 1, Player 2, and PadManager diagnostics to ReSkate.log")
    if new_verbose_log ~= verbose_log then
        reskate.splitscreen.set_verbose_logging(new_verbose_log)
        reskate.ui.toast(new_verbose_log and "Verbose logging enabled" or "Verbose logging disabled", "info")
    end

    ui:info("Status", reskate.splitscreen.status())
    ui:note("Controller Isolation: Gamepad 0 and Gamepad 1 are assigned independent game slots without input bleed.")
end)

-- Visual Divider & Player Viewport Indicators (Multi-Instance Architecture)
reskate.on("draw", function(d)
    -- Only render viewport HUD and borders when splitscreen is actively running (P2 spawned/joined)
    if not reskate.splitscreen.is_p2_spawned() then return end

    local screen = d:size()
    if screen.x <= 0 or screen.y <= 0 then return end

    local is_guest = reskate.splitscreen.is_guest and reskate.splitscreen.is_guest() or false
    local badge_text = is_guest and "P2" or "P1"
    local badge_color = is_guest and "#ff9900" or "#00d2ff"

    -- Player Badge (Top-Left corner of this viewport)
    d:rect(vector.create(16, 16, 0), vector.create(36, 22, 0), {colour = 0x0a0a0acc, fill = true, rounding = 4})
    d:text(vector.create(34, 18, 0), badge_text, {colour = badge_color, size = 13, align = "centre"})

    -- Visual dividing borders along window edges where instances meet
    local lay = reskate.splitscreen.get_layout()
    if lay == "horizontal" then
        if not is_guest then
            -- Host is top window: draw subtle 2px border along bottom edge
            d:line(vector.create(0, screen.y - 1, 0), vector.create(screen.x, screen.y - 1, 0), {colour = 0x000000ff, thickness = 2})
        else
            -- Guest is bottom window: draw subtle 2px border along top edge
            d:line(vector.create(0, 0, 0), vector.create(screen.x, 0, 0), {colour = 0x000000ff, thickness = 2})
        end
    elseif lay == "vertical" then
        if not is_guest then
            -- Host is left window: draw subtle 2px border along right edge
            d:line(vector.create(screen.x - 1, 0, 0), vector.create(screen.x - 1, screen.y, 0), {colour = 0x000000ff, thickness = 2})
        else
            -- Guest is right window: draw subtle 2px border along left edge
            d:line(vector.create(0, 0, 0), vector.create(0, screen.y, 0), {colour = 0x000000ff, thickness = 2})
        end
    end
end)

-- Plugin cleanup on unload (Decision 29)
reskate.on("unload", function()
    if reskate.splitscreen.is_p2_spawned() then
        reskate.splitscreen.despawn_p2()
    end
end)

reskate.log("Splitscreen plugin loaded successfully.")
