# ReSkate Splitscreen Implementation Plan & Roadmap (Multi-Instance Architecture)

## 1. Overview & Vision
The goal of this project is to implement a robust, performant local splitscreen multiplayer experience for ReSkate (Skate.exe build 20260929) utilizing a **built-in multi-instance architecture**.

### The Multi-Instance Paradigm Shift
Rather than struggling against Frostbite's internal singletons within a single process, ReSkate coordinates **multiple lightweight instances of `Skate.exe`** on the same machine, connected seamlessly via local loopback (`127.0.0.1`):
1. **Zero Physics Coupling**: Each skater runs in their own isolated process memory space, completely eliminating shared/coupled Havok momentum and velocity bugs.
2. **True Independent Cameras & Viewports**: Each instance natively renders its own camera, FOV, and aspect ratio without reverse-engineering Frostbite's internal single-pass render pipeline.
3. **Flawless Controller Routing**: Each instance binds its assigned XInput gamepad directly (Instance 1 = Pad 0, Instance 2 = Pad 1), eliminating input bleed.
4. **Leverages ReSkate's Proven Netcode**: Instances synchronize skaters, animations, tricks, and nametags over local loopback using ReSkate's existing multiplayer network protocol.
5. **Full Feature Retention**: All planned functionality (asymmetric pause menus, L/R audio splitting, shared 10-preset bank, color-coded waypoints, session highs leaderboard, independent session markers, party fast-travel) is preserved.

- **Version 1 (Target Focus)**: Multi-Instance 2-Player Splitscreen in the Open World.
  - Seamless borderless tiled window management (Horizontal, Vertical, or Dual-Monitor Fullscreen).
  - Background execution & simultaneous gamepad polling.
  - Local loopback session sync (`127.0.0.1`).
  - Isolated XInput routing, independent cameras, and audio channels.
- **Version 2 (Future Scope)**: Local Party & Multiplayer Event Integration.
  - Instances participate together in competitive and co-op events (Best Trick, Deathrace, Own the Spot, Spot challenges).
- **Version 3 (Future Scope)**: 3-4 Player Multi-Instance Expansion (2x2 grid or multi-display).
- **Version 4 (Long-Term Vision)**: Splitscreen Online Guest Support (connecting to dedicated servers as Host + Guest pair).

---

## 2. Implementation Status & Thunderstore Plugin Integration

