#pragma once
#include "screen_shader_file.h"
#include <array>
#include <cstdint>
#include <d3d12.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A plugin's own pixel shader drawn into the game's lit picture of the world (reskate.world.shader): before the
// game's post-processing and its UI, so menus, the HUD and the overlay are never under it, and the game's grading,
// bloom and anti-aliasing treat what it draws as part of the world. With the world's depth and the camera it was
// drawn with, a shader can find where each pixel is in the world and which way its surface faces: snow, sand or
// moss on the ground, fog, rain, marks pressed into the ground.
//
// How it finds that moment, from what D3D12 shows of the game's frame (no game addresses):
// - The world's depth: the main depth buffer as the depth tap finds it (depth_tap.cpp: a screen-shaped depth buffer
//   that goes from being written to being read), copied by a list of ours as soon as the game has finished it.
//   Nothing is recorded on the game's command lists.
// - The world's colour: the full-size, floating-point picture the game finishes writing last after the world's depth,
//   in most of 30 frames: the lit, not yet tone-mapped picture.
// - When the world is finished: the batch of command lists that takes the screen from PRESENT to a render target and
//   reads that picture (the game's composite with its UI). The shader is drawn by a command list of ours submitted
//   just before that batch, so nothing of the game's own command lists, their state or their order changes.
// All of it is seen through ResourceBarrier (the depth tap's hook) and ExecuteCommandLists, which is hooked (in a
// HookBatch) only when a plugin first asks for a world shader. Anything not as expected draws nothing that frame.
//
// The shader. It may be HLSL source (.hlsl, compiled by ReSkate with `prelude` in front of it, entry `main`:
// plugin_shader_compile.h says with what), or a compiled pixel shader container (.cso or .dxbc: DXBC; .dxil: DXIL, signed), as screen_shader_file.h
// checks. Its bindings, which ReSkate gives it and nothing else:
//   b0  the cbuffer in `prelude` (the camera the picture was drawn with, last frame's, the measured near distance,
//       an anchor, a clock, the plugin's 48 values, the picture's brightness eased, the game's view, the size the
//       scene is drawn at (below the picture's with an upscaler), the world views' cameras (t8 and t9's), and the size
//       of the sun's shadows' picture (t12));
//   t0  a copy of the world's picture before the shader (float, linear, not tone-mapped);
//   t1  the world's depth, copied (R32_FLOAT, reversed: 1 at the near plane, 0 far away, 0 the sky; a pixel's
//       distance along the view is near / depth);
//   t2  the plugin's data (shader_data): StructuredBuffer<float4>, reskate_clock.z of them;
//   t3  the ground heights round the camera (when asked for: reskate_clock.w is 1): heights_layout says how;
//   t4  the world's stencil, copied with the depth (R8_UINT, as the game left it; 0 where none was read): the game
//       marks every skater and every board with bit 5 (reskate_stencil_skater), so a shader can leave them out;
//   t5  the local skater's body coordinates (when asked for: `body`): where each pixel of them is on their body, in its
//       rest pose (xyz, metres, the skeleton's own space), and w which part of it, 1 + Engine/Game/Skater/skater_body.h's
//       Bone (2 the head, 4 and 8 the hands), 0 off the skater.
//   t6  with the body: the camera's ray through that pixel in the rest pose, for each metre along the view (xyz), and how
//       far along the view the grown skeleton is there (w). The skeleton is grown over the bones, so it is not on the
//       cloth: where the cloth itself is at rest is reskate_body.xyz + xyz * (reskate_view.x / depth - w), its depth read from
//       t1 (as near as the skinning of the nearest bones turns a few centimetres); The skater's skeleton (the x-ray's,
//       Extension/Skater/xray.h) posed by the skinning and seen by the camera the game drew that very picture with, grown
//       by body_reach over its surface to take in the clothes, and drawn front-most first: so a mark kept by it stays on
//       the body as the skater and the camera move, which a place found from the depth and the camera cannot;
//   t7  its memory (when asked for: `memory`): what it wrote through SV_Target1 the last time it was drawn (float4 a pixel,
//       16-bit floats, the picture's size; all 0 when new), each layer its own. Last frame's only while
//       reskate_last_right.w is 1 (it was drawn last frame); read it where the pixel was then (reskate_last_*) to keep
//       something from frame to frame, as a game's temporal anti-aliasing does. A shader that asks for it writes
//       SV_Target1 at every pixel: one it leaves out is not defined next frame;
//   t8, t9  the world views' pictures (reskate.world.view, views 1 and 2; Extension/Rendering/world_views.h): the world as
//       another camera sees it, lit and before the game's tone mapping as t0 is (the same measure of light), with
//       reskate_view_a_* and reskate_view_b_* saying which camera and how the screen lies in it; black without one;
//   t10, t11  the depth each of them was drawn with, when the view asks for it (`depth = true`): R32_FLOAT, the picture's
//       size, as t1 is (1 at the view's near plane, 0 far away); 0 without one, and reskate_view_*_fit.w says whether there is;
//   t12  the game's own picture of the sun's shadows (when asked for: `sun_shadow`; Extension/Rendering/sun_shadow.h): how much
//       of the sun each pixel of the scene sees (1 all of it, 0 in shadow), skaters, boards, level and clouds in it, the size
//       the scene is drawn at (reskate_scene): with an upscaler not t1's, so read at the same uv. It is of the surface the
//       game drew there. reskate_sun_shadow_size.w is 1 while there is one: none while the game draws no sun shadows;
//   s0  linear filtering, clamped; s1 the nearest pixel, clamped.
// Its input: SV_Position (pixels) and TEXCOORD0 (0..1 across, y down); its output one float4 at SV_Target0, which
// replaces the pixel of the world's picture (alpha is not blended), and with `memory` one at SV_Target1 too (t7 next frame).
//
// More than one plugin's can be on at once (up to most_layers), each a layer: drawn one after another in the same
// moment, lowest `layer` first (the one turned on first, of the same layer), each one's t0 the picture as the one before
// it left it. The depth, the stencil, the ground heights and the body's coordinates are the same for all of them, and
// made once.
//
// It runs on the GPU in the game's frame, so it is watched there: each frame each layer is timed, and one that takes more
// than world_budget_ms a frame on average for world_budget_windows consecutive windows (or world_long_frames frames over
// world_frame_most_ms in one window: one alone
// can be the game's window left and come back to) is turned off for the rest of the run, as is one that does not
// compile or that the driver refuses; the others go on. All the layers together have a budget too (world_together_ms):
// when they take more than that a frame on average, the one that took the most is turned off. Each plugin's layer is
// timed, and turned off for its time, as its own, even when two plugins ship the same file (they share the compiled
// program, not its time). A layer turned off
// (refused) gives back its place among the most_layers, its room for data and the ground heights it asked for. Nothing it
// draws is read back for the plugin.
namespace dingosdk::world_shader {
inline constexpr double world_budget_ms = 12.0;     // on average, over world_budget_frames frames
inline constexpr double world_together_ms = 16.0;   // all the layers together, likewise
inline constexpr unsigned world_budget_frames = 120;
inline constexpr unsigned world_budget_windows = 2;
inline constexpr double world_frame_most_ms = 100.0; // a long frame: left out of the average, and counted
inline constexpr unsigned world_long_frames = 3;     // long frames in one stretch of world_budget_frames that turn it off
// The plugin's data: 4096 float4s, unless it asks for more room (set's data_most), up to 16384.
inline constexpr std::size_t most_data_bytes = screen_shader::world_data_most_bytes;
inline constexpr std::size_t largest_data_bytes = screen_shader::world_data_largest_bytes;
// Plugins' world shaders on at once, and the room all their data shares (each one's data_most, in steps of 256 bytes).
inline constexpr std::size_t most_layers = 4;
inline constexpr std::size_t data_pool_bytes = 512u * 1024u;
// A layer's place: lower drawn first (under the others).
inline constexpr int lowest_layer = screen_shader::lowest_layer, highest_layer = screen_shader::highest_layer;
inline constexpr float body_reach = 0.08f; // metres the skeleton is grown by over its surface for t5 (bone to cloth)

// In front of a plugin's HLSL source. A compiled shader declares the same itself (the bindings are what count).
inline constexpr const char* prelude = R"hlsl(
cbuffer ReSkateWorld : register(b0) {
    float4 reskate_right_focal;  // the camera the picture was drawn with: its right (world), its focal length (pixels)
    float4 reskate_up_width;     // its up, the picture's width (pixels)
    float4 reskate_back_height;  // its back (it looks along -back), the picture's height
    float4 reskate_eye_near;     // where it is, the near distance the depth is over (0: not measured yet)
    float4 reskate_last_right;   // last frame's camera, the same way: w 1 when it was drawn last frame too
    float4 reskate_last_up;
    float4 reskate_last_back;
    float4 reskate_last_eye;
    float4 reskate_anchor;       // shader_anchor's point (the near distance is measured on it), w 1 while it is set
    float4 reskate_clock;        // seconds (from 0 again every 1000), seconds since the last frame, the plugin's
                                 // data's float4s (t2), 1 while the ground heights (t3) are measured
    float4 reskate_values[12];   // the plugin's (reskate.world.shader's values, four to a float4)
    float4 reskate_light;        // the picture's brightness (its luminance, averaged over 32 points), eased over about half
                                 // a second; this frame's own; 1 once measured; the open sky's (taken once, then eased over
                                 // about 30 s, kept while none is in view, taken afresh as the world's depth is made anew),
                                 // 0 until seen
    float4 reskate_view;         // with the body (t5): the game's own view the skater was drawn with, read from it: its near
                                 // plane's distance (the depth is near / distance along the view, exactly), its far plane's,
                                 // its vertical field of view (radians), 1 then; 0 without
    float4 reskate_scene;        // the size the game drew the scene at (pixels) and its width against the picture's: below 1
                                 // with an upscaler (DLSS, FSR), whose picture is that scene made bigger, 1 without; w 1
                                 // (all 0 from a ReSkate before it)
    float4 reskate_view_a_right_focal; // world view 1 (reskate.world.view, its picture in t8): the camera its picture was
                                       // drawn with, as the picture's own above: its right, its focal length (its pixels)
    float4 reskate_view_a_up_width;    // its up, its picture's width
    float4 reskate_view_a_back_height; // its back, its picture's height
    float4 reskate_view_a_eye_on;      // where it is; w 1 while there is a picture (all of it 0 without)
    float4 reskate_view_a_fit;         // a view through a move: the screen position uv is its picture's
                                       // 0.5 + (uv - 0.5) * xy (1 and 1 for a camera of the plugin's own); 0 and 0
                                       // while it is drawn of its opening alone (world_views.h's Ask::opening): a
                                       // pixel's place in it is found by the pixel's direction and its camera then.
                                       // z: the near distance its depth (t10) is over: what a pixel of it shows is z / depth
                                       // along the view from its camera; w 1 while there is a depth (both 0 without)
    float4 reskate_view_b_right_focal; // world view 2 (t9), the same way
    float4 reskate_view_b_up_width;
    float4 reskate_view_b_back_height;
    float4 reskate_view_b_eye_on;
    float4 reskate_view_b_fit;
    float4 reskate_sun_shadow_size;    // the size of the sun's shadows' picture (t12), z 0, w 1 while there is one (all of it
                                       // 0 without, or not asked for)
    float4 reskate_jitter;             // with the body (t5), as reskate_view: the scene's shift this frame, which the game
                                       // moves it by a little every frame to smooth it over frames (an upscaler's, its own):
                                       // what the picture shows at uv the scene drew at uv + xy, so its depth (t1) and the
                                       // skaters' marks there; z 0, w 1 then (all 0 without, and xy 0 while it is not moved)
};
Texture2D<float4> reskate_picture : register(t0);
Texture2D<float> reskate_depth : register(t1);
StructuredBuffer<float4> reskate_data : register(t2);
StructuredBuffer<float4> reskate_heights : register(t3);
Texture2D<uint> reskate_stencil : register(t4);
Texture2D<float4> reskate_body : register(t5);
Texture2D<float4> reskate_body_ray : register(t6);
Texture2D<float4> reskate_memory : register(t7);
Texture2D<float4> reskate_view_a : register(t8); // world view 1's picture, as the game finished it (black without one)
Texture2D<float4> reskate_view_b : register(t9); // world view 2's
#define RESKATE_VIEW_DEPTH 1 // (for a shader that is to work with a ReSkate from before these two, and their z and w above)
Texture2D<float> reskate_view_a_depth : register(t10); // world view 1's depth, when asked for (0 without one)
Texture2D<float> reskate_view_b_depth : register(t11); // world view 2's
#define RESKATE_SUN_SHADOW 1 // (for a shader that is to work with a ReSkate from before this one, and its size above)
Texture2D<float> reskate_sun_shadow : register(t12); // how much of the sun each pixel of the scene sees, when asked for
#define RESKATE_JITTER 1 // (for a shader that is to work with a ReSkate from before reskate_jitter above)
// reskate_body's w: 1 + the part of the body (Engine/Game/Skater/skater_body.h), 0 off the skater.
static const float reskate_body_head = 2, reskate_body_left_hand = 4, reskate_body_right_hand = 8;
// The game's mark in the stencil on every skater and every board: the player's, other players', one dropped on the
// ground, and those played back in the replay editor.
static const uint reskate_stencil_skater = 0x20;
SamplerState reskate_linear : register(s0);
SamplerState reskate_point : register(s1);
#line 1
)hlsl";

