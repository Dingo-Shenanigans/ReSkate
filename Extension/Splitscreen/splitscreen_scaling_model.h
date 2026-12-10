#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace dingosdk::splitscreen {

inline constexpr std::uint64_t kWorkingSetTrimMinDebounceMs = 3000;
inline constexpr std::uint64_t kWorkingSetTrimPeriodicIntervalMs = 45000;
inline constexpr double kWorkingSetHighWatermarkMb = 4096.0;
inline constexpr std::uint32_t kGuestCompactMeshPoolMinMb = 256u;
inline constexpr std::uint32_t kTransientTrimAgeFrames = 4u;
inline constexpr std::uint32_t kTransientTrimAgeFrames4P = 2u;
inline constexpr std::uint64_t kScalingEnforceIntervalMs = 2000u;

inline constexpr std::uint32_t kWin32FileShareRead = 0x00000001u;
inline constexpr std::uint32_t kWin32FileWriteData = 0x00000002u;
inline constexpr std::uint32_t kWin32GenericWrite = 0x40000000u;
inline constexpr std::uint32_t kWin32OpenExisting = 3u;
inline constexpr std::uint32_t kWin32FileFlagSequentialScan = 0x08000000u;
inline constexpr std::uint32_t kWin32FileFlagRandomAccess = 0x10000000u;
inline constexpr std::uint32_t kWin32FileFlagNoBuffering = 0x20000000u;

inline constexpr std::uint32_t kDxgiSwapEffectFlipSequential = 3u;
inline constexpr std::uint32_t kDxgiSwapEffectFlipDiscard = 4u;
inline constexpr std::uint32_t kDxgiSwapChainFlagAllowTearing = 0x0800u;
inline constexpr std::uint32_t kDxgiPresentTest = 0x0001u;
inline constexpr std::uint32_t kDxgiPresentRestart = 0x0004u;
inline constexpr std::uint32_t kDxgiPresentAllowTearing = 0x0200u;

// Determines whether a splitscreen guest should use stock/compact world & asset pools
// rather than ReSkate's oversized custom-park pools.
[[nodiscard]] constexpr bool should_use_compact_guest_pools(
    bool is_guest,
    bool custom_map_active,
    bool full_pools_override) noexcept
{
    return is_guest && !custom_map_active && !full_pools_override;
}

// Safely compares a Frostbite formatted float setting (e.g. "60", "60.0", "60.00")
// against an expected float target within tolerance.
[[nodiscard]] inline bool float_setting_matches(
    std::string_view actual,
    float expected,
    float eps = 0.25f) noexcept
{
    std::size_t pos = 0;
    while (pos < actual.size()) {
        const char ch = actual[pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            ++pos;
        } else {
            break;
        }
    }
    if (pos >= actual.size()) return false;
    float parsed = 0.0f;
    const auto res = std::from_chars(actual.data() + pos, actual.data() + actual.size(), parsed);
    if (res.ec != std::errc{} || !std::isfinite(parsed)) {
        return false;
    }
    return std::fabs(parsed - expected) <= eps;
}

// Resolves deterministic physical VRAM budget across splitscreen instances so background
// guests never see artificially shrunken WDDM per-process budget caps.
[[nodiscard]] constexpr std::uint64_t compute_hardware_vram_budget_mb(
    std::uint64_t dedicated_vram_bytes,
    std::uint64_t dxgi_budget_bytes) noexcept
{
    constexpr std::uint64_t kBytesPerMb = 1024ull * 1024ull;
    constexpr std::uint64_t kDiscreteThreshold = 1024ull * kBytesPerMb;
    if (dedicated_vram_bytes >= kDiscreteThreshold) {
        return (dedicated_vram_bytes * 85ull / 100ull) / kBytesPerMb;
    }
    if (dxgi_budget_bytes > 0) {
        return dxgi_budget_bytes / kBytesPerMb;
    }
    return 0;
}

struct ScalingProfile {
    std::uint32_t worker_threads{4};
    std::uint32_t server_job_threads{2};
    std::uint32_t parallel_transform_jobs{0};
    std::uint32_t max_pso_threads{2};
    std::uint32_t encode_worker_threads{0};
    std::uint32_t transient_trim_age_frames{0};
    std::uint32_t texture_pool_mb{0};
    std::uint32_t texture_headroom_kb{0};
    std::uint32_t on_demand_pool_kb{0};
    std::uint64_t sweepable_initial_virtual_bytes{0};
    std::uint64_t sweepable_extend_virtual_bytes{0};
    std::uint32_t mesh_pool_mb{520};
    double job_spin_us{10.0};
    double gi_throttle_hz{0.0};
    float mesh_lod_scale{0.0f};
    float mipmap_bias{0.0f};
    std::uint32_t render_ahead_limit{1};
    std::uint32_t skip_mipmap_count{0};
    std::uint32_t max_streaming_load_mb{0};
    std::uint32_t shadowmap_res{0};
    std::uint32_t shadowmap_slices{0};
    std::uint32_t sky_envmap_res{0};
    std::uint32_t local_ibl_shadow_res{0};
    bool instant_unloading{false};
    bool disable_distant_shadow_cache{false};
    bool disable_dynamic_sky_vis{false};
    bool disable_vsync{false};
    bool disable_triple_buffering{false};
    bool enable_transient_trim{false};
    bool enable_mesh_cull_tree{false};
    bool disable_guest_replay{false};
    bool disable_guest_echo_replay{false};
    bool custom_map_active{false};
    bool active{false};

