-- Splitscreen Multiplayer Plugin for ReSkate
-- Architecture: Multi-instance Couch Co-Op with Isolated Controller Routing & Dedicated Graphics Profile

local is_guest = reskate.process.is_guest and reskate.process.is_guest() or false
local my_guest_slot = (is_guest and reskate.process.guest_slot and reskate.process.guest_slot()) or 1
local my_player_index = is_guest and (my_guest_slot + 1) or 1
local current_tab = 1
local last_ss_active = nil
local session_start_time = 0.0
local opt_phase = is_guest and "watching" or "idle" -- "idle" | "waiting_for_peers" | "stabilizing" | "dialing" | "watching" | "floor_limited"
local opt_phase_start = 0.0
local opt_hud_visible = false
local OPT_WAIT_TIMEOUT_SEC = 45.0
local opt_stabilize_duration = 6.0
local OPT_CONVERGE_SEC = 12.0
local OPT_WATCH_LAG_SEC = 12.0
local OPT_FLOOR_CONFIRM_SEC = 20.0
local OPT_FLOOR_RECOVER_SEC = 10.0
local sustained_headroom_sec = 0.0
local sustained_in_budget_sec = 0.0
local sustained_lag_sec = 0.0
local sustained_floor_sec = 0.0
local sustained_floor_met_sec = 0.0
local step_down_cooldown_until = 0.0
local opt_saved_this_session = false
local opt_floor_reached = false
local opt_floor_notified = false
local opt_floor_live_fps = 0
local pending_target_fps = nil
local pending_target_fps_at = 0.0
local TARGET_FPS_DEBOUNCE_SEC = 0.50

local function get_stabilize_sec(player_count, is_manual_change)
    if is_manual_change then
        return 4.0
    end
    if (player_count or 2) >= 4 then
        return 15.0
    elseif (player_count or 2) == 3 then
        return 10.0
    end
    return 6.0
end
local guest_perfs = {}
local cfg_player_count = 2
local last_active_player_count = 1

local function is_splitscreen_host_active()
    if reskate.process.is_active and reskate.process.is_active() then
        return true
    end
    if reskate.process.is_p2_spawned and reskate.process.is_p2_spawned() then
        return true
    end
    for s = 1, 3 do
        if reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(s) then
            return true
        end
    end
    return false
end

local function parse_target_fps_number(val)
    local s = tostring(val or "")
    local num = tonumber(s:match("(%d+)"))
    if not num then return 60 end
    if num < 30 then num = 30 elseif num > 240 then num = 240 end
    return math.floor(num + 0.5)
end

-- Quad Player Color Palette (Decision 79, Slice 6.6)
local quad_hex_colors = {
    [1] = "#00d2ff", -- Cyan (P1)
    [2] = "#ff9900", -- Orange (P2)
    [3] = "#00ff66", -- Lime Green (P3)
    [4] = "#ff00aa", -- Magenta (P4)
}
local quad_uint_colors = {
    [1] = 0x00d2ffff,
    [2] = 0xff9900ff,
    [3] = 0x00ff66ff,
    [4] = 0xff00aaff,
}

-- Synchronize guest rumble preference on startup (Slice 4.1)
if is_guest and reskate.input.set_guest_rumble then
    local cur_rumble = reskate.storage.get("guest_rumble") ~= false
    reskate.input.set_guest_rumble(cur_rumble)
end

-- Synchronize host settings persistence on startup (Show FPS, Verbose Logging, Target Minimum FPS)
if not is_guest then
    if reskate.graphics.set_show_fps then
        local s_fps = reskate.storage.get("show_fps")
        if s_fps ~= nil then reskate.graphics.set_show_fps(s_fps) end
    end
    if reskate.graphics.set_target_framerate then
        local s_tfps = reskate.storage.get("target_fps")
        if type(s_tfps) == "number" and s_tfps >= 30 and s_tfps <= 240 then
            reskate.graphics.set_target_framerate(string.format("%d FPS", math.floor(s_tfps + 0.5)))
        end
    end
    if reskate.process.set_verbose_logging then
        local s_verb = reskate.storage.get("verbose_logging")
        if s_verb ~= nil then reskate.process.set_verbose_logging(s_verb) end
    end
end

-- If running as guest player 2, disable non-permitted menu options via reskate.menu API
if is_guest and reskate.menu and reskate.menu.disable_option then
    reskate.menu.disable_option({
        -- Store & economy
        "Store",
        "ID_MENU_STORE",
        -- Social & Multiplayer tab pages (Bug 2: social/multiplayer menu page disabled for P2)
        "Social",
        "ID_MENU_SOCIAL",
        "Multiplayer",
        "Splitscreen",
        "Hub",
        "ID_MENU_HUB",
        "Mod Options",
        "Mod Manager",
        -- Side menu options (Bug 3: settings, experimental settings, report, feedback, credits disabled for P2)
        "Settings",
        "ID_MENU_SETTINGS",
        "Experimental Settings",
        "Experimental",
        "ID_MENU_EXPERIMENTAL",
        "ID_MENU_EXPERIMENTAL_SETTINGS",
        "Report",
        "ID_MENU_REPORT",
        "Feedback",
        "Give Feedback",
        "GiveFeedback",
        "ID_MENU_FEEDBACK",
        "ID_MENU_GIVE_FEEDBACK",
        "Credits",
        "ID_MENU_CREDITS"
    })
    if reskate.menu.hide_tab then
        reskate.menu.hide_tab("pause.social", {
            "SERVER BROWSER", "FRIENDS", "HOST LOBBY", "CURRENT SESSION", "VOICE CHAT", "SESSION SETTINGS", "IGNORED PLAYERS"
        })
        reskate.menu.hide_tab("overlay.multiplayer", {
            "SERVERS", "HOST", "SESSION", "VOICE", "BANS AND IGNORED", "PLAYERS AND CHAT"
        })
    end
end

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

local cached_show_badge = (reskate.storage.get("show_badge") ~= false)

local function log_verbose(msg)
    if reskate.process.is_verbose_logging and reskate.process.is_verbose_logging() then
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
        if reskate.process.is_verbose_logging and reskate.process.is_verbose_logging() then
            reskate.log(string.format("[Splitscreen IPC] Sent %s: %s", tostring(payload.type), text))
        end
    end)
end

local function is_slot_spawned(slot)
    if reskate.process.is_guest_spawned then
        return reskate.process.is_guest_spawned(slot)
    end
    return (slot == 1) and reskate.process.is_p2_spawned and reskate.process.is_p2_spawned() or false
end

local function prune_stale_guest_perfs()
    for slot = 1, 3 do
        if not is_slot_spawned(slot) then
            guest_perfs[slot] = nil
        end
    end
end

local function all_spawned_guests_ready(now_clock)
    local any_spawned = false
    for slot = 1, 3 do
        if is_slot_spawned(slot) then
            any_spawned = true
            local gp = guest_perfs[slot]
            if not gp or (now_clock - gp.last_seen) >= 3.5 then
                return false
            end
        end
    end
    return any_spawned
end

local function broadcast_opt_state(active, phase)
    if not is_guest then
        send_ipc({type = "opt_state", active = active, phase = phase})
    end
end

local function trigger_optimization_window(force_dial)
    local now_clock = os.clock()
    sustained_headroom_sec = 0.0
    sustained_in_budget_sec = 0.0
    sustained_lag_sec = 0.0
    sustained_floor_sec = 0.0
    sustained_floor_met_sec = 0.0
    opt_saved_this_session = false
    opt_floor_reached = false
    opt_floor_notified = false
    opt_floor_live_fps = 0
    if is_guest then return end

    local cur_count = reskate.process.active_player_count and reskate.process.active_player_count() or 2
    opt_stabilize_duration = get_stabilize_sec(cur_count, force_dial == true)

    prune_stale_guest_perfs()
    local ms = reskate.process.get_map_switch_status and reskate.process.get_map_switch_status() or nil
    if ms and ms.active then
        opt_phase = "waiting_for_peers"
    elseif force_dial or all_spawned_guests_ready(now_clock) then
        opt_phase = "stabilizing"
    else
        opt_phase = "waiting_for_peers"
    end
    opt_phase_start = now_clock
    opt_hud_visible = true
    broadcast_opt_state(true, opt_phase)
    log_verbose("[Auto-Optimizer] Phase -> " .. opt_phase)
end

local function flush_pending_target_fps(now_clock)
    if is_guest or not pending_target_fps then return end
    if (now_clock - pending_target_fps_at) < TARGET_FPS_DEBOUNCE_SEC then return end
    local val = pending_target_fps
    pending_target_fps = nil
    local chosen_fps = string.format("%d FPS", val)
    if reskate.graphics.set_target_framerate then
        reskate.graphics.set_target_framerate(chosen_fps)
    end
    reskate.storage.set("target_fps", val)
    send_ipc({
        type = "graphics",
        preset = reskate.graphics.get_graphics_preset(),
        fps = chosen_fps,
        show_fps = reskate.graphics.is_show_fps()
    })
    reskate.ui.toast(string.format("Target minimum frame rate set to %d FPS+", val), "info")
    opt_floor_reached = false
    opt_floor_notified = false
    opt_floor_live_fps = 0
    sustained_floor_sec = 0.0
    sustained_floor_met_sec = 0.0
    if is_splitscreen_host_active() and reskate.graphics.is_optimize_graphics and reskate.graphics.is_optimize_graphics() then
        trigger_optimization_window(true)
    end
end

-- ============================================================================
-- Independent Monitor Configuration per Player Count (Decisions 64, 76)
-- ============================================================================

local cached_monitor_configs = {}

local function get_primary_monitor_index()
    if reskate.window.get_primary_monitor then
        local p = reskate.window.get_primary_monitor()
        if type(p) == "number" and p >= 0 then
            return p
        end
    end
    if reskate.window.get_monitors_info then
        local mons = reskate.window.get_monitors_info()
        for _, m in ipairs(mons) do
            if m.is_primary then
                return m.index
            end
        end
    end
    if reskate.window.get_player_monitor then
        local p1_mon = reskate.window.get_player_monitor(0)
        if type(p1_mon) == "number" and p1_mon >= 0 then
            return p1_mon
        end
    end
    return 0
end

local function get_default_monitor_config(player_count)
    local assignments = {}
    local mon_layouts = { ["0"] = "horizontal", ["1"] = "horizontal", ["2"] = "horizontal", ["3"] = "horizontal" }
    local primary_idx = get_primary_monitor_index()

    -- Per Decision 1.3: B & Issue 3: all players start on the Primary Display the game launched on
    for i = 1, player_count do
        assignments[i] = primary_idx
    end

    return {
        assignments = assignments,
        monitor_layouts = mon_layouts,
        is_customized = false
    }
end

local function sanitize_monitor_config(cfg, player_count)
    local clean_assignments = {}
    local primary_idx = get_primary_monitor_index()
    for p = 1, player_count do
        local v = (cfg and cfg.assignments and cfg.assignments[p])
        if type(v) ~= "number" then v = primary_idx end
        table.insert(clean_assignments, v)
    end
    local clean_layouts = {}
    for m = 0, 3 do
        local lay = "horizontal"
        if cfg and cfg.monitor_layouts then
            lay = cfg.monitor_layouts[tostring(m)] or cfg.monitor_layouts[m] or "horizontal"
        end
        clean_layouts[tostring(m)] = lay
    end
    return {
        assignments = clean_assignments,
        monitor_layouts = clean_layouts,
        is_customized = (cfg and cfg.is_customized) and true or false
    }
end

local function load_monitor_config(player_count)
    if cached_monitor_configs[player_count] then
        return cached_monitor_configs[player_count]
    end

    local key = string.format("monitor_config_%dp", player_count)
    local stored = reskate.storage.get(key)
    local primary_idx = get_primary_monitor_index()

    if type(stored) == "table" and stored.assignments then
        local cfg = {
            assignments = {},
            monitor_layouts = { ["0"] = "horizontal", ["1"] = "horizontal", ["2"] = "horizontal", ["3"] = "horizontal" },
            is_customized = (stored.is_customized == true)
        }
        for p = 1, player_count do
            local val = stored.assignments[p] or stored.assignments[p - 1] or stored.assignments[tostring(p)] or stored.assignments[tostring(p - 1)]
            cfg.assignments[p] = (type(val) == "number") and val or primary_idx
        end
        if type(stored.monitor_layouts) == "table" then
            for m = 0, 3 do
                local lay = stored.monitor_layouts[tostring(m)] or stored.monitor_layouts[m]
                if lay == "vertical" or lay == "horizontal" then
                    cfg.monitor_layouts[tostring(m)] = lay
                end
            end
        end

        -- Migration: If config was uncustomized and all players were defaulted to index 0, but primary display is not 0, migrate to primary display
        if not cfg.is_customized and primary_idx ~= 0 then
            local all_zero = true
            for p = 1, player_count do
                if cfg.assignments[p] ~= 0 then all_zero = false; break end
            end
            if all_zero then
                for p = 1, player_count do
                    cfg.assignments[p] = primary_idx
                end
                save_monitor_config(player_count, cfg)
            end
        end

        cached_monitor_configs[player_count] = cfg
        return cfg
    end

    local def_cfg = get_default_monitor_config(player_count)
    cached_monitor_configs[player_count] = def_cfg
    return def_cfg
end

