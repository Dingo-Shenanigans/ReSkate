# Splitscreen Co-Op for ReSkate

Local 2-player splitscreen multiplayer mod for ReSkate.

## Features
- **Local 2-Player Co-Op**: Play on the same PC with a friend in San Vansterdam.
- **Isolated Controller Routing**: Controller 1 drives Player 1 and Controller 2 drives Player 2 without input bleed or shared control.
- **Independent Stance & Physics**: Individual board mounting, physics collision groups, and momentum tracking.
- **Controller Disconnect Recovery**: Viewport-isolated warning banner when a controller disconnects, with indefinite hold and automatic recovery upon reconnection while the other player continues uninterrupted.
- **Horizontal, Vertical & Dual-Monitor Layouts**: Choose between Top/Bottom, Left/Right, or Dual-Monitor Fullscreen split configurations.
- **Custom Splitscreen Graphics Settings**: Independent `splitscreen.T` graphics profile with live in-place `TierManager` updates across Display (per-instance Player 1 & Player 2 HDR), Graphics Preset, Frame Rate, Resolution Scaling, Upscaling (DLSS / FSR / XeSS / AA), and all 12 individual Graphics quality settings.
- **In-Game Menu**: Accessible under the **MULTIPLAYER > SPLITSCREEN** tab and the **PLUGINS > Splitscreen** menu.
- **Session Safety**: Automatically disables when joining an online multiplayer session to prevent conflicts.

## Controls
1. Connect two controllers to your PC.
2. Open the menu (`F1` or `Back / Select` on your gamepad).
3. Go to **MULTIPLAYER** &rarr; **SPLITSCREEN** (or **PLUGINS** &rarr; **Splitscreen**).
4. Click **Enable Splitscreen** or **Spawn Player 2**.
5. Use Controller 1 for Player 1 and Controller 2 for Player 2.

## Chat Commands
- `/ss` or `/splitscreen` - Toggle splitscreen co-op or check status
- `/ss spawn` - Spawn Player 2
- `/ss despawn` or `/dropout` - Despawn Player 2 or drop out of co-op session
- `/ss layout [horizontal|vertical|multi]` - Switch screen layout
- `/ss audio [combined|separated|mute|invert]` - Configure audio routing
- `/ss tp` or `/tp` - Regroup / teleport Player 2 to Player 1