    [[nodiscard]] constexpr std::uint32_t texture_pool_kb() const noexcept {
        return texture_pool_mb * 1024u;
    }

    [[nodiscard]] constexpr std::uint32_t mesh_pool_kb() const noexcept {
        return mesh_pool_mb * 1024u;
    }
};

// Computes per-instance Frostbite resource budgets scaled by player count, CPU cores, VRAM budget, and map type.
[[nodiscard]] inline ScalingProfile compute_scaling_profile(
    bool is_guest,
    std::uint32_t active_players,
    std::uint32_t logical_cores,
    std::uint64_t adapter_vram_budget_mb,
    bool custom_map_active = false) noexcept
{
    const std::uint32_t cores = (std::max)(1u, logical_cores);
    const std::uint32_t players = (std::max)(1u, active_players);

    ScalingProfile p{};
    p.custom_map_active = custom_map_active;
    if (!is_guest && players <= 1) {
        p.active = false;
        p.worker_threads = 4u;
        p.server_job_threads = 2u;
        p.parallel_transform_jobs = 0u;
        p.max_pso_threads = 2u;
        p.encode_worker_threads = 0u;
        p.transient_trim_age_frames = 0u;
        p.texture_pool_mb = 0u;
        p.texture_headroom_kb = 0u;
        p.on_demand_pool_kb = 0u;
        p.sweepable_initial_virtual_bytes = 0ull;
        p.sweepable_extend_virtual_bytes = 0ull;
        p.mesh_pool_mb = 520u;
        p.job_spin_us = 10.0;
        p.gi_throttle_hz = 0.0;
        p.mesh_lod_scale = 0.0f;
        p.mipmap_bias = 0.0f;
        p.render_ahead_limit = 1u;
        p.skip_mipmap_count = 0u;
        p.max_streaming_load_mb = 0u;
        p.shadowmap_res = 0u;
        p.shadowmap_slices = 0u;
        p.sky_envmap_res = 0u;
        p.local_ibl_shadow_res = 0u;
        p.instant_unloading = false;
        p.disable_distant_shadow_cache = false;
        p.disable_dynamic_sky_vis = false;
        p.disable_vsync = false;
        p.disable_triple_buffering = false;
        p.enable_transient_trim = false;
        p.enable_mesh_cull_tree = false;
        p.disable_guest_replay = false;
        p.disable_guest_echo_replay = false;
        return p;
    }

    const std::uint32_t planned = (std::max)(players, 3u);
    p.worker_threads = std::clamp(cores / planned, 2u, 6u);
    p.server_job_threads = 2u;
    p.parallel_transform_jobs = 2u;
    p.max_pso_threads = 2u;
    // Keep DX12 parallel encode worker count at stock (0 = omitted); capping it at boot on 3P/4P
    // guests was only present on hung P3/P4 instances while P2 (stock) switched maps cleanly.
    p.encode_worker_threads = 0u;
    p.transient_trim_age_frames = (players >= 4u) ? kTransientTrimAgeFrames4P : kTransientTrimAgeFrames;

    const bool tight_vram = (adapter_vram_budget_mb > 0 && adapter_vram_budget_mb <= 9600ull);
    if (is_guest) {
        std::uint32_t base_tex = tight_vram
            ? ((players <= 2u) ? 448u : ((players == 3u) ? 320u : 224u))
            : ((players <= 2u) ? 512u : ((players == 3u) ? 384u : 256u));
        if (adapter_vram_budget_mb > 0) {
            const std::uint32_t cap = static_cast<std::uint32_t>(
                std::clamp<std::uint64_t>((adapter_vram_budget_mb * 18u / 100u) / (std::max)(players, 2u), 192u, 512u));
            base_tex = (std::min)(base_tex, cap);
        }
        if (custom_map_active && (adapter_vram_budget_mb == 0 || adapter_vram_budget_mb > 6144ull)) {
            const std::uint32_t custom_floor = (players <= 2u) ? 640u : 576u;
            base_tex = (std::max)(base_tex, custom_floor);
        }
        p.texture_pool_mb = base_tex;
    } else {
        std::uint32_t base_tex = tight_vram
            ? ((players == 2u) ? 576u : ((players == 3u) ? 384u : 256u))
            : ((players == 2u) ? 640u : ((players == 3u) ? 448u : 320u));
        if (adapter_vram_budget_mb > 0) {
            const std::uint32_t cap = static_cast<std::uint32_t>(
                std::clamp<std::uint64_t>((adapter_vram_budget_mb * 24u / 100u) / players, 224u, 768u));
            base_tex = (std::min)(base_tex, cap);
        }
        if (custom_map_active && (adapter_vram_budget_mb == 0 || adapter_vram_budget_mb > 6144ull)) {
            const std::uint32_t custom_floor = (players <= 2u) ? 768u : 640u;
            base_tex = (std::max)(base_tex, custom_floor);
        }
        p.texture_pool_mb = base_tex;
    }

    // San Vansterdam's streamed cells require the stock 520 MB mesh pool minimum; shrinking
    // below 520 MB drops world chunks and causes missing/low-poly map geometry.
    p.mesh_pool_mb = 520u;
    p.texture_headroom_kb = (players >= 3u) ? 16384u : 32768u;
    p.on_demand_pool_kb = 2048u;
    // Keep Frostbite's boot-time sweepable virtual pool initial slab at stock (0 = omitted, 512 MB)
    // and extend slabs at 128 MB across all player counts. Shrinking the initial slab to 224-320 MB
    // (and extend to 64 MB) on 3P/4P guests caused P3/P4 to thrash disk (6.5 MB/s) and hang in
    // Starting server [5] on map switches, while P2 (0 / 128 MB) switched maps cleanly in 4P.
    p.sweepable_initial_virtual_bytes = 0ull;
    p.sweepable_extend_virtual_bytes = 128ull * 1024ull * 1024ull;
    p.job_spin_us = 0.0;
    if (is_guest) {
        p.gi_throttle_hz = (players <= 2u) ? 15.0 : ((players == 3u) ? 12.0 : 8.0);
    } else {
        p.gi_throttle_hz = (players <= 2u) ? 0.0 : ((players == 3u) ? 20.0 : 8.0);
    }
    p.mesh_lod_scale = (players <= 2u) ? 0.85f : 0.75f;
    p.mipmap_bias = (players >= 4u) ? 1.0f : ((players >= 3u) ? 0.5f : 0.0f);
    p.render_ahead_limit = 1u;
    // Cap SkipMipmapCount at 1 on 3P/4P (0 on 2P); skipping 2 mips (16x pixel reduction)
    // degrades/drops small UI icons and character textures without lowering Frostbite's
    // resident texture floor on dense custom maps.
    p.skip_mipmap_count = (players >= 3u) ? 1u : 0u;
    // Keep TextureStreaming.MaxStreamingLoadSizeMB uncapped (0 = omitted); capping to 32 MB at 4P
    // starved custom-map streaming during map switches and prevented Frostbite's loading screen from dismissing.
    p.max_streaming_load_mb = 0u;
    p.shadowmap_res = (players >= 3u) ? 512u : 0u;
    p.shadowmap_slices = (players >= 4u) ? 2u : ((players == 3u) ? 3u : 0u);
    p.sky_envmap_res = (players >= 3u) ? 64u : 0u;
    p.local_ibl_shadow_res = (players >= 4u) ? 64u : ((players >= 3u) ? 128u : 0u);
    p.instant_unloading = !custom_map_active;
    p.disable_distant_shadow_cache = (players >= 4u);
    p.disable_dynamic_sky_vis = (players >= 4u);
    p.disable_vsync = true;
    p.disable_triple_buffering = true;
    p.enable_transient_trim = true;
    p.enable_mesh_cull_tree = false;
    p.disable_guest_replay = is_guest;
    p.disable_guest_echo_replay = is_guest;
    p.active = true;
    return p;
}