local function apply_monitor_config(player_count, cfg)
    if not cfg or not cfg.assignments then return end

    local distinct_monitors = {}
    local first_mon = nil
    local is_multi_mon = false
    local monitors = reskate.window.get_monitors_info()
    local max_mon = (#monitors > 0) and (#monitors - 1) or 0

    -- Order slots by active player ordinal first (P1=0, then spawned guests 1..3, then inactive slots 1..3)
    -- so out-of-order dropouts (e.g. P2 leaving a 4P session -> P1, P3, P4 remain) still map cleanly onto
    -- the 3-Player display profile instead of leaving Monitor 1 empty while P3 & P4 stay split.
    local ordered_slots = {0}
    local inactive_slots = {}
    for s = 1, 3 do
        if is_slot_spawned(s) then
            table.insert(ordered_slots, s)
        else
            table.insert(inactive_slots, s)
        end
    end
    for _, s in ipairs(inactive_slots) do
        table.insert(ordered_slots, s)
    end

    for p = 1, player_count do
        local slot_idx = ordered_slots[p] or (p - 1)
        local m = cfg.assignments[p] or 0
        if m > max_mon then m = max_mon end
        reskate.window.set_player_monitor(slot_idx, m)
        if first_mon == nil then
            first_mon = m
        elseif m ~= first_mon then
            is_multi_mon = true
        end
        distinct_monitors[m] = (distinct_monitors[m] or 0) + 1
    end

    -- Pre-seed the next-joining inactive slot from the (player_count + 1) profile so controller START
    -- dynamic joins in C++ immediately resolve the right monitor, dimensions, and HDR flag on frame 0.
    local next_cfg = nil
    if player_count < 4 then
        next_cfg = load_monitor_config(player_count + 1)
        if next_cfg and next_cfg.assignments then
            local next_slot = ordered_slots[player_count + 1]
            local next_m = next_cfg.assignments[player_count + 1]
            if type(next_slot) == "number" and type(next_m) == "number" then
                if next_m > max_mon then next_m = max_mon end
                reskate.window.set_player_monitor(next_slot, next_m)
            end
        end
    end

    if cfg.monitor_layouts and reskate.window.set_monitor_layout then
        for m = 0, 3 do
            local lay = cfg.monitor_layouts[tostring(m)] or cfg.monitor_layouts[m] or "horizontal"
            if (distinct_monitors[m] or 0) < 2 and next_cfg and next_cfg.monitor_layouts then
                lay = next_cfg.monitor_layouts[tostring(m)] or next_cfg.monitor_layouts[m] or lay
            end
            reskate.window.set_monitor_layout(m, lay)
        end
    end

    if is_multi_mon and #monitors >= 2 then
        reskate.window.set_layout("multi_monitor")
    else
        local target_mon = first_mon or 0
        local count_on_mon = distinct_monitors[target_mon] or player_count
        if count_on_mon == 2 then
            local lay = cfg.monitor_layouts[tostring(target_mon)] or cfg.monitor_layouts[target_mon] or "horizontal"
            reskate.window.set_layout(lay)
        else
            reskate.window.set_layout("horizontal")
        end
    end

    send_ipc({
        type = "layout",
        layout = reskate.window.get_layout()
    })
end

local function save_monitor_config(player_count, cfg)
    cached_monitor_configs[player_count] = cfg
    local key = string.format("monitor_config_%dp", player_count)
    local clean = sanitize_monitor_config(cfg, player_count)
    local ok, err = pcall(function()
        reskate.storage.set(key, clean)
    end)
    if not ok then
        log_verbose(string.format("[Storage Error] save_monitor_config failed: %s", tostring(err)))
    end
end

-- Apply saved monitor config for current active player count on startup (Slice 6.3)
if not is_guest then
    local cur_count = reskate.process.active_player_count and reskate.process.active_player_count() or 2
    if cur_count < 2 then cur_count = 2 end
    if cur_count > 4 then cur_count = 4 end
    cfg_player_count = cur_count
    local initial_cfg = load_monitor_config(cur_count)
    apply_monitor_config(cur_count, initial_cfg)
end

reskate.on("message", function(from, text)
    local ok, msg = pcall(reskate.json.decode, text)
    if not ok or type(msg) ~= "table" or not msg.type then return end
    local sender = type(from) == "table" and (from.name or tostring(from.id)) or "peer"
    if reskate.process.is_verbose_logging and reskate.process.is_verbose_logging() then
        reskate.log(string.format("[Splitscreen IPC] Received %s from %s: %s", tostring(msg.type), sender, text))
    end

    if msg.type == "layout" then
        if is_guest then
            if msg.layout then reskate.window.set_layout(msg.layout) end
        end
    elseif msg.type == "graphics" then
        if is_guest then
            if msg.preset then reskate.graphics.set_graphics_preset(msg.preset) end
            if msg.fps then reskate.graphics.set_target_framerate(msg.fps) end
            if msg.show_fps ~= nil then reskate.graphics.set_show_fps(msg.show_fps) end
            if msg.tier_key and msg.tier_val then
                reskate.graphics.apply_tier_setting(msg.tier_key, msg.tier_val)
            end
        end
    elseif msg.type == "perf" then
        if not is_guest then
            local slot = tonumber(msg.slot) or 1
            local avg_ft = tonumber(msg.avg_ft) or 16.6
            local low_ft = tonumber(msg.low_ft) or 16.6
            guest_perfs[slot] = {
                avg_ft = avg_ft,
                low_ft = low_ft,
                work_avg = tonumber(msg.work_avg) or avg_ft,
                work_low = tonumber(msg.work_low) or low_ft,
                last_seen = os.clock()
            }
        end
    elseif msg.type == "audio" then
        if is_guest then
            if msg.mode then reskate.audio.set_mode(msg.mode) end
            if msg.inverted ~= nil and reskate.audio.set_inverted then
                reskate.audio.set_inverted(msg.inverted)
            end
        end
    elseif msg.type == "dropout" then
        if not is_guest then
            local slot = msg.slot or 1
            guest_perfs[slot] = nil
            reskate.log(string.format("[Splitscreen IPC] Received dropout notification from Guest slot %d. Despawning Player %d.", slot, slot + 1))
            if reskate.process.despawn_guest then
                reskate.process.despawn_guest(slot)
            elseif reskate.process.is_p2_spawned() then
                reskate.process.despawn_p2()
            end
            reskate.ui.toast(string.format("Player %d dropped out", slot + 1), "info")
            trigger_optimization_window(false)
            local cur_count = reskate.process.active_player_count and reskate.process.active_player_count() or 1
            if cur_count >= 2 and cur_count <= 4 then
                cfg_player_count = cur_count
                local cfg = load_monitor_config(cur_count)
                apply_monitor_config(cur_count, cfg)
            end
        end
    elseif msg.type == "opt_state" then
        if is_guest then
            opt_hud_visible = (msg.active == true)
            if type(msg.phase) == "string" and msg.phase ~= "" then
                opt_phase = msg.phase
            end
        end
    elseif msg.type == "opt_window" then
        if is_guest then
            opt_hud_visible = true
            opt_phase = "dialing"
        end
    elseif msg.type == "safe_spawn" then
        if is_guest and msg.pos then
            log_verbose(string.format("[Splitscreen] Safe spawn received: (%.2f, %.2f, %.2f) heading=%.2f",
                msg.pos.x or msg.pos[1] or 0, msg.pos.y or msg.pos[2] or 0, msg.pos.z or msg.pos[3] or 0, msg.heading or 0))
            if reskate.skater and reskate.skater.teleport then
                pcall(reskate.skater.teleport, msg.pos, msg.heading, { on_board = true })
            end
        end
    elseif msg.type == "fast_travel" then
        if msg.destination then
            log_verbose(string.format("[Splitscreen] Fast-travel notification: %s is traveling to %s", tostring(msg.skater or "Partner"), tostring(msg.destination)))
            reskate.ui.toast(string.format("%s fast-traveled to %s", tostring(msg.skater or "Partner"), tostring(msg.destination)), "info")
        end
    elseif msg.type == "pad_remap" then
        if is_guest and msg.slot == my_guest_slot and type(msg.pad) == "number" and msg.pad >= 1 and msg.pad <= 3 then
            if reskate.input.set_guest_pad then
                reskate.input.set_guest_pad(msg.pad)
            elseif reskate.input.set_player_pad then
                reskate.input.set_player_pad(msg.slot, msg.pad)
            end
            log_verbose(string.format("[Splitscreen] Remapped local guest pad to Pad %d", msg.pad))
        end
    end
end)

reskate.on("player_joined", function(player)
    local name = type(player) == "table" and (player.name or tostring(player.id)) or "player"
    log_verbose("[Splitscreen] player_joined event: " .. name)
    if not is_guest and is_splitscreen_host_active() then
        session_start_time = os.clock()
        trigger_optimization_window(false)

        local cur_count = reskate.process.active_player_count and reskate.process.active_player_count() or 2
        if cur_count >= 2 and cur_count <= 4 then
            cfg_player_count = cur_count
            local cfg = load_monitor_config(cur_count)
            apply_monitor_config(cur_count, cfg)
        end
        -- Sync current layout, graphics, and audio configuration to the joined guest
        local lay = reskate.window.get_layout()
        send_ipc({type = "layout", layout = lay})

        local preset = reskate.graphics.get_graphics_preset()
        local fps = reskate.graphics.get_target_framerate()
        local show_fps = reskate.graphics.is_show_fps()
        send_ipc({type = "graphics", preset = preset, fps = fps, show_fps = show_fps})

        local audio = reskate.audio.get_mode()
        local inverted = reskate.audio.is_inverted and reskate.audio.is_inverted() or false
        send_ipc({type = "audio", mode = audio, inverted = inverted})
    end
end)

reskate.on("level_loaded", function(name)
    log_verbose("[Splitscreen] level_loaded event: " .. tostring(name))
    session_start_time = os.clock()
    trigger_optimization_window(false)
end)

-- ============================================================================
-- Options & Mapping Tables
-- ============================================================================

local function get_audio_choices()
    return {"Combined (Full Stereo)", "Separated (Left / Right Split)", "Mute Guests"}
end

local function get_audio_index()
    local mode = reskate.audio.get_mode()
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
    reskate.audio.set_mode(mode)
    local inverted = reskate.audio.is_inverted and reskate.audio.is_inverted() or false
    send_ipc({type = "audio", mode = mode, inverted = inverted})
end

local function get_pad_choices()
    return {"Pad 0", "Pad 1", "Pad 2", "Pad 3"}
end

-- Preset mappings
local preset_names = {"Low", "Medium", "High", "Ultra", "Custom"}
local preset_tier_keys = {
    Low = "global_graphics_quality_low",
    Medium = "global_graphics_quality_medium",
    High = "global_graphics_quality_high",
    Ultra = "global_graphics_quality_ultra"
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
local last_p2_spawned = false

local function ensure_custom_preset()
    if reskate.graphics.get_graphics_preset() ~= "Custom" then
        reskate.graphics.set_graphics_preset("Custom")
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

local function get_local_present_perf()
    if reskate.graphics.get_frame_present_ms then
        local p_avg, p_low = reskate.graphics.get_frame_present_ms()
        if type(p_avg) == "number" and p_avg > 0.1 then
            local resolved_low = (type(p_low) == "number" and p_low > 0.1) and p_low or p_avg
            return p_avg, resolved_low
        end
    end
    return compute_rolling_perf()
end

local function get_local_work_perf(fallback_avg, fallback_low)
    if reskate.graphics.get_frame_work_ms then
        local w_avg, w_low = reskate.graphics.get_frame_work_ms()
        if type(w_avg) == "number" and w_avg > 0.1 then
            local resolved_low = (type(w_low) == "number" and w_low > 0.1) and w_low or w_avg
            return w_avg, resolved_low
        end
    end
    return fallback_avg, fallback_low
end

local function get_tier_level(setting_key, prefix)
    local val = reskate.graphics.read_tier_setting(setting_key)
    for idx, name in ipairs(std_quality_names) do
        if val == (prefix .. "_" .. string.lower(name)) then
            return idx, name
        end
    end
    return 1, "Low"
end

local function set_tier_level(setting_key, prefix, level_idx)
    if level_idx < 1 then level_idx = 1 elseif level_idx > 4 then level_idx = 4 end
    local name = std_quality_names[level_idx]
    local val = prefix .. "_" .. string.lower(name)
    reskate.graphics.apply_tier_setting(setting_key, val)
    send_ipc({type = "graphics", tier_key = setting_key, tier_val = val, preset = "Custom"})
    return name
end

local function profile_storage_key(player_count)
    local n = tonumber(player_count) or 2
    if n < 2 then n = 2 elseif n > 4 then n = 4 end
    return string.format("auto_opt_saved_config_%dp", n)
end

local function save_optimized_graphics_config(player_count)
    local key = profile_storage_key(player_count)
    local saved_cfg = {
        res_scale_enable = reskate.graphics.read_tier_setting("Resolution Scale Enable"),
        resolution = reskate.graphics.read_tier_setting("Resolution"),
        shadows = reskate.graphics.read_tier_setting("Shadows"),
        ambient_occlusion = reskate.graphics.read_tier_setting("Ambient Occlusion"),
        lighting = reskate.graphics.read_tier_setting("Lighting"),
        effects_quality = reskate.graphics.read_tier_setting("Effects Quality"),
        mesh_quality = reskate.graphics.read_tier_setting("Mesh Quality"),
        post_process = reskate.graphics.read_tier_setting("Post Process"),
        dof = reskate.graphics.read_tier_setting("Depth of Field"),
        motion_blur = reskate.graphics.read_tier_setting("Motion Blur"),
        gibs = reskate.graphics.read_tier_setting("GIBS"),
        gi_grid = reskate.graphics.read_tier_setting("GI Grid"),
        texture_filtering = reskate.graphics.read_tier_setting("Texture Filtering"),
        texture_quality = reskate.graphics.read_tier_setting("Texture Quality"),
        dlss_q = reskate.graphics.read_tier_setting("Frame Synthesis Quality DLSS"),
        fsr_q = reskate.graphics.read_tier_setting("Frame Synthesis Quality FSR"),
        xess_q = reskate.graphics.read_tier_setting("Frame Synthesis Quality XeSS"),
        sharpness = reskate.storage.get("upscale_sharpness") or 50.0
    }
    reskate.storage.set(key, saved_cfg)
    log_verbose(string.format("[Auto-Optimizer] Saved optimized graphics profile (%s) to storage.", key))
end

local function apply_saved_optimized_config(player_count)
    local key = profile_storage_key(player_count)
    local saved = reskate.storage.get(key)
    if type(saved) == "table" then
        local changed = false
        local function apply_if_diff(setting_name, target_val)
            if target_val == nil then return end
            if reskate.graphics.read_tier_setting(setting_name) ~= target_val then
                reskate.graphics.apply_tier_setting(setting_name, target_val)
                changed = true
            end
        end
        apply_if_diff("Resolution Scale Enable", saved.res_scale_enable)
        apply_if_diff("Resolution", saved.resolution)
        apply_if_diff("Shadows", saved.shadows)
        apply_if_diff("Ambient Occlusion", saved.ambient_occlusion)
        apply_if_diff("Lighting", saved.lighting)
        apply_if_diff("Effects Quality", saved.effects_quality)
        apply_if_diff("Mesh Quality", saved.mesh_quality)
        apply_if_diff("Post Process", saved.post_process)
        apply_if_diff("Depth of Field", saved.dof)
        apply_if_diff("Motion Blur", saved.motion_blur)
        apply_if_diff("GIBS", saved.gibs)
        apply_if_diff("GI Grid", saved.gi_grid)
        apply_if_diff("Texture Filtering", saved.texture_filtering)
        apply_if_diff("Texture Quality", saved.texture_quality)
        apply_if_diff("Frame Synthesis Quality DLSS", saved.dlss_q)
        apply_if_diff("Frame Synthesis Quality FSR", saved.fsr_q)
        apply_if_diff("Frame Synthesis Quality XeSS", saved.xess_q)
        if saved.sharpness then
            if reskate.storage.get("upscale_sharpness") ~= saved.sharpness then
                reskate.storage.set("upscale_sharpness", saved.sharpness)
            end
            local sharp_str = string.format("%.2f", saved.sharpness / 100.0)
            local cur_num = tonumber(reskate.graphics.read_tier_setting("Frame Synthesis Sharpness"))
            local tgt_num = tonumber(sharp_str)
            if not cur_num or not tgt_num or math.abs(cur_num - tgt_num) > 0.015 then
                reskate.graphics.apply_tier_setting("Frame Synthesis Sharpness", sharp_str)
                changed = true
            end
        end
        if changed then
            ensure_custom_preset()
            if reskate.graphics.request_tier_rebuild then
                reskate.graphics.request_tier_rebuild()
            end
            log_verbose(string.format("[Auto-Optimizer] Restored saved graphics profile (%s).", key))
        else
            log_verbose(string.format("[Auto-Optimizer] Saved graphics profile (%s) already active; skipped redundant tier rebuild.", key))
        end
        return true
    end
    return false
end

local function try_step_down_graphics()
    -- 1. If an upscaler is active, adjust its quality first (never changes the Upscaling method)
    local cur_upscaler = reskate.graphics.read_tier_setting("Frame Synthesis Mode")
    if cur_upscaler == "frame_synthesis_mode_dlss" then
        local dlss_order = {"frame_synthesis_quality_dlss_dlaa", "frame_synthesis_quality_dlss_quality", "frame_synthesis_quality_dlss_balanced", "frame_synthesis_quality_dlss_performance", "frame_synthesis_quality_dlss_ultra_performance"}
        local cur_dlss = reskate.graphics.read_tier_setting("Frame Synthesis Quality DLSS")
        local cur_idx = 2
        for idx, key in ipairs(dlss_order) do if key == cur_dlss then cur_idx = idx; break end end
        if cur_idx < #dlss_order then
            local next_q = dlss_order[cur_idx + 1]
            reskate.graphics.apply_tier_setting("Frame Synthesis Quality DLSS", next_q)
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality DLSS", tier_val = next_q, preset = "Custom"})
            return true, "Reduced DLSS Quality to " .. next_q
        end
    elseif cur_upscaler == "frame_synthesis_mode_fsr" then
        local fsr_order = {"frame_synthesis_quality_fsr3_native", "frame_synthesis_quality_fsr3_ultra_quality", "frame_synthesis_quality_fsr3_quality", "frame_synthesis_quality_fsr3_balanced", "frame_synthesis_quality_fsr3_performance"}
        local cur_fsr = reskate.graphics.read_tier_setting("Frame Synthesis Quality FSR")
        local cur_idx = 3
        for idx, key in ipairs(fsr_order) do if key == cur_fsr then cur_idx = idx; break end end
        if cur_idx < #fsr_order then
            local next_q = fsr_order[cur_idx + 1]
            reskate.graphics.apply_tier_setting("Frame Synthesis Quality FSR", next_q)
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality FSR", tier_val = next_q, preset = "Custom"})
            return true, "Reduced FSR Quality to " .. next_q
        end
    elseif cur_upscaler == "frame_synthesis_mode_xe_ss" then
        local xess_order = {"frame_synthesis_quality_xe_ss_native", "frame_synthesis_quality_xe_ss_ultra_quality_plus", "frame_synthesis_quality_xe_ss_ultra_quality", "frame_synthesis_quality_xe_ss_quality", "frame_synthesis_quality_xe_ss_balanced", "frame_synthesis_quality_xe_ss_performance", "frame_synthesis_quality_xe_ss_ultra_performance"}
        local cur_xess = reskate.graphics.read_tier_setting("Frame Synthesis Quality XeSS")
        local cur_idx = 4
        for idx, key in ipairs(xess_order) do if key == cur_xess then cur_idx = idx; break end end
        if cur_idx < #xess_order then
            local next_q = xess_order[cur_idx + 1]
            reskate.graphics.apply_tier_setting("Frame Synthesis Quality XeSS", next_q)
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality XeSS", tier_val = next_q, preset = "Custom"})
            return true, "Reduced XeSS Quality to " .. next_q
        end
    end

    -- 2. Dynamic resolution scaling engages (scales down toward minimum threshold)
    local dyn_res_on = reskate.graphics.read_tier_setting("Resolution Scale Enable") == "resolution_scaling_on"
    if not dyn_res_on then
        reskate.graphics.apply_tier_setting("Resolution Scale Enable", "resolution_scaling_on")
        reskate.graphics.apply_tier_setting("Resolution", "resolution_scale_0_9_to_1")
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "Resolution Scale Enable", tier_val = "resolution_scaling_on", preset = "Custom"})
        send_ipc({type = "graphics", tier_key = "Resolution", tier_val = "resolution_scale_0_9_to_1", preset = "Custom"})
        return true, "Engaged Dynamic Resolution Scaling (90%)"
    end

    local cur_scale = reskate.graphics.read_tier_setting("Resolution")
    local scale_order = {"resolution_scale_1", "resolution_scale_0_9_to_1", "resolution_scale_0_8_to_1", "resolution_scale_0_7_to_1", "resolution_scale_0_6_to_1", "resolution_scale_0_5_to_1"}
    local cur_s_idx = 1
    for i, k in ipairs(scale_order) do
        if cur_scale == k then cur_s_idx = i; break end
    end
    if cur_s_idx < #scale_order then
        local next_s = scale_order[cur_s_idx + 1]
        reskate.graphics.apply_tier_setting("Resolution", next_s)
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "Resolution", tier_val = next_s, preset = "Custom"})
        return true, "Lowered Dynamic Resolution floor to " .. next_s
    end

    -- 3. Shadows and Ambient Occlusion step down (independently; AO stops at SSAO to match engine constraint)
    local sh_lvl = get_tier_level("Shadows", "shadows")
    if sh_lvl > 1 then
        set_tier_level("Shadows", "shadows", sh_lvl - 1)
        ensure_custom_preset()
        return true, "Reduced Shadows"
    end

    local cur_ao = reskate.graphics.read_tier_setting("Ambient Occlusion")
    if cur_ao == "ambient_occlusion_gtao_full" then
        reskate.graphics.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_gtao_half")
        send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_gtao_half", preset = "Custom"})
        ensure_custom_preset()
        return true, "Reduced Ambient Occlusion to GTAO Half"
    elseif cur_ao == "ambient_occlusion_gtao_half" then
        reskate.graphics.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_ssao")
        send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_ssao", preset = "Custom"})
        ensure_custom_preset()
        return true, "Reduced Ambient Occlusion to SSAO"
    end

    -- 4. Volumetric lighting and effects quality step down
    local lt_lvl = get_tier_level("Lighting", "lighting")
    local fx_lvl = get_tier_level("Effects Quality", "effects_quality")
    if lt_lvl > 1 or fx_lvl > 1 then
        if lt_lvl > 1 then set_tier_level("Lighting", "lighting", lt_lvl - 1) end
        if fx_lvl > 1 then set_tier_level("Effects Quality", "effects_quality", fx_lvl - 1) end
        ensure_custom_preset()
        return true, "Reduced Lighting and Effects Quality"
    end

    -- 5. Mesh LOD distances adjust
    local mesh_lvl = get_tier_level("Mesh Quality", "mesh_quality")
    if mesh_lvl > 1 then
        set_tier_level("Mesh Quality", "mesh_quality", mesh_lvl - 1)
        ensure_custom_preset()
        return true, "Reduced Mesh Quality"
    end

    -- 6. Post-processing steps down
    local pp_lvl = get_tier_level("Post Process", "post_process")
    if pp_lvl > 1 then
        set_tier_level("Post Process", "post_process", pp_lvl - 1)
        ensure_custom_preset()
        return true, "Reduced Post-Processing"
    end

    -- 7. Depth of Field and Motion Blur step down
    local cur_dof = reskate.graphics.read_tier_setting("Depth of Field")
    if cur_dof ~= "depth_of_field_off" then
        reskate.graphics.apply_tier_setting("Depth of Field", "depth_of_field_off")
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "Depth of Field", tier_val = "depth_of_field_off", preset = "Custom"})
        return true, "Disabled Depth of Field"
    end

    local cur_mb = reskate.graphics.read_tier_setting("Motion Blur")
    if cur_mb ~= "motion_blur_off" then
        reskate.graphics.apply_tier_setting("Motion Blur", "motion_blur_off")
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "Motion Blur", tier_val = "motion_blur_off", preset = "Custom"})
        return true, "Disabled Motion Blur"
    end

    -- 8. GI Grid and GIBS (Ray Traced Indirect Lighting) step down
    local cur_gibs = reskate.graphics.read_tier_setting("GIBS")
    if cur_gibs == "gibs_on" then
        reskate.graphics.apply_tier_setting("GIBS", "gibs_off")
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "GIBS", tier_val = "gibs_off", preset = "Custom"})
        return true, "Disabled Ray-Traced GIBS"
    end

    local gi_lvl = get_tier_level("GI Grid", "gi_grid")
    if gi_lvl > 1 then
        set_tier_level("GI Grid", "gi_grid", gi_lvl - 1)
        ensure_custom_preset()
        return true, "Reduced GI Grid Detail"
    end

    -- 9. Texture Filtering steps down
    local tf_lvl = get_tier_level("Texture Filtering", "texture_filtering")
    if tf_lvl > 1 then
        set_tier_level("Texture Filtering", "texture_filtering", tf_lvl - 1)
        ensure_custom_preset()
        return true, "Reduced Texture Filtering"
    end

    -- 10. Texture Quality steps down
    local tq_lvl = get_tier_level("Texture Quality", "texture_quality")
    if tq_lvl > 1 then
        set_tier_level("Texture Quality", "texture_quality", tq_lvl - 1)
        ensure_custom_preset()
        return true, "Reduced Texture Quality"
    end

    return false, nil
