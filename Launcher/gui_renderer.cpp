#include "gui_renderer.h"

#include "Engine/Core/Log/logging.h"

#include <dxgi1_6.h>

#include <backends/imgui_impl_dx12.h>
#include <wincodec.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>

namespace dingosdk::launcher_gui::detail {

void Renderer::reset_device_objects() {
    if (ImGui::GetCurrentContext() && ImGui::GetIO().BackendRendererUserData)
        ImGui_ImplDX12_Shutdown();
    if (waitable_) {
        CloseHandle(waitable_);
        waitable_ = nullptr;
    }
    if (fence_event_) {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
    for (auto& target : targets_) target = {};
    for (auto& frame : frames_) frame = {};
    for (auto& texture : textures_) texture = {};
    uploads_.clear();
    for (auto& upload : free_uploads_) upload = {};
    free_upload_count_ = 0;
    swap_.Reset();
    fence_.Reset();
    list_.Reset();
    queue_.Reset();
    srv_heap_.Reset();
    rtv_heap_.Reset();
    device_.Reset();
    fence_value_ = 0;
    frame_index_ = 0;
    failed_ = false;
}

bool Renderer::init_with_device(IDXGIFactory4& factory, HWND window, ComPtr<ID3D12Device> device, bool software) {
    reset_device_objects();
    device_ = std::move(device);

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, frame_count, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 1};
    D3D12_DESCRIPTOR_HEAP_DESC srv_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1 + max_textures,
        D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    D3D12_COMMAND_QUEUE_DESC queue_desc{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 1};
    if (FAILED(device_->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap_))) ||
        FAILED(device_->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srv_heap_))) ||
        FAILED(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)))) {
        reset_device_objects();
        return false;
    }
    for (auto& frame : frames_)
        if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)))) {
            reset_device_objects();
            return false;
        }
    if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames_[0].allocator.Get(), nullptr,
            IID_PPV_ARGS(&list_))) || FAILED(list_->Close()) ||
        FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
        reset_device_objects();
        return false;
    }
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event_) {
        reset_device_objects();
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 swap_desc{};
    swap_desc.BufferCount = frame_count;
    swap_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swap_desc.SampleDesc.Count = 1;
    swap_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    swap_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> swap;
    if (FAILED(factory.CreateSwapChainForHwnd(queue_.Get(), window, &swap_desc, nullptr, nullptr, &swap)) ||
        FAILED(swap.As(&swap_))) {
        reset_device_objects();
        return false;
    }
    factory.MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    swap_->SetMaximumFrameLatency(frame_count);
    waitable_ = swap_->GetFrameLatencyWaitableObject();

    const auto rtv_size = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    for (UINT index = 0; index < frame_count; ++index) {
        targets_[index].handle = rtv;
        if (FAILED(swap_->GetBuffer(index, IID_PPV_ARGS(&targets_[index].resource)))) {
            reset_device_objects();
            return false;
        }
        device_->CreateRenderTargetView(targets_[index].resource.Get(), nullptr, rtv);
        rtv.ptr += rtv_size;
    }

    ImGui_ImplDX12_InitInfo info;
    info.Device = device_.Get();
    info.CommandQueue = queue_.Get();
    info.NumFramesInFlight = frame_count;
    info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.SrvDescriptorHeap = srv_heap_.Get();
    info.LegacySingleSrvCpuDescriptor = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    info.LegacySingleSrvGpuDescriptor = srv_heap_->GetGPUDescriptorHandleForHeapStart();
    if (!ImGui_ImplDX12_Init(&info)) {
        reset_device_objects();
        return false;
    }
    // Verify pipeline and font texture creation on this adapter before accepting it, so an old
    // onboard GPU whose driver cannot build the pipeline falls through to the next card.
    if (!ImGui_ImplDX12_CreateDeviceObjects()) {
        reset_device_objects();
        return false;
    }
    {
        DXGI_ADAPTER_DESC1 description{};
        ComPtr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(factory.EnumAdapterByLuid(device_->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) &&
            SUCCEEDED(adapter->GetDesc1(&description)))
            logging::write(logging::Level::info, logging::Channel::launcher,
                std::wstring(L"Launcher renderer: ") + description.Description +
                (software ? L" (software fallback)" : L"") + L", " +
                std::to_wstring(description.DedicatedVideoMemory / (1024 * 1024)) + L" MB dedicated");
        else
            logging::write(logging::Level::warning, logging::Channel::launcher,
                software ? "Launcher renderer: software fallback, adapter unidentified."
                         : "Launcher renderer: adapter unidentified.");
    }
    if (!ImGui_ImplDX12_HasOutputTransfer())
        logging::write(logging::Level::info, logging::Channel::launcher,
            "Launcher renderer: drawing with ImGui's stock shader; this system could not build the HDR-aware one.");
    return true;
}