[[nodiscard]] inline std::wstring build_guest_scaling_cli_args(const ScalingProfile& p) {
    const std::uint32_t tex_kb = (p.texture_pool_mb > 0) ? p.texture_pool_kb() : (512u * 1024u);
    const std::uint32_t headroom_kb = (p.texture_headroom_kb > 0) ? p.texture_headroom_kb : 32768u;
    const std::uint32_t on_demand_kb = (p.on_demand_pool_kb > 0) ? p.on_demand_pool_kb : 2048u;
    const std::uint32_t trim_age = (p.transient_trim_age_frames > 0) ? p.transient_trim_age_frames : kTransientTrimAgeFrames;
    std::wstring args = std::format(
        L"-Thread.MaxProcessorCount {} -Thread.ProcessorCount {} "
        L"-DingoJobManager.ServerJobThreadCount {} "
        L"-TextureStreaming.OverridePoolSize 1 "
        L"-TextureStreaming.PoolSize {} -TextureStreaming.PoolHeadroomSize {} "
        L"-TextureStreaming.OnDemandPoolSize {} -TextureStreaming.TrimFallbackOverflow 1 "
        L"-TextureStreaming.UnloadInPlaceEnable 1 "
        L"-RenderDevice.RenderAheadLimit {} -RenderDevice.TripleBufferingEnable 0 "
        L"-RenderDevice.MaxPsoThreads {} "
        L"-RenderDevice.NvidiaAftermathEnable 0 "
        L"-RenderDevice.Dx12EnableTransientTexturePoolTrim 1 "
        L"-RenderDevice.Dx12TransientTexturePoolHeapTrimAgeThreshold {} "
        L"-RenderDevice.Dx12TransientTexturePoolResourceCacheTrimAgeThreshold {} "
        L"-RenderDevice.TransientResourceAllocatorTrimEnable 1 "
        L"-RenderDevice.TransientResourceAllocatorTrimDelayFrames {} "
        L"-RenderDevice.TransientResourceAllocatorCacheExpireFrames {} "
        L"-RenderDevice.FrameResourceFreeEnable 1 -RenderDevice.FrameResourceFreeFrameCount 2 "
        L"-ResourceManager.CasBundleDecompressBufferCount 2 "
        L"-ResourceManager.CasBundleDecompressBufferSizeKb 128 "
        L"-ResourceManager.CasBundleReadBufferSizeKb 1024 "
        L"-Audio.AudioCoreMixJobThreadCount 1 -Audio.AudioCoreMaxMixJobThreadCount 1 "
        L"-Audio.AudioCoreMultipleMixJobsEnabled 0 -Audio.MaxAudioObstructionQueryCount 4 "
        L"-Enlighten.JobCount 1 -Enlighten.LightProbeJobsMax 1 "
        L"-ClothSystem.ClientClothWorldThreadCount 1 -Ant.SceneOpMatrixThreadCount 1 "
        L"-WorldRender.TransformProviderWideProcessThreads 1 "
        L"-TextureStreamingLoadStateProvider.Enabled 0 "
        L"-MeshStreamingLoadStateProvider.Enabled 0 "
        L"-VirtualTextureComputeStateProvider.Enabled 0 "
        L"-RenderingLoadStateProvider.Enabled 0",
        p.worker_threads,
        p.worker_threads,
        p.server_job_threads,
        tex_kb,
        headroom_kb,
        on_demand_kb,
        p.render_ahead_limit,
        p.max_pso_threads,
        trim_age,
        trim_age,
        trim_age,
        trim_age);
    if (p.instant_unloading) {
        args += L" -TextureStreaming.InstantUnloadingEnable 1";
    }
    if (p.sweepable_initial_virtual_bytes > 0) {
        args += std::format(L" -TextureStreaming.SweepableVirtualPoolInitialVirtualSize {}", p.sweepable_initial_virtual_bytes);
    }
    if (p.sweepable_extend_virtual_bytes > 0) {
        args += std::format(L" -TextureStreaming.SweepableVirtualPoolExtendVirtualSize {}", p.sweepable_extend_virtual_bytes);
    }
    if (p.mipmap_bias > 0.0f) {
        args += std::format(L" -TextureStreaming.MipmapBiasHigh {:.2f} -TextureStreaming.MipmapBiasLow {:.2f}",
            p.mipmap_bias, p.mipmap_bias);
    }
    if (p.max_streaming_load_mb > 0) {
        args += std::format(L" -TextureStreaming.MaxStreamingLoadSizeMB {}", p.max_streaming_load_mb);
    }
    if (p.disable_vsync) {
        args += L" -RenderDevice.VSyncEnable 0";
    }
    if (p.encode_worker_threads > 0) {
        args += std::format(L" -RenderDevice.Core2ParallelEncodeWorkerCount {}", p.encode_worker_threads);
    }
    if (p.disable_guest_replay) {
        args +=
            L" -Replay.Enable 0 -Replay.EnableClipWriteAtBoot 0 -Replay.HeapAllowGrow 0"
            L" -Replay.BufferSizeInMB 8 -Replay.CacheSizeInMB 4"
            L" -Replay.HeapCoreSizeInMB 8 -Replay.HeapReserveSizeInMB 8"
            L" -Replay.MinimumBufferSizeInMB 4";
    }
    if (p.disable_guest_echo_replay) {
        args +=
            L" -Echo.AntReplayControls 0 -Echo.MemoryTicksPerBuffer 0"
            L" -Ant.RecordReplay 0 -Ant.ReplayBufferSizeClient 0";
    }
    if (p.skip_mipmap_count > 0) {
        args += std::format(L" -Texture.SkipMipmapCount {}", p.skip_mipmap_count);
    }
    if (p.shadowmap_res > 0) {
        args += std::format(L" -WorldRender.ShadowmapResolution {}", p.shadowmap_res);
    }
    if (p.shadowmap_slices > 0) {
        args += std::format(L" -WorldRender.ShadowmapSliceCount {}", p.shadowmap_slices);
    }
    if (p.sky_envmap_res > 0) {
        args += std::format(L" -WorldRender.SkyEnvmapResolution {}", p.sky_envmap_res);
    }
    if (p.local_ibl_shadow_res > 0) {
        args += std::format(L" -WorldRender.LocalIBLShadowmapResolution {}", p.local_ibl_shadow_res);
    }
    if (p.disable_distant_shadow_cache) {
        args += L" -WorldRender.DistantShadowCacheEnable 0";
    }
    if (p.disable_dynamic_sky_vis) {
        args += L" -WorldRender.DynamicSkyVisEnable 0";
    }
    return args;
}