end

local function is_at_graphics_floor()
    local cur_upscaler = reskate.graphics.read_tier_setting("Frame Synthesis Mode")
    if cur_upscaler == "frame_synthesis_mode_dlss" then
        if reskate.graphics.read_tier_setting("Frame Synthesis Quality DLSS") ~= "frame_synthesis_quality_dlss_ultra_performance" then
            return false
        end
    elseif cur_upscaler == "frame_synthesis_mode_fsr" then
        if reskate.graphics.read_tier_setting("Frame Synthesis Quality FSR") ~= "frame_synthesis_quality_fsr3_performance" then
            return false
        end
    elseif cur_upscaler == "frame_synthesis_mode_xe_ss" then
        if reskate.graphics.read_tier_setting("Frame Synthesis Quality XeSS") ~= "frame_synthesis_quality_xe_ss_ultra_performance" then
            return false
        end
    end

    if reskate.graphics.read_tier_setting("Resolution Scale Enable") ~= "resolution_scaling_on" then
        return false
    end
    if reskate.graphics.read_tier_setting("Resolution") ~= "resolution_scale_0_5_to_1" then
        return false
    end
    if get_tier_level("Shadows", "shadows") > 1 then return false end
    local cur_ao = reskate.graphics.read_tier_setting("Ambient Occlusion")
    if cur_ao == "ambient_occlusion_gtao_full" or cur_ao == "ambient_occlusion_gtao_half" then
        return false
    end
    if get_tier_level("Lighting", "lighting") > 1 then return false end
    if get_tier_level("Effects Quality", "effects_quality") > 1 then return false end
    if get_tier_level("Mesh Quality", "mesh_quality") > 1 then return false end
    if get_tier_level("Post Process", "post_process") > 1 then return false end
    if reskate.graphics.read_tier_setting("Depth of Field") ~= "depth_of_field_off" then return false end
    if reskate.graphics.read_tier_setting("Motion Blur") ~= "motion_blur_off" then return false end
    if reskate.graphics.read_tier_setting("GIBS") == "gibs_on" then return false end
    if get_tier_level("GI Grid", "gi_grid") > 1 then return false end
    if get_tier_level("Texture Filtering", "texture_filtering") > 1 then return false end
    if get_tier_level("Texture Quality", "texture_quality") > 1 then return false end
    return true
end