bool Renderer::init(HWND window, bool software_only) {
    UINT factory_flags = 0;
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&factory)))) {
        logging::write(logging::Level::error, logging::Channel::launcher, "Launcher renderer: no DXGI factory.");
        return false;
    }
    std::vector<LUID> tried;
    const auto seen = [&](LUID luid) {
        return std::ranges::any_of(tried, [luid](LUID other) {
            return other.LowPart == luid.LowPart && other.HighPart == luid.HighPart;
        });
    };
    // Prefer a low-power GPU first so dual-GPU laptops do not wake their discrete card just for
    // the launcher. Every candidate is validated all the way through pipeline creation, so an
    // older onboard driver that cannot draw falls through cleanly to the high-performance card.
    if (ComPtr<IDXGIFactory6> ranked; !software_only && SUCCEEDED(factory.As(&ranked))) {
        for (const auto preference : {DXGI_GPU_PREFERENCE_MINIMUM_POWER, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE}) {
            for (UINT index = 0;; ++index) {
                ComPtr<IDXGIAdapter1> candidate;
                if (FAILED(ranked->EnumAdapterByGpuPreference(index, preference, IID_PPV_ARGS(&candidate)))) break;
                DXGI_ADAPTER_DESC1 description{};
                if (FAILED(candidate->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                    continue;
                if (seen(description.AdapterLuid)) continue;
                tried.push_back(description.AdapterLuid);
                ComPtr<ID3D12Device> device;
                if (SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) &&
                    init_with_device(*factory.Get(), window, std::move(device), false))
                    return true;
            }
        }
    }
    if (!software_only) {
        ComPtr<ID3D12Device> device;
        if (SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            const LUID luid = device->GetAdapterLuid();
            if (!seen(luid) && init_with_device(*factory.Get(), window, std::move(device), false))
                return true;
        }
    }
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> software_device;
    if (SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
        SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&software_device))) &&
        init_with_device(*factory.Get(), window, std::move(software_device), true))
        return true;

    logging::write(logging::Level::error, logging::Channel::launcher,
        "Launcher renderer: no Direct3D 12 device could build the launcher pipeline, not even the software one.");
    return false;
}