[[nodiscard]] inline std::string build_guest_startup_lua_script(const ScalingProfile& p) {
    const std::uint32_t tex_kb = (p.texture_pool_mb > 0) ? p.texture_pool_kb() : (512u * 1024u);
    const std::uint32_t headroom_kb = (p.texture_headroom_kb > 0) ? p.texture_headroom_kb : 32768u;
    const std::uint32_t on_demand_kb = (p.on_demand_pool_kb > 0) ? p.on_demand_pool_kb : 2048u;
    const std::uint32_t trim_age = (p.transient_trim_age_frames > 0) ? p.transient_trim_age_frames : kTransientTrimAgeFrames;
    std::string script = std::format(
        "Thread=Thread or {{}}\n"
        "Thread.MaxProcessorCount={}\n"
        "Thread.ProcessorCount={}\n"
        "DingoJobManager=DingoJobManager or {{}}\n"
        "DingoJobManager.ServerJobThreadCount={}\n"
        "TextureStreaming=TextureStreaming or {{}}\n"
        "TextureStreaming.OverridePoolSize=true\n"
        "TextureStreaming.PoolSize={}\n"
        "TextureStreaming.PoolHeadroomSize={}\n"
        "TextureStreaming.OnDemandPoolSize={}\n"
        "TextureStreaming.TrimFallbackOverflow=true\n"
        "TextureStreaming.UnloadInPlaceEnable=true\n"
        "RenderDevice=RenderDevice or {{}}\n"
        "RenderDevice.RenderAheadLimit={}\n"
        "RenderDevice.TripleBufferingEnable=false\n"
        "RenderDevice.MaxPsoThreads={}\n"
        "RenderDevice.NvidiaAftermathEnable=false\n"
        "RenderDevice.Dx12EnableTransientTexturePoolTrim=true\n"
        "RenderDevice.Dx12TransientTexturePoolHeapTrimAgeThreshold={}\n"
        "RenderDevice.Dx12TransientTexturePoolResourceCacheTrimAgeThreshold={}\n"
        "RenderDevice.TransientResourceAllocatorTrimEnable=true\n"
        "RenderDevice.TransientResourceAllocatorTrimDelayFrames={}\n"
        "RenderDevice.TransientResourceAllocatorCacheExpireFrames={}\n"
        "RenderDevice.FrameResourceFreeEnable=true\n"
        "RenderDevice.FrameResourceFreeFrameCount=2\n"
        "ResourceManager=ResourceManager or {{}}\n"
        "ResourceManager.CasBundleDecompressBufferCount=2\n"
        "ResourceManager.CasBundleDecompressBufferSizeKb=128\n"
        "ResourceManager.CasBundleReadBufferSizeKb=1024\n"
        "Audio=Audio or {{}}\n"
        "Audio.AudioCoreMixJobThreadCount=1\n"
        "Audio.AudioCoreMaxMixJobThreadCount=1\n"
        "Audio.AudioCoreMultipleMixJobsEnabled=false\n"
        "Audio.MaxAudioObstructionQueryCount=4\n"
        "Enlighten=Enlighten or {{}}\n"
        "Enlighten.JobCount=1\n"
        "Enlighten.LightProbeJobsMax=1\n"
        "ClothSystem=ClothSystem or {{}}\n"
        "ClothSystem.ClientClothWorldThreadCount=1\n"
        "Ant=Ant or {{}}\n"
        "Ant.SceneOpMatrixThreadCount=1\n"
        "WorldRender=WorldRender or {{}}\n"
        "WorldRender.TransformProviderWideProcessThreads=1\n"
        "TextureStreamingLoadStateProvider=TextureStreamingLoadStateProvider or {{}}\n"
        "TextureStreamingLoadStateProvider.Enabled=false\n"
        "MeshStreamingLoadStateProvider=MeshStreamingLoadStateProvider or {{}}\n"
        "MeshStreamingLoadStateProvider.Enabled=false\n"
        "VirtualTextureComputeStateProvider=VirtualTextureComputeStateProvider or {{}}\n"
        "VirtualTextureComputeStateProvider.Enabled=false\n"
        "RenderingLoadStateProvider=RenderingLoadStateProvider or {{}}\n"
        "RenderingLoadStateProvider.Enabled=false",
        p.worker_threads,
        p.worker_threads,
        p.server_job_threads,
        tex_kb,
        headroom_kb,
        on_demand_kb,
        p.render_ahead_limit,
        p.max_pso_threads,
        trim_age,
        trim_age,
        trim_age,
        trim_age);
    if (p.instant_unloading) {
        script += "\nTextureStreaming.InstantUnloadingEnable=true";
    }
    if (p.sweepable_initial_virtual_bytes > 0) {
        script += std::format("\nTextureStreaming.SweepableVirtualPoolInitialVirtualSize={}", p.sweepable_initial_virtual_bytes);
    }
    if (p.sweepable_extend_virtual_bytes > 0) {
        script += std::format("\nTextureStreaming.SweepableVirtualPoolExtendVirtualSize={}", p.sweepable_extend_virtual_bytes);
    }
    if (p.mipmap_bias > 0.0f) {
        script += std::format("\nTextureStreaming.MipmapBiasHigh={:.2f}\nTextureStreaming.MipmapBiasLow={:.2f}",
            p.mipmap_bias, p.mipmap_bias);
    }
    if (p.max_streaming_load_mb > 0) {
        script += std::format("\nTextureStreaming.MaxStreamingLoadSizeMB={}", p.max_streaming_load_mb);
    }
    if (p.disable_vsync) {
        script += "\nRenderDevice.VSyncEnable=false";
    }
    if (p.encode_worker_threads > 0) {
        script += std::format("\nRenderDevice.Core2ParallelEncodeWorkerCount={}", p.encode_worker_threads);
    }
    if (p.disable_guest_replay) {
        script +=
            "\nReplay=Replay or {}\n"
            "Replay.Enable=false\n"
            "Replay.EnableClipWriteAtBoot=false\n"
            "Replay.HeapAllowGrow=false\n"
            "Replay.BufferSizeInMB=8\n"
            "Replay.CacheSizeInMB=4\n"
            "Replay.HeapCoreSizeInMB=8\n"
            "Replay.HeapReserveSizeInMB=8\n"
            "Replay.MinimumBufferSizeInMB=4";
    }
    if (p.disable_guest_echo_replay) {
        script +=
            "\nEcho=Echo or {}\n"
            "Echo.AntReplayControls=false\n"
            "Echo.MemoryTicksPerBuffer=0\n"
            "Ant=Ant or {}\n"
            "Ant.RecordReplay=false\n"
            "Ant.ReplayBufferSizeClient=0";
    }
    if (p.skip_mipmap_count > 0) {
        script += std::format(
            "\nTexture=Texture or {{}}\nTexture.SkipMipmapCount={}",
            p.skip_mipmap_count);
    }
    if (p.shadowmap_res > 0 || p.shadowmap_slices > 0 || p.sky_envmap_res > 0 ||
        p.local_ibl_shadow_res > 0 || p.disable_distant_shadow_cache || p.disable_dynamic_sky_vis) {
        script += "\nWorldRender=WorldRender or {}";
        if (p.shadowmap_res > 0) {
            script += std::format("\nWorldRender.ShadowmapResolution={}", p.shadowmap_res);
        }
        if (p.shadowmap_slices > 0) {
            script += std::format("\nWorldRender.ShadowmapSliceCount={}", p.shadowmap_slices);
        }
        if (p.sky_envmap_res > 0) {
            script += std::format("\nWorldRender.SkyEnvmapResolution={}", p.sky_envmap_res);
        }
        if (p.local_ibl_shadow_res > 0) {
            script += std::format("\nWorldRender.LocalIBLShadowmapResolution={}", p.local_ibl_shadow_res);
        }
        if (p.disable_distant_shadow_cache) {
            script += "\nWorldRender.DistantShadowCacheEnable=false";
        }
        if (p.disable_dynamic_sky_vis) {
            script += "\nWorldRender.DynamicSkyVisEnable=false";
        }
    }
    return script;
}