local function try_step_up_graphics()
    -- 1. If an upscaler is active, step up upscaler quality first
    local cur_upscaler = reskate.graphics.read_tier_setting("Frame Synthesis Mode")
    if cur_upscaler == "frame_synthesis_mode_dlss" then
        local dlss_order = {"frame_synthesis_quality_dlss_dlaa", "frame_synthesis_quality_dlss_quality", "frame_synthesis_quality_dlss_balanced", "frame_synthesis_quality_dlss_performance", "frame_synthesis_quality_dlss_ultra_performance"}
        local cur_dlss = reskate.graphics.read_tier_setting("Frame Synthesis Quality DLSS")
        local cur_idx = 2
        for idx, key in ipairs(dlss_order) do if key == cur_dlss then cur_idx = idx; break end end
        if cur_idx > 1 then
            local next_q = dlss_order[cur_idx - 1]
            reskate.graphics.apply_tier_setting("Frame Synthesis Quality DLSS", next_q)
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality DLSS", tier_val = next_q, preset = "Custom"})
            return true, "Increased DLSS Quality to " .. next_q
        end
    elseif cur_upscaler == "frame_synthesis_mode_fsr" then
        local fsr_order = {"frame_synthesis_quality_fsr3_native", "frame_synthesis_quality_fsr3_ultra_quality", "frame_synthesis_quality_fsr3_quality", "frame_synthesis_quality_fsr3_balanced", "frame_synthesis_quality_fsr3_performance"}
        local cur_fsr = reskate.graphics.read_tier_setting("Frame Synthesis Quality FSR")
        local cur_idx = 3
        for idx, key in ipairs(fsr_order) do if key == cur_fsr then cur_idx = idx; break end end
        if cur_idx > 1 then
            local next_q = fsr_order[cur_idx - 1]
            reskate.graphics.apply_tier_setting("Frame Synthesis Quality FSR", next_q)
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality FSR", tier_val = next_q, preset = "Custom"})
            return true, "Increased FSR Quality to " .. next_q
        end
    elseif cur_upscaler == "frame_synthesis_mode_xe_ss" then
        local xess_order = {"frame_synthesis_quality_xe_ss_native", "frame_synthesis_quality_xe_ss_ultra_quality_plus", "frame_synthesis_quality_xe_ss_ultra_quality", "frame_synthesis_quality_xe_ss_quality", "frame_synthesis_quality_xe_ss_balanced", "frame_synthesis_quality_xe_ss_performance", "frame_synthesis_quality_xe_ss_ultra_performance"}
        local cur_xess = reskate.graphics.read_tier_setting("Frame Synthesis Quality XeSS")
        local cur_idx = 4
        for idx, key in ipairs(xess_order) do if key == cur_xess then cur_idx = idx; break end end
        if cur_idx > 1 then
            local next_q = xess_order[cur_idx - 1]
            reskate.graphics.apply_tier_setting("Frame Synthesis Quality XeSS", next_q)
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality XeSS", tier_val = next_q, preset = "Custom"})
            return true, "Increased XeSS Quality to " .. next_q
        end
    end

    -- 2. Dynamic resolution floor scales up or turns off before detail settings
    local cur_scale = reskate.graphics.read_tier_setting("Resolution")
    local scale_order = {"resolution_scale_1", "resolution_scale_0_9_to_1", "resolution_scale_0_8_to_1", "resolution_scale_0_7_to_1", "resolution_scale_0_6_to_1", "resolution_scale_0_5_to_1"}
    local cur_s_idx = 1
    for i, k in ipairs(scale_order) do
        if cur_scale == k then cur_s_idx = i; break end
    end
    if cur_s_idx > 1 then
        local next_s = scale_order[cur_s_idx - 1]
        reskate.graphics.apply_tier_setting("Resolution", next_s)
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "Resolution", tier_val = next_s, preset = "Custom"})
        return true, "Raised Dynamic Resolution floor to " .. next_s
    else
        local dyn_res_on = reskate.graphics.read_tier_setting("Resolution Scale Enable") == "resolution_scaling_on"
        if dyn_res_on then
            reskate.graphics.apply_tier_setting("Resolution Scale Enable", "resolution_scaling_off")
            ensure_custom_preset()
            send_ipc({type = "graphics", tier_key = "Resolution Scale Enable", tier_val = "resolution_scaling_off", preset = "Custom"})
            return true, "Disabled Dynamic Resolution Scaling (native resolution attained)"
        end
    end

    -- 3. Texture Quality & Texture Filtering step up
    local tq_lvl = get_tier_level("Texture Quality", "texture_quality")
    if tq_lvl < 4 then
        set_tier_level("Texture Quality", "texture_quality", tq_lvl + 1)
        ensure_custom_preset()
        return true, "Increased Texture Quality"
    end

    local tf_lvl = get_tier_level("Texture Filtering", "texture_filtering")
    if tf_lvl < 4 then
        set_tier_level("Texture Filtering", "texture_filtering", tf_lvl + 1)
        ensure_custom_preset()
        return true, "Increased Texture Filtering"
    end

    -- 4. Depth of Field steps up
    local cur_dof = reskate.graphics.read_tier_setting("Depth of Field")
    if cur_dof == "depth_of_field_off" then
        reskate.graphics.apply_tier_setting("Depth of Field", "depth_of_field_low")
        ensure_custom_preset()
        send_ipc({type = "graphics", tier_key = "Depth of Field", tier_val = "depth_of_field_low", preset = "Custom"})
        return true, "Restored Depth of Field"
    end

    -- 5. Post-processing steps up
    local pp_lvl = get_tier_level("Post Process", "post_process")
    if pp_lvl < 4 then
        set_tier_level("Post Process", "post_process", pp_lvl + 1)
        ensure_custom_preset()
        return true, "Increased Post-Processing"
    end

    -- 6. Mesh quality steps up
    local mesh_lvl = get_tier_level("Mesh Quality", "mesh_quality")
    if mesh_lvl < 4 then
        set_tier_level("Mesh Quality", "mesh_quality", mesh_lvl + 1)
        ensure_custom_preset()
        return true, "Increased Mesh Quality"
    end

    -- 7. Volumetric lighting and effects quality step up
    local lt_lvl = get_tier_level("Lighting", "lighting")
    local fx_lvl = get_tier_level("Effects Quality", "effects_quality")
    if lt_lvl < 4 or fx_lvl < 4 then
        if lt_lvl < 4 then set_tier_level("Lighting", "lighting", lt_lvl + 1) end
        if fx_lvl < 4 then set_tier_level("Effects Quality", "effects_quality", fx_lvl + 1) end
        ensure_custom_preset()
        return true, "Increased Lighting and Effects Quality"
    end

    -- 8. Shadows and Ambient Occlusion step up
    local sh_lvl = get_tier_level("Shadows", "shadows")
    if sh_lvl < 4 then
        set_tier_level("Shadows", "shadows", sh_lvl + 1)
        local cur_ao = reskate.graphics.read_tier_setting("Ambient Occlusion")
        if cur_ao == "ambient_occlusion_off" then
            reskate.graphics.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_ssao")
            send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_ssao", preset = "Custom"})
        elseif cur_ao == "ambient_occlusion_ssao" then
            reskate.graphics.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_gtao_half")
            send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_gtao_half", preset = "Custom"})
        elseif cur_ao == "ambient_occlusion_gtao_half" then
            reskate.graphics.apply_tier_setting("Ambient Occlusion", "ambient_occlusion_gtao_full")
            send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = "ambient_occlusion_gtao_full", preset = "Custom"})
        end
        ensure_custom_preset()
        return true, "Increased Shadows and Ambient Occlusion"
    end

    -- 9. GI Grid steps up
    local gi_lvl = get_tier_level("GI Grid", "gi_grid")
    if gi_lvl < 4 then
        set_tier_level("GI Grid", "gi_grid", gi_lvl + 1)
        ensure_custom_preset()
        return true, "Increased GI Grid Detail"
    end

    return false, nil
end

local function update_auto_optimizer(now_clock)
    if is_guest then return end

    local is_spawned = is_splitscreen_host_active()
    if not is_spawned then
        opt_phase = "idle"
        opt_phase_start = 0.0
        opt_hud_visible = false
        sustained_headroom_sec = 0.0
        sustained_in_budget_sec = 0.0
        sustained_lag_sec = 0.0
        sustained_floor_sec = 0.0
        sustained_floor_met_sec = 0.0
        step_down_cooldown_until = 0.0
        last_p2_spawned = false
        opt_saved_this_session = false
        opt_floor_reached = false
        opt_floor_notified = false
        opt_floor_live_fps = 0
        last_active_player_count = 1
        guest_perfs = {}
        return
    end

    local cur_active_count = reskate.process.active_player_count and reskate.process.active_player_count() or 2
    local count_changed = (cur_active_count ~= last_active_player_count)
    if not last_p2_spawned or count_changed then
        last_p2_spawned = true
        last_active_player_count = cur_active_count
        if count_changed or session_start_time == 0.0 then
            session_start_time = now_clock
        end
        if count_changed and cur_active_count >= 2 and cur_active_count <= 4 then
            cfg_player_count = cur_active_count
            local cfg = load_monitor_config(cur_active_count)
            apply_monitor_config(cur_active_count, cfg)
        end
        if reskate.graphics.is_optimize_graphics and reskate.graphics.is_optimize_graphics() then
            apply_saved_optimized_config(cur_active_count)
            trigger_optimization_window(false)
        end
        return
    end

    if not (reskate.graphics.is_optimize_graphics and reskate.graphics.is_optimize_graphics()) then
        opt_phase = "idle"
        opt_hud_visible = false
        sustained_headroom_sec = 0.0
        sustained_in_budget_sec = 0.0
        sustained_lag_sec = 0.0
        sustained_floor_sec = 0.0
        sustained_floor_met_sec = 0.0
        opt_floor_reached = false
        opt_floor_notified = false
        opt_floor_live_fps = 0
        return
    end

    if opt_phase == "idle" then
        trigger_optimization_window(false)
        return
    end

    prune_stale_guest_perfs()

    -- Hold off on ALL graphics optimization phases while any player is still switching maps.
    -- Prevents dialing / TierManager rebuilds from firing mid-load (which can blank P1's screen
    -- during fade-in and skew frame-time readings before P2-P4 finish loading).
    local ms = reskate.process.get_map_switch_status and reskate.process.get_map_switch_status() or nil
    if ms and ms.active then
        if opt_phase ~= "waiting_for_peers" then
            opt_phase = "waiting_for_peers"
            opt_hud_visible = true
            broadcast_opt_state(true, "waiting_for_peers")
            log_verbose("[Auto-Optimizer] Map switch in progress; holding graphics optimization until all players load.")
        end
        opt_phase_start = now_clock
        return
    end

    if opt_phase == "waiting_for_peers" then
        if (now_clock - last_eval_time) < 0.5 then return end
        last_eval_time = now_clock
        if all_spawned_guests_ready(now_clock) or (now_clock - opt_phase_start) >= OPT_WAIT_TIMEOUT_SEC then
            opt_phase = "stabilizing"
            opt_phase_start = now_clock
            opt_stabilize_duration = get_stabilize_sec(cur_active_count, false)
            opt_hud_visible = true
            broadcast_opt_state(true, "stabilizing")
            log_verbose(string.format("[Auto-Optimizer] Peers loaded (or wait timeout); stabilizing %.0fs before dial-in.", opt_stabilize_duration))
        end
        return
    end

    if opt_phase == "stabilizing" then
        if (now_clock - opt_phase_start) < opt_stabilize_duration then
            return
        end
        opt_phase = "dialing"
        opt_phase_start = now_clock
        sustained_headroom_sec = 0.0
        sustained_in_budget_sec = 0.0
        sustained_lag_sec = 0.0
        sustained_floor_sec = 0.0
        sustained_floor_met_sec = 0.0
        broadcast_opt_state(true, "dialing")
        log_verbose("[Auto-Optimizer] Stabilization complete; dialing graphics for " .. tostring(cur_active_count) .. "P.")
    end

    if (now_clock - last_eval_time) < 1.0 then return end
    last_eval_time = now_clock

    local target_fps_str = reskate.graphics.get_target_framerate and reskate.graphics.get_target_framerate() or "60 FPS"
    local target_fps = parse_target_fps_number(target_fps_str)
    local budget_ms = 1000.0 / target_fps

    local host_avg, host_low = get_local_present_perf()
    local host_wavg, host_wlow = get_local_work_perf(host_avg, host_low)
    local effective_avg = host_avg
    local effective_low = host_low
    local effective_work_avg = host_wavg
    local effective_work_low = host_wlow

    for slot = 1, 3 do
        local gp = guest_perfs[slot]
        if gp and (now_clock - gp.last_seen) < 3.5 then
            effective_avg = math.max(effective_avg, gp.avg_ft)
            effective_low = math.max(effective_low, gp.low_ft)
            effective_work_avg = math.max(effective_work_avg, gp.work_avg)
            effective_work_low = math.max(effective_work_low, gp.work_low)
        end
    end

    local is_over_budget = (effective_avg > (budget_ms / 0.95)) or (effective_low > (budget_ms * 1.45))
    local work_over_budget = (effective_work_avg > (budget_ms / 0.95))
    local has_headroom = (effective_work_avg < (budget_ms * 0.78)) and
                         (effective_avg <= (budget_ms * 1.02)) and
                         (effective_low <= (budget_ms * 1.25))

    local function enter_floor_limited()
        save_optimized_graphics_config(cur_active_count)
        opt_saved_this_session = true
        opt_floor_reached = true
        opt_floor_live_fps = math.floor(1000.0 / math.max(1.0, effective_avg) + 0.5)
        opt_phase = "floor_limited"
        opt_hud_visible = false
        sustained_lag_sec = 0.0
        sustained_headroom_sec = 0.0
        sustained_in_budget_sec = 0.0
        sustained_floor_sec = 0.0
        sustained_floor_met_sec = 0.0
        broadcast_opt_state(false, "floor_limited")
        local user_wants_fps = reskate.storage.get("show_fps") == true
        if not user_wants_fps and reskate.graphics.is_show_fps and reskate.graphics.is_show_fps() then
            reskate.graphics.set_show_fps(false)
            send_ipc({type = "graphics", show_fps = false})
        end
        if not opt_floor_notified then
            opt_floor_notified = true
            reskate.ui.toast(
                string.format("Cannot reach %d FPS with %d players at minimum graphics (~%d FPS). Try lowering Target Minimum Frame Rate in Splitscreen > Graphics.",
                    target_fps, cur_active_count, opt_floor_live_fps),
                "warn")
        end
        reskate.log(string.format("[Auto-Optimizer] Minimum graphics floor reached for %dP (~%d FPS < %d FPS target). Entered floor_limited watch.",
            cur_active_count, opt_floor_live_fps, target_fps))
    end

    if opt_phase == "floor_limited" then
        if has_headroom then
            sustained_floor_met_sec = 0.0
            sustained_headroom_sec = sustained_headroom_sec + 1.0
            if sustained_headroom_sec >= OPT_FLOOR_RECOVER_SEC then
                opt_floor_reached = false
                opt_floor_notified = false
                opt_floor_live_fps = 0
                sustained_headroom_sec = 0.0
                sustained_floor_sec = 0.0
                opt_phase = "dialing"
                opt_phase_start = now_clock
                opt_hud_visible = true
                broadcast_opt_state(true, "dialing")
                log_verbose("[Auto-Optimizer] Sustained headroom returned from floor_limited; resuming dialing.")
            end
        elseif not is_over_budget then
            sustained_headroom_sec = 0.0
            sustained_floor_met_sec = sustained_floor_met_sec + 1.0
            if sustained_floor_met_sec >= OPT_FLOOR_RECOVER_SEC then
                opt_floor_reached = false
                opt_floor_notified = false
                opt_floor_live_fps = 0
                sustained_floor_met_sec = 0.0
                sustained_lag_sec = 0.0
                opt_phase = "watching"
                opt_hud_visible = false
                broadcast_opt_state(false, "watching")
                log_verbose("[Auto-Optimizer] Target FPS stabilized at minimum graphics; cleared floor_limited into watching.")
            end
        else
            sustained_headroom_sec = 0.0
            sustained_floor_met_sec = 0.0
        end
        return
    end

    if opt_phase == "watching" then
        if is_over_budget then
            sustained_lag_sec = sustained_lag_sec + 1.0
            if sustained_lag_sec >= OPT_WATCH_LAG_SEC then
                opt_phase = "dialing"
                opt_phase_start = now_clock
                opt_hud_visible = not is_at_graphics_floor()
                sustained_lag_sec = 0.0
                sustained_in_budget_sec = 0.0
                sustained_headroom_sec = 0.0
                sustained_floor_sec = 0.0
                opt_saved_this_session = false
                broadcast_opt_state(opt_hud_visible, "dialing")
                log_verbose("[Auto-Optimizer] Sustained lag detected in watch mode; re-entering dialing.")
            end
        else
            sustained_lag_sec = 0.0
        end
        return
    end

    -- Phase: "dialing"
    if is_over_budget then
        sustained_headroom_sec = 0.0
        if is_at_graphics_floor() then
            if work_over_budget then
                sustained_floor_sec = sustained_floor_sec + 1.0
                if sustained_floor_sec >= OPT_FLOOR_CONFIRM_SEC then
                    enter_floor_limited()
                end
            else
                sustained_floor_sec = math.max(0.0, sustained_floor_sec - 1.0)
            end
            return
        end
        sustained_floor_sec = 0.0
        if (now_clock - last_step_time) < 2.0 then
            return
        end
        local stepped, desc = try_step_down_graphics()
        if stepped then
            last_step_time = now_clock
            step_down_cooldown_until = now_clock + 15.0
            sustained_in_budget_sec = 0.0
            sustained_floor_sec = 0.0
            opt_floor_reached = false
            opt_saved_this_session = false
            log_verbose("[Auto-Optimizer] Step Down: " .. desc)
            return
        else
            if work_over_budget then
                sustained_floor_sec = sustained_floor_sec + 1.0
                if sustained_floor_sec >= OPT_FLOOR_CONFIRM_SEC then
                    enter_floor_limited()
                end
            else
                sustained_floor_sec = math.max(0.0, sustained_floor_sec - 1.0)
            end
            return
        end
    elseif has_headroom then
        sustained_floor_sec = 0.0
        sustained_headroom_sec = sustained_headroom_sec + 1.0
        if sustained_headroom_sec >= 3.5 and now_clock >= step_down_cooldown_until and (now_clock - last_step_time) >= 3.0 then
            sustained_headroom_sec = 0.0
            local stepped, desc = try_step_up_graphics()
            if stepped then
                last_step_time = now_clock
                sustained_in_budget_sec = 0.0
                opt_saved_this_session = false
                log_verbose("[Auto-Optimizer] Step Up: " .. desc)
                return
            else
                sustained_in_budget_sec = sustained_in_budget_sec + 1.0
            end
        else
            sustained_in_budget_sec = sustained_in_budget_sec + 1.0
        end
    else
        sustained_floor_sec = 0.0
        sustained_headroom_sec = 0.0
        sustained_in_budget_sec = sustained_in_budget_sec + 1.0
    end

    if sustained_in_budget_sec >= OPT_CONVERGE_SEC then
        save_optimized_graphics_config(cur_active_count)
        opt_saved_this_session = true
        opt_phase = "watching"
        opt_hud_visible = false
        sustained_lag_sec = 0.0
        broadcast_opt_state(false, "watching")
        local user_wants_fps = reskate.storage.get("show_fps") == true
        if not user_wants_fps and reskate.graphics.is_show_fps and reskate.graphics.is_show_fps() then
            reskate.graphics.set_show_fps(false)
            send_ipc({type = "graphics", show_fps = false})
            log_verbose("[Auto-Optimizer] Converged for " .. tostring(cur_active_count) .. "P. Smart auto-hid FPS counter (user setting: OFF).")
        else
            log_verbose("[Auto-Optimizer] Converged for " .. tostring(cur_active_count) .. "P. Entered watch mode.")
        end
    end