// The ground heights (t3), measured round the camera with one straight-down ray a cell (the collision, the highest
// surface over the cell's middle, from 60 m over the camera to 60 m under it), a few hundred cells a second at most
// 1 ms a tick of the game's update thread: [0] = (1 when on, the near grid's cells across, its cell size, the far
// grid's cells across), [1] = (the far grid's cell size, the near grid's first cell x and z when its blocks were
// worked out, 0), then the near grid's cells, then the far grid's, a float4 each kept where its world position falls
// (x and z each modulo its cells across): (the highest surface, which cell it is: x, z, 1 once measured; -1e30 where
// nothing was hit), then for each 8x8 block of the near grid's cells the highest surface over it and the blocks round
// it, four to a float4 (1e30 while any of them is not measured).
struct HeightsLayout {
    int near_cells = 128;
    float near_size = 0.5f;  // 64 m across
    int far_cells = 128;
    float far_size = 1.5f;   // 192 m across
    int block = 8;
};
inline constexpr HeightsLayout heights_layout{};

using Kind = screen_shader::Kind;
inline constexpr std::size_t value_count = screen_shader::value_count;

// Client thread. The plugin's shader, on until clear(owner) (or the plugin goes): `name` its file, `bytes` its content
// as check_file found it to be `kind`, `values` its numbers, `heights` whether the ground heights are measured for it,
// `body` whether the local skater's body coordinates are drawn for it (t5), `data_most` the room for its data (t2) in
// bytes: whole float4s, most_data_bytes unless it asks for more, largest_data_bytes at most (data already set past a
// smaller room is cut to it), `layer` its place among the plugins' world shaders on (lowest_layer..highest_layer),
// `memory` whether what it writes through SV_Target1 is kept for it (t7), `sun_shadow` whether the game's picture of the
// sun's shadows is given to it (t12), `menus` whether it is drawn while a game menu is open over the level in play too,
// where the others rest (allow): a menu's own scene, such as the character room, is drawn into then as the world is.
// Empty, or why it is not drawn (most_layers others are on, or their data leaves too little room for its; it did not
// compile, the driver refused it, or it took too long on the GPU, which keeps the same file off for the rest of the run).
std::string set(std::string_view owner, std::string_view name, std::shared_ptr<const std::string> bytes, Kind kind,
                const std::array<float, value_count>& values, bool heights, bool body = false,
                std::size_t data_most = most_data_bytes, int layer = 0, bool memory = false,
                bool sun_shadow = false, bool menus = false, bool view = false) noexcept;
