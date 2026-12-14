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

- **Version 1 (Target Focus)**: Multi-Instance 2-Player Splitscreen in the Open World & Native Session Events [Internal Dev Build].
  - Seamless borderless tiled window management (Horizontal, Vertical, or Dual-Monitor Fullscreen).
  - Background execution & simultaneous gamepad polling.
  - Local loopback session sync (`127.0.0.1:25200`).
  - Isolated XInput routing, independent cameras, and audio channels.
  - Full native party & event participation out-of-the-box.
  - Deployed internally to `D:\Test Reskate` for rapid iteration and testing.
- **Version 2 (Future Scope)**: 3-4 Player Multi-Instance Expansion [Internal Dev Build].
  - 3-player (T-split) and 4-player (2x2 grid or multi-display) layouts.
  - 4-slot pad routing (`0..3`), 4-way audio matrix routing, 4-instance profile isolation (`GuestProfile_1`, `GuestProfile_2`, `GuestProfile_3`), and multi-guest join orchestration.
- **Version 3 (Safety Guardrail)**: Multiplayer Session Isolation & Safety Lockout [Internal Dev Build].
  - Hard isolation between local splitscreen loopback sessions (`127.0.0.1:25200`) and external online multiplayer: when 1+ guests are active, P1 is blocked from hosting or joining external games, with clean dynamic restoration when all guests drop out.
- **Version 4 (Performance, SDK Streamlining & Final Public Release)**: Telemetry-Driven Optimization, Modular Refactoring, Hardening & Public Packaging.
  - Comprehensive audit of all C++ modifications in `ReSkate.dll` and launcher to strictly minimize C++ to what cannot be done in Luau.
  - Decompose monolithic splitscreen C++ bindings into modular, reusable engine subsystems (`reskate.process`, `reskate.window`, `reskate.input`, `reskate.audio`) that any future modder can utilize.
  - Future-proof multi-build compatibility with Skate.exe address tables and byte signatures.
  - Official standalone Thunderstore package release (`Mods/splitscreen/`) and clean upstream pull request to `Dingo-Shenanigans/ReSkate`.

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
| **Phase 3: Audio Pan Routing** | **COMPLETED & VERIFIED (Slices 3.1-3.3)** | WASAPI / Frostbite master volume matrix hook (`splitscreen_audio.cpp`)<br>Combined stereo mix & Separated binaural L/R earbud split with center-mixed mono music integrated with upstream PR #445 ring buffer. |
| **Phase 4: Save & Cosmetics Mirroring** | **COMPLETED & VERIFIED (Slices 4.1-4.3)** | Virtual profile file redirect<br>`GuestProfile_<slot>` isolation, sharing violation immunity, automatic Player 1 unlocked cosmetics inheritance, CAS tile with `[R3]` fullscreen maximize. |
| **Phase 5: Gameplay Systems & Sandbox Polish** | **COMPLETED & VERIFIED (Slices 5.3-5.4)** | Gamepad Disconnect viewport notice & recovery with isolated viewports and indefinite hold; Skater physical collision (Slice 5.1) and World traffic & pedestrian density (Slice 5.2) written off / scoped out per user decision; clean `/W4 /WX` build, all unit tests passed, and Internal V1 Test Deployment to `D:\Test Reskate`. |
| **Version 2: Party & Native Event Suite** | **SUPERSEDED & ELIMINATED** | Inherently handled out-of-the-box by ReSkate's native loopback multiplayer session architecture. Both local instances participate as genuine session peers across all party fast-travels and game events without custom SDK wrappers. |
| **Phase 6: Version 2 - 3-4 Player Multi-Instance Expansion** | **COMPLETED & VERIFIED (Slices 6.1-6.7)** | 4-slot pad routing (`0..3`), dynamic START-to-join / dropout, 2x2 grid & Top Host T-split, Unified Monitor Management UI with per-player-count configuration storage, 4-way spatial audio matrix with center-mix music, auto-optimizer re-trigger on join, CAS `[R3]` maximize with grid restore, and quad color palette (Cyan, Orange, Lime Green, Magenta). |
| **Phase 7: Version 3 - Multiplayer Session Isolation & Safety Lockout** | **PLANNED** | Hard isolation between local splitscreen (`127.0.0.1:25200`) and online multiplayer. When 1+ guests are active, disables external `host`/`join` actions (tabs remain browsable with disabled action buttons and tooltips), suppresses Steam Rich Presence / invites with a toast, blocks splitscreen launch while online, and lifts all locks immediately when all guests drop out. |
| **Phase 8: Version 4 - Performance Telemetry, Engine Scaling & SDK Streamlining** | **PLANNED** | Per-instance verbose performance logging (`[Splitscreen Perf]` FPS, 1% lows, Working Set/Commit RAM, VRAM, CPU/thread stats); multi-instance RAM/CPU/GPU optimization (`RESKATE_MESH_POOL_MB`, thread pool clamping, DXGI tearing); universal plugin tab-injection & tab-filtering API (`reskate.menu.tab` across Pause & Overlay pages); C++/Luau minimization; modular primitives (`reskate.process`, `reskate.window`, `reskate.input`, `reskate.audio`); multi-build address proofing. |
| **Phase 9: Version 4 - Playtesting, Bug-Fix Hardening & Public Release** | **PLANNED (FINAL MILESTONE)** | Multi-round couch co-op testing & bug fixes across 1P–4P and multi-monitor rigs on `D:\Test Reskate`; regression test lock-in; surgical upstream PR for `Dingo-Shenanigans/ReSkate`; standalone Thunderstore release package (`Mods/splitscreen/`). |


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
    Phase1["Phase 1: Process Spawning, Window Tiling & Input Virtualization [DONE]"] --> Phase2["Phase 2: Local Loopback Session Sync & Skater Replication [DONE]"]
    Phase2 --> Phase3["Phase 3: Multi-Instance Audio Routing & Pan Isolation [DONE]"]
    Phase3 --> Phase4["Phase 4: Save Profile & Customization Isolation [DONE]"]
    Phase4 --> Phase5["Phase 5: Gameplay Systems & Sandbox Polish [DONE]"]
    Phase5 --> Phase6["Phase 6: Version 2 - 3-4 Player Multi-Instance Expansion [DONE]"]
    Phase6 --> Phase7["Phase 7: Version 3 - Multiplayer Isolation & Safety Lockout"]
    Phase7 --> Phase8["Phase 8: Version 4 - Telemetry, Performance & SDK Streamlining"]
    Phase8 --> Phase9["Phase 9: Version 4 - Playtesting, Bug Fixes & Public Release"]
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

### Phase 3: Multi-Instance Audio Routing & Pan Isolation [COMPLETED & VERIFIED]
- **Goal**: Support Combined Audio (stereo mix) and Separated Audio (binaural L/R earbud split with unified soundtrack music and dynamic audio mirroring).
- **Assigned Worker Role**: Audio Engineer.
- **Completed Micro-Slices**:
  - **Slice 3.1: Combined Audio Verification & Windows Session Routing (Decision 7, 53)**:
    - Default playback: Windows WASAPI naturally mixes audio streams across both instances into a unified stereo soundscape.
  - **Slice 3.2: Separated Audio Master Channel Matrix**:
    - Implemented WASAPI session volume matrix hooks in `Extension/Splitscreen/splitscreen_audio.cpp`: Instance 1 sets Left = `1.0`, Right = `0.0`; Instance 2 sets Left = `0.0`, Right = `1.0`. Supported L/R earbud flip toggle (Decision 7).
    - Expanded verbose diagnostics logging for audio endpoint discovery and matrix coefficients (Decision 54).
  - **Slice 3.3: Center-Mixed Soundtrack Music**:
    - Downmixes in-game soundtrack music to mono across both channels simultaneously via `splitscreen::process_music_stream` integrated with upstream ReSkate PR #445 ring buffer and directional audio pipeline, ensuring both players hear music while skate SFX stay strictly separated.
  - **Slice 3.4: Luau Audio Settings UI & Host Authority (Decisions 7, 37)**:
    - Styled Splitscreen Audio card with `ui:card("Audio Configuration", ...)` and `ui:dropdown` matching the upgraded pause menu aesthetic (`eee1684` / `d99a402`). Mode choices: Combined (Stereo Mix), Separated (L/R Earbud Split), Mute Player 2. Only Player 1 can change audio mode; syncs over `reskate.net`.
  - **Slice 3.5: Host-Authoritative Inter-Process Music Bridge (`Local\ReSkateSplitscreenAudioBridge`) (Decisions 7, 16)**:
    - Eliminates music clashing completely: Player 1 (Host) is designated as the single Music Authority (DJ).
    - **Combined Mode**: Guest's native in-game music stream is silenced (`silence_block`); Host outputs unified stereo soundtrack + both skaters' SFX to physical speakers with zero overlap or clash.
    - **Separated Mode**: Host writes downmixed mono music PCM blocks into a lock-free Inter-Process Shared Memory ring buffer (`Local\ReSkateSplitscreenAudioBridge`). Guest consumes Host's music from the bridge into its audio stream (`replace`), outputting to the Right earbud while Host outputs to the Left earbud. Both players hear the exact same unified song sample-for-sample in sync with isolated skate SFX.
  - **Slice 3.6: P2 Audio Levels & Settings Mirroring (Join & Live Sync)**:
    - **Initial Mirroring upon Join**: Mirror Host's audio settings container entries (`AudioMainVolume_V2`, `StoredGlobalAudioMusic_V2`, `StoredGlobalAudioSFX_V2`, `StoredGlobalAudioVO_V2`) into `GuestProfile_1` container before process boot.
    - **Dynamic Live Sync**: Broadcast Host audio levels over IPC (`reskate.net` / `SplitscreenIPCState`). Guest dynamically mirrors Host's master volume (`ISimpleAudioVolume::SetMasterVolume`) and internal gains during gameplay.
- **Verification Gate**: Player 1 controls audio mode in menu; Combined mode sounds full stereo; Separated mode isolates P1 to Left ear and P2 to Right ear; unit tests in `dingosdk_splitscreen_tests.exe` pass.

---

### Phase 4: Save Profile & Customization Isolation [COMPLETED & VERIFIED]
- **Goal**: Guarantee zero save-file sharing violations and allow persistent guest skater customization with full cosmetic parity.
- **Assigned Worker Role**: File Systems & Profile Engineer.
- **Completed Micro-Slices**:
  - **Slice 4.1: Virtual Guest Profile Redirect & Save Isolation (Decisions 14, 38)**:
    - **Sharing Violation Immunity**: Enforced `dwShareMode |= (FILE_SHARE_READ | FILE_SHARE_WRITE)` in `Extension/Boot/user_data_redirect.cpp` across all profile files (`splitscreen.`, `skate.`, `ProfileSettings`, `GuestProfile_`, `savedcpu.score`, `device_signature`, `tier-manager`), eliminating `ERROR_SHARING_VIOLATION` locks.
    - **Isolated Storage Routing**: Secondary guest instances resolve plugin storage to `%LOCALAPPDATA%\ReSkate\Splitscreen\GuestProfile_<slot>\Plugins`, isolating Luau `reskate.storage`.
    - **Independent Gameplay Preferences**: Player 2's individual preferences (Stance, Invert Y/X, Camera Height, Rumble) save persistently to `GuestProfile_<slot>` without altering Player 1's configuration. Added `is_guest_rumble()` and `set_guest_rumble(bool)` hooks in `splitscreen_input.cpp`.
  - **Slice 4.2: Shared Cosmetic & Unlocked Inventory Mirroring (Decision 40)**:
    - In `Extension/Splitscreen/splitscreen_spawn.cpp` (`prepare_guest_data_container`), clone Player 1's unlocked cosmetic entitlement flags, catalog definitions, and inventory records into `GuestProfile_<slot>\reskate.sqlite3` before launch.
    - Strict compliance with `AGENTS.md`: Only copy legitimately unlocked items (`owned == 1`); paid items are never unlocked.
    - Preserved SQLite `cosmetic_loadouts` and `player_card` so Player 2's customized clothes, board art, stickers, and gear persist across splitscreen restarts.
  - **Slice 4.3: Traditional Customization Page Linkage & Viewport Scaling (Decisions 6, 45)**:
    - Both instances can open Skater Customization / Edit Skater directly from the pause menu inside their designated splitscreen viewport.
    - Fullscreen CAS Maximize Toggle (`[R3]`): Added `is_in_cas()` detection; pressing Right Stick Click temporarily maximizes the window to fullscreen borderless on the active display for precision styling. Auto-restores cleanly on exit or second click.