end

local function find_choice_index(choices, val)
    for i, choice in ipairs(choices) do
        if choice == val then return i end
    end
    return 1
end

-- ============================================================================
-- Native Menu & Overlay Tabs: SPLITSCREEN (Decision 92, Slice 8.3)
-- ============================================================================

local function build_splitscreen_menu(ui)
    if ui.columns then
        ui:columns(1)
    end
    local ok, page_err = pcall(function()
    if is_guest then
        ui:card("Splitscreen Multiplayer", string.format("Player %d (Guest View)", my_player_index))

        ui:card("Guest Actions")
        if ui:button("btn_tp", "Teleport to Player 1") then
            if reskate.process.teleport_guest_to_p1 then
                reskate.process.teleport_guest_to_p1(my_guest_slot)
            else
                reskate.process.teleport_p2_to_p1()
            end
            reskate.ui.toast("Teleported to Player 1", "info")
        end
        if ui:button("btn_dropout", "Drop Out") then
            send_ipc({type = "dropout", slot = my_guest_slot})
            reskate.process.dropout()
        end

        ui:card("Guest Settings")
        local cur_rumble = reskate.storage.get("guest_rumble") ~= false
        local new_rumble = ui:toggle("guest_rumble", "Controller Vibration", cur_rumble)
        if new_rumble ~= cur_rumble then
            reskate.storage.set("guest_rumble", new_rumble)
            if reskate.input.set_guest_rumble then
                reskate.input.set_guest_rumble(new_rumble)
            end
        end

        local show_badge = cached_show_badge
        local new_badge = ui:toggle("show_badge", "Show Viewport Badge", show_badge)
        if new_badge ~= show_badge then
            cached_show_badge = new_badge
            reskate.storage.set("show_badge", new_badge)
        end
        ui:note("Display layout, audio mode, and graphics presets are governed strictly by Player 1.")
        return
    end

    -- Host Menu with 5 Categorized Tabs (Decision 80)
    current_tab = ui:tabs("ss_main_tabs", {"Players", "Displays", "Audio", "Graphics", "Gameplay"}, current_tab)

    -- ------------------------------------------------------------------------
    -- TAB 1: Players (4 Distinct Player Cards - Slice 6.4, Decisions 4, 47, 74)
    -- ------------------------------------------------------------------------
    if current_tab == 1 then
        ui:card("Player Session Management", "Dynamic 1 to 4 Players Co-Op & Versus")

        local active_count = reskate.process.active_player_count and reskate.process.active_player_count() or (reskate.process.is_p2_spawned() and 2 or 1)
        ui:info("Active Players", string.format("%d of 4 Players Active", active_count))
        ui:info("Session Mode", is_guest and string.format("Guest View (Player %d)", my_player_index) or "Host Authority (127.0.0.1:25200)")

        local is_enabled = reskate.process.is_enabled()
        local new_enabled = ui:toggle("ss_toggle", "Enable Splitscreen", is_enabled, "Turn splitscreen multi-instance system on or off")
        if new_enabled ~= is_enabled then
            reskate.process.enable(new_enabled)
            reskate.ui.toast(new_enabled and "Splitscreen enabled" or "Splitscreen disabled", "info")
        end

        ui:note("Dynamic Join: Any unassigned connected controller can press START in freeskate to arm and join!")

        local pad_choices_dyn = get_pad_choices()

        local function pre_apply_monitor_config_for_spawn()
            local cur_cnt = reskate.process.active_player_count and reskate.process.active_player_count() or 1
            local planned_cnt = math.min(4, math.max(2, cur_cnt + 1))
            cfg_player_count = planned_cnt
            local planned_cfg = load_monitor_config(planned_cnt)
            apply_monitor_config(planned_cnt, planned_cfg)
        end

        -- Player 1 Card (Host)
        local p1_pad = reskate.input.get_player_pad(0)
        local p1_conn = (p1_pad < 4) and reskate.input.is_pad_connected(p1_pad) or false
        local p1_status = (p1_pad < 4 and p1_conn) and "[O] Connected" or "[X] Disconnected"
        local p1_pad_text = (p1_pad < 4) and string.format("Pad %d", p1_pad) or "Unassigned"
        ui:card("Player 1 (Host)", "Primary Instance / Session Host")
        ui:info("P1 Status", "Active (Host)")
        ui:info("P1 Controller", string.format("%s (%s)", p1_status, p1_pad_text))
        local p1_drop_idx = (p1_pad < 4) and (p1_pad + 1) or 1
        local new_p1_pad = ui:dropdown("p1_pad_drop", "P1 Assigned Controller", pad_choices_dyn, p1_drop_idx)
        if (new_p1_pad - 1) ~= p1_pad then
            local chosen = new_p1_pad - 1
            local in_use, other_p = is_pad_in_use(0, chosen)
            reskate.input.set_player_pad(0, chosen)
            if in_use then
                reskate.ui.toast(string.format("Swapped: Player 1 -> Pad %d, Player %d -> %s", chosen, other_p, p1_pad < 4 and ("Pad " .. p1_pad) or "Unassigned"), "warn")
            else
                reskate.ui.toast(string.format("Player 1 assigned to Pad %d", chosen), "info")
            end
        end

        -- Player 2 Card
        local p2_spawned = reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(1) or reskate.process.is_p2_spawned()
        local p2_pad = reskate.input.get_player_pad(1)
        local p2_conn = (p2_pad < 4) and reskate.input.is_pad_connected(p2_pad) or false
        local p2_status = (p2_pad < 4 and p2_conn) and "[O] Connected" or "[X] Disconnected"
        local p2_pad_text = (p2_pad < 4) and string.format("Pad %d", p2_pad) or "Unassigned"
        ui:card("Player 2", p2_spawned and "Active Guest (Slot 1)" or "Inactive")
        ui:info("P2 Status", p2_spawned and "Active" or "Not in Session")
        ui:info("P2 Controller", string.format("%s (%s)", p2_status, p2_pad_text))
        local p2_drop_idx = (p2_pad < 4) and (p2_pad + 1) or 2
        local new_p2_pad = ui:dropdown("p2_pad_drop", "P2 Assigned Controller", pad_choices_dyn, p2_drop_idx)
        if (new_p2_pad - 1) ~= p2_pad then
            local chosen = new_p2_pad - 1
            local in_use, other_p = is_pad_in_use(1, chosen)
            reskate.input.set_player_pad(1, chosen)
            send_ipc({type = "pad_remap", slot = 1, pad = chosen})
            if in_use then
                reskate.ui.toast(string.format("Swapped: Player 2 -> Pad %d, Player %d -> %s", chosen, other_p, p2_pad < 4 and ("Pad " .. p2_pad) or "Unassigned"), "warn")
            else
                reskate.ui.toast(string.format("Player 2 assigned to Pad %d", chosen), "info")
            end
        end
        if ui:button("btn_spawn_p2", p2_spawned and "Despawn Player 2" or "Spawn Player 2") then
            if p2_spawned then
                trigger_optimization_window()
                if reskate.process.despawn_guest then reskate.process.despawn_guest(1) else reskate.process.despawn_p2() end
                reskate.ui.toast("Player 2 despawned", "info")
            else
                pre_apply_monitor_config_for_spawn()
                if reskate.process.spawn_guest then reskate.process.spawn_guest(1, reskate.input.get_pad(1)) else reskate.process.spawn_p2() end
                local spawned = reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(1) or reskate.process.is_p2_spawned()
                if spawned then
                    trigger_optimization_window()
                    reskate.ui.toast("Player 2 spawned!", "info")
                end
            end
        end
        if p2_spawned and ui:button("btn_tp_p2", "Teleport Player 2 to P1") then
            if reskate.process.teleport_guest_to_p1 then reskate.process.teleport_guest_to_p1(1) else reskate.process.teleport_p2_to_p1() end
            reskate.ui.toast("Player 2 teleported to Player 1", "info")
        end

        -- Player 3 Card
        local p3_spawned = reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(2) or false
        local p3_pad = reskate.input.get_player_pad(2)
        local p3_conn = (p3_pad < 4) and reskate.input.is_pad_connected(p3_pad) or false
        local p3_status = (p3_pad < 4 and p3_conn) and "[O] Connected" or "[X] Disconnected"
        local p3_pad_text = (p3_pad < 4) and string.format("Pad %d", p3_pad) or "Unassigned"
        ui:card("Player 3", p3_spawned and "Active Guest (Slot 2)" or "Inactive")
        ui:info("P3 Status", p3_spawned and "Active" or "Not in Session")
        ui:info("P3 Controller", string.format("%s (%s)", p3_status, p3_pad_text))
        local p3_drop_idx = (p3_pad < 4) and (p3_pad + 1) or 3
        local new_p3_pad = ui:dropdown("p3_pad_drop", "P3 Assigned Controller", pad_choices_dyn, p3_drop_idx)
        if (new_p3_pad - 1) ~= p3_pad then
            local chosen = new_p3_pad - 1
            local in_use, other_p = is_pad_in_use(2, chosen)
            reskate.input.set_player_pad(2, chosen)
            send_ipc({type = "pad_remap", slot = 2, pad = chosen})
            if in_use then
                reskate.ui.toast(string.format("Swapped: Player 3 -> Pad %d, Player %d -> %s", chosen, other_p, p3_pad < 4 and ("Pad " .. p3_pad) or "Unassigned"), "warn")
            else
                reskate.ui.toast(string.format("Player 3 assigned to Pad %d", chosen), "info")
            end
        end
        if ui:button("btn_spawn_p3", p3_spawned and "Despawn Player 3" or "Spawn Player 3") then
            if p3_spawned then
                trigger_optimization_window()
                reskate.process.despawn_guest(2)
                reskate.ui.toast("Player 3 despawned", "info")
            else
                pre_apply_monitor_config_for_spawn()
                reskate.process.spawn_guest(2, reskate.input.get_pad(2))
                if reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(2) then
                    trigger_optimization_window()
                    reskate.ui.toast("Player 3 spawned!", "info")
                end
            end
        end
        if p3_spawned and ui:button("btn_tp_p3", "Teleport Player 3 to P1") then
            reskate.process.teleport_guest_to_p1(2)
            reskate.ui.toast("Player 3 teleported to Player 1", "info")
        end

        -- Player 4 Card
        local p4_spawned = reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(3) or false
        local p4_pad = reskate.input.get_player_pad(3)
        local p4_conn = (p4_pad < 4) and reskate.input.is_pad_connected(p4_pad) or false
        local p4_status = (p4_pad < 4 and p4_conn) and "[O] Connected" or "[X] Disconnected"
        local p4_pad_text = (p4_pad < 4) and string.format("Pad %d", p4_pad) or "Unassigned"
        ui:card("Player 4", p4_spawned and "Active Guest (Slot 3)" or "Inactive")
        ui:info("P4 Status", p4_spawned and "Active" or "Not in Session")
        ui:info("P4 Controller", string.format("%s (%s)", p4_status, p4_pad_text))
        local p4_drop_idx = (p4_pad < 4) and (p4_pad + 1) or 4
        local new_p4_pad = ui:dropdown("p4_pad_drop", "P4 Assigned Controller", pad_choices_dyn, p4_drop_idx)
        if (new_p4_pad - 1) ~= p4_pad then
            local chosen = new_p4_pad - 1
            local in_use, other_p = is_pad_in_use(3, chosen)
            reskate.input.set_player_pad(3, chosen)
            send_ipc({type = "pad_remap", slot = 3, pad = chosen})
            if in_use then
                reskate.ui.toast(string.format("Swapped: Player 4 -> Pad %d, Player %d -> %s", chosen, other_p, p4_pad < 4 and ("Pad " .. p4_pad) or "Unassigned"), "warn")
            else
                reskate.ui.toast(string.format("Player 4 assigned to Pad %d", chosen), "info")
            end
        end
        if ui:button("btn_spawn_p4", p4_spawned and "Despawn Player 4" or "Spawn Player 4") then
            if p4_spawned then
                trigger_optimization_window()
                reskate.process.despawn_guest(3)
                reskate.ui.toast("Player 4 despawned", "info")
            else
                pre_apply_monitor_config_for_spawn()
                reskate.process.spawn_guest(3, reskate.input.get_pad(3))
                if reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(3) then
                    trigger_optimization_window()
                    reskate.ui.toast("Player 4 spawned!", "info")
                end
            end
        end
        if p4_spawned and ui:button("btn_tp_p4", "Teleport Player 4 to P1") then
            reskate.process.teleport_guest_to_p1(3)
            reskate.ui.toast("Player 4 teleported to Player 1", "info")
        end

        -- Global Session Actions
        if active_count > 1 then
            ui:separator()
            ui:card("Session Actions", "Multiplayer co-op management")
            if ui:button("btn_teleport_all", "Teleport All Guests to P1") then
                for slot = 1, 3 do
                    if reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(slot) then
                        reskate.process.teleport_guest_to_p1(slot)
                    end
                end
                reskate.ui.toast("All active guests teleported to Player 1", "info")
            end

            if ui:button("btn_despawn_all", "Despawn All Guests") then
                trigger_optimization_window()
                if reskate.process.despawn_all_guests then
                    reskate.process.despawn_all_guests()
                else
                    reskate.process.despawn_p2()
                end
                reskate.ui.toast("All guests despawned", "info")
            end
        end

    -- ------------------------------------------------------------------------
    -- TAB 2: Displays (Unified Monitor Management UI - Decisions 64, 76)
    -- ------------------------------------------------------------------------
    elseif current_tab == 2 then
        -- Subsection 1: Configuration Manager
        ui:card("Configuration Manager", "Layout profiles & display assignments")
        local cfg_choices = {"2 Players", "3 Players", "4 Players"}
        local cur_choice_idx = math.max(1, math.min(3, cfg_player_count - 1))
        local new_choice_idx = ui:dropdown("ss_edit_layout_for", "Edit Display Layout For", cfg_choices, cur_choice_idx, "Select player count configuration to view and modify")
        if new_choice_idx ~= cur_choice_idx then
            cfg_player_count = new_choice_idx + 1
        end


        ui:separator()

        local cfg = load_monitor_config(cfg_player_count)
        local monitors = reskate.window.get_monitors_info()
        if #monitors == 0 then
            monitors = {{index = 0, name = "Primary Display", width = 1920, height = 1080, is_primary = true}}
        end

        -- Subsection 2: Player Assignment
        ui:card("Player Assignment", string.format("Assign players to displays (%d-Player Layout)", cfg_player_count))
        if ui:button("btn_identify_mon", "Identify Displays") then
            reskate.window.identify_monitors()
        end

        local p_labels = {"Player 1 (Host / Cyan)", "Player 2 (Guest 1 / Orange)", "Player 3 (Guest 2 / Lime)", "Player 4 (Guest 3 / Magenta)"}
        local disp_names = {}
        for _, m in ipairs(monitors) do
            table.insert(disp_names, string.format("Display %d", m.index + 1))
        end

        local active_count = reskate.process.active_player_count and reskate.process.active_player_count() or 2
        if active_count < 2 then active_count = 2 end

        for p = 1, cfg_player_count do
            local cur_m = cfg.assignments[p] or 0
            if cur_m >= #monitors then cur_m = #monitors - 1 end
            ui:info(p_labels[p] or string.format("Player %d", p), string.format("Assigned to Display %d", cur_m + 1))
            local clicked_disp = ui:buttons(string.format("p%d_disp_btns", p), disp_names, cur_m + 1)
            if clicked_disp and clicked_disp >= 1 and clicked_disp <= #monitors and (clicked_disp - 1) ~= cur_m then
                cfg.assignments[p] = clicked_disp - 1
                cfg.is_customized = true
                save_monitor_config(cfg_player_count, cfg)
                if cfg_player_count == active_count then
                    apply_monitor_config(cfg_player_count, cfg)
                end
                reskate.ui.toast(string.format("Player %d assigned to Display %d", p, clicked_disp), "info")
            end
        end

        ui:separator()

        -- Subsection 3: Monitor Configuration
        ui:card("Monitor Configuration", "Per-display HDR settings & 2-player split orientation")
        for _, m in ipairs(monitors) do
            local assigned_players = {}
            for p = 1, cfg_player_count do
                if (cfg.assignments[p] or 0) == m.index then
                    table.insert(assigned_players, p)
                end
            end

            local assigned_str = "None (Unoccupied)"
            if #assigned_players > 0 then
                local parts = {}
                for _, p_num in ipairs(assigned_players) do
                    table.insert(parts, string.format("Player %d", p_num))
                end
                assigned_str = table.concat(parts, ", ")
            end

            ui:card(string.format("Display %d: %s", m.index + 1, m.name or "Display"), string.format("%dx%d%s", m.width, m.height, m.is_primary and " [Primary Display]" or ""))
            ui:info("Assigned Players", assigned_str)

            -- Per-Monitor HDR Toggle
            local win_hdr = reskate.graphics.is_monitor_windows_hdr_enabled(m.index)
            local mon_hdr = reskate.graphics.is_monitor_hdr_enabled(m.index)
            local toggle_label = string.format("Display %d HDR (%s)", m.index + 1, win_hdr and "Supported" or "Disabled in Windows")
            local toggle_tip = win_hdr and "Enable High Dynamic Range (HDR10) rendering for this display" or "Windows HDR is disabled in Windows Settings for this display"
            local new_hdr = ui:toggle("mon_" .. m.index .. "_hdr", toggle_label, mon_hdr, toggle_tip)
            if new_hdr ~= mon_hdr then
                if not win_hdr and new_hdr then
                    reskate.ui.toast(string.format("Windows HDR is disabled for %s! Turn on HDR in Windows Settings first.", m.name or "this display"), "warn")
                else
                    reskate.graphics.set_monitor_hdr_enabled(m.index, new_hdr)
                    reskate.ui.toast(string.format("Display %d HDR %s", m.index + 1, new_hdr and "enabled" or "disabled"), "info")
                end
            end
            if not win_hdr then
                ui:note(string.format("Notice: Windows HDR is turned off in Windows Settings for %s.", m.name or "this display"))
            end

            -- Button to toggle between vertical and horizontal split (ONLY shown if exactly 2 players assigned to it)
            if #assigned_players == 2 then
                local cur_lay = cfg.monitor_layouts[tostring(m.index)] or cfg.monitor_layouts[m.index] or "horizontal"
                local is_vert = (cur_lay == "vertical")
                local split_label = is_vert and "Split: Vertical (Left / Right) - Click for Horizontal" or "Split: Horizontal (Top / Bottom) - Click for Vertical"
                if ui:button("btn_mon_split_" .. m.index, split_label) then
                    local next_lay = is_vert and "horizontal" or "vertical"
                    cfg.monitor_layouts[tostring(m.index)] = next_lay
                    save_monitor_config(cfg_player_count, cfg)
                    if cfg_player_count == active_count then
                        apply_monitor_config(cfg_player_count, cfg)
                    end
                    reskate.ui.toast(string.format("Display %d split set to %s", m.index + 1, (next_lay == "vertical") and "Vertical" or "Horizontal"), "info")
                end
            elseif #assigned_players == 1 then
                ui:note("Display Layout: Fullscreen (1 player assigned)")
            elseif #assigned_players == 3 then
                ui:note("Display Layout: Top Host T-Split (3 players assigned)")
            elseif #assigned_players >= 4 then
                ui:note("Display Layout: 2x2 Quadrant Grid (4 players assigned)")
            end
            ui:separator()
        end

    -- ------------------------------------------------------------------------
    -- TAB 3: Audio (Routing, Stereo Mix, Earbud / Speaker Spatial Split)
    -- ------------------------------------------------------------------------
    elseif current_tab == 3 then
        ui:card("Audio Configuration", "Per-Instance Routing & Spatial Separation")
        local audio_choices = get_audio_choices()
        local current_audio_idx = get_audio_index()
        local new_audio_idx = ui:dropdown("ss_audio_mode", "Audio Mode", audio_choices, current_audio_idx, "Simultaneous stereo mix, L/R split, or mute guests")
        if new_audio_idx ~= current_audio_idx then
            set_audio_by_index(new_audio_idx)
        end

        if current_audio_idx == 2 and reskate.audio.is_inverted and reskate.audio.set_inverted then
            local is_inverted = reskate.audio.is_inverted()
            local new_inverted = ui:toggle("ss_audio_invert", "Invert Left / Right Channels", is_inverted, "Swap left and right channels between players")
            if new_inverted ~= is_inverted then
                reskate.audio.set_inverted(new_inverted)
                local cur_mode = reskate.audio.get_mode()
                send_ipc({type = "audio", mode = cur_mode, inverted = new_inverted})
                reskate.ui.toast(new_inverted and "Audio inverted (P1 Right, P2 Left)" or "Audio normal (P1 Left, P2 Right)", "info")
            end
        end

        ui:separator()
        ui:card("Audio Architecture Notes")
        ui:info("Combined Audio", "Full stereo mix across speakers; guest music is muted so host acts as sole DJ.")
        ui:info("Separated Audio (2P)", "Pans P1 Left and P2 Right. Music is disabled in Split Audio mode.")
        ui:info("Separated Audio (3P)", "P1 (top) full stereo, P2 Left, P3 Right. Music is disabled in Split Audio mode.")
        ui:info("Separated Audio (4P)", "Left-side players (P1, P3) pan Left; right-side players (P2, P4) pan Right. Music disabled.")
        ui:note("Notice: Music is disabled in Split Audio mode. In Combined Audio, guests listen to P1's music.")

    -- ------------------------------------------------------------------------
    -- TAB 4: Dedicated Splitscreen Graphics Page (splitscreen.T)
    -- ------------------------------------------------------------------------
    elseif current_tab == 4 then
        local is_spawned = is_splitscreen_host_active()
        ui:card("Splitscreen Graphics", "Independent Graphics Profile (splitscreen.T)")
        ui:info("Profile Status", is_spawned and "Active (Couch Co-Op Mode)" or "Configuring (Applied during Splitscreen)")
        ui:note("Settings configured here are saved independently to splitscreen.T and will not alter your singleplayer graphics preferences.")

        ui:separator()

        -- Preset, Frame Rate & Performance (Slice 1.13, Slice 1.16)
        ui:card("Performance & Presets")
        local is_opt = reskate.graphics.is_optimize_graphics and reskate.graphics.is_optimize_graphics() or false

        if not is_opt then
            local cur_preset = reskate.graphics.get_graphics_preset()
            local cur_preset_idx = find_choice_index(preset_names, cur_preset)
            local new_preset_idx = ui:dropdown("ss_gfx_preset", "Graphics Preset", preset_names, cur_preset_idx, "Overall visual fidelity target")
            if new_preset_idx ~= cur_preset_idx then
                local chosen_preset = preset_names[new_preset_idx]
                reskate.graphics.set_graphics_preset(chosen_preset)
                if chosen_preset ~= "Custom" and preset_tier_keys[chosen_preset] then
                    reskate.graphics.apply_tier_setting("Global Graphics Quality", preset_tier_keys[chosen_preset])
                    reskate.graphics.request_tier_rebuild()
                end
                reskate.ui.toast(string.format("Preset set to %s", chosen_preset), "info")
                send_ipc({
                    type = "graphics",
                    preset = chosen_preset,
                    fps = reskate.graphics.get_target_framerate and reskate.graphics.get_target_framerate() or "60 FPS",
                    show_fps = reskate.graphics.is_show_fps()
                })
            end
        end

        -- Target Minimum Framerate Stepper (30..240 FPS in 5 FPS steps)
        local cur_tf = reskate.graphics.get_target_framerate and reskate.graphics.get_target_framerate() or "60 FPS"
        local committed_fps = parse_target_fps_number(cur_tf)
        local shown_fps = pending_target_fps or committed_fps
        ui:info("Target Minimum Frame Rate", string.format("%d FPS+", shown_fps))
        local fps_btn = ui:buttons("ss_target_fps_btns", {"-", string.format("%d FPS", shown_fps), "+"}, 2)
        if fps_btn == 1 then
            local next_fps = math.max(30, math.floor((shown_fps - 1) / 5) * 5)
            if next_fps ~= shown_fps then
                pending_target_fps = next_fps
                pending_target_fps_at = os.clock()
                reskate.storage.set("target_fps", next_fps)
            end
        elseif fps_btn == 3 then
            local next_fps = math.min(240, math.floor(shown_fps / 5) * 5 + 5)
            if next_fps ~= shown_fps then
                pending_target_fps = next_fps
                pending_target_fps_at = os.clock()
                reskate.storage.set("target_fps", next_fps)
            end
        end
        ui:note("Minimum target FPS (30-240, +/- 5 FPS). All instances stay equalized at or above this target when headroom allows.")

        -- Dynamic Auto-Optimization Toggle (Slice 1.16, Decision 66)
        local new_opt = ui:toggle("ss_auto_opt", "Automatically Optimize Graphics", is_opt, "Continuously tune graphics quality to hit target frame rate+ cleanly")
        if new_opt ~= is_opt then
            reskate.graphics.set_optimize_graphics(new_opt)
            if new_opt then
                trigger_optimization_window(true)
                last_step_time = 0.0
            end
            reskate.ui.toast(new_opt and "Auto-optimizer enabled" or "Auto-optimizer disabled", "info")
        end

        -- Upscaling Method (Reconstruction technology - always accessible)
        local cur_upscaler = reskate.graphics.read_tier_setting("Frame Synthesis Mode")
        local cur_upscaler_name = "Off"
        for name, key in pairs(upscaler_tier_keys) do
            if key == cur_upscaler then cur_upscaler_name = name; break end
        end
        local cur_up_idx = find_choice_index(upscaler_names, cur_upscaler_name)
        local new_up_idx = ui:dropdown("ss_upscaler", "Upscaling Method", upscaler_names, cur_up_idx, "Reconstruction and upscaling technology")
        if new_up_idx ~= cur_up_idx then
            local chosen_up = upscaler_names[new_up_idx]
            reskate.graphics.apply_tier_setting("Frame Synthesis Mode", upscaler_tier_keys[chosen_up])
            reskate.graphics.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "Frame Synthesis Mode", tier_val = upscaler_tier_keys[chosen_up], preset = reskate.graphics.get_graphics_preset()})
            cur_upscaler_name = chosen_up
        end

        -- VSync (Always accessible)
        local cur_vsync = reskate.graphics.read_tier_setting("VSync")
        local cur_vsync_name = "Off"
        for name, key in pairs(vsync_tier_keys) do
            if key == cur_vsync then cur_vsync_name = name; break end
        end
        local cur_vsync_idx = find_choice_index(vsync_names, cur_vsync_name)
        local new_vsync_idx = ui:dropdown("ss_vsync", "Vertical Sync (VSync)", vsync_names, cur_vsync_idx, "Prevent screen tearing by synchronizing with monitor refresh rate")
        if new_vsync_idx ~= cur_vsync_idx then
            local chosen_vsync = vsync_names[new_vsync_idx]
            reskate.graphics.apply_tier_setting("VSync", vsync_tier_keys[chosen_vsync])
            reskate.graphics.request_tier_rebuild()
            send_ipc({type = "graphics", tier_key = "VSync", tier_val = vsync_tier_keys[chosen_vsync], preset = reskate.graphics.get_graphics_preset()})
        end

        -- FPS Counter (Always accessible)
        local cur_show_fps = reskate.graphics.is_show_fps()
        local new_show_fps = ui:toggle("ss_show_fps", "Show FPS Counter", cur_show_fps, "Display real-time performance overlay")
        if new_show_fps ~= cur_show_fps then
            reskate.graphics.set_show_fps(new_show_fps)
            reskate.storage.set("show_fps", new_show_fps)
            send_ipc({
                type = "graphics",
                preset = reskate.graphics.get_graphics_preset(),
                fps = reskate.graphics.get_target_framerate and reskate.graphics.get_target_framerate() or "60 FPS",
                show_fps = new_show_fps
            })
        end

        if is_opt then
            local avg_ft, low_ft = get_local_present_perf()
            local cur_live_fps = avg_ft > 0 and (1000.0 / avg_ft) or 60.0
            local cur_live_low = low_ft > 0 and (1000.0 / low_ft) or 60.0
            local opt_status = "Idle"
            local cur_active_n = reskate.process.active_player_count and reskate.process.active_player_count() or 2
            if is_spawned then
                if opt_phase == "waiting_for_peers" then
                    opt_status = "Waiting for players..."
                elseif opt_phase == "stabilizing" or opt_phase == "dialing" then
                    opt_status = "Optimizing live..."
                elseif opt_phase == "floor_limited" then
                    opt_status = string.format("Min Graphics Floor (~%d FPS < %d FPS target)",
                        (opt_floor_live_fps > 0) and opt_floor_live_fps or math.floor(cur_live_fps + 0.5),
                        committed_fps)
                elseif opt_phase == "watching" then
                    opt_status = "Dialed In (Saved & Watching)"
                else
                    opt_status = opt_saved_this_session and "Dialed In (Saved & Watching)" or "Optimizing live..."
                end
            end
            ui:info("Auto-Optimizer", string.format("%s | Target: %d FPS+ | Live: %.1f FPS (1%% Low: %.1f FPS)", opt_status, committed_fps, cur_live_fps, cur_live_low))
            if opt_phase == "floor_limited" then
                ui:note(string.format("Target %d FPS could not be reached with %d players even at minimum graphics. Try lowering Target Minimum Frame Rate above (or disable Display HDR in Displays for extra GPU headroom).", committed_fps, cur_active_n))
            else
                ui:note("Auto-Optimizer converges graphics to keep all players equalized at or above target frame rate.")
            end
            ui:note("Managed settings are hidden to keep the menu clutter-free. Turn off Auto-Optimizer to adjust them manually.")
        else
            ui:separator()

            -- Resolution Scaling (Slice 1.13)
            ui:card("Resolution Scaling")
            local cur_scaling = reskate.graphics.read_tier_setting("Resolution Scale Enable") == "resolution_scaling_on"
            local new_scaling = ui:toggle("ss_scale_enable", "Dynamic Resolution Scaling", cur_scaling, "Dynamically adjust internal render resolution to maintain target framerate")
            if new_scaling ~= cur_scaling then
                local scale_val = new_scaling and "resolution_scaling_on" or "resolution_scaling_off"
                reskate.graphics.apply_tier_setting("Resolution Scale Enable", scale_val)
                reskate.graphics.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Resolution Scale Enable", tier_val = scale_val, preset = reskate.graphics.get_graphics_preset()})
            end

            local cur_res = reskate.graphics.read_tier_setting("Resolution")
            local cur_res_name = "100%"
            for name, key in pairs(scale_tier_keys) do
                if key == cur_res then cur_res_name = name; break end
            end
            local cur_res_idx = find_choice_index(scale_names, cur_res_name)
            local new_res_idx = ui:dropdown("ss_scale_range", "Lowest Resolution Scale", scale_names, cur_res_idx, "Minimum scaling floor when dynamic resolution is active (50% to 100%)")
            if new_res_idx ~= cur_res_idx then
                local chosen_scale = scale_names[new_res_idx]
                reskate.graphics.apply_tier_setting("Resolution", scale_tier_keys[chosen_scale])
                reskate.graphics.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Resolution", tier_val = scale_tier_keys[chosen_scale], preset = reskate.graphics.get_graphics_preset()})
            end

            ui:separator()

            -- Upscaling / Frame Synthesis Quality (Slice 1.13)
            ui:card("Upscaling & Anti-Aliasing Quality")

            -- Upscaling Sharpness Slider
            local cur_sharp = reskate.storage.get("upscale_sharpness") or 50.0
            local new_sharp = ui:slider("ss_sharpness", "Upscaling Sharpness", cur_sharp, 0, 100, "%d%%")
            if math.abs(new_sharp - cur_sharp) >= 1.0 then
                reskate.storage.set("upscale_sharpness", new_sharp)
                local sharp_val = string.format("%.2f", new_sharp / 100.0)
                reskate.graphics.apply_tier_setting("Frame Synthesis Sharpness", sharp_val)
                send_ipc({type = "graphics", tier_key = "Frame Synthesis Sharpness", tier_val = sharp_val, preset = reskate.graphics.get_graphics_preset()})
            end

            if cur_upscaler_name == "NVIDIA DLSS" then
                local cur_dlss = reskate.graphics.read_tier_setting("Frame Synthesis Quality DLSS")
                local cur_dlss_name = "Balanced"
                for name, key in pairs(dlss_tier_keys) do
                    if key == cur_dlss then cur_dlss_name = name; break end
                end
                local cur_dlss_idx = find_choice_index(dlss_names, cur_dlss_name)
                local new_dlss_idx = ui:dropdown("ss_dlss_q", "DLSS Quality", dlss_names, cur_dlss_idx)
                if new_dlss_idx ~= cur_dlss_idx then
                    local val = dlss_tier_keys[dlss_names[new_dlss_idx]]
                    reskate.graphics.apply_tier_setting("Frame Synthesis Quality DLSS", val)
                    reskate.graphics.request_tier_rebuild()
                    send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality DLSS", tier_val = val, preset = reskate.graphics.get_graphics_preset()})
                end
            elseif cur_upscaler_name == "AMD FSR" then
                local cur_fsr = reskate.graphics.read_tier_setting("Frame Synthesis Quality FSR")
                local cur_fsr_name = "Balanced"
                for name, key in pairs(fsr_tier_keys) do
                    if key == cur_fsr then cur_fsr_name = name; break end
                end
                local cur_fsr_idx = find_choice_index(fsr_names, cur_fsr_name)
                local new_fsr_idx = ui:dropdown("ss_fsr_q", "FSR Quality", fsr_names, cur_fsr_idx)
                if new_fsr_idx ~= cur_fsr_idx then
                    local val = fsr_tier_keys[fsr_names[new_fsr_idx]]
                    reskate.graphics.apply_tier_setting("Frame Synthesis Quality FSR", val)
                    reskate.graphics.request_tier_rebuild()
                    send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality FSR", tier_val = val, preset = reskate.graphics.get_graphics_preset()})
                end
            elseif cur_upscaler_name == "Intel XeSS" then
                local cur_xess = reskate.graphics.read_tier_setting("Frame Synthesis Quality XeSS")
                local cur_xess_name = "Balanced"
                for name, key in pairs(xess_tier_keys) do
                    if key == cur_xess then cur_xess_name = name; break end
                end
                local cur_xess_idx = find_choice_index(xess_names, cur_xess_name)
                local new_xess_idx = ui:dropdown("ss_xess_q", "XeSS Quality", xess_names, cur_xess_idx)
                if new_xess_idx ~= cur_xess_idx then
                    local val = xess_tier_keys[xess_names[new_xess_idx]]
                    reskate.graphics.apply_tier_setting("Frame Synthesis Quality XeSS", val)
                    reskate.graphics.request_tier_rebuild()
                    send_ipc({type = "graphics", tier_key = "Frame Synthesis Quality XeSS", tier_val = val, preset = reskate.graphics.get_graphics_preset()})
                end
            else
                -- Native Anti-aliasing (when Upscaler is Off)
                local cur_aa = reskate.graphics.read_tier_setting("Antialiasing")
                local cur_aa_name = "TAA"
                for name, key in pairs(aa_tier_keys) do
                    if key == cur_aa then cur_aa_name = name; break end
                end
                local cur_aa_idx = find_choice_index(aa_names, cur_aa_name)
                local new_aa_idx = ui:dropdown("ss_native_aa", "Anti-Aliasing", aa_names, cur_aa_idx, "Smoothing and edge reconstruction method")
                if new_aa_idx ~= cur_aa_idx then
                    local chosen_aa = aa_names[new_aa_idx]
                    local val = aa_tier_keys[chosen_aa]
                    reskate.graphics.apply_tier_setting("Antialiasing", val)
                    reskate.graphics.request_tier_rebuild()
                    send_ipc({type = "graphics", tier_key = "Antialiasing", tier_val = val, preset = reskate.graphics.get_graphics_preset()})
                end
            end

            ui:separator()

            -- All 12 Quality Subsystems (Slice 1.13)
            ui:card("Individual Quality Details", "Fine-tune individual graphics options (automatically switches preset to Custom)")

            local function quality_dropdown(ui_id, label, setting_key, prefix)
                local cur_val = reskate.graphics.read_tier_setting(setting_key)
                local cur_name = "Low"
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
                    reskate.graphics.apply_tier_setting(setting_key, val)
                    reskate.graphics.request_tier_rebuild()
                    send_ipc({type = "graphics", tier_key = setting_key, tier_val = val, preset = "Custom"})
                end
            end

            -- 1. Texture Quality
            quality_dropdown("ss_tex_q", "Texture Quality", "Texture Quality", "texture_quality")

            -- 2. Texture Filtering
            quality_dropdown("ss_tex_filt", "Texture Filtering", "Texture Filtering", "texture_filtering")

            -- 3. Ray-traced Global Illumination (GIBS)
            local cur_gibs = reskate.graphics.read_tier_setting("GIBS")
            local cur_gibs_name = (cur_gibs == "gibs_on") and "On" or "Off"
            local cur_gibs_idx = find_choice_index(gibs_names, cur_gibs_name)
            local new_gibs_idx = ui:dropdown("ss_gibs", "Ray-traced Global Illumination", gibs_names, cur_gibs_idx, "Hardware-accelerated ray traced bounce lighting")
            if new_gibs_idx ~= cur_gibs_idx then
                local chosen = gibs_names[new_gibs_idx]
                local val = gibs_tier_keys[chosen]
                ensure_custom_preset()
                reskate.graphics.apply_tier_setting("GIBS", val)
                reskate.graphics.request_tier_rebuild()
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
            local cur_ao = reskate.graphics.read_tier_setting("Ambient Occlusion")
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
                reskate.graphics.apply_tier_setting("Ambient Occlusion", val)
                reskate.graphics.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Ambient Occlusion", tier_val = val, preset = "Custom"})
            end

            -- 11. Depth of Field
            local dof_choices = {"Off", "Low", "Medium", "High"}
            local cur_dof = reskate.graphics.read_tier_setting("Depth of Field")
            local cur_dof_name = "Low"
            for _, name in ipairs(dof_choices) do
                if cur_dof == ("depth_of_field_" .. string.lower(name)) then cur_dof_name = name; break end
            end
            local cur_dof_idx = find_choice_index(dof_choices, cur_dof_name)
            local new_dof_idx = ui:dropdown("ss_dof", "Depth of Field", dof_choices, cur_dof_idx)
            if new_dof_idx ~= cur_dof_idx then
                local chosen = dof_choices[new_dof_idx]
                local val = "depth_of_field_" .. string.lower(chosen)
                ensure_custom_preset()
                reskate.graphics.apply_tier_setting("Depth of Field", val)
                reskate.graphics.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Depth of Field", tier_val = val, preset = "Custom"})
            end

            -- 12. Motion Blur
            local mb_choices = {"Off", "Low", "Medium", "High", "Ultra"}
            local cur_mb = reskate.graphics.read_tier_setting("Motion Blur")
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
                reskate.graphics.apply_tier_setting("Motion Blur", val)
                reskate.graphics.request_tier_rebuild()
                send_ipc({type = "graphics", tier_key = "Motion Blur", tier_val = val, preset = "Custom"})
            end
        end

    -- ------------------------------------------------------------------------
    -- TAB 5: Gameplay (Preferences & Diagnostics)
    -- ------------------------------------------------------------------------
    elseif current_tab == 5 then
        ui:card("Gameplay Preferences & HUD")

        local show_badge = cached_show_badge
        local new_badge = ui:toggle("ss_show_badge", "Show Viewport Badges", show_badge, "Render color-coded player number indicators in corner of each window")
        if new_badge ~= show_badge then
            cached_show_badge = new_badge
            reskate.storage.set("show_badge", new_badge)
            reskate.ui.toast(new_badge and "Viewport badges shown" or "Viewport badges hidden", "info")
        end

        local cur_rumble = reskate.storage.get("host_rumble") ~= false
        local new_rumble = ui:toggle("host_rumble", "Controller Vibration", cur_rumble)
        if new_rumble ~= cur_rumble then
            reskate.storage.set("host_rumble", new_rumble)
        end

        ui:separator()

        ui:card("Splitscreen Reset")
        if ui:button("btn_reset_defaults", "Reset All Splitscreen Settings to Defaults") then
            -- Reset stored configurations
            reskate.storage.set("monitor_config_2p", nil)
            reskate.storage.set("monitor_config_3p", nil)
            reskate.storage.set("monitor_config_4p", nil)
            reskate.storage.set("auto_opt_saved_config", nil)
            reskate.storage.set("auto_opt_saved_config_2p", nil)
            reskate.storage.set("auto_opt_saved_config_3p", nil)
            reskate.storage.set("auto_opt_saved_config_4p", nil)
            reskate.storage.set("host_rumble", true)
            reskate.storage.set("guest_rumble", true)
            reskate.storage.set("show_badge", true)
            cached_show_badge = true
            reskate.storage.set("upscale_sharpness", 50.0)
            reskate.storage.set("target_fps", 60)
            pending_target_fps = nil
            opt_floor_reached = false
            opt_floor_notified = false
            opt_floor_live_fps = 0
            sustained_floor_sec = 0.0
            reskate.storage.set("show_fps", false)
            reskate.storage.set("verbose_logging", false)

            -- Reset engine state to defaults
            reskate.window.set_layout("horizontal")
            if reskate.graphics.set_show_fps then
                reskate.graphics.set_show_fps(false)
            end
            reskate.audio.set_mode("full_both")
            if reskate.audio.set_inverted then
                reskate.audio.set_inverted(false)
            end
            if reskate.graphics.set_graphics_preset then
                reskate.graphics.set_graphics_preset("Low")
            end
            if reskate.graphics.set_target_framerate then
                reskate.graphics.set_target_framerate("60 FPS")
            end
            if reskate.graphics.set_optimize_graphics then
                reskate.graphics.set_optimize_graphics(true)
            end
            if reskate.process.set_verbose_logging then
                reskate.process.set_verbose_logging(false)
            end

            cached_monitor_configs = {}
            for count = 2, 4 do
                local def_c = get_default_monitor_config(count)
                save_monitor_config(count, def_c)
            end
            -- Reapply default monitor layout for current count (all players start on Primary Display)
            local def_cfg = load_monitor_config(cfg_player_count)
            apply_monitor_config(cfg_player_count, def_cfg)
            reskate.ui.toast("Splitscreen settings reset to defaults", "info")
        end

        ui:separator()

        -- Diagnostics
        ui:card("Diagnostics")
        local verbose_log = reskate.process.is_verbose_logging()
        local new_verbose_log = ui:toggle("ss_verbose_log", "Verbose Diagnostic Logging", verbose_log, "Write detailed Player 1..4 and PadManager diagnostics to ReSkate.log")
        if new_verbose_log ~= verbose_log then
            reskate.process.set_verbose_logging(new_verbose_log)
            reskate.storage.set("verbose_logging", new_verbose_log)
            reskate.ui.toast(new_verbose_log and "Verbose logging enabled" or "Verbose logging disabled", "info")
        end

        ui:info("Status", reskate.process.status_string())
        ui:note("Controller Isolation: Each instance polls only its assigned XInput gamepad slot via engine virtualization, preventing input bleed.")
    end
    end)
    if not ok then
        ui:card("Splitscreen Error", "An error occurred while building the menu page")
        ui:note(string.format("Details: %s", tostring(page_err)))
        log_verbose(string.format("[Menu Page Error] %s", tostring(page_err)))
    end
