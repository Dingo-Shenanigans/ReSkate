# ReSkate structure

How the repository is laid out, what each part builds into, and where a feature's code lives.
For building and using ReSkate, see [README.md](README.md).

## What gets built

| Binary | Source | What it is |
|---|---|---|
| `ReSkateLauncher.exe` | `Launcher/` | the launcher: updates, Steam sign-in and game download, mods and profiles, starts the game, crash reporting |
| `ReSkate.dll` | `Runtime/` + `Extension/` + `Engine/` (+ `SpotifyHelper/`) | the runtime the launcher loads into `Skate.exe` |
| `ReSkateServer.exe` / `ReSkateServer` | `Server/` | the headless dedicated server (Windows and native Linux) |
| `ReSkateEmotePacker.exe` | `EmotePacker/` | packs `assets/emotes` into the chat emote pack |
| `dingosdk_builtin_packer` | `BuiltinPacker/` | packs `assets/builtin` into the built-in packs |
| `dingosdk_*_tests` | each module's `Test/` | regression tests, run with CTest |

Internally the project is still called **DingoSDK** (CMake options, target names).

## Layering

```
 Launcher/ ──launches──▶ Skate.exe ◀──injected── ReSkate.dll
                                                   │
                                     Runtime/      entry point, startup, per-frame tick, exports
                                       │
                                     Extension/    ReSkate's features and UI
                                       │
                                     Engine/Game/  native ABI, data models, per-build addresses
                                     Engine/Vfs/   mods, merging, content cache
                                     Engine/Resource/  Frostbite formats
                                     Engine/Core/  logging, console, hooks, crash reports
                                       │
                                     External/     third-party libraries

 Server/ (ReSkateServer) reuses Engine/Core and the multiplayer protocol, not the game.
```