[[nodiscard]] inline bool should_trim_working_set(
    bool splitscreen_active,
    std::uint64_t now_ms,
    std::uint64_t last_trim_ms,
    double current_ws_mb,
    bool is_transition_event) noexcept
{
    if (last_trim_ms != 0 && now_ms >= last_trim_ms &&
        (now_ms - last_trim_ms) < kWorkingSetTrimMinDebounceMs) {
        return false;
    }
    if (is_transition_event) {
        return true;
    }
    if (!splitscreen_active) {
        return false;
    }
    if (current_ws_mb < kWorkingSetHighWatermarkMb) {
        return false;
    }
    return last_trim_ms == 0 ||
        (now_ms >= last_trim_ms && (now_ms - last_trim_ms) >= kWorkingSetTrimPeriodicIntervalMs);
}

[[nodiscard]] constexpr bool should_trim_on_level_transition(
    bool splitscreen_active,
    bool is_guest) noexcept
{
    return splitscreen_active || is_guest;
}

// Only trim the working set when leaving the previous level (Frostbite state 14), not mid-load
// (state 9), so we free the old map's pages without evicting freshly loaded assets.
[[nodiscard]] constexpr bool should_trim_on_level_transition_state(
    bool splitscreen_active,
    bool is_guest,
    unsigned next_state) noexcept
{
    return should_trim_on_level_transition(splitscreen_active, is_guest) && next_state == 14u;
}