end

if reskate.menu.tab then
    reskate.menu.tab("pause.social", "Splitscreen", {columns = 1, order = 10}, build_splitscreen_menu)
    reskate.menu.tab("overlay.multiplayer", "Splitscreen", {columns = 1, order = 10}, build_splitscreen_menu)
else
    reskate.menu.page("Splitscreen", {columns = 1}, build_splitscreen_menu)
end

-- ============================================================================
-- Chat Slash Commands (/splitscreen, /ss, /tp, /dropout)
-- ============================================================================

local function handle_splitscreen_command(_text, words)
    local sub = words and words[1] and string.lower(words[1]) or ""
    if sub == "spawn" then
        if not reskate.process.is_p2_spawned() then
            reskate.process.spawn_p2()
            if reskate.process.is_p2_spawned() then
                reskate.ui.toast("Splitscreen Player 2 spawned!", "info")
            end
        else
            reskate.ui.toast("Player 2 is already spawned", "warn")
        end
    elseif sub == "despawn" or sub == "stop" then
        if reskate.process.is_p2_spawned() then
            reskate.process.despawn_p2()
            reskate.ui.toast("Player 2 despawned", "info")
        else
            reskate.ui.toast("No Player 2 currently spawned", "warn")
        end
    elseif sub == "layout" then
        local mode = words and words[2] and string.lower(words[2]) or ""
        if mode == "horizontal" or mode == "horiz" or mode == "h" then
            reskate.window.set_layout("horizontal")
            reskate.ui.toast("Layout set to Horizontal (Top/Bottom)", "info")
        elseif mode == "vertical" or mode == "vert" or mode == "v" then
            reskate.window.set_layout("vertical")
            reskate.ui.toast("Layout set to Vertical (Left/Right)", "info")
        elseif mode == "multi" or mode == "dual" or mode == "monitors" then
            reskate.window.set_layout("multi_monitor")
            reskate.ui.toast("Layout set to Multi-Monitor", "info")
        else
            reskate.ui.toast("Usage: /ss layout [horizontal|vertical|multi]", "info")
        end
    elseif sub == "audio" then
        local mode = words and words[2] and string.lower(words[2]) or ""
        if mode == "both" or mode == "combined" or mode == "full" then
            reskate.audio.set_mode("full_both")
            local inv = reskate.audio.is_inverted and reskate.audio.is_inverted() or false
            send_ipc({type = "audio", mode = "full_both", inverted = inv})
            reskate.ui.toast("Audio set to Combined (Stereo Mix)", "info")
        elseif mode == "pan" or mode == "separated" or mode == "split" or mode == "spatial" then
            reskate.audio.set_mode("spatial_pan")
            local inv = reskate.audio.is_inverted and reskate.audio.is_inverted() or false
            send_ipc({type = "audio", mode = "spatial_pan", inverted = inv})
            reskate.ui.toast("Audio set to Separated (Left/Right Split)", "info")
        elseif mode == "mute" or mode == "p2" or mode == "guest" or mode == "p1" then
            reskate.audio.set_mode("mute_guest")
            local inv = reskate.audio.is_inverted and reskate.audio.is_inverted() or false
            send_ipc({type = "audio", mode = "mute_guest", inverted = inv})
            reskate.ui.toast("Audio set to Mute Player 2", "info")
        elseif mode == "invert" or mode == "flip" then
            if reskate.audio.is_inverted and reskate.audio.set_inverted then
                local new_inv = not reskate.audio.is_inverted()
                reskate.audio.set_inverted(new_inv)
                local cur_mode = reskate.audio.get_mode()
                send_ipc({type = "audio", mode = cur_mode, inverted = new_inv})
                reskate.ui.toast(new_inv and "Audio inverted (P1 Right, P2 Left)" or "Audio normal (P1 Left, P2 Right)", "info")
            end
        else
            reskate.ui.toast("Usage: /ss audio [combined|separated|mute|invert]", "info")
        end
    elseif sub == "tp" then
        if reskate.process.is_p2_spawned() or is_guest then
            reskate.process.teleport_p2_to_p1()
            reskate.ui.toast("Teleported Player 2 to Player 1", "info")
        else
            reskate.ui.toast("Splitscreen is not active", "warn")
        end
    elseif sub == "dropout" then
        if is_guest then
            send_ipc({type = "dropout"})
            reskate.process.dropout()
        elseif reskate.process.is_p2_spawned() then
            reskate.process.despawn_p2()
            reskate.ui.toast("Player 2 despawned", "info")
        else
            reskate.ui.toast("No splitscreen session active", "warn")
        end
    else
        -- Default: toggle or report status
        if not reskate.process.is_p2_spawned() then
            reskate.process.spawn_p2()
            if reskate.process.is_p2_spawned() then
                reskate.ui.toast("Splitscreen Player 2 spawned!", "info")
            end
        else
            reskate.ui.toast("Splitscreen active: Pause > Multiplayer > Splitscreen", "info")
        end
    end
