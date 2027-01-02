add_library(dingosdk_runtime SHARED
    Runtime/runtime_init.cpp
    Extension/Objects/placement_physics.cpp
    Extension/Objects/placement_adapters.cpp
    Extension/Skater/skater_movement.cpp
    Runtime/runtime_state.cpp
    Runtime/client_tick.cpp
    Runtime/frame_timing.cpp
    Runtime/client_context.cpp
    Runtime/level_requests.cpp
    Runtime/overlay_callbacks.cpp
    Runtime/console_bridge.cpp
    Runtime/menu_entry_hook.cpp
    Extension/Input/native_input_source.cpp
    Extension/Input/input_source_environment.cpp
    Engine/Game/Abi/native_data.cpp
    Extension/Console/commands.cpp
    Extension/Console/perf_commands.cpp
    Extension/Console/memory_ledger.cpp
    Extension/Skater/console_commands.cpp
    Extension/Multiplayer/console_commands.cpp
    Extension/Customization/console_commands.cpp
    Extension/Multiplayer/Session/session.cpp
    Extension/Multiplayer/Session/session_view.cpp
    Extension/Multiplayer/Session/session_send.cpp
    Extension/Multiplayer/Session/session_receive.cpp
    Extension/Multiplayer/Session/session_commands.cpp
    Extension/Multiplayer/Session/session_party.cpp
    Extension/Multiplayer/Session/party_book.cpp
    Extension/UI/NativeMenu/native_menu.cpp
    Extension/UI/NativeMenu/throwdown_menu.cpp
    Extension/UI/NativeMenu/native_menu_rows.cpp
    Extension/UI/NativeMenu/native_menu_multiplayer.cpp
    Extension/UI/NativeMenu/ui_sound.cpp
    Extension/UI/NativeMenu/native_hub.cpp
    Extension/UI/NativeMenu/native_backdrop.cpp
    Extension/UI/NativeMenu/native_menu_data.cpp
    Extension/Multiplayer/Remote/native_skater.cpp
    Extension/Multiplayer/Remote/native_skater_spawn.cpp
    Extension/Multiplayer/Remote/puppet_cost.cpp
    Extension/Multiplayer/Remote/native_cosmetics.cpp
    Extension/Multiplayer/Remote/stand_ins.cpp
    Extension/Multiplayer/Remote/native_audio.cpp
    Extension/Multiplayer/Remote/native_vfx.cpp
    Extension/Multiplayer/Voice/voice_chat.cpp
    Extension/Multiplayer/Voice/native_voice.cpp
    Extension/Multiplayer/Hud/native_player_ui.cpp
    Extension/Multiplayer/Hud/native_party.cpp
    Extension/Multiplayer/Hud/custom_nametags.cpp
    Extension/Multiplayer/Hud/game_ui_state.cpp
    Extension/Multiplayer/Hud/follow_camera.cpp
    Extension/Multiplayer/Hud/native_party_hooks.cpp
    Extension/Multiplayer/Hud/native_party_requests.cpp
    Extension/Throwdowns/native_throwdowns.cpp
    Extension/Localization/text_overrides.cpp
    Extension/Throwdowns/native_type_scan.cpp
    Extension/Throwdowns/throwdown_lab.cpp
    Extension/Throwdowns/native_flag_session.cpp
    Extension/Throwdowns/throwdown_relay.cpp
    Extension/Throwdowns/throwdown_debug_text.cpp
    Extension/Throwdowns/skate_trick_rule.cpp
    Extension/Throwdowns/graph_throttle.cpp
    Extension/Throwdowns/throwdown_wire.cpp
    Extension/Multiplayer/Hud/native_indicators.cpp
    Extension/Multiplayer/Steam/steam_transport.cpp
    Extension/Multiplayer/Steam/steam_social.cpp
    Extension/Multiplayer/Steam/steam_avatars.cpp
    Extension/Multiplayer/Steam/steam_friend_join.cpp
    Extension/Multiplayer/Steam/steam_lobbies.cpp
    Extension/Multiplayer/Steam/steam_lobby_api.cpp
    Extension/Multiplayer/Steam/steam_server_browser.cpp
    Extension/Multiplayer/Net/protocol.cpp
    Extension/Multiplayer/Remote/playback_buffers.cpp
    Extension/Multiplayer/Net/wire_codec.cpp
    Extension/Multiplayer/Net/delta_codec.cpp
    Extension/Multiplayer/Session/password.cpp
    Extension/Multiplayer/developer_identity.cpp
    Extension/Multiplayer/developer_identity_fetch.cpp
    Extension/Multiplayer/word_lists.cpp
    Extension/Settings/console_commands.cpp
    Extension/Settings/job_spin.cpp
    Extension/Settings/engine_tweaks.cpp
    Extension/Settings/replay_guard.cpp
    Extension/World/load_error_guard.cpp
    Extension/Music/external_player.cpp
    Extension/Music/game_mute.cpp
    Extension/Music/spotify_station.cpp
    Extension/Music/spotify_cover.cpp
    Extension/Music/spotify_web.cpp
    Extension/Music/plex_web.cpp
    Extension/Music/spotify_device.cpp
    Extension/Music/spotify_dashboard.cpp
    Extension/Music/external_audio.cpp
    Extension/Music/youtube_music.cpp
    Extension/Music/audio_dsp.cpp
    Extension/Music/spotify_rows.cpp
    Extension/Music/app_audio_capture.cpp
    Extension/Music/music_inject.cpp
    Extension/Music/music_listen_runtime.cpp
    Extension/Music/game_listen_runtime.cpp
    Extension/World/mesh_unload_guard.cpp
    Extension/World/mesh_settings_guard.cpp
    Extension/World/shader_permutation_guard.cpp
    Extension/World/shader_registry_guard.cpp
    Extension/World/light_table_guard.cpp
    Extension/World/stack_check_report.cpp
    Extension/World/texture_handle_limit.cpp
    Extension/World/texture_handle_guard.cpp
    Extension/World/reference_list_guard.cpp
    Extension/World/physics_wake_guard.cpp
    Extension/World/load_wait_limit.cpp
    Extension/World/streaming_copy_guard.cpp
    Extension/Settings/replay_drafts.cpp
    Extension/UI/ui_pointer_skip.cpp
    Extension/Settings/named_settings.cpp
    Extension/World/ambience.cpp
    Extension/World/sun.cpp
    Extension/World/console_commands.cpp
    Extension/World/world_entities.cpp
    Extension/World/entity_parameters.cpp
    Extension/World/world_holes.cpp
    Extension/World/doorways.cpp
    Extension/World/owned_bodies.cpp
    Extension/World/traffic_vehicles.cpp
    Extension/World/character_room.cpp
    Extension/World/guid_table_guard.cpp
    Extension/Skater/bone_cam.cpp
    Extension/Skater/trick_gestures.cpp
    Extension/AnimationStudio/game_clips.cpp
    Extension/Skater/trick_feed.cpp
    Extension/Rendering/console_commands.cpp
    Extension/Progression/console_commands.cpp
    Extension/Objects/console_commands.cpp
    Extension/Objects/ParkEditor/park_editor_commands.cpp
    Extension/Objects/ParkEditor/park_editor_runtime.cpp
    Extension/Objects/ParkEditor/park_editor_bodies.cpp
    Extension/Objects/ParkEditor/park_editor_preview.cpp
    Extension/Objects/ParkEditor/park_editor_selection.cpp
    Extension/Objects/ParkEditor/world_pick.cpp
    Extension/Objects/ParkEditor/park_editor_lobby.cpp
    Extension/Objects/ParkEditor/park_editor_operations.cpp
    Extension/Objects/network_object_runtime.cpp
    Runtime/bootstrap.cpp
    Runtime/exports.cpp
    Extension/Assets/native_patch_support.cpp
    Extension/Assets/mod_layers.cpp
    Extension/Assets/live_mods.cpp
    Extension/Assets/map_download.cpp
    Extension/Assets/map_icons.cpp
    Engine/Vfs/thunderstore_package.cpp
    Launcher/mod_manager.cpp
    Launcher/thunderstore.cpp
    Extension/Assets/mod_store.cpp
    Extension/Assets/mod_store_view.cpp
    Extension/Assets/loose_files.cpp
    Extension/Scripting/lua_startup.cpp
    Extension/Customization/board_loader_script.cpp
    Extension/Customization/board_shape_worn.cpp
    Extension/Scripting/lua_native_block.cpp
    Extension/Plugins/plugin_runtime.cpp
    Extension/Plugins/plugin_commands.cpp
    Extension/Plugins/plugin_http.cpp
    Extension/Plugins/plugin_game_runtime.cpp
    Extension/Plugins/plugin_ui_values.cpp
    Extension/Rendering/plugin_effects.cpp
    Extension/Plugins/plugin_joystick.cpp
    Extension/Skater/skater_animation.cpp
    Extension/Plugins/plugin_music.cpp
    Extension/Plugins/plugin_sound.cpp
    Extension/Skater/skater_events.cpp
    Extension/Skater/outfit_overlay.cpp
    Extension/Skater/layer_materials.cpp
    Extension/Skater/board_pose.cpp
    Extension/Skater/animation_states.cpp
    Extension/Skater/skater_physics.cpp
    Extension/Skater/xray.cpp
    Extension/Skater/xray_render.cpp
    Extension/Skater/xray_skeleton.cpp
    Extension/Skater/game_speed.cpp
    Extension/Skater/grind_target.cpp
    Extension/Skater/launches.cpp
    Extension/Skater/pad_hide.cpp
    Extension/Skater/trick_rewrite.cpp
    Extension/Skater/arm_reach.cpp
    Extension/Skater/carry.cpp
    Extension/UI/hud_corner.cpp
    Extension/UI/hud_stack.cpp
    Extension/UI/score_line_hud.cpp
    Extension/Assets/morph_memory_pool.cpp
    Extension/Assets/native_render_resource_pool.cpp
    Extension/World/native_entity_pages.cpp
    Extension/World/world_pool_usage.cpp
    Extension/World/physics_world_size.cpp
    Extension/World/spatial_cull_ids.cpp
    Extension/Rendering/display_startup.cpp
    Extension/Rendering/replay_export.cpp
    Extension/ReplayKeyframes/replay_clock.cpp
    Extension/ReplayKeyframes/replay_curve.cpp
    Extension/ReplayKeyframes/replay_editor.cpp
    Extension/ReplayKeyframes/replay_restore.cpp
    Extension/ReplayKeyframes/replay_keyframes.cpp
    Extension/ReplayKeyframes/replay_keyframes_commands.cpp
    Extension/ReplayKeyframes/replay_settings.cpp
    Engine/Game/World/world_model.cpp
    Extension/World/level_loading.cpp
    Extension/World/loading_screen.cpp
    Extension/Customization/preset_lookup_guard.cpp
    Extension/Boot/exit_watch.cpp
    Extension/Boot/discord_presence.cpp
    Extension/Customization/developer_hoodie.cpp
    Extension/Customization/developer_board.cpp
    Extension/Customization/board_material.cpp
    Extension/Skater/skater_model.cpp
    Extension/Skater/skater_observer.cpp
    Extension/Skater/client_source_spawn.cpp
    Extension/Skater/source_spawn_camera.cpp
    Extension/Skater/client_noclip.cpp
    Extension/Skater/plant_search.cpp
    Extension/Skater/skater_push.cpp
    Extension/Skater/client_first_person.cpp
    Extension/Skater/client_debug.cpp
    Extension/Skater/ai_skaters.cpp
    Extension/Skater/no_bail.cpp
    Extension/Skater/physics_tuning.cpp
    Extension/Multiplayer/Remote/remote_collision.cpp
    Extension/Skater/physics_tuning_model.cpp
    Extension/Trainer/trainer.cpp
    Extension/Trainer/trainer_presets.cpp
    Extension/Trainer/trainer_jump.cpp
    Extension/Trainer/trainer_classes.cpp
    Extension/Trainer/trainer_gamestate.cpp
    Extension/Trainer/trainer_commands.cpp
    Extension/Trainer/trainer_session.cpp
    Extension/Trainer/trainer_waypoint.cpp
    Extension/Skater/offboard_flight.cpp
    Extension/Skater/camera_observer.cpp
    Extension/Skater/camera_carry.cpp
    Extension/Skater/trick_watch.cpp
    Extension/Skater/score_hud.cpp
    Extension/Boot/offline_boot.cpp
    Extension/Progression/progression_service_guard.cpp
    Extension/Progression/mission_progression_override.cpp
    Extension/Progression/mission_progression_observation.cpp
    Extension/Settings/gameplay_settings_override.cpp
    Extension/Settings/gameplay_settings_leases.cpp
    Extension/Settings/gameplay_settings_model.cpp
    Extension/Skater/skater_slot_override.cpp
    Extension/Rendering/graphics_labels.cpp
    Extension/Profile/local_profile_runtime.cpp
    Extension/Profile/local_profile_world.cpp
    Extension/Profile/local_profile_preferences.cpp
    Extension/Profile/local_profile_objects.cpp
    Extension/Profile/local_profile_missions.cpp
    Extension/Customization/local_cosmetic_catalog.cpp
    Extension/Customization/item_origins.cpp
    Extension/Customization/local_customization_runtime.cpp
    Extension/Customization/item_browser.cpp
    Extension/Customization/worn_items.cpp
    Extension/Rendering/Capture/capture_runtime.cpp
    Extension/Progression/local_entitlement_trigger_runtime.cpp
    Extension/Progression/local_neighborhood_runtime.cpp
    Extension/Customization/local_player_card_runtime.cpp
    Extension/News/local_news_runtime.cpp
    Extension/News/live_news.cpp
    Extension/News/patch_notes.cpp
    Extension/News/live_patch_notes.cpp
    Extension/Objects/local_object_runtime.cpp
    Extension/Music/local_music_assets.cpp
    Extension/Music/local_music_safety.cpp
    Extension/Music/local_music_playback.cpp
    Extension/Music/music_artwork.cpp
    Extension/Music/local_music_ui.cpp
    Extension/Music/local_music_shelf.cpp
    Extension/Objects/local_buildkit_labels.cpp
    Extension/Objects/local_buildkit_limits.cpp
    Extension/Progression/local_rip_score_runtime.cpp
    Extension/Progression/local_challenge_trace.cpp
    Extension/Progression/script_error_log.cpp
    Extension/Progression/board_wear.cpp
    Extension/Progression/local_challenge_runtime.cpp
    Extension/Settings/local_user_settings.cpp
    Extension/Settings/local_gameplay_settings.cpp
    Extension/Settings/local_native_settings.cpp
    Extension/Travel/local_location_travel.cpp
    Extension/World/local_park_rotation.cpp
    Extension/World/local_world_layers.cpp
    Extension/World/time_of_day_lighting.cpp
    Extension/World/visual_environment.cpp
    Extension/World/local_population_controls.cpp
    Extension/World/native_route_lookahead.cpp
    Extension/World/local_world_controls.cpp
    Extension/World/local_atmosphere_controls.cpp
    Extension/Rendering/local_graphics_controls.cpp
    Extension/Objects/local_placements_runtime.cpp
    Extension/Progression/local_progression_runtime.cpp
    Extension/Progression/entitlement_request_hook.cpp
    Extension/Progression/entitlement_request_parse.cpp
    Extension/Progression/fixed_stop_entitlement_provider.cpp
    Extension/Progression/fixed_stop_native_result.cpp
    Extension/Progression/fixed_stop_entitlement_observation.cpp
    Extension/Progression/neighborhood_unlock_override.cpp
    Extension/Boot/user_data_redirect.cpp
    Extension/Boot/instance_guard.cpp
    Extension/Boot/offline_local_settings.cpp
    Extension/Boot/ea_app_block.cpp
    Extension/Boot/ea_service_block.cpp
    Extension/Boot/eadp_errors_arena.cpp
    Extension/Boot/descriptor_heap_size.cpp
    Extension/Rendering/frame_generation_retain.cpp
    Extension/Boot/game_fatal_dump.cpp
    Extension/Splitscreen/splitscreen_state.cpp
    Extension/Splitscreen/splitscreen_cpu.cpp
    Extension/Splitscreen/splitscreen_focus.cpp
    Extension/Splitscreen/splitscreen_input.cpp
    Extension/Splitscreen/splitscreen_windows.cpp
    Extension/Splitscreen/splitscreen_audio.cpp
    Extension/Splitscreen/splitscreen_spawn.cpp
    Extension/Splitscreen/splitscreen_service.cpp
    Launcher/game_settings.cpp)