- **Verification Gate**: Both instances auto-save simultaneously with zero sharing violations; cosmetics mirror properly; `[R3]` maximize toggles smoothly; all unit tests pass.

---

### Phase 5: Gameplay Systems & Sandbox Polish [COMPLETED & VERIFIED]
- **Goal**: Implement gamepad disconnect viewport notice & recovery with isolated viewports, finalize settings UI, verify pure-logic test suites, compile clean under `/W4 /WX`, and deploy the internal V1 build to `D:\Test Reskate`. *(Note: Skater physical collision [Slice 5.1], world traffic & pedestrian density [Slice 5.2], and session highs leaderboard were written off and removed from this mod per user decisions to keep splitscreen focused strictly on multi-instance stability and performance).*
- **Assigned Worker Role**: Gameplay Systems & UI Polish Engineer.
- **Architectural Re-Evaluation (Handled Out-of-the-Box via Loopback Multiplayer)**:
  - *In-World Nametags & Distance Indicators (Decisions 15, 51)*: Already handled natively by ReSkate's multiplayer subsystem (`custom_nametags.cpp`). Overhead badges, distance meters (`28m`), proximity fade, and screen-edge compass chevrons render automatically for all players in the session.
  - *World Map Pins & Waypoints (Decision 32)*: Already rendered natively on the world map by ReSkate for all session members.
  - *Party Fast-Travel (Decisions 10, 43)*: ReSkate's party travel automatically transitions both instances across districts and map changes without custom IPC. In-map teleportation is handled directly by `/tp` and `teleport_p2_to_p1`.
  - *Independent Replay Scrubbing & Photo Mode (Decisions 13, 42)*: Because each player runs an independent `Skate.exe` process over loopback, scrubbing the Replay Editor or opening Photo Mode in one window naturally never pauses the world or the other skater.
  - *Career Mission & Narrative Cutscene Suppression (Decision 48)*: In ReSkate, active multiplayer sessions (`reskate.session.active() == true`) inherently disable singleplayer narrative mission cutscenes, marker rings, and script sequences, running purely in sandbox free skate.
  - *Online Matchmaking Lock (Decision 49)*: ReSkate already prevents entering public server lobbies while currently active in a local session.
  - *Collaborative Props & Object Dropper (Decisions 17, 46)*: ReSkate's `network_object_runtime.cpp` synchronizes placed props across session participants and retains them under host authority upon guest exit.
- **Completed Iterative Micro-Slices**:
  - **Slice 5.1: Skater Physical Collision & Ghosting Scope Adjustment**: [WRITTEN OFF / REMOVED]
    - Per user directive (*"Lets disregard and remove our player collision code, we will include that in another mod down the line!"*), custom skater collision and takeout mechanics were completely removed and written off from the splitscreen mod.
  - **Slice 5.2: World Traffic & Pedestrian Density Control Scope Adjustment**: [WRITTEN OFF / REMOVED]
    - Per user directive (*"Okay, we are writing this off, remove the skater collision and world & pedestrian density code we have written and their references in the settings UI, those will no longer be features of this mod"*), ambient vehicle and pedestrian density controls, console commands, IPC synchronization, and settings UI dropdowns were completely removed and written off. Frostbite's native world simulation runs unaltered.
  - **Slice 5.3: Gamepad Disconnect Viewport Notice & Disconnect Recovery (Decision 47)**: [COMPLETED & VERIFIED]
    - Check controller connection state in `reskate.on("draw")` via `reskate.splitscreen.is_pad_connected(pad)` (`pad = is_guest and 1 or 0`).
    - If disconnected while splitscreen is active, render an overlay warning banner across only that player's viewport (*"Player X: Controller Disconnected - Reconnect to Resume"*).
    - Allow indefinite hold policy (no auto-kick timer, allowing players time to change batteries or swap cables).
    - Automatically clear the banner immediately upon controller reconnection.
    - Player 1 retains authority to click "Despawn Player 2" / "Drop Out" to cleanly dismiss the disconnected guest.
  - **Slice 5.4: Internal V1 Verification & D:\Test Reskate Deployment Gate**: [COMPLETED & VERIFIED]
    - Finalize internal plugin configuration in `Mods/splitscreen/reskate-plugin.json` and update `README.md`.
    - Run full regression test suite: pure-logic splitscreen tests and plugin tests pass with zero failures.
    - Compile clean with zero warnings under MSVC `/W4 /WX`.
    - Deploy complete internal development build (`ReSkate.dll` + `Mods/splitscreen/`) to `D:\Test Reskate` for couch co-op playtesting.
- **Verification Gate**:
  - Settings UI and plugin code contain zero references to skater collision or world/traffic density.
  - Gamepad disconnect notice appears only on the affected viewport and dismisses upon reconnection.
  - Zero warnings (`/W4 /WX`), all unit tests pass, and build deploys cleanly to `D:\Test Reskate`.
  - Phase 5 verified complete. Internal V1 deployed to `D:\Test Reskate`.

---

### Phase 6: Version 2 - 3-4 Player Multi-Instance Expansion [COMPLETED & VERIFIED]
- **Goal**: Expand splitscreen from 2 players to 3-4 players for high-density couch sessions with dynamic joining/dropout, scalable layouts (2x2 quadrant & Top Host T-split), a Unified Monitor Management UI with independent per-player-count storage, 4-way spatial audio routing, automatic optimizer re-triggering, and full in-tile CAS maximize grid restore.
- **Assigned Worker Role**: Multi-Instance & Layout Scaling Engineer.
- **Iterative Micro-Slices**:
  - [x] **Slice 6.1: 4-Slot Architecture & Dynamic Join/Dropout Lifecycle (Decisions 9, 39, 55, 74)** - *Completed & Verified in Game*
    - Expand `ServiceContext` to manage an array of guest instances (`GuestInstance guests[3]`) corresponding to Player 2 (slot 1), Player 3 (slot 2), and Player 4 (slot 3), tracking process/thread handles, child PIDs, window HWNDs, pad slots, and monitor assignments.
    - Generalize `spawn_guest(slot)` and `despawn_guest(slot)`: Host can launch/terminate any specific guest slot cleanly, or all at once.
    - Dynamic "Press START to Join": Generalize `JoinPromptStateMachine` so any unassigned connected controller (Pad 1, 2, or 3) can press START to arm and join at any moment during freeskate.
    - Seamless Dropout & Re-Tiling: When any player leaves (via pause menu "Drop Out" or Host despawn), remaining instances dynamically re-tile on the fly (4P &rarr; 3P T-split &rarr; 2P split &rarr; 1P fullscreen) without crashing or disrupting active skaters.
  - [x] **Slice 6.2: Scalable 4-Player Layout Geometry Engine (Decisions 1, 75)** - *Completed & Verified in Game*
    - Generalized Viewport Engine: Implement robust rectangle calculations in `splitscreen_model.h` (`compute_assigned_viewports`) handling any count of players (1..4) distributed across any count of monitors (1..4):
      - **1 Player on Monitor**: Fullscreen `(0, 0, W, H)`.
      - **2 Players on Monitor**: Horizontal (Top/Bottom) or Vertical (Left/Right) with aspect ratio preservation.
      - **3 Players on Monitor (Top Host T-Split)**: Host (P1) gets the full top half `(0, 0, W, H/2)`; Guest 1 and Guest 2 split the bottom half side-by-side `(0, H/2, W/2, H/2)` and `(W/2, H/2, W/2, H/2)`.
      - **4 Players on Monitor (2x2 Quadrant Grid)**: 4 equal quadrants: Top-Left (P1), Top-Right (P2), Bottom-Left (P3), Bottom-Right (P4).
    - Window Framing & Backing: Expand `create_or_update_backdrop_window` to render dark slate framing and dividers for T-split and 2x2 cross-hair borders across up to 4 monitors.
    - User Adjustment: Removed [R3] fullscreen CAS maximize per user directive as unnecessary; viewports remain locked in splitscreen geometry during customization.
  - [x] **Slice 6.3: Unified Monitor Management UI & 5-Tab Categorized Menu Structure (Decisions 64, 76, 80)** - *Completed & Verified in Game*
    - **5-Tab Menu Re-Organization**: Refactor the sprawling pause menu panel in `Mods/splitscreen/plugin/main.lua` into 5 clean, focused tabs:
      - `[Players]`: Session lifecycle, hardware controller connectivity status, dynamic START-to-join monitor, manual spawn/despawn/teleport actions, and dedicated pad dropdowns for P1..P4.
      - `[Displays]`: The Unified Monitor Management UI with real-time topology visualization.
      - `[Audio]`: Audio mode (Combined stereo vs. Position-based separated split), L/R channel flip toggle, and center-mix music controls.
      - `[Graphics]`: Automatically Optimize toggle, target framerate selector (30, 60, 120 FPS), graphics preset selector, granular visual tiers, resolution scaling, and upscaling options.
      - `[Gameplay]`: Viewport badges toggle, host player preferences (Stance, Invert Y/X, Camera Height, Rumble), and verbose diagnostic logging toggle.
    - **Unified Monitor Management Panel (Displays Tab)**:
      - **Player Count Selector**: Top buttons to choose active topology configuration: `[ 2 Players | 3 Players | 4 Players ]`.
      - **Independent Storage**: Discrete layout configurations stored in `reskate.storage` (`monitor_config_2p`, `monitor_config_3p`, `monitor_config_4p`).
      - **Visual Monitor Topology**: Renders physical monitors in their exact Windows spatial arrangement and aspect ratio.
      - **Per-Monitor Toggles**:
        - Layout toggle: `[ Horizontal | Vertical ]` (active when exactly 2 players share that monitor; greyed out if 1 or 3+ players).
        - HDR toggle: `[ HDR: On / Off ]` (enabled only if Windows HDR is supported on that display).
      - **Interactive Player Assignor**: Quad-colored chips `[ P1 ] [ P2 ] [ P3 ] [ P4 ]`: click player, then click monitor to assign!
  - [x] **Slice 6.4: 4-Way Gamepad Routing & Disconnect Recovery (Decisions 4, 47, 74)** - *Completed & Verified in Game*
    - In the Splitscreen menu, display 4 distinct player cards (P1, P2, P3, P4) each with their own dedicated controller dropdown (`Pad 0`, `Pad 1`, `Pad 2`, `Pad 3`) and real-time hardware status indicator (Green Check / Red X).
    - Update `remap_pad_slot_logic` in C++ to map user queries on slot 0 directly to the assigned physical pad index for that specific instance (`-pad-slot <n>`), with all other slots reporting disconnected.
    - Per-Viewport Disconnect Notice: In `reskate.on("draw")`, check `is_pad_connected(assigned_pad)` for each instance. Render the warning banner centered only across the disconnected player's viewport with indefinite hold policy and instant auto-clear upon reconnection.
  - [x] **Slice 6.5: Multi-Instance Audio Architecture (Simplified & Robust Routing) (Decisions 7, 53, 77)** - *Completed & Verified via Pure-Logic Test Suite*
    - Generalize `compute_channel_volumes` in `splitscreen_model.h` and WASAPI volume matrix in `splitscreen_audio.cpp`:
      - **Combined Audio (`full_both`, Default)**: All active instances output full stereo (1.0, 1.0). Guests (P2–P4) have native soundtrack/menu music muted (`silence_block` in `music_inject.cpp`), while Host acts as DJ broadcasting soundtrack music across both speakers for everyone to hear.
      - **Separated Audio (`spatial_pan`, Split Mode)**:
        - *2 Players*: P1 = Left (1.0, 0.0), P2 = Right (0.0, 1.0).
        - *3 Players*: P1 = Combined (1.0, 1.0), P2 = Left (1.0, 0.0), P3 = Right (0.0, 1.0).
        - *4 Players (Position-Based Spatial Split)*: Left-side players (P1 Top-Left & P3 Bottom-Left) = Left (1.0, 0.0); Right-side players (P2 Top-Right & P4 Bottom-Right) = Right (0.0, 1.0).
        - In Split Audio mode, soundtrack and menu music are completely silenced across all instances (`dur >= 30`). Skating sounds, environmental boomboxes/radios, and UI clicks pass through cleanly into each player's assigned ear with zero sound clashing, distortion, or crushed audio.
      - **Audio UI Notice**: Clean blurb in the Audio menu explaining that music is disabled in Split Audio mode, and in Combined Audio mode guests listen to P1's music.
      - **Cross-Instance Environmental Music Grab (L3)**: When any player holds L3 near an environmental speaker, Guest communicates the playlist ID over IPC (`grab_playlist_id`, `grab_sequence`), prompting Host to bind its soundtrack player to that playlist via `bind_music_playlist_on_host`. In Combined Audio mode, the grabbed track immediately broadcasts across both speakers for all viewports.
      - **Code Cleanup & Deprecation**: Completely removed the deprecated WASAPI background playback worker and shared-memory audio bridge ring buffer streaming, drastically simplifying the codebase and eliminating buffer underflows.
      - **Singleplayer Audio Isolation**: Guaranteed singleplayer audio is never panned by removing splitscreen graphics profile checks from `is_splitscreen_active_ctx` and enforcing routine restoration of default stereo mix (1.0, 1.0) when singleplayer is active.
  - [x] **Slice 6.6: Profile Isolation, Real-Time Optimization HUD & Quad Visual Identity (Decisions 6, 40, 67, 78, 79, 81)** - *Completed & Verified in Game*
    - **Multi-Guest Profile Isolation**: Route save files, SQLite databases, and plugin storage to `GuestProfile_1`, `GuestProfile_2`, and `GuestProfile_3` with sharing-violation immunity and P1 cosmetic catalog cloning.
    - **Real-Time Auto-Optimization HUD & Smart FPS Auto-Hide (Decision 81)**:
      - When `Automatically Optimize` is active (during the 15-second dial-in window on join/dropout or map reload), renders a sleek, bottom-center translucent HUD pill across **all instances** (Host and Guests) styled with each player's quad identity color displaying:
        `Optimizing Graphics...  XX FPS (Target: YY FPS)`
      - While active, real-time rolling FPS is computed and displayed dynamically on each instance's viewport.
      - **Smart Restore on Lock**: Once the 15-second window expires and graphics tiers are permanently locked for the session, the "Optimizing..." widget auto-hides across all instances. If the user did not manually toggle "Show FPS Counter" on in Graphics settings, the FPS counter also auto-hides, returning to a completely clean screen.
    - **Auto-Optimizer Re-Trigger on Join & Dropout**: Spawning or dropping any player, or changing active player count, resets the 15-second optimization dial-in timer across all instances over IPC (`trigger_optimization_window()`) and shows the bottom-center optimization HUD widget.
    - **Quad Visual Identity & Color Accents**:
      - **Player Badges**: Viewport badges render in distinctive colors: P1 Cyan (`#00d2ff`), P2 Orange (`#ff9900`), P3 Lime Green (`#00ff66`), and P4 Magenta/Pink (`#ff00aa`).
      - **Player Color-Coded 3D Nametags**: In `session_view.cpp` / `custom_nametags.h`, overridden overhead nametags with the player's quad identity color (`nametag_p1`, `nametag_p2`, `nametag_p3`, `nametag_p4` in IM_COL32) and role badges (`P1`, `P2`, `P3`, `P4`) matching each skater's player index.
      - **Color-Coded Controller Disconnect Notifications**: In `Mods/splitscreen/plugin/main.lua`, dynamically styles the disconnect warning banner's border and header text using `my_player_index`'s quad color.
      - **Color-Coded Loading Windows**: In `Extension/Splitscreen/splitscreen_windows.cpp`, dynamically sets `SetTextColor` for `"PLAYER X JOINING..."` using the joining player's quad color (Slot 1 / P2 = Orange, Slot 2 / P3 = Lime Green, Slot 3 / P4 = Magenta).
    - **Dropout Audio Matrix & IPC Synchronization Strengthening**:
      - Fully resolved dropout audio routing for any combination of active players.
      - Generalized guest ordinal calculation for 3-player T-split geometry so remaining bottom players properly map to Left and Right channels.
      - Added `ServiceContext::last_active_slots` tracking to reliably detect active player mask changes on guests and trigger immediate WASAPI matrix re-application.
      - Ensured process terminations (`any_child_terminated`) immediately update `c.ipc_state->active_slots` and `player_count`.
  - [x] **Slice 6.7: Unit Tests, Pure-Logic Test Suite & Internal Verification Gate** - *Completed & Verified via Pure-Logic Test Suite*
    - Expand `Extension/Splitscreen/Test/splitscreen_tests.cpp` to cover 3P T-split math, 4P 2x2 grid math, flexible monitor assignments, 4-way pad remapping, and audio volume matrices.
    - Run `cmake --build --preset release --parallel 4` with 0 warnings (`/W4 /WX`).
    - Deploy complete build (`ReSkate.dll` + `Mods/splitscreen/`) to `D:\Test Reskate`.
