if(WIN32)
    add_library(dingosdk_hooks STATIC
        Engine/Core/Hooks/hooks.cpp
        Engine/Core/Hooks/patches.cpp)
    target_link_libraries(dingosdk_hooks PRIVATE dingosdk_detours)
endif()

add_library(dingosdk_launcher_support STATIC
    Engine/Core/Platform/launcher_support.cpp
    Engine/Core/Platform/launcher_pe.cpp
    $<$<BOOL:${WIN32}>:Engine/Core/Platform/launcher_injection.cpp>)

if(WIN32)
    target_link_libraries(dingosdk_launcher_support PUBLIC bcrypt)
else()
    find_package(OpenSSL REQUIRED)
    target_link_libraries(dingosdk_launcher_support PUBLIC OpenSSL::Crypto)
endif()

if(WIN32)
    # Checks that the running game is the supported Skate.exe build.
    add_library(dingosdk_supported_build STATIC Engine/Game/Build/image_identity.cpp)
    target_link_libraries(dingosdk_supported_build PUBLIC bcrypt)
endif()

add_library(dingosdk_console_core STATIC
    Engine/Core/Console/console_core.cpp
    Engine/Core/Console/command_registry.cpp
    Engine/Core/Console/console_activity.cpp)

add_library(dingosdk_json STATIC
    Engine/Core/Json/json.cpp)

# The bad-word filter (Engine/Core/Text/word_filter.h); its words come from the backend.
add_library(dingosdk_word_filter STATIC Engine/Core/Text/word_filter.cpp)

target_include_directories(dingosdk_json SYSTEM PRIVATE External)


if(WIN32)
    add_library(dingosdk_logging STATIC
        Engine/Core/Log/logger.cpp
        Engine/Core/Log/banner.cpp
        Engine/Core/Log/events.cpp
        Engine/Core/Log/paths.cpp
        Engine/Core/Log/crash.cpp)
    target_link_libraries(dingosdk_logging PUBLIC dingosdk_console_core PRIVATE shell32 ole32)
    target_include_directories(dingosdk_logging SYSTEM PRIVATE External/spdlog/include External)
    target_compile_definitions(dingosdk_logging PRIVATE SPDLOG_USE_STD_FORMAT SPDLOG_WCHAR_FILENAMES)

    # The performance profiler: zones, frame timing, thread CPU use and the stack sampler
    # (Engine/Core/Profiling/profiler.h). Shared by the overlay and the runtime.
    add_library(dingosdk_profiler STATIC
        Engine/Core/Profiling/profiler.cpp
        Engine/Core/Profiling/sampler.cpp)
    target_link_libraries(dingosdk_profiler PUBLIC dingosdk_logging PRIVATE dbghelp)

    add_library(dingosdk_storage STATIC Engine/Core/Storage/save_database.cpp)
    target_link_libraries(dingosdk_storage PUBLIC dingosdk_json PRIVATE dingosdk_sqlite)
endif()

add_library(dingosdk_frostbite STATIC
    Engine/Resource/binary_io.cpp
    Engine/Resource/binary_bundle.cpp
    Engine/Resource/cas_codec.cpp
    Engine/Resource/ebx_boxed.cpp
    Engine/Resource/ebx_document.cpp
    Engine/Resource/ebx_fixup_repair.cpp
    Engine/Resource/ebx_merge.cpp
    Engine/Resource/material_grid.cpp
    Engine/Resource/mesh_variation_merge.cpp
    Engine/Resource/shader_block_depot.cpp
    Engine/Resource/shader_lookup.cpp
    Engine/Resource/bundle_ref_table.cpp
    Engine/Resource/ebx_writer.cpp
    Engine/Resource/toc.cpp
    Engine/Resource/texture.cpp
    Engine/Resource/mesh_set.cpp
    Engine/Resource/skeleton_asset.cpp)
target_include_directories(dingosdk_frostbite SYSTEM PRIVATE External/bcdec)
target_link_libraries(dingosdk_frostbite PRIVATE dingosdk_lz4 dingosdk_zstd dingosdk_miniz)

add_library(dingosdk_native_db STATIC Engine/Vfs/native_db.cpp)