Feature code never holds game addresses: everything tied to one `Skate.exe` build lives in
`Engine/Game/Build/<build>/` (see [Engine/Game](#enginegame)).

## Top level

```
ReSkate/
├── CMakeLists.txt, CMakePresets.json   build entry; presets vs2022-x64, vs2022-x64-dev, linux-x64, release, dev-release, linux-release
├── cmake/                 the build, split by area
├── Engine/                engine-level code shared by the DLL, launcher and server
├── Extension/             ReSkate's features (in ReSkate.dll)
├── Runtime/               ReSkate.dll entry point and lifecycle
├── Launcher/              ReSkateLauncher.exe
├── Server/                ReSkateServer (dedicated server)
├── SpotifyHelper/         Rust static library: the game as a Spotify Connect device
├── EmotePacker/           emote pack tool
├── BuiltinPacker/         built-in pack tool
├── External/              vendored third-party code, pinned and hashed
├── assets/                files embedded into the binaries
├── config/defaults/       default profile/settings JSON embedded into ReSkate.dll
├── contrib/               server hosting files, design notes, release script
├── README.md, LICENSE
└── .gitattributes, .gitignore
```

## `cmake/`

| File | Covers |
|---|---|
| `ProjectOptions.cmake` | `DINGOSDK_*` cache settings and `DINGOSDK_DEV_TOOLS`, version stamping (`reskate_version.h`, `version.rc`); the test options are in `CMakeLists.txt`, `Apps.cmake` and `CrashReport.cmake` |
| `Dependencies.cmake` | the `External/` libraries as static targets |
| `Core.cmake` | `Engine/` libraries: hooks, console core, launcher support, supported build |
| `Features.cmake` | `Extension/` feature libraries |
| `UI.cmake` | the ImGui overlay and PlayStation controller input |
| `Runtime.cmake` | `ReSkate.dll` (`dingosdk_runtime`), including the cargo build of `SpotifyHelper/` |
| `Apps.cmake` | launcher, server, packer tools, and most test executables |
| `CrashReport.cmake` | Sentry crash report client/upload, wired into the DLL, launcher and server |
| `ProfileData.cmake` | embed `config/defaults/` |
| `templates/` | generated headers: version, `version.rc`, crash/update config, profile defaults |

## `Engine/`

Loosely follows Frostbite's own layout.

### `Engine/Core/`
| Folder | Contents |
|---|---|
| `Console/` | command registry and console core |
| `Debug/` | crash reports: minidumps, report envelope, trace, upload |
| `Hooks/` | Detours hook helpers, and patches.h for table slots, import slots and code patches |
| `Json/` | JSON helpers over RapidJSON |
| `Log/` | spdlog-based logger, log paths, crash/event logging |
| `Platform/` | process injection, PE helpers, memory and path utilities, UTF-8/wide text, clocks |
| `Profiling/` | profiler and sampler |
| `Storage/` | SQLite save database |
| `Text/` | chat word filter; shared text helpers: ASCII case folding, hex, URL escaping |

### `Engine/Resource/`
Frostbite data formats: binary bundles, TOC, CAS codec (Oodle/zstd/LZ4), EBX documents (read, write, merge,
fixup repair), mesh sets, skeletons, textures, material grids, shader lookup.

### `Engine/Vfs/`
The virtual file system and modding pipeline:
- `initfs`, `game_archives`, `game_bundles`, `game_textures`, `native_db` — reading the game's data.
- `mod_list`, `mod_catalog`, `mod_item_sources`, `mod_items`, `mod_conflicts`, `mod_scoring` — the `Mods/` folder and `mods.json`, the items a mod adds and the ones a player leaves out of it.
- `board_shapes`, `board_shape_maker`, `board_shape_names.h` — a mod's decks as board shapes, all in the game at once: the shapes, the maker that turns a variant's board models into one that only adds, and what a shape's parts are called.
- `variant_additions_*` — explicit variant cooperation, native admission and private-asset projection planning.
- `mod_merge*` — merging mods into the game's data (overrides, combine, grid, textures, loading screens, layout, CAS store, the scan of each mod and its cache, the items left out of a mod, build stamp).
- `content_cache*`, `content_catalogs` — the merged-content cache and its install.
- `thunderstore_package`, `https_download` — Thunderstore packages.
- `mod_music`, `item_thumbnails`, `world_layer_scan`, `builtin_packs`.

### `Engine/Game/`
The game's native ABI and plain data models, no hooks:

| Folder | Contents |
|---|---|
| `Abi/` | native strings, data layouts, transforms, callback queue |
| `Build/` | `supported_build.h` (hashes, Steam depot/manifest pins), `fingerprint.h`, `image_identity`, `addresses.h` |
| `Build/20260929/` | one header per area with every address, fingerprint and patch for this `Skate.exe` build, as `addr::<area>::<name>` |
| `Input/` | controller bindings, PlayStation reports, voice input, a plugin's replacement pad output (`pad_output.h`), held gameplay options |
| `Multiplayer/` | session model and limits, tick/voice/distance settings, role commands, chat rate |
| `Profile/` | progression, player card, object persistence models |
| `Rendering/` | draw packets, graphics controls |
| `Settings/` | named settings, simulation time, multiplayer settings lock |
| `Skater/` | first person, velocity boost, skater body, the rider's animation values |
| `UI/` | game view, menu entries and scale, loading screen selection |
| `World/` | world model, layers, parks (rotation, randomization, editor), travel, custom level manifest, owned native bodies and their ray batches, and how one carries the local skater (`body_follow.h`: attachment, lease, refusal reasons, transform) |

## `Extension/`

ReSkate's features. Each folder is one area; most have a `console_commands.cpp` for its console
commands and a `Test/` folder.

| Folder | Feature |
|---|---|
| `Boot/` | offline boot, offline Steam, blocking EA app/services, user-data redirect, startup interventions, Discord presence, fatal dumps |
| `Assets/` | live mods (apply without restart), loose files, mod layers, multiplayer map download, map icons |
| `Console/` | built-in console commands, perf commands, memory ledger |
| `Customization/` | cosmetics catalog, item browser, local customization, player card, the board the player wears (the chosen shape put on their board) |
| `Input/` | whether a game menu is open, published once a tick for the input hooks (`native_menu_observation`): what plugins hide from the game is given back while one is; the selected controller source for plugin leases and capture |
| `Multiplayer/` | Steam lobbies, sessions, parties, voice and text chat (see below) |
| `Localization/` | the game's text as plugins change it (`reskate.strings`): the string-override store |
| `Music/` | local music, playlists and artwork, external players: Spotify, YouTube Music, Plex |
| `News/` | launcher/game news feed |
| `Objects/` | object placement and the Park Editor (`ParkEditor/`), park object sets, park mods, placement physics for plugins (`placement_physics`, `placement_adapters`: placed objects that move, and surfaces that move with them) |
| `Plugins/` | the Luau plugin host and its `reskate.*` API (see below) |
| `Profile/` | offline profile storage: skater, progress, missions, objects, preferences |
| `Progression/` | challenges, entitlements, neighborhood unlocks, fast travel unlock, rip score, board wear |
| `Rendering/` | graphics controls and labels, display startup, replay export, plugin particles and surface decals, plugins' world views (`world_views`: other views of the world drawn beside the game's own; `view_clip`: how one is kept to what is in front of its clip plane) and the detailed world kept loaded round them (`world_detail`), plugins' zoom and shift of the game's own view (`game_view_change`), the game's picture of the sun's shadows for plugins' world shaders (`sun_shadow`) |
| `ReplayKeyframes/` | replay keyframe curves and settings, and the replay editor's clock, timeline and camera keyframes as plugins read them (`replay_editor`, `replay_clock`) and put a copy of them back (`replay_restore`) |
| `Scripting/` | Lua startup, native blocking |
| `Settings/` | gameplay/native/user settings, input bindings, engine tweaks, replay drafts |
| `Skater/` | first person, noclip, free flight, physics tuning, no-bail, AI skaters, x-ray, breakable deck, launches and pad hiding for plugins, trick watch, pose offsets on the drawn pose, rail target choice and movement reads for plugins, a towed board sent to other players where it is drawn |
| `Throwdowns/` | native throwdowns, custom (plugin) modes, relay and wire format |
| `Trainer/` | trick trainer: waypoints, jumps, landings, presets |
| `Travel/` | location travel |
| `UI/` | the in-game UI (see below) |
| `World/` | level loading, loading screens, time/atmosphere (and `time_of_day_lighting`: the shadow and sky caches held off after a change of time), population, park rotation, world layers, engine guards, native bodies plugins own, which can also carry the local skater, the game's background sounds kept quiet for plugins (`ambience`), the sun moved, dimmed or coloured for plugins (`sun`), plugins' linked doorways that the skater and its board go through (`doorways`) and the holes they open in the level's collision (`world_holes`) |
| `AnimationStudio/` | animation core |

### `Extension/Multiplayer/`
| Folder | Contents |
|---|---|
| `Net/` | protocol, wire/delta/pose/sound codecs |
| `Steam/` | lobbies, server browser, transport and lanes, friend join, social |
| `Session/` | session state, send/receive, parties, commands, rooms, passwords |
| `Remote/` | remote skaters: native skater spawn, cosmetics, stand-ins for items this PC lacks (`stand_ins`), poses, audio, VFX, collision |
| `Hud/` | nametags, indicators, player UI |
| `Voice/` | voice capture and playback |

### `Extension/UI/`
| Folder | Contents |
|---|---|
| `Overlay/` | the ImGui overlay: the ReSkate menu (Insert) and its pages, console, chat and emotes, Park Editor panels, plugin pages, perf overlay, theme |
| `NativeMenu/` | pages built into the game's own menu (hub, multiplayer, throwdowns) |
| `Startup/` | startup window/splash |

Beside them: `hud_corner` hides skate.'s bottom left HUD for `reskate.hud.corner`; `hud_stack` puts the SDK's
own items into that corner's stack (and holds `with_ui_models`, the UI model registry under its lock, for the
SDK's HUD code); `score_line` and `score_line_hud` show a plugin's own line (trick names,
points, multiplier, the line's total) in skate.'s score HUD for `reskate.hud.score_line`, from a model of the
SDK's own, display only and never counted.

### `Extension/Plugins/`
The Luau plugin host. A plugin is a folder in `Mods/` with a `reskate-plugin.json`.
- `plugin_discovery`, `plugin_manifest` — find and read plugins.
- `plugin_vm`, `plugin_runtime`, `plugin_host` — the sandboxed Luau VM and plugin lifecycle.
- `plugin_api*.cpp` — the `reskate.*` API (game, world, physics, UI, more); `plugin_game*`, `plugin_camera`, `plugin_joystick`.
- `Test/` — the host tests, and in `Test/fixtures/` the plugins they load.
- `plugin_ui`, `plugin_sound`, `plugin_wave`, `plugin_stream_wave`, `plugin_music`, `plugin_vorbis` (Ogg), `plugin_http`, `plugin_session_feed`, `plugin_wire` — pages, audio, HTTP, multiplayer messages.
- `plugin_picture`, `plugin_api_picture` — [`reskate.picture`](https://docs.reskate.dev/plugins/api/picture): a picture composed
  from drawing steps and written as a PNG, drawn off the client thread (WIC for pictures, DirectWrite for fonts; Windows only).
- `plugin_zip_file` — a zip that is a file of a plugin's data folder ([`reskate.zip.list`, `reskate.files.unzip`](https://docs.reskate.dev/plugins/api/files)):
  listed from its directory alone, and unpacked off the client thread, each file streamed to disk and checked against its CRC.
- `plugin_font`, `plugin_font_directwrite` — [a plugin's own fonts](https://docs.reskate.dev/plugins/api/overlay#your-own-fonts) (its
  manifest's `fonts`), read by DirectWrite alone (Windows only): the loader `reskate.picture`'s texts share, a font's metrics for
  `d:measure`, and its glyphs as coverage for the texts drawn in it. `Extension/UI/Overlay/plugin_fonts` keeps those glyphs on
  pages (`glyph_pages.h`: their sizes, places and budget) that go to the GPU as plugins' pictures do, and draws the text.
- `plugin_api_system`, `plugin_secrets`, `plugin_upload` — what reaches outside the game, each behind its own permission:
  `reskate.ui.open_url` (`links`: a page of its `domains` in the player's browser, only from a press of one of its own buttons),
  `reskate.secrets` (sign-ins sealed with DPAPI beside its storage, sent only in a sign-in header to their hosts, never read back),
  `reskate.audio.game_mute` (`Extension/Music/game_mute`) and a web request's `body_file` and `issued_by` (`net.upload`: part of a
  file streamed, a megabyte at a time, to one of the manifest's `upload_hosts` that an answer named).
- `plugin_server_scope` — the plugins a dedicated server brought here, which run only on servers that require them.
- `plugin_commands` — the `plugin` console command.
- `plugin_effects`, `plugin_api_effects` — the permission, asset declarations and Lua calls for
  [plugin particles and decals](https://docs.reskate.dev/plugins/api/effects). `Extension/Rendering/plugin_effects`
  owns their native references, surface attachments and world lifetime.
- [Item origins and favorites](https://docs.reskate.dev/plugins/api/mods) — `reskate.mods.item_origins` and
  `reskate.menu.favorites`, read-only, for plugins that filter the item grids.
- [Other players' items](https://docs.reskate.dev/plugins/api/session#other-players-items) — `reskate.session.outfit` and
  `reskate.session.hide_items`, for plugins that choose what of other players' outfits shows.
- `reskate.hud.score_line` (permission `hud.score`) — a plugin's own line in skate.'s score HUD at the bottom
  left, display only; documented at its function in `plugin_api_world.cpp`, shown by `Extension/UI/score_line_hud`.

## `Runtime/`

`ReSkate.dll`'s lifecycle: `exports.cpp` (DLL exports), `bootstrap`, `runtime_init`, `runtime_state`,
`client_context`, `client_tick` (per-frame), `frame_timing`, `level_requests`, `request_scheduler`,
`menu_entry_hook`, `overlay_callbacks`, `console_bridge`.

## `Launcher/`

| Files | Contents |
|---|---|
| `main.cpp`, `launch` | entry point and starting/injecting the game |
| `updater` | ReSkate self-update from GitHub releases |
| `depot_output`, `game_settings` | supported game build download/verification and game settings |
| `mod_manager`, `mod_profiles`, `thunderstore` | mods, profiles (r2modman-compatible codes and `.r2z`), Thunderstore |
| `gui*.cpp` | the window: home, mods (browse, profiles), settings, sign-in, changelog, legal, gamepad |
| `crash_reporter` | crash reporting host |
| `Test/` | launcher tests |

## `Server/`

| Files | Contents |
|---|---|
| `main.cpp`, `server_engine`, `server_host`, `steam_server` | the server loop and Steam game server |
| `server_config` | `ReSkateServer.json` |
| `server_commands`, `server_votes`, `server_party`, `server_parks`, `server_map_update` | admin commands, votes, parties, parks, map updates |
| `roles.h`, `global_bans`, `server_words` | roles/permissions, bans, word filter |
| `board_check.h`, `speed_check.h` | anti-cheat checks |
| `server_plugins` | server-side plugins |
| `server_update`, `server_release` | self-update |
| `GUI/` | optional server window |
| `README.txt`, `README-linux.md`, `README-roles.txt`, `ROLES.md` | server docs |
| `Test/` | server tests and fixtures |

## `SpotifyHelper/`

Rust crate (`reskate-spotify`, librespot-based) built by cargo from `cmake/Runtime.cmake` as a static
library linked into `ReSkate.dll`. It makes the game a Spotify Connect device. Not built in Debug.

## `External/`

Vendored libraries, versions and hashes in `External/manifest.json` and [External/README.md](External/README.md):
Dear ImGui, Microsoft Detours, Luau, RapidJSON, spdlog, SQLite, LZ4, Zstandard, miniz, bcdec, stb_vorbis,
Valve's Steam networking headers, and fonts (Montserrat, Permanent Marker).

## `assets/` and `config/`

- `assets/launcher/` — launcher background and icons.
- `assets/emotes/` — chat emotes (`emotes.json`, `emotes.png`).
- `assets/builtin/` — built-in packs (`throwdown_menu.zip`).
- `assets/*.jpg|png` — splash, music artwork.
- `config/defaults/` — default `profile.json`, `progress.json`, `settings.json`, `options.json`,
  `challenges.json`, `location-travel.json`, `object-dropper.json`, `news.json`, `manifest.json`.

## `contrib/`

| Path | Contents |
|---|---|
| `pterodactyl/` | Pterodactyl egg for hosting the server |
| `reskate-server.service`, `setup-linux-server-libs.sh` | Linux server setup |
| `package_release_zip.py` | packs release zips |
| `*.md` | design notes for individual features |
| `Test/` | tests for contrib scripts |

Plugin mods (the ports of former built-in features, the test plugins, Fit Check, Animator Studio) are not
in the repository. Maintainers keep them in `contrib/plugins/`, which is ignored.

A plugin mod's folder looks like:

```
<plugin>/
├── reskate-plugin.json   plugin manifest
├── manifest.json         Thunderstore manifest
├── plugin/main.lua       entry point (+ other modules, tests.lua)
└── images/, sounds/, data/   optional assets
```

## Tests

Tests live in a `Test/` folder beside the code they cover (about 135 files) and build as
`dingosdk_*_tests` executables. Turn groups on with `DINGOSDK_BUILD_MULTIPLAYER_TESTS`,
`DINGOSDK_BUILD_LAUNCHER_TESTS`, `DINGOSDK_BUILD_PARK_EDITOR_TESTS`, `DINGOSDK_BUILD_CRASH_REPORT_TESTS`
and `DINGOSDK_BUILD_PLUGIN_TESTS`, then run `ctest --test-dir build/vs2022-x64 -C Release`.
