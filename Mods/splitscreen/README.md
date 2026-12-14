# Splitscreen Co-Op for ReSkate

Local 2–4 player couch co-op splitscreen mod for ReSkate.

## Features
- **2–4 Player Local Co-Op**: Play with up to 4 players on one PC across San Vansterdam and custom maps, in both Online and Offline Mode.
- **Drop-In / Drop-Out (START-to-Join)**: Press **START** on any unassigned controller to join immediately (including concurrent joins) without waiting on other loading instances, or drop out cleanly at any time.
- **Isolated Controller Routing & Hot-Swap Recovery**: Each player's controller is strictly isolated to their own instance with zero input bleed, per-player rumble isolation, and automatic disconnect/reconnect recovery.
- **Flexible Single- and Multi-Monitor Layouts**:
  - **2P**: Horizontal (Top/Bottom), Vertical (Left/Right), or Dual-Monitor Fullscreen.
  - **3P**: T-Split or Multi-Monitor per-display assignment.
  - **4P**: 2×2 Quad Grid or Multi-Monitor per-display assignment.
- **Isolated Splitscreen Graphics Profile & Auto-Optimizer**: Independent `splitscreen.T` profile (leaving your singleplayer `skate.T` untouched) with live in-place `TierManager` updates, per-monitor HDR, target minimum FPS pacing (30–240 FPS), and automatic quality convergence.
- **Separated or Combined Audio**: Route audio combined, split stereo (left/right), muted for guests, or inverted, with host-synced environmental soundtrack playback.
- **Safe Ground Placement & Sequential Map Switching**: Joining players spawn safely around Player 1 (P2 left, P3 right, P4 behind), and custom/retail map transitions coordinate sequentially across all instances.
- **Online Session Safety**: Automatically locks external online multiplayer actions while splitscreen is active and restores normal online access once all guests drop out.

## Quick Start
1. Connect 2–4 XInput controllers to your PC.
2. Launch ReSkate (Online or Offline Mode).
3. Press **START** on Player 2–4's controller to join, **or** open the pause menu → **MULTIPLAYER → SPLITSCREEN** (or **PLUGINS → Splitscreen**) to configure displays, layouts, audio, and graphics.

## Chat Commands
- `/ss` or `/splitscreen` — Toggle splitscreen co-op or view status
- `/ss spawn` — Spawn Player 2
- `/ss despawn` or `/dropout` — Despawn guests or drop out of the co-op session
- `/ss layout [horizontal|vertical|multi]` — Switch screen layout
- `/ss audio [combined|separated|mute|invert]` — Configure audio routing
- `/ss tp` or `/tp` — Regroup / teleport guest(s) to Player 1
