#pragma once
#include "screen_shader_file.h"
#include <array>
#include <cstdint>
#include <d3d12.h>
#include <dxgi.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A plugin's own pixel shader over the game's finished frame (reskate.screen.shader; screen_shader_file.h says what
// it may be and what it is given). Drawn as the screen look is (screen_look.h): the frame copied, then drawn back
// through the shader, ahead of the overlay's own drawing. More than one plugin's can be on at once (up to most_layers),
// each a layer: drawn one after another, lowest `layer` first (the one turned on first, of the same layer), each one
// reading the frame as the one before it left it.
//
// It runs on the GPU in the game's frame, so it is watched there: each layer is timed on the GPU each frame it is drawn,
// and one that takes more than shader_budget_ms a frame on average (or shader_long_frames frames over
// shader_frame_most_ms in one stretch: one alone can be the game's window left and come back to) is turned off for the
// rest of the run, as is one that does not compile or that the driver refuses; the others go on. All the layers together
// have a budget too (screen_together_ms): when they take more than that a frame on average, the one that took the most is
// turned off. Each plugin's layer is timed, and turned off for its time, as its own, even when two plugins ship the same
// file (they share the compiled program, not its time). A layer turned off (refused) gives back its place among the
// most_layers. The plugin is told why (set's answer). Nothing it draws is ever read back for the plugin: its only output is the picture.
namespace dingosdk::screen_shader {
inline constexpr double shader_budget_ms = 3.0;     // on average, over shader_budget_frames frames
inline constexpr double screen_together_ms = 6.0;   // all the layers together, likewise
inline constexpr unsigned shader_budget_frames = 30;
inline constexpr double shader_frame_most_ms = 50.0; // a long frame: left out of the average, and counted
inline constexpr unsigned shader_long_frames = 3;    // long frames in one stretch of shader_budget_frames that turn it off
inline constexpr std::size_t most_layers = 4;        // plugins' screen shaders on at once (their places: lowest_layer..highest_layer)

// Client thread. The shader for the next 300 ms (set it every tick): `name` the plugin's file, `bytes` its content,
// checked by check_file as `kind`, `layer` its place among the plugins' screen shaders on. Empty, or why it is not drawn
// (it did not compile, the driver refused it, it took too long on the GPU, most_layers others are on): the same file
// stays refused for the rest of the run.
std::string set(std::string_view owner, std::string_view name, std::shared_ptr<const std::string> bytes, Kind kind,
                const std::array<float, value_count> &values, int layer = 0) noexcept;
// Ends the owner's shader (or everyone's, with no owner).
void clear(std::string_view owner = {}) noexcept;
// The screen shaders on, in the order they are drawn.
struct Layer {
    std::string owner, name;
    int layer{};
    std::optional<double> cost_ms; // its average time a frame on the GPU, once known
    enum class State : std::uint8_t { compiling, ready, refused, no_room } state{}; // no_room: on, waiting for a place (most_layers)
    bool off{}; // turned off by the player: on for its plugin, not drawn
    std::string why; // refused: why
};
std::vector<Layer> layers() noexcept;
// The player's say (shader_choices.h): plugins in the order they put them (first under the others; empty: the mods'
// own `layer`s), and those whose shader they turned off (still on for its plugin, not drawn nor timed, and taking no
// place among the most_layers: turned back on, it takes a place still free, else waits for one, Layer::State::no_room).
void set_choices(std::vector<std::string> order, std::vector<std::string> off) noexcept;
// The player turned off stopping shaders for their GPU time (shader_choices::set_stop_heavy): those stopped for it come
// back into a place still free, else wait for one (those that did not compile or that the driver refused stay
// refused).
void allow_heavy() noexcept;

// Render thread only (the overlay's present hook).
// A shader wants this frame drawn. Cheap: once a frame.
bool pending() noexcept;
struct Target {
    ID3D12Device *device{};
    ID3D12GraphicsCommandList *commands{};
    ID3D12Resource *buffer{};     // the back buffer, in the PRESENT state; left in it
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    ID3D12DescriptorHeap *srvs{}; // the overlay's shader-visible heap (already set on the list)
    unsigned slot{};              // the heap slot of the frame's copy
    DXGI_FORMAT format{};
    int transfer{};               // the overlay's output transfer: 0 SDR, 1 scRGB, 2 HDR10
    float white_nits{80};         // the overlay's white, in nits (80 for SDR)
    std::uint64_t timestamp_frequency{}; // the queue's ticks a second (0: the shader is not timed, and so not drawn)
    std::uint64_t fence{};        // what this frame's commands signal on the overlay's fence
    std::uint64_t (*gpu_done)(){}; // the overlay's fence's completed value
    bool (*wait_idle)(){};        // waits until the GPU has finished every frame submitted so far
};
// Records the shader on the frame's command list, ahead of ImGui's draws. False when nothing was drawn.
bool record(const Target &target) noexcept;
// The overlay is tearing its graphics down (a resize, a lost device, stop).
void release() noexcept;
} // namespace dingosdk::screen_shader