void clear(std::string_view owner = {}) noexcept;
// The world shaders on, in the order they are drawn.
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
// own `layer`s), and those whose shader they turned off. A shader turned off stays on for its plugin (set still takes it)
// and is not drawn, nor timed, nor asks for the heights or the body, and takes no place among the most_layers nor room
// for its data. Turned back on, it takes a place still free, else waits for one (Layer::State::no_room).
void set_choices(std::vector<std::string> order, std::vector<std::string> off) noexcept;
// The player turned off stopping shaders for their GPU time (shader_choices::set_stop_heavy): those stopped for it come
// back into a place still free (and room for their data), else wait for one (those that did not compile or that the
// driver refused stay refused).
void allow_heavy() noexcept;
// The owner's data (t2): float4s, within its room (set's data_most); kept until replaced. With `at`, the float4s from
// that one on (0 the first) are replaced and the rest kept: the data grows to take them (any float4s between its end and
// `at` are 0). None (nullptr): no data. Empty, or why not.
std::string set_data(std::string_view owner, std::shared_ptr<const std::string> bytes,
                     std::optional<std::size_t> at = std::nullopt) noexcept;
// Where the depth's near distance is measured (on screen, at a known place: the skater, standing), for the next 300 ms
// (set it every tick); none: not measured (the distance measured last is kept).
void set_anchor(std::string_view owner, std::optional<std::array<float, 3>> at) noexcept;
// The shader's clock (reskate_clock.x): seconds, from 0 again every 1000, as the frame drawn now has it. A plugin
// stamps its data with it (when a mark was made, when something began) for its shader to work out how long ago.
double clock_seconds() noexcept;
// The owner's shader's average time a frame on the GPU over its last frames (milliseconds), once known.
std::optional<double> cost_ms(std::string_view owner) noexcept;
bool on() noexcept;
// The highest collision surface straight down at (x, z) between the heights `top` and `bottom`, or nothing.
using GroundTop = std::optional<float> (*)(float x, float z, float top, float bottom);
// Client thread, every tick: while a world shader asks for the ground heights, some cells round the camera are measured.
void measure_heights(GroundTop ground_top) noexcept;
// Client thread, every tick: whether a level is in play and whether a game menu is open over the world (not the
// replay editor, Quick Drop or Build Kit, which show the world itself). Wait for two seconds
// when entering play. A menu over a ready level suspends drawing after a quarter second and resumes at once;
// a brief interruption outside a menu only suspends drawing after 2.5 s. A layer that asked for it (set's `menus`) goes on
// being drawn in a menu, the others not.
void allow(bool playing, bool in_menu = false) noexcept;
// Whether one of `owner`'s layers with a place is drawn in game menus too (set's `menus`): its world views
// (world_views.h), which those show, go on in a menu then, and no other plugin's.
bool drawn_in_menus(std::string_view owner) noexcept;

// Render thread (the overlay), with its graphics: the device, the game's queue and the queues' table (through the
// overlay's own). Nothing is hooked until a plugin first asks for a world shader.
void install(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* list) noexcept;
// Each present, before the overlay draws: a new frame of the game's begins after it (the back buffer's size).
void present(std::uint32_t width, std::uint32_t height) noexcept;
// The overlay is tearing its graphics down (a resize, a lost device, stop).
void release() noexcept;
// From the depth tap's ResourceBarrier hook, before forwarding the game's barrier array.
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
void on_barriers(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers, BarrierFn original) noexcept;

// The kind of the game's picture the shaders are drawn into: its format, its flags from bit 8, and bit 40 where the
// game writes it by compute. 0 before one is chosen. A picture of the same kind in another of the game's views is that
// view's at the same place in its drawing (world_views).
std::uint64_t picture_kind() noexcept;
// The kind of a picture the game finished writing from this state: 0 for what is no lit picture of the world (not
// floating point, with mips or layers, or a depth).
std::uint64_t picture_kind_of(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES before) noexcept;
} // namespace dingosdk::world_shader