bool Renderer::render() {
    if (failed_) return false;
    auto& frame = frames_[frame_index_ % frame_count];
    if (!wait(frame.fence_value)) return false;
    reap_textures();
    if (waitable_ && WaitForSingleObject(waitable_, 1000) == WAIT_FAILED)
        return fail(HRESULT_FROM_WIN32(GetLastError()), "waiting for a swap-chain frame");
    const auto back = swap_->GetCurrentBackBufferIndex();
    if (const auto hr = frame.allocator->Reset(); FAILED(hr)) return fail(hr, "resetting a frame allocator");
    if (const auto hr = list_->Reset(frame.allocator.Get(), nullptr); FAILED(hr)) return fail(hr, "resetting the frame list");
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = targets_[back].resource.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    list_->ResourceBarrier(1, &barrier);
    constexpr float clear[4]{0.035f, 0.043f, 0.059f, 1.0f};
    list_->ClearRenderTargetView(targets_[back].handle, clear, 0, nullptr);
    list_->OMSetRenderTargets(1, &targets_[back].handle, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[]{srv_heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list_.Get());
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list_->ResourceBarrier(1, &barrier);
    if (const auto hr = list_->Close(); FAILED(hr)) return fail(hr, "closing the frame list");
    ID3D12CommandList* lists[]{list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    if (const auto hr = swap_->Present(1, 0); FAILED(hr)) return fail(hr, "presenting the launcher");
    frame.fence_value = signal();
    if (!frame.fence_value) return false;
    for (auto& texture : textures_) texture.retirement.submitted(frame.fence_value);
    ++frame_index_;
    return true;
}

bool Renderer::resize(UINT width, UINT height) {
    if (!swap_ || !width || !height) return true;
    const auto fence = signal();
    if (!fence || !wait(fence)) return false;
    for (auto& target : targets_) target.resource.Reset();
    if (const auto hr = swap_->ResizeBuffers(frame_count, width, height, DXGI_FORMAT_UNKNOWN,
            DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT); FAILED(hr)) {
        if (FAILED(device_->GetDeviceRemovedReason())) return fail(hr, "resizing the launcher");
        logging::write(logging::Level::warning, logging::Channel::launcher, "Launcher renderer: the window's buffers could not be resized.");
    }
    for (UINT index = 0; index < frame_count; ++index) {
        const auto hr = swap_->GetBuffer(index, IID_PPV_ARGS(&targets_[index].resource));
        if (FAILED(hr)) return fail(hr, "getting a resized buffer");
        device_->CreateRenderTargetView(targets_[index].resource.Get(), nullptr, targets_[index].handle);
    }
    return true;
}

ImTextureID Renderer::upload_texture(const std::vector<unsigned char>& pixels, UINT width, UINT height) {
    return try_upload_texture(pixels, width, height).value_or(ImTextureID{});
}

std::optional<ImTextureID> Renderer::try_upload_texture(const std::vector<unsigned char>& pixels, UINT width, UINT height) {
    if (failed_ || !width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || pixels.size() != static_cast<std::size_t>(width) * height * 4)
        return ImTextureID{};
    reap_textures();
    const auto free_slot = std::ranges::find_if(textures_, [](const Texture& slot) { return !slot.resource; });
    if (free_slot == textures_.end()) return std::nullopt;
    ComPtr<ID3D12Resource> texture;
    D3D12_HEAP_PROPERTIES default_heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = width;
    texture_desc.Height = height;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    if (FAILED(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)))) return ImTextureID{};
    const UINT pitch = (width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
    D3D12_HEAP_PROPERTIES upload_heap{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = static_cast<UINT64>(pitch) * height;
    buffer_desc.Height = buffer_desc.DepthOrArraySize = buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> upload;
    if (FAILED(device_->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) return ImTextureID{};
    void* mapped{};
    D3D12_RANGE none{0, 0};
    if (FAILED(upload->Map(0, &none, &mapped))) return ImTextureID{};
    for (UINT row = 0; row < height; ++row)
        std::memcpy(static_cast<unsigned char*>(mapped) + static_cast<std::size_t>(row) * pitch,
            pixels.data() + static_cast<std::size_t>(row) * width * 4, static_cast<std::size_t>(width) * 4);
    upload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION source{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    source.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, pitch};
    D3D12_TEXTURE_COPY_LOCATION target{texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    TextureUpload pending;
    auto& commands = pending.commands;
    if (free_upload_count_) {
        commands = std::move(free_uploads_[--free_upload_count_]);
        if (FAILED(commands.allocator->Reset()) || FAILED(commands.list->Reset(commands.allocator.Get(), nullptr)))
            return ImTextureID{};
    } else if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&commands.allocator))) ||
        FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, commands.allocator.Get(), nullptr,
            IID_PPV_ARGS(&commands.list)))) return ImTextureID{};
    commands.list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = texture.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    commands.list->ResourceBarrier(1, &barrier);
    if (FAILED(commands.list->Close())) return ImTextureID{};
    pending.pixels = std::move(upload);
    pending.texture = texture;
    uploads_.push_back(std::move(pending));
    // Retain both resources and the dedicated allocator through the copy. Draws on this queue follow it.
    auto& submitted = uploads_.back();
    ID3D12CommandList* lists[]{submitted.commands.list.Get()};
    queue_->ExecuteCommandLists(1, lists);
    submitted.fence = signal();
    if (!submitted.fence) return ImTextureID{};

    const auto increment = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = srv_heap_->GetGPUDescriptorHandleForHeapStart();
    const auto slot = static_cast<UINT>(free_slot - textures_.begin()) + 1;
    cpu.ptr += static_cast<SIZE_T>(increment) * slot;
    gpu.ptr += static_cast<UINT64>(increment) * slot;
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(texture.Get(), &view, cpu);
    free_slot->resource = std::move(texture);
    return static_cast<ImTextureID>(gpu.ptr);
}

void Renderer::release_texture(ImTextureID id) {
    if (!id) return;
    const auto increment = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const auto start = srv_heap_->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto offset = static_cast<UINT64>(id) - start;
    if (static_cast<UINT64>(id) <= start || offset % increment) return;
    const auto index = static_cast<std::size_t>(offset / increment) - 1;
    if (index < textures_.size() && textures_[index].resource) textures_[index].retirement.release();
}

void Renderer::reap_textures() {
    const auto done = fence_->GetCompletedValue();
    if (done == std::numeric_limits<UINT64>::max()) return;
    const auto finished = [done](const TextureUpload& upload) { return upload.fence && upload.fence <= done; };
    for (auto& upload : uploads_) {
        if (free_upload_count_ == free_uploads_.size()) break;
        if (finished(upload)) free_uploads_[free_upload_count_++] = std::move(upload.commands);
    }
    std::erase_if(uploads_, finished);
    for (auto& texture : textures_)
        if (texture.retirement.complete(done)) texture = {};
}