// Returns true when a sequential splitscreen map switch is still pending for `my_slot`
// (either `my_slot` is the active loading slot or is queued behind an earlier slot).
// Once `active_slot` advances past `my_slot`, `my_slot` has finished loading and can
// immediately re-enforce its splitscreen texture pool cap so excess VRAM is freed for
// subsequent loading players.
[[nodiscard]] constexpr bool is_map_switch_pending_for_slot(
    bool map_switch_active,
    std::int32_t active_slot,
    std::uint32_t my_slot) noexcept
{
    if (!map_switch_active || active_slot < 0) {
        return false;
    }
    return static_cast<std::int32_t>(my_slot) >= active_slot;
}

// Gates runtime scaling CVar enforcement (TextureStreaming.PoolSize, TrimFallbackOverflow=1,
// periodic working-set trims) so we never mutate streaming CVars or evict textures while an
// instance is loading, waiting for its skater/loading screen to dismiss, or queued/loading
// in a sequential map switch.
[[nodiscard]] constexpr bool should_run_scaling_enforcement(
    bool profile_active,
    bool ready,
    bool skater_live,
    bool slot_map_switch_pending) noexcept
{
    return profile_active && ready && skater_live && !slot_map_switch_pending;
}

// Frostbite's streaming and rendering load-state providers block LoadStateManager domain 2 queries:
// level schematics stall skater spawning for their 30s timeout and suppress LoadScreenControlEntity
// hide events, while TransitionManager's "transitionManagerIsWorldCurrentlyLoading" query has no
// timeout and permanently holds the "skate. EARLY ACCESS" transition curtain when any domain-2
// provider reports state 0 (Loading). Under 3P/4P multi-instance VRAM & 520 MB mesh-pool caps,
// mesh/texture ratios and RenderingLoadStateProvider's camera streaming box query cannot converge.
// Disabling all four read-only providers makes each immediately report state 3 (FullyLoaded)
// without disabling world, mesh, or texture streaming itself.
inline constexpr std::array<const char*, 4> kSplitscreenLoadStateProviderCVars = {
    "TextureStreamingLoadStateProvider.Enabled",
    "MeshStreamingLoadStateProvider.Enabled",
    "VirtualTextureComputeStateProvider.Enabled",
    "RenderingLoadStateProvider.Enabled",
};

