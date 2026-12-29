#pragma once
#include "Engine/Game/Build/fingerprint.h"

namespace dingosdk::game::build::v20260929::mesh_pool {
// The mesh streaming pool (Runtime/client_tick.cpp, mesh_pool): one heap in video memory, kept by the mesh streaming
// manager, the object the global at `manager` points to (load_waits.h, mesh_streaming). At +`heap` is the pool's object,
// 0 while there is none; at +`size` the bytes it was asked for and at +`whole` the bytes it takes, its headroom included.
//
// It is made as a level begins (FUN_143f5f140), of MeshStreaming.PoolSize unless the level's own data names a size, and
// one that has that size already stays. (A second one in RAM, CpuPoolEnabled, is off on Windows: Platform/Win32.lua among
// the game's DefaultSettings.) In a load that ReSkate asks for, that is 28 to 57 ms into Waiting for level (7,
// client_state.h), by the world's own server; a client without one of its own does it as that state ends. A setting
// changed later is for the next pool.
//
// The last level's is given up during Starting server (5), in step 2 of the level registry (level_loading.h). +`heap` is
// 0 from then on, but it is still video memory in use: the renderer lets go of a heap only when the GPU has finished the
// frames under way, and logs show both pools in use 0.2 s into Waiting for level.
//   heap_use (FUN_143f5f140): cmp qword [r13 + heap], 0 / je / cmp [r13 + size], r12d / jne / mov eax, [rbp + 0x7f] /
//     cmp [r13 + whole], eax (its last byte cut off)
//   manager_use (the renderer's begin, FUN_14507a2d0): mov rcx, [rip + manager] / test / je / call FUN_143e898e0 (whether
//     there is a pool) / test / jne / mov al, renderer_meshes_left / ...
inline constexpr std::uint32_t manager = 0x7703180, heap = 0x2da800, size = 0x2da808, whole = 0x2da80c;
inline constexpr Fingerprint heap_use{0x3f5f1fb, {
    0x49,0x83,0xbd,0x00,0xa8,0x2d,0x00,0x00,0x0f,0x84,0xb1,0x00,0x00,0x00,0x45,0x39,
    0xa5,0x08,0xa8,0x2d,0x00,0x75,0x25,0x8b,0x45,0x7f,0x41,0x39,0x85,0x0c,0xa8,0x2d}};
inline constexpr Fingerprint manager_use{0x507a3ca, {
    0x48,0x8b,0x0d,0xaf,0x8d,0x68,0x02,0x48,0x85,0xc9,0x74,0x0d,0xe8,0x05,0xf5,0xe0,
    0xfe,0x84,0xc0,0x75,0x04,0xb0,0x02,0xeb,0x02,0x32,0xc0,0x0a,0xd8,0x41,0x88,0x5f}};
}