void Renderer::shutdown() {
    if (queue_ && fence_ && SUCCEEDED(device_->GetDeviceRemovedReason()))
        if (const auto fence = signal()) wait(fence);
    ImGui_ImplDX12_Shutdown();
    if (waitable_) CloseHandle(waitable_);
    if (fence_event_) CloseHandle(fence_event_);
}

UINT64 Renderer::signal() {
    const auto hr = queue_->Signal(fence_.Get(), fence_value_ + 1);
    if (FAILED(hr)) {
        fail(hr, "signaling the GPU fence");
        return 0;
    }
    return ++fence_value_;
}

HRESULT wait_for_gpu_fence(ID3D12Device& device, ID3D12Fence& fence, HANDLE event, UINT64 value, DWORD poll_ms) {
    auto completed = fence.GetCompletedValue();
    constexpr auto removed = std::numeric_limits<UINT64>::max();
    if (completed == removed) return DXGI_ERROR_DEVICE_REMOVED;
    if (completed >= value) return S_OK;
    if (const auto hr = fence.SetEventOnCompletion(value, event); FAILED(hr)) return hr;

    bool warned = false;
    while (completed < value) {
        const auto status = WaitForSingleObject(event, poll_ms);
        if (status == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
        if (status != WAIT_OBJECT_0 && status != WAIT_TIMEOUT) return E_UNEXPECTED;
        completed = fence.GetCompletedValue();
        if (completed == removed) return DXGI_ERROR_DEVICE_REMOVED;
        if (status == WAIT_TIMEOUT && completed < value) {
            const auto hr = device.GetDeviceRemovedReason();
            if (FAILED(hr)) return hr;
            if (!warned) {
                logging::write(logging::Level::warning, logging::Channel::launcher,
                    "Launcher renderer: still waiting for a slow GPU fence.");
                warned = true;
            }
        }
    }
    return S_OK;
}

bool Renderer::wait(UINT64 value) {
    const auto hr = wait_for_gpu_fence(*device_.Get(), *fence_.Get(), fence_event_, value);
    return SUCCEEDED(hr) || fail(hr, "waiting for the GPU fence");
}

bool Renderer::fail(HRESULT failure, const char* operation) {
    if (!failed_) {
        const auto reason = device_->GetDeviceRemovedReason();
        logging::log(logging::Level::error, logging::Channel::launcher,
            "Launcher renderer stopped while {} (HRESULT 0x{:08X}, device status 0x{:08X}).", operation,
            static_cast<unsigned long>(failure), static_cast<unsigned long>(reason));
    }
    failed_ = true;
    return false;
}

bool decode_image(const std::vector<unsigned char>& bytes, ImVec2 cover, std::vector<unsigned char>& pixels,
                  UINT& width, UINT& height, UINT max_dimension) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) || !width || !height)
        return false;
    ComPtr<IWICBitmapSource> source = frame;
    float fit = std::max(cover.x / static_cast<float>(width), cover.y / static_cast<float>(height));
    if (max_dimension)
        fit = std::min(fit, static_cast<float>(max_dimension) / static_cast<float>(std::max(width, height)));
    if (fit < 1.0f) {
        ComPtr<IWICBitmapScaler> scaler;
        width = std::max(1u, static_cast<UINT>(static_cast<float>(width) * fit + 0.5f));
        height = std::max(1u, static_cast<UINT>(static_cast<float>(height) * fit + 0.5f));
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), width, height, WICBitmapInterpolationModeHighQualityCubic))) return false;
        source = scaler;
    }
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
            WICBitmapPaletteTypeCustom))) return false;
    pixels.resize(static_cast<std::size_t>(width) * height * 4);
    return SUCCEEDED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data()));
}

std::vector<unsigned char> resource_bytes(const wchar_t* name) {
    const auto instance = GetModuleHandleW(nullptr);
    if (const auto resource = FindResourceW(instance, name, MAKEINTRESOURCEW(10) /* RT_RCDATA */))
        if (const auto loaded = LoadResource(instance, resource))
            if (const auto* data = static_cast<const unsigned char*>(LockResource(loaded)))
                return {data, data + SizeofResource(instance, resource)};
    return {};
}

std::vector<unsigned char> background_file_bytes(const std::filesystem::path& path) {
    constexpr std::streamsize max_bytes = 64 * 1024 * 1024;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return {};
    const auto size = static_cast<std::streamsize>(input.tellg());
    if (size <= 0 || size > max_bytes) return {};
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

} // namespace dingosdk::launcher_gui::detail