# The research tools that are whole files (cmake/ProjectOptions.cmake, DINGOSDK_DEV_TOOLS): `ui dump`
# and `capture depth`. The rest are guarded where they are.
if(DINGOSDK_DEV_TOOLS)
    target_sources(dingosdk_runtime PRIVATE
        Extension/UI/NativeMenu/native_menu_dump.cpp
        Extension/Rendering/Capture/capture_commands.cpp)
endif()

target_link_libraries(dingosdk_runtime PRIVATE dingosdk_logging dingosdk_profiler dingosdk_supported_build dingosdk_overlay dingosdk_console_core dingosdk_steam_restart_guard
    dingosdk_startup_interventions dingosdk_fast_travel_unlock dingosdk_local_profile dingosdk_initfs dingosdk_mods dingosdk_mod_list dingosdk_launcher_support dingosdk_miniz shell32 dingosdk_startup_window dingosdk_world_layer_scan bcrypt
    dingosdk_https winhttp ws2_32 xaudio2 ole32 dingosdk_game_archives dingosdk_word_filter dingosdk_plugins)

add_library(dingosdk_custom_level_manifest STATIC
    Engine/Game/World/custom_level_manifest.cpp)
target_link_libraries(dingosdk_custom_level_manifest PUBLIC dingosdk_json)
target_link_libraries(dingosdk_runtime PRIVATE dingosdk_custom_level_manifest)

