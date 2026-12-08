# ReSkate Modular Engine Primitives & UI Tab Injection — Luau API Reference

This reference documents the general-purpose engine primitives (`reskate.process`, `reskate.window`, `reskate.input`, `reskate.audio`, `reskate.graphics`) and the universal menu tab-injection & tab-filtering system (`reskate.menu.tab`, `reskate.menu.hide_tab`) available to ReSkate Luau plugins (`api: 1`).

---

## 1. Permissions (`reskate-plugin.json`)

Each modular namespace is gated by a granular permission in your mod's `reskate-plugin.json`:

| Namespace | Required Permission | Purpose |
| :--- | :--- | :--- |
| `reskate.process.*` | `"process"` | Multi-instance child process spawning, Win32 Job Object lifecycle, and instance role queries |
| `reskate.window.*` | `"window"` | Multi-monitor topology, friendly display names, identification overlays, and borderless window tiling |
| `reskate.input.*` | `"input"` | Per-instance XInput controller slot routing, pad connection state, and rumble pass-through |
| `reskate.audio.*` | `"audio"` | WASAPI session stereo panning matrix (`"full_both"`, `"spatial_pan"`, `"mute_guest"`) and channel inversion |
| `reskate.graphics.*` | `"graphics"` | Live `TierManager` settings, per-monitor HDR state, isolated graphics profile (`splitscreen.T`), and DX12 frame-time telemetry |
| `reskate.menu.*` | `"menu"` | Universal tab injection (`reskate.menu.tab`), host tab filtering (`reskate.menu.hide_tab`), and native menu option filtering |

---

## 2. Luau Type Annotations (`---@meta`)

Copy these type annotations into your IDE workspace (e.g., `types/reskate_modular.d.luau`) for Luau Language Server autocomplete and type checking:

