#pragma once
#include "game_view.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/camera_cut.h"
#include "Engine/Game/Build/20260929/client_source_spawn.h"
#include "Engine/Game/Build/20260929/engine.h"

namespace dingosdk {
// Both nametags and plugins follow the camera after the client update. Only reread the
// same camera object while its type is one we know.
inline GameView live_game_view(std::uintptr_t base, const GameView& cached) noexcept {
    return refreshed_game_view(cached, [base](std::uintptr_t camera, auto& world, float& fov) {
        std::uintptr_t vtable{};
        return base && camera && !(camera & 7) && memory::peek(camera, vtable) &&
               (vtable == base + addr::engine::camera_vtable || vtable == base + addr::client_source_spawn::free_camera_vtable) &&
               memory::peek(camera + addr::camera_cut::camera_world_offset, world) &&
               memory::peek(camera + addr::client_source_spawn::camera_fov_offset, fov);
    });
}
} // namespace dingosdk