end

if reskate.chat and reskate.chat.command then
    reskate.chat.command("splitscreen", "Configure splitscreen co-op or spawn Player 2", handle_splitscreen_command)
    reskate.chat.command("ss", "Short alias for /splitscreen", handle_splitscreen_command)

    reskate.chat.command("dropout", "Despawn guests or drop out of co-op session", function(_text, words)
        if is_guest then
            send_ipc({type = "dropout", slot = my_guest_slot})
            reskate.process.dropout()
        else
            local target_slot = 1
            if words and words[1] then
                local parsed = tonumber(words[1])
                if parsed and parsed >= 2 and parsed <= 4 then
                    target_slot = parsed - 1
                end
            end
            if reskate.process.despawn_guest and reskate.process.is_guest_spawned and reskate.process.is_guest_spawned(target_slot) then
                reskate.process.despawn_guest(target_slot)
                reskate.ui.toast(string.format("Player %d despawned", target_slot + 1), "info")
            elseif reskate.process.is_p2_spawned() then
                reskate.process.despawn_p2()
                reskate.ui.toast("Player 2 despawned", "info")
            else
                reskate.ui.toast("No active guest to despawn", "warn")
            end
        end
    end)

    reskate.log("Splitscreen chat commands registered (/splitscreen, /ss, /tp, /dropout).")