```lua
---@meta

export type LayoutMode = "horizontal" | "vertical" | "multi_monitor"
export type AudioRoutingMode = "full_both" | "spatial_pan" | "mute_guest"

export type MonitorInfo = {
    index: number,      -- 0-based monitor index (0..3)
    name: string,       -- Friendly monitor name via QueryDisplayConfig / GetMonitorInfoW
    width: number,      -- Desktop pixel width
    height: number,     -- Desktop pixel height
    is_primary: boolean -- True if this display is the Windows primary monitor
}

export type MenuTabTarget =
    "pause.social"
    | "pause.multiplayer"
    | "pause.mod_options"
    | "pause.mod_manager"
    | "overlay.multiplayer"
    | "overlay.skater"
    | "overlay.world"
    | "overlay.settings"
    | "overlay.hub"

export type MenuFilterTarget = MenuTabTarget | "pause" | "overlay"

export type MenuTabOptions = {
    order: number?,                -- Sort priority relative to other injected tabs (default: 0)
    after: string?,                -- Host or plugin tab title to insert immediately after
    columns: number?,              -- Panel column count (1 or 2, default: 2)
    visible: (() -> boolean)?,     -- Dynamic visibility predicate evaluated each UI tick
}

declare reskate: {
    process: {
        --- Enable or disable the host controller START-to-join listener.
        enable: (enabled: boolean) -> (),
        --- Returns true if the host START-to-join listener is enabled.
        is_enabled: () -> boolean,
        --- Spawn Guest Slot 1 (Player 2).
        spawn_p2: () -> (),
        --- Despawn Guest Slot 1 (Player 2).
        despawn_p2: () -> (),
        --- Spawn a guest instance for slot 1..3 (Players 2..4) bound to physical XInput pad_slot (0..3).
        spawn_guest: (slot: number, pad_slot: number?) -> (),
        --- Despawn a specific guest slot (1..3).
        despawn_guest: (slot: number) -> (),
        --- Terminate all active guest instances and restore singleplayer window placement.
        despawn_all_guests: () -> (),
        --- Returns true if guest slot (1..3) is currently running or spawning.
        is_guest_spawned: (slot: number) -> boolean,
        --- Returns true if Guest Slot 1 (Player 2) is running or spawning.
        is_p2_spawned: () -> boolean,
        --- Returns total active instances (1..4).
        active_player_count: () -> number,
        --- Returns true if the current process is a spawned guest instance.
        is_guest: () -> boolean,
        --- Returns the guest slot index (1..3) on a guest instance, or 0 on the host.
        guest_slot: () -> number,
        --- Returns true if multi-instance mode is currently active.
        is_active: () -> boolean,
        --- Gracefully drop out and close the current guest instance.
        dropout: () -> (),
        --- Teleport the specified guest slot (1..3) to Player 1's safe lateral offset.
        teleport_guest_to_p1: (slot: number?) -> (),
        --- Teleport Guest Slot 1 (Player 2) to Player 1.
        teleport_p2_to_p1: () -> (),
        --- Enable or disable verbose engine & performance telemetry logging.
        set_verbose_logging: (enabled: boolean) -> (),
        --- Returns true if verbose telemetry logging is active.
        is_verbose_logging: () -> boolean,
        --- Returns a formatted diagnostic summary of the current instance role, player count, layout, and pad.
        status: () -> string,
        status_string: () -> string,
    },

    window: {
        --- Set the global window tiling layout ("horizontal", "vertical", or "multi_monitor").
        set_layout: (layout: LayoutMode) -> (),
        --- Get the current global window tiling layout.
        get_layout: () -> LayoutMode,
        --- Set whether viewports preserve 16:9 aspect ratio (false = edge-to-edge borderless tiling).
        set_preserve_aspect: (preserve: boolean) -> (),
        is_preserve_aspect: () -> boolean,
        set_preserve_aspect_ratio: (preserve: boolean) -> (),
        is_preserve_aspect_ratio: () -> boolean,
        --- Returns the number of connected displays.
        monitor_count: () -> number,
        --- Returns an array of MonitorInfo tables for all connected displays.
        get_monitors_info: () -> { MonitorInfo },
        --- Show numbered overlay badges on all connected displays for 3 seconds.
        identify_monitors: () -> (),
        --- Returns the 0-based index of the primary display.
        get_primary_monitor: () -> number,
        --- Get the 0-based monitor index assigned to player_slot (0 = P1, 1 = P2, 2 = P3, 3 = P4).
        get_player_monitor: (player_slot: number) -> number,
        --- Assign player_slot (0..3) to monitor_index (0..3) and retile windows live.
        set_player_monitor: (player_slot: number, monitor_index: number) -> (),
        --- Get the 2-player split orientation ("horizontal" or "vertical") for a specific monitor (0..3).
        get_monitor_layout: (monitor_index: number) -> LayoutMode,
        --- Set the 2-player split orientation ("horizontal" or "vertical") for a specific monitor (0..3).
        set_monitor_layout: (monitor_index: number, layout: LayoutMode) -> (),
        --- Returns true if the local instance is currently inside the Character Customization (CAS) room.
        is_in_cas: () -> boolean,
    },

    input: {
        --- Get the physical XInput pad index (0..3) assigned to player_slot (0..3).
        get_player_pad: (player_slot: number) -> number,
        get_pad: (player_slot: number) -> number,
        --- Assign physical XInput pad_slot (0..3) to player_slot (0..3), swapping automatically on collision.
        set_player_pad: (player_slot: number, pad_slot: number) -> (),
        set_pad: (player_slot: number, pad_slot: number) -> (),
        --- Update the local guest instance's physical XInput pad index (0..3).
        set_guest_pad: (pad_slot: number) -> (),
        --- Returns true if physical XInput pad_slot (0..3) is currently connected.
        is_pad_connected: (pad_slot: number) -> boolean,
        --- Returns true if XInput vibration/rumble is enabled on the guest instance.
        is_guest_rumble: () -> boolean,
        --- Enable or disable XInput vibration/rumble on the guest instance.
        set_guest_rumble: (enabled: boolean) -> (),
    },

    audio: {
        --- Set the cross-instance WASAPI audio routing mode ("full_both", "spatial_pan", or "mute_guest").
        set_mode: (mode: AudioRoutingMode) -> (),
        set_audio_mode: (mode: AudioRoutingMode) -> (),
        --- Get the current WASAPI audio routing mode.
        get_mode: () -> AudioRoutingMode,
        get_audio_mode: () -> AudioRoutingMode,
        --- Invert left/right stereo channels in "spatial_pan" mode.
        set_inverted: (inverted: boolean) -> (),
        set_audio_inverted: (inverted: boolean) -> (),
        --- Returns true if left/right stereo channels are inverted.
        is_inverted: () -> boolean,
        is_audio_inverted: () -> boolean,
    },

    graphics: {
        --- Apply a Frostbite TierManager user setting in-place (e.g. "Shadows", "shadows_medium").
        apply_tier_setting: (key: string, value: string) -> boolean,
        --- Read the current choice key for a Frostbite TierManager user setting.
        read_tier_setting: (key: string) -> string,
        --- Trigger an asynchronous TierManager rebuild on the next client tick.
        request_tier_rebuild: () -> (),
        --- Returns (avg_work_ms, p99_work_ms) un-paced CPU/GPU work duration before frame pacer sleep.
        get_frame_work_ms: () -> (number, number),
        --- Returns (avg_present_ms, p99_present_ms) total frame-to-frame presentation interval.
        get_frame_present_ms: () -> (number, number),
        --- Get or set automatic frame-rate graphics optimization.
        is_optimize_graphics: () -> boolean,
        set_optimize_graphics: (enabled: boolean) -> (),
        --- Get or set the active graphics quality preset ("Low", "Medium", "High", "Ultra", "Custom").
        get_graphics_preset: () -> string,
        set_graphics_preset: (preset: string) -> (),
        get_graphics_presets: () -> { string },
        --- Get or set the target minimum frame rate string (e.g. "60 FPS", "120 FPS").
        get_target_framerate: () -> string,
        set_target_framerate: (fps: string) -> (),
        --- Get or set the in-game FPS counter overlay.
        is_show_fps: () -> boolean,
        set_show_fps: (show: boolean) -> (),
        --- Per-monitor Windows OS HDR detection and per-monitor splitscreen HDR toggles.
        is_hdr_enabled: () -> boolean,
        is_monitor_windows_hdr_enabled: (monitor_index: number) -> boolean,
        is_monitor_hdr_enabled: (monitor_index: number) -> boolean,
        set_monitor_hdr_enabled: (monitor_index: number, enabled: boolean) -> (),
        --- Activate or deactivate the isolated splitscreen.T graphics profile container.
        is_splitscreen_profile_active: () -> boolean,
        set_splitscreen_profile_active: (active: boolean) -> (),
    },

    menu: {
        --- Inject a custom tab into a Pause Menu page or Insert Overlay page.
        tab: ((target: MenuTabTarget, title: string, build: (ui: any) -> ()) -> ())
           & ((target: MenuTabTarget, title: string, opts: MenuTabOptions, build: (ui: any) -> ()) -> ()),
        --- Hide one or more host tabs on a target page ("pause.social", "overlay.multiplayer", "pause", "overlay").
        hide_tab: (target: MenuFilterTarget, name_or_list: string | { string }) -> (),
        --- Restore one or more previously hidden host tabs on a target page.
        show_tab: (target: MenuFilterTarget, name_or_list: string | { string }) -> (),
        --- Set visibility of one or more host tabs on a target page.
        set_tab_visible: (target: MenuFilterTarget, name_or_list: string | { string }, visible: boolean) -> (),
        --- Check if a host tab is currently hidden on a target page.
        is_tab_hidden: (target: MenuFilterTarget, name: string) -> boolean,
        --- List all currently hidden host tab names on a target page.
        hidden_tabs: (target: MenuFilterTarget) -> { string },
        --- Clear all hidden host tab filters across all pages.
        clear_hidden_tabs: () -> (),
    }
}
```