set_target_properties(dingosdk_runtime PROPERTIES OUTPUT_NAME "ReSkate" PREFIX "")

# The game as a Spotify Connect device (Extension/Music/spotify_device.h): SpotifyHelper/, a
# Rust library on librespot, built by cargo and linked into ReSkate.dll. Without cargo the DLL
# is built without it, and Spotify is played through its own app. (Not in Debug builds: the
# library is built with the release C runtime.)
find_program(DINGOSDK_CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin")
set(dingosdk_spotify_dir "${PROJECT_SOURCE_DIR}/SpotifyHelper")
if(WIN32 AND DINGOSDK_CARGO AND EXISTS "${dingosdk_spotify_dir}/Cargo.toml")
    set(dingosdk_spotify_lib "${dingosdk_spotify_dir}/target/release/reskate_spotify.lib")
    # Every module of the library (stream.rs changed alone did not rebuild it when only lib.rs was named).
    file(GLOB dingosdk_spotify_sources CONFIGURE_DEPENDS "${dingosdk_spotify_dir}/src/*.rs")
    add_custom_command(OUTPUT "${dingosdk_spotify_lib}"
        COMMAND "${DINGOSDK_CARGO}" build --release --lib
        WORKING_DIRECTORY "${dingosdk_spotify_dir}"
        DEPENDS ${dingosdk_spotify_sources} "${dingosdk_spotify_dir}/Cargo.toml" "${dingosdk_spotify_dir}/Cargo.lock"
        COMMENT "Building the Spotify device (cargo)"
        VERBATIM)
    add_custom_target(dingosdk_spotify_device DEPENDS "${dingosdk_spotify_lib}")
    add_dependencies(dingosdk_runtime dingosdk_spotify_device)
    # (An import library of the Windows API that the Rust code is linked against, which cargo
    # has fetched beside the code that uses it.)
    if(DEFINED ENV{CARGO_HOME})
        set(dingosdk_cargo_home "$ENV{CARGO_HOME}")
    else()
        set(dingosdk_cargo_home "$ENV{USERPROFILE}/.cargo")
    endif()
    file(GLOB dingosdk_windows_import "${dingosdk_cargo_home}/registry/src/*/windows_x86_64_msvc-0.52.*/lib/windows.0.52.0.lib")
    list(GET dingosdk_windows_import 0 dingosdk_windows_import)
    set(dingosdk_spotify_release "$<NOT:$<CONFIG:Debug>>")
    target_compile_definitions(dingosdk_runtime PRIVATE "DINGOSDK_SPOTIFY_DEVICE=${dingosdk_spotify_release}")
    target_link_libraries(dingosdk_runtime PRIVATE
        "$<${dingosdk_spotify_release}:${dingosdk_spotify_lib}>" "$<${dingosdk_spotify_release}:${dingosdk_windows_import}>"
        ntdll advapi32 credui secur32 userenv dbghelp legacy_stdio_definitions)
else()
    target_compile_definitions(dingosdk_runtime PRIVATE DINGOSDK_SPOTIFY_DEVICE=0)
endif()
dingosdk_version_info(dingosdk_runtime "ReSkate mod runtime" "ReSkate.dll" VFT_DLL)
target_include_directories(dingosdk_runtime SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/steam_networking")
target_link_libraries(dingosdk_runtime PRIVATE dingosdk_lz4 dingosdk_zstd)

# Menu fonts shared with the launcher (licences in External/fonts).
set(dingosdk_menu_fonts "${PROJECT_SOURCE_DIR}/External/fonts")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/menu_fonts.rc"
    "FONT_HEADING RCDATA \"${dingosdk_menu_fonts}/Montserrat-ExtraBold.ttf\"\n"
    "FONT_BODY RCDATA \"${dingosdk_menu_fonts}/Montserrat-SemiBold.ttf\"\n"
    "FONT_BRUSH RCDATA \"${dingosdk_menu_fonts}/PermanentMarker-Regular.ttf\"\n")
target_sources(dingosdk_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/menu_fonts.rc")

# The startup window's picture (PNG or JPEG), built into ReSkate.dll when the
# repository has one. ReSkate.Splash.png/.jpg beside the DLL still takes
# precedence at run time.
set(dingosdk_startup_art "${PROJECT_SOURCE_DIR}/assets/startup_splash.png")
if(NOT EXISTS "${dingosdk_startup_art}")
    set(dingosdk_startup_art "${PROJECT_SOURCE_DIR}/assets/startup_splash.jpg")
endif()
# Adding or removing the picture re-runs the configure step: a glob of its two names, which CMake
# checks itself. A folder named in CMAKE_CONFIGURE_DEPENDS did that before, but MSBuild knows only
# files there, so it re-ran CMake in every project on every build, and a parallel build's CMake runs
# collided writing the same generated files ("Configuring incomplete" in a release build).
file(GLOB dingosdk_startup_art_names CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/assets/startup_splash.png" "${PROJECT_SOURCE_DIR}/assets/startup_splash.jpg")
# Chat emotes (Better Chat's pack format; Extension/UI/Overlay/chat_emotes.h), built into
# ReSkate.dll when the repository has assets/emotes/emotes.json and emotes.png (globbed likewise).
set(dingosdk_emotes "${PROJECT_SOURCE_DIR}/assets/emotes")
file(GLOB dingosdk_emotes_names CONFIGURE_DEPENDS "${dingosdk_emotes}/emotes.json" "${dingosdk_emotes}/emotes.png")
if(EXISTS "${dingosdk_emotes}/emotes.json" AND EXISTS "${dingosdk_emotes}/emotes.png")
    file(TO_NATIVE_PATH "${dingosdk_emotes}" dingosdk_emotes_native)
    string(REPLACE "\\" "\\\\" dingosdk_emotes_native "${dingosdk_emotes_native}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/emotes.rc"
        "EMOTES_JSON RCDATA \"${dingosdk_emotes_native}\\\\emotes.json\"\n"
        "EMOTES_PNG RCDATA \"${dingosdk_emotes_native}\\\\emotes.png\"\n")
    target_sources(dingosdk_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/emotes.rc")
endif()
# Game content ReSkate carries itself (Engine/Vfs/builtin_packs.h), one zip each in assets/builtin:
# the Throwdowns page's logo grid (tools/builtin/build_throwdown_menu_pack.py). A missing zip is
# left out.
# Each zip is made into a zstd pack by ReSkateBuiltinPacker as the build goes (again only when the
# zip changes), which is what the DLL carries: compressed whole, a pack's repeated files cost
# next to nothing.
set(dingosdk_builtin_rc "")
set(dingosdk_builtin_packs "")
foreach(pack IN ITEMS "THROWDOWN_MENU throwdown_menu")
    separate_arguments(pack)
    list(GET pack 0 pack_resource)
    list(GET pack 1 pack_file)
    set(pack_zip "${PROJECT_SOURCE_DIR}/assets/builtin/${pack_file}.zip")
    if(EXISTS "${pack_zip}")
        set(pack_out "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin/${pack_file}.rskpack")
        add_custom_command(OUTPUT "${pack_out}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin"
            COMMAND dingosdk_builtin_packer "${pack_zip}" "${pack_out}"
            DEPENDS "${pack_zip}" dingosdk_builtin_packer
            COMMENT "Packing built-in content ${pack_file}"
            VERBATIM)
        file(TO_NATIVE_PATH "${pack_out}" pack_out_native)
        string(REPLACE "\\" "\\\\" pack_out_native "${pack_out_native}")
        string(APPEND dingosdk_builtin_rc "BUILTIN_PACK_${pack_resource} RCDATA \"${pack_out_native}\"\n")
        list(APPEND dingosdk_builtin_packs "${pack_out}")
    endif()
endforeach()
if(dingosdk_builtin_rc)
    add_custom_target(dingosdk_builtin_content DEPENDS ${dingosdk_builtin_packs})
    add_dependencies(dingosdk_runtime dingosdk_builtin_content)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_packs.rc" "${dingosdk_builtin_rc}")
    target_sources(dingosdk_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_packs.rc")
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_packs.rc" APPEND PROPERTY OBJECT_DEPENDS "${dingosdk_builtin_packs}")
endif()
# The music sources' setup page (Extension/Music/spotify_dashboard.h).
file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}/Extension/Music/setup_page.html" dingosdk_music_page_native)
string(REPLACE "\\" "\\\\" dingosdk_music_page_native "${dingosdk_music_page_native}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/music_setup_page.rc"
    "MUSIC_SETUP_HTML RCDATA \"${dingosdk_music_page_native}\"\n")
target_sources(dingosdk_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/music_setup_page.rc")
set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/music_setup_page.rc" APPEND PROPERTY OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/Extension/Music/setup_page.html")
# The Spotify station's picture in the music screen (Extension/Music/spotify_cover.h).
if(EXISTS "${PROJECT_SOURCE_DIR}/assets/spotify.png")
    file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}/assets/spotify.png" dingosdk_spotify_art_native)
    string(REPLACE "\\" "\\\\" dingosdk_spotify_art_native "${dingosdk_spotify_art_native}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/spotify_art.rc"
        "SPOTIFY_PNG RCDATA \"${dingosdk_spotify_art_native}\"\n")
    if(EXISTS "${PROJECT_SOURCE_DIR}/assets/liked.png")
        file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}/assets/liked.png" dingosdk_liked_art_native)
        string(REPLACE "\\" "\\\\" dingosdk_liked_art_native "${dingosdk_liked_art_native}")
        file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/generated/spotify_art.rc"
            "LIKED_PNG RCDATA \"${dingosdk_liked_art_native}\"\n")
    endif()
    target_sources(dingosdk_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/spotify_art.rc")
endif()
if(EXISTS "${dingosdk_startup_art}")
    file(TO_NATIVE_PATH "${dingosdk_startup_art}" dingosdk_startup_art_native)
    string(REPLACE "\\" "\\\\" dingosdk_startup_art_native "${dingosdk_startup_art_native}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/startup_art.rc"
        "STARTUP_SPLASH RCDATA \"${dingosdk_startup_art_native}\"\n")
    target_sources(dingosdk_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/startup_art.rc")
endif()
target_link_libraries(dingosdk_runtime PRIVATE dingosdk_capture)
