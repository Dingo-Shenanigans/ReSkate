cmake_minimum_required(VERSION 3.24)
project(DingoSDK LANGUAGES CXX C)
if(WIN32)
    if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "DingoSDK on Windows requires MSVC and the x64 platform.")
    endif()
    # ReSkate uses no vcpkg packages. A user-wide "vcpkg integrate install" still hooks every
    # project and runs its DLL copy after each link, with PowerShell 7 ("'pwsh.exe' is not
    # recognized" where it is not installed); the preset's VCLibPackagePath only covers configure.
    set(CMAKE_VS_GLOBALS "VCPkgLocalAppDataDisabled=true")
else()
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "DingoSDK on Linux requires a 64-bit platform.")
    endif()
    message(STATUS "Linux build: dedicated server only (launcher/runtime stay Windows-only).")
endif()

include(cmake/ProjectOptions.cmake)
include(cmake/Dependencies.cmake)
include(cmake/Core.cmake)
if(WIN32)
    include(cmake/Features.cmake)
    include(cmake/UI.cmake)
    include(cmake/Runtime.cmake)
endif()
include(cmake/Apps.cmake)
if(WIN32)
    include(cmake/CrashReport.cmake)
endif()

option(DINGOSDK_BUILD_PARK_EDITOR_TESTS "Build park editor regression tests" OFF)
option(DINGOSDK_BUILD_TRAINER_TESTS "Build the trainer's tools and regression tests" OFF)
if(DINGOSDK_BUILD_PARK_EDITOR_TESTS)
    enable_testing()
    add_executable(dingosdk_park_randomization_tests Engine/Game/World/Test/park_randomization_tests.cpp)
    add_test(NAME park_randomization COMMAND dingosdk_park_randomization_tests)
endif()
if(DINGOSDK_BUILD_PARK_EDITOR_TESTS AND WIN32)
    enable_testing()
    add_executable(dingosdk_park_editor_tests Extension/Objects/ParkEditor/Test/park_editor_tests.cpp)
    target_link_libraries(dingosdk_park_editor_tests PRIVATE dingosdk_local_profile)
    add_test(NAME park_editor COMMAND dingosdk_park_editor_tests "${CMAKE_CURRENT_BINARY_DIR}/editor-fixtures")
    add_executable(dingosdk_park_editor_ui_tests Extension/UI/Overlay/Test/park_editor_tests.cpp
        Extension/UI/Overlay/park_editor.cpp Extension/UI/Overlay/park_editor_actions.cpp
        Extension/UI/Overlay/park_editor_panels.cpp Extension/UI/Overlay/park_editor_project.cpp
        Extension/UI/Overlay/park_editor_hotbar.cpp Extension/UI/Overlay/park_editor_rail.cpp
        Extension/UI/Overlay/park_editor_viewport.cpp Extension/UI/Overlay/park_previews.cpp)
    target_link_libraries(dingosdk_park_editor_ui_tests PRIVATE dingosdk_imgui dingosdk_json dingosdk_game_archives dingosdk_content_cache dingosdk_logging)
    add_test(NAME park_editor_ui COMMAND dingosdk_park_editor_ui_tests "${CMAKE_CURRENT_BINARY_DIR}/editor-preview" "${DINGOSDK_TEST_GAME_ROOT}")
    add_executable(dingosdk_park_editor_transaction_tests Extension/Objects/ParkEditor/Test/park_editor_transaction_tests.cpp)
    target_link_libraries(dingosdk_park_editor_transaction_tests PRIVATE dingosdk_local_profile dingosdk_logging dingosdk_hooks)
    add_test(NAME park_editor_transactions COMMAND dingosdk_park_editor_transaction_tests)
    add_executable(dingosdk_profile_migration_tests Extension/Profile/Test/profile_migration_tests.cpp)
    target_link_libraries(dingosdk_profile_migration_tests PRIVATE dingosdk_local_profile)
    add_test(NAME profile_migration COMMAND dingosdk_profile_migration_tests)
    add_executable(dingosdk_profile_change_tests Extension/Profile/Test/profile_change_tests.cpp)
    target_link_libraries(dingosdk_profile_change_tests PRIVATE dingosdk_local_profile)
    add_test(NAME profile_changes COMMAND dingosdk_profile_change_tests)
    # The front page in the pause menu's HUB tab: a news post's date, and the patch notes read from
    # ReSkate's releases on GitHub (Extension/News/patch_notes.h).
    add_executable(dingosdk_news_tests Extension/News/Test/news_tests.cpp Extension/News/patch_notes.cpp Launcher/thunderstore.cpp)
    target_link_libraries(dingosdk_news_tests PRIVATE dingosdk_local_profile dingosdk_miniz)
    target_include_directories(dingosdk_news_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME news COMMAND dingosdk_news_tests)
    add_executable(dingosdk_music_favorites_tests Extension/Music/Test/local_music_favorites_tests.cpp)
    target_link_libraries(dingosdk_music_favorites_tests PRIVATE dingosdk_local_profile)
    add_test(NAME music_favorites COMMAND dingosdk_music_favorites_tests)
    # The shared music analysis for plugins (Extension/Music/music_listen.h).
    add_executable(dingosdk_music_listen_tests Extension/Music/Test/music_listen_tests.cpp)
    target_include_directories(dingosdk_music_listen_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME music_listen COMMAND dingosdk_music_listen_tests)
    add_executable(dingosdk_spotify_device_policy_tests Extension/Music/Test/spotify_device_policy_tests.cpp)
    target_include_directories(dingosdk_spotify_device_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME spotify_device_policy COMMAND dingosdk_spotify_device_policy_tests)
    add_executable(dingosdk_spotify_station_policy_tests Extension/Music/Test/spotify_station_policy_tests.cpp)
    target_include_directories(dingosdk_spotify_station_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME spotify_station_policy COMMAND dingosdk_spotify_station_policy_tests)
    add_executable(dingosdk_spotify_web_pages_tests Extension/Music/Test/spotify_web_pages_tests.cpp)
    target_include_directories(dingosdk_spotify_web_pages_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_spotify_web_pages_tests PRIVATE dingosdk_json)
    add_test(NAME spotify_web_pages COMMAND dingosdk_spotify_web_pages_tests)
    add_executable(dingosdk_spotify_web_wait_tests Extension/Music/Test/spotify_web_wait_tests.cpp)
    target_include_directories(dingosdk_spotify_web_wait_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_spotify_web_wait_tests PRIVATE dingosdk_json)
    add_test(NAME spotify_web_wait COMMAND dingosdk_spotify_web_wait_tests)
    add_executable(dingosdk_spotify_web_keep_tests Extension/Music/Test/spotify_web_keep_tests.cpp)
    target_include_directories(dingosdk_spotify_web_keep_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME spotify_web_keep COMMAND dingosdk_spotify_web_keep_tests)
    add_executable(dingosdk_app_audio_source_tests Extension/Music/Test/app_audio_source_tests.cpp)
    target_include_directories(dingosdk_app_audio_source_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME app_audio_source COMMAND dingosdk_app_audio_source_tests)
    add_executable(dingosdk_external_player_policy_tests Extension/Music/Test/external_player_policy_tests.cpp)
    target_include_directories(dingosdk_external_player_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME external_player_policy COMMAND dingosdk_external_player_policy_tests)
    add_executable(dingosdk_music_inject_policy_tests Extension/Music/Test/music_inject_policy_tests.cpp)
    target_include_directories(dingosdk_music_inject_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME music_inject_policy COMMAND dingosdk_music_inject_policy_tests)
    add_executable(dingosdk_object_categories_tests Extension/Objects/Test/object_categories_tests.cpp)
    target_link_libraries(dingosdk_object_categories_tests PRIVATE dingosdk_local_profile)
    add_test(NAME object_categories COMMAND dingosdk_object_categories_tests)
    # reskate.objects.physics motion rules on a placement's client replica and server copy
    # (Extension/Objects/placement_motion.h).
    add_executable(dingosdk_placement_motion_tests Extension/Objects/Test/placement_motion_tests.cpp)
    target_include_directories(dingosdk_placement_motion_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME placement_motion COMMAND dingosdk_placement_motion_tests)
    # The park editor's native ray (Extension/Objects/ParkEditor/park_editor_surface.h) over a
    # constructed result: the editor's own rules and exclusions, and the counted cast behind
    # reskate.world.probe and the ray batches (clear, hit and malformed results, presets and
    # measured contact normals).
    add_executable(dingosdk_surface_probe_tests Extension/Objects/ParkEditor/Test/surface_probe_tests.cpp)
    add_test(NAME surface_probe COMMAND dingosdk_surface_probe_tests)