end

-- Periodic telemetry & auto-optimization tick (Slice 1.16, Decision 66)
-- Kept in a lightweight 1-second timer to avoid render thread draw spikes
reskate.time.every(1000, function()
    local now_clock = os.clock()
    if is_guest then
        if reskate.process.is_guest and reskate.process.is_guest() then
            local g_avg, g_low = get_local_present_perf()
            if g_avg > 0.1 then
                local g_wavg, g_wlow = get_local_work_perf(g_avg, g_low)
                send_ipc({type = "perf", slot = my_guest_slot, avg_ft = g_avg, low_ft = g_low, work_avg = g_wavg, work_low = g_wlow})
            end
        end
    else
        flush_pending_target_fps(now_clock)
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
    if not is_guest and pending_target_fps then
        flush_pending_target_fps(now_clock)
    end
    if last_draw_time then
        local dt_ms = (now_clock - last_draw_time) * 1000.0
        if dt_ms > 0.0 and dt_ms < 500.0 then
            record_frame_time(dt_ms)
        end
    end
    last_draw_time = now_clock

    local is_spawned = is_splitscreen_host_active()
    local is_active = is_spawned or is_guest

    -- Synchronize native menu title string overrides with splitscreen active state
    if is_active ~= last_ss_active then
        last_ss_active = is_active
        update_graphics_strings(is_active)
    end

    -- CASE 1: Splitscreen Active (Host or Guest Viewport)
    if is_active then
        -- Viewport badge (number "1" for Host, "2" for P2, "3" for P3, "4" for P4)
        if cached_show_badge then
            local badge_text = tostring(my_player_index)
            local badge_color = quad_hex_colors[my_player_index] or "#ff9900"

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

        -- Combined Bottom-Center Status Pill: Queued Map Change + Real-Time Auto-Optimization HUD
        local ms_status = reskate.process.get_map_switch_status and reskate.process.get_map_switch_status() or nil
        local show_queued_pill = is_guest and ms_status and ms_status.active and ms_status.active_slot >= 0 and my_guest_slot > ms_status.active_slot
        local show_opt_pill = reskate.graphics.is_optimize_graphics and reskate.graphics.is_optimize_graphics() and opt_hud_visible
        if is_active and (show_queued_pill or show_opt_pill) then
            local hud_text = nil
            if show_queued_pill then
                local map_name = (ms_status.map and ms_status.map ~= "") and ms_status.map or "the new map"
                hud_text = string.format("Queued to move to %s (Waiting for Player %d...)", map_name, ms_status.active_slot + 1)
            else
                local avg_ft, _ = get_local_present_perf()
                local live_fps = avg_ft > 0.0 and math.floor(1000.0 / avg_ft + 0.5) or 60
                local target_fps_str = reskate.graphics.get_target_framerate and reskate.graphics.get_target_framerate() or "60 FPS"
                hud_text = (opt_phase == "waiting_for_peers")
                    and string.format("Waiting for players to load... (%s+)", target_fps_str)
                    or string.format("Optimizing Graphics...  %d FPS (Target: %s+)", live_fps, target_fps_str)
            end

            local pill_w = 360
            local pill_h = 28
            local text_w = 0

            if d.measure then
                local ok_m, m_res = pcall(function() return d:measure(hud_text, {size = 13, font = "bold"}) end)
                if ok_m and m_res and m_res.x then
                    text_w = m_res.x
                    pill_w = math.max(280, math.floor(text_w + 32))
                end
            end

            -- Bottom-center of the instance viewport
            local pill_x = math.floor((screen.x - pill_w) / 2)
            local pill_y = math.floor(screen.y - pill_h - 24)

            local text_x = (text_w > 0) and math.floor(pill_x + (pill_w - text_w) / 2) or (pill_x + 16)
            local text_y = pill_y + 6

            local player_hex = quad_hex_colors[my_player_index] or "#00d2ff"
            local player_uint = quad_uint_colors[my_player_index] or 0x00d2ffbb

            -- Translucent high-tech dark background
            d:rect(vector.create(pill_x, pill_y, 0), vector.create(pill_x + pill_w, pill_y + pill_h, 0), {
                colour = 0x0a0c14e0,
                rounding = 6,
                fill = true
            })
            -- Player quad color border accent
            d:rect(vector.create(pill_x, pill_y, 0), vector.create(pill_x + pill_w, pill_y + pill_h, 0), {
                colour = player_uint,
                rounding = 6,
                fill = false,
                thickness = 1
            })
            -- Pill text
            d:text(vector.create(text_x, text_y, 0), hud_text, {
                colour = player_hex,
                size = 13,
                font = "bold",
                shadow = true
            })
        end

        -- Gamepad Disconnect Viewport Notice & Recovery (Slice 5.3, Decision 47, Slice 6.4)
        local my_slot = is_guest and my_guest_slot or 0
        local my_pad = (reskate.input.get_player_pad and reskate.input.get_player_pad(my_slot)) or (is_guest and reskate.input.get_pad and reskate.input.get_pad(my_guest_slot)) or my_slot
        local pad_connected = (my_pad < 4) and reskate.input.is_pad_connected(my_pad) or false

        if not pad_connected then
            local banner_w = 460
            local banner_h = 76
            local banner_x = math.floor((screen.x - banner_w) / 2)
            local banner_y = math.floor((screen.y - banner_h) / 2)

            -- Translucent dark high-contrast backdrop
            d:rect(vector.create(banner_x, banner_y, 0), vector.create(banner_x + banner_w, banner_y + banner_h, 0), {
                colour = 0x0a0c10f0,
                rounding = 8,
                fill = true
            })
            -- High-contrast warning accent border
            d:rect(vector.create(banner_x, banner_y, 0), vector.create(banner_x + banner_w, banner_y + banner_h, 0), {
                colour = quad_uint_colors[my_player_index] or 0xffaa00ff,
                rounding = 8,
                fill = false,
                thickness = 2
            })

            local header_text = "CONTROLLER DISCONNECTED"
            local sub_text = string.format("Player %d: Reconnect controller to resume", my_player_index)

            local h_offset_x = 24
            local s_offset_x = 24
            if d.measure then
                local ok_h, m_h = pcall(function() return d:measure(header_text, {size = 18, font = "bold"}) end)
                if ok_h and m_h and m_h.x then
                    h_offset_x = math.max(12, math.floor((banner_w - m_h.x) / 2))
                end
                local ok_s, m_s = pcall(function() return d:measure(sub_text, {size = 14, font = "bold"}) end)
                if ok_s and m_s and m_s.x then
                    s_offset_x = math.max(12, math.floor((banner_w - m_s.x) / 2))
                end
            end

            d:text(vector.create(banner_x + h_offset_x, banner_y + 14, 0), header_text, {
                colour = quad_hex_colors[my_player_index] or "#ffcc00",
                size = 18,
                font = "bold",
                shadow = true
            })

            d:text(vector.create(banner_x + s_offset_x, banner_y + 42, 0), sub_text, {
                colour = "#ffffff",
                size = 14,
                font = "bold",
                shadow = true
            })
        end

        -- Visual dividing borders along window edges where instances meet
        local lay = reskate.window.get_layout()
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
        if reskate.process.is_enabled() then
            local status = reskate.process.status_string()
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
    if not is_guest and is_splitscreen_host_active() then
        if reskate.process.despawn_all_guests then
            reskate.process.despawn_all_guests()
        else
            reskate.process.despawn_p2()
        end
    end
    if reskate.graphics.is_splitscreen_profile_active() then
        reskate.graphics.set_splitscreen_profile_active(false)
    end
    update_graphics_strings(false)
    if reskate.menu and reskate.menu.clear_disabled_options then
        reskate.menu.clear_disabled_options()
    end
    if reskate.menu and reskate.menu.clear_hidden_tabs then
        reskate.menu.clear_hidden_tabs()
    end
end)

reskate.log("Splitscreen plugin loaded successfully.")