- **Verification Gate**:
  - 1 to 4 players join and drop out dynamically via START or menu, re-tiling viewports on the fly.
  - Unified Monitor Management UI allows custom assignment of players across 1 to 4 monitors with independent configs per player count.
  - 4-way controller routing functions with zero input bleed.
  - Separated audio routes 3P and 4P cleanly with center-mixed soundtrack music.
  - Auto-optimizer re-triggers dial-in window when player count changes.
  - Viewports remain locked in designated splitscreen geometry during skater customization.
  - All unit tests pass with zero warnings; build deploys to `D:\Test Reskate`.
  - Phase 6 verified complete. Multi-instance 3-4 player expansion deployed to `D:\Test Reskate`.

---

### Phase 7: Version 3 - Multiplayer Session Isolation & Safety Lockout `[COMPLETE]`
- **Goal**: Enforce strict, unbreakable isolation between local splitscreen couch co-op (running on `127.0.0.1:25200` loopback) and external online multiplayer. Online splitscreen guest multiplexing is permanently out of scope; whenever 1 or more guests are connected, Player 1 is prevented from hosting or joining external multiplayer games, and splitscreen cannot be started while P1 is already in an online session.
- **Assigned Worker Role**: Session Security & UI Guard Engineer.
- **Iterative Micro-Slices**:
  - **Slice 7.1: External `host` & `join` Command Guarding & Loopback Whitelist (Decisions 22, 89)**: `[COMPLETE]`
    - In `Extension/Multiplayer/Session/session_commands.cpp`, intercept `join` and `host` commands (and programmatic session join/host entry points).
    - If 1 or more splitscreen guests are active (`splitscreen::active_guest_count() > 0`) and the target is **not** local loopback (`127.0.0.1` / `localhost`), abort immediately and display: `[Error] Cannot host or join external sessions while splitscreen is active. Despawn guests first.`
  - **Slice 7.2: Online-to-Splitscreen Launch Guard (Hard Guard Toast) (Decision 89)**: `[COMPLETE]`
    - Intercept splitscreen join/spawn triggers in `splitscreen_service.cpp`, `JoinPromptStateMachine` (Pad 2–4 START-to-join), and `Mods/splitscreen/plugin/main.lua` ("Spawn Guest" buttons).
    - If P1 is currently connected to or hosting a non-loopback online multiplayer session, refuse the spawn request and display a clear toast alert: *"Cannot start splitscreen while connected online. Disconnect to start couch co-op."*
  - **Slice 7.3: Multiplayer Menu UI Action Disabling & Tooltips (Decision 89)**: `[COMPLETE]`
    - Update `Extension/UI/Overlay/multiplayer_menu.cpp` (and native multiplayer hub UI):
      - When 1 or more guests are active, keep the **Server Browser**, **Quick Match**, and **Host Session** tabs clickable and browsable so players can still inspect servers and settings.
      - Disable all **"Join"**, **"Connect"**, **"Quick Match"**, and **"Host"** action buttons using `ImGui::BeginDisabled()`, displaying an informational banner and hover tooltip: *"Disabled while splitscreen is active. Despawn guests to play online."*
  - **Slice 7.4: Steam Rich Presence Suppression & Incoming Invite Guard (Decision 89)**: `[COMPLETE]`
    - While splitscreen loopback is active, suppress/set Steam Rich Presence and lobby visibility to Private/Hidden (`Extension/Multiplayer/Steam/`) so Steam friends cannot click "Join Game" on Player 1 (which would fail on `127.0.0.1`).
    - Intercept incoming Steam friend game invites while 1+ guests are active, blocking the join and displaying a non-disruptive toast: *"Cannot join online lobby while splitscreen is active."*
  - **Slice 7.5: Dynamic Auto-Unlock & Clean Loopback Teardown on Guest Dropout (Decision 89)**: `[COMPLETE]`
    - When the last guest drops out (via "Drop Out", P1 despawn, or process exit) so active guest count returns to 0:
      - Cleanly tear down P1's local loopback session (`127.0.0.1:25200`), restoring standard singleplayer freeskate state.
      - Immediately lift all multiplayer locks, restore Steam Rich Presence, and re-enable all **Join / Connect / Host** action buttons without requiring a `Skate.exe` restart.
  - **Slice 7.6: Pure-Logic Guard Tests & `D:\Test Reskate` Verification Gate**: `[COMPLETE]`
    - Add unit tests in `Extension/Splitscreen/Test/splitscreen_tests.cpp` and `Extension/Multiplayer/Test/multiplayer_tests.cpp`:
      - Command guard checks (loopback `127.0.0.1` permitted, external IP/lobby blocked while guests > 0, external permitted once guests == 0).
      - Online-to-splitscreen spawn refusal while in non-loopback multiplayer.
    - Compile clean under MSVC `/W4 /WX` across `dingosdk_runtime` and test targets.
    - Deploy `ReSkate.dll` and `Mods/splitscreen/` to `D:\Test Reskate`.
- **Verification Gate**:
  - With 1–3 guests connected, P1 can still open and browse the Server Browser / Multiplayer tabs, while Join / Connect / Host action buttons are visibly disabled with clear tooltips.
  - Console `join <ip>` or `host` is blocked while guests are active; local loopback (`127.0.0.1:25200`) remains functional.
  - Steam friends cannot join P1's loopback session, and incoming Steam invites show a non-disruptive refusal toast.
  - Pressing START on Pad 2 or clicking Spawn while P1 is in an online server refuses with a toast alert.
  - Despawning all guests cleanly closes loopback and immediately restores full online multiplayer capability without restarting.

---