[[nodiscard]] inline bool is_archive_data_path(std::wstring_view path) noexcept {
    if (path.empty()) return false;
    const auto ends_with_ci = [path](std::wstring_view suffix) noexcept {
        if (path.size() < suffix.size()) return false;
        const std::size_t start = path.size() - suffix.size();
        for (std::size_t i = 0; i < suffix.size(); ++i) {
            wchar_t a = path[start + i];
            wchar_t b = suffix[i];
            if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a - L'A' + L'a');
            if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b - L'A' + L'a');
            if (a != b) return false;
        }
        return true;
    };
    return ends_with_ci(L".cas") || ends_with_ci(L".toc") ||
           ends_with_ci(L".sb") || ends_with_ci(L".cat");
}

struct ArchiveOpenFlagsResult {
    std::uint32_t share_mode{0};
    std::uint32_t flags_and_attributes{0};
    bool modified{false};
};

// Hints Windows file cache for multi-instance shared reads on Frostbite .cas/.toc/.sb/.cat archives.
[[nodiscard]] inline ArchiveOpenFlagsResult compute_archive_open_flags(
    std::wstring_view path,
    std::uint32_t desired_access,
    std::uint32_t creation_disposition,
    std::uint32_t share_mode,
    std::uint32_t flags_and_attributes) noexcept
{
    ArchiveOpenFlagsResult out{share_mode, flags_and_attributes, false};
    if (!is_archive_data_path(path)) {
        return out;
    }
    if ((desired_access & (kWin32GenericWrite | kWin32FileWriteData)) != 0 ||
        creation_disposition != kWin32OpenExisting) {
        return out;
    }

    const std::uint32_t orig_share = out.share_mode;
    const std::uint32_t orig_flags = out.flags_and_attributes;
    out.share_mode |= kWin32FileShareRead;
    if ((out.flags_and_attributes & kWin32FileFlagNoBuffering) == 0) {
        out.flags_and_attributes &= ~kWin32FileFlagSequentialScan;
        out.flags_and_attributes |= kWin32FileFlagRandomAccess;
    }
    out.modified = (out.share_mode != orig_share) || (out.flags_and_attributes != orig_flags);
    return out;
}

[[nodiscard]] inline std::uint32_t compute_dxgi_tearing_creation_flags(
    std::uint32_t current_flags,
    std::uint32_t swap_effect,
    bool windowed,
    bool tearing_supported,
    bool& added_tearing) noexcept
{
    added_tearing = false;
    const bool flip_model =
        (swap_effect == kDxgiSwapEffectFlipSequential) || (swap_effect == kDxgiSwapEffectFlipDiscard);
    if (!windowed || !tearing_supported || !flip_model) {
        return current_flags;
    }
    if ((current_flags & kDxgiSwapChainFlagAllowTearing) != 0) {
        return current_flags;
    }
    added_tearing = true;
    return current_flags | kDxgiSwapChainFlagAllowTearing;
}

[[nodiscard]] inline bool should_use_dxgi_tearing_present(
    bool unfocused_render_enabled,
    std::uint32_t interval,
    std::uint32_t flags,
    bool swapchain_allows_tearing,
    bool swapchain_windowed,
    bool tearing_rejected,
    bool shared_monitor_tile = false) noexcept
{
    return unfocused_render_enabled &&
        !tearing_rejected &&
        !shared_monitor_tile &&
        swapchain_allows_tearing &&
        swapchain_windowed &&
        interval == 0u &&
        (flags & (kDxgiPresentTest | kDxgiPresentRestart)) == 0;
}

// Computes a per-instance resolution/upscaler tier offset for asymmetric multi-monitor viewports
// during 3P sessions (where GPU headroom is abundant). At 4P, returns 0 so smaller split tiles
// do not steal GPU time or VRAM from a fullscreen 1440p/4K instance.
// Returns 0 for single-monitor layouts, 1P/2P/4P, or symmetric viewports.
[[nodiscard]] inline int compute_viewport_quality_tier_offset(
    std::uint32_t my_w,
    std::uint32_t my_h,
    std::uint32_t max_w,
    std::uint32_t max_h,
    std::uint32_t active_players,
    bool is_multi_monitor) noexcept
{
    if (!is_multi_monitor || active_players != 3u || my_w == 0u || my_h == 0u || max_w == 0u || max_h == 0u) {
        return 0;
    }
    const double my_px = static_cast<double>(my_w) * static_cast<double>(my_h);
    const double max_px = static_cast<double>(max_w) * static_cast<double>(max_h);
    if (max_px <= 0.0 || my_px >= max_px) {
        return 0;
    }
    const double ratio = my_px / max_px;
    if (ratio <= 0.35) {
        return 2;
    }
    if (ratio <= 0.65) {
        return 1;
    }
    return 0;
}