---

## 3. Copy-Pasteable Modder Examples

### Example A: Injecting a Custom Tab with Nested `ui:tabs` into Social & Multiplayer Menus

Any plugin with `"menu"` in `reskate-plugin.json` can inject a tab directly into both the Pause Menu (`"pause.social"`) and the `Insert` Overlay (`"overlay.multiplayer"`):

```lua
local active_subtab = 1
local party_collision = true

local function draw_my_tab(ui)
    ui:columns(1)
    active_subtab = ui:tabs("my_subtabs", {"Session", "Rules"}, active_subtab)

    if active_subtab == 1 then
        ui:section("Local Co-Op")
        if ui:button("spawn_btn", "Spawn Player 2", {primary = true}) then
            reskate.process.spawn_p2()
        end
    else
        ui:section("Gameplay Rules")
        local next_col, changed = ui:toggle("col_toggle", "Skater Collision", party_collision)
        if changed then
            party_collision = next_col
        end
    end
end

-- Register in both Pause > Social and Insert Overlay > Online
reskate.menu.tab("pause.social", "Party Co-Op", {order = 10, columns = 1}, draw_my_tab)
reskate.menu.tab("overlay.multiplayer", "Party Co-Op", {order = 10, columns = 1}, draw_my_tab)
```

### Example B: Multi-Monitor Enumeration & Per-Player Display Assignment