### Phase 8: Version 4 - Performance Telemetry, Engine Scaling & SDK Streamlining
- **Goal**: Instrument structured per-instance performance telemetry via verbose logging (`Slice 8.1`) to benchmark every optimization, slash 3–4 player RAM/VRAM footprint (from 24+ GB down to ~8–12 GB) and eliminate CPU/GPU contention stalls (`Slice 8.2`), minimize `ReSkate.dll` C++ code to general modular engine primitives (`reskate.window`, `reskate.input`, `reskate.audio`, `reskate.process`) that future modders can leverage, and future-proof multi-build game addresses.
- **Assigned Worker Role**: Principal SDK Architect & Performance Systems Engineer.
- **Iterative Micro-Slices**:
  - **Slice 8.1: Per-Instance Performance Telemetry & Verbose Logging Instrumentation (Decisions 54, 91)**:
    - Expand ReSkate's existing `is_verbose_logging()` / `log_verbose(...)` pipeline (`Extension/Splitscreen/`) so each active `Skate.exe` instance (P1 Host and Guests P2–P4) periodically emits structured, machine-parseable `[Splitscreen Perf]` snapshots into its own instance log file (e.g., every 3 seconds while verbose logging is enabled, plus a final session summary on despawn):
      - **Frametime & FPS**: Average FPS, 1% low FPS, mean frame time (ms), and max frame-time spike (ms) across the reporting interval.
      - **Memory Footprint**: Per-instance Working Set (MB) and Private Commit Charge (MB) queried via Win32 `GetProcessMemoryInfo` (`psapi`), DXGI local VRAM usage & budget (MB) via `IDXGIAdapter3::QueryVideoMemoryInfo`, and active `RESKATE_MESH_POOL_MB` / texture pool cap.
      - **CPU & Thread Metrics**: Instance identity (`P1`..`P4`), active couch player count, process CPU %, active OS thread count, configured `JobManager` worker thread count, and process affinity mask.
      - **Render Context**: Window/swapchain dimensions, active graphics preset, target FPS lock, and Auto-Optimizer state.
    - Enables exact, reproducible before-and-after benchmarks across all instances when tuning Slice 8.2 optimizations.
  - **Slice 8.2: Multi-Instance Engine Resource Scaling & Contention Elimination (Decisions 82, 88)**:
    - **Frostbite Worker Thread Pool Clamping (Resolving ~70% CPU Contention)**:
      - Frostbite by default queries system CPU core counts and spawns 16–24 worker threads per instance. 4 instances create 64–96 high-priority threads fighting over 12–16 logical cores, causing explosive context-switch overhead, L3 cache thrashing, and internal spinlock stalls.
      - Solution: Dynamically clamp guest thread pools at launch in `splitscreen_spawn.cpp`:
        `-JobManager.MaxWorkerThreads <n> -JobManager.ConcurrentWorkerThreadCount <n>` (budgeted as `max(2, num_logical_cores / total_instances)`).
      - On a 12-thread or 16-thread CPU, each instance operates with 3–4 dedicated worker threads, eliminating context-switch storms and keeping hot worker loops resident in CPU cache.
    - **Aggressive RAM, VRAM & Mesh/Texture Pool Scaling (Resolving 24+ GB RAM Bloat)**:
      - Each Frostbite instance allocates 2–4 GB dedicated texture streaming and geometry caches.
      - Solution: Pass scaled streaming memory parameters to guest instances:
        `-TextureStreaming.PoolSizeMB 512 -RenderDevice.TextureStreamingMemoryBudgetMB 512 -RenderDevice.RenderAheadLimit 1 -RenderDevice.TripleBufferingEnable 0`, building on ReSkate's native `RESKATE_MESH_POOL_MB=520` environment override (already wired into `splitscreen_spawn.cpp` during the Decision 90 rebase) to cap both texture and mesh pools on guest instances without custom hooks.
      - Host (P1) preserves full visual fidelity, while guest instances use compact texture & mesh pools, dropping total system RAM/VRAM footprint by 50–60% (from 24+ GB down to ~8–12 GB for all 4 instances combined).
      - Leverage upstream PR #459 (`Extension/Boot/descriptor_heap_size.cpp` single-heap GI fix) and PR #452 (`Extension/Settings/engine_tweaks.cpp` job worker wait-state guards) to eliminate multi-instance GPU/CPU stalls.
      - Hook Win32 `SetProcessWorkingSetSizeEx` or periodic working set trimming during map loads to purge stale unreferenced physical pages.
    - **DXGI / DWM Presentation Contention & Queue Latency Decoupling (Resolving ~60% GPU Stall)**:
      - When 4 independent swapchains present via DXGI flip model to Windows DWM, composition buffer queue depth stalls and vertical blank synchronization waits in `dxgkrnl.sys` hold back GPU throughput.
      - Solution:
        - Enforce `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` / `DXGI_PRESENT_ALLOW_TEARING` across all instances.
        - Enforce `IDXGIDevice1::SetMaximumFrameLatency(1)` to eliminate multi-frame presentation queue lag.
        - Hook / wrap `IDXGISwapChain::Present` to prevent blocking waits in DWM composition locks, allowing the GPU to push full framerate to all active viewports.
    - **Disk I/O & Archive File Cache Optimization**:
      - Add caching optimization flags to Win32 file hooks (`FILE_FLAG_RANDOM_ACCESS`) so the Windows file cache efficiently serves shared `.cas` / `.toc` chunk data without storage bottleneck stalls.
  - **Slice 8.3: Universal Plugin Tab-Injection & Tab-Filtering UI API (`reskate.menu.tab`, Decision 92)**:
    - Add a clean, plug-and-play C++ plugin UI system (`Extension/Plugins/plugin_api_ui.cpp`, `plugin_ui.h`, `Extension/UI/Overlay/hub_page.cpp`, `skate_menu.cpp`, `multiplayer_menu.cpp`, `Extension/UI/NativeMenu/native_menu.cpp`) guarded by the existing `"menu"` permission:
      - **Unified Page Targeting (`reskate.menu.tab(target, title, [opts,] build)`)**: Supports injecting a custom tab into **both** ReSkate Pause Menu pages (`"pause.social"` / `"pause.multiplayer"`, `"pause.mod_options"`, `"pause.mod_manager"`) and `Insert` Overlay pages (`"overlay.multiplayer"`, `"overlay.skater"`, `"overlay.world"`, `"overlay.settings"`, `"overlay.hub"`).
      - **Standard `ui` Builder & Auto-Theming**: Passes the exact same `ui` widget builder used by `reskate.menu.page` (`ui:button`, `ui:toggle`, `ui:choice`, `ui:slider`, `ui:section`, `ui:columns`, `ui:note`, `ui:warn`, `ui:info`, `ui:tabs`). The renderer automatically styles and adapts those widgets to the host surface (3840x2160 dark tile + blue-focus D-pad navigation in `hub_page.cpp`, or card kit in `skate_menu.cpp`).
      - **Nested Sub-Tabs (`ui:tabs`)**: When a plugin calls `ui:tabs(...)` inside an injected tab, it renders cleanly as a secondary sub-tab bar inside the body (D-pad/click navigable without colliding with the outer host page tab strip), enabling Splitscreen's 5 category tabs (`Players | Displays | Audio | Graphics | Gameplay`) inside the Social/Multiplayer page directly from Luau.
      - **Ordering, Overflow & Zero-Duplication**: Appends to the end of the host strip by default with optional `opts.order` / `opts.after`; supports horizontal scrolling / overflow chevrons (`<` / `>`) if injected tabs exceed strip width; plugins calling `reskate.menu.tab(...)` appear only at their injected tab(s) unless they also explicitly call `reskate.menu.page(...)`.
      - **General Tab-Filtering API**: Expose general C++ tab visibility & filtering primitives to Luau (under `"menu"`)—supporting per-tab `opts.visible` predicates and general tab/host filter rules—so any future plugin can hide/restrict host page tabs contextually (replacing Splitscreen's bespoke guest tab filtering in `native_menu.cpp` / `hub_page.cpp` cleanly).
    - **Security Tests**: Add unit tests in `Extension/Plugins/Test/plugin_tests.cpp` verifying tab injection/filtering behavior and confirming that a plugin without the `"menu"` permission cannot call `reskate.menu.tab` or tab-filtering helpers.
  - **Slice 8.4: C++ / Luau Boundary Audit, Minimization & Dead-Code Cleanup** (Completed):
    - Audit all C++ modifications across `Extension/Splitscreen/`, `Extension/Boot/`, `Extension/Plugins/`, `Extension/UI/`, and launcher/session touchpoints, doing our best to **minimize and cleanly organize** the C++ footprint (keeping low-level Win32/hooks/native primitives compact and well-structured).
    - Move **whatever logic can cleanly live in Lua** into `Mods/splitscreen/plugin/`—including migrating Splitscreen's menu & guest tab filtering onto the general `reskate.menu.tab` / tab-filtering API (Slice 8.3) and leveraging existing `reskate.*` APIs (`reskate.files`, `reskate.picture`, `reskate.font`, `reskate.screen.shader`, `reskate.ui`, etc.) wherever they eliminate custom C++.
    - **Strip dead code**: remove unused functions, orphaned helpers, redundant wrappers, obsolete flags, and leftover prototype scaffolding across both C++ and Luau.
  - **Slice 8.5: Modular Engine Primitives for Future Modders (Decisions 70, 73)** (Completed):
    - Replace monolithic `reskate.splitscreen.*` APIs with reusable, general engine namespaces adhering strictly to `AGENTS.md` ("The SDK offers general APIs, not modes"):
      - `reskate.process.*`: Win32 child process spawning with Job Object lifecycle management, inheritance controls, and command-line propagation.
      - `reskate.window.*`: Borderless window positioning, rect calculations, multi-display enumeration with friendly monitor names (`GetMonitorInfoW` / `QueryDisplayConfig`), display identification overlay triggers, and ProtoInput-style background fake focus.
      - `reskate.input.*`: Low-level XInput pad routing, per-instance virtualization slot filtering, and rumble pass-through controls.
      - `reskate.audio.*`: Master WASAPI session volume matrix manipulation, per-instance stereo pan coefficients, and music stream tap downmixing.
      - `reskate.menu.tab.*`: Document the universal tab-injection and tab-filtering API alongside clean examples for future ReSkate mod developers.
    - Document each API with clean type annotations and example Luau scripts for future ReSkate mod developers.
  - **Slice 8.6: Future-Proofing & Multi-Build Compatibility**:
    - Verify that every game address, offset, and patch lives cleanly under `Engine/Game/Build/<build>/` with prefix byte verification guards.
    - Confirm zero hardcoded memory addresses exist in feature code.
    - Ensure new `Skate.exe` builds can be supported simply by populating new build address headers.
- **Verification Gate**:
  - Verbose `[Splitscreen Perf]` logs clearly measure per-instance FPS, 1% lows, RAM, VRAM, and CPU/thread metrics across all active instances.
  - 3–4 player RAM/VRAM footprint drops substantially (below 12 GB total); CPU context switching and GPU presentation stalls eliminated, yielding smooth high framerates on multi-core PCs.
  - Any plugin with `"menu"` permission can plug-and-play inject custom tabs (with nested `ui:tabs` sub-tabs and general tab filtering) into Pause Menu (`pause.social`, `pause.mod_options`) or `Insert` Overlay pages (`overlay.*`), with Splitscreen cleanly hosted as a Social tab via pure Luau.
  - `ReSkate.dll` contains zero hardcoded splitscreen game modes — only general, reusable engine primitives; splitscreen operates 100% via the Luau plugin.
  - Clean `/W4 /WX` build and full unit tests pass; deployed to `D:\Test Reskate`.

---

### Phase 9: Version 4 - Playtesting, Bug-Fix Hardening, Upstream PR & Public Release
- **Goal**: Execute multiple structured rounds of real-world couch co-op testing on `D:\Test Reskate`, resolve all edge-case bugs uncovered during stress testing, lock in regression tests, assemble a clean upstream pull request for `Dingo-Shenanigans/ReSkate`, and package the official Thunderstore release.
- **Assigned Worker Role**: QA Hardening & Release Engineering Lead.
- **Iterative Micro-Slices**:
  - **Slice 9.1: Multi-Round Playtesting & Bug-Fix Hardening**:
    - **Strict One-Bug-at-a-Time Root-Cause Workflow**:
      1. Pick **one** open `BUG-###` item from the Tracked Bugs Backlog below at a time.
      2. Perform deep code analysis of the affected subsystem(s), and **before locking in or concluding the fix**, ask the user to test specific targeted scenarios, variations, or edge cases in-game to confirm the true root cause and uncover any hidden related failure modes.
      3. Implement the clean root-cause fix, add targeted unit/regression tests in `Extension/Splitscreen/Test/splitscreen_tests.cpp`, verify zero warnings under `/W4 /WX`, deploy to `D:\Test Reskate`, and obtain manual user verification (checking off `[x]`) before advancing to the next `BUG-###`.
    - Conduct systematic playtest rounds across 1P, 2P, 3P (T-Split), and 4P (2x2 Grid) sessions, including mixed multi-monitor HDR/SDR configurations.
    - Validate verbose `[Splitscreen Perf]` metrics, stability across rapid join/dropout sequences, controller hot-swap/reconnects, map transitions, CAS customization, separated/combined audio modes, and Phase 7 online lockouts.
    - **Tracked Bugs Backlog (Playtest Triage List)**:
      - [x] **BUG-001** [Severity: Medium] (3P -> 2P / Single-Monitor): **2P Vertical split config not restored after P3 dropout** — **Repro:** Set 2P layout to Vertical (Left/Right), have P3 join (switches to 3P T-split), then have P3 drop out. | **Actual:** P1 and P2 revert to a Horizontal split instead of Vertical. | **Expected:** P1 and P2 should restore to the saved 2P Vertical split configuration. | **Area:** `Mods/splitscreen/plugin/main.lua` (`monitor_config_2p` / dropout re-tiling), `Extension/Splitscreen/splitscreen_windows.cpp` *(Verified resolved in-game)*
      - [x] **BUG-002** [Severity: Medium] (3P–4P / START Join): **START-to-join blocked while another guest is still loading** — **Repro:** Press START on an unassigned controller to join a guest; while that guest's game is still loading, press START on another unassigned controller to join a third/fourth player. | **Actual:** Must wait for the joining guest's game to finish fully loading before another guest can join via START. | **Expected:** Another guest should be able to join via START without waiting for the previous joining guest to finish loading. | **Area:** `Extension/Splitscreen/splitscreen_service.cpp` / `splitscreen_spawn.cpp` (`JoinPromptStateMachine`) *(Fixed & verified in-game)*
      - [x] **BUG-003** [Severity: Medium] (P1 / Graphics Profile Restore): **Singleplayer DLSS quality (DLAA) not restored after exiting splitscreen** — **Repro:** Set singleplayer graphics DLSS quality to DLAA, start splitscreen, then despawn/return back to singleplayer. | **Actual:** DLSS quality is set to Performance instead of DLAA upon returning to singleplayer. | **Expected:** Singleplayer DLSS quality should be restored to DLAA (pre-splitscreen `skate.T` setting). | **Area:** `Extension/Boot/user_data_redirect.cpp`, `Extension/Rendering/graphics_labels.cpp` (`TierManager` / `skate.T` profile restore) *(Fixed & verified in-game)*
      - [x] **BUG-004** [Severity: Low] (Pause Menu / UI Navigation): **Extra Back press required on blank pause menu screen when exiting Plugin → Splitscreen menu** — **Repro:** Open Pause Menu → Plugins → Splitscreen menu, then press Back to exit. | **Actual:** Lands on a blank pause menu screen, requiring 1 extra Back press to close. | **Expected:** Exiting from the Splitscreen menu should return cleanly to the parent menu or close the pause menu without an intermediate blank screen. | **Area:** `Extension/UI/Overlay/hub_page.cpp`, `Mods/splitscreen/plugin/main.lua` *(Verified no longer reproducible in-game)*
      - [x] **BUG-005** [Severity: Medium] (All Instances / Auto-Optimizer): **Auto-optimizer runs during map load before all players finish loading** — **Repro:** With splitscreen active and Automatically Optimize enabled, load into a new map. | **Actual:** Graphics auto-optimization starts before all active instances have finished loading into the map. | **Expected:** Hold off starting the auto-optimizer dial-in window until P1 and all active guests have finished loading in. | **Area:** `Extension/Splitscreen/splitscreen_service.cpp`, `Mods/splitscreen/plugin/main.lua` (`trigger_optimization_window`) *(Verified no longer reproducible in-game)*
      - [x] **BUG-006** [Severity: High] (4P / Map Switch): **Instances hang on infinite loading screen when switching maps with guests** — **Repro:** With splitscreen guests connected (4P), use ReSkate's map switcher to change maps (e.g. San Vansterdam → modded map `dingolevel_reskate_tokyo_2026`, or modded map → San Vansterdam). Note: guests load into the modded map fine if they start there. | **Actual:** Switching maps leaves `P2`–`P4` (or all instances) stuck on the loading screen indefinitely; guest logs (`ReSkate_Guest.log`) show `SteamNetworkingSockets shutdown` (`reason=2999`) and `Native party: disconnected` during the transition. | **Expected:** P1 and all guests should transition cleanly to the new map and stay connected in the loopback session. | **Area:** `Extension/Multiplayer/Session/` (map transition / `SteamNetworkingSockets`), `Extension/Splitscreen/splitscreen_service.cpp`, `Extension/World/loading_screen.cpp`, `Runtime/client_tick.cpp`, `Extension/Splitscreen/splitscreen_scaling.cpp` *(Fixed & verified in-game)*
      - [x] **BUG-007** [Severity: High] (4P / P1 Menu Input): **P1 menu navigation drops inputs and requires repeated button presses with 4 players** — **Repro:** Have 3 guests joined (4P session), then navigate pause/in-game menus on P1 with a controller. | **Actual:** Menu navigation on P1 is very unresponsive; buttons must be pressed several times to register. | **Expected:** P1 menu navigation should respond reliably on the first button press without dropped inputs. | **Area:** `Extension/Splitscreen/splitscreen_press_latch.h`, `Extension/UI/Overlay/cursor.cpp`, `Extension/UI/Overlay/input_capture.cpp`, `Extension/UI/Overlay/hub_page.cpp`, `Extension/UI/Overlay/hub_home_page.cpp`, `Extension/UI/Overlay/overlay_input.cpp` *(Fixed & verified in-game)*
      - [x] **BUG-008** [Severity: High] (2P / ReSkate Launcher Offline Mode): **Guest spawns but fails to join host loopback session when Offline Mode is enabled** — **Repro:** Toggle Offline Mode ON in ReSkate Launcher, launch the game, and have P2 join splitscreen. | **Actual:** P2 guest instance spawns, but does not join P1 host's local loopback session. | **Expected:** P2 should connect to P1's local loopback session (`127.0.0.1:25200`) normally even when Offline Mode is toggled on in the launcher. | **Area:** `Extension/Splitscreen/splitscreen_loopback_transport.h`, `Extension/Multiplayer/Steam/steam_transport.cpp`, `CMakeLists.txt` *(Fixed & verified in-game across 4P Offline Mode)*
      - [x] **BUG-009** [Severity: Medium] (3P–4P / P3 & P4 Join Placement): **P3 and P4 do not teleport near P1 upon joining** — **Repro:** Have P2, P3, and P4 join a splitscreen session. | **Actual:** Upon joining, P2 is teleported to P1's left, but P3 and P4 are not teleported to P1. | **Expected:** Upon joining, P2 should teleport to P1's left, P3 to P1's right, and P4 behind P1. | **Area:** `Extension/Splitscreen/splitscreen_model.h`, `Extension/Splitscreen/splitscreen_service.cpp`, `Extension/Splitscreen/splitscreen_spawn.cpp`, `Mods/splitscreen/plugin/main.lua` *(Fixed & verified in-game)*
      - [ ] **BUG-010** [Severity: Medium] (Graphics / World Detail): **World Detail keeps getting reset to Low** — **Repro:** Set World Detail above Low and play / apply graphics settings or transition states. | **Actual:** World Detail keeps getting reset to Low. | **Expected:** World Detail should persist at the user's configured setting without resetting to Low. | **Area:** `Extension/Rendering/graphics_labels.cpp`, `Extension/Splitscreen/splitscreen_graphics.cpp`, `Extension/Boot/user_data_redirect.cpp`
      - [ ] **BUG-011** [Severity: Medium] (Graphics Menu / Keyboard Input): **ALT key acts stuck down when opening the Graphics menu** — **Repro:** Open the Graphics menu in-game. | **Actual:** The `ALT` key behaves as if it is being held down until `ALT` is physically pressed on the keyboard. | **Expected:** Opening the Graphics menu should not leave `ALT` stuck in a pressed state. | **Area:** `Extension/Splitscreen/splitscreen_input.cpp`, `Extension/Rendering/graphics_labels.cpp`, `Extension/Splitscreen/splitscreen_graphics.cpp`
      - [ ] **BUG-012** [Severity: Low] (Settings / Auto-Optimizer): **Splitscreen target minimum FPS does not save between launches** — **Repro:** Change the Splitscreen target minimum FPS setting, exit the game, and relaunch. | **Actual:** The target minimum FPS reverts to its default value instead of persisting. | **Expected:** The configured target minimum FPS should be saved and restored across game launches. | **Area:** `Mods/splitscreen/plugin/main.lua`, `Extension/Splitscreen/splitscreen_service.cpp` (persisted plugin/splitscreen settings)
  - **Slice 9.2: Upstream ReSkate Pull Request Assembly & Thunderstore Release Packaging** *(moved from former Slice 8.5)*:
    - Verify the core engine PR compiles cleanly with `/W4 /WX` across all presets (`vs2022-x64` and `vs2022-x64-dev`).
    - Run the complete automated test suite (`dingosdk_splitscreen_tests`, `dingosdk_plugin_tests`, `dingosdk_multiplayer_*_tests`).
    - Package the standalone splitscreen Thunderstore mod in `Mods/splitscreen/` with `manifest.json`, high-res `icon.png`, and comprehensive `README.md`.
    - Prepare a surgical, clean pull request for `Dingo-Shenanigans/ReSkate`.
- **Verification Gate**:
  - Zero known crashes or regressions after multi-round playtesting.
  - All automated tests pass with zero warnings under `/W4 /WX`.
  - Upstream PR ready and Thunderstore zip verified cleanly.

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

### Decision 16: Unified Soundtrack, Audio Level Mirroring & Inter-Process Bridge
- **Single Music Authority (Zero Clash)**:
  - In splitscreen, Player 1 (Host) is designated as the sole DJ/music source.
  - **Combined Mode**: Guest's music stream is silenced (`silence_block`) so physical speakers play 1 clean stereo soundtrack without overlapping songs.
  - **Separated Mode**: Host's mono music PCM frames are pushed to a shared-memory bridge (`Local\ReSkateSplitscreenAudioBridge`) and pulled by Guest, giving both players the identical soundtrack in sync while keeping their gameplay SFX isolated to their assigned ears.
- **Audio Levels & Settings Mirroring**:
  - Player 2's master, SFX, music, and voice-over volume levels mirror Player 1's exact levels upon join via container cloning, and update dynamically during gameplay via IPC broadcasts.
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

### Decision 20: Native Multiplayer Event & Party Suite (Handled Out-of-the-Box)
- **Inherently Supported via Multi-Instance Architecture**:
  - Former Version 2 (Party & Event Integration) is eliminated as a dedicated engineering phase because ReSkate's built-in loopback multiplayer session architecture inherently handles it out-of-the-box.
  - Both local instances are registered as legitimate, synchronized peers in the session.
  - Any competitive and cooperative event mode supported by ReSkate's native multiplayer netcode (Best Trick / Jam, Own the Spot, Deathrace, Game of S.K.A.T.E., Hall of Meat Battles, 1-Up, Domination, and Co-Op Milestones) functions automatically without custom SDK event wrappers.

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

### Decision 22: Permanent Online / Dedicated Server Isolation & Lock (Local Couch Co-Op Only)
- **Hard Isolation Between Splitscreen and Online Multiplayer**:
  - Online splitscreen guest multiplexing is permanently out of scope. Whenever 1 or more splitscreen guests are connected, ReSkate locks out external online multiplayer actions while keeping local loopback (`127.0.0.1:25200`) functional:
    - In **MULTIPLAYER**, tabs (**Server Browser**, **Quick Match**, **Host**) remain browsable, but action buttons (**Join**, **Connect**, **Host**) are disabled with warning tooltips: *"Disabled while splitscreen is active. Despawn guests to play online."*
    - Incoming Steam friend game invites are intercepted with a non-disruptive toast notice: *"Cannot join online lobby while splitscreen is active"*, and Steam Rich Presence / lobby visibility is hidden so friends cannot attempt to join `127.0.0.1`.
    - Console `join`/`host` commands targeting non-loopback addresses are blocked, and splitscreen cannot be launched while P1 is already in an online session.
  - See **Decision 89** for the complete lockout and dynamic auto-unlock specification.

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

### Decision 45: Skater Customization (CAS) Viewport Presentation (R3 Maximize Deprecated)
- **Tiled Viewport by Default (Non-Blocking)**:
  - When a player enters Create-A-Skater / Edit Skater, the customization interface renders within that player's existing designated viewport tile. The other players continue skating freely in real time.
- **R3 Maximize Removal (Phase 6)**:
  - The `[R3]` fullscreen CAS maximize toggle was removed per user request as unnecessary. Viewports remain locked in their assigned splitscreen layout during customization with no fullscreen expansion.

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
  - **Gameplay & Navigation (Phase 5)**: Gamepad disconnect viewport isolation and recovery banners. (Skater collision and world density controls written off).














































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

### Decision 67: Auto-Optimizer 15-Second Dial-In Window (Bug 1 Resolution)
- **15-Second Bounded Optimization**:
  - Auto-optimization adjustments and tier rebuild requests are restricted to the first 15 seconds after Player 2 joins / spawns, and for 15 seconds following any level load (`level_loaded` event).
  - A 2.5-second warm-up grace period lets initial asset loading settle before evaluating frame times.
  - Once the 15-second dial-in window elapses, the optimizer locks the settings permanently for that session/map, completely eliminating pipeline rebuilds and constant reloading during active freeskate.

### Decision 68: Single-Column Splitscreen Menu Layout (Bug 2 Resolution)
- **SDK UI Layout Option (`columns = 1`)**:
  - `reskate.menu.page(title, [opts,] build)` and `ui:columns(count)` allow plugins to specify a single-column card layout (`columns = 1`).
  - Overlay menu renderer respects `single_column_cards`, bypassing two-column balancing so Splitscreen cards stack cleanly in one vertical column.

### Decision 69: Luau Native Menu Curation API (Bug 3 Resolution)
- **General Menu Filtering Architecture**:
  - In alignment with `AGENTS.md` ("The SDK offers general APIs, not modes"), rather than hardcoding guest menu removals in C++, ReSkate exposes general menu control APIs under the `"menu"` permission:
    - `reskate.menu.disable_option(name_or_list)`
    - `reskate.menu.enable_option(name_or_list)`
    - `reskate.menu.clear_disabled_options()`
    - `reskate.menu.is_option_disabled(name)`
    - `reskate.menu.disabled_options()`
  - Frostbite pause menu tabs and submenu rows are dynamically checked against disabled options in `native_menu.cpp`.
  - Splitscreen guest player 2 disables "Store", "Social", "Hub", "Mod Options", and "Settings" entirely via `Mods/splitscreen/plugin/main.lua`.

### Decision 70: CPU Topology Partitioning Threshold & Priority Elevation (Player 2 Slow Motion Resolution)
- **Root Cause of Slow Motion**:
  - Frostbite (`Skate.exe`) utilizes a multi-threaded job worker pool (culling, render, physics simulation, streaming, audio).
  - Previously, `half_affinity_mask` divided system processors in half if `bits.size() >= 4`. On 6-core / 12-thread CPUs (such as AMD Ryzen 5 7600), guest process affinity was choked to only 3 logical cores (`0x38`).
  - Choked worker threads caused Frostbite's main game/physics loop to drop from 60 ticks/s to 50.4 ticks/s, resulting in a ~19.2% slow motion dilation.
- **Topology Partitioning Threshold**:
  - `half_affinity_mask` now requires at least 16 logical processors (`bits.size() >= 16`) before partitioning CPU affinity into disjoint halves.
  - On systems with fewer than 16 logical threads, `half_affinity_mask` returns 0, allowing both instances to dynamically utilize all available CPU cores. If an instance inherited a restricted mask from a parent or launcher, it is restored to `system_mask`.
- **Anti-Starvation Process Tuning**:
  - Engages high-resolution timer periods via `timeBeginPeriod(1)`.
  - Disables Windows EcoQoS / Power Throttling on background windows (`PROCESS_POWER_THROTTLING_EXECUTION_SPEED` set to 0).
  - Elevates process priority to `ABOVE_NORMAL_PRIORITY_CLASS` for both instances to prevent Windows scheduler foreground boost starvation.

### Decision 71: Guest Social & Multiplayer Menu Page Suppression (Bug 2 Resolution)
- **Top Tab Curation**:
  - `missing_tabs` in `native_menu_view.h` and tab injection in `native_menu.cpp` respect `is_native_menu_option_disabled("Multiplayer")` and `is_native_menu_option_disabled("Splitscreen")`.
  - When "Multiplayer" is disabled via Luau API, ReSkate's slot 0 Multiplayer page is completely excluded from the guest pause menu.
  - Native Social / Hub tabs (`ID_MENU_HUB`, `ID_MENU_SOCIAL`) are also filtered when disabled.
  - Player 2 pause menu retains only Map and Skater Customization (CAS), leaving online social/multiplayer screens inaccessible.

### Decision 72: Pause Side Menu Option Filtering API (Bug 3 Resolution)
- **General Side Menu Filtering**:
  - `filter_pause_side_menus` scans pause menu lists (`has_quit || (has_settings && has_skatepedia)`) and filters items matching `is_native_menu_option_disabled(s)`.
  - Does not modify non-pause lists (such as trick lists, cosmetic inventories, or challenges).
  - `is_native_menu_option_disabled` verifies exact matches and substring matches without matching short false positives.
  - Exposes `reskate.menu.disable_side_option`, `reskate.menu.enable_side_option`, and `reskate.menu.is_side_option_disabled` alongside `disable_option`.
  - In `Mods/splitscreen/plugin/main.lua`, Player 2 disables "Settings", "Experimental Settings", "Report", "Feedback", and "Credits".

### Decision 73: Modular SDK Architecture & Version 4 Upstream Pull Request Strategy
- **Strict Compliance with `AGENTS.md`**:
  - ReSkate's founding principle dictates: *"The SDK offers general APIs, not modes. No C++ that knows one particular game mode, menu or feature that a plugin could provide."*
  - Over Versions 1 through 3, C++ additions are kept functional and tested internally against `D:\Test Reskate`.
  - In Version 4, the entire codebase undergoes a rigorous architectural audit:
    1. **C++ Scope**: Win32 process spawning, Job Object management, borderless `SetWindowPos`, ProtoInput fake focus, XInput slot hook virtualization, WASAPI volume matrix hooks, and profile redirect hooks.
    2. **Luau Scope**: All menus, HUD overlays, layout sizing, display assignment dropdowns, auto-optimizer feedback loops, collision toggles, traffic controls, and IPC message handling.
    3. **Modular Subsystems**: C++ primitives are exposed as general building blocks (`reskate.process`, `reskate.window`, `reskate.input`, `reskate.audio`) so any future modder (e.g. multi-window replay tools, secondary camera monitors, custom controller remappers) can use them without touching C++.
- **Single Packaging Gate at Version 4**:
  - No public Thunderstore upload or upstream GitHub PR is submitted during Versions 1 through 3. All milestone builds remain internal to `D:\Test Reskate` until Version 4's SDK streamlining, future-proofing, and test suites are 100% verified.

### Decision 74: Dynamic Multi-Instance Join & Dropout Orchestration (1-4 Players)
- **Dynamic "Press START to Join" for All Controllers**:
  - Eliminates hardcoded 2-player assumptions.
  - Any connected physical gamepad not currently assigned to an active instance (P2 on Pad 1, P3 on Pad 2, P4 on Pad 3) can press **START** at any time during freeskate to initiate a two-step join.
  - First press arms the 5-second join confirmation window; second press confirms and launches that specific guest instance (`-slot <n> -pad-slot <p>`).
- **Dynamic Re-Tiling on Dropout**:
  - When any guest instance exits (via pause menu "Drop Out" or Host despawn in the menu), the surviving instances dynamically recalculate their layout and snap to the new arrangement (4P &rarr; 3P T-split &rarr; 2P split &rarr; 1P fullscreen) without world pauses or game restarts.

### Decision 75: 3-Player T-Split & 4-Player 2x2 Quadrant Grid Layout Mathematics
- **Standard Single-Display Arrangements**:
  - **3 Players (Top Host T-Split)**:
    - Host (P1) receives the full top half `(0, 0, W, H/2)`.
    - Guest 1 (P2) receives the bottom-left quarter `(0, H/2, W/2, H/2)`.
    - Guest 2 (P3) receives the bottom-right quarter `(W/2, H/2, W/2, H/2)`.
    - When `preserve_aspect_ratio` is enabled, 16:9 aspect-fitting is applied within each allocated rectangle with dark slate backing framing.
  - **4 Players (2x2 Quadrant Grid)**:
    - Viewport 1 (Top-Left): `(0, 0, W/2, H/2)`
    - Viewport 2 (Top-Right): `(W/2, 0, W/2, H/2)`
    - Viewport 3 (Bottom-Left): `(0, H/2, W/2, H/2)`
    - Viewport 4 (Bottom-Right): `(W/2, H/2, W/2, H/2)`

### Decision 76: Unified Monitor Management UI with Per-Player-Count Storage
- **Unified Monitor Management Panel**:
  - Replaces disparate layout, display, and HDR submenus with a single, intuitive interface under **MULTIPLAYER &rarr; SPLITSCREEN**:
    - **Target Player Count Dropdown**: `[ 2 Players | 3 Players | 4 Players ]`.
    - **Independent Per-Count Storage**: Stores discrete layout topology configurations in `reskate.storage` (`monitor_config_2p`, `monitor_config_3p`, `monitor_config_4p`) so switching from 2 to 4 players automatically loads the player's saved preferences for that party size.
    - **Visual Monitor Topology**: Renders real-time spatial monitor cards reflecting exact OS desktop coordinates, resolutions, and aspect ratios.
    - **Per-Monitor Mode & HDR Toggles**:
      - Layout Toggle: `[ Horizontal | Vertical ]` (functional when exactly 2 players share that display; greyed out if 1 or 3+ players).
      - HDR Toggle: `[ HDR: On / Off ]` (enabled only if Windows reports OS HDR support for that display adapter).
    - **Interactive Player Assignor**: Displays a bottom row of player chips `[ P1 ] [ P2 ] [ P3 ] [ P4 ]` colored in quad theme. The user selects a player chip, then selects a monitor to assign that player to that screen.

### Decision 77: 4-Way Audio Architecture (Combined DJ & Split Pure-SFX Routing)
- **Generalized Multi-Instance Audio Routing**:
  - **Combined Audio Mode (Default)**: All active instances output full stereo (1.0, 1.0). Guests (P2–P4) have native soundtrack/menu music muted, allowing Host (P1) to act as the single Music Authority (DJ) broadcasting soundtrack audio across both physical speakers for everyone with zero music clash.
  - **Separated Audio Mode (Split Mode)**:
    - **2 Players**: P1 = Left (1.0, 0.0), P2 = Right (0.0, 1.0).
    - **3 Players**: P1 = Combined (1.0, 1.0), P2 = Left (1.0, 0.0), P3 = Right (0.0, 1.0).
    - **4 Players**: Left-side instances (P1 & P3 in 2x2 grid, or left monitor) = Left (1.0, 0.0); Right-side instances (P2 & P4 in 2x2 grid, or right monitor) = Right (0.0, 1.0).
    - **Pure-SFX Focus**: In Split Audio mode, soundtrack and menu music are silenced across all instances (`dur >= 30`), completely avoiding distorted downmixes and crushed audio. Each skater hears pure, crisp board-feel SFX and 3D world sounds in their designated ear.
  - **Environmental Music Grab (L3)**:
    - Guests grabbing world radio/boombox music via L3 replicate their grab request over IPC to Host, prompting Host to switch to the grabbed playlist across all channels in Combined Audio.
  - **Singleplayer Audio Isolation**:
    - Removed profile-active false positives from splitscreen active checks, ensuring singleplayer runs in pristine default stereo (1.0, 1.0) without inadvertent panning.

### Decision 78: Dynamic Auto-Optimization Reset on Player Join
- **Workload Re-Evaluation**:
  - Running 3 or 4 concurrent `Skate.exe` instances imposes significant extra draw call and GPU compute demands.
  - When `Automatically Optimize` is enabled in splitscreen settings, spawning or dropping a player resets the 15-second optimization dial-in timer (`opt_window_start = now`).
  - The rolling frametime sampler evaluates performance under the new multi-instance workload and steps down graphics tiers if the target framerate budget is exceeded, maintaining locked 30, 60, or 120 FPS.

### Decision 79: Quad-Player Color Palette & In-Tile CAS Maximize Grid Restore
- **Quad Player Color Scheme**:
  - Standardized color accents across nametags, overhead chevrons, viewport badges, and UI chips:
    - **Player 1**: Cyan (`#00d2ff`)
    - **Player 2**: Orange (`#ff9900`)
    - **Player 3**: Lime Green (`#00ff66`)
    - **Player 4**: Magenta / Pink (`#ff00aa`)
- **CAS [R3] Fullscreen Maximize & Grid Restore**:
  - In a 3-player or 4-player session, any player opening Skater Customization (CAS) can click Right Stick (`[R3]`) to temporarily maximize their window to fullscreen borderless on their assigned display.
  - The other instances continue running underneath.
  - Pressing `[R3]` again or exiting CAS instantly snaps the window back into its allocated quadrant or T-split tile without displacing the other viewports.

### Decision 80: 5-Tab Categorized Splitscreen Management Interface
- **Categorized Menu Navigation**:
  - Re-organizes the Splitscreen menu panel into 5 dedicated tabs:
    1. **`[Players]`**: Session status, hardware pad connectivity, dynamic START-to-join monitor, manual spawn/despawn/teleport actions, and dedicated pad dropdowns for P1..P4.
    2. **`[Displays]`**: The Unified Monitor Management UI with real-time topology visualization, player count dropdown (`2P`, `3P`, `4P`), per-monitor layout & HDR toggles, and click-to-assign player chips.
    3. **`[Audio]`**: Audio mode (Combined stereo vs. Position-based separated split), L/R channel flip toggle, and center-mix music controls.
    4. **`[Graphics]`**: Automatically Optimize toggle, target framerate selector (30, 60, 120 FPS), graphics preset selector, granular visual tiers, resolution scaling, and upscaling options.
    5. **`[Gameplay]`**: Skater physical collision toggle (Solid vs. Ghosted), world traffic & pedestrian density selector (High / Normal / Low / Off), and verbose diagnostic logging toggle.
- **Asymmetric Role Adaptations**:
  - Host (Player 1) sees all 5 tabs and retains full administrative control.
  - Guests (Players 2-4) see only their personal actions (Teleport to P1, Drop Out, Player Preferences [Stance, Invert, Rumble], and Viewport Badge toggle).

### Decision 81: Real-Time Auto-Optimization HUD Widget & Smart FPS Auto-Hide
- **Top-Right Optimization Status Pill**:
  - Whenever automatic optimization is actively sampling and adjusting settings (the 15-second dial-in window after player join/dropout or map reload), a sleek, semi-transparent HUD pill is rendered in the top-right corner of the host viewport (where the FPS counter lives):
    - Format: `Optimizing Graphics...  XX FPS (Target: YY FPS)`
    - Real-time rolling framerate is displayed and updated every frame.
- **Auto-Dismiss & Smart Restore**:
  - Once the 15-second dial-in window expires and settings lock, the "Optimizing..." widget is cleanly dismissed.
  - **Smart FPS Auto-Hide**:
    - If the user had *not* manually toggled "Show FPS Counter" ON in Graphics settings, the FPS counter is automatically removed along with the optimization widget, ensuring a clean screen during freeskate.
    - If the user *had* explicitly enabled "Show FPS Counter", the FPS display remains visible as requested.

### Decision 82: Displays Tab 3-Section Layout & In-Menu Safety Architecture
- **Displays Tab 3-Section Layout**:
  1. `Configuration Manager`: "Edit Display Layout For" dropdown (`2 Players`, `3 Players`, `4 Players`) and "Preserve 16:9 Aspect Ratio" toggle.
  2. `Player Assignment`: Identify Displays action button, vertical player list with dynamic per-display buttons (`[Display 1]`, `[Display 2]`, ...), lighting up the active display and updating instantly.
  3. `Monitor Configuration`: Per-display card showing resolution, primary flag, occupied players, per-monitor HDR toggle, and an orientation toggle (`Split: Horizontal / Vertical`) rendered when exactly 2 players share that monitor.
- **In-Menu Safety Architecture**:
  - All storage serialization (`reskate.storage.set`) converted to pure 1-to-N lists or string-keyed dictionaries to prevent JSON format exceptions.
  - Page builder callback is fully wrapped in `pcall` with inline error recovery cards, preventing any transient error from ever terminating the plugin VM.

### Decision 83: Finalized Out-of-the-Box & Reset Defaults Configuration Matrix
- **1. Topology & Displays**:
  - Out-of-the-box 2-Player Split: **Horizontal (Top / Bottom split)**.
  - Aspect Ratio Preservation: **On (16:9 Pillarbox / Letterbox)** (maintains singleplayer camera FOV and perspective).
  - Multi-Monitor Initial Assignment: **Single Monitor by Default** (all players start sharing the Primary Display; multi-monitor tiling is configured on-demand in the Displays tab).
- **2. Audio Routing**:
  - Default Audio Mode: **Combined (Full Stereo)** (`full_both`).
  - Inverted Channels: **Off** (P1 Left, P2 Right).
  - Pan Spread: 75% pan / 25% bleed.
- **3. Graphics & Performance**:
  - Automatically Optimize Graphics: **On** (dynamically adapts fidelity to maintain target framerate).
  - Default Target Framerate: **60 FPS**.
  - Default Base Graphics Preset: **Medium**.
  - Resolution Scaling: Enabled with 90% floor; Sharpness default 50%.
- **4. Gameplay & HUD**:
  - Viewport Badges: **On** (quad-colored corner number indicators).
  - Controller Vibration: **Host Rumble: On**, **Guest Rumble: On**.
  - Diagnostics: **Verbose Logging: Off**.

### Decision 84: Framerate Parity, Target Framerate Synchronization & Primary Display Default
- **Removal of "Unlimited" Target Framerate**:
  - Uncapped rendering in multi-instance splitscreen causes DX12 GPU scheduling starvation where one instance monopolizes GPU compute (e.g. running at 200+ FPS) while others drop to ~25 FPS.
  - Allowed Target Framerate limits are strictly: `"30 FPS"`, `"60 FPS"`, and `"120 FPS"`. Any legacy uncapped value maps to `"60 FPS"`.
- **Authoritative In-Memory Framerate & Disk Revert Elimination**:
  - Target Framerate dropdown changes in Lua call `reskate.splitscreen.set_target_framerate(fps)` alone.
  - `apply_profile_container_settings_impl` calls `get_splitscreen_graphics_state(false)`, ensuring in-memory settings are authoritative and never clobbered by asynchronous disk persistence.
- **Rigid Guest Frame Rate Clamping**:
  - Guest instances derive target framerate directly from IPC shared memory and continuously enforce `ThreeLaneTimeRegulator.DefaultRenderFrequency` (`"30.0"`, `"60.0"`, or `"120.0"`), guaranteeing that guests never run unconstrained.
- **Primary Display Default Assignment**:
  - Default monitor assignments dynamically detect the Windows Primary Display (`is_primary == true`) or current host window monitor, ensuring instances remain on the display the game launched on rather than forcing Display 1 (index 0).
- **Auto-Optimizer Scope Definition**:
  - Explicitly documents and communicates to the user that Auto-Optimizer manages compute-scaling parameters (Presets, Dynamic Resolution, Upscaler Quality, Shadows, AO, Lighting, Effects, Mesh, Post-Process) while preserving user control over hardware/aesthetic choices (Target FPS, VSync, Upscaler Method, Textures, Ray-Tracing).

### Decision 85: Multi-Monitor Arbitrary Assignment, Minimum Baseline Preset & Cross-Instance Parity
- **Default Baseline Preset to Minimum ("Low")**:
  - Out-of-the-box and reset splitscreen graphics preset is changed from `"Medium"` to `"Low"` (minimum) across `SplitscreenIPCState`, `SplitscreenGraphicsState`, `ServiceContext`, `splitscreen.T` seeding, and `main.lua`. This guarantees optimal GPU headroom across 2–4 simultaneous instances on a single system.
- **Arbitrary Multi-Monitor Layout Freedom**:
  - `ensure_distinct_monitors_for_layout` clamped indices to `< monitor_count` without forcibly separating players sharing a monitor. When P1 and P2 share Monitor 2 and P3 is on Monitor 3, P2 is no longer displaced to Monitor 3.
  - Process creation viewport calculation in `splitscreen_spawn.cpp` now uses `compute_assigned_viewports_win32`, ensuring guest processes spawn with exact layout dimensions for their assigned display.
- **Total Cross-Instance Graphics Parity**:
  - In `apply_profile_container_settings_impl`, individual settings in `parsed_opts` are now applied unconditionally (not restricted to `"Custom"` preset), ensuring all instances reflect identical shadows, AO, mesh, lighting, and effects.
- **Uncapped / Unlimited Framerate Elimination**:
  - Removed `"Unlimited"` from `Launcher/game_settings.cpp`.
  - In `graphics_labels.cpp`, `plan_labels` truncates `target_uncapped_present_tltr` when `is_splitscreen_profile_active()` is true, ensuring the native pause menu only offers 30, 60, and 120 FPS.
- **Authoritative Framerate Regulation (60 -> 120 FPS Fix)**:
  - `set_splitscreen_graphics_state` unconditionally queues `fps_reapply_ticks = 20`, `pending_preset_update = true`, and `pending_fps_update = true`, forcing the game engine to reapply the time regulator when changing between 60 FPS and 120 FPS.
  - Added periodic 60-tick regulation reinforcement in `splitscreen_service.cpp`.

### Decision 86: Widget String Length Compliance, Controller Menu Navigation Isolation & Aspect Ratio Guidance
- **Widget String Limit Compliance (<300 chars)**:
  - Fixed graphics menu build crash caused by `ui:note` exceeding ReSkate's strict 300-character widget length limit (307 characters).
  - Partitioned into two concise, informative notes (<150 chars each) detailing auto-optimizer dynamic scaling and manual hardware preferences.
  - Restored full rendering of the Graphics tab, including the "Show FPS Counter" overlay toggle and all post-processing controls.
- **Controller Menu Navigation Isolation**:
  - In `Extension/UI/Overlay/overlay_input.cpp:read_controller_sample()`, singleplayer previously OR-merged buttons and sticks across all 4 XInput slots into a unified menu sample.
  - In multi-instance splitscreen (and when multiple physical gamepads are connected), menu navigation is now strictly isolated to the instance's assigned controller (`get_player_pad(0)` for Host/Player 1, and `get_player_pad(guest_slot)` for Guest instances). Non-assigned controllers are ignored during menu polling, preventing other players' controllers from navigating or altering menu options.
- **Aspect Ratio Architecture & Guidance**:
  - Documented engine architectural constraint: Frostbite sets its DirectX 12 swapchain and camera projection matrix strictly at process boot based on startup window parameters (`-Window.Width` / `-Window.Height`).
  - Guests spawn directly in the tile aspect ratio (e.g. 32:9) and thus project a native ultra-wide FOV without distortion. Host (P1) is already running in 16:9 monitor mode; tiling edge-to-edge on a single monitor causes Windows DWM to scale the 16:9 swapchain into 32:9.
  - "Preserve 16:9 Aspect Ratio" is confirmed as the necessary, mathematically distortion-free mode for single-monitor splits, maintaining 16:9 framing for both Host and Guests. Added an informative in-menu note clarifying this when Preserve 16:9 is disabled.

  - `set_splitscreen_graphics_state` queues `c.fps_reapply_ticks = 20` and `c.pending_fps_update = true` unconditionally so framerate changes apply immediately on the game thread.
  - Host and Guest both enforce `ThreeLaneTimeRegulator.DefaultRenderFrequency` (`"30.0"`, `"60.0"`, or `"120.0"`) every 30–60 ticks.
- **Dedicated Primary Display API & Reset Persistence**:
  - Added `reskate.splitscreen.get_primary_monitor()` engine API.
  - Resetting to defaults in `main.lua` explicitly generates and persists `monitor_config_2p`, `monitor_config_3p`, and `monitor_config_4p` targeting the Windows Primary Display.

### Decision 87: Frostbite Runtime Display Re-initialization, 120 FPS Native Key Parity & Continuous Auto-Optimization
- **Issue 1 Fix (P1 Graphics Dynamic Update in Auto-Optimizer)**:
  - Removed brittle `reskate.session.active()` guard that held warmup active indefinitely on local loopback.
  - Replaced rigid 4.0s / 15.0s countdown cutoff (`OPT_WINDOW_DURATION`) with continuous steady-state monitoring: when performance is within budget for 4 seconds without stepping down, the optimizer saves its profile to storage (`save_optimized_graphics_config`) and continues monitoring quietly.
  - Toggling "Automatically Optimize Graphics" ON in the UI now immediately resets evaluation timers, allowing real-time step adjustments.
  - In `set_tier_level`: added explicit `reskate.splitscreen.request_tier_rebuild()` to ensure quality steps immediately trigger in-engine pipeline recompilation on Host.
- **Issue 2 Fix (120 FPS Clamping to 30 FPS Resolved)**:
  - Root Cause: Skate's Frostbite `TierManager` only defines three choices for `Target Framerate`: `target_30_present_tltr` (30 FPS), `target_60_present_tltr` (60 FPS), and `target_uncapped_present_tltr` (Uncapped). When passing `"target_120_present"`, TierManager failed choice validation and defaulted to index 0 (30 FPS). Additionally, previous code in `graphics_labels.cpp` mutated `*count_ptr = choices - 1`, truncating the choice array in memory.
  - Solution:
    - Removed memory count truncation from `graphics_labels.cpp`.
    - In `graphics_labels.cpp`, mapped `target_uncapped_present_tltr` to display as `"120 FPS"` during splitscreen (`is_splitscreen_profile_active()`).
    - In `splitscreen_graphics.cpp` and `splitscreen_service.cpp`, mapped `"120 FPS"` to `"target_uncapped_present_tltr"`.
    - `ThreeLaneTimeRegulator.DefaultRenderFrequency` is set to `"120.0"`.
    - TierManager successfully accepts the choice without falling back, and Frostbite's regulator caps the frame rate at exactly 120 FPS across all instances.
- **Issue 3 Implementation (P1 Frostbite Runtime Resolution Re-initialization)**:
  - Enabled Frostbite runtime display re-initialization on Host (P1) using `execute_contract` (`0x18c7640`), `get_context_contract` (`0x18c6f90`), and `reload_settings_contract` (`0x18d3360`).
  - Added `lua_startup::apply_runtime_display_resolution(width, height)`: executes Lua script updating `Window.Width`, `Window.Height`, `RenderDevice.FullscreenWidth`, and `RenderDevice.FullscreenHeight`, then invokes native `reload_settings(*settings_manager)`.
  - When splitscreen starts and tiles windows (e.g. 1920x540 for 32:9 or 960x1080 for 8:9), `tile_windows_edge_to_edge` invokes `apply_runtime_display_resolution` with Host's new dimensions. Frostbite re-evaluates its swapchain and camera projection aspect ratio, eliminating squishing/distortion on P1 when "Preserve 16:9" is disabled.
  - When splitscreen ends and singleplayer is restored, `restore_host_window` restores Frostbite back to original fullscreen dimensions (e.g. 1920x1080).

### Decision 88: Multi-Instance Resource Scaling & Contention Elimination (RAM & Throughput Optimization)
- **Root Cause Analysis of 3-4 Player Performance Bottlenecks**:
  1. **Thread Pool Contention (~70% CPU Underutilization)**:
     - Frostbite's `JobManager` auto-detects system logical core counts and creates 16-24 worker threads per process. 4 running instances create 64-96 high-priority threads contending for 12-16 CPU cores. Context-switch thrashing and L3 cache invalidations degrade throughput while leaving overall CPU utilization around ~70% due to lock spinwaits.
  2. **Memory Bloat (24+ GB RAM Footprint)**:
     - Each independent `Skate.exe` allocates its own full texture streaming pool (2-4 GB) and mesh geometry caches, scaling RAM usage to 20-30 GB and causing paging stalls on systems with 16-32 GB RAM.
  3. **DXGI / DWM Presentation Serialization (~60% GPU Underutilization)**:
     - 4 borderless popups presenting simultaneously via DXGI flip-model experience composition queue latency and vertical blank mutex stalls in `dxgkrnl.sys`, preventing the GPU from achieving full pipeline saturation.
- **Architectural Solutions Implemented in Phase 8**:
  - **Thread Pool Worker Budgeting**: In `splitscreen_spawn.cpp`, launch secondary instances with clamped worker thread limits (`-JobManager.MaxWorkerThreads <n> -JobManager.ConcurrentWorkerThreadCount <n>` budgeted as `num_logical_cores / total_instances`), ensuring total worker threads match physical hardware.
  - **Scaled Texture Streaming Memory Pools**: Pass `-TextureStreaming.PoolSizeMB 512 -RenderDevice.TextureStreamingMemoryBudgetMB 512 -RenderDevice.RenderAheadLimit 1 -RenderDevice.TripleBufferingEnable 0` to guest instances. Reduces per-guest memory footprint by 50-60% without affecting Player 1 visual quality.
  - **DXGI Tear & Latency Unblocking**: Enforce `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` / `DXGI_PRESENT_ALLOW_TEARING` and `IDXGIDevice1::SetMaximumFrameLatency(1)` across all instances to prevent composition blocking stalls.
  - **Working Set Trimming**: Periodically invoke Win32 `SetProcessWorkingSetSizeEx` during level transitions to return unused physical memory pages to the OS.
### Decision 89: Permanent Online Multiplayer Isolation & Safety Lockout Architecture
- **Strategic Pivot**:
  - Online multiplayer guest support (multiplexing 1–4 couch players over a single SteamID onto `ReSkateServer.exe` or remote P2P hosts) is permanently scrapped to avoid protocol complexity, server-side `routed_source` security exceptions, and multi-player bandwidth/desync debt.
  - Splitscreen is dedicated 100% to self-contained local couch co-op over local loopback (`127.0.0.1:25200`).
- **6-Point Isolation & UX Specification**:
  1. **Dedicated Safety Lockout Phase (Phase 7)**:
     - Implemented as its own dedicated phase (**Phase 7: Version 3 - Multiplayer Session Isolation & Safety Lockout**) prior to **Phase 8 (Version 4 - Performance, SDK Streamlining & Public Release)**.
  2. **Online-to-Splitscreen Guard (Hard Guard Toast)**:
     - If Player 1 is already connected to or hosting an online multiplayer session, pressing START on Controller 2–4 or clicking "Spawn Guest" is refused with a toast: *"Cannot start splitscreen while connected online. Disconnect to start couch co-op."*
  3. **Browsable Tabs with Disabled Action Buttons**:
     - While 1+ guests are active, the **Server Browser**, **Quick Match**, and **Host** tabs in the Multiplayer menu remain clickable and browsable, but all **Join / Connect / Host** action buttons are disabled (`ImGui::BeginDisabled`) with explanatory tooltips.
  4. **Steam Presence Suppression & Invite Toast**:
     - Steam Rich Presence and lobby advertisement are suppressed/hidden during splitscreen so remote friends cannot attempt to join P1's `127.0.0.1` loopback session.
     - Incoming Steam invites are blocked with a non-disruptive toast: *"Cannot join online lobby while splitscreen is active."*
  5. **Console & API Command Guarding**:
     - `Extension/Multiplayer/Session/session_commands.cpp` intercepts `join` and `host` commands, blocking any non-loopback session creation/connection while `active_guest_count() > 0`.
  6. **Immediate Dynamic Auto-Unlock on Guest Dropout**:
     - As soon as all guests leave (guest count drops to 0), P1's loopback session tears down cleanly, Steam Rich Presence restores, and all online multiplayer action buttons re-enable immediately with zero restart required.

### Decision 90: Upstream `origin/main` (`8515e164`) Rebase Integrations & Compatibility
- **Integrated Engine & Plugin Infrastructure**:
  - **`reskate.input.key` Guest Keyboard Isolation (`952e9d41`, `plugin_game_runtime.cpp`)**: Gated `RealGame::key_down` with `!splitscreen::is_guest()` alongside upstream's `joystick::game_in_foreground() && !overlay::text_entry_open()`, ensuring background guest processes spoofing `GetForegroundWindow()` never read Player 1's physical keyboard presses via `reskate.input.key` while retaining virtual gamepad reads.
  - **Guest Mesh Pool Scaling (`aaab4f00`, `splitscreen_spawn.cpp`)**: `create_guest_environment_block` injects `RESKATE_MESH_POOL_MB=520` by default for child instances unless overridden in the host environment, capping Frostbite's mesh streaming pool on both San Vansterdam and custom maps regardless of the host's `RESKATE_MAP_MESH_POOL_MB` launcher setting.
  - **Same-Tick Plugin Teleports (`aaab4f00`, `client_tick.cpp`)**: `dingosdk::send_waiting_teleport()` runs immediately after `plugins::tick_plugin_settings()`, reducing spawn-to-P1 and `/tp` execution latency to a single frame.
  - **Sharp Plugin Fonts & Retained-Memory GC (`295a6b86`, `b4c82795`, `8515e164`, `plugin_overlay.cpp`, `plugin_vm.cpp`)**: Splitscreen's viewport badges (`d:text` scaled fonts) automatically select the sharpest font face nearest the pixel size, and the plugin VM uses retained-memory garbage collection (`collect_when_nearly_full`, 512 MB default heap, user-configurable `PLUGINS -> LIMITS`).
  - **Multi-Instance Engine & GPU Stall Fixes (`8597e1bc`, `67593a1e`, `7aa2c6ed`)**: Integrated single-heap GI descriptor heap layout (`descriptor_heap_size.cpp`), macOS Wine job worker wait-state guards (`engine_tweaks.cpp`), and DLSS frame generation resource retention (`frame_generation_retain.cpp`).
  - **Host Menu Lobby Limit Clamping (`e4b7eacd`, `multiplayer_menu.cpp`)**: Phase 7 host lockout UI seamlessly preserves `ImGuiSliderFlags_AlwaysClamp` on `multiplayer_lobby_player_limit` (32 players).
  - **Permissions Registry (`plugin_manifest.cpp`, `plugin_approval.cpp`)**: Merged all 6 new upstream capabilities (`effects.game`, `screen.shader`, `world.shader`, `world.sets`, `skater.copy`, `files.folders`) with `"splitscreen"` for 71 total recognized permissions.

### Decision 91: Per-Instance Verbose Performance Telemetry & Phased Release Separation (Phase 9)
- **Structured Performance Logging Before Optimization (Slice 8.1)**:
  - Before applying aggressive thread-pool clamping, `RESKATE_MESH_POOL_MB` caps, or DXGI tearing changes in Slice 8.2, every `Skate.exe` instance must be able to emit quantitative telemetry.
  - When `is_verbose_logging()` is enabled, each instance logs periodic `[Splitscreen Perf]` snapshots containing: instance slot (`P1`..`P4`), active player count, Avg FPS / 1% low FPS / frame time (ms), Working Set & Private Commit MB (`GetProcessMemoryInfo`), DXGI local VRAM usage/budget (`IDXGIAdapter3::QueryVideoMemoryInfo`), process CPU %, thread count, and active render/pool limits.
  - Allows empirical side-by-side comparison across each Phase 8 optimization slice without guesswork.
- **Dedicated Hardening & Release Gate (Phase 9)**:
  - Separating **Phase 8** (performance & modular refactoring) from **Phase 9** (multi-round testing, bug fixing, upstream PR, and Thunderstore packaging) ensures multiple real-world playtest passes and regression fixes occur before anything is packaged as release-ready.

### Decision 92: Universal Plugin Tab-Injection & Tab-Filtering API (`reskate.menu.tab`, Slice 8.3)
- **Unified Target Model (`Pause Menu` & `Insert Overlay`)**:
  - `reskate.menu.tab(target, title, [opts,] build)` accepts normalized target identifiers spanning both ReSkate's native Pause Menu pages (`"pause.social"` / `"pause.multiplayer"`, `"pause.mod_options"`, `"pause.mod_manager"`) and `Insert` Overlay pages (`"overlay.multiplayer"`, `"overlay.skater"`, `"overlay.world"`, `"overlay.settings"`, `"overlay.hub"`).
- **Plug-n-Play Builder & Theme Adaptation**:
  - Passes the exact standard `ui` builder (`reskate.menu.page` widget set) to `build(ui)`.
  - The host renderer automatically adapts styles, controller navigation, and layout proportions to match either `hub_page.cpp` (Pause Menu 3840x2160 dark tiles & blue focus) or `skate_menu.cpp` (`Insert` overlay card kit), so plugin authors write UI logic once.
- **Nested Sub-Tabs Support**:
  - `ui:tabs(...)` invoked inside an injected tab renders as a secondary sub-tab bar inside the tab body (independent from the outer page tab strip), enabling multi-category plugin tabs such as Splitscreen's `Players | Displays | Audio | Graphics | Gameplay`.
- **Ordering, Scrolling Overflow & Zero Duplication**:
  - Tabs append at the end of the host strip by default, with optional `opts.order` / `opts.after` placement hints.
  - Exceeding strip width triggers clean horizontal scrolling / `<` `>` overflow controls.
  - Plugins using `reskate.menu.tab(...)` render exclusively inside their injected tab(s) without forcing an extra entry in the `PLUGINS` rail unless they also call `reskate.menu.page(...)`.
- **General C++ Tab-Filtering API**:
  - Exposes general C++ tab-visibility / filtering primitives under the `"menu"` permission (per-tab `opts.visible` predicates plus general host tab filtering APIs), replacing bespoke Splitscreen guest tab filtering in `native_menu.cpp` / `hub_page.cpp` with a general SDK tool any plugin can use.
- **Permission Gate**:
  - Reuses the existing `"menu"` manifest permission in `plugin_manifest.cpp` and includes unit tests in `Extension/Plugins/Test/plugin_tests.cpp` verifying plugins without `"menu"` permission are refused.