### Thunderstore Mod & ReSkate SDK Architecture
In strict adherence to [`AGENTS.md`](file:///c:/Users/Jacobs-Desktop/OneDrive/Projects/ReSkate%20Mods/Splitscreen/AGENTS.md) (*"The SDK offers general APIs, not modes"*), Splitscreen is packaged and distributed as a **Thunderstore Luau plugin mod** (`Mods/splitscreen/`) powered by ReSkate's general C++ engine building blocks:

```mermaid
flowchart TD
    TS["Thunderstore / r2modman Package<br>(Mods/splitscreen/)"] --> Manifest["manifest.json<br>(Version 1.0.0, Metadata)"]
    TS --> PluginConfig["reskate-plugin.json<br>(Permissions: splitscreen, menu, hud, input)"]
    TS --> MainLua["plugin/main.lua<br>(Luau Menus, Asymmetric UI, HUD Widgets)"]
    
    MainLua -->|"reskate.splitscreen.*"| Bridge["Extension/Plugins/plugin_api_splitscreen.cpp<br>(Sandboxed Luau Plugin API Bridge)"]
    Bridge -->|"C++ Service Interface"| CoreService["Extension/Splitscreen/splitscreen_service.cpp<br>(Process Spawner, Window Tiler, Loopback IPC, Audio Matrix)"]
    CoreService -->|"Win32 & Netcode"| Instances["Multi-Instance Skate.exe Processes<br>(Job Object, SetWindowPos, XInput Hooks, Loopback 127.0.0.1:25200)"]
```

> [!IMPORTANT]
> **Splitscreen Source Rule:** *New splitscreen features go in their own file; `splitscreen_service.cpp` stays a thin facade.* Shared internal declarations live in `Extension/Splitscreen/splitscreen_internal.h` under `namespace dingosdk::splitscreen::detail`.

### Current Status Matrix

| Subsystem | Status | Location / Implementation Details |
|---|---|---|
| **Architecture & Design** | **COMPLETED (53/53 Locked)** | [`SPLITSCREEN_PLAN.md`](file:///c:/Users/Jacobs-Desktop/OneDrive/Projects/ReSkate%20Mods/Splitscreen/SPLITSCREEN_PLAN.md)<br>Multi-instance loopback paradigm fully locked; all 53 design and UX decisions finalized. |
| **Thunderstore Packaging** | **CONFIGURED & READY** | `Mods/splitscreen/manifest.json`, `reskate-plugin.json`<br>Manifest v1.0.0, permissions defined; ready for Thunderstore zip export upon V1 completion. |
| **Plugin API Bridge** | **SKELETON ACTIVE** | `Extension/Plugins/plugin_api_splitscreen.cpp`<br>Luau bindings in place (`enable`, `set_layout`, `spawn_p2`, `teleport_p2_to_p1`, etc.). Ready to rebind to multi-instance backend. |
| **Luau UI & Mod Frontend** | **STRUCTURED** | `Mods/splitscreen/plugin/main.lua`<br>Multiplayer menu tab, layout dropdown, controller assignment. Ready for asymmetric guest view and leaderboard widgets. |
| **Phase 1: Process, Tiling & Multiplayer Menu UI** | **COMPLETED & VERIFIED (Slices 1.1-1.16)** | Core works: spawning, tiling, focus spoofing, dual controllers, background audio/FPS, two-step join, margin backing, big badges, limited guest menus, chat slash commands, granular graphics/AA/upscaling/framerate controls, multi-monitor assignment with display identification, per-monitor HDR, and dynamic "Automatically Optimize" target framerate scaler.<br>`Extension/Splitscreen/` & `Mods/splitscreen/`<br>`CreateProcessW` spawner, Win32 Job Object, `SetWindowPos` borderless tiling, per-instance `XInputGetState` slot hook, and **MULTIPLAYER &rarr; SPLITSCREEN** primary settings menu tab. |
| **Phase 2: Built-In Multiplayer Session Sync & Replication** | **COMPLETED & VERIFIED (Slices 2.1-2.4)** | Built-in ReSkate multiplayer (`session.cpp`, `protocol.cpp`) & Luau `reskate.net`<br>Native loopback host/join, 60Hz skater/trick replication out-of-the-box, safe-ground drop-in via built-in teleport, and zero-C++ IPC via `reskate.net.send`. |
| **Phase 3: Audio Pan Routing** | **IN PROGRESS (Slices 3.1-3.3)** | WASAPI / Frostbite master volume matrix hook<br>Combined stereo mix & Separated binaural L/R earbud split with center-mixed mono music on default device. |
| **Phase 4: Save & Cosmetics Mirroring** | **PLANNED** | Virtual profile file redirect<br>`GuestProfile_<slot>` isolation, automatic Player 1 unlocked cosmetics inheritance, CAS tile with `[R3]` fullscreen maximize. |
| **Phase 5: Gameplay, Menus & Navigation** | **PLANNED** | Asymmetric menu tab, 3D nametags, prompted fast-travel, prop retention, career suppression, corner HUD leaderboard card. |


---

## 3. Implementation Phases & Iterative Work Packages

### Strict Iterative Engineering Methodology
To guarantee maximum stability, ease of debugging, and fast troubleshooting:
1. **Vertical Micro-Slicing**: Every phase is broken into small, sequential **micro-slices**. Workers must change only a limited, discrete number of files/functions at a time.
2. **Compile-Clean Verification Gate**: After every micro-slice, the code must build cleanly under `/W4 /WX` (`dingosdk_runtime` and tests) before proceeding to the next step.
3. **Isolated Testing**: Unit tests in `splitscreen_tests.cpp` are updated incrementally with every slice to lock in data structures before wiring into the game engine.
4. **Step-by-Step In-Game Verification**: Changes are verified one by one inside `Skate.exe` so regressions are pinpointed immediately.

```mermaid
flowchart TD
    Phase1["Phase 1: Process Spawning, Window Tiling & Input Virtualization"] --> Phase2["Phase 2: Local Loopback Session Sync & Skater Replication"]
    Phase2 --> Phase3["Phase 3: Multi-Instance Audio Routing & Pan Isolation"]
    Phase3 --> Phase4["Phase 4: Save Profile & Customization Isolation"]
    Phase4 --> Phase5["Phase 5: Gameplay Systems, Asymmetric Menus & Navigation"]
    Phase5 --> Phase6["Phase 6: Version 2 - Party & Event Integration"]
    Phase6 --> Phase7["Phase 7: Version 3 - 3-4 Player Multi-Instance Expansion"]
    Phase7 --> Phase8["Phase 8: Version 4 - Splitscreen Online Guest Support"]
```

### Phase 1: Process Spawning, Window Tiling, Input Virtualization & Multiplayer Menu UI
- **Goal**: Launch secondary `Skate.exe` instances cleanly, tile them into seamless borderless layouts, isolate physical gamepad inputs with zero bleed, and establish the **MULTIPLAYER &rarr; SPLITSCREEN** native pause menu tab as the primary user configuration interface.
- **Assigned Worker Role**: Process, Input & UI Systems Engineer.
- **Iterative Micro-Slices**:
  - **Slice 1.1: Process Spawner & Win32 Job Object**:
    - Implement `CreateProcessW` launcher for secondary `Skate.exe` instances with fast-boot flags (`-splitscreen-guest -slot 1 -skip-intro -loopback`).
    - Bind child processes to a Win32 Job Object configured with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` (Decision 39).
  - **Slice 1.2: Seamless Window Tiling & Focus Redirection**:
    - Implement `SetWindowPos` borderless positioning for Horizontal (top/bottom), Vertical (left/right), and Multi-Monitor spanning (Decision 1).
    - Native ProtoInput-style fake focus (Decision 61) so the background window renders at full 60+ FPS with audio and no throttling when unfocused (Decision 1). **Done and verified in game.**
  - **Slice 1.3: Per-Instance `XInputGetState` Virtualization**:
    - Implement the C++ XInput virtualization hook: `-pad-slot 0` routes to physical Controller 1, `-pad-slot 1` routes to physical Controller 2, with non-assigned pads reporting disconnected (Decision 4).
  - **Slice 1.4: "Press START on Controller 2 to Join" & Immediate Split**:
    - Monitor Controller 2 in Instance 1; pressing START immediately tiles Window 1, displays a loading banner on Window 2, and boots Instance 2 into the loopback session (guarded by online/mission safety toasts) (Decisions 2, 41).
  - **Slice 1.5: Primary Settings Menu under MULTIPLAYER &rarr; SPLITSCREEN Tab**:
    - Add the **SPLITSCREEN** tab directly into the pause menu's **MULTIPLAYER** hub page (`Extension/UI/Overlay/hub_page.cpp`) as the primary interface for players to configure splitscreen settings.
    - Implement the management console widgets:
      - Master Enable / Disable Splitscreen toggle.
      - Display Layout selector (`Horizontal` / `Vertical` / `Multi-Monitor Fullscreen`).
      - Controller 1 & Controller 2 assignment dropdowns.
      - Spawn Player 2 / Despawn Player 2 lifecycle action buttons.
      - Verbose Logging toggle (`Verbose Diagnostics Logging: ON / OFF`) (Decision 54).
      - Session status, loopback connection status, and controller battery/presence badges (Decisions 27, 30, 36).
    - Wire all UI controls into `splitscreen_service` and the Luau plugin bridge.
  - **Slice 1.6: Subsystem Verbose Logging Architecture**:
    - Implement a centralized `log_verbose(...)` diagnostic pipeline in `Extension/Splitscreen/splitscreen_service.cpp` powered by ReSkate's logging framework (`spdlog`), controlled via `is_verbose_logging()` and `set_verbose_logging(bool)`.
    - Instrument extensive diagnostic logging across all Phase 1 operations: `CreateProcessW` arguments and child PID, Win32 Job Object limits binding, HWND discovery, borderless rect math, `SetWindowPos` return codes, `WM_ACTIVATE` / `WM_KILLFOCUS` background focus events, raw `XInputGetState` packet queries, device slot mapping, and pad connect/disconnect transitions (Decision 54).
    - Establish the logging contract: all subsequent phases (Phases 2–5) must expand this verbose logging framework for their respective domains.
  - **Slice 1.7: Two-Step "Press START to Join" (Decision 55)**: [COMPLETED & VERIFIED]
    - First START on Controller 2 only shows an on-screen prompt (*"Player 2: press START again to join"*) and arms a short confirm window; nothing spawns.
    - A second START within the window spawns P2. The window times out (about 5 s) and the prompt clears; other buttons cancel it. Safety guards (online / mission toasts) run before the prompt is shown. Covered by unit tests in `splitscreen_tests.cpp`.
  - **Slice 1.8: Custom "Splitscreen Graphics" Profile & Dynamic Redirection (Decision 56)**: [COMPLETED & VERIFIED]
    - Isolated profile container (`splitscreen.T`) separated from singleplayer (`skate.T`) via Win32 file redirection hooks in `Extension/Boot/user_data_redirect.cpp`.
    - Auto-swap on splitscreen session start (`spawn_p2`) and auto-restore on splitscreen stop (`despawn_p2`).
    - Dedicated "Edit Splitscreen Graphics" button in P1 splitscreen settings opens an in-overlay editor with Graphics Quality, Performance, and Reset sections, writing directly to `splitscreen.T` without modifying singleplayer gameplay.
    - Real-time disk and IPC sequence synchronization: any setting change saved by P1 live-syncs to P2, which updates in-memory `TierManagerUserSettings` and rebuilds DirectX 12 render pipelines live.
    - Preserves P1's HDR setting and adds an in-game FPS counter toggle across instances.
  - **Slice 1.9: Margin Backing Layer & Taskbar Occlusion (Decision 57)**:
    - A backing layer covers every area of the display not occupied by a game window while splitscreen is active (letterbox / pillarbox margins from aspect preservation, and any uncovered monitor area).
    - Ensure the backing layer and both game viewports render on top of the Windows taskbar (via full monitor `rcMonitor` bounding rects, borderless popup styles, and topmost / foreground z-order management) so the taskbar is completely covered during splitscreen sessions.
  - **Slice 1.10: Player Badges (Decision 58)**:
    - The top-right P1 / P2 badges become larger and show only the number ("1", "2", ...), keeping each player's color.
  - **Slice 1.11: Limited Menus for Non-P1 Players (Decision 59)**:
    - Guests get a reduced pause menu: **Map**, **Splitscreen** (limited guest version), and **Skater Customization** only.
    - The additional settings menu (the one with Quit Game) shows only **Skatepedia** and **Drop Out**.
    - Menu localization (replacing "Quit Game" with "Drop Out" and guest-specific notices) is driven cleanly through the official ReSkate Luau string API (`reskate.strings.set`, permission `"strings"`), avoiding brittle native C++ memory overrides.
  - **Slice 1.12: In-Game Chat Slash Commands & Navigation Shortcuts (Decision 62)**:
    - Register official Luau slash commands via `reskate.chat.command` (permission `"chat.commands"`): `/splitscreen` (or `/ss`) to toggle/open splitscreen options, `/tp` to teleport to partner, and `/dropout` to despawn cleanly.
  - **Slice 1.13: Granular Splitscreen Graphics, AA, Upscaling & Frame Rate Controls (Decision 63)**: [COMPLETED & VERIFIED]
    - Expand the splitscreen graphics menu beyond preset cyclers to provide full granular control over all Frostbite graphics options:
      - Anti-Aliasing mode and quality (TAA, SMAA, FXAA).
      - Upscaling tech (NVIDIA DLSS, AMD FSR, Intel XeSS) with quality presets and dynamic resolution scaling (including minimum scaling threshold slider).
      - Frame Rate management (selectable cap: 30, 60, 120 FPS, or Unlimited, plus VSync modes).
      - All 12 individual visual quality tiers (Mesh, Textures, Shadows, Lighting, Ray-traced GI, Ambient Occlusion, Effects, Post-processing, Motion Blur, Depth of Field).
      - Automatically switches the preset to "Custom" when any individual setting is tuned.
      - Settings write directly to `splitscreen.T` and trigger in-place render pipeline rebuilds via native `TierManager::set_user_setting` without reloading the map or disturbing singleplayer `skate.T`.
  - **Slice 1.14: Multi-Monitor Viewport Assignment & Display Identification (Decision 64)**: [COMPLETED & VERIFIED]
    - Query physical display hardware via Win32 display APIs (`EnumDisplayMonitors`, `GetMonitorInfoW`, `DISPLAY_DEVICEW`, and `QueryDisplayConfig`) to retrieve friendly model names (e.g. "LG UltraGear 27GP850", "DELL U2415").
    - In Multi-Monitor mode, expose dedicated dropdowns in the Splitscreen menu to independently assign Player 1 and Player 2 viewports to specific monitors.
    - Add an "Identify Displays" button that temporarily flashes large, high-contrast identification badges ("Display 1: LG UltraGear", "Display 2: DELL U2415") across each physical monitor for 3 seconds (`reskate.splitscreen.identify_monitors()`).
  - **Slice 1.15: Per-Monitor HDR Configuration & Calibration (Decision 65)**: [COMPLETED & VERIFIED]
    - Support independent HDR enabling and calibration per physical monitor, displaying each monitor's friendly name and Windows HDR capability status (`reskate.splitscreen.is_monitor_windows_hdr_enabled`).
    - Accommodate mixed SDR/HDR dual-display setups (e.g., P1 on an OLED HDR display, P2 on an IPS SDR monitor) with isolated swapchain color spaces and tone mapping curves, preventing color washing or brightness clipping.
    - Synchronize HDR flags into `splitscreen.T` profile containers so both host and guest boot into their correct monitor display color modes.
  - **Slice 1.16: Dynamic "Automatically Optimize" Target Framerate Scaler (Decision 66)**: [COMPLETED & VERIFIED]
    - Add an "Automatically Optimize" toggle with a selectable "Target Framerate" dropdown (`30 FPS`, `60 FPS`, `120 FPS`).
    - Rolling Performance Monitor: Sample actual frame render times and rolling 1% lows across both viewports.
    - Dynamic Heuristic Scaler:
      - When sustained frametimes exceed the target budget (e.g. falling below 95% of target FPS or 1% low stutter), automatically scale down heavy settings (dynamic resolution scale, shadow tier, volumetric lighting, ambient occlusion, post-processing) step-by-step to restore smooth target framerate.
      - When sustained GPU/CPU headroom is detected (>15% frame time buffer for 5+ seconds), gracefully scale fidelity upward toward maximum settings without dipping below the chosen target framerate.
      - Adjustments apply dynamically in-place via `TierManager` and persist to `splitscreen.T`.
- **Verification Gate**: Players can open the pause menu, navigate to **MULTIPLAYER &rarr; SPLITSCREEN**, configure layouts and controllers, toggle Verbose Logging, and spawn/despawn Player 2; extensive diagnostics stream to the console and log file; both game windows tile edge-to-edge with the margins covered; P2 joins only after a second START; all individual graphics, AA, upscaling, and framerate settings can be adjusted and applied live without touching singleplayer settings; in Multi-Monitor mode, P1 and P2 can be assigned to specific monitors via dropdowns showing real display names, and clicking "Identify Displays" flashes clear labels on each monitor; HDR can be enabled independently per monitor; enabling "Automatically Optimize" dynamically steps settings to maintain a locked 30, 60, or 120 FPS target; badges read as large "1" / "2"; Player 2's menus are limited as in Decision 59; `/ss`, `/tp`, and `/dropout` work in chat; Controller 1 drives only Instance 1; Controller 2 drives only Instance 2; Alt-F4 on Host terminates both cleanly.

---

### Phase 2: Built-In Multiplayer Session Sync & Skater Replication [COMPLETED & VERIFIED]
- **Goal**: Connect instances using ReSkate's built-in multiplayer subsystem so both skaters skate together in the same world out-of-the-box, with cross-instance control routed via `reskate.net` (zero custom C++ netcode).
- **Assigned Worker Role**: Networking & Replication Engineer.
- **Iterative Micro-Slices**:
  - **Slice 2.1: Built-In Session Hosting & Loopback Auto-Join (Decision 3)**:
    - Host (Instance 1) initializes a local session using ReSkate's built-in multiplayer hosting (`host 25200` / native session command).
    - Guest (Instance 2) boots and automatically connects to the host via ReSkate's native join (`join 127.0.0.1:25200` / loopback invite) with 0ms local latency.
  - **Slice 2.2: Native Skater Replication & World Parity (Decision 3)**:
    - Maximize reliance on ReSkate's built-in multiplayer netcode: 60Hz skeleton bone transforms, velocities, board graphics, grip tape, trick feed toasts, and 3D nametags replicate out-of-the-box with zero custom C++ replication code.
    - Verify identical physics interactions, trick scoring, and bail recovery across both instances without engine divergence.
  - **Slice 2.3: Native Party Fast-Travel & Safe Ground Placement (Decisions 10, 44)**:
    - Leverage ReSkate's native party travel architecture to ensure all instances transition together when fast-traveling across districts or reloading maps.
    - Safe Initial Placement: On session join, secondary instances use ReSkate's built-in player teleportation (`tp` / `host_teleport`) to spawn Player 2 2m to the side of Player 1 on safe ground (falling back to Player 1's Session Marker if moving fast, in air, or ragdolled).
  - **Slice 2.4: Cross-Instance IPC via Built-In `reskate.net` (Decision 37)**:
    - Eliminate custom C++ network packet opcodes in `protocol.cpp` to keep the ReSkate PR minimal.
    - Route all splitscreen control signals (window tiling layout updates, audio mode sync, graphics profile live-sync, guest dropout requests) through ReSkate's built-in Luau messaging API (`reskate.net.send("all", ...)` / `reskate.on("message", ...)`) under permission `"net.session"`.
    - Expand verbose logging: Output loopback session connection events, player joined/left telemetry, and JSON/structured message payloads transmitted over `reskate.net` (Decision 54).
- **Verification Gate**: Both instances connect via ReSkate's built-in multiplayer session; skaters replicate at 60Hz with board graphics, animations, and trick broadcasts; fast-travel transitions both instances; splitscreen layout and state sync across instances via `reskate.net.send` without any custom C++ packet opcodes; 0ms loopback ping.

---

### Phase 3: Multi-Instance Audio Routing & Pan Isolation
- **Goal**: Support Combined Audio (stereo mix) and Separated Audio (L/R earbud split).
- **Assigned Worker Role**: Audio Engineer.
- **Iterative Micro-Slices**:
  - **Slice 3.1: Combined Audio Verification**:
    - Verify that Windows naturally mixes both instances into a unified stereo soundscape with zero phase cancellation (Decision 7).
  - **Slice 3.2: Separated Audio Master Channel Matrix**:
    - Implement the WASAPI / FMOD pan hook: Instance 1 sets Left = `1.0`, Right = `0.0`; Instance 2 sets Left = `0.0`, Right = `1.0`. Support L/R channel flip (Decision 7).
    - Expand verbose logging: Output audio endpoint device discovery, master volume matrix coefficients, FMOD pan multipliers, and center-mix music levels (Decision 54).
  - **Slice 3.3: Center-Mixed Soundtrack Music**:
    - Downmix in-game soundtrack music to mono across both channels at balanced volume so both players hear music while skate SFX stay strictly separated (Decision 7).
- **Verification Gate**: Player 1 controls audio mode in menu; Combined mode sounds full stereo; Separated mode isolates P1 to Left ear and P2 to Right ear.

---

### Phase 4: Save Profile & Customization Isolation
- **Goal**: Guarantee zero save-file sharing violations and allow persistent guest skater customization with full cosmetic parity.
- **Assigned Worker Role**: File Systems & Profile Engineer.
- **Iterative Micro-Slices**:
  - **Slice 4.1: Virtual Guest Profile Redirect**:
    - Intercept save file queries in secondary instances, redirecting reads/writes to `%APPDATA%/ReSkate/Splitscreen/GuestProfile_<slot>/` (Decision 38).
    - Expand verbose logging: Output file path redirect queries (`GuestProfile_<slot>`), save file read/write operations, cosmetic catalog cloning steps, entitlement bitfield mirroring, and CAS menu state transitions (Decision 54).
  - **Slice 4.2: Shared Cosmetic & Unlocked Inventory Mirroring**:
    - Clone Player 1's unlocked cosmetic flags / inventory catalog into the guest profile on boot so all players share P1's unlocked gear (Decision 40).
  - **Slice 4.3: Traditional Customization Page Linkage & Viewport Scaling**:
    - Allow secondary instances to enter the traditional skater customization page (Edit Skater / CAS) directly within their half-screen tile, with an optional fullscreen maximize toggle via `[R3]`, and save their outfit and board persistently (Decisions 6, 45).
- **Verification Gate**: Both instances auto-save simultaneously without Windows file-sharing errors; Player 2 has access to all Player 1 cosmetics in CAS; Player 2's custom outfit persists across restarts.

---

### Phase 5: Gameplay Systems, Asymmetric Menus & Navigation
- **Goal**: Polish the user experience with asymmetric menus, in-world tracking, session records, collision toggles, and safe sandbox guards.
- **Assigned Worker Role**: UI & Gameplay Systems Engineer.
- **Iterative Micro-Slices**:
  - **Slice 5.1: Asymmetric Splitscreen Tab & Session Guards**:
    - Extend the **MULTIPLAYER &rarr; SPLITSCREEN** tab built in Phase 1 with asymmetric permissions: Host (Player 1) retains full management console authority (audio routing, divider, traffic, quality); Guests (Players 2-4) see personal session actions (Teleport to P1, Drop Out, Player Settings [Stance/Invert/Rumble], UI Scale) in accordance with Decision 36 and the limited non-P1 pause menu rules established in Slice 1.11 / Decision 59 (Map, Splitscreen, Skater Customization, Skatepedia, and Drop Out only).
    - Suppress open-world singleplayer career mission markers and story cutscene triggers (Decision 48).
    - Lock online matchmaking and reject incoming Steam friend game invites with a toast notice while splitscreen is active (Decision 49).
    - Handle gamepad disconnects with indefinite viewport warning banner and host dismiss authority (Decision 47).
    - Expand verbose logging: Output asymmetric menu permission checks, in-world waypoint tracking broadcasts, Havok skater collision filter modifications, collaborative prop budget mutations, traffic slider changes, and session leaderboard record events (Decision 54).
  - **Slice 5.2: In-World Navigation, Fixed Identity & Prompted Fast-Travel**:
    - Render fixed `Player 1` (Cyan) and `Player 2` (Orange) 3D overhead nametags and off-screen edge chevrons (Decisions 15, 51).
    - Add dual color-coded map pins (Cyan for P1, Orange for P2) (Decision 32).
    - Implement prompted co-op fast-travel (*"Player X is fast traveling to [Spot]. Hold A to join / B to stay"*) via IPC (Decision 43).
  - **Slice 5.3: Session Highs Leaderboard, Reset Action & Replay Scrubbing**:
    - Build real-time corner HUD leaderboard card (Best Single Trick, Highest Combo Line, Total Points, and HOM score) with menu toggle `Session Leaderboard: ON / OFF` (Decisions 23, 50).
    - Add **"Reset Session Records"** button in Player 1's splitscreen tab for instant spot competitions (Decision 52).
    - Enable independent viewport Replay Editor scrubbing without pausing the loopback world (Decisions 13, 42).
  - **Slice 5.4: Skater Collision, Prop Retention & World Traffic**:
    - Enable physical Havok collision by default with a `Skater Collision: ON / OFF` toggle (Decision 11).
    - Automatically retain and transfer ownership of Player 2's placed props to Player 1 upon guest dropout (Decisions 17, 46).
    - Wire the `World Traffic Density: High/Normal/Low/Off` slider (Decision 26).
  - **Slice 5.5: Automated Pure-Logic Unit Test Suite**:
    - Expand `Extension/Splitscreen/Test/splitscreen_tests.cpp` to cover window layout math, IPC packet serialization, and channel matrices (Decision 35).
- **Verification Gate**: Menus, waypoints, session leaderboards, collision, and props behave robustly with zero regressions; unit test suite passes under `/W4 /WX`.

---

### Phase 6: Version 2 - Party & Full Native Event Suite
- **Goal**: Treat local players as full party members participating in competitive and cooperative events.
- **Assigned Worker Role**: Multiplayer & Event Systems Architect.
- **Key Tasks**:
  1. Wire loopback instances into game event managers (Decision 20).
  2. Support the full native event suite: Best Trick / Jam, Own the Spot (OTS), Deathrace, Game of S.K.A.T.E., Hall of Meat Battles, 1-Up, Domination, and Co-Op Milestones (Decision 20).
- **Verification**: Both players can enter any event lobby together locally and compete for scores, times, and spot ownership with unified event rules.

---

### Phase 7: Version 3 - 3-4 Player Expansion
- **Goal**: Expand splitscreen from 2 players to 3-4 players.
- **Key Tasks**:
  1. Implement 3-player (T-split) and 4-player (2x2 quadrant) viewport mathematics and window positioning (Decision 9).
  2. Extend XInput virtualization hooks to pads 2 and 3.
  3. Expand HUD scaling and 4-way audio channel matrix routing.

---

### Phase 8: Version 4 - Splitscreen Online Guest Support
- **Goal**: Connect to ReSkate dedicated servers as a "Host + Local Guest" pair over a single client connection (Decision 22).

---

## 4. Architectural Decisions & Q&A Log

### Decision 1: Multi-Instance Window Presentation & Multi-Monitor Support
- **Seamless Borderless Tiling (Single Display)**:
  - Both game windows are automatically set to borderless and positioned edge-to-edge via `SetWindowPos`:
    - **Horizontal Split**: Window 1 spans top half `(0, 0, W, H/2)`, Window 2 spans bottom half `(0, H/2, W, H/2)`.
    - **Vertical Split**: Window 1 spans left half `(0, 0, W/2, H)`, Window 2 spans right half `(W/2, 0, W/2, H)`.
  - Preserves Direct3D 11/12 swapchain flip-model presentation, eliminates DWM composition tearing, and maintains locked 60+ FPS.
- **Multi-Monitor Spanning Option**:
  - If 2+ monitors are detected, the player can choose **Multi-Monitor Mode** in the Splitscreen menu:
    - Window 1 moves fullscreen borderless to Monitor 1.
    - Window 2 moves fullscreen borderless to Monitor 2.
    - Delivers full-screen, uncompromised dual-display couch co-op.
- **Background Execution & Simultaneous Gamepad Polling**:
  - ReSkate fakes focus natively, modelled on ProtoInput, so both instances keep rendering at full framerate, playing audio and polling their own gamepads while "unfocused". See Decision 61 for the mechanism (focus hooks, WndProc filter, focus pulse, Present override).

### Decision 2: In-Game Spawning & "Press START on Controller 2 to Join"
- **Dual Spawning Triggers**:
  1. **Menu Trigger**: Navigating to **MULTIPLAYER &rarr; SPLITSCREEN** and clicking **"Spawn Player 2"**.
  2. **Controller 2 "Press START to Join" Trigger**: While Player 1 is skating in singleplayer freeskate, pressing **START** on an active physical Controller 2 shows a "press START again to join" prompt; a second press (Decision 55) boots Instance 2, tiles the screen, and joins the session.
- **Safety Guards & Notifications**:
  - If Controller 2 presses START while Player 1 is in an **online multiplayer session** or currently inside a **career story mission / challenge**:
    - Suppress instance spawning.
    - Display an in-game toast notice: *"Splitscreen can only be initiated in singleplayer freeskate."*
- **Process Orchestration**:
  - Instance 1 spawns Instance 2 via Win32 `CreateProcessW` passing fast-boot flags (`-splitscreen-guest -slot 1 -skip-intro -loopback`).
  - Clicking **"Despawn Player 2"** or P2 selecting **"Drop Out"** sends a clean IPC shutdown signal to terminate Instance 2 and restore Window 1 to full screen.

### Decision 3: Built-In Multiplayer Session Sync (`127.0.0.1:25200`)
- **Maximize Built-In Multiplayer Netcode**:
  - Rather than inventing custom sockets, transports, or synchronization threads, Splitscreen fully leverages ReSkate's tested built-in multiplayer system (`Extension/Multiplayer/`).
  - When splitscreen is triggered, Instance 1 starts a local host session using ReSkate's native multiplayer host command (`host 25200`).
  - Instance 2 boots and immediately connects using ReSkate's native join command (`join 127.0.0.1:25200`) with 0ms local loopback latency.
- **Native Skater & World Replication Out-of-the-Box**:
  - Leverages ReSkate's existing multiplayer netcode with zero custom C++ replication code:
    - Skater positions, linear/angular velocity, bone transforms, and stances stream smoothly at 60Hz.
    - Skateboard visual graphics, grip tape, and trick animations replicate natively.
    - 3D overhead nametags, distance tags, and player compass points appear naturally.
    - Park editor objects and prop droppers replicate across players via ReSkate's `network_object_runtime.cpp`.
- **Direct Foundation for Future Competitive Modes**:
  - Because both instances are already full network participants in ReSkate's multiplayer subsystem, competitive events (Best Trick, Deathrace, Spot battles) and party fast-travel work directly with existing multiplayer event state machines.


### Decision 4: Per-Instance XInput Slot Virtualization Hook
- **Pure Input Isolation**:
  - Each `Skate.exe` instance is assigned a dedicated physical gamepad slot via command-line argument (Instance 1 = `-pad-slot 0`, Instance 2 = `-pad-slot 1`).
  - ReSkate intercepts `XInputGetState` and `XInputSetState`:
    - When Instance 2's engine queries Pad 0, ReSkate transparently polls **physical XInput user index 1** (Controller 2).
    - Other pad slots (1, 2, 3) return `ERROR_DEVICE_NOT_CONNECTED`.
- **Absolute Elimination of Input Bleed**:
  - Each instance's internal engine code operates under stock single-player assumptions, eliminating the previous Frostbite `PadManager` race conditions, stick drift bleed, and action buffer conflicts.

### Decision 5: Session Markers, Respawns & Bail Behavior
- **Fully Independent Session Markers**:
  - Each player tracks their own private session marker transform (position & orientation) in memory.
  - Controls match Skate's native scheme: **Tap D-Pad Up** resets to marker; **Hold D-Pad Up** sets a new session marker.
  - Player 1 controller inputs manipulate P1 marker; Player 2 controller inputs manipulate P2 marker.
- **Isolated Bail & Out-of-Bounds Respawns**:
  - If a player bails, falls into water, or crosses an out-of-bounds reset boundary, only that specific player respawns at their marker. The other player continues skating completely uninterrupted.
- **Teleport to Partner Shortcut**:
  - Retain a quick "Teleport to Partner" action (in the splitscreen overlay menu and/or a controller shortcut) to allow instant regrouping.


### Decision 5B: HUD, Trick Feedback & Pause Behavior
- **Dual Viewport HUDs (Anchored & Scaled)**:
  - Each viewport displays its own trick feedback notifications, trick score, multiplier, and stance indicators anchored within that player's screen half.
  - **Per-Player UI Settings**: Provide menu toggles and scale sliders in the splitscreen menu so Player 1 and Player 2 can independently toggle or scale their UI.
- **Live / Non-Blocking Pause Menu (V2-Ready)**:
  - Pressing Start / Menu opens the overlay without pausing world physics or interrupting the other player (identical to online multiplayer session mechanics).

### Decision 6: Skater Appearance via Traditional Customization Page (CAS)
- **Native Skater Customization Page Integration**:
  - Cosmetic alterations, clothing, decks, and gear are customized directly through the game's **traditional skater customization page** (Edit Skater / CAS) inside each player's respective instance window.
  - Secondary guest instances inherit Player 1's unlocked cosmetics catalog upon launch and save their outfits persistently to `%APPDATA%/ReSkate/Splitscreen/GuestProfile_<slot>/` (Decisions 38, 40).
- **Fullscreen CAS Maximize Toggle (`[R3]`)**:
  - Players can press Right Stick Click (`[R3]`) while in CAS to temporarily expand their window to fullscreen for precise styling and sticker placement (Decision 45).


### Decision 7: Multi-Instance Audio Routing (WASAPI / FMOD Channel Matrix)
- **Audio Modes in Splitscreen Menu (Host Authority - Player 1 Only)**:
  - Audio modes and channel routing can **only be configured by Player 1**.
  1. **Combined Audio (Default)**: Windows naturally mixes both `Skate.exe` processes simultaneously across stereo speakers with zero performance overhead.
  2. **Separated Audio (Binaural / Earbud Split)**: Isolates each process's entire audio feed into a single stereo channel via WASAPI master volume matrix / FMOD pan hook:
     - **Instance 1**: Master Left = `1.0`, Right = `0.0`.
     - **Instance 2**: Master Left = `0.0`, Right = `1.0`.
- **Automatic Channel Mapping Logic**:
  - **Vertical Split (Left / Right)**: Instance on the left viewport routes to the **Left channel**; instance on the right viewport routes to the **Right channel**.
  - **Horizontal Split (Top / Bottom)**: Defaults to **Instance 1 = Left channel**, **Instance 2 = Right channel**.
- **Channel Invert & Override (P1 Only)**:
  - Player 1 can manually flip the L/R channel assignments at any time.
- **Center-Mixed Music**:
  - In Separated Audio mode, in-game soundtrack music is downmixed and routed equally across both channels so both players hear background music while their skate SFX stay strictly separated.



### Decision 8: Architectural Bridge to Version 2 (Loopback Network Participant)
- **Native Loopback Network Identity**:
  - Secondary instances connect over local loopback (`127.0.0.1:25200`) as full ReSkate network participants, leveraging ReSkate's existing `NativeSkater` / `NetworkPlayer` structures.
- **Unified Event Coordination**:
  - All trick detections, score tallies, bails, and session events are synchronized across loopback.
  - **Role in Version 1**: Feeds the independent viewport HUDs, trick logs, and local session leaderboard.
  - **Role in Version 2**: Plugs directly into competitive/co-op event state machines (Deathrace checkpoints, Best Trick jams, Spot battle timers) without restructuring player entity management.

### Decision 9: Scalable 4-Slot Architecture for Future Version 3 (3-4 Players)
- **Version 1 Scope**: UI, viewport rendering, and gameplay strictly capped at **2 players** (Horizontal Top/Bottom or Vertical Left/Right).
- **Backend Array Scalability**: The underlying C++ structures (`PlayerSlot[4]`, pad routing loops `0..3`, entity tracking, and preset allocator) will be indexed up to 4 slots rather than hardcoded with singular `p2` variables. This ensures the future Version 3 expansion (3-player T-split, 4-player 2x2 grid) can be layered on without refactoring the foundational architecture.

### Decision 10: World Map Fast-Travel & Co-Op Travel Confirmation Prompt
- **Prompted Co-Op Fast-Travel**:
  - When either player fast-travels to a new district or landmark via the in-game world map, an IPC signal (`SPLITSCREEN_MSG_FAST_TRAVEL`) displays a 5-second non-blocking prompt on their partner's viewport:
    *"Player X is fast traveling to [District/Spot]. Hold A to join / B to stay"*.
  - **If Accepted (Hold A)**: The partner is automatically fast-traveled along and spawned side-by-side with the initiating player at the destination.
  - **If Declined or Ignored (Hold B or Timeout)**: The partner remains in their current location, allowing independent roaming across San Vansterdam.
- **Persistent State Across World Transitions & Safe Teleportation**:
  - Each player's active preset, outfit, and pad assignments persist flawlessly across all world and district transitions.
  - Teleporting partner to player (`teleport_p2_to_p1()`) leverages upstream ReSkate's hardened teleportation pipeline (commit `8abae32`), ensuring moves succeed immediately even if either skater is mid-bail or on locked placement surfaces.

### Decision 11: Skater-to-Skater Physical Collision & Ghosting
- **Default Physical Collision**:
  - By default, Player 1 and Player 2 physically interact and collide with one another in Havok physics (can bump, knock each other over on high-speed impact, or ollie over boards).
- **Ghosting Menu Toggle**:
  - Provide a toggle in the splitscreen menu (`Skater Collision: ON / OFF`) allowing players to disable inter-player collision filters. When OFF, skaters pass directly through each other without causing bails or knockbacks.

### Decision 12: Gamepad Disconnect & Hot-Plugging Handling
- **Viewport-Isolated Warning Banner**:
  - If a controller disconnects mid-skate, zero out its input buffer (causing the skater to safely coast to a stop/idle stance).
  - Display a prominent overlay warning banner over only the disconnected player's viewport: *"Player X: Controller Disconnected - Reconnect to Resume"*.
  - The connected player continues skating completely uninterrupted.
- **Indefinite Hold & Host Dismiss Authority**:
  - The disconnect banner remains indefinitely without an aggressive timeout, allowing players to swap batteries or connect a USB cable without losing session progress.
  - Player 1 can dismiss the disconnected player at any time via **MULTIPLAYER &rarr; SPLITSCREEN &rarr; Despawn Player 2** to cleanly shut down Instance 2 and return to fullscreen (Decision 47).
- **Automatic Re-Acquisition**:
  - When the controller powers back on / reconnects, [`configure_pad_slots`](file:///c:/Users/Jacobs-Desktop/OneDrive/Projects/ReSkate%20Mods/Splitscreen/Extension/Splitscreen/splitscreen_service.cpp) automatically re-binds the device to that player's slot and clears the warning banner immediately.

### Decision 13: Replay Editor & Photo Mode in Multi-Instance Splitscreen
- **Independent Viewport Replay (Non-Blocking)**:
  - When either player opens the Replay Editor or Photo Mode, only *their* window enters the replay timeline; world simulation in loopback does not pause, and the other player continues skating uninterrupted in real-time.
  - Because ReSkate synchronizes both skaters across the local loopback network, each instance's local circular replay buffer naturally records all nearby skaters.
  - This allows either skater to scrub recent gameplay, place custom keyframe camera angles, and film doubles lines of their partner without interrupting their partner's run.
- **Isolated Viewport Presentation**:
  - The Replay Editor operates directly inside that player's existing tiled half-screen (or dedicated fullscreen on multi-monitor setups) without resizing the other player's window.

### Decision 14: Per-Player Profile Options & Isolated Profile Storage
- **Per-Process Profile Isolation**:
  - In the multi-instance architecture, secondary instances operate in their own process space and redirect save/profile queries to `%APPDATA%/ReSkate/Splitscreen/GuestProfile_<slot>/` (Decision 38).
  - Eliminates the need for single-process `get_profile_option` memory hooking and completely prevents out-of-bounds array access.
- **Independent Controls & Preferences Submenu**:
  - Each player can independently configure their preferences inside their instance or via the splitscreen panel:
    - **Stance**: Regular vs. Goofy.
    - **Camera Axis**: Normal vs. Inverted Y / Inverted X look.
    - **Camera Angle**: Low vs. High camera framing.
    - **Vibration / Rumble**: Enable or disable independent controller haptics.

### Decision 15: In-World Identification & Navigation (ReSkate Multiplayer Standard)
- **Shared Architecture with ReSkate Multiplayer**:
  - Re-use ReSkate's existing multiplayer nametag and beacon rendering pipeline (`Extension/Multiplayer/`) to ensure visual and aesthetic consistency.
- **Fixed `Player 1` & `Player 2` Identity System**:
  - Skaters are strictly identified as **`Player 1`** (Cyan) and **`Player 2`** (Orange) across all 3D overhead nametags, waypoints, trick feeds, and leaderboard records (Decision 51).
- **In-View 3D Overhead Badges**:
  - Render an overhead badge above the other player's head (e.g. `P1` in cyan, `P2` in orange) showing distance in meters (e.g. `P2 • 28m`).
  - Automatically fades out when skaters are in immediate proximity (&lt; 3m) to prevent visual obstruction during doubles tricks.
- **Off-Screen Edge Chevrons**:
  - When the partner skater is outside the active viewport's frustum, render a directional edge chevron along the screen border indicating their off-screen direction.
- **Display Toggle**:
  - Menu toggle in splitscreen display settings: `Partner Markers: ON / OFF`.

### Decision 16: Background Soundtrack in Separated Audio Mode
- **Dual-Channel Center-Mix for Music**:
  - When Separated Audio (L/R earbud split) is enabled, background soundtrack music (licensed tracks, EA radio, in-world boomboxes, and music helpers) is downmixed to mono and played into **both channels simultaneously**.
- **Isolated Gameplay SFX**:
  - Only localized gameplay sound effects (board pops, grinds, landing thuds, wind rush, bail impacts, and environmental world audio) are panned strictly to each player's assigned ear.
  - Allows both players to share the music soundtrack while keeping their skate audio completely isolated.

### Decision 17: World Object Dropper & Collaborative Spot Building
- **Shared Interactive Prop Environment**:
  - Both players operate in the same physical collision world; any prop (ramp, rail, kicker, obstacle) placed by one player is immediately visible, physical, and skateable for the other.
- **Collaborative Spot Creation**:
  - Either player can open their prop menu/dropper and spawn objects from the shared session prop budget.
  - Both players can nudge, reposition, or delete placed props, enabling collaborative spot building lines.
- **Dropout Prop Retention & Ownership Transfer**:
  - When Player 2 drops out, all props placed by Player 2 remain in the world. Ownership is seamlessly transferred to Player 1, who can continue skating, moving, or deleting them without losing custom spot creations (Decision 46).

### Decision 18: Controller Vibration & Haptic Isolation
- **Per-Slot XInput Haptic Hooking**:
  - Intercept and virtualize `XInputSetState` and the engine's internal force-feedback triggers.
  - Player 1 impacts, pops, grinds, and bails route rumble exclusively to **Gamepad 1**.
  - Player 2 impacts, pops, grinds, and bails route rumble exclusively to **Gamepad 2**.
  - **Zero Rumble Bleed**: Neither player's controller ever vibrates from their partner's actions.
  - Independent vibration toggle per player in the "Player Settings" submenu.

### Decision 19: Strict Real-Time Ragdolls & Bail Timescale Suppression
- **Suppress Engine Timescale Alterations**:
  - Suppress singleplayer global `timeScale` slowdown triggers during bail sequences while splitscreen is active.
  - Bails, ragdoll impacts, board pinwheels, and tumbles execute at **100% normal real-time speed** (mirroring Skate's online multiplayer behavior).
- **Viewport-Confined Ragdoll Camera**:
  - The failing player's camera follows their ragdoll body within their own viewport.
  - The other player continues skating completely uninterrupted at normal game speed with zero physics hiccups or timing stutters.

### Decision 20: Version 2 Event Suite & Telemetry Contracts
- **Full Native Event Suite Target**:
  - Version 2 will support the complete roster of competitive and cooperative event modes:
    - **Best Trick / Jam**: Timed runs, highest single trick or run score.
    - **Own the Spot (OTS)**: Spot domination and point thresholds.
    - **Deathrace**: Downhill checkpoint racing through traffic and city streets.
    - **Game of S.K.A.T.E.**: Turn-based trick matching with letter tracking.
    - **Hall of Meat Battles**: Body velocity, trajectory distance, and bone break scores.
    - **1-Up & Domination**: Area/spot capture rounds.
    - **Co-Op Milestones**: Shared team objective challenges.
- **Underlying Telemetry Requirements for Version 1**:
  - The `LocalPartyManager` established in Phase 1-3 will structure trick registration, bail telemetry (impact velocity, bone break events), and spatial checkpoint triggers so Phase 5 can plug into this full suite without entity refactoring.

### Decision 21: Rendering Performance Scaling & Ultra-Wide Display Support
- **Splitscreen Quality Profile Toggle** *(superseded by Decision 56: toggle plus preset dropdown)*:
  - Provide a graphics setting in the splitscreen menu: `Splitscreen Quality: Native / Optimized`.
  - **Native**: Renders all viewports using full game visual settings.
  - **Optimized**: Slightly dials back dynamic shadow cascade distance and screen-space reflection resolution in secondary viewport passes, preserving rock-solid 60+ FPS on mid-range hardware during dual scene rendering.
- **Dynamic Aspect Ratio & FOV Adjustment (Ultra-Wide Ready)**:
  - Viewports dynamically compute their target aspect ratio from the exact allocated pixel dimensions `(width, height)`.
  - Automatically scales vertical/horizontal camera FOV to eliminate distortion, squishing, or stretching across all display types:
    - Standard 16:9 displays.
    - 21:9 and 32:9 Super Ultra-Wide monitors.
    - Dual-monitor borderless setups (e.g. 3840x1080), where a vertical split cleanly delivers two full 16:9 monitor viewports.

### Decision 22: Online / Dedicated Server Isolation & Lock (Versions 1-3)
- **Hard Lock on Online Browsing & Server Joins**:
  - While splitscreen is active, ReSkate locks and disables online matchmaking and server browser actions:
    - In **MULTIPLAYER**, the **Server Browser** and **Quick Match** tabs display an informational badge: *"Offline splitscreen active. Despawn Player 2 to join online servers"*.
    - Incoming Steam friend game invites display a non-disruptive toast notice: *"Cannot join online lobby while splitscreen is active"*.
  - Completely prevents accidental session destruction and protects online multiplayer netcode (Decision 49).
- **Protocol Forward-Compatibility for Version 4 (Online Guest Mode)**:
  - Structure `LocalPartyManager` and skater network serialization packets so that Version 4 can multiplex secondary local player telemetry over a single network socket, allowing a couch pair (`[Name]` and `[Name](2)`) to join ReSkate dedicated servers together.

### Decision 23: Open-World Free Skate Session Leaderboard & Hall of Meat Integration
- **Compact Corner HUD Leaderboard Card**:
  - In addition to isolated real-time trick HUDs, render a sleek, semi-transparent leaderboard card in the top corner (or divider line) tracking:
    - **Best Single Trick**: Score + trick name (e.g. *P1: 360 Flip Crooked Grind — 1,420 pts*).
    - **Highest Combo Line**: Peak combo string score of the session.
    - **Session Total Score**: Running cumulative points for each skater.
  - Subtly flashes when a skater sets a new session record.
- **Menu Toggle (`Session Leaderboard: ON / OFF`)**:
  - Can be toggled on or off at any time in **MULTIPLAYER &rarr; SPLITSCREEN** settings (Decision 50).
- **Hall of Meat (HOM) Mod Integration**:
  - If the Hall of Meat mod is detected/installed, dynamically append a **"Highest Hall of Meat Score"** entry to the session records, tracking peak bail injury points and broken bones for each player.
- **Persistent Across Respawns & Manual Reset Action**:
  - Session high scores persist across marker drops and bails, resetting when restarting the game, reloading the map, or when Player 1 clicks **"Reset Session Records"** in the splitscreen menu tab to start a fresh competition at a new spot (Decisions 23, 52).

### Decision 24: Screen Divider Styling & Layout Flipping Control
- **Customizable Screen Divider Options**:
  - Provide a styling dropdown in the splitscreen display menu:
    - **Standard (Default)**: 3px dark line with a subtle 2px accent shadow.
    - **Thin / Minimal**: 1px crisp separation line.
    - **Hidden / Borderless**: 0px border (seamless edge-to-edge rendering, ideal for dual-monitor and ultra-wide displays).
- **Menu-Governed Layout Switching**:
  - Flipping between Horizontal and Vertical layouts is strictly managed through the pause / splitscreen menu.
  - No gamepad hotkey combo is mapped for layout switching, preventing accidental screen flips during complex stick/button trick inputs.

### Decision 25: Career Missions & Scripted Story Suppression in Splitscreen
- **Suppression of Story Cutscenes & Career Triggers**:
  - While splitscreen is active, open-world singleplayer career mission triggers, film challenges, and NPC story dialogue rings are suppressed and hidden across San Vansterdam.
  - Prevents accidental mission popups or camera takeovers during doubles lines, trick jams, and spot hunting, ensuring a pure, uninterrupted co-op freeskate sandbox (Decision 48).
- **Career Challenge Isolation**:
  - Players wanting to play singleplayer career story challenges must despawn the splitscreen guest first (or launch from singleplayer), keeping splitscreen dedicated to freeskate and upcoming V2 party events.

### Decision 26: World Traffic, Pedestrians & AI Density Slider
- **Active Living World for Both Viewports**:
  - Pedestrians, moving traffic cars, city buses, and roaming AI skaters remain active around both players.
  - Physical vehicle collisions and traffic bails execute normally for either skater upon impact.
- **Adjustable Traffic Density Slider**:
  - Provide a slider in the splitscreen settings menu:
    `World Traffic Density: High (Default) / Normal / Low / Off`.
  - Enables players with budget or mid-range CPUs to scale down AI traffic simulation and pathfinding load during dual-viewport open-world sessions without sacrificing core skater physics.

### Decision 27: Primary UI in Luau Plugin Mod & Standalone Packaging
- **Plugin UI Panel via `reskate.menu.panel`**:
  - In strict compliance with `AGENTS.md` ("The SDK offers general APIs, not modes. No C++ that knows one particular game mode, menu or feature that a plugin could provide"), all user-facing splitscreen controls, routing, and settings live in the Thunderstore plugin mod (`Mods/splitscreen/plugin/main.lua`).
  - The mod registers its management panel via `reskate.menu.panel("Splitscreen", ...)` and draws screen dividers and viewport indicators via `reskate.on("draw", ...)`.
  - The C++ engine layer provides only sandboxed general building blocks (`reskate.splitscreen.*` via `Extension/Plugins/plugin_api_splitscreen.cpp`).
  - When the splitscreen plugin is loaded, the splitscreen panel presents the management console:
    - Interactive controller connection status cards (P1, P2, P3, P4).
    - Enable / Disable Splitscreen toggle.
    - Screen Layout selector (Horizontal Top/Bottom vs. Vertical Left/Right).
    - Player 2 actions (Spawn, Respawn, Teleport to P1, Despawn).
    - "Player Settings" submenu (independent Stance, Invert Y/X, Camera Angle, and Rumble toggles per player).
    - Audio Routing (Combined Audio vs. Separated L/R Earbud split with swap toggle).
    - Skater Collision toggle (Physical vs. Ghosting).
    - World Traffic Density slider (High / Normal / Low / Off).
    - Graphics Quality profile toggle (Native / Optimized).
    - Screen Divider styling (Standard, Thin, Hidden/Borderless).
- **Thunderstore Plugin Packaging**:
  - Packaged as a standalone Thunderstore mod in `Mods/splitscreen/`:
    - `manifest.json`, `reskate-plugin.json`, `icon.png`, `README.md`, and Luau scripts.
    - Users download, update, enable, or disable it via ReSkateLauncher's built-in Thunderstore browser.
  - When disabled in the launcher, the plugin is completely inactive, and single-player runs with zero overhead.

### Decision 28: Global Persistent Storage in AppData (Update-Proof Profiles & Config)
- **Persistent Path**:
  - Store all persistent configuration, isolated guest profiles, and player preferences in `%APPDATA%/ReSkate/Splitscreen/` (e.g. `GuestProfile_<slot>/` and `settings.json`).
- **Survives Thunderstore Mod Updates**:
  - Storing user data in AppData ensures that updating or reinstalling the splitscreen plugin via the Thunderstore launcher never wipes the user's custom skater outfits, settings, or control configurations.

### Decision 29: Plugin Unload Teardown Lifecycle & Gamepad Diagnostics Card
- **Graceful Hot-Reload & Unload Teardown**:
  - Hook `reskate.on("unload")` in the plugin mod to trigger native C++ cleanup whenever the mod is disabled or reloaded:
    - Automatically terminates secondary child instances cleanly and closes Win32 process/thread handles.
    - Restores the primary host window (Window 1) back to its original fullscreen placement with zero lingering processes or memory leaks.
- **Interactive Gamepad Hardware Diagnostics Card**:
  - At the top of the splitscreen menu panel, display real-time visual hardware status for all 4 XInput controller slots:
    - Visual indicators (Green Checkmark for Connected, Red X for Disconnected).
    - Clear user guidance: *"Connect a 2nd controller to enable splitscreen"*.
    - Prevents enabling splitscreen or spawning Player 2 unless at least two physical controllers are verified active.

### Decision 30: Primary Navigation Flow & In-Game Menu Placement
- **Direct Settings Navigation**:
  - Players open the menu via standard game inputs (`F1` on keyboard, `Back / Select` on controller) and navigate to the **Splitscreen** panel under the Plugins tab.
  - All splitscreen settings, controls, pad routing, audio mode, and diagnostics are consolidated directly on this panel.
  - Keeps the controls intuitive and cleanly modular without touching native C++ game menus.

### Decision 31: Automatic Voice Chat & Microphone Suppression
- **Room Feedback & Acoustic Echo Prevention**:
  - Because splitscreen players occupy the same physical room, enabling splitscreen automatically suppresses/mutes ReSkate's voice chat microphone capture and transmission.
  - Prevents feedback loops, double-audio echo, and unintended broadcast of room conversations.
- **Graceful Restoration**:
  - Prior microphone transmission states (enabled, push-to-talk, volume) are saved and cleanly restored whenever splitscreen is turned off.

### Decision 32: Dual Color-Coded Map Waypoints & Spot Beacons
- **Independent Player Pins**:
  - Each player can open the map and drop their own destination pin:
    - Player 1 drops a **Cyan vertical waypoint beam**.
    - Player 2 drops an **Orange vertical waypoint beam**.
- **Cross-Viewport World Visibility**:
  - Both beacon beams are rendered in the 3D world across both viewports, tagged with player ownership and distance (e.g. `P1 Spot • 85m`, `P2 Spot • 140m`).
  - Fosters collaborative spot hunting: one player can scout a plaza or rail and beacon their partner straight to it.

### Decision 33: Streamlined Pad Dropdowns & Teleportation Tooling
- **Clean Dropdown Management**:
  - Keep the pad assignment interface focused on the two explicit dropdowns (`Player 1 Controller` and `Player 2 Controller`) without auxiliary swap buttons.
- **Reliant on Teleport to Partner**:
  - Emergency unsticking and regrouping is handled cleanly by the dedicated **"Teleport P2 to P1"** action, which re-places the skater on safe, upright ground with zero residual physics forces.

### Decision 34: Board Breaking Parity & Mid-Air Session Markers
- **Full Parity for Board Breaking Simulation**:
  - Player 2 fully supports ReSkate's board-breaking physics; excessive drop impacts or severe crashes snap Player 2's deck independently without affecting Player 1.
  - Resetting to the session marker automatically cleanses broken physics meshes and instantiates a pristine replacement deck for Player 2.
- **Mid-Air Session Marker Preservation**:
  - Both players can drop session markers in mid-air (e.g. at the apex of a ramp launch or off a rooftop drop-in).
  - Teleporting back to the marker faithfully restores the exact 3D spatial transform, aerial height, and linear momentum vectors.

### Decision 35: Comprehensive Automated Testing & In-Game Verification Standards
- **Automated Pure-Logic Unit Test Suite (`splitscreen_tests.cpp`)**:
  - In strict compliance with `AGENTS.md`, worker agents must maintain and expand `Extension/Splitscreen/Test/splitscreen_tests.cpp` to cover all pure math, data models, and serialization:
    - Viewport rect bounding calculations (standard, odd, and ultrawide resolutions).
    - 10-preset bank JSON serialization/deserialization and auto-allocation logic.
    - Audio channel mapping mathematics (Vertical & Horizontal split mappings, channel inversion).
    - Virtual profile option table indexing and stance/invert bitfields.
    - Session marker transform and momentum data structures.
- **Compiler Cleanliness**:
  - All C++ code must compile clean under `/W4 /WX` (warnings are errors) for target `dingosdk_runtime` and `dingosdk_splitscreen_tests`.
- **In-Game Verification Protocol**:
  - For rendering passes, camera controllers, and Havok physics that can only be verified inside `Skate.exe`, agents must provide explicit step-by-step verification checklists for human testing.

### Decision 36: Asymmetric Splitscreen Tab (Host Authority vs. Guest Actions)
- **Pause Menu Access**:
  - **Superseded by Decision 59**: only Player 1 has the full pause menu. Guests (P2+) get the limited menu defined there.
- **Asymmetric MULTIPLAYER &rarr; SPLITSCREEN Tab**:
  - The restriction applies specifically to the **SPLITSCREEN** tab within the Multiplayer menu:
- **Player 1 (Host Authority - Full Control)**:
  - When Player 1 views the Splitscreen tab, the **full management console** is displayed:
    - Enable / Disable Splitscreen.
    - Display Layout (Horizontal / Vertical).
    - Audio Mode (Combined vs. Separated L/R) and channel invert (Player 1 authority only).
    - Controller slot assignment matrix.
    - Global graphics quality, traffic density, and screen divider options.
    - Global collaborative prop budget and session records.
- **Player 2, 3, 4 (Guest Authority - Limited Splitscreen Actions)**:
  - When a secondary player views the Splitscreen tab, they see **only their personal session actions**:
    - **Teleport to Partner**: Instantly teleport self to Player 1 (or another active skater).
    - **Drop Out**: Despawn self cleanly from the session without interrupting the host or other skaters.
    - **My Player Settings**: Personal Stance (Regular/Goofy), Invert Y/X, Camera Angle, and Rumble toggles.
    - **My UI & HUD**: Toggle or scale own viewport HUD elements.
  - *(Note: Audio Channel routing is hidden for secondary players and governed strictly by Player 1).*

### Decision 37: Cross-Instance IPC via Built-In `reskate.net` (Zero C++ Opcode Bloat)
- **Luau Plugin IPC over Built-In `reskate.net`**:
  - To fulfill our architectural mandate of keeping `ReSkate.dll` C++ changes minimal for upstream PR acceptance, we do **not** add custom binary packet opcodes (`SPLITSCREEN_MSG_*`) to `protocol.cpp`.
  - Instead, all cross-instance coordination is transmitted via ReSkate's official Luau networking API (`reskate.net.send("all", payload)` and `reskate.on("message", callback)` under permission `"net.session"`):
    - `layout`: Broadcasts window resize, aspect ratio, and tiling coordinate updates.
    - `fast_travel`: Coordinates district/level transition commands so all instances relocate in unison.
    - `audio`: Transmits audio mode (Combined vs. Separated) and channel pan matrix updates.
    - `graphics`: Live-syncs splitscreen graphics profile changes across instances.
    - `dropout`: Transmits guest exit signals, instructing Instance 1 to expand back to fullscreen.
- **Benefits**:
  - Zero modifications to ReSkate's binary network protocol or packet serialization headers.
  - Eliminates external Win32 Named Pipes, shared memory mutexes, or `WM_COPYDATA` message pumps.
  - Fully sandboxed, observable, and debuggable in Luau.

### Decision 38: Virtual Guest Profile Redirect (Save File Isolation)
- **Dedicated Guest Profile Folders**:
  - To eliminate Windows file-sharing violations (`ERROR_SHARING_VIOLATION`) and save corruption during simultaneous auto-saves:
    - **Instance 1 (Host)**: Reads and writes to the standard user save directory (`%USERPROFILE%/.../Skate`).
    - **Secondary Instances**: ReSkate hooks file system path resolution for save queries, redirecting secondary instances to dedicated isolated guest paths (`%APPDATA%/ReSkate/Splitscreen/GuestProfile_<slot>/`).
- **Persistent Guest Outfits & Settings**:
  - Guest skaters can independently edit their outfits in the traditional customization page, save their game, and have their customized look and board setup persist across future splitscreen sessions.

### Decision 39: Win32 Job Object Lifecycle & Orphan Process Prevention
- **Kernel-Level Process Binding**:
  - When Instance 1 spawns secondary game instances via `CreateProcessW`, it immediately assigns the child processes to a Win32 Job Object (`CreateJobObjectW`) configured with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`.
- **Bulletproof Alt-F4 & Crash Resilience**:
  - If Instance 1 closes normally, exits via Alt-F4, crashes, or is terminated via Task Manager, the Windows kernel automatically terminates all secondary instances instantaneously.
  - Zero orphan background processes or lingering audio streams ever remain.

### Decision 40: Shared Cosmetic Catalog & Unlocked Gear Inheritance
- **Full Catalog Parity with Player 1**:
  - Secondary guest instances (`GuestProfile_<slot>`) automatically inherit and mirror Player 1's unlocked cosmetics catalog, gear, apparel, decks, trucks, and grip tape upon launch.
  - When Player 2 (or any secondary guest) enters the traditional Skater Customization / CAS screen, all items unlocked or earned by Player 1 are completely available for equipping.
- **Strict AGENTS.md Compliance**:
  - Only mirrors what Player 1 has legitimately unlocked or owns in their save profile. Never bypasses paid store items or unlocks items Player 1 has not earned/purchased.
- **Save Profile Synchronization**:
  - When spawning a guest instance, ReSkate mirrors Player 1's cosmetic entitlement flags / inventory catalog into the isolated `GuestProfile_<slot>` database before the guest's customization UI initializes.
  - The guest's equipped outfit and board setup are preserved independently in `GuestProfile_<slot>`, while sharing P1's unlocked asset pool.

### Decision 41: Immediate Window Tiling with Loading Banner on Guest Spawn
- **Immediate Screen Split**:
  - The moment Player 2 presses **START** on Controller 2 (or Player 1 triggers **Spawn Player 2** in the menu), Window 1 immediately resizes to its designated tiled half (e.g. top half or left half).
  - Player 1 can immediately continue skating uninterrupted in their newly tiled viewport.
- **Dedicated Guest Loading Banner & Graphic**:
  - Window 2 opens immediately in the other half of the screen and displays a dedicated ReSkate splitscreen loading banner and spinner (preventing black-screen flicker or uninitialized D3D swapchains).
  - As soon as Instance 2 finishes fast-booting, initializes shaders, and joins `127.0.0.1:25200`, the loading overlay seamlessly fades away, dropping Player 2 directly into the world beside Player 1.

### Decision 42: Independent Viewport Replay & Photo Mode
- **Isolated Non-Blocking Replay Scrubbing**:
  - Reconciles Decision 13 for the multi-instance architecture: When either player opens the Replay Editor or Photo Mode, only *their* window enters the editor.
  - World simulation over loopback continues in real-time without pausing, and the other player skates uninterrupted.
  - Local circular replay buffers capture all nearby skaters, allowing one player to film and keyframe custom camera angles of their friend's trick lines in real time.

### Decision 43: Co-Op Travel Confirmation Prompt
- **Prompted Fast-Travel Flow**:
  - When either player triggers fast-travel via the world map, an IPC signal (`SPLITSCREEN_MSG_FAST_TRAVEL`) displays a 5-second non-blocking prompt on their partner's screen:
    *"Player X is fast traveling to [District/Spot]. Hold A to join / B to stay"*.
  - Holding A teleports the partner side-by-side with the traveler at the destination.
  - Declining (holding B) or ignoring the prompt lets the partner remain in their current district, enabling optional independent open-world exploration while making joint travel seamless.

### Decision 44: Player 2 Initial Spawn Placement & Safe-Ground Fallback
- **Adjacent Ground Drop-In**:
  - When Instance 2 finishes fast-booting and joins the session, Player 2 spawns 2 meters to the side of Player 1 on safe ground, facing the same direction at zero speed.
- **Dynamic Physics & In-Air Safety Guard**:
  - If Player 1 is currently traveling above 15 km/h, airborne/jumping, or in a ragdoll bail sequence, Player 2 automatically spawns safely at Player 1's active Session Marker (or nearest grounded node) to avoid instant mid-air collisions, physics impulses, or bails.

### Decision 45: Skater Customization (CAS) Viewport Presentation & Fullscreen Toggle
- **Tiled Viewport by Default (Non-Blocking)**:
  - When a player enters Create-A-Skater / Edit Skater, the customization interface renders within that player's existing half-screen window. The other player continues skating freely in real time.
- **Quick Fullscreen Maximize Toggle (`[R3]`)**:
  - An on-screen prompt allows the player to press Right Stick Click (`[R3]`) to temporarily maximize their window to fullscreen for precise sticker placement, deck art editing, or apparel inspection.
  - Clicking `[R3]` again, or exiting the customization menu, seamlessly restores the window to its tiled splitscreen position.

### Decision 46: Collaborative Prop Retention on Guest Dropout
- **Full World Prop Retention**:
  - When Player 2 drops out of the splitscreen session, all props placed by Player 2 remain in the world rather than despawning.
- **Automatic Ownership Transfer to Host**:
  - Ownership of Player 2's placed props is automatically transferred to Player 1.
  - Player 1 can continue to skate the obstacles, nudge their positions, or delete them via the object dropper, ensuring that collaborative spot creations are never lost when a guest leaves.

### Decision 47: Gamepad Disconnect Indefinite Hold & Host Dismiss Authority
- **Indefinite Hold Policy**:
  - If a controller powers off or loses connection, the warning banner is isolated to that player's viewport with no auto-kick timer, allowing players adequate time to change batteries or connect a cable.
- **Host Dismiss Action**:
  - Player 1 retains full authority in **MULTIPLAYER &rarr; SPLITSCREEN** to click **Despawn Player 2** at any moment to cleanly terminate Instance 2 and restore Window 1 to fullscreen without waiting.

### Decision 48: Open-World Career & Story Trigger Suppression
- **Full Sandbox Purity**:
  - Open-world singleplayer career mission markers, story cutscene triggers, and NPC dialogue rings are cleanly suppressed and hidden throughout San Vansterdam while splitscreen is active.
  - Guarantees zero accidental camera takeovers, cutscene interrupts, or despawns during couch co-op freeskate sessions.

### Decision 49: Online Matchmaking & Steam Invites Disabled During Splitscreen
- **Explicit Menu Lock**:
  - While splitscreen is active, ReSkate disables the **Server Browser** and online quick match buttons, displaying an informational badge: *"Offline splitscreen active. Despawn Player 2 to play online"*.
- **Steam Invite Rejection Toast**:
  - Steam friend game invites received while in splitscreen freeskate are rejected with an in-game toast: *"Cannot join online lobby while splitscreen is active"*, protecting local session state from unexpected online netcode transitions.

### Decision 50: Session Highs Leaderboard HUD Presentation
- **Corner HUD Widget Placement**:
  - The "Session Highs" leaderboard renders as an unobtrusive, semi-transparent card anchored in the top corner of each player's viewport (or centered along the divider line).
  - Displays the current record holders for Best Single Trick, Highest Combo Line, and Total Points, subtly animating when a record is broken.
- **Menu Governance**:
  - Toggled via `Session Leaderboard: ON / OFF` in the Splitscreen menu tab, keeping the HUD customizable for clean screen preferences.

### Decision 51: Fixed Player 1 & Player 2 Identity Scheme
- **Consistent Player Labels**:
  - Skaters are strictly named and labeled **`Player 1`** and **`Player 2`** across all in-game systems: 3D overhead nametags, trick detection feeds, map pins, and the session leaderboard.
  - Avoids setup friction or virtual keyboard inputs, maintaining instant plug-and-play couch co-op clarity.

### Decision 52: Manual Session Records Reset & Spot Competitions
- **Host Reset Authority**:
  - A dedicated **"Reset Session Records"** button in Player 1's **MULTIPLAYER &rarr; SPLITSCREEN** menu tab instantly clears all session trick highs, combo records, and point totals across both viewports.
  - Allows players to travel to a new rail or plaza and immediately kick off a clean, fresh competition without reloading the world or resetting skater markers.

### Decision 53: Audio Endpoint Scope (Single Playback Device)
- **Focused Audio Pipeline**:
  - Both instances route exclusively through the single active Windows default playback device (preventing device enumeration complexity or driver conflicts).
  - Audio modes are strictly focused on:
    1. **Combined Audio**: Natural stereo mix through TV / soundbar / speakers.
    2. **Separated Audio**: Binaural L/R earbud split across a single 3.5mm / USB headphone jack, with center-mixed soundtrack music.

### Decision 54: Comprehensive Verbose Logging Subsystem & Menu Toggle
- **Dedicated Menu Toggle**:
  - The **MULTIPLAYER &rarr; SPLITSCREEN** menu tab features a dedicated `Verbose Diagnostics Logging: ON / OFF` toggle.
  - When enabled, ReSkate streams high-density diagnostic telemetry across all splitscreen subsystems to both the in-game developer console and the session log file (`ReSkate.log`).
- **Comprehensive Cross-Phase Telemetry Coverage**:
  - **Process & Lifecycle (Phase 1)**: `CreateProcessW` command-line flags, child PID, Win32 Job Object binding status, limit flags, process exit codes, and cleanup verification.
  - **Windowing & Focus (Phase 1)**: HWND enumeration, borderless rect coordinates, `SetWindowPos` status, and `WM_ACTIVATE` / `WM_KILLFOCUS` background focus events.
  - **Input Virtualization (Phase 1)**: Physical vs. virtual pad index mappings, raw `XInputGetState` packet queries, button/stick state deltas, and rumble `XInputSetState` virtualization.
  - **Loopback Networking & Sync (Phase 2)**: Host socket bind (`127.0.0.1:25200`), client handshakes, 60Hz pose stream serialization, IPC control packet encode/decode payloads (`SPLITSCREEN_MSG_*`), and spawn position safe-ground validation.
  - **Audio Pipeline (Phase 3)**: Audio endpoint identifiers, WASAPI master volume matrices, FMOD channel pan multipliers, and center-mix music downmix calculations.
  - **Save Isolation & Cosmetics (Phase 4)**: File path redirect queries (`GuestProfile_<slot>`), save file sync timings, cosmetic entitlement mirroring bitfields, and CAS menu state transitions.
  - **Gameplay & Navigation (Phase 5)**: Waypoint coordinate broadcasts, Havok skater collision filter modifications, collaborative prop budget mutations, traffic slider changes, and session leaderboard record events.














































### Decision 55: Two-Step "Press START to Join"
- First START on an active Controller 2 shows *"Player 2: press START again to join"* and arms a confirm window (about 5 s). Nothing spawns yet.
- A second START inside the window spawns P2. If the window times out, or another button is pressed, the prompt clears and the state resets.
- Safety guards (online session, career mission) run first: when blocked, show the existing toast and no prompt.
- The prompt state belongs to the host service (`prev_p2_start_pressed` becomes a small state machine: idle, armed, spawning) and is covered by unit tests in `splitscreen_tests.cpp`.
- The Menu Trigger (**Spawn Player 2** button) is deliberate and needs no confirmation.

### Decision 56: Custom "Splitscreen Graphics" Profile & Dynamic Redirection
- **Dedicated Profile Container**: Replaces the simplistic preset dropdown with a fully custom, independent graphics profile container (`splitscreen.T`), isolated from singleplayer (`skate.T`).
- **Win32 File Operation Redirection & Direct Sharing**: `CreateFileW`, `GetFileAttributesW`, `GetFileAttributesExW`, and `CreateDirectoryW` on `kernel32.dll` intercept file lookups under `<LocalAppData>\ReSkate\` and transparently redirect `\skate.T` -> `\splitscreen.T`. In `CreateFileW`, `FILE_SHARE_READ | FILE_SHARE_WRITE` is enforced on `splitscreen.T` files, allowing both Host and Guest processes to directly read and write to the exact same physical container without file lock conflicts or separate copies. Guest process file requests redirect directly to Host's `splitscreen.T` container.
- **Seeding**: On first launch, `ensure_splitscreen_profile_container()` clones the user's existing singleplayer `skate.T` to `splitscreen.T` so players start with their preferred visual baseline. P1's active HDR setting is preserved.
- **Singleplayer In-Game Menu Customization**: A button in P1's splitscreen menu ("Edit splitscreen graphics") immediately opens a dedicated "Splitscreen Graphics" in-overlay settings view featuring all sections from the primary graphics settings menu. Edits write directly to the `splitscreen.T` profile on disk without modifying P1's active singleplayer renderer when splitscreen is inactive.
- **Dedicated Subpage Layout (Full Primary Graphics Menu Parity)**:
  - **DISPLAY**: Per-instance HDR toggles (`Player 1 HDR`, `Player 2 HDR`).
  - **GRAPHICS PRESET**: Preset cycler (`Low` / `Medium` / `High` / `Ultra` / `Custom`).
  - **FRAME RATE**: `Frame rate limit` (`30` / `60` / `120` / `Unlimited`), `VSync` (`Off` / `On` / `Every 2nd..4th refresh`), and `Show FPS counter`.
  - **RESOLUTION SCALING**: `Dynamic resolution` (`Off` / `On`) and `Lowest resolution` (`60%`..`100%`, enabled when Dynamic resolution is `On`).
  - **UPSCALING**: `Upscaler` (`Off` / `NVIDIA DLSS` / `AMD FSR` / `Intel XeSS`) and conditional `DLSS quality`, `FSR quality`, `XeSS quality`, and `Antialiasing`.
  - **GRAPHICS**: All 12 individual quality cyclers (`Texture filtering`, `Texture quality`, `Ray-traced global illumination`, `Global illumination grid`, `Lighting`, `Shadows`, `Mesh quality`, `Effects quality`, `Post processing`, `Ambient occlusion`, `Depth of field`, `Motion blur`). Changing any individual `GRAPHICS` option automatically switches the preset to `Custom`.
  - **RESET**: `Reset to singleplayer settings` (queries live `TierManager` singleplayer settings or `skate.T` on disk and restores all sections and HDR toggles to singleplayer values).
- **Live Native `TierManager` Application & Cross-Instance Sync**:
  - Rather than writing non-existent individual `WorldRender.*` CVars, ReSkate calls `TierManager::set_user_setting` (`0x5fb470`) and `TierManager::erase_user_setting` (`0x5d8f30`) on the live `TierManager` instance (`apply_tier_user_setting` in `Extension/Rendering/graphics_labels.cpp`) with 24-byte `EastlSsoString` key/value pairs and `mark_dirty = true`.
  - Erasing the key from `mgr->activeUserSettings` (`mgr + 0x1A0`) via `0x5d8f30` before calling `0x5fb470` prevents `0x5fb470` from early-outing at `0x5FB4E2` when a preset key was previously serialized in `DATA`.
  - On the next game tick, `TierManager::update` (`0x5fe100`) invokes `update_tier` (`0x5f9dc0`) and `rebuild` (`0x5fed70`), updating all rendering pipelines in-place without reloading the world.
- **Automatic Session Swap & Cleanup**: Starting splitscreen (`spawn_p2`) captures P1's live singleplayer settings via `read_tier_user_setting` and activates `splitscreen.T` across all instances. Ending splitscreen (`despawn_p2`) disables `splitscreen.T` redirection first and then restores P1's singleplayer settings via `apply_tier_user_setting`. Supersedes the simple preset system in Decision 21.

### Decision 57: Margin Backing Layer
- While splitscreen is active, every part of the display not covered by a game window is covered by a backing layer: aspect-ratio letterbox/pillarbox margins, and any monitor area outside the tiles.
- It extends the existing backdrop window (`ReSkateSplitscreenBackdrop`) to cover the whole monitor. It sits behind the game windows, ignores input and focus, and takes no taskbar entry.
- It is created when tiling starts and destroyed on despawn, crash, or host exit (covered by the Job Object / exit cleanup in Decision 39).
- In Multi-Monitor mode, each monitor with a tile is covered.

### Decision 58: Player Badges
- The top-right player badges are larger and show only the number ("1", "2", ...), with no "P" prefix. Each keeps its player color (Decision 51).
- Size scales with viewport height so it reads on both the half-height and full-height layouts.

### Decision 59: Limited Menus for Non-P1 Players (supersedes the full-menu rule in Decision 36)
- **Pause menu for P2+**: only **Map**, **Splitscreen** (limited guest version), and **Skater Customization**.
- **Additional settings menu** (the one with Quit Game): only **Skatepedia** and **Drop Out**. **Quit Game** and the other entries are hidden for guests.
- **Guest Splitscreen tab**: unchanged from Decision 36's guest actions (Teleport to Partner, Drop Out, My Player Settings, My UI & HUD).
- P1 keeps the full pause menu and the full host console.
- Guests cannot see or change host-only options (layout, audio mode, graphics preset, verbose logging).
- **Native String Override Pipeline**: Replacing "Quit Game" with "Drop Out" (and customizing guest-specific string IDs) is driven through the official ReSkate Luau string override API (`reskate.strings.set`, under permission `"strings"`), rather than raw memory peeks/patches in C++.
- Hiding is done in each guest instance's menu code, keyed on `is_guest()`. A guest process must not be able to reach hidden entries through a controller shortcut.

### Decision 60: [Removed - Slice 1.12 Removed]
- *Slice 1.12 removed by user request. Upstream PR #424 simulation loop stall fixes (`GameSimulationLoop` / `GameStall`) address base engine stability.*

### Decision 61: Native ProtoInput-Style Focus & Input Architecture
- **Why not a wrapper window or ProtoInput itself**: a container window breaks flip-model swapchains and links the instances' message queues, and an external ProtoInput DLL would fight ReSkate's Detours hooks and cannot be loaded by a sandboxed Luau plugin. So ReSkate reimplements ProtoInput's techniques (MIT licensed project, ideas only, no code copied) natively in `Extension/Splitscreen/`, and the Thunderstore plugin drives it through `reskate.splitscreen.*`.
- **Each instance is an ordinary borderless top-level window.** Only the OS foreground state is faked, per process. It is active whenever `is_unfocused_render_enabled()` is true (guest, or host with splitscreen on):

| Technique (ProtoInput equivalent) | Where | What it does |
|---|---|---|
| **Focus API hooks** (fake focus) | `splitscreen_service.cpp`: `hooked_get_foreground_window`, `hooked_get_active_window`, `hooked_get_focus` | Return the instance's own game `HWND` to every caller in the process. There is no caller check: `xinput1_4.dll`, audio and DXGI call these too, so a return-address check was wrong. |
| **`IsIconic` hook** | `hooked_is_iconic` | Always `FALSE`, so the engine never thinks it is minimised. |
| **Window message filter** (activation filters) | `Extension/UI/Overlay/overlay_input.cpp`, top of `window_proc`, before the `window != s.window` early return | Rewrites `WM_ACTIVATE`/`WM_ACTIVATEAPP` deactivation to active, returns `TRUE` for `WM_NCACTIVATE(FALSE)`, swallows `WM_KILLFOCUS`. |
| **Focus message loop** (`StartFocusMessageLoop`) | `start/stop_protoinput_focus_loop` | Background thread (1 s period) posts `WM_ACTIVATE`, `WM_ACTIVATEAPP`, `WM_NCACTIVATE` only when the window is not the real foreground window. Started and stopped from `sync_atomics`. |
| **XInput slot virtualization** | `input_capture.cpp` (`captured_xinput`, `captured_front`, `captured_capabilities`) with `remap_pad_slot` | Virtual pad 0 maps to the instance's physical pad (Decision 4). Other slots report disconnected. The overlay input gate no longer zeroes the pad for the unfocused instance. Rumble goes through `hooked_xinput_set_state`. |
| **Present override** | `Extension/UI/Overlay/overlay.cpp` (`present`, `present1`, and the `_more` variants) | Forces `SyncInterval = 0` while unfocused rendering is on, so DWM does not throttle the background swapchain to 15 to 30 FPS. |

- **Hook rules** (from `AGENTS.md`): all hooks go through `Engine/Core/Hooks` (`hook_prepare` then `hook_enable`) with logged status. Win32 and XInput exports need no game address, so nothing goes in `Engine/Game/Build/<build>/`.
- **Not done / open**: Windows power throttling (EcoQoS) opt-out and a higher engine-thread priority were proposed but are not implemented. Add them only if logs show background timer throttling. The loop's 1 s period and "only when not foreground" check are deliberate: a 10 ms unconditional pulse was heavier than needed.
- **Verbose logging** (Decision 54): focus spoofing, swallowed activation messages and XInput polls are logged in verbose mode.
- **Tests / verification**: slot remapping is unit tested in `splitscreen_tests.cpp`. Focus, audio, FPS and dual-controller behaviour can only be checked in game, and the user has confirmed them working.

### Decision 62: Chat Slash Commands & In-Game Shortcuts
- **Official Luau Slash Commands Integration**:
  - Leverages upstream ReSkate commit `8791551` (`reskate.chat.command` under permission `"chat.commands"`).
  - Automatically registers in-game chat commands handled locally within the plugin without sending network packets to dedicated servers:
    - `/splitscreen` or `/ss`: Opens the Splitscreen Settings configuration tab in the pause menu.
    - `/tp`: Instantly triggers `teleport_p2_to_p1()`, safely moving Player 2 to Player 1's exact position and orientation.
    - `/dropout`: Allows Player 2 to cleanly exit the couch co-op session and despawn their instance.
- **Autocomplete & Native Presentation**:
  - These commands seamlessly appear in the player's in-game chat suggestions list when typing `/` with description tags attributing them to the Splitscreen mod.


### Decision 63: Granular Splitscreen Graphics, AA, Upscaling & Framerate Configuration
- **Full Settings Parity with Frostbite Engine**:
  - Rather than restricting players to coarse presets (`Low`, `Medium`, `High`, `Ultra`), Splitscreen provides full granular access to all engine render settings in the dedicated "Splitscreen Graphics" settings view:
    - **Anti-Aliasing**: Full control over AA technique (`TAA`, `SMAA`, `FXAA`) and quality presets.
    - **Upscaling Technologies**: Direct selection and tuning for NVIDIA DLSS, AMD FSR, and Intel XeSS, including quality modes (`Ultra Performance`, `Performance`, `Balanced`, `Quality`, `Ultra Quality`) and sharpening sliders.
    - **Dynamic Resolution Scaling**: Independent toggle with customizable minimum resolution threshold (down to 50% scale) to dynamically absorb transient GPU spikes without dropped frames.
    - **Frame Rate Limit & VSync**: Selectable framerate caps (`30 FPS`, `60 FPS`, `120 FPS`, `Unlimited`) and VSync intervals (`Off`, `On`, `Every 2nd Refresh`).
    - **Individual Quality Cyclers**: All 12 primary graphics subsystems (Mesh, Textures, Texture Filtering, Shadows, Lighting, Ray-traced GI, Ambient Occlusion, Effects, Post-processing, Depth of Field, Motion Blur). Tuning any individual setting automatically switches the active preset label to `Custom`.
- **In-Place Live Rebuild via `TierManager`**:
  - All adjustments call native `TierManager::set_user_setting` with instant sequence live-sync across both instances and persistent serialization directly to `splitscreen.T`. Singleplayer `skate.T` remains completely untouched.

### Decision 64: Multi-Monitor Viewport Assignment & Display Identification
- **Hardware Display Enumeration**:
  - The engine queries physical display adapters using Win32 `EnumDisplayMonitors`, `GetMonitorInfoW`, and `DISPLAY_DEVICEW` combined with `QueryDisplayConfig` to resolve authentic, friendly monitor model names (e.g., `"LG UltraGear 27GP850"`, `"DELL U2415"`, `"ASUS ROG PG279Q"`).
  - Handles multi-adapter GPUs and mixed refresh rate / resolution configurations gracefully.
- **Independent Player Monitor Dropdowns**:
  - In Multi-Monitor mode, the Splitscreen settings UI exposes dedicated dropdowns for Player 1 Monitor and Player 2 Monitor:
    - `Player 1 Display`: `[ Display 1: LG UltraGear 27GP850 (Primary) ]`
    - `Player 2 Display`: `[ Display 2: DELL U2415 ]`
  - Prevents accidental viewport collisions and automatically handles primary display taskbars and window coordinates.
- **On-Screen Display Identification ("Identify Displays")**:
  - Clicking the **"Identify Displays"** button triggers an immediate overlay visual badge on every physical display:
    - Renders a prominent, high-contrast identification card centered on each monitor showing the Display Index ("Display 1", "Display 2"), model name, current resolution, and refresh rate.
    - Auto-dismisses after 3 seconds.

### Decision 65: Per-Monitor HDR Configuration & Tone Mapping
- **Display-Specific HDR Support**:
  - HDR capabilities often differ significantly across multi-monitor setups (e.g. one OLED display with 1000 nits HDR and one standard IPS SDR display). A global HDR flag causes washed-out colors or severe clipping on the SDR monitor.
  - Splitscreen detects Windows HDR support per monitor via `is_monitor_windows_hdr_enabled(monitor_index)` and exposes independent toggles in the Display settings:
    - `Display 1 HDR (Supported)`: `[ On / Off ]`
    - `Display 2 HDR (Disabled in Windows / Unsupported)`: `[ Off ]`
- **Isolated Swapchain Presentation**:
  - Each instance configures its DX12 swapchain and tone-mapping pipeline to match its assigned display: HDR10 (BT.2020 / PQ) on the HDR monitor, and standard sRGB (Rec.709) on the SDR monitor.
  - The per-monitor HDR settings are serialized into `splitscreen.T` under `SplitscreenHDR_M1`, `SplitscreenHDR_M2`, etc., and passed directly to the secondary instance during launch (`-splitscreen-hdr <0|1>`).

### Decision 66: Dynamic "Automatically Optimize" Target Framerate Scaler
- **Target Framerate Heuristic**:
  - Adds an **"Automatically Optimize"** toggle with a **Target Framerate** selector (`30 FPS`, `60 FPS`, `120 FPS`).
  - Solves the common couch co-op issue where rendering two complete skate instances simultaneously can cause thermal throttling or GPU frame drops in dense open-world districts.
- **Continuous Performance Feedback Loop**:
  - Rolling Frametime Sampler: Computes rolling average frame times and 1% low metrics across both instances over 1.5-second evaluation windows.
  - **Dynamic Scaling Heuristic**:
    - **Step-Down (Budget Exceeded)**: If average frame time exceeds target budget (e.g. >16.6ms for 60 FPS target by >5%) or 1% lows drop significantly, the scaler steps down graphics tiers in priority order:
      1. Dynamic resolution scaling engages (scales down toward minimum threshold).
      2. Shadows and Ambient Occlusion step down one tier (`Ultra` -> `High` -> `Medium`).
      3. Volumetric lighting and effects quality step down.
      4. Mesh LOD distances adjust.
    - **Step-Up (Headroom Sustained)**: If performance has sustained >15% headroom for more than 5 seconds without any 1% low spikes, the scaler steps graphics tiers back up toward maximum settings.
  - All adjustments apply smoothly in-place via `TierManager` without stutter or reloading.