Plugins with `"window"` and `"graphics"` permissions can inspect connected monitors, flash display identification badges, and route players across mixed HDR/SDR displays:

```lua
local monitors = reskate.window.get_monitors_info()
for _, m in ipairs(monitors) do
    local win_hdr = reskate.graphics.is_monitor_windows_hdr_enabled(m.index)
    reskate.log(string.format("Monitor %d: %s (%dx%d, primary=%s, Windows HDR=%s)",
        m.index + 1, m.name, m.width, m.height, tostring(m.is_primary), tostring(win_hdr)))
end

-- Flash large numbered badges on every connected monitor
reskate.window.identify_monitors()

-- If 2+ monitors are connected, place P1 on Monitor 0 and P2 on Monitor 1
if #monitors >= 2 then
    reskate.window.set_player_monitor(0, 0)
    reskate.window.set_player_monitor(1, 1)
    reskate.window.set_layout("multi_monitor")
end
```

### Example C: Contextually Hiding Host Tabs on Guest Instances

Plugins with `"menu"` can hide irrelevant online tabs on guest instances and restore them automatically on unload:

```lua
if reskate.process.is_guest() then
    reskate.menu.hide_tab("pause.social", {
        "SERVER BROWSER", "FRIENDS", "HOST LOBBY", "CURRENT SESSION", "VOICE CHAT"
    })
    reskate.menu.hide_tab("overlay.multiplayer", {
        "SERVERS", "HOST", "SESSION", "VOICE"
    })
end

reskate.on("unload", function()
    reskate.menu.clear_hidden_tabs()
end)
```

---

## 7. Solo NPC Ragdoll Skeleton API (`reskate.npcs.*`, Permission: `"world.npcs"`)

A solo-only native skeleton ragdoll & pose-matched get-up service supporting **both ambient crowd pedestrians** (`CharacterBlueprint_Pedestrian_RSP_CAS`) and **spawned AI skaters** (`CharacterBlueprint_Physics_Skater_RSP_CAS`).

- **Disabled by default**: Pedestrian/NPC ragdolls default to **Off** (`false`). Players can toggle them in **Map > Layers and Crowds > Population -> Pedestrian ragdolls** (or console `npcragdoll 1`), and plugins with `"world.npcs"` can acquire an automatic lease via `reskate.npcs.set_enabled(true)` (automatically released when the plugin unloads).
- **Solo only**: Automatically disabled in online multiplayer sessions (`reskate.npcs.available()` returns `false, reason`).
- **Native Frostbite Ragdoll & Recovery**: Uses Frostbite's 24-body skeleton physics (`FollowSimulatedRagdoll`) and pose-matched get-up animations (`wipeout.recover` -> `wipeout.getup`), smoothly blending (`180 ms`) back into the NPC's walk cycle or AI skater controller.