if(WIN32)
    add_library(dingosdk_initfs STATIC Engine/Vfs/initfs.cpp)
    target_link_libraries(dingosdk_initfs PUBLIC dingosdk_launcher_support dingosdk_json PRIVATE dingosdk_native_db bcrypt)

    # The Mods folder list and mods.json writer, without the merge: shared with
    # the launcher's mod manager.
    add_library(dingosdk_mod_list STATIC Engine/Vfs/mod_list.cpp)
    target_link_libraries(dingosdk_mod_list PUBLIC dingosdk_json)
endif()

# Read access to the installed game's cas archives.
add_library(dingosdk_game_archives STATIC Engine/Vfs/game_archives.cpp Engine/Vfs/game_bundles.cpp
    Engine/Vfs/item_thumbnails.cpp Engine/Vfs/game_textures.cpp Engine/Vfs/game_map.cpp)
target_link_libraries(dingosdk_game_archives PUBLIC dingosdk_native_db dingosdk_frostbite)

if(WIN32)
    add_library(dingosdk_mods STATIC
        Engine/Vfs/mod_catalog.cpp
        Engine/Vfs/variant_additions_native.cpp
        Engine/Vfs/mod_merge.cpp
        Engine/Vfs/mod_merge_files.cpp
        Engine/Vfs/mod_merge_stamp.cpp
        Engine/Vfs/mod_merge_cas_store.cpp
        Engine/Vfs/mod_merge_combine.cpp
        Engine/Vfs/mod_merge_overrides.cpp
        Engine/Vfs/mod_merge_conflicts.cpp
        Engine/Vfs/mod_merge_layout.cpp
        Engine/Vfs/mod_merge_left_out.cpp
        Engine/Vfs/mod_items.cpp
        Engine/Vfs/mod_vram.cpp
        Engine/Vfs/mod_merge_scan.cpp
        Engine/Vfs/mod_merge_scan_cache.cpp
        Engine/Vfs/mod_merge_textures.cpp
        Engine/Vfs/mod_merge_verify.cpp
        Engine/Vfs/mod_merge_grid.cpp
        Engine/Vfs/mod_merge_load_screens.cpp
        Engine/Vfs/mod_music.cpp
        Engine/Vfs/mod_materials.cpp
        Engine/Vfs/mod_scoring.cpp
        Engine/Vfs/mod_store_copies.cpp
        Engine/Vfs/mod_item_sources.cpp
        Engine/Vfs/board_shapes.cpp
        Engine/Vfs/board_shape_maker.cpp
        Engine/Vfs/builtin_packs.cpp)
    target_link_libraries(dingosdk_mods PUBLIC dingosdk_json dingosdk_mod_list PRIVATE dingosdk_game_archives dingosdk_native_db dingosdk_frostbite dingosdk_content_cache dingosdk_miniz dingosdk_zstd shell32 bcrypt)

    # HTTPS downloads shared by the park preview and content cache packs.
    # Its check of a server's certificate against ReSkate's own roots, for the launcher's requests too.
    add_library(dingosdk_https_trust STATIC Engine/Vfs/https_trust.cpp)
    target_link_libraries(dingosdk_https_trust PUBLIC crypt32)
    add_library(dingosdk_https STATIC Engine/Vfs/https_download.cpp)
    target_link_libraries(dingosdk_https PUBLIC winhttp dingosdk_https_trust)
endif()

# The live game's content cache: the launcher installs it, the runtime reads
# catalogues from it (Engine/Vfs/content_cache.h).
add_library(dingosdk_content_cache STATIC Engine/Vfs/content_cache.cpp Engine/Vfs/content_catalogs.cpp)
target_link_libraries(dingosdk_content_cache PUBLIC dingosdk_json)
if(WIN32)
    add_library(dingosdk_content_cache_install STATIC Engine/Vfs/content_cache_install.cpp Engine/Vfs/cosmetic_cache.cpp)
    target_link_libraries(dingosdk_content_cache_install PUBLIC dingosdk_content_cache
        PRIVATE dingosdk_launcher_support dingosdk_https dingosdk_miniz dingosdk_zstd shell32 ole32)
endif()
# World layers read from the installed level data, cached per game build.
add_library(dingosdk_world_layer_scan STATIC Engine/Vfs/world_layer_scan.cpp)
target_link_libraries(dingosdk_world_layer_scan PUBLIC dingosdk_json PRIVATE dingosdk_game_archives dingosdk_content_cache)

