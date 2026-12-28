#pragma once
#include <d3d12.h>
#include <utility>
#include <wrl/client.h>

// A copy of a picture of the game's taken on the game's own command list, where its ResourceBarrier says the game is done
// writing it and goes on to read it (world_views.cpp, sun_shadow.cpp).
namespace dingosdk::picture_copy {
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);

inline constexpr D3D12_RESOURCE_STATES writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
inline constexpr D3D12_RESOURCE_STATES reads = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                               D3D12_RESOURCE_STATE_COPY_SOURCE;

// Our copy still of the device of the game's resource, and that device not lost (the game makes its device anew at times,
// and everything with it).
inline bool same_device(ID3D12Resource* copy, ID3D12Resource* theirs) noexcept {
    Microsoft::WRL::ComPtr<ID3D12Device> ours, its;
    return SUCCEEDED(copy->GetDevice(IID_PPV_ARGS(&ours))) && ours && SUCCEEDED(ours->GetDeviceRemovedReason()) &&
           SUCCEEDED(theirs->GetDevice(IID_PPV_ARGS(&its))) && ours.Get() == its.Get();
}
// A copy of a texture of the game's, on the game's own list before its barrier: the game's is still in the state the
// barrier says it was in, and put back in it; ours is a pixel shader resource before and after.
inline void record(ID3D12GraphicsCommandList* list, BarrierFn original, ID3D12Resource* from, UINT subresource, D3D12_RESOURCE_STATES state,
                   ID3D12Resource* to) noexcept {
    D3D12_RESOURCE_BARRIER moves[2]{};
    moves[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    moves[0].Transition.pResource = to;
    moves[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    moves[0].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    moves[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    moves[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    moves[1].Transition.pResource = from;
    moves[1].Transition.Subresource = subresource;
    moves[1].Transition.StateBefore = state;
    moves[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    original(list, 2, moves);
    D3D12_TEXTURE_COPY_LOCATION target{}, source{};
    target.pResource = to;
    target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    source.pResource = from;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    for (auto& move : moves) std::swap(move.Transition.StateBefore, move.Transition.StateAfter);
    original(list, 2, moves);
}
}