### Luau Definitions (`---@meta`)

```lua
---@alias NpcKind "pedestrian" | "ai_skater"
---@alias NpcState "normal" | "ragdoll" | "settled" | "getting_up" | "blending"
---@alias NpcPart "hips" | "spine" | "chest" | "neck" | "head" | "left_arm" | "left_forearm" | "left_hand" | "right_arm" | "right_forearm" | "right_hand" | "left_upleg" | "left_leg" | "left_foot" | "right_upleg" | "right_leg" | "right_foot"

---@class NpcInfo
---@field id number
---@field kind NpcKind
---@field state NpcState
---@field ragdoll boolean
---@field grounded boolean
---@field position vector
---@field velocity vector
---@field speed number
---@field heading number
---@field rotation { x: number, y: number, z: number, w: number }
---@field head_position vector
---@field chest_position vector
---@field pelvis_position vector
---@field age_ms number
---@field state_ms number

---@class NpcHit
---@field id number
---@field kind NpcKind
---@field state NpcState
---@field part NpcPart
---@field bone string
---@field bone_index number
---@field position vector
---@field normal vector
---@field fraction number
---@field distance number
---@field npc_position vector
---@field npc_velocity vector

reskate.npcs = {}
function reskate.npcs.available(): (boolean, string?) end
function reskate.npcs.enabled(): boolean end
function reskate.npcs.user_enabled(): boolean end
function reskate.npcs.plugin_enabled(): boolean end
function reskate.npcs.set_enabled(enabled: boolean?): (boolean, string?) end
function reskate.npcs.config(): table end
function reskate.npcs.configure(opts: { collision_threshold: number?, impact_scale: number?, min_ragdoll_ms: number?, settle_hold_ms: number?, blend_back_ms: number? }?): (boolean, string?) end
function reskate.npcs.count(): number end
function reskate.npcs.list(opts: { kind: NpcKind?, ragdoll_only: boolean?, max_distance: number? }?): { NpcInfo } end
function reskate.npcs.nearby(origin: vector, radius: number?, opts: table?): { NpcInfo } end
function reskate.npcs.get(id: number): NpcInfo? end
function reskate.npcs.raycast(from: vector, to: vector, opts: { radius: number?, kind: NpcKind?, include_ragdolled: boolean?, ignore_id: number? }?): NpcHit? end
function reskate.npcs.sweep(from: vector, to: vector, radius: number, opts: { kind: NpcKind?, include_ragdolled: boolean?, ignore_id: number? }?): NpcHit? end
function reskate.npcs.ragdoll(id: number, opts: { velocity: vector?, impulse: vector?, part: NpcPart?, point: vector?, force: number?, hold_ms: number? }?): (boolean, string?) end
function reskate.npcs.impulse(id: number, impulse: vector, opts: { part: NpcPart?, ragdoll: boolean?, force: number? }?): (boolean, string?) end
function reskate.npcs.set_velocity(id: number, velocity: vector, add: boolean?): (boolean, string?) end
function reskate.npcs.recover(id: number): (boolean, string?) end
function reskate.npcs.joint(id: number, joint: number | NpcPart, space: ("world" | "local")?): { position: vector, rotation: table, scale: vector }? end
function reskate.npcs.bones(id: number): { [string | number]: { bone: string, bone_index: number, part: NpcPart, position: vector, rotation: table, velocity: vector } }? end
```

### Lifecycle Events (`reskate.on`, Permission: `"world.npcs"`)
- `"npc_hit"`: `{ id, kind, state, part, cause, impact_speed, position, velocity, by_plugin, plugin? }`
- `"npc_ragdoll"`: Fired when an NPC transitions from `"normal"` into full physics ragdoll.
- `"npc_settled"`: Fired when the tumbling skeleton settles on the ground before getting up.
- `"npc_getup"`: Fired when the pose-matched face-up / face-down native get-up animation starts.
- `"npc_recovered"`: Fired after the `180 ms` smooth quaternion blend returns the NPC to normal walking/skating.