# Plugins (Extension/Plugins): Luau scripts in mods, each in its own sandboxed VM. The host, its
# VMs and the API; finding plugins among the mods needs the mod list, so it is Windows only for now.
add_library(dingosdk_plugins STATIC
    Extension/Plugins/plugin_manifest.cpp
    Extension/Plugins/plugin_approval.cpp
    Extension/Plugins/plugin_listing.cpp
    Extension/Plugins/plugin_server_scope.cpp
    Extension/Plugins/plugin_vm.cpp
    Extension/Plugins/plugin_api.cpp
    Extension/Plugins/plugin_api_ui.cpp
    Extension/Plugins/plugin_api_more.cpp
    Extension/Plugins/plugin_api_world.cpp
    Extension/Plugins/plugin_api_vehicles.cpp
    Extension/Plugins/plugin_api_physics.cpp
    Extension/Plugins/plugin_api_services.cpp
    Extension/Plugins/plugin_api_input_lease.cpp
    Extension/Plugins/plugin_api_throwdowns.cpp
    Extension/Plugins/plugin_api_capture.cpp
    Extension/Plugins/plugin_api_object_physics.cpp
    Extension/Plugins/plugin_api_values.cpp
    Extension/Plugins/plugin_ui_values_reservations.cpp
    Extension/Plugins/plugin_content.cpp
    Extension/Plugins/plugin_api_effects.cpp
    Extension/Plugins/plugin_api_viewmodel.cpp
    Extension/Plugins/plugin_api_files.cpp
    Extension/Plugins/plugin_api_picture.cpp
    Extension/Plugins/plugin_api_replay.cpp
    Extension/Plugins/plugin_api_system.cpp
    Extension/Plugins/plugin_secrets.cpp
    Extension/Plugins/plugin_upload.cpp
    Extension/Plugins/plugin_api_graphics.cpp
    Extension/Plugins/plugin_zip_file.cpp
    Extension/Plugins/plugin_effects.cpp
    # The throwdown kit's store and the plugins' modes, which the plugin host and the game's
    # native UI share (kit::flag is the game's: Extension/Throwdowns/native_flag_session.cpp).
    Extension/Throwdowns/throwdown_kit.cpp
    Extension/Throwdowns/custom_modes.cpp
    Extension/Throwdowns/challenge_registry.cpp
    Extension/Plugins/plugin_host.cpp
    Extension/AnimationStudio/anim_core.cpp
    Extension/Skater/pose_offset.cpp
    Extension/Skater/pose_place.cpp
    Extension/Skater/pose_replay.cpp
    Extension/Plugins/plugin_stream_wave.cpp
    Extension/Plugins/plugin_vorbis.cpp
    Extension/Plugins/plugin_wave.cpp)
target_link_libraries(dingosdk_plugins PUBLIC dingosdk_json dingosdk_console_core PRIVATE dingosdk_luau dingosdk_launcher_support dingosdk_miniz dingosdk_stb_vorbis)
if(WIN32)
    target_sources(dingosdk_plugins PRIVATE Extension/Plugins/plugin_discovery.cpp)
    target_link_libraries(dingosdk_plugins PUBLIC dingosdk_mod_list)
    # reskate.picture's renderer: WIC reads and writes the pictures, DirectWrite reads the fonts.
    target_sources(dingosdk_plugins PRIVATE Extension/Plugins/plugin_picture.cpp)
    target_link_libraries(dingosdk_plugins PRIVATE windowscodecs dwrite ole32)
    # Kept sign-ins (DPAPI) and an upload's Content-MD5.
    target_link_libraries(dingosdk_plugins PRIVATE crypt32 bcrypt)
    # Plugins' own fonts, which DirectWrite alone reads: reskate.picture's texts, and the metrics and
    # glyphs of the texts plugins draw on the overlay, which reads them too
    # (Extension/UI/Overlay/plugin_fonts.cpp), so it is a library of its own.
    add_library(dingosdk_plugin_font STATIC Extension/Plugins/plugin_font.cpp)
    target_link_libraries(dingosdk_plugin_font PRIVATE dwrite)
    target_link_libraries(dingosdk_plugins PRIVATE dingosdk_plugin_font)
endif()
