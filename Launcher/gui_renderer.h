#pragma once

#include "texture_retirement.h"

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <imgui.h>

#include <array>
#include <filesystem>
#include <optional>
#include <vector>

// The launcher window's Direct3D 12 renderer and its image decoding.
namespace dingosdk::launcher_gui::detail {

using Microsoft::WRL::ComPtr;

constexpr UINT frame_count = 2;

class Renderer {
public:
    bool init(HWND window, bool software_only = false);
    bool render();
    // The swap chain's buffers at the window's new client size, once the GPU is done with the old ones.
    bool resize(UINT width, UINT height);
    // Queues the RGBA upload on the drawing queue. A draw using the returned ID runs after the upload.
    // Slot 0 is the font. Returns an empty ID if there is no free slot.
    ImTextureID upload_texture(const std::vector<unsigned char>& pixels, UINT width, UINT height);
    // An empty optional means the slots are busy. An empty ID means the upload failed.
    std::optional<ImTextureID> try_upload_texture(const std::vector<unsigned char>& pixels, UINT width, UINT height);
    // Retires a texture after the frame being assembled and all earlier GPU work.
    void release_texture(ImTextureID id);
    void shutdown();

private:
    struct Frame { ComPtr<ID3D12CommandAllocator> allocator; UINT64 fence_value{}; };
    struct Target { ComPtr<ID3D12Resource> resource; D3D12_CPU_DESCRIPTOR_HANDLE handle{}; };
    ComPtr<ID3D12Device> device_;
    // The background photo, tile icons and Thunderstore package icons.
    static constexpr UINT max_textures = 160;
    struct Texture {
        ComPtr<ID3D12Resource> resource;
        TextureRetirement retirement;
    };
    struct UploadCommands {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
    };
    struct TextureUpload {
        ComPtr<ID3D12Resource> pixels, texture;
        UploadCommands commands;
        UINT64 fence{};
    };
    std::array<Texture, max_textures> textures_{}; // index + 1 = SRV slot
    std::vector<TextureUpload> uploads_;
    std::array<UploadCommands, 8> free_uploads_;
    std::size_t free_upload_count_{};
    ComPtr<ID3D12DescriptorHeap> rtv_heap_, srv_heap_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<IDXGISwapChain3> swap_;
    std::array<Frame, frame_count> frames_;
    std::array<Target, frame_count> targets_;
    HANDLE fence_event_{};
    HANDLE waitable_{};
    UINT64 fence_value_{};
    UINT64 frame_index_{};

    bool failed_{};
    bool init_with_device(IDXGIFactory4& factory, HWND window, ComPtr<ID3D12Device> device, bool software);
    void reset_device_objects();
    UINT64 signal();
    bool wait(UINT64 value);
    bool fail(HRESULT failure, const char* operation);
    void reap_textures();
};

// A timeout is used to check for device removal and log slow work while waiting for completion.
HRESULT wait_for_gpu_fence(ID3D12Device& device, ID3D12Fence& fence, HANDLE event, UINT64 value, DWORD poll_ms = 4000);

// Decodes a JPEG/PNG with WIC, scaled down to cover `cover` pixels at most.
bool decode_image(const std::vector<unsigned char>& bytes, ImVec2 cover, std::vector<unsigned char>& pixels,
                  UINT& width, UINT& height, UINT max_dimension = 0);
// Keeps custom image loads bounded even before decoding.
std::vector<unsigned char> background_file_bytes(const std::filesystem::path& path);
// An embedded RCDATA resource; empty when it is missing.
std::vector<unsigned char> resource_bytes(const wchar_t* name);

} // namespace dingosdk::launcher_gui::detail