// Adjusts a TierManager Resolution / DLSS / FSR / XeSS quality key by `tier_offset`
// (positive = higher quality / sharper internal resolution, negative = lower quality / faster).
[[nodiscard]] inline std::string adjust_tier_option_for_viewport(
    std::string_view setting_name,
    std::string_view value,
    int tier_offset)
{
    if (tier_offset == 0) {
        return std::string(value);
    }
    const auto shift_in_table = [&](const char* const* table, std::size_t count) -> std::string {
        for (std::size_t i = 0; i < count; ++i) {
            if (value == table[i]) {
                // Table is ordered from lowest quality (index 0) to highest quality (count - 1).
                const int target = std::clamp(static_cast<int>(i) + tier_offset, 0, static_cast<int>(count) - 1);
                return std::string(table[static_cast<std::size_t>(target)]);
            }
        }
        return std::string(value);
    };

    if (setting_name == "Resolution") {
        static constexpr const char* kScale[] = {
            "resolution_scale_0_5_to_1",
            "resolution_scale_0_6_to_1",
            "resolution_scale_0_7_to_1",
            "resolution_scale_0_8_to_1",
            "resolution_scale_0_9_to_1",
            "resolution_scale_1"
        };
        return shift_in_table(kScale, std::size(kScale));
    }
    if (setting_name == "Frame Synthesis Quality DLSS") {
        static constexpr const char* kDlss[] = {
            "frame_synthesis_quality_dlss_ultra_performance",
            "frame_synthesis_quality_dlss_performance",
            "frame_synthesis_quality_dlss_balanced",
            "frame_synthesis_quality_dlss_quality",
            "frame_synthesis_quality_dlss_dlaa"
        };
        return shift_in_table(kDlss, std::size(kDlss));
    }
    if (setting_name == "Frame Synthesis Quality FSR") {
        static constexpr const char* kFsr[] = {
            "frame_synthesis_quality_fsr3_performance",
            "frame_synthesis_quality_fsr3_balanced",
            "frame_synthesis_quality_fsr3_quality",
            "frame_synthesis_quality_fsr3_ultra_quality",
            "frame_synthesis_quality_fsr3_native"
        };
        return shift_in_table(kFsr, std::size(kFsr));
    }
    if (setting_name == "Frame Synthesis Quality XeSS") {
        static constexpr const char* kXess[] = {
            "frame_synthesis_quality_xe_ss_ultra_performance",
            "frame_synthesis_quality_xe_ss_performance",
            "frame_synthesis_quality_xe_ss_balanced",
            "frame_synthesis_quality_xe_ss_quality",
            "frame_synthesis_quality_xe_ss_ultra_quality",
            "frame_synthesis_quality_xe_ss_ultra_quality_plus",
            "frame_synthesis_quality_xe_ss_native"
        };
        return shift_in_table(kXess, std::size(kXess));
    }
    return std::string(value);
}

// Computes a deterministic, WDDM-immune MeshStreaming.PoolSize (in KiB) for custom maps in
// splitscreen. Under 3P/4P splitscreen, Windows WDDM divides per-process DXGI budgets down to
// ~2 GB with 0 MB free, which otherwise clamps custom maps back to the stock 520 MB pool; when
// a custom map's world meshes exceed 520 MB (e.g. Tokyo = 719 MB), Frostbite runs out of mesh
// pool room and spawns skaters and skateboards completely invisible.
[[nodiscard]] constexpr std::uint32_t compute_splitscreen_custom_mesh_pool_kb(
    std::uint32_t active_players,
    std::uint64_t map_mesh_bytes,
    std::uint64_t card_dedicated_bytes) noexcept
{
    constexpr std::uint32_t kStockKb = 532960u;
    constexpr std::uint32_t kUnknownCustomKb = 896u * 1024u;
    constexpr std::uint64_t kEightGib = 8ull << 30;
    constexpr std::uint64_t kSlack = 256ull << 20;

    const std::uint32_t players = (std::max)(2u, active_players);
    const bool low_vram = (card_dedicated_bytes > 0 && card_dedicated_bytes <= kEightGib + kSlack);
    std::uint32_t max_kb = 1152u * 1024u;
    if (players <= 2u) {
        max_kb = low_vram ? (1024u * 1024u) : (1536u * 1024u);
    } else if (players == 3u) {
        max_kb = low_vram ? (960u * 1024u) : (1280u * 1024u);
    } else {
        max_kb = low_vram ? (896u * 1024u) : (1152u * 1024u);
    }

    if (map_mesh_bytes == 0) {
        return std::clamp(kUnknownCustomKb, kStockKb, max_kb);
    }

    const std::uint64_t extra_pct = (players <= 2u) ? 75ull : ((players == 3u) ? 65ull : 60ull);
    const std::uint64_t extra_kb = ((map_mesh_bytes * extra_pct) / 100ull) / 1024ull;
    const std::uint64_t target_kb = static_cast<std::uint64_t>(kStockKb) + extra_kb;
    return static_cast<std::uint32_t>(
        std::clamp<std::uint64_t>(target_kb, kStockKb, max_kb));
}

// Decides whether scaling_tick should overwrite TextureStreaming.PoolSize.
// Always applies target_kb on policy changes (player count, custom/retail map change, or forced
// reapply). During periodic 2-second drift checks, only reclamps downward if Frostbite jumped
// well above target (e.g. a TierManager preset resetting PoolSize back to ~1440 MB), avoiding
// a 2-second eviction loop when Frostbite auto-expands PoolSize for resident UI/skater textures.
[[nodiscard]] constexpr bool should_reclamp_texture_pool_kb(
    std::uint32_t current_kb,
    std::uint32_t target_kb,
    bool policy_changed) noexcept
{
    if (target_kb == 0u) return false;
    if (policy_changed) {
        return current_kb != target_kb;
    }
    const std::uint32_t drift_ceiling_kb = (std::max)(target_kb + 131072u, (target_kb * 3u) / 2u);
    return current_kb > drift_ceiling_kb;
}

} // namespace dingosdk::splitscreen
