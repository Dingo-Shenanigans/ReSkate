#include "Launcher/gui_renderer.h"

#include <backends/imgui_impl_dx12.h>

#include <iostream>
#include <stdexcept>

namespace {
using dingosdk::launcher_gui::detail::Renderer;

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
            std::cout << "Launcher software-rendered texture swap passed\n";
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
