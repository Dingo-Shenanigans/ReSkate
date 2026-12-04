#include "Launcher/thumbnail_atlases.h"

#include <backends/imgui_impl_dx12.h>

#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using dingosdk::launcher_gui::detail::ComPtr;
using dingosdk::launcher_gui::detail::Renderer;
using dingosdk::launcher_gui::detail::upload_thumbnail_atlases;
using dingosdk::launcher_gui::detail::wait_for_gpu_fence;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void begin_frame(ImTextureID texture) {
    ImGui_ImplDX12_NewFrame();
    auto& io = ImGui::GetIO();
    io.DeltaTime = 1.0f / 60.0f;
    io.DisplaySize = ImVec2(400, 280);
    ImGui::NewFrame();
    ImGui::GetBackgroundDrawList()->AddImage(texture, ImVec2(0, 0), ImVec2(400, 280));
}

void texture_survives_frame(Renderer& renderer) {
    const std::vector<unsigned char> pixels(64 * 64 * 4, 255);
    const auto original = renderer.upload_texture(pixels, 64, 64);
    expect(original != 0, "initial upload");
    begin_frame(original);
    const auto replacement = renderer.upload_texture(pixels, 64, 64);
    expect(replacement != 0 && replacement != original, "replacement has its own descriptor");
    renderer.release_texture(original);
    const auto other = renderer.upload_texture(pixels, 64, 64);
    expect(other != 0 && other != original, "a photo referenced in current ImGui draw data must still own its descriptor");
    ImGui::Render();
    expect(renderer.render(), "submit the frame containing the retired photo");
    expect(renderer.resize(400, 280), "drain the submitted frame before reuse");

    const auto reused = renderer.upload_texture(pixels, 64, 64);
    expect(reused == original, "completed retirement makes the original slot reusable");
    renderer.release_texture(replacement);
    renderer.release_texture(other);
    begin_frame(reused);
    ImGui::Render();
    expect(renderer.render(), "draw the newly uploaded texture");

    // A sequence of swaps should recycle descriptors, even though upload never waits on a frame allocator.
    auto current = reused;
    for (int i = 0; i < 8; ++i) {
        begin_frame(current);
        const auto next = renderer.upload_texture(pixels, 64, 64);
        expect(next != 0 && next != current, "repeated upload uses a separate slot");
        renderer.release_texture(current);
        ImGui::Render();
        expect(renderer.render(), "submit another swap");
        current = next;
    }
    renderer.release_texture(current);
    begin_frame(current);
    ImGui::Render();
    expect(renderer.render(), "submit the last swap before testing a full texture heap");
    expect(renderer.resize(400, 280), "drain the last swap");
}

void full_texture_heap_can_retry(Renderer& renderer) {
    const std::vector<unsigned char> icon(4, 255);
    std::vector<ImTextureID> loaded;
    for (;;) {
        const auto slot = renderer.try_upload_texture(icon, 1, 1);
        if (!slot) break;
        expect(*slot != 0, "valid icons must upload until the heap is full");
        loaded.push_back(*slot);
        expect(loaded.size() <= 160, "texture heap cannot exceed its descriptor count");
    }
    expect(loaded.size() == 160, "fill all the texture slots before retrying");
    const auto evicted = loaded.back();
    begin_frame(evicted);
    renderer.release_texture(evicted);
    expect(!renderer.try_upload_texture(icon, 1, 1), "retirement in the current frame is a retryable full heap");
    ImGui::Render();
    expect(renderer.render(), "submit the last frame that used the evicted icon");
    expect(renderer.resize(400, 280), "drain the frame before retrying the icon");
    std::deque<std::vector<unsigned char>> pending{icon, icon};
    std::vector<ImTextureID> atlases;
    upload_thumbnail_atlases(renderer, 1, pending, atlases);
    expect(atlases.size() == 1 && atlases[0] == evicted && pending.size() == 1,
        "upload one thumbnail atlas and keep the next atlas pending when icons fill the remaining slots");
    const auto next_slot = loaded[loaded.size() - 2];
    begin_frame(next_slot);
    renderer.release_texture(next_slot);
    upload_thumbnail_atlases(renderer, 1, pending, atlases);
    expect(atlases.size() == 1 && pending.size() == 1, "the pending atlas keeps its index while retirement is in flight");
    ImGui::Render();
    expect(renderer.render(), "submit the frame that used the second evicted icon");
    expect(renderer.resize(400, 280), "drain the frame before retrying the atlas");
    upload_thumbnail_atlases(renderer, 1, pending, atlases);
    expect(atlases.size() == 2 && atlases[1] == next_slot && pending.empty(),
        "retrying the thumbnail uploads keeps both atlases in order");
    const auto invalid = renderer.try_upload_texture({}, 1, 1);
    expect(invalid && !*invalid, "invalid pixel data is a failed upload even when all slots are busy");
}

void slow_fence_can_finish() {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12Fence> fence;
    expect(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
           SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
           SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) &&
           SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))),
           "create an independent software GPU fence");
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    expect(event != nullptr, "create software fence event");
    std::jthread signal([&] {
        Sleep(100);
        fence->Signal(1);
    });
    const auto waited = wait_for_gpu_fence(*device.Get(), *fence.Get(), event, 1, 10);
    CloseHandle(event);
    expect(SUCCEEDED(waited) && fence->GetCompletedValue() == 1, "a healthy fence can complete after the timeout check");
}
}

int main() {
    const auto instance = GetModuleHandleW(nullptr);
    constexpr auto window_class = L"ReSkateLauncherTextureTest";
    WNDCLASSW registration{};
    registration.lpfnWndProc = DefWindowProcW;
    registration.hInstance = instance;
    registration.lpszClassName = window_class;
    if (!RegisterClassW(&registration)) return 77;
    const auto window = CreateWindowExW(0, window_class, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 400, 280, nullptr, nullptr, instance, nullptr);
    if (!window) return 77;

    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().LogFilename = nullptr;
    Renderer renderer;
    int result{};
    if (!renderer.init(window, true)) {
        std::cout << "Software Direct3D 12 renderer unavailable\n";
        result = 77;
    } else {
        try {
            texture_survives_frame(renderer);
            full_texture_heap_can_retry(renderer);
            slow_fence_can_finish();
            std::cout << "Launcher software-rendered texture, slot retry, and slow fence checks passed\n";
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            result = 1;
        }
    }
    if (ImGui::GetIO().BackendRendererUserData) renderer.shutdown();
    ImGui::DestroyContext();
    DestroyWindow(window);
    UnregisterClassW(window_class, instance);
    return result;
}
