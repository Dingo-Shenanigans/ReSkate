#pragma once
#include <cstdint>
#include <d3d12.h>
#include <string_view>
#include <wrl/client.h>

// The game's own picture of the sun's shadows, for the plugins' world shaders (reskate.world.shader's `sun_shadow`; t12 in
// Extension/UI/Overlay/world_shader.h): how much of the sun each pixel of the scene sees, with everything the game has in
// it: skaters, boards, the level, clouds. A shader that draws ground of its own can so have the game's shadows on it.
//
// How (Engine/Game/Build/20260929/sun_shadow.h says what was found in the game): the passes that make the picture are
// hooked to learn which textures they write; nothing of theirs is changed. A texture so learnt is copied on the game's own
// command list where it goes from being written to being read, as a world view's picture is (world_views.h), while a
// shader has asked for the picture within the last second. The passes hand the picture on from one to the next, so the
// copy made last is the finished one.
namespace dingosdk::sun_shadow {
// Client thread. Whether the owner's shader reads the picture. It is copied only while one does.
void want(std::string_view owner, bool on) noexcept;
// Client thread, ReSkate's own tick: the passes hooked, once a shader first asks (there and not in its call, so putting
// the hooks in is not counted in a plugin's handler's time).
void tick(std::uintptr_t image_base) noexcept;

// For the world shader, each frame it draws: our copy (a pixel shader resource between the game's command lists; a
// reference of the world shader's own), the format to read it as, and a number that changes with the texture.
struct Picture {
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    DXGI_FORMAT format{};
    std::uint64_t generation{};
};
// The format an empty view is made with.
inline constexpr DXGI_FORMAT none_format = DXGI_FORMAT_R8_UNORM;
// The picture of the scene as drawn, of that size. The game makes one for each view it lights, some small and only now
// and then: only those of the size last asked for here are copied. False without one newer than half a second: not asked
// for, the first call with this size, or the game draws no sun shadows now (the sun down, or off).
bool picture(Picture& out, std::uint32_t width, std::uint32_t height) noexcept;
// Whether the game made the picture at that size within the last half second, as far as it is copied.
bool made(std::uint32_t width, std::uint32_t height) noexcept;
// Whether the picture is being looked for: the barrier hook asks before anything else.
bool on() noexcept;
// Each present: a copy replaced is let go of only some presents later (the GPU is past every list that can use it by then).
void presented() noexcept;
// The overlay's graphics torn down: the copy let go of, as when replaced.
void release() noexcept;
// From the depth tap's ResourceBarrier hook, for each barrier the game records, before the game's own is recorded.
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
void on_barrier(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_BARRIER& barrier, BarrierFn original) noexcept;
}