endif()
option(DINGOSDK_BUILD_MULTIPLAYER_TESTS "Build multiplayer protocol regression tests" OFF)
if(DINGOSDK_BUILD_MULTIPLAYER_TESTS)
    enable_testing()
    add_executable(dingosdk_map_fetch_policy_tests Extension/Multiplayer/Test/map_fetch_policy_tests.cpp)
    target_include_directories(dingosdk_map_fetch_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME map_fetch_policy COMMAND dingosdk_map_fetch_policy_tests)
    if(WIN32)
        add_executable(dingosdk_https_download_timeout_tests Engine/Vfs/Test/https_download_timeout_tests.cpp)
        target_include_directories(dingosdk_https_download_timeout_tests PRIVATE "${PROJECT_SOURCE_DIR}")
        target_link_libraries(dingosdk_https_download_timeout_tests PRIVATE winhttp dingosdk_https_trust)
        add_test(NAME https_download_timeout COMMAND dingosdk_https_download_timeout_tests
            "${CMAKE_CURRENT_BINARY_DIR}/https-download-fixtures")
        add_executable(dingosdk_map_download_timeout_tests Extension/Assets/Test/map_download_timeout_tests.cpp
            Engine/Vfs/thunderstore_package.cpp Extension/Plugins/plugin_server_scope.cpp)
        target_include_directories(dingosdk_map_download_timeout_tests PRIVATE "${PROJECT_SOURCE_DIR}")
        target_link_libraries(dingosdk_map_download_timeout_tests PRIVATE dingosdk_json)
        add_test(NAME map_download_timeout COMMAND dingosdk_map_download_timeout_tests
            "${CMAKE_CURRENT_BINARY_DIR}/map-download-fixtures")
        add_executable(dingosdk_voice_tests Extension/Multiplayer/Test/voice_chat_tests.cpp Extension/Multiplayer/Net/protocol.cpp
            Extension/Multiplayer/Net/delta_codec.cpp Extension/Multiplayer/Net/wire_codec.cpp)
        target_link_libraries(dingosdk_voice_tests PRIVATE dingosdk_lz4 dingosdk_zstd)
        add_test(NAME multiplayer_voice COMMAND dingosdk_voice_tests)
    endif()
    add_executable(dingosdk_party_tests Extension/Multiplayer/Test/party_tests.cpp Extension/Multiplayer/Session/party_book.cpp)
    target_include_directories(dingosdk_party_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME multiplayer_parties COMMAND dingosdk_party_tests)
    add_executable(dingosdk_server_activity_tests Server/Test/server_activity_tests.cpp Server/server_activity.cpp
        Extension/Throwdowns/throwdown_wire.cpp)
    target_include_directories(dingosdk_server_activity_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME server_activity COMMAND dingosdk_server_activity_tests)
    add_executable(dingosdk_server_text_tests Server/Test/server_text_tests.cpp)
    target_include_directories(dingosdk_server_text_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME server_text COMMAND dingosdk_server_text_tests)
    add_executable(dingosdk_speed_check_tests Server/Test/speed_check_tests.cpp)
    target_include_directories(dingosdk_speed_check_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME server_speed_check COMMAND dingosdk_speed_check_tests)
    add_executable(dingosdk_board_check_tests Server/Test/board_check_tests.cpp)
    target_include_directories(dingosdk_board_check_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME server_board_check COMMAND dingosdk_board_check_tests)
    add_executable(dingosdk_server_config_tests Server/Test/server_config_tests.cpp Server/server_config.cpp
        Extension/Multiplayer/Net/protocol.cpp)
    target_include_directories(dingosdk_server_config_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    if(WIN32)
        target_link_libraries(dingosdk_server_config_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_logging)
    else()
        target_link_libraries(dingosdk_server_config_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd)
    endif()
    add_test(NAME server_config COMMAND dingosdk_server_config_tests)
    # Park mods spawned by the server's host, over a transport that is not Steam's.
    add_executable(dingosdk_server_park_tests Server/Test/server_park_tests.cpp Server/server_host.cpp Server/server_party.cpp
        Extension/Multiplayer/Session/party_book.cpp Server/server_config.cpp Server/server_update.cpp Server/server_release.cpp
        $<$<BOOL:${WIN32}>:Launcher/updater.cpp> Server/global_bans.cpp Server/server_words.cpp Extension/Multiplayer/developer_identity.cpp
        Extension/Multiplayer/word_lists.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Net/delta_codec.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Session/password.cpp Server/server_activity.cpp Server/server_votes.cpp Server/server_commands.cpp
        Server/server_parks.cpp Extension/Throwdowns/throwdown_wire.cpp Server/server_plugins.cpp)
    target_include_directories(dingosdk_server_park_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_include_directories(dingosdk_server_park_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/steam_networking")
    if(WIN32)
        target_link_libraries(dingosdk_server_park_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_logging dingosdk_miniz dingosdk_word_filter dingosdk_https winhttp bcrypt winmm
            dingosdk_plugins)
    else()
        target_link_libraries(dingosdk_server_park_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_miniz dingosdk_word_filter OpenSSL::Crypto dingosdk_plugins dl pthread)
    endif()
    add_test(NAME server_park_mods COMMAND dingosdk_server_park_tests "${PROJECT_SOURCE_DIR}/Server/Test/fixtures/park_mods")
    # Tools locked for single players (lock, throwdown_locks), as each player's game reads its roster.
    add_executable(dingosdk_server_lock_tests Server/Test/server_lock_tests.cpp Server/server_host.cpp Server/server_party.cpp
        Extension/Multiplayer/Session/party_book.cpp Server/server_config.cpp Server/server_update.cpp Server/server_release.cpp
        $<$<BOOL:${WIN32}>:Launcher/updater.cpp> Server/global_bans.cpp Server/server_words.cpp Extension/Multiplayer/developer_identity.cpp
        Extension/Multiplayer/word_lists.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Net/delta_codec.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Session/password.cpp Server/server_activity.cpp Server/server_votes.cpp Server/server_commands.cpp
        Server/server_parks.cpp Extension/Throwdowns/throwdown_wire.cpp Server/server_plugins.cpp)
    target_include_directories(dingosdk_server_lock_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_include_directories(dingosdk_server_lock_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/steam_networking")
    if(WIN32)
        target_link_libraries(dingosdk_server_lock_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_logging dingosdk_miniz dingosdk_word_filter dingosdk_https winhttp bcrypt winmm
            dingosdk_plugins)
    else()
        target_link_libraries(dingosdk_server_lock_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_miniz dingosdk_word_filter OpenSSL::Crypto dingosdk_plugins dl pthread)
    endif()
    add_test(NAME server_locks COMMAND dingosdk_server_lock_tests)
    # What the server's plugins see of the server and do there: its players' skaters, its map, its park mods.
    add_executable(dingosdk_server_plugin_tests Server/Test/server_plugin_tests.cpp Server/server_host.cpp Server/server_party.cpp
        Extension/Multiplayer/Session/party_book.cpp Server/server_config.cpp Server/server_update.cpp Server/server_release.cpp
        $<$<BOOL:${WIN32}>:Launcher/updater.cpp> Server/global_bans.cpp Server/server_words.cpp Extension/Multiplayer/developer_identity.cpp
        Extension/Multiplayer/word_lists.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Net/delta_codec.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Session/password.cpp Server/server_activity.cpp Server/server_votes.cpp Server/server_commands.cpp
        Server/server_parks.cpp Extension/Throwdowns/throwdown_wire.cpp Server/server_plugins.cpp)
    target_include_directories(dingosdk_server_plugin_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_include_directories(dingosdk_server_plugin_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/steam_networking")
    if(WIN32)
        target_link_libraries(dingosdk_server_plugin_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_logging dingosdk_miniz dingosdk_word_filter dingosdk_https winhttp bcrypt winmm
            dingosdk_plugins)
    else()
        target_link_libraries(dingosdk_server_plugin_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
            dingosdk_lz4 dingosdk_zstd dingosdk_miniz dingosdk_word_filter OpenSSL::Crypto dingosdk_plugins dl pthread)
    endif()
    add_test(NAME server_plugins COMMAND dingosdk_server_plugin_tests "${PROJECT_SOURCE_DIR}/Server/Test/fixtures/park_mods")
    add_executable(dingosdk_server_release_tests Server/Test/server_release_tests.cpp Server/server_release.cpp)
    target_include_directories(dingosdk_server_release_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_server_release_tests PRIVATE dingosdk_json)
    add_test(NAME server_release COMMAND dingosdk_server_release_tests)
    add_executable(dingosdk_global_bans_tests Server/Test/global_bans_tests.cpp Server/global_bans.cpp
        Extension/Multiplayer/developer_identity.cpp Extension/Multiplayer/word_lists.cpp)
    target_include_directories(dingosdk_global_bans_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_global_bans_tests PRIVATE dingosdk_json dingosdk_word_filter $<$<BOOL:${WIN32}>:dingosdk_https>)
    add_test(NAME server_global_bans COMMAND dingosdk_global_bans_tests)
    add_executable(dingosdk_server_words_tests Server/Test/server_words_tests.cpp Server/server_words.cpp)
    target_include_directories(dingosdk_server_words_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_server_words_tests PRIVATE dingosdk_word_filter)
    add_test(NAME server_words COMMAND dingosdk_server_words_tests)
    add_executable(dingosdk_server_map_update_tests Server/Test/server_map_update_tests.cpp Server/server_map_update.cpp
        Engine/Vfs/thunderstore_package.cpp)
    target_include_directories(dingosdk_server_map_update_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_server_map_update_tests PRIVATE dingosdk_json)
    if(WIN32)
        target_link_libraries(dingosdk_server_map_update_tests PRIVATE dingosdk_https)
    endif()
    add_test(NAME server_map_update COMMAND dingosdk_server_map_update_tests)
    if(WIN32)
        # By hand: what the music player outside the game is playing (Extension/Music/external_player.h).
        add_executable(dingosdk_external_player_probe Extension/Music/Test/external_player_probe.cpp Extension/Music/external_player.cpp
            Extension/Music/Test/external_player_probe_stubs.cpp)
        target_include_directories(dingosdk_external_player_probe PRIVATE "${PROJECT_SOURCE_DIR}")
        add_executable(dingosdk_app_audio_probe Extension/Music/Test/app_audio_probe.cpp Extension/Music/app_audio_capture.cpp
            Extension/Music/audio_dsp.cpp)
        target_include_directories(dingosdk_app_audio_probe PRIVATE "${PROJECT_SOURCE_DIR}")
    endif()
    add_executable(dingosdk_word_filter_tests Engine/Core/Text/Test/word_filter_tests.cpp)
    target_link_libraries(dingosdk_word_filter_tests PRIVATE dingosdk_word_filter)
    add_test(NAME word_filter COMMAND dingosdk_word_filter_tests)
    add_executable(dingosdk_multiplayer_bandwidth_tests
        Extension/Multiplayer/Test/bandwidth_tests.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Net/delta_codec.cpp)
    target_link_libraries(dingosdk_multiplayer_bandwidth_tests PRIVATE dingosdk_lz4 dingosdk_zstd)
    add_test(NAME multiplayer_bandwidth COMMAND dingosdk_multiplayer_bandwidth_tests)
    # With a pose-dump recording as its argument it prints what each encoding costs on real play.
    add_executable(dingosdk_pose_codec_tests
        Extension/Multiplayer/Test/pose_codec_tests.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Net/delta_codec.cpp)
    target_link_libraries(dingosdk_pose_codec_tests PRIVATE dingosdk_lz4 dingosdk_zstd)
    add_test(NAME multiplayer_pose_codec COMMAND dingosdk_pose_codec_tests)
    add_executable(dingosdk_multiplayer_lane_tests Extension/Multiplayer/Test/steam_lanes_tests.cpp)
    target_include_directories(dingosdk_multiplayer_lane_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/steam_networking")
    add_test(NAME multiplayer_lanes COMMAND dingosdk_multiplayer_lane_tests)
    add_executable(dingosdk_multiplayer_prediction_tests
        Extension/Multiplayer/Test/prediction_tests.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Remote/playback_buffers.cpp)
    add_test(NAME multiplayer_prediction COMMAND dingosdk_multiplayer_prediction_tests)
    # A board a plugin tows (reskate.board.set), as the others get it: past the reach limits, and played back.
    add_executable(dingosdk_sent_board_tests Extension/Skater/Test/sent_board_tests.cpp Extension/AnimationStudio/anim_core.cpp
        Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Remote/playback_buffers.cpp)
    target_include_directories(dingosdk_sent_board_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_sent_board_tests PRIVATE dingosdk_json)
    add_test(NAME sent_board COMMAND dingosdk_sent_board_tests)
    # The shader's allocators and the copies' in rings of their own (allocator_rings.h): the copies never leave the shader none.
    # Plain C++ with no D3D12, so it runs on Linux too, unlike the overlay's other tests.
    add_executable(dingosdk_allocator_rings_tests Extension/UI/Overlay/Test/allocator_rings_tests.cpp)
    target_include_directories(dingosdk_allocator_rings_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_shader_allocator_rings COMMAND dingosdk_allocator_rings_tests)
    # How long a black screen waits for the world to load (load_wait_policy.h).
    add_executable(dingosdk_load_wait_tests Extension/World/Test/load_wait_tests.cpp)
    target_include_directories(dingosdk_load_wait_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME load_wait COMMAND dingosdk_load_wait_tests)
    # Which body of a contact the holes and guards look at (Extension/World/still_side.h).
    add_executable(dingosdk_still_side_tests Extension/World/Test/still_side_tests.cpp)
    target_include_directories(dingosdk_still_side_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME still_side COMMAND dingosdk_still_side_tests)
endif()
if(DINGOSDK_BUILD_MULTIPLAYER_TESTS AND WIN32)
    add_executable(dingosdk_velocity_boost_tests Engine/Game/Skater/Test/velocity_boost_tests.cpp)
    add_test(NAME velocity_boost COMMAND dingosdk_velocity_boost_tests)
    add_executable(dingosdk_first_person_stabilize_tests Engine/Game/Skater/Test/first_person_stabilize_tests.cpp)
    target_include_directories(dingosdk_first_person_stabilize_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME first_person_stabilize COMMAND dingosdk_first_person_stabilize_tests)
    add_executable(dingosdk_first_person_cycle_tests Engine/Game/Skater/Test/first_person_cycle_tests.cpp)
    target_include_directories(dingosdk_first_person_cycle_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME first_person_cycle COMMAND dingosdk_first_person_cycle_tests)
    add_executable(dingosdk_first_person_look_tests Engine/Game/Skater/Test/first_person_look_tests.cpp)
    target_include_directories(dingosdk_first_person_look_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME first_person_look COMMAND dingosdk_first_person_look_tests)
    add_executable(dingosdk_first_person_posed_tests Engine/Game/Skater/Test/first_person_posed_tests.cpp)
    target_include_directories(dingosdk_first_person_posed_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME first_person_posed COMMAND dingosdk_first_person_posed_tests)
    add_executable(dingosdk_drawn_over_tests Extension/Skater/Test/drawn_over_tests.cpp)
    target_include_directories(dingosdk_drawn_over_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME drawn_over COMMAND dingosdk_drawn_over_tests)
    add_executable(dingosdk_playstation_report_tests Engine/Game/Input/Test/playstation_report_tests.cpp)
    target_include_directories(dingosdk_playstation_report_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME playstation_report COMMAND dingosdk_playstation_report_tests)
    add_executable(dingosdk_scripted_pad_tests Extension/UI/Overlay/Test/scripted_pad_tests.cpp
        Extension/UI/Overlay/scripted_pad.cpp)
    target_include_directories(dingosdk_scripted_pad_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME scripted_pad COMMAND dingosdk_scripted_pad_tests)
    add_executable(dingosdk_physics_tuning_tests Extension/Skater/Test/physics_tuning_tests.cpp
        Extension/Skater/physics_tuning_model.cpp)
    target_include_directories(dingosdk_physics_tuning_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_physics_tuning_tests PRIVATE dingosdk_game_archives)
    add_test(NAME physics_tuning COMMAND dingosdk_physics_tuning_tests "${DINGOSDK_TEST_GAME_ROOT}")
    add_executable(dingosdk_camera_observer_tests Extension/Skater/Test/camera_observer_tests.cpp)
    add_test(NAME camera_observer_recovery COMMAND dingosdk_camera_observer_tests)
    add_executable(dingosdk_linear_transform_tests Engine/Game/Abi/Test/linear_transform_tests.cpp)
    target_include_directories(dingosdk_linear_transform_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME linear_transform COMMAND dingosdk_linear_transform_tests)
    add_executable(dingosdk_draw_packet_tests Engine/Game/Rendering/Test/draw_packet_tests.cpp)
    target_include_directories(dingosdk_draw_packet_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME draw_packet COMMAND dingosdk_draw_packet_tests)
    add_executable(dingosdk_skinned_mesh_tests Engine/Resource/Test/skinned_mesh_tests.cpp)
    target_include_directories(dingosdk_skinned_mesh_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_skinned_mesh_tests PRIVATE dingosdk_frostbite)
    add_test(NAME skinned_mesh COMMAND dingosdk_skinned_mesh_tests)
    add_executable(dingosdk_game_textures_tests Engine/Vfs/Test/game_textures_tests.cpp)
    target_include_directories(dingosdk_game_textures_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_game_textures_tests PRIVATE dingosdk_game_archives)
    add_test(NAME game_textures COMMAND dingosdk_game_textures_tests "${DINGOSDK_TEST_GAME_ROOT}")
    add_executable(dingosdk_native_menu_view_tests Extension/UI/NativeMenu/Test/native_menu_view_tests.cpp)
    add_executable(dingosdk_loading_screen_tests Extension/World/Test/loading_screen_tests.cpp)
    target_include_directories(dingosdk_loading_screen_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME loading_screen_selection COMMAND dingosdk_loading_screen_tests)
    add_executable(dingosdk_time_of_day_lighting_tests Extension/World/Test/time_of_day_lighting_tests.cpp)
    target_include_directories(dingosdk_time_of_day_lighting_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME time_of_day_lighting COMMAND dingosdk_time_of_day_lighting_tests)
    add_executable(dingosdk_texture_load_watch_tests Extension/World/Test/texture_load_watch_tests.cpp)
    target_include_directories(dingosdk_texture_load_watch_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME texture_load_watch COMMAND dingosdk_texture_load_watch_tests)
    add_executable(dingosdk_level_loading_progress_tests Extension/World/Test/level_loading_progress_tests.cpp)
    target_include_directories(dingosdk_level_loading_progress_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME level_loading_progress COMMAND dingosdk_level_loading_progress_tests)
    add_executable(dingosdk_load_requests_tests Runtime/Test/load_requests_tests.cpp)
    target_include_directories(dingosdk_load_requests_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME load_requests COMMAND dingosdk_load_requests_tests)
    # Whose memory is the PC's RAM, a Steam Deck's too, and what a custom map's meshes get there (mesh_pool_policy.h).
    add_executable(dingosdk_mesh_pool_policy_tests Runtime/Test/mesh_pool_policy_tests.cpp)
    target_include_directories(dingosdk_mesh_pool_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME mesh_pool_policy COMMAND dingosdk_mesh_pool_policy_tests)
    # When the game gets the tables of contents a live merge wrote (pending_tables.h).
    add_executable(dingosdk_pending_tables_tests Extension/Assets/Test/pending_tables_tests.cpp)
    target_include_directories(dingosdk_pending_tables_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME pending_tables COMMAND dingosdk_pending_tables_tests)
    add_test(NAME native_menu_browser COMMAND dingosdk_native_menu_view_tests)
    add_executable(dingosdk_native_tools_view_tests Extension/UI/NativeMenu/Test/native_tools_view_tests.cpp)
    target_include_directories(dingosdk_native_tools_view_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME native_menu_tools COMMAND dingosdk_native_tools_view_tests)
    add_executable(dingosdk_native_menu_lifetime_tests Extension/UI/NativeMenu/Test/native_menu_lifetime_tests.cpp)
    add_test(NAME native_menu_lifetime COMMAND dingosdk_native_menu_lifetime_tests)
    add_executable(dingosdk_native_callback_tests Engine/Game/Abi/Test/native_callback_queue_tests.cpp)
    target_include_directories(dingosdk_native_callback_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME native_callback_lifetime COMMAND dingosdk_native_callback_tests)
    add_executable(dingosdk_steam_friend_join_tests Extension/Multiplayer/Test/steam_friend_join_tests.cpp)
    add_test(NAME steam_friend_join COMMAND dingosdk_steam_friend_join_tests)
    add_executable(dingosdk_multiplayer_tests
        Extension/Multiplayer/Test/protocol_tests.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Steam/steam_server_browser.cpp Server/steam_server.cpp
        Extension/Throwdowns/throwdown_wire.cpp Extension/Multiplayer/developer_identity.cpp)
    target_link_libraries(dingosdk_multiplayer_tests PRIVATE dingosdk_lz4 dingosdk_zstd dingosdk_logging dingosdk_word_filter dingosdk_json)
    add_test(NAME multiplayer_protocol COMMAND dingosdk_multiplayer_tests)
    add_executable(dingosdk_throwdown_relay_tests Extension/Throwdowns/Test/throwdown_relay_tests.cpp
        Extension/Throwdowns/throwdown_relay.cpp Extension/Throwdowns/throwdown_wire.cpp Extension/Throwdowns/custom_modes.cpp)
    target_include_directories(dingosdk_throwdown_relay_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_throwdown_relay_tests PRIVATE dingosdk_logging)
    add_test(NAME throwdown_relay COMMAND dingosdk_throwdown_relay_tests)
    add_executable(dingosdk_custom_throwdown_tests Extension/Throwdowns/Test/custom_throwdown_tests.cpp
        Extension/Throwdowns/custom_modes.cpp)
    target_include_directories(dingosdk_custom_throwdown_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME custom_throwdowns COMMAND dingosdk_custom_throwdown_tests)
    add_executable(dingosdk_multiplayer_native_tests
        Extension/Multiplayer/Test/native_layout_tests.cpp Extension/Multiplayer/Net/protocol.cpp
        Extension/Multiplayer/Remote/stand_ins.cpp)
    add_test(NAME multiplayer_native_layout COMMAND dingosdk_multiplayer_native_tests)
    add_executable(dingosdk_multiplayer_lobby_tests
        Extension/Multiplayer/Test/lobby_tests.cpp Extension/Multiplayer/Steam/steam_lobbies.cpp
        Extension/Multiplayer/Net/protocol.cpp)
    target_link_libraries(dingosdk_multiplayer_lobby_tests PRIVATE dingosdk_word_filter)
    add_test(NAME multiplayer_lobbies COMMAND dingosdk_multiplayer_lobby_tests)
    add_executable(dingosdk_multiplayer_mesh_tests
        Extension/Multiplayer/Test/mesh_tests.cpp Extension/Multiplayer/Net/protocol.cpp Extension/Multiplayer/Remote/playback_buffers.cpp
        Extension/Multiplayer/Net/wire_codec.cpp Extension/Multiplayer/Net/delta_codec.cpp
        Extension/Multiplayer/Session/password.cpp Extension/Multiplayer/Session/party_book.cpp
        Extension/Multiplayer/Steam/steam_lobbies.cpp Extension/Multiplayer/Steam/steam_server_browser.cpp
        Extension/Multiplayer/word_lists.cpp Extension/AnimationStudio/anim_core.cpp)
    target_link_libraries(dingosdk_multiplayer_mesh_tests PRIVATE dingosdk_logging dingosdk_launcher_support dingosdk_lz4 dingosdk_zstd bcrypt
        dingosdk_word_filter dingosdk_json)
    add_test(NAME multiplayer_mesh COMMAND dingosdk_multiplayer_mesh_tests)
    add_executable(dingosdk_local_loopback_transport_tests
        Extension/Multiplayer/Test/local_loopback_transport_tests.cpp)
    target_include_directories(dingosdk_local_loopback_transport_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_local_loopback_transport_tests PRIVATE ws2_32 bcrypt)
    add_test(NAME local_loopback_transport COMMAND dingosdk_local_loopback_transport_tests)
    add_executable(dingosdk_splitscreen_tests
        Extension/Splitscreen/Test/splitscreen_tests.cpp)
    target_include_directories(dingosdk_splitscreen_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME splitscreen COMMAND dingosdk_splitscreen_tests)
    add_executable(dingosdk_developer_identity_tests
        Extension/Multiplayer/Test/developer_identity_tests.cpp Extension/Multiplayer/developer_identity.cpp
        Extension/Multiplayer/developer_identity_fetch.cpp Extension/Multiplayer/word_lists.cpp)
    target_link_libraries(dingosdk_developer_identity_tests PRIVATE dingosdk_json dingosdk_https dingosdk_logging dingosdk_word_filter winhttp)
    add_test(NAME developer_identity COMMAND dingosdk_developer_identity_tests)
    add_executable(dingosdk_settings_lock_tests Engine/Game/Settings/Test/multiplayer_settings_lock_tests.cpp)
    target_include_directories(dingosdk_settings_lock_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME multiplayer_settings_lock COMMAND dingosdk_settings_lock_tests)
    add_executable(dingosdk_simulation_time_tests Engine/Game/Settings/Test/simulation_time_tests.cpp)
    target_include_directories(dingosdk_simulation_time_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME simulation_time COMMAND dingosdk_simulation_time_tests)
    add_executable(dingosdk_held_input_tests Extension/UI/Overlay/Test/held_input_tests.cpp)
    add_test(NAME overlay_held_input COMMAND dingosdk_held_input_tests)
    # The slots of a world shader's draws inside the game's command lists (inside_slots.h): held until the GPU is done.
    add_executable(dingosdk_inside_slots_tests Extension/UI/Overlay/Test/inside_slots_tests.cpp)
    target_include_directories(dingosdk_inside_slots_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_shader_inside_slots COMMAND dingosdk_inside_slots_tests)
    # Each world shader layer's memory (layer_memories.h): a thrown-away draw's history not trusted, a layer's let go of.
    add_executable(dingosdk_layer_memories_tests Extension/UI/Overlay/Test/layer_memories_tests.cpp)
    target_include_directories(dingosdk_layer_memories_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_shader_layer_memories COMMAND dingosdk_layer_memories_tests)
    # The world's depth not copied from a batch that reused its memory after finishing it (depth_reuse.h).
    add_executable(dingosdk_depth_reuse_tests Extension/UI/Overlay/Test/depth_reuse_tests.cpp)
    target_include_directories(dingosdk_depth_reuse_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_shader_depth_reuse COMMAND dingosdk_depth_reuse_tests)
    # Which depth of its size takes the world's place once it is gone (depth_candidates.h).
    add_executable(dingosdk_depth_candidates_tests Extension/UI/Overlay/Test/depth_candidates_tests.cpp)
    target_include_directories(dingosdk_depth_candidates_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_shader_depth_candidates COMMAND dingosdk_depth_candidates_tests)
    # Telling a place in the world from an offset, near its middle and far from it (kept_place.h).
    add_executable(dingosdk_kept_place_tests Extension/Skater/Test/kept_place_tests.cpp)
    target_include_directories(dingosdk_kept_place_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME skater_kept_place COMMAND dingosdk_kept_place_tests)
    # The record a skater on the board follows in the air, which the trainer's gravity is written to (flight_record.h), and
    # how fast its animations run then (air_timing.h).
    add_executable(dingosdk_flight_record_tests Extension/Skater/Test/flight_record_tests.cpp)
    target_include_directories(dingosdk_flight_record_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME skater_flight_record COMMAND dingosdk_flight_record_tests)
    # The footplant or the boneless a warp takes the skater out of, and what the warp carries of it (plant_record.h).
    add_executable(dingosdk_plant_record_tests Extension/Skater/Test/plant_record_tests.cpp)
    target_include_directories(dingosdk_plant_record_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME skater_plant_record COMMAND dingosdk_plant_record_tests)
    # The ground the game finds ahead for a footplant, and how it is made none in a doorway's opening (plant_search.h).
    add_executable(dingosdk_plant_search_tests Extension/Skater/Test/plant_search_tests.cpp)
    target_include_directories(dingosdk_plant_search_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME skater_plant_search COMMAND dingosdk_plant_search_tests)
    # How long a Dark Pop has left in the air, whatever gravity its curve falls with (pop_flight.h).
    add_executable(dingosdk_pop_flight_tests Extension/Skater/Test/pop_flight_tests.cpp)
    target_include_directories(dingosdk_pop_flight_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME skater_pop_flight COMMAND dingosdk_pop_flight_tests)
    # The skater's board on its own, dropped or flung, under the trainer's gravity (loose_board.h).
    add_executable(dingosdk_loose_board_tests Extension/Skater/Test/loose_board_tests.cpp)
    target_include_directories(dingosdk_loose_board_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME skater_loose_board COMMAND dingosdk_loose_board_tests)
    # The camera a world shader's picture is found with (picture_camera.h): the renderer's own view while it is this picture's.
    add_executable(dingosdk_picture_camera_tests Extension/UI/Overlay/Test/picture_camera_tests.cpp)
    target_include_directories(dingosdk_picture_camera_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_shader_picture_camera COMMAND dingosdk_picture_camera_tests)
    # The plugins' screen and world shaders on at once (shader_layers.h): the order they are drawn in, the data's room.
    add_executable(dingosdk_shader_layers_tests Extension/UI/Overlay/Test/shader_layers_tests.cpp)
    target_include_directories(dingosdk_shader_layers_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME shader_layers COMMAND dingosdk_shader_layers_tests)
    add_executable(dingosdk_ea_service_block_tests Extension/Boot/Test/ea_service_block_tests.cpp)
    target_include_directories(dingosdk_ea_service_block_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME ea_service_block COMMAND dingosdk_ea_service_block_tests)
    add_executable(dingosdk_discord_presence_tests Extension/Boot/Test/discord_presence_tests.cpp Extension/Boot/discord_presence.cpp)
    target_include_directories(dingosdk_discord_presence_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_discord_presence_tests PRIVATE dingosdk_json dingosdk_logging)
    add_test(NAME discord_presence COMMAND dingosdk_discord_presence_tests)
    # The dedicated server's host under a full server of simulated players, over a transport
    # that is not Steam's: what its passes cost, and a hash of what it sent (not run by ctest).
    add_executable(dingosdk_server_load_tests Server/Test/server_load_tests.cpp Server/server_host.cpp Server/server_party.cpp
        Extension/Multiplayer/Session/party_book.cpp Server/server_config.cpp
        Server/server_update.cpp Server/server_release.cpp Launcher/updater.cpp
        Server/global_bans.cpp Server/server_words.cpp Extension/Multiplayer/developer_identity.cpp Extension/Multiplayer/word_lists.cpp
        Extension/Multiplayer/Net/protocol.cpp
        Extension/Multiplayer/Net/delta_codec.cpp Extension/Multiplayer/Net/wire_codec.cpp
        Extension/Multiplayer/Remote/playback_buffers.cpp Extension/Multiplayer/Session/password.cpp
        Server/server_activity.cpp Server/server_votes.cpp Server/server_commands.cpp Server/server_parks.cpp Extension/Throwdowns/throwdown_wire.cpp
        Server/server_plugins.cpp)
    target_include_directories(dingosdk_server_load_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_include_directories(dingosdk_server_load_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/steam_networking")
    target_link_libraries(dingosdk_server_load_tests PRIVATE dingosdk_launcher_support dingosdk_world_layer_scan dingosdk_json
        dingosdk_lz4 dingosdk_zstd dingosdk_logging dingosdk_miniz dingosdk_word_filter dingosdk_https winhttp bcrypt winmm
        dingosdk_plugins)
endif()

# Header-only game contracts belong to the runtime's subsystem tree.
if(WIN32)
    file(GLOB_RECURSE game_headers CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Engine/Game/*.h")
    target_sources(dingosdk_runtime PRIVATE ${game_headers})
endif()
if(DINGOSDK_BUILD_TRAINER_TESTS)
    enable_testing()
    add_executable(dingosdk_trainer_tuning_dump Extension/Trainer/Test/tuning_dump.cpp Extension/Skater/physics_tuning_model.cpp)
    target_include_directories(dingosdk_trainer_tuning_dump PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_trainer_tuning_dump PRIVATE dingosdk_game_archives)
    # Fails when the game's data stops naming a tuning value (the trainer's table comes from those names).
    if(DINGOSDK_TEST_GAME_ROOT)
        add_test(NAME trainer_tuning_names COMMAND dingosdk_trainer_tuning_dump "${DINGOSDK_TEST_GAME_ROOT}")
    endif()
    # What a session's host shares beyond its tuning: the encoding, and what a guest refuses.
    add_executable(dingosdk_trainer_session_tests Extension/Trainer/Test/session_extras_tests.cpp Extension/Trainer/trainer_session.cpp)
    target_include_directories(dingosdk_trainer_session_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME trainer_session_extras COMMAND dingosdk_trainer_session_tests)
    # Ground-safe arrivals: the downward ray, the landing watch, and the remembered map waypoint.
    add_executable(dingosdk_trainer_landing_tests Extension/Trainer/Test/landing_tests.cpp)
    target_include_directories(dingosdk_trainer_landing_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME trainer_landing COMMAND dingosdk_trainer_landing_tests)
    # Built-in presets: Hardcore goes at least as far as Realistic, class names are spelt right, and
    # the player's own presets never keep a built-in's name.
    add_executable(dingosdk_trainer_presets_tests Extension/Trainer/Test/presets_tests.cpp Extension/Trainer/trainer_presets.cpp)
    target_include_directories(dingosdk_trainer_presets_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME trainer_presets COMMAND dingosdk_trainer_presets_tests)
    if(WIN32)
        # The search for the game's tuning classes: what it writes, and what it leaves alone when a level goes meanwhile.
        add_executable(dingosdk_trainer_classes_tests Extension/Trainer/Test/classes_tests.cpp Extension/Trainer/trainer_classes.cpp)
        target_include_directories(dingosdk_trainer_classes_tests PRIVATE "${PROJECT_SOURCE_DIR}")
        add_test(NAME trainer_classes COMMAND dingosdk_trainer_classes_tests)
    endif()
    add_executable(dingosdk_trainer_asset_list Extension/Trainer/Test/asset_list.cpp)
    target_include_directories(dingosdk_trainer_asset_list PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_trainer_asset_list PRIVATE dingosdk_game_archives)
    # The game's own clips read out of its data (needs the game: <Skate folder> [<clip file> <asset>]).
    add_executable(dingosdk_game_clips_tests Extension/AnimationStudio/Test/game_clips_tests.cpp
        Extension/AnimationStudio/game_clips.cpp Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_game_clips_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_game_clips_tests PRIVATE dingosdk_game_archives dingosdk_json)
endif()
option(DINGOSDK_BUILD_ANIMATION_STUDIO_TESTS "Build Animation Studio regression tests" OFF)
if(DINGOSDK_BUILD_ANIMATION_STUDIO_TESTS)
    enable_testing()
    # Keyframes, their blending, the profile and clip files, and joints hanging from their parents.
    add_executable(dingosdk_animation_studio_tests Extension/AnimationStudio/Test/anim_core_tests.cpp
        Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_animation_studio_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_animation_studio_tests PRIVATE dingosdk_json)
    add_test(NAME animation_studio COMMAND dingosdk_animation_studio_tests)
    # An arm reaching (reskate.skater.reach) on a made-up pose.
    add_executable(dingosdk_arm_reach_tests Extension/Skater/Test/arm_reach_tests.cpp Extension/Skater/arm_reach.cpp
        Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_arm_reach_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_arm_reach_tests PRIVATE dingosdk_json)
    add_test(NAME arm_reach COMMAND dingosdk_arm_reach_tests)
    # The board in the hands, turned with the body drawn (skater_animation.cpp, turn_drawn_body).
    add_executable(dingosdk_board_turn_tests Extension/Skater/Test/board_turn_tests.cpp Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_board_turn_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_board_turn_tests PRIVATE dingosdk_json)
    add_test(NAME board_turn COMMAND dingosdk_board_turn_tests)
    # Something carried (reskate.skater.carry): held out, aimed, both hands, crouched with the feet kept.
    add_executable(dingosdk_carry_tests Extension/Skater/Test/carry_tests.cpp Extension/Skater/carry.cpp Extension/Skater/arm_reach.cpp
        Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_carry_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_carry_tests PRIVATE dingosdk_json)
    add_test(NAME carry COMMAND dingosdk_carry_tests)
    # A joint set to a place (reskate.skater.pose's place): in a frame, its children kept, the order.
    add_executable(dingosdk_pose_place_tests Extension/Skater/Test/pose_place_tests.cpp Extension/Skater/pose_place.cpp
        Extension/Skater/pose_replay.cpp Extension/Skater/pose_offset.cpp
        Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_pose_place_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_pose_place_tests PRIVATE dingosdk_json)
    add_test(NAME pose_place COMMAND dingosdk_pose_place_tests)
    # A joint moved on top of the pose as it is drawn (reskate.skater.pose's offsets), not the animation's.
    add_executable(dingosdk_pose_offset_tests Extension/Skater/Test/pose_offset_tests.cpp Extension/Skater/pose_offset.cpp
        Extension/AnimationStudio/anim_core.cpp)
    target_include_directories(dingosdk_pose_offset_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_pose_offset_tests PRIVATE dingosdk_json)
    add_test(NAME pose_offset COMMAND dingosdk_pose_offset_tests)
endif()
option(DINGOSDK_BUILD_REPLAY_KEYFRAMES_TESTS "Build replay keyframe smoothing regression tests" OFF)
if(DINGOSDK_BUILD_REPLAY_KEYFRAMES_TESTS)
    enable_testing()
    # The smoother curve: stock at 0, every key met, C2 at 1, and a framing segment the game's spline plays as
    # meant; the saved settings read back as written; the editor's clock; keyframes put back, safe to try again.
    add_executable(dingosdk_replay_keyframes_tests Extension/ReplayKeyframes/Test/replay_keyframes_tests.cpp
        Extension/ReplayKeyframes/replay_curve.cpp Extension/ReplayKeyframes/replay_settings.cpp Extension/ReplayKeyframes/replay_clock.cpp
        Extension/ReplayKeyframes/replay_restore.cpp)
    target_include_directories(dingosdk_replay_keyframes_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME replay_keyframes COMMAND dingosdk_replay_keyframes_tests)
endif()
option(DINGOSDK_BUILD_XRAY_TESTS "Build the skater x-ray's skeleton tests" OFF)
if(DINGOSDK_BUILD_XRAY_TESTS)
    enable_testing()
    # skate.'s own skeleton mesh, read from the game's data and posed (with a Skate folder).
    add_executable(dingosdk_xray_skeleton_tests Extension/Skater/Test/xray_skeleton_tests.cpp Extension/Skater/xray_skeleton.cpp)
    target_include_directories(dingosdk_xray_skeleton_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_xray_skeleton_tests PRIVATE dingosdk_game_archives dingosdk_logging)
    add_test(NAME xray_skeleton COMMAND dingosdk_xray_skeleton_tests "${DINGOSDK_TEST_GAME_ROOT}")
endif()
option(DINGOSDK_BUILD_HOOKS_TESTS "Build the hook service's tests" OFF)
if(DINGOSDK_BUILD_HOOKS_TESTS AND WIN32)
    enable_testing()
    # Table and import slots swapped and put back, and jumps, bytes and breakpoints written into an
    # executable page the test owns and run (Engine/Core/Hooks/patches.h).
    add_executable(dingosdk_hooks_tests Engine/Core/Hooks/Test/patches_tests.cpp)
    target_include_directories(dingosdk_hooks_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_hooks_tests PRIVATE dingosdk_hooks)
    add_test(NAME hooks_patches COMMAND dingosdk_hooks_tests)
    # A hook attached and detached while other threads of the process are ending (hooks.h).
    add_executable(dingosdk_hook_threads_tests Engine/Core/Hooks/Test/exiting_threads_tests.cpp)
    target_include_directories(dingosdk_hook_threads_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_hook_threads_tests PRIVATE dingosdk_hooks)
    target_compile_options(dingosdk_hook_threads_tests PRIVATE /W4 /WX)
    add_test(NAME hooks_exiting_threads COMMAND dingosdk_hook_threads_tests)
    # It starts about a million threads, so it runs alone. How long it takes grows with how busy
    # the CPUs are: about 30 s on an idle PC with 8 CPUs, about a minute beside 16 busy loops and
    # up to two and a half beside 32.
    set_tests_properties(hooks_exiting_threads PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
endif()
option(DINGOSDK_BUILD_LOCAL_SETTINGS_TESTS "Build isolated native settings boot regression tests" OFF)
if(DINGOSDK_BUILD_LOCAL_SETTINGS_TESTS)
    enable_testing()
    add_executable(dingosdk_local_settings_guard_tests Engine/Game/Profile/Test/local_settings_guard_tests.cpp)
    target_compile_features(dingosdk_local_settings_guard_tests PRIVATE cxx_std_20)
    target_include_directories(dingosdk_local_settings_guard_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME local_settings_guard COMMAND dingosdk_local_settings_guard_tests)
    add_executable(dingosdk_local_settings_policy_tests Engine/Game/Profile/Test/local_settings_policy_tests.cpp)
    target_compile_features(dingosdk_local_settings_policy_tests PRIVATE cxx_std_20)
    target_include_directories(dingosdk_local_settings_policy_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME local_settings_policy COMMAND dingosdk_local_settings_policy_tests)
    if(WIN32)
        add_executable(dingosdk_local_settings_path_tests Extension/Boot/Test/local_settings_path_tests.cpp)
        target_compile_features(dingosdk_local_settings_path_tests PRIVATE cxx_std_20)
        target_include_directories(dingosdk_local_settings_path_tests PRIVATE "${PROJECT_SOURCE_DIR}")
        target_link_libraries(dingosdk_local_settings_path_tests PRIVATE shell32 ole32 uuid)
        add_test(NAME local_settings_path COMMAND dingosdk_local_settings_path_tests "${CMAKE_CURRENT_BINARY_DIR}/local-settings-path-fixture")
        add_test(NAME local_settings_path_junction COMMAND dingosdk_local_settings_path_tests "${CMAKE_CURRENT_BINARY_DIR}/local-settings-junction-fixture" --junction)
        set_tests_properties(local_settings_path_junction PROPERTIES SKIP_RETURN_CODE 77)
        # Include the actual Boot adapter once; the other object supplies only
        # constructed isolation leaves and fatal unused dependencies. A selected
        # startup stops at a deliberately refused image probe, before native I/O.
        add_executable(dingosdk_local_settings_selection_tests
            Extension/Boot/Test/local_settings_selection_tests.cpp
            Extension/Boot/Test/local_settings_selection_stubs.cpp)
        target_compile_features(dingosdk_local_settings_selection_tests PRIVATE cxx_std_20)
        target_include_directories(dingosdk_local_settings_selection_tests PRIVATE "${PROJECT_SOURCE_DIR}")
        target_compile_options(dingosdk_local_settings_selection_tests PRIVATE /W4 /WX /Gy /Gw)
        target_link_options(dingosdk_local_settings_selection_tests PRIVATE /OPT:REF /INCREMENTAL:NO)
        target_link_libraries(dingosdk_local_settings_selection_tests PRIVATE shell32 ole32 uuid)
        foreach(mode connected_startup steam_offline_startup connected_current steam_offline_current
                global_missing_connected global_missing_steam_offline
                global_inactive_connected global_inactive_steam_offline invalid_optin absent_optin
                invalid_root missing_root redirect_unready redirect_mismatch root_drift global_drift optin_drift active_drift)
            add_test(NAME local_settings_selection_${mode} COMMAND dingosdk_local_settings_selection_tests ${mode}
                "${CMAKE_CURRENT_BINARY_DIR}/local-settings-selection-fixture")
            set_tests_properties(local_settings_selection_${mode} PROPERTIES TIMEOUT 15)
        endforeach()
    endif()
endif()
option(DINGOSDK_BUILD_CAPTURE_TESTS "Build screen capture regression tests" OFF)
if(DINGOSDK_BUILD_CAPTURE_TESTS AND TARGET dingosdk_capture)
    enable_testing()
    # Matting, resizing, the card, GIF / APNG / WebM files that decode back to what went in, and a
    # recording of a turning board found, cut out and saved (reskate.capture).
    add_executable(dingosdk_capture_tests Extension/Rendering/Capture/Test/capture_tests.cpp)
    target_link_libraries(dingosdk_capture_tests PRIVATE dingosdk_capture)
    add_test(NAME capture COMMAND dingosdk_capture_tests "${PROJECT_SOURCE_DIR}/External/fonts")
endif()
option(DINGOSDK_BUILD_PLUGIN_TESTS "Build plugin host regression tests" OFF)
if(DINGOSDK_BUILD_PLUGIN_TESTS)
    enable_testing()
    if(WIN32)
        add_executable(dingosdk_stream_wave_tests Extension/Plugins/Test/stream_wave_tests.cpp Extension/Plugins/plugin_stream_wave.cpp
            Extension/Plugins/plugin_vorbis.cpp)
        target_link_libraries(dingosdk_stream_wave_tests PRIVATE dingosdk_stb_vorbis)
        add_test(NAME stream_wave COMMAND dingosdk_stream_wave_tests)
    endif()
    add_executable(dingosdk_native_menu_observation_tests
        Extension/Input/Test/native_menu_observation_tests.cpp Extension/Input/native_menu_observation.cpp)
    target_include_directories(dingosdk_native_menu_observation_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME native_menu_observation COMMAND dingosdk_native_menu_observation_tests)
    # The owned-body contracts behind reskate.world.physics (Engine/Game/World): definitions, the
    # command mailbox, ray batches and their budget, hit identity, measured contact and shape
    # categories, over constructed values and fake memory.
    foreach(test owned_body body_query body_contact_read body_shape_categories body_follow)
        add_executable(dingosdk_${test}_tests Engine/Game/World/Test/${test}_tests.cpp)
        target_include_directories(dingosdk_${test}_tests PRIVATE "${PROJECT_SOURCE_DIR}")
        add_test(NAME ${test} COMMAND dingosdk_${test}_tests)
    endforeach()
    # The plugin host apart from the game: manifests, the reskate API, storage, modules, hot reload,
    # and the sandbox against plugins written to break it. These build on Linux too, so they can be
    # run without Windows.
    add_executable(dingosdk_plugin_tests Extension/Plugins/Test/plugin_tests.cpp)
    target_include_directories(dingosdk_plugin_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    # (miniz: the tests pack the zips they hand the unpacker.)
    target_link_libraries(dingosdk_plugin_tests PRIVATE dingosdk_plugins dingosdk_miniz)
    if(WIN32)
        # The profiler's CSV export, which the overlay builds.
        target_sources(dingosdk_plugin_tests PRIVATE Extension/Plugins/plugin_usage.cpp)
        target_link_libraries(dingosdk_plugin_tests PRIVATE dingosdk_logging)
    else()
        # The Linux plugins library leaves out finding plugins among the mods; the tests need it.
        target_sources(dingosdk_plugin_tests PRIVATE Extension/Plugins/plugin_discovery.cpp Engine/Vfs/mod_list.cpp)
    endif()
    # Where its fixtures are (Extension/Plugins/Test/fixtures).
    target_compile_definitions(dingosdk_plugin_tests PRIVATE "RESKATE_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
    add_test(NAME plugins COMMAND dingosdk_plugin_tests)
    # The item grids' search and order (Extension/Customization/item_browser_order.h), pure, so it
    # runs on Linux too.
    add_executable(dingosdk_item_browser_order_tests Extension/Customization/Test/item_browser_order_tests.cpp)
    target_include_directories(dingosdk_item_browser_order_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME item_browser_order COMMAND dingosdk_item_browser_order_tests)
    # reskate.viewmodel's file and clips (Extension/UI/Overlay/viewmodel_model.h), and the FPS plugin's
    # exported pistol when contrib/plugins has it.
    add_executable(dingosdk_viewmodel_tests Extension/UI/Overlay/Test/viewmodel_model_tests.cpp Extension/UI/Overlay/viewmodel_model.cpp)
    target_include_directories(dingosdk_viewmodel_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME viewmodel COMMAND dingosdk_viewmodel_tests "${PROJECT_SOURCE_DIR}/contrib/plugins/fps/viewmodel/pistol.rsvm")
    add_executable(dingosdk_input_lease_source_tests
        Extension/Input/Test/input_lease_source_tests.cpp
        Extension/Input/native_input_source.cpp Extension/Input/native_menu_observation.cpp)
    target_include_directories(dingosdk_input_lease_source_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_compile_definitions(dingosdk_input_lease_source_tests PRIVATE DINGOSDK_INPUT_SOURCE_TEST)
    foreach(mode admission raw cleanup publication environment lifetime overlap delayed_sample capacity policy idle_poll threaded_poll)
        add_test(NAME input_lease_source_${mode}
            COMMAND dingosdk_input_lease_source_tests ${mode})
        if(mode STREQUAL "threaded_poll")
            set_tests_properties(input_lease_source_${mode} PROPERTIES TIMEOUT 30)
        else()
            set_tests_properties(input_lease_source_${mode} PROPERTIES TIMEOUT 10)
        endif()
    endforeach()
    add_executable(dingosdk_input_capture_source_tests
        Extension/Input/Test/input_capture_source_tests.cpp
        Extension/Input/native_input_source.cpp Extension/Input/native_menu_observation.cpp)
    target_include_directories(dingosdk_input_capture_source_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_compile_definitions(dingosdk_input_capture_source_tests PRIVATE DINGOSDK_INPUT_SOURCE_TEST)
    foreach(mode denial cold_original publication late_drain interference replacement context_release staged_aba failed_write transport raw_final late_age renewal owner_close capacity
        held_tail handback_collision handback_partial handback_race post_ack replacement_no_write
        reconnect reconnect_unloaded other_controller other_controller_expired disconnect_in_flight packet_only_failure handback_equal_pad menu_admission menu_revocation overlay_menu menu_button menu_replacement menu_staged_restore menu_unknown_callbacks sdk_authored)
        add_test(NAME input_capture_source_${mode}
            COMMAND dingosdk_input_capture_source_tests ${mode})
        set_tests_properties(input_capture_source_${mode} PROPERTIES TIMEOUT 10)
    endforeach()
endif()
if(DINGOSDK_BUILD_PLUGIN_TESTS AND WIN32)
    # A loose thing and the skater through a pair of doorways (Extension/World/doorways.cpp's step_loose and step) and what
    # is in an opening (in_opening), what they ask of the game answered by the test.
    add_executable(dingosdk_loose_crossing_tests Extension/World/Test/loose_crossing_tests.cpp Extension/World/doorways.cpp)
    target_include_directories(dingosdk_loose_crossing_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_loose_crossing_tests PRIVATE dingosdk_logging)
    add_test(NAME loose_crossing COMMAND dingosdk_loose_crossing_tests)
    add_executable(dingosdk_pad_hide_menu_tests Extension/Skater/Test/pad_hide_menu_tests.cpp
        Extension/Skater/pad_hide.cpp Extension/Input/native_menu_observation.cpp)
    target_include_directories(dingosdk_pad_hide_menu_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME pad_hide_menu COMMAND dingosdk_pad_hide_menu_tests)
    # Exercise the actual stick exports and HID neutralization with the native input broker.
    # Unused overlay entry points are discarded; the fixture cannot install hooks or draw UI.
    add_executable(dingosdk_grind_input_publication_tests
        Extension/UI/Overlay/Test/grind_input_publication_tests.cpp
        Extension/UI/Overlay/Test/grind_input_publication_stubs.cpp
        Extension/Input/native_input_source.cpp Extension/Input/native_menu_observation.cpp)
    target_include_directories(dingosdk_grind_input_publication_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_include_directories(dingosdk_grind_input_publication_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/imgui")
    target_compile_definitions(dingosdk_grind_input_publication_tests PRIVATE DINGOSDK_INPUT_SOURCE_TEST)
    target_link_libraries(dingosdk_grind_input_publication_tests PRIVATE dxguid dingosdk_imgui)
    target_compile_options(dingosdk_grind_input_publication_tests PRIVATE /Gy /Gw)
    target_link_options(dingosdk_grind_input_publication_tests PRIVATE /OPT:REF /INCREMENTAL:NO)
    foreach(mode turn_idle lean_idle both_idle turn_changes lean_changes)
        add_test(NAME grind_input_publication_${mode} COMMAND dingosdk_grind_input_publication_tests ${mode})
        set_tests_properties(grind_input_publication_${mode} PROPERTIES TIMEOUT 10)
    endforeach()
    add_executable(dingosdk_menu_gating_source_tests
        Extension/Input/Test/menu_gating_source_tests.cpp Extension/Input/native_menu_observation.cpp)
    target_include_directories(dingosdk_menu_gating_source_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_include_directories(dingosdk_menu_gating_source_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/External/imgui")
    target_link_libraries(dingosdk_menu_gating_source_tests PRIVATE dxguid dingosdk_imgui)
    target_compile_options(dingosdk_menu_gating_source_tests PRIVATE /Gy /Gw)
    target_link_options(dingosdk_menu_gating_source_tests PRIVATE /OPT:REF /INCREMENTAL:NO)
    add_test(NAME menu_gating_source COMMAND dingosdk_menu_gating_source_tests)
    # The owned-body service itself (Extension/World/owned_bodies.cpp), over a constructed local
    # client, physics world and TLS: ray batches, measured contact, presets, categories,
    # preparation and re-activating a parked body. The test includes owned_bodies.cpp once and defines the hook, No Bail, session
    # and ray functions it calls; do not add a second object for any of them.
    add_executable(dingosdk_owned_body_source_tests Extension/World/Test/owned_body_source_tests.cpp)
    target_include_directories(dingosdk_owned_body_source_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_compile_options(dingosdk_owned_body_source_tests PRIVATE /Gy /Gw)
    target_link_options(dingosdk_owned_body_source_tests PRIVATE /OPT:REF)
    add_test(NAME owned_body_source COMMAND dingosdk_owned_body_source_tests)
    # How often reskate.entities.bounds may search every asset domain (world_entities_contract.h).
    add_executable(dingosdk_world_entities_contract_tests Extension/World/Test/world_entities_contract_tests.cpp)
    target_include_directories(dingosdk_world_entities_contract_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME world_entities_contract COMMAND dingosdk_world_entities_contract_tests)
    set_tests_properties(owned_body_source PROPERTIES TIMEOUT 15)
    add_executable(dingosdk_effect_geometry_tests Extension/Rendering/Test/effect_geometry_tests.cpp
        Extension/Skater/skater_physics.cpp Extension/Plugins/plugin_effects.cpp)
    target_include_directories(dingosdk_effect_geometry_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_effect_geometry_tests PRIVATE dingosdk_logging)
    add_test(NAME effect_geometry COMMAND dingosdk_effect_geometry_tests)
    add_executable(dingosdk_effect_lifetime_tests Extension/Rendering/Test/effect_lifetime_tests.cpp
        Extension/Plugins/plugin_effects.cpp)
    target_include_directories(dingosdk_effect_lifetime_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_effect_lifetime_tests PRIVATE dingosdk_logging)
    add_test(NAME effect_lifetime COMMAND dingosdk_effect_lifetime_tests)
    # The plugins' zoom and shift on the game's view (Extension/Rendering/game_view_change.h): never their own changed again.
    add_executable(dingosdk_game_view_change_tests Extension/Rendering/Test/game_view_change_tests.cpp)
    target_include_directories(dingosdk_game_view_change_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME game_view_change COMMAND dingosdk_game_view_change_tests)
    # How a plugin's world view is kept to what is in front of its clip plane (Extension/Rendering/view_clip.h).
    add_executable(dingosdk_view_clip_tests Extension/Rendering/Test/view_clip_tests.cpp)
    target_include_directories(dingosdk_view_clip_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME view_clip COMMAND dingosdk_view_clip_tests)
    # Tricks read from the score HUD's values (Extension/Skater/trick_watch.h), what plugins hear.
    add_executable(dingosdk_trick_watch_tests Extension/Skater/Test/trick_watch_tests.cpp Extension/Skater/trick_watch.cpp)
    target_include_directories(dingosdk_trick_watch_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME trick_watch COMMAND dingosdk_trick_watch_tests)
    # The songs' titles the trick feed leaves out (Extension/Skater/trick_feed_songs.h): never a trick's name.
    add_executable(dingosdk_trick_feed_songs_tests Extension/Skater/Test/trick_feed_songs_tests.cpp)
    target_include_directories(dingosdk_trick_feed_songs_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME trick_feed_songs COMMAND dingosdk_trick_feed_songs_tests)
    # A plugin's own line in skate.'s score HUD (Extension/UI/score_line.h): one plugin's at a time, the
    # yield to skate.'s own line, the take-out that is never dropped.
    add_executable(dingosdk_score_line_tests Extension/UI/Test/score_line_tests.cpp)
    target_include_directories(dingosdk_score_line_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME score_line COMMAND dingosdk_score_line_tests)
    # The local player's open challenge attempts (Extension/Progression/challenge_attempts.h).
    add_executable(dingosdk_challenge_attempts_tests Extension/Progression/Test/challenge_attempts_tests.cpp)
    target_include_directories(dingosdk_challenge_attempts_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME challenge_attempts COMMAND dingosdk_challenge_attempts_tests)
    # The board's shader parameters (Extension/Customization/board_material.h): the walk over a board
    # laid out as the game holds it, what plugins may set, and holding and putting back.
    add_executable(dingosdk_board_material_tests Extension/Customization/Test/board_material_tests.cpp)
    target_include_directories(dingosdk_board_material_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME board_material COMMAND dingosdk_board_material_tests)
    # The game's board script asking for a board's shape (Extension/Customization/board_loader_script.h), run in the
    # plugins' Lua, and a script's text read ahead of the game's compiler (Extension/Scripting/lua_script_input.h).
    add_executable(dingosdk_board_loader_script_tests Extension/Customization/Test/board_loader_script_tests.cpp
        Extension/Customization/board_loader_script.cpp)
    target_include_directories(dingosdk_board_loader_script_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dingosdk_board_loader_script_tests PRIVATE dingosdk_luau)
    add_test(NAME board_loader_script COMMAND dingosdk_board_loader_script_tests)
    # What a catalog category is worn as (Extension/Customization/outfit_kind.h, reskate.outfit.worn).
    add_executable(dingosdk_outfit_kind_tests Extension/Customization/Test/outfit_kind_tests.cpp)
    target_include_directories(dingosdk_outfit_kind_tests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME outfit_kind COMMAND dingosdk_outfit_kind_tests)
endif()
get_property(project_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS project_targets)
    # (A build step, such as packing the built-in content, compiles nothing.)
    get_target_property(target_kind ${target} TYPE)
    if(target_kind STREQUAL "UTILITY")
        continue()
    endif()
    if(NOT target MATCHES "^(dingosdk_imgui|dingosdk_detours|dingosdk_sqlite|dingosdk_lz4|dingosdk_zstd|dingosdk_miniz|dingosdk_luau)$")
        dingosdk_configure_target(${target})
    endif()
endforeach()
