#include "world_shader.h"
#include "display_mapping_table.h"
#include "overlay_internal.h"
#include "screen_shader_vs_dxil.h"
#include "plugin_shader_compile.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Hooks/patches.h"
#include "Engine/Core/Log/logging.h"
#include "Extension/Plugins/plugin_camera.h"
#include "Extension/Skater/xray.h"
#include "depth_reuse.h"
#include "inside_slots.h"
#include "layer_memories.h"
#include "picture_camera.h"
#include "shader_layers.h"
#include "shader_choices.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <vector>

// world_shader.h says what this does and how it finds its moment in the game's frame. Made from the world cover the
// Snow Skate mod was first drawn with: the same way into the game's frame, with the plugin's own shader in place of
// the cover's, and its data and the ground heights in place of the cover's trails, places and roof map.
namespace dingosdk::world_shader {
namespace {
using Microsoft::WRL::ComPtr;

// Slots of the D3D12 interfaces' tables (d3d12.h's declaration order).
constexpr std::size_t queue_execute = 10;
// The cbuffer (prelude): 25 float4s, in a part of its own of the upload buffer.
constexpr std::size_t cbuffer_floats = 26 * 4; // (the prelude's cbuffer: reskate_view, reskate_display, then reskate_scene last)
constexpr std::size_t display_at = 24 * 4;     // reskate_display's first float
constexpr std::size_t scene_at = 25 * 4;       // reskate_scene's first float
constexpr UINT64 cbuffer_bytes = 512;
// Our copy of the game's depth, taken as soon as the game has finished it each frame (snapshot_depth):
// read at the shader's moment the game's own had sometimes been used for something else by then, and
// the snow vanished for a frame or came out in stripes (2026-11-11).
constexpr DXGI_FORMAT depth_copy_format = DXGI_FORMAT_R32_FLOAT;
// And of its stencil, taken with it: one byte a pixel, as the game left it. The game marks every skater and every board
// in it (bit 5, 0x20: the player's, other players', a board dropped on the ground, and those played back in the replay
// editor, from `capture depth`, 2026-11-30), so a shader can leave them out exactly.
constexpr DXGI_FORMAT stencil_copy_format = DXGI_FORMAT_R8_UINT;
// Each part's own shader views in our heap (a command allocator's list in flight, or a draw inside a game's list, reads
// its own): each of the picture's copy's mips alone (make_mips draws each from the one above it), a block with the game's
// picture itself as t0 (the passes that copy it into ours read it there: ps_shown, ps_frame, ps_copy), then a block for
// each layer: the copy as t0 (all its mips when that layer asked for them, the first alone otherwise), our depth copy, our
// stencil copy, the body's coordinates and its ray, that layer's pictures and the display mapping's tables (t0, t1, t4 to
// t6, t8 to t13). Each frame's cover is drawn afresh: blended with last frame's, found with the camera as the client last
// read it (a frame apart from the GPU's at times), everything that moved left an outline of itself in the snow (2026-11-10).
// After the blocks, each layer's memory (t7, `memory`; a null view for a layer that keeps none), set for each layer as its
// own table (root parameter 4).
constexpr UINT table_views = 2;
constexpr UINT most_mips = 15; // a picture up to 16384 pixels a side
constexpr UINT block_views = 5 + static_cast<UINT>(image_count) + table_views; // a block: t0, t1, t4 to t6, t8 to t13
constexpr UINT raw_block = most_mips;
constexpr UINT layer_block(std::size_t layer) { return most_mips + block_views + static_cast<UINT>(layer) * block_views; }
constexpr UINT memory_views_first = most_mips + block_views * (1 + static_cast<UINT>(most_layers));
constexpr UINT views_each = memory_views_first + static_cast<UINT>(most_layers);
// The render target views' heap: the picture, the picture drawn inside a game's list, our stencil copy, our depth copy,
// the measurements, the body's coordinates, its ray, a mip being made (or the copy as shown); then the layers' memories
// (memory_targets_ours on).
constexpr UINT mip_target = 7;
// The local skater's body coordinates (t5, body_reach): a float target the size of the picture, with a depth of its own
// for the front-most, drawn from the x-ray's skeleton.
constexpr DXGI_FORMAT body_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT body_ray_format = DXGI_FORMAT_R32G32B32A32_FLOAT; // (t6: the way into the rest pose, how far)
// A layer's memory (`memory`): what it wrote through SV_Target1 last frame, read back as t7 the next; two of them, the
// picture's size, written and read in turn, each layer its own.
constexpr DXGI_FORMAT memory_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
// The RTV heap: the picture, the picture drawn inside a game's list, our stencil copy, our depth copy, the measurements,
// the body's coordinates and its ray (0 to 6); then each layer's memory written on our list, and inside a game's; and one
// for clearing a new memory.
constexpr UINT memory_targets_ours = 8, memory_targets_inside = memory_targets_ours + static_cast<UINT>(most_layers),
               memory_target_cleared = memory_targets_inside + static_cast<UINT>(most_layers), target_count = memory_target_cleared + 1;
// A vertex: where on the screen (clip space), where in the rest pose (and 1 + its body), and the camera's ray to it in the rest
// pose (for each metre along the view) with how far along the view it is.
constexpr UINT body_vertex_bytes = 48;
// The world is found with the camera of 1.15 frames before this one (between the two before, blended): the
// camera is read as the shader is drawn, and the game is about that far ahead of its picture by then. With this
// frame's, world-fixed things swam as the camera moved. Tried in the game (2026-11-13): two frames before was better
// than none or one in whole frames, and finer, 1.1 to 1.25 was best; the lag varies a little with the frame rate.
constexpr float camera_delay = 1.15f;
constexpr std::size_t camera_history = 3; // the cameras kept, newest first: enough for camera_delay
constexpr std::size_t camera_floats = 12; // right, up, back, eye
// The ground heights (world_shader.h, heights_layout): measured cells round the camera are kept where their world
// position falls, so they stay as the camera moves and only the new ones are measured. The near grid is fine and
// refreshed often, the far one coarse: one grid 48 m each way showed a roof's edge move as the camera came near it.
struct HeightGrid {
    int cells;     // across, each way
    float size;    // a cell, metres
    int new_tick;  // rays a tick for cells not measured yet, the nearest first
    int again_tick; // and for measuring the others again, in turn (what changes: little)
};
constexpr std::array<HeightGrid, 2> height_grids{{
    {heights_layout.near_cells, heights_layout.near_size, 48, 8},
    {heights_layout.far_cells, heights_layout.far_size, 24, 4},
}};
// And at most this long a tick: the rays run on the game's update thread, and on a Steam Deck (Proton) the game ran in
// slow motion with them at more (2026-11-14).
constexpr double height_tick_budget_ms = 1.0;
std::atomic<std::uint64_t> height_us_total{}, height_us_most{}, height_ticks{}, height_rays{};
constexpr std::size_t height_cells_of(const HeightGrid& g) { return static_cast<std::size_t>(g.cells) * static_cast<std::size_t>(g.cells); }
// After the grids: for each block of the near grid's cells (height_block across), the highest surface over it and the
// blocks round it (four to a float4): a point under none of those has nothing over it, from one read.
constexpr int height_block = heights_layout.block;
constexpr int height_blocks = heights_layout.near_cells / height_block; // across the near grid
static_assert(heights_layout.near_cells == height_blocks * height_block, "the near grid is whole blocks");
constexpr std::size_t height_floats4 = 2 + height_cells_of(height_grids[0]) + height_cells_of(height_grids[1]) + height_blocks * height_blocks / 4;
constexpr float height_reach = 60.0f; // metres over and under the camera the rays start and end
// Each command allocator's part of the upload buffer: each layer's cbuffer, the plugins' data (each layer's room after the
// one before's, in the order they are drawn), the heights.
constexpr UINT64 data_offset = cbuffer_bytes * most_layers;
constexpr UINT64 heights_offset = data_offset + data_pool_bytes;
constexpr UINT64 upload_slice = (heights_offset + height_floats4 * 16 + 255) / 256 * 256;
static_assert(largest_data_bytes <= data_pool_bytes, "one layer may take the most any plugin may ask for");
using screen_shader::detail::data_room; // (a layer's room in it, shader_layers.h)
// The measurements: a column a point (ps_measure), read back by the CPU.
constexpr UINT measure_columns = 32; // the near distance's (ps_measure)
// And the picture's brightness, at a grid of 8 by 4 points (ps_measure, after the near distance's): averaged and eased on
// the CPU into reskate_light.
constexpr UINT light_columns = 32;
constexpr UINT measure_width = measure_columns + light_columns;
static_assert(detail::state_unordered_access == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && detail::state_depth_write == D3D12_RESOURCE_STATE_DEPTH_WRITE &&
                  detail::state_pixel_shader_resource == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
              "depth_reuse.h's states are d3d12.h's");
constexpr UINT measure_pitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
// Each slot's place in the readback buffer: a placed footprint's offset is 512-byte aligned
// (D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT) unless the device has OPTIONS13's unrestricted copies, so a slot is 512 bytes
// for its row of 256 (at 256 a slot, every other one's copy went to an offset D3D12 does not allow).
constexpr UINT64 measure_slice = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
static_assert(measure_slice >= measure_pitch && measure_slice % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0);
// Command allocators: the depth's copy and the shader each take one a frame, and the GPU runs frames
// behind; with eight a frame now and then found none free and went without the snow (2026-11-11).
constexpr std::size_t allocator_count = 16;
// The draws inside the game's own lists (draw_inside, draw_frame): each its own part of the upload buffer and its own
// views, after the allocators'. A slot is used again only once the GPU is done with the draw in it (Shared::inside);
// eight, as a replay export draws inside every frame and the game has a few frames' lists in flight.
constexpr std::size_t inside_ring = 8;
// The measurements' slots in the readback buffer: one each allocator's list, then one each draw inside a game's list.
constexpr std::size_t measure_slots = allocator_count + inside_ring;
// The timestamps: two for each layer drawn by each allocator's list, then two for its body pass, then two for each layer of
// each draw inside a game's list.
constexpr std::size_t layer_stamps = most_layers * 2;
constexpr UINT shader_stamp(std::size_t at) { return static_cast<UINT>(at * layer_stamps); }
constexpr UINT body_stamp(std::size_t at) { return static_cast<UINT>(allocator_count * layer_stamps + at * 2); }
constexpr UINT inside_stamp(std::size_t slot) { return static_cast<UINT>(allocator_count * (layer_stamps + 2) + slot * layer_stamps); }
constexpr std::size_t stamp_count = allocator_count * (layer_stamps + 2) + inside_ring * layer_stamps;
// A smaller screen-shaped depth takes the world's place only once the one known has been missed this many presents
// (a render scale below 100%, a smaller screen). At 30, the game's half-size depth (960x540 at 1080p) took over for a
// moment as the time of day's shadow and sky caches came back on (the full one is made anew then), and the near
// distance measured on it shifted the snow (2026-11-15).
constexpr unsigned smaller_after = 300;

using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

std::atomic<ExecuteFn> original_execute{};

// A shader's code: compiled (HLSL, on a thread of its own: it can take seconds) or as given.
struct Program {
    enum class State : std::uint8_t { compiling, ready, refused } state{State::compiling};
    std::string code; // DXBC or DXIL
    bool dxil{};
    std::string why;  // refused (it did not compile, the driver refused it): why (said to the plugin, and once in the log)
};

// A picture of a plugin's for its shader (set_image): decoded on a thread of its own, then put on the GPU once.
struct Image {
    enum class State : std::uint8_t { decoding, ready, failed } state{State::decoding};
    std::string name;
    std::uint64_t key{};             // its file and content (key_of)
    std::shared_ptr<const std::string> bytes; // its file (the plugin holds the same bytes): decoded again once its pixels have gone
    std::vector<unsigned char> rgba; // 8 bits a channel, red first, alpha not multiplied in; let go once they are on the GPU
    std::uint32_t width{}, height{};
    std::uint64_t version{};         // which picture this is (Asked::counter): the GPU's copy follows it
};
bool decode_picture(const std::shared_ptr<Image>& image);

// One plugin's shader, a layer: what it asked for (client thread).
struct Shader {
    std::string owner, name;
    std::uint64_t id{};      // its own while it is on
    std::uint64_t key{};     // its program
    std::uint64_t budget{};  // its time on the GPU (its Budget::tag: its frames timed are matched to it by this)
    int layer{};             // its place (set's layer), then the order it was turned on in
    std::uint64_t arrival{};
    std::array<float, value_count> values{};
    bool heights{};
    bool body{};
    bool mips{};       // its t0 with the copy's mips (set's `mips`)
    bool shown{};      // its t0 the picture as the screen shows it (set's `shown`)
    bool frame{};      // drawn into a replay export's own video frames (set's `frame`, with `shown`: draw_frame)
    bool depth{true};  // it reads the world's depth (set's `depth`): without, drawn whether the depth is found or not
    bool memory{};     // what it writes through SV_Target1 kept for it, read back next frame as t7 (set's `memory`)
    std::array<std::shared_ptr<Image>, image_count> images{}; // its pictures (t8 to t11, set_image)
    std::string data;                         // the plugin's float4s (set_data)
    std::size_t data_most{most_data_bytes};   // the room it asked for (set's data_most)
    std::uint64_t data_version{};             // (counted with Asked::counter: no two layers' are the same)
    std::optional<std::array<float, 3>> anchor;
    std::uint64_t anchor_until{}; // set_anchor holds for 300 ms
    std::optional<double> cost_ms; // its average on the GPU, once known
    bool placed{true}; // it has one of the places (settle: take_places), else it waits for one (no room)
};
// What the plugins asked for (client thread), and every shader's program, under the mutex.
struct Asked {
    std::mutex mutex;
    std::vector<Shader> shaders; // the layers on, in the order they are drawn
    std::uint64_t counter{};     // ids and data versions
    std::vector<std::string> player_order, player_off; // set_choices
    std::map<std::uint64_t, std::shared_ptr<Program>> programs;
    screen_shader::detail::Budgets budgets;   // each layer's time on the GPU, by plugin and program
    screen_shader::detail::Together together; // the layers' times together, against world_together_ms
    screen_shader::WorldImageStarts image_starts; // new pictures started and being decoded (any layer's)
    // The ground heights (measure_heights): a cell's (highest surface over it, x, z, 1 once measured), and where the
    // camera was last drawn from.
    std::array<std::vector<std::array<float, 4>>, 2> heights_cells{std::vector<std::array<float, 4>>(height_cells_of(height_grids[0])),
                                                                   std::vector<std::array<float, 4>>(height_cells_of(height_grids[1]))};
    std::array<std::size_t, 2> heights_next{}; // each grid's next cell of the window round the camera to measure again
    std::vector<float> heights_near_top = std::vector<float>(static_cast<std::size_t>(height_blocks) * height_blocks, 1e30f);
    std::array<int, 2> heights_near_first{}; // the near grid's first cell (x, z) when heights_near_top was worked out
    std::uint64_t heights_version{};         // counted up when any of the heights change
    std::array<float, 3> eye{};
    bool eye_known{};
};
Asked& asked() { static auto* value = new Asked; return *value; }
std::uint64_t now_us() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
// A shader is known by its file and content (FNV-1a over both).
std::uint64_t key_of(std::string_view name, std::string_view bytes) {
    std::uint64_t hash = 14695981039346656037ull;
    const auto mix = [&](std::string_view part) {
        for (const unsigned char c : part) hash = (hash ^ c) * 1099511628211ull;
        hash = (hash ^ 0xffu) * 1099511628211ull;
    };
    mix(name);
    mix(bytes);
    return hash;
}
void place(Asked& a);
// Refuses a shader for the rest of the run, and says so once in the log. Under asked()'s lock.
void refuse(Program& program, std::string_view name, std::string why) {
    if (program.state == Program::State::refused) return;
    program.state = Program::State::refused;
    program.why = std::move(why);
    logging::write(logging::Level::warning, logging::Channel::graphics, std::format("World shader {} is off for this run: {}.", name, program.why));
    place(asked()); // (its place to one waiting; nothing left on: the hooks rest)
}
// Refuses a layer for its time on the GPU, unless the player turned that off (shader_choices::stop_heavy): that plugin's,
// not another's with the same file. Under asked()'s lock.
void refuse_heavy(screen_shader::detail::Budget& budget, std::string_view name, std::string why) {
    if (!shader_choices::stop_heavy() || budget.refused) return;
    budget.refused = true;
    budget.why = std::move(why);
    logging::write(logging::Level::warning, logging::Channel::graphics,
                   std::format("World shader {} of {} is off for this run: {}.", name, budget.owner, budget.why));
    place(asked()); // (its place to one waiting; nothing left on: the hooks rest)
}
std::atomic<bool> wanted{};      // a world shader is on
std::atomic<bool> body_wanted{}; // one asked for the body's coordinates (t5), and is not refused
std::atomic<bool> frame_wanted{}; // one is drawn into a replay export's own video frames (set's `frame` with `shown`; draw_frame)
std::atomic<bool> in_replay_editor{}; // the replay editor is open (allow): its exports draw video frames (Notes::video_frame)
Shader* shader_of(Asked& a, std::string_view owner) {
    const auto found = std::find_if(a.shaders.begin(), a.shaders.end(), [&](const Shader& sh) { return sh.owner == owner; });
    return found == a.shaders.end() ? nullptr : &*found;
}
// Why a layer is refused (its program, or the layer for its time), or null. Under asked()'s lock.
const std::string* refused_why(const Asked& a, const Shader& sh) {
    static const std::string unknown = "it was not taken";
    const auto program = a.programs.find(sh.key);
    if (program == a.programs.end()) return &unknown;
    if (program->second->state == Program::State::refused) return &program->second->why;
    const auto* budget = a.budgets.find(sh.budget);
    return budget && budget->refused ? &budget->why : nullptr;
}
// Whether a layer is refused: it is not drawn again this run, and takes no slot, no room for its data and no ground
// heights (set, data_fits, heights_wanted). Under asked()'s lock.
bool refused(const Asked& a, const Shader& sh) { return refused_why(a, sh) != nullptr; }
// Whether a layer may be drawn at all: not turned off by the player, nor refused. Those take no place (set, settle).
// Under asked()'s lock.
bool live(const Asked& a, const Shader& sh) { return !screen_shader::detail::listed(a.player_off, sh.owner) && !refused(a, sh); }
// Its program, ready, for a layer that is drawn (live, with a place), or null. Under asked()'s lock.
Program* drawable(Asked& a, const Shader& sh) {
    if (!sh.placed || !live(a, sh)) return nullptr;
    Program& program = *a.programs.find(sh.key)->second;
    return program.state == Program::State::ready ? &program : nullptr;
}
// Whether the ground heights are measured: a layer that may be drawn (live, with a place) asks for them. Worked out as it
// is asked, so a layer refused on the GPU lets them stop at once. Under asked()'s lock.
bool heights_wanted(const Asked& a) {
    return std::any_of(a.shaders.begin(), a.shaders.end(), [&](const Shader& sh) { return sh.heights && sh.placed && live(a, sh); });
}
// Which layers have a place, and what those ask for: after one was refused, turned off or on by the player, or let back.
// Never moves a layer (a refusal comes while the layers are being gone through to draw). Under asked()'s lock.
void place(Asked& a) {
    const auto places = screen_shader::detail::take_places(
        a.shaders, most_layers, data_pool_bytes, [&](const Shader& sh) { return live(a, sh); }, [](const Shader& sh) { return sh.placed; },
        [](const Shader& sh) { return data_room(sh.data_most); });
    bool body = false, any = false, frame = false;
    for (std::size_t i = 0; i < a.shaders.size(); ++i) {
        auto& sh = a.shaders[i];
        sh.placed = places[i];
        if (!sh.placed) continue;
        any = true;
        body = body || sh.body;
        frame = frame || (sh.frame && sh.shown);
    }
    frame_wanted.store(frame);
    // Follow the x-ray pose while the body is asked for.
    if (body != body_wanted.load()) xray::prepare("world shader", body);
    body_wanted.store(body);
    wanted.store(any);
}
// After the layers changed (set, cleared, the player's order or choices): their order, then their places. Under asked()'s
// lock.
void settle(Asked& a) {
    screen_shader::detail::order_layers(a.shaders);
    screen_shader::detail::apply_player_order(a.shaders, a.player_order);
    place(a);
}
// A draw inside a game's list (draw_inside) holds its slot from being recorded until its list is submitted and the GPU is
// past it, or until the game resets that list without submitting it and that Reset succeeds (hooked_reset): inside_slots.h.
// A timeout (16 frames, at first) could let a slot go that a later submission still needed (the review, 2026-12-03).
std::atomic<unsigned> inside_unsubmitted{}; // slots recorded and not yet submitted: the Reset hook looks only while any are
std::atomic<bool> allowed{};     // the world has been in play for a moment (allow)
// The calls followed on the game's lists while a world shader is on (each list's, counted in as it is next reset):
// what the following costs the game's recording threads, which the GPU's budget does not see. Said with the cost.
std::atomic<std::uint64_t> followed_calls{};
std::uint64_t playing_since{};   // client thread: when play began, 0 out of play
bool hdr_format(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R11G11B10_FLOAT || f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R32G32B32A32_FLOAT;
}

// What one of the game's command lists did while it was recorded, as far as the shader cares.
struct Notes {
    bool world{};          // drew with the world's depth and an HDR colour target
    ID3D12Resource* colour{};
    bool colour_state_known{};
    D3D12_RESOURCE_STATES colour_state{};
    bool depth_state_known{};
    D3D12_RESOURCE_STATES depth_state{}; // the main depth's state when the list ends
    std::uint64_t depth_frame{}; // the renderer's main view frame (xray::view_frame) as that barrier was recorded: the depth's
    bool stencil_state_known{};
    D3D12_RESOURCE_STATES stencil_state{}; // and its stencil plane's (the game moves the planes apart at times)
    bool scene_stencil_known{};
    D3D12_RESOURCE_STATES scene_stencil_state{}; // the scene's own depth's stencil plane's (Shared::scene_depth)
    bool scene_unsafe{};   // a split barrier on it: its stencil not copied this frame
    // The scene's depth finished (its stencil made readable) on this list; and an aliasing barrier that can reach it (naming
    // it, or naming no resource) after that on this list, or anywhere on it (for a finish on an earlier list of the batch):
    // its memory may be something else's by the time its stencil is copied, after the batch.
    bool scene_finished_here{}, scene_aliased_after{}, scene_aliasing{};
    bool unsafe{};         // a split or aliasing barrier on the colour or depth: no shader this frame
    // Whether the world's depth finished on this list, and an aliasing barrier that can reach it came after (depth_reuse.h):
    // its memory may be something else's by the time it is copied, after the batch (snapshot_depth).
    detail::ReuseNote depth_reuse;
    std::uint64_t last_written{}; // the kind (format, flags, compute or drawn) of the last full-size float picture written on it
    // The frame's last list: the screen goes from PRESENT to a render target on it, and the float
    // picture of the finished scene it puts there (with the UI, from a layer of its own) is moved from
    // being written to being read: that picture, its format, and its state before this list.
    bool composite{};
    ID3D12Resource* final_picture{};
    D3D12_RESOURCE_STATES final_before{}, final_after{};
    DXGI_FORMAT final_format{};
    // On a list that is not the screen's (yet): the last full-size float picture of the kind locked onto moved from being
    // written to being read, and how many were (one, in play and in the replay editor, 2026-11-16).
    ID3D12Resource* last_picture{};
    D3D12_RESOURCE_STATES last_after{};
    DXGI_FORMAT last_format{};
    unsigned finished_count{};
    bool drawn_inside{}; // the plugin's shader was drawn on this list itself (draw_inside)
    std::size_t inside_slot{}; // and in which of the draws inside (inside_ring)
    std::uint64_t inside_recording{}; // and which recording into it (InsideSlots: the slot may hold another's later)
    const char* inside_why{}; // why it was not, where it was looked at
    // A replay export's video frame was made a render target on this list: an 8-bit picture of the game's own, a copy
    // source until now (its readback for the encoder). Each frame of a video is drawn there from the world's picture,
    // which the game finishes on the same list right after (traced 2026-11-20: the video frame from COPY_SOURCE to
    // RENDER_TARGET, the R11G11B10 scene from RENDER_TARGET to being read, the video frame to being read and back to
    // COPY_SOURCE, all on one list of a batch before the screen's). That next picture of the kind locked onto is the
    // video's: the shaders are drawn inside the list into it, or the video went without them (drawn into the picture only
    // later, before the screen's batch: every frame of an export came out without the shader).
    bool video_frame{};
    bool video_made{}; // a video frame was made on this list (not taken back as video_frame is)
    bool frame_drawn{}; // the shaders were drawn into that frame (draw_frame)
    std::size_t frame_slot{}; // and in which of the draws inside, as inside_slot
    std::uint64_t frame_recording{}; // and which recording into it, as inside_recording
};
// The layers a list drew, in order, for its timestamps: which layer (Shader::budget), and whether it had the body pass.
struct LayerTimes {
    struct One {
        std::uint64_t budget{};
        bool body{};
    };
    std::array<One, most_layers> layer{};
    std::size_t count{};
};
// Each layer's data as a part of the upload buffer has it, by its place in the order drawn: its version and where it starts.
struct Uploaded {
    std::uint64_t version{}, at{};
};
using DataUploaded = std::array<Uploaded, most_layers>;
struct Shared {
    std::mutex mutex;
    std::unordered_map<ID3D12GraphicsCommandList*, Notes> notes;
    // The frame the last replay export's video frame was made in (draw_frame: while they go on, the layers drawn into them
    // are not drawn into the world's picture for them).
    std::uint64_t video_frame_seen{};
    ID3D12CommandQueue* queue{};
    ID3D12Device* device{};
    // The frame: the screen's size, the main depth buffer (last seen), the world colour.
    std::uint32_t width{}, height{};
    ID3D12Resource* main_depth{};
    // A reference of ours on it while it is the world's depth: a level loaded again freed the game's,
    // and the pointer kept was read as a depth buffer after it had gone (a crash as the snowskate deck
    // went on, 2026-11-11). Let go (through `retiring`) whenever the shader rests: menus, loading.
    ComPtr<ID3D12Resource> main_depth_hold;
    std::uint32_t depth_width{}, depth_height{};
    ID3D12Resource* colour{};
    DXGI_FORMAT colour_format{};
    bool colour_state_known{};
    D3D12_RESOURCE_STATES colour_state{};
    bool depth_state_known{};
    D3D12_RESOURCE_STATES depth_state{}; // the main depth's state after the lists submitted so far
    bool stencil_state_known{};
    D3D12_RESOURCE_STATES stencil_state{}; // and its stencil plane's
    // The scene's own depth, where the game marks the skaters in the stencil, when it is not the world's depth above
    // (2026-12-07): with an upscaler (DLSS, FSR) the game draws the scene smaller (960x540 at 1080p with DLSS's
    // performance mode) and the only screen-sized depth is an upscaled copy whose stencil is all 0 (`capture depth`): the
    // skaters went unmarked, and a world shader's snow lay on them. The world's depth stays the screen-sized one (its
    // depth is the scene's, upscaled); the stencil is copied from this one, each pixel of ours from the one under it.
    // Found as the largest screen-shaped depth smaller than the world's to be finished before it each frame, about a second
    // of frames in a row (scene_take_frames; note_finished_depth); none (null) while none is.
    ID3D12Resource* scene_depth{};
    ComPtr<ID3D12Resource> scene_depth_hold; // (held as main_depth_hold is)
    bool scene_stencil_known{};
    D3D12_RESOURCE_STATES scene_stencil_state{};
    bool scene_unsafe{};                     // this frame: a split barrier on it
    std::uint64_t scene_copied_frame{~std::uint64_t{0}}; // the frame its stencil was last copied in (snapshot_scene_stencil), counted
    bool said_scene_batch{};                 // whether it is finished in a batch of its own has been said
    std::uint64_t scene_first_frame{~std::uint64_t{0}}; // the frame the finished depths are being looked at for
    ComPtr<ID3D12Resource> scene_frame_best; // that frame's largest smaller one finished before the world's (held till settled)
    std::uint64_t scene_frame_area{};
    bool scene_main_done{};                  // the world's depth finished in that frame: none after it counts
    ID3D12Resource* scene_candidate{};       // the frames' pick (null: none), and in how many frames in a row
    std::uint64_t scene_candidate_frame{};
    unsigned scene_run{};
    bool depth_elsewhere{}; // a list for another queue changed the depth's state this frame
    bool main_seen{};      // the main depth went through a barrier since the last present
    unsigned main_missed{}; // presents in a row it did not: after 2 another of its size may take its place, after smaller_after a smaller one
    // One of the same size seen in its place, and in how many frames in a row (it takes over after 3).
    ID3D12Resource* candidate{};
    std::uint64_t candidate_frame{};
    unsigned candidate_run{};
    bool unsafe{};         // this frame's colour or depth went through a split or aliasing barrier
    bool unnamed_aliasing{}; // this frame: an aliasing barrier naming no resource, with a picture known (counted, for the log)
    bool pending{};        // the world was drawn in a submitted batch, the shader not yet
    bool drawn{};          // the shader is drawn this frame
    std::uint64_t frame{};
    // Ours: the picture's copy, the target's view, our views, our lists.
    ComPtr<ID3D12Resource> picture;
    D3D12_RESOURCE_DESC picture_desc{};
    DXGI_FORMAT picture_source{DXGI_FORMAT_UNKNOWN}; // the game's picture's format the copy is made from (shown: not the copy's own)
    // A replay export's video frame's copy as shown (draw_frame): 16-bit float, the frame's size, its mips when wanted; and
    // the pass that makes it (ps_frame: the frame's sRGB undone).
    ComPtr<ID3D12Resource> frame_copy;
    D3D12_RESOURCE_DESC frame_desc{};
    UINT frame_mips{1};
    ComPtr<ID3D12PipelineState> frame_pipeline;
    bool said_frame{};
    // What the GPU may still be using when it is replaced: kept until the fence passes the value the
    // last list that could use it signals. Freed at once, a frame in flight read freed memory and the
    // whole picture came out in stripes (2026-11-11).
    std::vector<std::pair<UINT64, ComPtr<ID3D12Pageable>>> retiring;
    // The format and size of the picture the shader goes into, the first time it goes into one: a final
    // picture of another format is let be (no new copy, pipeline or shader compile in the middle of play).
    DXGI_FORMAT chosen_format{DXGI_FORMAT_UNKNOWN};
    ComPtr<ID3D12Resource> depth_copy;
    ComPtr<ID3D12PipelineState> depth_pipeline;
    ComPtr<ID3D12Resource> stencil_copy; // made and let go with depth_copy
    ComPtr<ID3D12PipelineState> stencil_pipeline;
    bool said_stencil{};
    // The body's coordinates (draw_body): the target, its depth and the views of both, the pipeline and its own root
    // signature (vertices in, nothing else), the skeleton's triangles (made again only for another mesh), and each
    // allocator's part of a buffer of its vertices.
    ComPtr<ID3D12Resource> body_target, body_ray, body_depth, body_indices, body_vertices;
    std::array<float, 4> view{}; // reskate_view: the game's near and far planes, its vertical field of view, 1 once known
    // The renderer's view our depth copy was drawn with, taken as it was copied (picture_camera.h): both draws find the
    // picture with it, and reskate_view is its planes. Not known: the guess, and reskate_view not known.
    detail::DepthView depth_view{};
    ComPtr<ID3D12DescriptorHeap> body_depth_view;
    ComPtr<ID3D12RootSignature> body_root;
    ComPtr<ID3D12PipelineState> body_pipeline;
    const void* body_mesh{};
    UINT body_index_count{};
    UINT64 body_slice{};
    std::uint8_t* body_vertices_cpu{};
    bool body_cleared{}; // the target holds nothing (cleared, and not drawn since)
    bool body_failed{};  // the pass could not be made: t5 stays empty (logged)
    std::uint64_t depth_copied_frame{~std::uint64_t{0}}; // the frame our depth copy was taken in
    std::array<float, 12> last_camera{};
    std::optional<plugin_camera::Projector> last_projector; // the last camera read, and when (camera_now)
    std::uint64_t last_projector_at{};
    std::uint64_t last_drawn_frame{~std::uint64_t{0}};
    ComPtr<ID3D12DescriptorHeap> views, targets;
    ComPtr<ID3D12RootSignature> root;
    // The plugins' pictures on the GPU (t7 to t10), by plugin: each put there by a list of ours of its own, read by the
    // shader only once the fence has passed the value that list signals (`ready`); until then, and for a slot with none,
    // an empty view.
    struct GpuImage {
        ComPtr<ID3D12Resource> texture;
        std::uint64_t version{}; // Image::version of what it holds (0: none)
        UINT64 ready{};
    };
    std::map<std::string, std::array<GpuImage, image_count>, std::less<>> images;
    // The game's display mapping's tables (t11, t12: display_mapping_table.h), put on the GPU once by the pictures' list.
    std::array<GpuImage, table_views> tables{};
    bool tables_failed{};
    // The picture's copy's mips (1: none), and the pipeline that makes each from the one above, for the copy's format.
    UINT picture_mips{1};
    ComPtr<ID3D12PipelineState> down_pipeline;
    DXGI_FORMAT down_format{DXGI_FORMAT_UNKNOWN};
    // The copy as the screen shows it (a layer with `shown`): 16-bit float, made by ps_shown from the game's picture; and
    // for a layer without, copied into that by ps_copy (another format than the picture's: CopyResource cannot).
    bool picture_shown{};
    DXGI_FORMAT picture_format{DXGI_FORMAT_UNKNOWN}; // the copy's views' format: the game's picture's, or the shown one's
    ComPtr<ID3D12PipelineState> shown_pipeline, copy_pipeline;
    DXGI_FORMAT copy_format{DXGI_FORMAT_UNKNOWN};
    int transfer{}; // what the screen is (present): 0 SDR, 1 scRGB, 2 HDR10
    ComPtr<ID3D12CommandAllocator> image_allocator;
    ComPtr<ID3D12GraphicsCommandList> image_list;
    UINT64 image_list_fence{}; // what the last of its uploads signals: the allocator is free again once passed
    // The plugin's shader's pipelines, by its program and the picture's format.
    std::map<std::tuple<std::uint64_t, DXGI_FORMAT, bool>, ComPtr<ID3D12PipelineState>> pipelines; // (with a second target: a memory)
    // Each layer's memory (memory_format), by its Shader::id (layer_memories.h): both textures read (pixel shader resources)
    // between draws. Made new, or its history not to be trusted: cleared (to 0) by its next draw.
    using Memories = detail::LayerMemories<ComPtr<ID3D12Resource>, most_layers, inside_ring>;
    using Memory = Memories::Memory;
    Memories memories;
    bool said_memory_failed{};
    // Eight: the GPU runs frames behind, and with three every other frame found none free (2026-11-10).
    std::array<ComPtr<ID3D12CommandAllocator>, allocator_count> allocators;
    std::array<UINT64, allocator_count> allocator_fence{};
    // The measurements (ps_measure): drawn into `measure`, copied to this allocator's part of the
    // readback buffer, read when the allocator is next used (the GPU is done with it then).
    ComPtr<ID3D12Resource> measure, measure_readback;
    ComPtr<ID3D12PipelineState> measure_pipeline;
    const std::uint8_t* measure_cpu{};
    std::array<bool, measure_slots> measure_waiting{};
    std::array<bool, measure_slots> measure_anchored{}; // whether the near distance was measured in it (an anchor set)
    // Whether that frame was drawn with its own depth: one drawn with an older copy (the camera moved
    // since) measured the near distance too short, and it was held (0.056 m for 0.060, 2026-11-12).
    std::array<bool, measure_slots> measure_fresh{};
    // A draw inside a game's list: the fence value once its list has run (set when the list is submitted, ~0 before).
    detail::InsideSlots<inside_ring> inside; // each draw inside's slot: held until the GPU is done with it (inside_slots.h)
    std::array<bool, inside_ring> inside_timer_waiting{};          // its timestamps (after the allocators' and the body pass's)
    std::array<LayerTimes, inside_ring> inside_timer_layers{};
    std::size_t inside_last_slot{};
    // The picture's brightness (reskate_light): the last measured, and eased over about half a second, and when.
    float light_raw{}, light{};
    bool light_known{};
    float far_light{}; // the open sky's: followed within a second for 15 s, then eased over about 30 s; kept while none is in view
    bool far_known{};
    std::uint64_t far_since_us{}; // when it was first taken
    std::uint64_t light_at_us{};
    // The shaders' time on the GPU: a timestamp before and after each layer drawn, read back when its list is done, against
    // the budget (world_budget_ms), for the layer and the program it was drawn with.
    ComPtr<ID3D12QueryHeap> timer_heap;
    ComPtr<ID3D12Resource> timer_readback;
    const std::uint64_t* timer_cpu{};
    std::array<bool, allocator_count> timer_waiting{};
    std::array<bool, allocator_count> body_timer_waiting{}; // the body pass's own two timestamps (after the shader's)
    double body_ms{}; // the body pass's last time on the GPU, shared out among the layers that asked for it
    std::array<LayerTimes, allocator_count> timer_layers{};
    UINT64 timer_frequency{};
    double gpu_ms_total{}, gpu_ms_most{}; // all the layers' time a frame, for the cost said in the log
    unsigned gpu_samples{};
    // The heights' and each layer's data's versions in each allocator's part of the upload buffer: copied only when they changed.
    std::array<std::uint64_t, allocator_count> heights_uploaded{};
    std::array<DataUploaded, allocator_count> data_uploaded{};
    std::array<std::uint64_t, inside_ring> inside_heights_uploaded{};
    std::array<DataUploaded, inside_ring> inside_data_uploaded{};
    std::size_t inside_next{};
    std::uint64_t inside_frame{~std::uint64_t{0}}; // the frame last drawn inside a game's list
    bool relearning{}; // a new camera: the next middle measured is taken, up or down
    // The cameras of this and the last two frames, newest first, and how many are known.
    std::array<std::array<float, camera_floats>, camera_history> cameras{};
    std::size_t cameras_known{};
    unsigned cost_frames{}; // frames since the cost was last said
    std::uint64_t cost_said_frame{}; // the frame it was last said in (the calls followed since are over these frames)
    double frame_us{};             // how long a frame takes, eased (present to present)
    std::uint64_t last_present_us{};
    // The near distance each recent frame measured, and the steady middle of them (0: none yet).
    std::deque<float> nears;
    float held_near{};
    float shown_near{}; // what the shader is given: held_near, eased into over half a second
    std::uint64_t shown_near_at{};
    unsigned near_disagreed{}; // frames in a row far from held_near
    float last_focal{};        // the camera's focal length last frame, and the frame it last changed (a new camera)
    std::uint64_t focal_changed_frame{};
    std::uint64_t measured_frames{};
    std::size_t next_allocator{};
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> upload; // a slice a command allocator (upload_slice bytes each)
    std::uint8_t* upload_cpu{};
    double last_seconds{};
    ComPtr<ID3D12Fence> fence;
    UINT64 fence_value{};
    bool failed{}, said_drawn{}, said_late{}, said_depth{}, said_waiting{}, said_target{};
    unsigned presents_wanted{}; // presents while the shader was wanted and allowed (for the log)
    std::set<ID3D12Resource*> pictures_said; // full-size float pictures seen written, said once each
    // The game writes more than one full-size float picture a frame. Drawing into whichever came last
    // before the shader's moment made it flicker (2026-11-10), so it locks onto one: the picture written
    // last, after the world's depth is done, in most of 30 frames (the game's final float picture,
    // before its tone mapping and UI).
    struct Vote {
        unsigned count{};
        DXGI_FORMAT format{};
    };
    // By kind, not by picture: the game keeps two of each and takes turns with them a frame each (its
    // anti-aliasing reads last frame's), so one picture locked onto had the shader every other frame.
    std::map<std::uint64_t, Vote> votes;
    std::uint64_t frame_last{}; // the kind of this frame's last picture written after the depth
    std::uint64_t locked{};     // the kind the shader goes into, 0 before one is chosen
    bool locked_seen{};
    unsigned frames_voted{}, locked_missed{};
    // Why frames went without the shader, counted and said in the log now and then.
    const char* why{};          // the reason the last try this frame did not draw
    bool tried{};               // the shader's moment came this frame
    std::map<std::string, unsigned> outcomes;
    unsigned outcome_frames{}, outcome_reports{};
    // The finished scene's picture as a list of this frame's moved it from being written to being read, when that list
    // was not the one that takes the screen to a render target (it came in an earlier batch): the frame it was seen in,
    // the picture, its state after, its format.
    std::uint64_t finished_frame{~std::uint64_t{0}};
    std::uint64_t written_frame{~std::uint64_t{0}}; // the frame the locked kind's picture was last drawn into
    unsigned unlocked_waited{}; // frames the shader waited for the world's picture to be chosen (at most 120, once)
    std::uint64_t active_frames{}; // frames since the shader last came on (it rests out of play, in menus, and off)
    std::vector<std::uint64_t> skipped_at; // the stretch's frames without it, as active_frames counted them (the first 12)
    unsigned depth_copies{}; // copies of the depth taken this frame (more than one: it became readable more than once)
    ID3D12Resource* finished_picture{};
    D3D12_RESOURCE_STATES finished_state{};
    DXGI_FORMAT finished_format{};
    unsigned finished_count{};          // how many of the locked kind that list finished
    ID3D12Resource* finished_first{};   // the first picture it finished (of any kind)
    unsigned finished_said{};           // such frames said in the log (the first 12)
    const char* finished_why{};         // whether the shader was drawn inside that list, or why not
    // The pictures the screen's list has finished (the final scene's: the game takes turns with two), the last four, and
    // the frame each was last finished there. Only one finished there in the last four frames counts: after the game made
    // its pictures anew, one kept from before was the place of another it used for something else (its anti-aliasing's
    // last frame, it seems), the shader was drawn into that, and a square shimmered as the camera moved (2026-11-16).
    std::array<ID3D12Resource*, 4> finals{};
    std::array<std::uint64_t, 4> finals_frame{};
    std::size_t finals_next{};
};
Shared& shared() { static auto* value = new Shared; return *value; }

// What may still be in use on the GPU is let go only once the GPU is past every list that can use it (the reviewer's,
// 2026-12-02). Our own lists signal the fence as they go; a draw inside a game's list (draw_inside) is recorded into a list
// the game submits later, so what is replaced while one is waiting to be submitted waits for that (~0) until it has been.
bool inside_pending(const Shared& s) { return s.inside.pending(); }
void count_unsubmitted(const Shared& s) { inside_unsubmitted.store(s.inside.unsubmitted(), std::memory_order_relaxed); }
void retire(Shared& s, ComPtr<ID3D12Pageable> pageable) {
    if (pageable) s.retiring.push_back({inside_pending(s) ? ~UINT64{0} : s.fence_value, std::move(pageable)});
}
// The file of the layer with budget `tag`, for what is said when it is refused.
std::string name_of(const Asked& a, std::uint64_t tag) {
    const auto sh = std::find_if(a.shaders.begin(), a.shaders.end(), [&](const Shader& one) { return one.budget == tag; });
    return sh != a.shaders.end() ? sh->name : std::string("(an earlier one)");
}
// One frame's time on the GPU of the layer with budget `tag` (with its share of the body pass's), drawn on our list
// (record_shader) or inside a game's (draw_inside), against its budget: over world_budget_ms on average over
// world_budget_frames frames, or world_long_frames frames over world_frame_most_ms in one stretch, and it is refused (the
// other layers go on, those with the same program too). The sums are the layer's for the run: one turned off and on again
// is still averaged. Under asked()'s lock.
void count_gpu_time(Asked& a, std::uint64_t tag, double ms) {
    auto* budget = a.budgets.find(tag);
    if (!budget) return;
    const auto verdict = budget->add(ms, world_budget_frames, world_budget_ms, world_frame_most_ms, world_long_frames);
    if (verdict.too_long)
        refuse_heavy(*budget, name_of(a, tag), std::format("{} frames of it in {} took over {:.0f} ms on the GPU (the last {:.1f})",
                                                           world_long_frames, world_budget_frames, world_frame_most_ms, ms));
    if (!verdict.average) return;
    for (auto& one : a.shaders)
        if (one.budget == tag) one.cost_ms = verdict.average;
    if (verdict.over)
        refuse_heavy(*budget, name_of(a, tag), std::format("it took {:.2f} ms a frame on the GPU (at most {:.1f})", *verdict.average, world_budget_ms));
}
// A list's layers' times, read back once it has run (its timestamps from `first`), each against its budget with its share
// of the body pass's last time (the layers that asked for the body share it). Under asked()'s lock.
void count_layers(Shared& s, Asked& a, const LayerTimes& times, std::size_t first) {
    if (!s.timer_cpu || !s.timer_frequency) return;
    std::size_t bodies = 0;
    for (std::size_t i = 0; i < times.count; ++i) bodies += times.layer[i].body ? 1 : 0;
    double total = 0;
    bool long_frame = false;
    std::vector<std::pair<std::uint64_t, double>> frame; // (layer, ms) of each layer, for the budget together
    for (std::size_t i = 0; i < times.count; ++i) {
        const auto start = s.timer_cpu[first + i * 2], end = s.timer_cpu[first + i * 2 + 1];
        if (end <= start) continue;
        const auto& one = times.layer[i];
        const double ms = static_cast<double>(end - start) * 1000.0 / static_cast<double>(s.timer_frequency) +
                          (one.body && bodies ? s.body_ms / static_cast<double>(bodies) : 0.0);
        total += ms;
        long_frame = long_frame || ms > world_frame_most_ms;
        frame.emplace_back(one.budget, ms);
        count_gpu_time(a, one.budget, ms);
    }
    if (total > 0) s.gpu_ms_total += total, s.gpu_ms_most = std::max(s.gpu_ms_most, total), ++s.gpu_samples;
    // All of them together (a long frame is left out, as each layer's own budget leaves it out).
    if (frame.empty() || long_frame) return;
    if (const auto over = a.together.add(frame, world_budget_frames, world_together_ms)) {
        auto* budget = a.budgets.find(over->layer);
        if (!budget) return;
        refuse_heavy(*budget, name_of(a, over->layer),
               std::format("the world shaders on together took {:.2f} ms a frame on the GPU (at most {:.0f}), and this one the most of it ({:.2f})",
                           over->average, world_together_ms, over->share));
    }
}
// The layers ready to draw this frame, in order, with their pipelines for the picture's format (a layer still compiling
// or refused is left out; one the driver refuses now is refused). Under both locks.
struct Drawn {
    std::array<Shader*, most_layers> shader{};
    std::array<ID3D12PipelineState*, most_layers> pipeline{};
    std::array<Shared::Memory*, most_layers> memory{}; // its memory, where it keeps one (its pipeline has the second target then)
    std::size_t count{};
    bool mips{}, shown{}, depth{}; // one of them asked for the copy's mips, for the picture as shown, reads the depth
};
const Shader* layer_of(const Drawn& drawn, std::size_t i) { return drawn.count ? drawn.shader[std::min(i, drawn.count - 1)] : nullptr; }
// Whether a replay export's video frames are being made (draw_frame): the layers drawn into them are not drawn into the
// world's picture meanwhile (an export's frames are drawn into themselves).
bool frames_own(const Shared& s) { return frame_wanted.load(std::memory_order_relaxed) && s.frame - s.video_frame_seen <= 30; }
ID3D12PipelineState* plugin_pipeline(Shared& s, std::uint64_t key, Program& program, std::string_view name, DXGI_FORMAT format, bool memory);
Shared::Memory* prepare_memory(Shared& s, std::uint64_t id, UINT64 width, UINT height);
// The layers ready to draw now, in order, with their pipelines for a picture of `format` (a layer still compiling or refused is
// left out; one the driver refuses now is refused). Without a copy of the depth (`depth_ok`), only those that read none (set's
// `depth`; the heights and the body read it): scrubbing the replay editor, the game drew a smaller depth for seconds, and every
// shader went with it (2026-11-23). For an export's video frames (`frames`), only the layers drawn into them (set's `frame` with
// `shown`), and without their memories (none are kept for an export's frames); for the world's picture, those are left out
// while an export's frames are being made. A layer's memory is the picture's size (`width`, `height`). Under both locks.
Drawn ready_layers(Shared& s, Asked& a, bool depth_ok, DXGI_FORMAT format, bool frames, UINT64 width, UINT height) {
    Drawn drawn;
    const bool exporting = !frames && frames_own(s);
    for (auto& sh : a.shaders) {
        if (drawn.count == most_layers) break;
        auto* const program = drawable(a, sh);
        if (!program) continue;
        const bool into_frames = sh.frame && sh.shown, needs_depth = sh.depth || sh.heights || sh.body;
        if (frames ? !into_frames : (exporting && into_frames)) continue;
        if (!depth_ok && needs_depth) continue;
        // Its memory, where it asks for one (not for an export's frames): its pipeline has the second target then (as many
        // targets as are bound). One that cannot be made leaves the layer out until it can: its shader writes SV_Target1,
        // and its pipeline without the second target would be refused by the driver, the layer with it for the run.
        // Its memory's last draw inside a game's list still waiting to be submitted: not drawn again until it is (or is
        // thrown away), so the two never reach the GPU out of order (layer_memories.h).
        const bool keeps = sh.memory && !frames;
        if (keeps && s.memories.waiting(sh.id)) continue;
        auto* const memory = keeps ? prepare_memory(s, sh.id, width, height) : nullptr;
        if (keeps && !memory) continue;
        auto* const pipeline = plugin_pipeline(s, sh.key, *program, sh.name, format, memory != nullptr);
        if (!pipeline) continue;
        drawn.shader[drawn.count] = &sh;
        drawn.pipeline[drawn.count] = pipeline;
        drawn.memory[drawn.count] = memory;
        ++drawn.count;
        drawn.mips = drawn.mips || sh.mips;
        drawn.shown = drawn.shown || sh.shown;
        drawn.depth = drawn.depth || needs_depth;
    }
    // A memory whose layer is gone, keeps none now, or is not drawn (turned off by the player, or refused): let go of, once
    // the GPU is done with it.
    s.memories.keep_only(
        [&](std::uint64_t id) {
            return std::any_of(a.shaders.begin(), a.shaders.end(), [&](const Shader& sh) { return sh.id == id && sh.memory && live(a, sh); });
        },
        [&](ComPtr<ID3D12Resource>& texture) { retire(s, texture); });
    return drawn;
}
// What a list drew, for its timestamps.
LayerTimes times_of(const Drawn& drawn) {
    LayerTimes times;
    for (std::size_t i = 0; i < drawn.count; ++i) times.layer[i] = {drawn.shader[i]->budget, drawn.shader[i]->body};
    times.count = drawn.count;
    return times;
}
std::atomic<ID3D12Resource*> scene_depth_now{}; // Shared::scene_depth, for the barrier hook
// The scene's own depth forgotten (Shared::scene_depth): the world's depth is new, or the shader rests. Under the lock.
void forget_scene_depth(Shared& s) {
    retire(s, s.scene_depth_hold);
    s.scene_depth_hold.Reset();
    s.scene_depth = nullptr;
    scene_depth_now.store(nullptr);
    s.scene_stencil_known = false;
    s.scene_candidate = nullptr;
    s.scene_frame_best.Reset();
    s.scene_run = 0;
    s.scene_first_frame = ~std::uint64_t{0};
}
// Once no draw inside is waiting to be submitted, what waited for one waits for the fence's value now (past those lists).
void settle_retiring(Shared& s) {
    if (inside_pending(s)) return;
    for (auto& r : s.retiring)
        if (r.first == ~UINT64{0}) r.first = s.fence_value;
}

std::atomic<ID3D12Resource*> main_depth_now{};
std::atomic<ID3D12Resource*> colour_now{};
std::atomic<bool> active{}; // wanted, and installed
// The table of the runtime's command queues (the overlay's own queue's), where ensure_hooks puts its hook.
std::atomic<void**> queue_table{};
// And of its graphics command lists (the overlay's own list's), where the hooks that follow the game's lists go.
std::atomic<void**> list_table{};
std::atomic<bool> lists_followed{}; // all of those are in place
// Our own command list: its barriers go through the same hook as the game's and are not the game's.
std::atomic<ID3D12GraphicsCommandList*> our_list{};

void say_failed(const std::string& why) {
    auto& s = shared();
    if (s.failed) return;
    s.failed = true;
    logging::write(logging::Level::warning, logging::Channel::graphics, "World shaders unavailable: " + why);
}

// ---- hooks ------------------------------------------------------------------------------------------
// A floating-point colour format a view of this format reads as, or UNKNOWN: a typeless view takes
// its family's float format.
DXGI_FORMAT hdr_view_format(DXGI_FORMAT f) {
    if (hdr_format(f)) return f;
    if (f == DXGI_FORMAT_R16G16B16A16_TYPELESS) return DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (f == DXGI_FORMAT_R32G32B32A32_TYPELESS) return DXGI_FORMAT_R32G32B32A32_FLOAT;
    return DXGI_FORMAT_UNKNOWN;
}

bool record_shader(Shared& s);
bool snapshot_depth(Shared& s, ID3D12CommandQueue* queue, ExecuteFn original, std::uint64_t depth_frame);
bool snapshot_scene_stencil(Shared& s, ID3D12CommandQueue* queue, ExecuteFn original);
bool depth_shaped(const D3D12_RESOURCE_DESC& d, std::uint32_t width, std::uint32_t height);
void STDMETHODCALLTYPE hooked_execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) {
    const auto original = original_execute.load();
    if (!lists || !count || (!active.load() && !inside_unsubmitted.load(std::memory_order_relaxed)))
        return original(queue, count, lists);
    bool forwarded = false;
    try {
        auto& s = shared();
        std::unique_lock lock(s.mutex);
        if (queue != s.queue) {
            lock.unlock();
            forwarded = true;
            return original(queue, count, lists);
        }
        // Submission belongs to the recorded slots, even when drawing is disabled and frame notes
        // have been cleared. Mark the batch before forwarding so a Reset cannot discard queued work.
        const auto forward = [&] {
            detail::InsideSlots<inside_ring>::Batch recordings{};
            if (s.inside.unsubmitted()) {
                for (UINT i = 0; i < count; ++i)
                    s.inside.submitting(static_cast<ID3D12GraphicsCommandList*>(lists[i]), recordings);
                count_unsubmitted(s);
            }
            const bool submitted = std::any_of(recordings.begin(), recordings.end(), [](auto id) { return id != 0; });
            const auto fence = submitted ? s.fence : ComPtr<ID3D12Fence>{};
            // Made without the lock; the memories those draws swapped stay waiting until the call has returned, so no later
            // draw of the same layer reaches the queue before them (layer_memories.h). The lock is held again after it.
            s.memories.submit(lock, recordings, [&] {
                forwarded = true;
                original(queue, count, lists);
            });
            if (fence && s.queue == queue && s.fence.Get() == fence.Get()) {
                const auto value = s.fence_value + 1;
                if (SUCCEEDED(queue->Signal(fence.Get(), value))) {
                    s.fence_value = value;
                    for (std::size_t k = 0; k < inside_ring; ++k)
                        (void)s.inside.fenced(k, recordings[k], value);
                    settle_retiring(s);
                }
            }
            lock.unlock();
        };
        if (!active.load(std::memory_order_relaxed)) {
            forward();
            return;
        }
        // The frame's last batch, which puts the finished scene on the screen with the UI (a layer of its
        // own): the shader goes into the scene's picture just before it, in a list of ours. The game draws
        // almost a whole frame in one command list, so this is the first place after the scene is done
        // (traced 2026-11-10: the screen PRESENT to render target, the 1920x1080 R11G11B10 scene and the
        // RGBA8 UI layer read, the screen back to PRESENT, all in one batch of one list).
        // A list of the batch the shader was drawn on itself (draw_inside): this frame has it.
        for (UINT i = 0; i < count && !s.drawn; ++i) {
            auto* const list = static_cast<ID3D12GraphicsCommandList*>(lists[i]);
            const auto found = s.notes.find(list);
            if (found == s.notes.end() || !found->second.drawn_inside ||
                !s.inside.holds(found->second.inside_slot, list, found->second.inside_recording))
                continue;
            s.drawn = true;
            s.tried = true;
            s.why = nullptr;
            ++s.outcomes["drawn inside the game's list"];
            if (s.finished_said < 12) {
                ++s.finished_said;
                logging::printf(logging::Level::info, logging::Channel::graphics,
                                "World shader: drawn inside the game's list (frame %llu): it finished the picture on the list that drew it.",
                                static_cast<unsigned long long>(s.active_frames));
            }
        }
        const Notes* composite{};
        bool to_screen = false; // a list of the batch takes the screen to a render target
        for (UINT i = 0; i < count && !composite; ++i) {
            const auto found = s.notes.find(static_cast<ID3D12GraphicsCommandList*>(lists[i]));
            if (found == s.notes.end() || !found->second.composite) continue;
            to_screen = true;
            // The picture the screen's list finished: one the screen takes (the game takes turns with two), kept for
            // draw_inside's choice.
            if (const auto final_picture = found->second.final_picture) {
                const auto known = std::find(s.finals.begin(), s.finals.end(), final_picture);
                if (known != s.finals.end()) {
                    s.finals_frame[static_cast<std::size_t>(known - s.finals.begin())] = s.frame;
                } else {
                    s.finals[s.finals_next] = final_picture;
                    s.finals_frame[s.finals_next] = s.frame;
                    s.finals_next = (s.finals_next + 1) % s.finals.size();
                }
            }
            if (found->second.final_picture) composite = &found->second;
        }
        // The screen's batch without the finished picture's barrier on it: on some frames the game moves the picture
        // to being read in an earlier batch of its own, and the shader went without that frame (a blink, 8 frames in
        // 600 at times, 2026-11-16). The picture an earlier batch of this frame finished is the one, in the state
        // that batch left it in.
        const bool finished_before = !composite && to_screen && s.finished_frame == s.frame && s.finished_picture;
        // And with no finished picture seen at all this frame (8 frames in the first 600 after the shader came on,
        // 2026-11-16): the picture of the kind locked onto, drawn into this frame, in the state the lists so far left it.
        const bool locked_written = !composite && !finished_before && to_screen && s.locked && s.written_frame == s.frame && s.colour &&
                                    s.colour_state_known;
        // Nothing until the world's picture is chosen (30 frames, locked), for at most 120 frames once: drawn into
        // whatever came first, the shader came on and went off again for a few frames as it settled. (Where it never
        // locks, it draws as before after that.)
        if ((composite || finished_before || locked_written) && !s.drawn && !s.locked && s.unlocked_waited < 120) {
            ++s.unlocked_waited;
            s.tried = true;
            s.why = "the world's picture not chosen yet";
        } else if ((composite || finished_before || locked_written) && !s.drawn) {
            s.tried = true;
            ID3D12Resource* const last_written = s.colour; // the picture of the kind locked onto drawn into last (for the log)
            if (!locked_written) {
                s.colour = composite ? composite->final_picture : s.finished_picture;
                s.colour_state = composite ? composite->final_before : s.finished_state;
                s.colour_state_known = true;
            }
            const DXGI_FORMAT final_format = composite ? composite->final_format : finished_before ? s.finished_format : s.colour_format;
            if (s.chosen_format == DXGI_FORMAT_UNKNOWN) s.chosen_format = final_format;
            s.colour_format = s.chosen_format;
            if (finished_before) {
                ++s.outcomes["the picture finished in an earlier batch"];
                if (s.finished_said < 12) {
                    ++s.finished_said;
                    logging::printf(logging::Level::info, logging::Channel::graphics,
                                    "World shader: the picture finished in an earlier batch (frame %llu): %u of the kind locked onto finished on "
                                    "that list; drawn into the last of them (%p, state 0x%x), the first finished was %p, the last written %p; "
                                    "not drawn inside that list: %s.",
                                    static_cast<unsigned long long>(s.active_frames), s.finished_count, static_cast<void*>(s.finished_picture),
                                    static_cast<unsigned>(s.finished_state), static_cast<void*>(s.finished_first), static_cast<void*>(last_written),
                                    s.finished_why ? s.finished_why : "not looked at");
                }
            }
            if (locked_written) ++s.outcomes["the locked picture, none finished seen"];
            s.why = s.unsafe ? "a split or aliasing barrier, or another queue" : s.depth_elsewhere ? "the depth moved on another queue"
                  : final_format != s.chosen_format ? "the final picture in another format" : nullptr;
            const bool drew = !s.why && record_shader(s);
            if (drew) {
                s.drawn = true;
                ID3D12CommandList* ours[] = {s.list.Get()};
                original(queue, 1, ours);
                queue->Signal(s.fence.Get(), ++s.fence_value);
                s.allocator_fence[(s.next_allocator + s.allocators.size() - 1) % s.allocators.size()] = s.fence_value;
                if (!s.said_drawn) {
                    s.said_drawn = true;
                    logging::printf(logging::Level::info, logging::Channel::graphics,
                                    "World shader: drawn into the finished scene (format %u) just before the game puts it on the screen with its UI.",
                                    static_cast<unsigned>(s.colour_format));
                }
            }
        }
        bool depth_finished = false, scene_finished = false, scene_aliased = false;
        detail::BatchReuse depth_batch; // (depth_reuse.h)
        std::uint64_t depth_frame = 0; // the frame of the view the depth was drawn with (the last list's to move it)
        for (UINT i = 0; i < count; ++i) {
            const auto found = s.notes.find(static_cast<ID3D12GraphicsCommandList*>(lists[i]));
            if (found == s.notes.end()) continue;
            const auto& n = found->second;
            depth_batch.add(n.depth_reuse); // (its depth's memory reused after it was finished in this batch, or not)
            if (n.depth_state_known) {
                s.depth_state_known = true;
                s.depth_state = n.depth_state;
                depth_finished = true; // copied once this batch has run, if it is readable now
                depth_frame = n.depth_frame;
            }
            if (n.stencil_state_known) {
                s.stencil_state_known = true;
                s.stencil_state = n.stencil_state;
            }
            // The scene's depth's memory reused after it was finished in this batch: finished on an earlier list and any
            // aliasing that can reach it on this one, or both on this one in that order.
            if ((scene_finished && n.scene_aliasing) || n.scene_aliased_after) scene_aliased = true;
            if (n.scene_stencil_known) {
                s.scene_stencil_known = true;
                s.scene_stencil_state = n.scene_stencil_state;
                // Copied once this batch has run, if it left the plane readable (finished); moved to be written (each
                // frame's start) it is not, and that is no reason to say it was not copied.
                if ((n.scene_stencil_state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                    !(n.scene_stencil_state & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS)))
                    scene_finished = true;
            }
            if (n.scene_unsafe) s.scene_unsafe = true;
            if (n.unsafe) s.unsafe = true;
            // A finished picture on a list that is not the screen's: kept for the screen's batch, if it comes later.
            // The last of the kind locked onto it finished, else the first of any (before one is locked).
            if (n.final_picture && !n.composite) {
                s.finished_frame = s.frame;
                s.finished_picture = n.last_picture ? n.last_picture : n.final_picture;
                s.finished_state = n.last_picture ? n.last_after : n.final_after;
                s.finished_format = n.last_picture ? n.last_format : n.final_format;
                s.finished_count = n.finished_count;
                s.finished_first = n.final_picture;
                s.finished_why = n.drawn_inside ? "drawn inside it" : n.inside_why ? n.inside_why : "not looked at";
            }
            // A picture counts only once the world's depth is done and readable: one written before
            // that is not the lit world (the game writes one then, and the shader could never read the
            // depth at its moment, 2026-11-10). The last one written after it is kept for the vote.
            const bool depth_done = s.depth_state_known && (s.depth_state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                                    !(s.depth_state & D3D12_RESOURCE_STATE_DEPTH_WRITE);
            if (n.last_written && depth_done) s.frame_last = n.last_written;
            if (s.locked && n.last_written == s.locked) s.locked_seen = true;
            if (n.world) {
                s.colour = n.colour;
                s.pending = !s.drawn;
                if (s.locked) s.written_frame = s.frame;
            }
            if (n.colour_state_known && n.colour && n.colour == s.colour) {
                s.colour_state_known = true;
                s.colour_state = n.colour_state;
            }
            s.notes.erase(found);
        }
        forward();
        // The scene's own stencil first, as soon as the batch that finished it has gone (snapshot_scene_stencil); not from one
        // that reused its memory after it was finished (the last copy stands).
        if (scene_finished && scene_aliased) {
            std::lock_guard again(s.mutex);
            ++s.outcomes["the scene's stencil not copied: its memory reused after it was finished"];
        } else if (scene_finished) {
            std::lock_guard again(s.mutex);
            if (s.queue == queue && active.load(std::memory_order_relaxed)) {
                if (!s.said_scene_batch && s.scene_depth) {
                    s.said_scene_batch = true;
                    logging::write(logging::Level::info, logging::Channel::graphics,
                                   depth_finished ? "World shader: the scene's own depth is finished in the same batch as the world's; its stencil is copied after it."
                                                  : "World shader: the scene's own depth is finished in a batch before the world's; its stencil is copied straight after it.");
                }
                (void)snapshot_scene_stencil(s, queue, original);
            }
        }
        // Not copied from a batch that reused its memory after it was finished: the last copy stands (as for a frame where it
        // is not readable).
        if (depth_finished && depth_batch.reused) {
            std::lock_guard again(s.mutex);
            ++s.outcomes["the depth not copied: its memory reused after it was finished"];
        } else if (depth_finished) {
            std::lock_guard again(s.mutex);
            if (s.queue == queue && active.load(std::memory_order_relaxed))
                (void)snapshot_depth(s, queue, original, depth_frame);
        }
    } catch (...) {
        if (!forwarded) original(queue, count, lists);
    }
}

// ---- drawing ----------------------------------------------------------------------------------------
void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to,
                UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
    if (from == to) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = subresource;
    barrier.Transition.StateBefore = from;
    barrier.Transition.StateAfter = to;
    list->ResourceBarrier(1, &barrier); // our own list: the hook passes it on (it is not the game's)
}

// ReSkate's own shaders beside the plugin's: the full-screen triangle (DXBC; the DXIL build of it is
// screen_shader_vs_dxil.h), the depth's copy (ps_depth), and the near distance's measurements (ps_measure).
constexpr const char* builtin_source = R"hlsl(
cbuffer ReSkateWorld : register(b0) {
    float4 right_focal; float4 up_width; float4 back_height; float4 eye_near;
    float4 last_right; float4 last_up; float4 last_back; float4 last_eye;
    float4 anchor; float4 clock; float4 values[12]; float4 light; float4 view; float4 reskate_display; float4 scene;
};
Texture2D<float4> picture : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<uint2> stencil : register(t4); // (the game's own stencil plane here: its stencil in .g)
Texture3D<float4> reskate_shown_table : register(t12);
Texture3D<float4> reskate_unshown_table : register(t13);
SamplerState reskate_linear : register(s0);
struct Interpolated { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Interpolated vs_main(uint id : SV_VertexID) {
    Interpolated o;
    const float2 p = float2((id << 1) & 2, id & 2);
    o.position = float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = p;
    return o;
}
// The game's depth into ours (t1 is the game's own here).
float ps_depth(Interpolated input) : SV_Target { return depth.Load(int3(int2(input.position.xy), 0)); }
// And its stencil into ours (t4 is the game's own here), each pixel of ours from the one under it in the game's: the same
// pixel where the two are one size, and a pixel of the scene's smaller depth with an upscaler (Shared::scene_depth).
uint ps_stencil(Interpolated input) : SV_Target {
    uint w, h;
    stencil.GetDimensions(w, h);
    const int2 at = min(int2(input.uv * float2(w, h)), int2(w, h) - 1);
    return stencil.Load(int3(at, 0)).g;
}
// One of the picture's mips from the one above it (t0, that mip alone): each pixel the average of the four under it (of
// a side with an odd number of pixels, the last row or column is left out, as a mip chain of boxes has it).
float4 ps_down(Interpolated input) : SV_Target {
    const int2 p = int2(input.position.xy) * 2;
    return 0.25 * (picture.Load(int3(p, 0)) + picture.Load(int3(p + int2(1, 0), 0)) + picture.Load(int3(p + int2(0, 1), 0)) +
                   picture.Load(int3(p + int2(1, 1), 0)));
}
// The game's picture (t0, the raw block) into our copy as it is, where the copy is another format than the picture's.
float4 ps_copy(Interpolated input) : SV_Target { return picture.Load(int3(int2(input.position.xy), 0)); }
// The body's coordinates: the skeleton's vertices placed on the screen by the CPU (clip space), each with where it is in
// the rest pose.
// the rest pose and its body (w: 1 + skater_body.h's, the same for a whole triangle), and the camera's ray to it in the rest
// pose for each metre along the view, with how far along the view it is (t6).
struct BodyVertex { float4 clip : POSITION; float4 rest : TEXCOORD0; float4 ray : TEXCOORD1; };
struct BodyPixel {
    float4 position : SV_Position;
    float3 rest : TEXCOORD0;
    nointerpolation float part : TEXCOORD1;
    float4 ray : TEXCOORD2;
};
BodyPixel vs_body(BodyVertex input) {
    BodyPixel o;
    o.position = input.clip;
    o.rest = input.rest.xyz;
    o.part = input.rest.w;
    o.ray = input.ray;
    return o;
}
struct BodyOut { float4 rest : SV_Target0; float4 ray : SV_Target1; };
BodyOut ps_body(BodyPixel input) {
    BodyOut o;
    o.rest = float4(input.rest, input.part);
    o.ray = input.ray;
    return o;
}
float depth_at(int2 p) {
    p = clamp(p, int2(0, 0), int2(up_width.w, back_height.w) - 1);
    return depth.Load(int3(p, 0));
}
// The near distance the depth is over, at a point the anchor's column goes through: the point's distance along the
// view, times the depth drawn where it shows on screen (depth = near / distance), its surface taken as 0.1 m nearer
// than its middle; 0 off screen.
float measure_at(float3 target) {
    const float3 to = target - eye_near.xyz;
    const float along_view = dot(to, -back_height.xyz);
    if (along_view < 0.3) return 0;
    const float2 at = float2(up_width.w * 0.5 + dot(to, right_focal.xyz) * right_focal.w / along_view,
                             back_height.w * 0.5 - dot(to, up_width.xyz) * right_focal.w / along_view);
    if (any(at < 0) || at.x >= up_width.w || at.y >= back_height.w) return 0;
    const float there = depth_at(int2(at));
    return there > 0 ? (along_view - 0.1) * there : 0;
}
// 32 points up the anchor (a skater standing: from a little under their place to over their head), a few centimetres
// either side of its middle. Those on the anchor agree; those that miss it show something further away. The CPU keeps
// the biggest group that agrees.
float ps_measure(Interpolated input) : SV_Target {
    const uint k = (uint)input.position.x;
    // Past the near distance's: the picture's brightness, at a grid of 8 by 4 points; a point on the open sky given as
    // its brightness made negative, so the CPU can keep the sky's apart (the same whichever way the camera looks). With
    // everything past 120 m counted too, the mix of sky and fogged buildings changed as the camera turned (2026-11-16).
    if (k >= 32u) {
        const uint g = k - 32u;
        const int2 at = int2((float(g % 8u) + 0.5) / 8.0 * up_width.w, (float(g / 8u) + 0.5) / 4.0 * back_height.w);
        const float lum = dot(picture.Load(int3(at, 0)).rgb, float3(0.2126, 0.7152, 0.0722));
        const float d = depth_at(at);
        return !(d > 0) ? -max(lum, 1e-6) : lum;
    }
    if (anchor.w < 0.5) return 0;
    // Not with the camera looking steeply down (or up) the column: its points then lie over each other on screen, on the
    // skater's head and shoulders, nearer than themselves, and enough of them agreed on a near distance too short to be
    // held (a dark ball before the camera as it panned down, until it was learnt again, 2026-11-16).
    if (abs(back_height.y) > 0.6) return 0;
    const float side = (k < 16u ? -0.06 : 0.06);
    return measure_at(anchor.xyz + float3(0, -0.4 + (k % 16u) * 0.13, 0) + right_focal.xyz * side);
}
)hlsl";

// A copy a layer reads as t0 (write_part_views, prepare_copy): the world's picture's (Shared::picture) or a replay export's
// video frame's (Shared::frame_copy); and the picture it is made from (the raw block's t0).
struct CopyOf {
    ID3D12Resource* copy{};
    D3D12_RESOURCE_DESC desc{};
    UINT mips{1};
    DXGI_FORMAT format{};
    ID3D12Resource* raw{};
    DXGI_FORMAT raw_format{};
};
CopyOf picture_copy(Shared& s, ID3D12Resource* raw) { return {s.picture.Get(), s.picture_desc, s.picture_mips, s.picture_format, raw, s.colour_format}; }
// A plugin's pictures' views (t7 to t10), from `first` on: each one on the GPU whose upload has run, else an empty view
// (the shader reads 0 there). Under the mutex.
void write_image_views(Shared& s, const std::string* owner, D3D12_CPU_DESCRIPTOR_HANDLE first, UINT step) {
    const UINT64 done = s.fence ? s.fence->GetCompletedValue() : 0;
    const auto found = owner ? s.images.find(*owner) : s.images.end();
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    for (std::size_t i = 0; i < image_count; ++i, first.ptr += step) {
        ID3D12Resource* texture = nullptr;
        if (found != s.images.end()) {
            const auto& g = found->second[i];
            if (g.texture && g.ready <= done) texture = g.texture.Get();
        }
        s.device->CreateShaderResourceView(texture, &view, first);
    }
}
// Whether the display mapping's tables are on the GPU (reskate_display.y). Under the mutex.
bool tables_ready(Shared& s) {
    const UINT64 done = s.fence ? s.fence->GetCompletedValue() : 0;
    for (const auto& t : s.tables)
        if (!t.texture || t.ready > done) return false;
    return true;
}
// The display mapping's tables' views (t11, t12), from `first` on: empty until their upload has run.
void write_table_views(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE first, UINT step) {
    const bool ready = tables_ready(s);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture3D.MipLevels = 1;
    for (std::size_t i = 0; i < table_views; ++i, first.ptr += step)
        s.device->CreateShaderResourceView(ready ? s.tables[i].texture.Get() : nullptr, &view, first);
}
void create_stencil_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view);
void create_body_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view);
void create_body_ray_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view);
// One block of views (block_views of them, from `first`): `t0` with `t0_mips` of its mips as t0, our copies of the depth (t1)
// and the stencil (t4), the body's coordinates and its ray (t5, t6), `owner`'s pictures (t7 to t10; none: empty views) and
// the display mapping's tables (t11, t12). Under both locks.
void write_block(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE first, UINT step, ID3D12Resource* t0, DXGI_FORMAT t0_format, UINT t0_mips, const std::string* owner) {
    auto view = first;
    D3D12_SHADER_RESOURCE_VIEW_DESC picture_view{};
    picture_view.Format = t0_format;
    picture_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    picture_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    picture_view.Texture2D.MipLevels = t0_mips;
    s.device->CreateShaderResourceView(t0, &picture_view, view);
    view.ptr += step;
    D3D12_SHADER_RESOURCE_VIEW_DESC depth_view{};
    depth_view.Format = depth_copy_format;
    depth_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depth_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depth_view.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(s.depth_copy.Get(), &depth_view, view);
    view.ptr += step;
    create_stencil_view(s, view);
    view.ptr += step;
    create_body_view(s, view);
    view.ptr += step;
    create_body_ray_view(s, view);
    view.ptr += step;
    write_image_views(s, owner, view, step);
    view.ptr += SIZE_T{step} * image_count;
    write_table_views(s, view, step);
}
struct Drawn;
const Shader* layer_of(const Drawn& drawn, std::size_t i);
// A part's views (an allocator's, or a draw inside a game's list's), from `first` on: each of the copy's mips alone
// (make_mips reads one as t0; past its last, empty views), the raw block (the picture the copy is made from as t0: ps_shown,
// ps_frame and ps_copy read it there), then a block for each layer drawn: the copy as t0 with all its mips when that layer
// asked for them (the first alone otherwise: one that did not ask samples no other), and that layer's own pictures. Past
// the layers drawn, the first's again (valid views, never read). Under both locks.
void write_part_views(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE first, UINT step, const CopyOf& c, const Drawn& drawn) {
    auto view = first;
    D3D12_SHADER_RESOURCE_VIEW_DESC one{};
    one.Format = c.format;
    one.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    one.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    one.Texture2D.MipLevels = 1;
    for (UINT mip = 0; mip < most_mips; ++mip, view.ptr += step) {
        one.Texture2D.MostDetailedMip = mip < c.mips ? mip : 0;
        s.device->CreateShaderResourceView(mip < c.mips ? c.copy : nullptr, &one, view);
    }
    write_block(s, view, step, c.raw, c.raw_format, 1, nullptr);
    view.ptr += SIZE_T{step} * block_views;
    for (std::size_t i = 0; i < most_layers; ++i, view.ptr += SIZE_T{step} * block_views) {
        const Shader* sh = layer_of(drawn, i);
        write_block(s, view, step, c.copy, c.format, sh && sh->mips ? c.mips : 1, sh ? &sh->owner : nullptr);
    }
}

// The display mapping's tables put on the GPU (present, under the mutex): once, by the pictures' list, before any picture.
// False while that list is busy, or until they are up.
bool upload_tables(Shared& s) {
    if (s.tables_failed || (s.tables[0].texture && s.tables[1].texture)) return true;
    if (!s.device || !s.queue || !s.fence) return false;
    if (s.image_list_fence > s.fence->GetCompletedValue()) return false;
    namespace table = display_mapping;
    const std::array<int, table_views> sides{table::forward_size, table::inverse_size};
    const std::array<const std::uint16_t*, table_views> sources{table::forward, table::inverse};
    std::array<D3D12_RESOURCE_DESC, table_views> descs{};
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, table_views> layouts{};
    std::array<UINT, table_views> rows{};
    std::array<UINT64, table_views> row_bytes{}, sizes{};
    UINT64 offset = 0;
    for (std::size_t i = 0; i < table_views; ++i) {
        auto& d = descs[i];
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        d.Width = static_cast<UINT64>(sides[i]);
        d.Height = static_cast<UINT>(sides[i]);
        d.DepthOrArraySize = static_cast<UINT16>(sides[i]);
        d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
        d.SampleDesc.Count = 1;
        s.device->GetCopyableFootprints(&d, 0, 1, offset, &layouts[i], &rows[i], &row_bytes[i], &sizes[i]);
        offset = (layouts[i].Offset + sizes[i] + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~UINT64{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1};
    }
    D3D12_HEAP_PROPERTIES gpu{};
    gpu.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC b{};
    b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    b.Width = offset;
    b.Height = 1;
    b.DepthOrArraySize = 1;
    b.MipLevels = 1;
    b.SampleDesc.Count = 1;
    b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    std::array<ComPtr<ID3D12Resource>, table_views> textures;
    ComPtr<ID3D12Resource> staging;
    void* cpu{};
    bool made = SUCCEEDED(s.device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                            IID_PPV_ARGS(&staging))) &&
                SUCCEEDED(staging->Map(0, nullptr, &cpu)) && cpu;
    for (std::size_t i = 0; made && i < table_views; ++i)
        made = SUCCEEDED(s.device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &descs[i], D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                           IID_PPV_ARGS(&textures[i])));
    if (!made) {
        s.tables_failed = true;
        logging::write(logging::Level::warning, logging::Channel::graphics,
                       "World shader: the display mapping's tables could not be put on the GPU; reskate_shown uses a curve a channel.");
        return true;
    }
    for (std::size_t i = 0; i < table_views; ++i) {
        const std::size_t side = static_cast<std::size_t>(sides[i]), row = side * 4; // RGBA16: four values a texel
        for (std::size_t z = 0; z < side; ++z)
            for (std::size_t y = 0; y < rows[i]; ++y)
                std::memcpy(static_cast<std::uint8_t*>(cpu) + layouts[i].Offset + (z * rows[i] + y) * layouts[i].Footprint.RowPitch,
                            sources[i] + (z * side + y) * row, row * sizeof(std::uint16_t));
    }
    staging->Unmap(0, nullptr);
    if (!s.image_allocator &&
        (FAILED(s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.image_allocator))) ||
         FAILED(s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.image_allocator.Get(), nullptr, IID_PPV_ARGS(&s.image_list))) ||
         FAILED(s.image_list->Close()))) {
        s.image_allocator.Reset();
        s.image_list.Reset();
        return false;
    }
    if (FAILED(s.image_allocator->Reset()) || FAILED(s.image_list->Reset(s.image_allocator.Get(), nullptr))) return false;
    for (std::size_t i = 0; i < table_views; ++i) {
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = textures[i].Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = staging.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = layouts[i];
        s.image_list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        transition(s.image_list.Get(), textures[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    if (FAILED(s.image_list->Close())) return false;
    ID3D12CommandList* lists[] = {s.image_list.Get()};
    original_execute.load()(s.queue, 1, lists);
    s.queue->Signal(s.fence.Get(), ++s.fence_value);
    s.retiring.push_back({s.fence_value, staging});
    for (std::size_t i = 0; i < table_views; ++i) {
        s.tables[i].texture = std::move(textures[i]);
        s.tables[i].ready = s.fence_value;
        s.tables[i].version = 1;
    }
    s.image_list_fence = s.fence_value;
    return false; // (the list is busy with them this frame)
}

// The copy's mips (a layer with `mips`), each drawn from the one above by ps_down, on `list`: mip 0 is in
// PIXEL_SHADER_RESOURCE, the others in `upper` (COPY_DEST, or PIXEL_SHADER_RESOURCE when they were drawn before in this
// draw), and all of them are in PIXEL_SHADER_RESOURCE after. `part` is the part's first view on the GPU (write_part_views)
// and `constants` the layer's cbuffer (each pass binds every root argument its shaders read: one left unset is whatever the
// GPU finds there); `move_mip(subresource, from, to)` puts a barrier for one of the copy's mips on the list.
template <class MoveMip>
void make_mips(Shared& s, ID3D12GraphicsCommandList* list, const CopyOf& c, D3D12_GPU_DESCRIPTOR_HANDLE part, D3D12_GPU_VIRTUAL_ADDRESS constants,
               D3D12_RESOURCE_STATES upper, MoveMip&& move_mip) {
    if (c.mips < 2 || !s.down_pipeline) return;
    const UINT step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T{s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)} * mip_target;
    ID3D12DescriptorHeap* heaps[] = {s.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.root.Get());
    list->SetPipelineState(s.down_pipeline.Get());
    list->SetGraphicsRootConstantBufferView(0, constants);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (UINT mip = 1; mip < c.mips; ++mip) {
        const UINT w = std::max<UINT>(1, static_cast<UINT>(c.desc.Width >> mip)), h = std::max<UINT>(1, c.desc.Height >> mip);
        move_mip(mip, upper, D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_RENDER_TARGET_VIEW_DESC target_view{};
        target_view.Format = c.format;
        target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        target_view.Texture2D.MipSlice = mip;
        s.device->CreateRenderTargetView(c.copy, &target_view, target);
        auto table = part; // the mip above, alone, as t0
        table.ptr += UINT64{step} * (mip - 1);
        list->SetGraphicsRootDescriptorTable(1, table);
        list->SetGraphicsRootDescriptorTable(4, {part.ptr + UINT64{step} * memory_views_first}); // (a null view: every table is set)
        const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        const D3D12_RECT scissor{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->OMSetRenderTargets(1, &target, FALSE, nullptr);
        list->DrawInstanced(3, 1, 0, 0);
        move_mip(mip, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
}
// The picture the copy is made from, into the copy's first mip by `pipeline`: ps_shown (as the screen shows it), ps_frame
// (an export's frame, its sRGB undone) or ps_copy (as it is), its table the part's raw block and its constants the layer's
// (reskate_display says whether the tables are up). The picture is in PIXEL_SHADER_RESOURCE, the copy's first mip in
// RENDER_TARGET.
void draw_shown(Shared& s, ID3D12GraphicsCommandList* list, const CopyOf& c, D3D12_GPU_DESCRIPTOR_HANDLE part, D3D12_GPU_VIRTUAL_ADDRESS constants,
                ID3D12PipelineState* pipeline) {
    const UINT step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T{s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)} * mip_target;
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = c.format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    s.device->CreateRenderTargetView(c.copy, &target_view, target);
    auto table = part;
    table.ptr += UINT64{step} * raw_block;
    ID3D12DescriptorHeap* heaps[] = {s.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.root.Get());
    list->SetPipelineState(pipeline);
    list->SetGraphicsRootConstantBufferView(0, constants);
    list->SetGraphicsRootDescriptorTable(1, table);
    list->SetGraphicsRootDescriptorTable(4, {part.ptr + UINT64{step} * memory_views_first}); // (a null view: every table is set)
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(c.desc.Width), static_cast<float>(c.desc.Height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(c.desc.Width), static_cast<LONG>(c.desc.Height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}
// The picture into our copy as it is: the whole of it, or its first mip when the copy has mips (the same format: a copy).
void copy_picture(ID3D12GraphicsCommandList* list, const CopyOf& c, ID3D12Resource* from_picture) {
    if (c.mips < 2) {
        list->CopyResource(c.copy, from_picture);
        return;
    }
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = c.copy;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.SubresourceIndex = 0;
    from.pResource = from_picture;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = 0;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
}
// The copy as the layers are drawn (prepare_copy): the state of its first mip (COPY_DEST between draws), and whether its
// other mips were drawn in this draw (pixel shader resources from then until its end).
struct CopyRun {
    D3D12_RESOURCE_STATES mip0{D3D12_RESOURCE_STATE_COPY_DEST};
    bool upper_drawn{};
};
// `picture` (a render target) into the copy `c` for the layer `sh`, before it is drawn: through `shown_pipeline` (ps_shown;
// ps_frame for an export's frame) when it asked for the picture as shown, else as it is (a copy; by ps_copy where the copy
// is another format than the picture's), then the copy's mips when it asked for them. `constants` is the layer's cbuffer,
// `part` the part's first view on the GPU. The copy's first mip is a pixel shader resource after, and the picture a render
// target again.
template <class Move, class MoveMip>
void prepare_copy(Shared& s, ID3D12GraphicsCommandList* list, const CopyOf& c, CopyRun& run, const Shader& sh, ID3D12Resource* picture,
                  D3D12_GPU_VIRTUAL_ADDRESS constants, D3D12_GPU_DESCRIPTOR_HANDLE part, ID3D12PipelineState* shown_pipeline, Move&& move, MoveMip&& move_mip) {
    if (sh.shown || c.format != c.raw_format) {
        move(picture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        move_mip(0, run.mip0, D3D12_RESOURCE_STATE_RENDER_TARGET);
        draw_shown(s, list, c, part, constants, sh.shown ? shown_pipeline : s.copy_pipeline.Get());
        move_mip(0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        move(picture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    } else {
        move(picture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        move_mip(0, run.mip0, D3D12_RESOURCE_STATE_COPY_DEST);
        copy_picture(list, c, picture);
        move_mip(0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        move(picture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    run.mip0 = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (sh.mips && c.mips > 1) {
        make_mips(s, list, c, part, constants, run.upper_drawn ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_DEST, move_mip);
        run.upper_drawn = true;
    }
}
// After the layers: the copy back to COPY_DEST, all of it when its other mips were drawn (pixel shader resources then), else
// its first mip (the others never left COPY_DEST).
template <class Move, class MoveMip>
void finish_copy(const CopyOf& c, const CopyRun& run, Move&& move, MoveMip&& move_mip) {
    if (run.upper_drawn || c.mips < 2) move(c.copy, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    else move_mip(0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
}

// The plugins' pictures put on the GPU as they change (present, under the mutex), one a frame: each by our own list,
// submitted on the game's queue at once; a picture replaced stays until its new one is decoded, then goes as the GPU is
// done with it. A slot cleared lets its picture go, and so do all of a plugin's whose shader is off.
void upload_images(Shared& s) {
    if (!s.device || !s.queue || !s.fence) return;
    struct Wanted {
        std::shared_ptr<Image> image;
        Image::State state{};
        std::uint64_t version{};
        bool pixels{}; // it has its pixels (they go once they are on the GPU)
    };
    std::map<std::string, std::array<Wanted, image_count>, std::less<>> wanted_now;
    auto& a = asked();
    {
        std::lock_guard lock(a.mutex);
        for (const auto& sh : a.shaders) {
            auto& w = wanted_now[sh.owner];
            for (std::size_t i = 0; i < image_count; ++i)
                if (const auto& image = sh.images[i]) w[i] = {image, image->state, image->version, !image->rgba.empty()};
        }
    }
    // A picture whose pixels went once they were on the GPU, and whose GPU copy has gone since (release): decoded again from
    // its file, within the caps on new pictures (one refused now is asked again next frame), and put up once it is ready.
    for (auto& [owner, wants] : wanted_now) {
        const auto images = s.images.find(owner);
        for (std::size_t i = 0; i < image_count; ++i) {
            const auto& w = wants[i];
            if (!w.image || w.state != Image::State::ready || w.pixels || (images != s.images.end() && images->second[i].version == w.version)) continue;
            {
                std::lock_guard lock(a.mutex);
                if (w.image->state != Image::State::ready || !w.image->rgba.empty() || !a.image_starts.start(static_cast<double>(GetTickCount64())).empty())
                    continue;
                w.image->state = Image::State::decoding;
            }
            if (!decode_picture(w.image)) {
                std::lock_guard lock(a.mutex);
                a.image_starts.decoded();
                w.image->state = Image::State::ready; // (still without pixels: tried again next frame)
            }
        }
    }
    for (auto it = s.images.begin(); it != s.images.end();) {
        if (wanted_now.contains(it->first)) {
            ++it;
            continue;
        }
        for (auto& g : it->second) retire(s, g.texture); // (a draw inside a game's list not yet submitted may still read it)
        it = s.images.erase(it);
    }
    const UINT64 done = s.fence->GetCompletedValue();
    for (auto& [owner, wants] : wanted_now) {
        auto& images = s.images[owner];
        for (std::size_t i = 0; i < image_count; ++i) {
            auto& g = images[i];
            const auto& w = wants[i];
            if (!w.image || w.state == Image::State::failed) {
                retire(s, g.texture);
                g = {};
                continue;
            }
            if (w.state != Image::State::ready || !w.pixels || g.version == w.version) continue;
            if (s.image_list_fence > done) return; // the last upload still running: the next frame
            const auto& image = *w.image;
            D3D12_HEAP_PROPERTIES gpu{};
            gpu.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC t{};
            t.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            t.Width = image.width;
            t.Height = image.height;
            t.DepthOrArraySize = 1;
            t.MipLevels = 1;
            t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            t.SampleDesc.Count = 1;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            UINT rows{};
            UINT64 row_bytes{}, total{};
            s.device->GetCopyableFootprints(&t, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
            D3D12_HEAP_PROPERTIES upload{};
            upload.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC b{};
            b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            b.Width = total;
            b.Height = 1;
            b.DepthOrArraySize = 1;
            b.MipLevels = 1;
            b.SampleDesc.Count = 1;
            b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            ComPtr<ID3D12Resource> texture, staging;
            void* cpu{};
            if (FAILED(s.device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &t, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture))) ||
                FAILED(s.device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging))) ||
                FAILED(staging->Map(0, nullptr, &cpu)) || !cpu) {
                logging::printf(logging::Level::warning, logging::Channel::graphics, "World shader: the picture %s could not be put on the GPU.", image.name.c_str());
                g.version = w.version; // not tried again until it changes
                continue;
            }
            for (UINT row = 0; row < rows; ++row)
                std::memcpy(static_cast<std::uint8_t*>(cpu) + footprint.Offset + std::uint64_t{row} * footprint.Footprint.RowPitch,
                            image.rgba.data() + std::size_t{row} * image.width * 4, std::size_t{image.width} * 4);
            staging->Unmap(0, nullptr);
            {
                // Its pixels are in the staging buffer now: let go (up to 64 MB a picture), the file's bytes kept to decode
                // again should the GPU's copy go (the review, 2026-12-08).
                std::lock_guard lock(a.mutex);
                w.image->rgba.clear();
                w.image->rgba.shrink_to_fit();
            }
            if (!s.image_allocator &&
                (FAILED(s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.image_allocator))) ||
                 FAILED(s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.image_allocator.Get(), nullptr, IID_PPV_ARGS(&s.image_list))) ||
                 FAILED(s.image_list->Close()))) {
                s.image_allocator.Reset();
                s.image_list.Reset();
                return;
            }
            if (FAILED(s.image_allocator->Reset()) || FAILED(s.image_list->Reset(s.image_allocator.Get(), nullptr))) return;
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = texture.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.pResource = staging.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint = footprint;
            s.image_list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            transition(s.image_list.Get(), texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (FAILED(s.image_list->Close())) return;
            ID3D12CommandList* lists[] = {s.image_list.Get()};
            original_execute.load()(s.queue, 1, lists);
            s.queue->Signal(s.fence.Get(), ++s.fence_value);
            retire(s, g.texture);
            s.retiring.push_back({s.fence_value, staging});
            g.texture = std::move(texture);
            g.version = w.version;
            g.ready = s.fence_value;
            s.image_list_fence = s.fence_value;
            return;
        }
    }
}

bool build_root(Shared& s) {
    if (s.root) return true;
    std::array<D3D12_DESCRIPTOR_RANGE, 3> ranges{};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 2; // t0 the picture, t1 the depth
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    // t4 the stencil, t5 the body, t6 its ray, t7 to t10 the plugin's pictures, t11 and t12 the display mapping's tables,
    // after t0 and t1 (t2 and t3 are root views)
    ranges[1].NumDescriptors = 3; // t4 the stencil, t5 the body, t6 its ray, after t0 and t1 (t2 and t3 are root views)
    ranges[1].BaseShaderRegister = 4;
    ranges[1].OffsetInDescriptorsFromTableStart = 2;
    ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[2].NumDescriptors = static_cast<UINT>(image_count) + table_views; // t8 to t11 the pictures, t12 and t13 the tables
    ranges[2].BaseShaderRegister = 8;
    ranges[2].OffsetInDescriptorsFromTableStart = 5;
    // t7, each layer's memory: a table of its own, set for each layer (its view among the slot's memory_views_first on).
    D3D12_DESCRIPTOR_RANGE memory_range{};
    memory_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    memory_range.NumDescriptors = 1;
    memory_range.BaseShaderRegister = 7;
    std::array<D3D12_ROOT_PARAMETER, 5> parameters{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; // b0
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable.NumDescriptorRanges = static_cast<UINT>(ranges.size());
    parameters[1].DescriptorTable.pDescriptorRanges = ranges.data();
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; // t2: the plugin's data
    parameters[2].Descriptor.ShaderRegister = 2;
    parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; // t3: the ground heights
    parameters[3].Descriptor.ShaderRegister = 3;
    parameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[4].DescriptorTable.NumDescriptorRanges = 1;
    parameters[4].DescriptorTable.pDescriptorRanges = &memory_range;
    parameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    std::array<D3D12_STATIC_SAMPLER_DESC, 2> samplers{};
    for (UINT i = 0; i < samplers.size(); ++i) {
        auto& sampler = samplers[i];
        sampler.Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        sampler.MaxLOD = D3D12_FLOAT32_MAX; // (a layer's t0 has the copy's mips when it asked for them)
        sampler.ShaderRegister = i;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = static_cast<UINT>(parameters.size());
    description.pParameters = parameters.data();
    description.NumStaticSamplers = static_cast<UINT>(samplers.size());
    description.pStaticSamplers = samplers.data();
    description.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    ComPtr<ID3DBlob> blob, error;
    if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) || !blob ||
        FAILED(s.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s.root)))) {
        say_failed("their root signature could not be made.");
        return false;
    }
    return true;
}

// ReSkate's own shaders, compiled once on a thread of their own as soon as the hooks are in (small: well under a
// second). Until they are ready nothing is drawn.
struct Compiled {
    std::mutex mutex;
    std::map<std::string, ComPtr<ID3DBlob>> blobs; // entry -> its shader
    std::string error;
    std::atomic<int> state{}; // 0 not started, 1 compiling, 2 ready, 3 failed
};
Compiled& compiled() { static auto* value = new Compiled; return *value; }
// The game's picture as the screen shows it (a layer with `shown`): through the display mapping (world_shader.h
// display_functions, after the rest of builtin_source), as each value of it is.
constexpr const char* builtin_shown = R"hlsl(
float4 ps_shown(Interpolated input) : SV_Target { return float4(reskate_shown(picture.Load(int3(int2(input.position.xy), 0)).rgb), 1.0); }
// A replay export's video frame as the screen shows it, its sRGB undone (draw_frame).
float4 ps_frame(Interpolated input) : SV_Target { return float4(reskate_srgb_to_linear(picture.Load(int3(int2(input.position.xy), 0)).rgb), 1.0); }
)hlsl";
constexpr std::pair<const char*, const char*> builtin_entries[]{
    {"vs_main", "vs_5_0"}, {"ps_measure", "ps_5_0"}, {"ps_depth", "ps_5_0"}, {"ps_stencil", "ps_5_0"}, {"vs_body", "vs_5_0"},
    {"ps_body", "ps_5_0"}, {"ps_down", "ps_5_0"},    {"ps_copy", "ps_5_0"},  {"ps_shown", "ps_5_0"},   {"ps_frame", "ps_5_0"}};
void start_compiling() {
    auto& c = compiled();
    int idle = 0;
    if (!c.state.compare_exchange_strong(idle, 1)) return;
    try {
        std::thread([] {
            auto& done = compiled();
            std::map<std::string, ComPtr<ID3DBlob>> made;
            const std::string source = std::string(builtin_source) + display_functions + builtin_shown;
            for (const auto& [entry, target] : builtin_entries) {
                ComPtr<ID3DBlob> blob, error;
                if (FAILED(D3DCompile(source.data(), source.size(), "world_shader", nullptr, nullptr, entry, target, 0, 0, &blob, &error)) ||
                    !blob) {
                    std::lock_guard lock(done.mutex);
                    done.error = std::string(entry) + (error ? std::string(": ") + static_cast<const char*>(error->GetBufferPointer()) : "");
                    done.state.store(3);
                    return;
                }
                made[entry] = blob;
            }
            {
                std::lock_guard lock(done.mutex);
                done.blobs = std::move(made);
            }
            done.state.store(2);
        }).detach();
    } catch (...) {
        c.state.store(0);
    }
}
// A built-in entry's shader, once compiled. Null while compiling (s.why says so), or when it failed (said once).
ComPtr<ID3DBlob> builtin(Shared& s, const char* entry) {
    auto& c = compiled();
    start_compiling();
    const int state = c.state.load();
    if (state == 3) {
        std::lock_guard lock(c.mutex);
        say_failed("ReSkate's own shaders for them did not compile: " + c.error);
        return nullptr;
    }
    if (state != 2) {
        s.why = "ReSkate's shaders are still compiling";
        return nullptr;
    }
    std::lock_guard lock(c.mutex);
    return c.blobs[entry];
}

// A pipeline of one target in `format`.
ComPtr<ID3D12PipelineState> make_pipeline(Shared& s, D3D12_SHADER_BYTECODE vertex, D3D12_SHADER_BYTECODE pixel, DXGI_FORMAT format,
                                          DXGI_FORMAT second = DXGI_FORMAT_UNKNOWN) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
    description.pRootSignature = s.root.Get();
    description.VS = vertex;
    description.PS = pixel;
    description.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    description.SampleMask = UINT_MAX;
    description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    description.RasterizerState.DepthClipEnable = TRUE;
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    description.NumRenderTargets = second == DXGI_FORMAT_UNKNOWN ? 1 : 2; // (the second: a layer's memory)
    description.RTVFormats[1] = second;
    description.RTVFormats[0] = format;
    description.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pipeline;
    if (FAILED(s.device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&pipeline)))) return nullptr;
    return pipeline;
}
// A built-in pipeline (ps_depth, ps_measure, ps_down) of one target in `format`; `made_for`, when given, keeps the
// format it was made for, and it is made again for another.
bool build_single(Shared& s, const char* entry, DXGI_FORMAT format, ComPtr<ID3D12PipelineState>& pipeline, DXGI_FORMAT* made_for = nullptr) {
    if (pipeline && (!made_for || *made_for == format)) return true;
    retire(s, pipeline); // (a list in flight may still run the old one: kept until the GPU is past it, as textures are)
    pipeline.Reset();
    if (!build_root(s)) return false;
    const auto vertex = builtin(s, "vs_main"), pixel = builtin(s, entry);
    if (!vertex || !pixel) return false;
    pipeline = make_pipeline(s, {vertex->GetBufferPointer(), vertex->GetBufferSize()}, {pixel->GetBufferPointer(), pixel->GetBufferSize()}, format);
    if (!pipeline) {
        say_failed(std::string("their pipeline for ") + entry + " was refused.");
        return false;
    }
    if (made_for) *made_for = format;
    return true;
}
bool build_depth_pipeline(Shared& s) {
    return build_single(s, "ps_depth", depth_copy_format, s.depth_pipeline) && build_single(s, "ps_stencil", stencil_copy_format, s.stencil_pipeline);
}
// The plugin's shader's pipeline for the picture's format: null while ReSkate's are compiling, or when the driver
// refuses it (the program is refused then). Under asked()'s lock.
ID3D12PipelineState* plugin_pipeline(Shared& s, std::uint64_t key, Program& program, std::string_view name, DXGI_FORMAT format, bool memory) {
    if (const auto found = s.pipelines.find({key, format, memory}); found != s.pipelines.end()) return found->second.Get();
    if (!build_root(s)) return nullptr;
    D3D12_SHADER_BYTECODE vertex{screen_shader::vertex_dxil, sizeof(screen_shader::vertex_dxil)};
    ComPtr<ID3DBlob> dxbc;
    if (!program.dxil) {
        dxbc = builtin(s, "vs_main");
        if (!dxbc) return nullptr;
        vertex = {dxbc->GetBufferPointer(), dxbc->GetBufferSize()};
    }
    auto pipeline = make_pipeline(s, vertex, {program.code.data(), program.code.size()}, format, memory ? memory_format : DXGI_FORMAT_UNKNOWN);
    if (!pipeline) {
        refuse(program, name, "the driver refused it (its bindings, inputs or output are not a world shader's, or its DXIL is not signed)");
        return nullptr;
    }
    return s.pipelines.emplace(std::tuple{key, format, memory}, std::move(pipeline)).first->second.Get();
}
// Our own command list, its allocators, fence, heaps and the upload buffer: made once.
bool build_list(Shared& s) {
    if (!s.list) {
        for (auto& allocator : s.allocators)
            if (FAILED(s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) {
                say_failed("no command allocator.");
                return false;
            }
        if (FAILED(s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocators[0].Get(), nullptr, IID_PPV_ARGS(&s.list))) ||
            FAILED(s.list->Close()) || FAILED(s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.fence)))) {
            say_failed("no command list.");
            return false;
        }
        s.list->SetName(L"ReSkate world shader");
        our_list.store(s.list.Get());
        D3D12_HEAP_PROPERTIES upload{};
        upload.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC bytes{};
        bytes.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bytes.Width = upload_slice * (s.allocators.size() + inside_ring);
        bytes.Height = 1;
        bytes.DepthOrArraySize = 1;
        bytes.MipLevels = 1;
        bytes.SampleDesc.Count = 1;
        bytes.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* cpu{};
        if (FAILED(s.device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&s.upload))) ||
            FAILED(s.upload->Map(0, nullptr, &cpu)) || !cpu) {
            say_failed("no upload buffer.");
            return false;
        }
        s.upload_cpu = static_cast<std::uint8_t*>(cpu);
        D3D12_DESCRIPTOR_HEAP_DESC views{};
        views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        views.NumDescriptors = views_each * static_cast<UINT>(s.allocators.size() + inside_ring);
        views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        D3D12_DESCRIPTOR_HEAP_DESC targets{};
        targets.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        targets.NumDescriptors = target_count; // (mip_target and memory_targets_ours say what each is)
        if (FAILED(s.device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&s.views))) || FAILED(s.device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&s.targets)))) {
            say_failed("no descriptor heaps.");
            return false;
        }
        // The measurements' target, kept as a copy's source between frames, and where they are read.
        D3D12_HEAP_PROPERTIES gpu{};
        gpu.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC measured{};
        measured.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        measured.Width = measure_width;
        measured.Height = 1;
        measured.DepthOrArraySize = 1;
        measured.MipLevels = 1;
        measured.Format = DXGI_FORMAT_R32_FLOAT;
        measured.SampleDesc.Count = 1;
        measured.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES readback{};
        readback.Type = D3D12_HEAP_TYPE_READBACK;
        bytes.Width = measure_slice * measure_slots;
        void* read{};
        if (FAILED(s.device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &measured, D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr,
                                                     IID_PPV_ARGS(&s.measure))) ||
            FAILED(s.device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     IID_PPV_ARGS(&s.measure_readback))) ||
            FAILED(s.measure_readback->Map(0, nullptr, &read)) || !read) {
            say_failed("no buffer for its measurements.");
            return false;
        }
        s.measure_cpu = static_cast<const std::uint8_t*>(read);
    }
    // Timestamps for the shader's time on the GPU: none, and it is not drawn (it is not drawn unmeasured).
    if (!s.timer_heap && s.queue && SUCCEEDED(s.queue->GetTimestampFrequency(&s.timer_frequency)) && s.timer_frequency) {
        D3D12_QUERY_HEAP_DESC queries{};
        queries.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        queries.Count = static_cast<UINT>(stamp_count); // (shader_stamp, body_stamp, inside_stamp)
        D3D12_HEAP_PROPERTIES readback{};
        readback.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bytes{};
        bytes.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bytes.Width = stamp_count * sizeof(std::uint64_t);
        bytes.Height = 1, bytes.DepthOrArraySize = 1, bytes.MipLevels = 1, bytes.SampleDesc.Count = 1;
        bytes.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* read{};
        if (FAILED(s.device->CreateQueryHeap(&queries, IID_PPV_ARGS(&s.timer_heap))) ||
            FAILED(s.device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     IID_PPV_ARGS(&s.timer_readback))) ||
            FAILED(s.timer_readback->Map(0, nullptr, &read)) || !read) {
            s.timer_heap.Reset();
            s.timer_readback.Reset();
            say_failed("their time on the GPU cannot be measured, and they are not drawn unmeasured.");
            return false;
        } else {
            s.timer_cpu = static_cast<const std::uint64_t*>(read);
        }
    }
    return true;
}

// How many mips a picture of this size has, down to one pixel (at most most_mips).
UINT mips_for(UINT64 width, UINT height) {
    UINT mips = 1;
    for (UINT64 side = std::max<UINT64>(width, height); side > 1 && mips < most_mips; side /= 2) ++mips;
    return mips;
}
// Our own list, heaps, the picture's copy: made the first time, and the copy again when the picture changes size or
// format, or when the layers drawn ask for its mips, or for the picture as shown, or no longer do.
bool build_resources(Shared& s, const D3D12_RESOURCE_DESC& colour, bool mips, bool shown) {
    if (!build_list(s)) return false;
    const UINT levels = mips ? mips_for(colour.Width, colour.Height) : 1;
    // The copy as shown is 16-bit float (ps_shown draws it; ps_copy a layer's that is not shown); else the game's picture's
    // own format, copied as it is.
    const DXGI_FORMAT format = shown ? DXGI_FORMAT_R16G16B16A16_FLOAT : colour.Format;
    const DXGI_FORMAT view_format = shown ? DXGI_FORMAT_R16G16B16A16_FLOAT : s.colour_format;
    if (shown && (!build_single(s, "ps_shown", view_format, s.shown_pipeline) || !build_single(s, "ps_copy", view_format, s.copy_pipeline, &s.copy_format)))
        return false;
    if (levels > 1 && !build_single(s, "ps_down", view_format, s.down_pipeline, &s.down_format)) return false;
    if (!s.picture || s.picture_desc.Width != colour.Width || s.picture_desc.Height != colour.Height || s.picture_desc.Format != format ||
        s.picture_source != colour.Format || s.picture_mips != levels || s.picture_shown != shown) {
        retire(s, s.picture);
        s.picture.Reset();
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = colour.Width;
        desc.Height = colour.Height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = static_cast<UINT16>(levels);
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        if (levels > 1 || shown) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET; // its mips, or all of it, are drawn
        if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&s.picture)))) {
            say_failed("no copy of the world's picture could be made.");
            return false;
        }
        s.picture_desc = desc;
        s.picture_source = colour.Format;
        s.picture_mips = levels;
        s.picture_shown = shown;
        s.last_drawn_frame = ~std::uint64_t{0};
    }
    s.picture_format = view_format;
    return true;
}
// Whether this device lets a view read a typed resource in another format of its family.
bool casting_typed(ID3D12Device* device) {
    static const bool supported = [device] {
        D3D12_FEATURE_DATA_D3D12_OPTIONS3 options{};
        return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof(options))) &&
               options.CastingFullyTypedFormatSupported;
    }();
    return supported;
}

// The view format the game's depth is read through: its plane of depth as a float, or UNKNOWN.
DXGI_FORMAT depth_read_format(Shared& s, const D3D12_RESOURCE_DESC& d) {
    if (d.Format == DXGI_FORMAT_R32G8X24_TYPELESS) return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    if (d.Format == DXGI_FORMAT_R32_TYPELESS) return DXGI_FORMAT_R32_FLOAT;
    // A depth made in a typed depth format (the game's is D32_FLOAT_S8X24_UINT, and it reads it in
    // shaders itself), read through the same family's float format where the device allows it.
    if (casting_typed(s.device)) {
        if (d.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        if (d.Format == DXGI_FORMAT_D32_FLOAT) return DXGI_FORMAT_R32_FLOAT;
    }
    return DXGI_FORMAT_UNKNOWN;
}

// t4 of a world shader: our copy of the stencil.
void create_stencil_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view) {
    D3D12_SHADER_RESOURCE_VIEW_DESC stencil_view{};
    stencil_view.Format = stencil_copy_format;
    stencil_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    stencil_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    stencil_view.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(s.stencil_copy.Get(), &stencil_view, view);
}

// t5 of a world shader: the body's coordinates while the plugin's shader asked for them, else a view of nothing (zeros).
void create_body_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view) {
    D3D12_SHADER_RESOURCE_VIEW_DESC body_view{};
    body_view.Format = body_format;
    body_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    body_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    body_view.Texture2D.MipLevels = 1;
    const bool shown = body_wanted.load() && s.body_target && s.body_ray && !s.body_failed;
    s.device->CreateShaderResourceView(shown ? s.body_target.Get() : nullptr, &body_view, view);
}
// t6: the body's ray (as create_body_view).
void create_body_ray_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view) {
    D3D12_SHADER_RESOURCE_VIEW_DESC ray_view{};
    ray_view.Format = body_ray_format;
    ray_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ray_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ray_view.Texture2D.MipLevels = 1;
    const bool shown = body_wanted.load() && s.body_target && s.body_ray && !s.body_failed;
    s.device->CreateShaderResourceView(shown ? s.body_ray.Get() : nullptr, &ray_view, view);
}

// A layer's memory, the picture's size: made (both, cleared by its next draw) when it has none or the picture's size
// changed. Null when it cannot be made (said once): tried again 10 s on, or at another size.
Shared::Memory* prepare_memory(Shared& s, std::uint64_t id, UINT64 width, UINT height) {
    auto& m = s.memories.by_layer[id];
    if (m.memory[0] && m.memory[1] && m.width == width && m.height == height) return &m;
    const std::uint64_t now = GetTickCount64();
    if (m.failed_at && m.width == width && m.height == height && now - m.failed_at < 10000) return nullptr;
    for (auto& one : m.memory) {
        retire(s, one);
        one.Reset();
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = memory_format;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    for (auto& one : m.memory)
        if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                     IID_PPV_ARGS(&one)))) {
            m.memory[0].Reset(), m.memory[1].Reset();
            m.width = width, m.height = height;
            m.failed_at = now;
            if (!s.said_memory_failed) {
                s.said_memory_failed = true;
                logging::printf(logging::Level::warning, logging::Channel::graphics,
                                "World shader: a layer's memory (%llux%u) could not be made; that layer is not drawn until it can be.",
                                static_cast<unsigned long long>(width), height);
            }
            return nullptr;
        }
    m.width = width, m.height = height;
    m.failed_at = 0;
    m.fresh = true;
    m.next = 0;
    return &m;
}
// A layer's t7: its memory the draw reads (last frame's), else a view of nothing.
void create_memory_view(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view, const Shared::Memory* memory) {
    D3D12_SHADER_RESOURCE_VIEW_DESC memory_view{};
    memory_view.Format = memory_format;
    memory_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    memory_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    memory_view.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(memory ? memory->read().Get() : nullptr, &memory_view, view);
}
// Each layer's t7 in a slot's views from memory_views_first on (`view` there): theirs, and nothing for the rest.
void create_memory_views(Shared& s, D3D12_CPU_DESCRIPTOR_HANDLE view, const std::array<Shared::Memory*, most_layers>& memory) {
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (std::size_t i = 0; i < most_layers; ++i, view.ptr += view_step) create_memory_view(s, view, memory[i]);
}
// Before a layer's draw that keeps a memory: a new one cleared, and the one it writes made a target (its view in the RTV
// heap's slot `slot`, for the draw's second target). `move` the barrier, on whichever list the draw goes.
template <class Move> D3D12_CPU_DESCRIPTOR_HANDLE memory_begin(Shared& s, Shared::Memory& m, ID3D12GraphicsCommandList* list, UINT slot, Move&& move) {
    const UINT target_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = memory_format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    if (m.fresh) {
        auto cleared = s.targets->GetCPUDescriptorHandleForHeapStart();
        cleared.ptr += SIZE_T{target_step} * memory_target_cleared;
        constexpr float nothing[4]{};
        for (auto& one : m.memory) {
            s.device->CreateRenderTargetView(one.Get(), &target_view, cleared);
            move(one.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            list->ClearRenderTargetView(cleared, nothing, 0, nullptr);
            move(one.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        m.fresh = false;
    }
    auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T{target_step} * slot;
    auto* const written = m.written().Get();
    s.device->CreateRenderTargetView(written, &target_view, target);
    move(written, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    return target;
}
// After it: the one written read from now on, and the other written next.
template <class Move> void memory_end(Shared::Memory& m, Move&& move) {
    move(m.written().Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    m.drawn();
}

// The body pass's own parts, made once (the target and its depth again for another size). False when they cannot be
// made: said once, and t5 stays empty; the rest of the world shader goes on.
bool build_body(Shared& s, UINT64 width, UINT height) {
    if (s.body_failed) return false;
    const auto fail = [&](const char* why) {
        s.body_failed = true;
        logging::printf(logging::Level::warning, logging::Channel::graphics, "World shader: no body coordinates (t5): %s", why);
        return false;
    };
    if (!s.body_root) {
        D3D12_ROOT_SIGNATURE_DESC description{};
        description.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> blob, error;
        if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) || !blob ||
            FAILED(s.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s.body_root))))
            return fail("its root signature could not be made");
    }
    if (!s.body_pipeline) {
        const auto vertex = builtin(s, "vs_body"), pixel = builtin(s, "ps_body");
        if (!vertex || !pixel) return false; // (still compiling, or said)
        const D3D12_INPUT_ELEMENT_DESC inputs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
        description.pRootSignature = s.body_root.Get();
        description.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        description.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        description.InputLayout = {inputs, 3};
        description.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        description.BlendState.RenderTarget[1].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        description.SampleMask = UINT_MAX;
        description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        description.RasterizerState.DepthClipEnable = TRUE;
        // Reversed, as the game's: the nearer the bigger, cleared to 0.
        description.DepthStencilState.DepthEnable = TRUE;
        description.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        description.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
        description.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        description.NumRenderTargets = 2;
        description.RTVFormats[0] = body_format;
        description.RTVFormats[1] = body_ray_format;
        description.SampleDesc.Count = 1;
        if (FAILED(s.device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&s.body_pipeline)))) return fail("its pipeline was refused");
    }
    if (!s.body_depth_view) {
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        heap.NumDescriptors = 1;
        if (FAILED(s.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&s.body_depth_view)))) return fail("no depth view heap");
    }
    if (!s.body_target || !s.body_ray || s.body_target->GetDesc().Width != width || s.body_target->GetDesc().Height != height) {
        retire(s, s.body_target);
        retire(s, s.body_ray);
        retire(s, s.body_depth);
        s.body_target.Reset();
        s.body_ray.Reset();
        s.body_depth.Reset();
        D3D12_HEAP_PROPERTIES gpu{};
        gpu.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = body_format;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE nothing{};
        nothing.Format = body_format;
        if (FAILED(s.device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &nothing,
                                                     IID_PPV_ARGS(&s.body_target))))
            return fail("no target could be made");
        desc.Format = body_ray_format;
        nothing.Format = body_ray_format;
        if (FAILED(s.device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &nothing,
                                                     IID_PPV_ARGS(&s.body_ray))))
            return fail("no target for its ray could be made");
        desc.Format = DXGI_FORMAT_D32_FLOAT;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        nothing.Format = DXGI_FORMAT_D32_FLOAT;
        nothing.DepthStencil.Depth = 0.0f;
        if (FAILED(s.device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &nothing,
                                                     IID_PPV_ARGS(&s.body_depth))))
            return fail("no depth could be made");
        D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{};
        depth_view.Format = DXGI_FORMAT_D32_FLOAT;
        depth_view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        s.device->CreateDepthStencilView(s.body_depth.Get(), &depth_view, s.body_depth_view->GetCPUDescriptorHandleForHeapStart());
        s.body_cleared = false;
    }
    return true;
}

// Upload-heap buffer of `bytes`, mapped into `cpu`.
bool upload_buffer(Shared& s, UINT64 bytes, ComPtr<ID3D12Resource>& buffer, std::uint8_t** cpu) {
    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* mapped{};
    if (FAILED(s.device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer))) ||
        FAILED(buffer->Map(0, nullptr, &mapped)) || !mapped)
        return false;
    *cpu = static_cast<std::uint8_t*>(mapped);
    return true;
}

// On our list, in snapshot_depth (this allocator's part `at`): the local skater's skeleton as the renderer last drew them,
// posed by that picture's skinning and seen by its camera (the x-ray's, xray::latest), each vertex grown by body_reach
// along its normal so the bones take in the body and the clothes over them, drawn into the body's target with where each
// is in the rest pose; the front-most where they overlap (an arm before the chest). Nothing to draw (no picture of the
// skater, not asked for): the target cleared once.
void draw_body(Shared& s, ID3D12GraphicsCommandList* list, std::size_t at, UINT64 width, UINT height, const detail::DepthView& seen) {
    // Only for a shader that asked for it, on and ready: once none is (cleared, their plugins gone, or refused: they did not
    // compile, the driver turned them down, they went over the GPU's budget), the pass stops and it releases its x-ray
    // request (review, 2026-12-02); while they compile, nothing is drawn yet.
    bool ready = false;
    {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        bool alive = false;
        for (const auto& sh : a.shaders) {
            if (!sh.body || !sh.placed || !live(a, sh)) continue;
            alive = true;
            ready = ready || a.programs.find(sh.key)->second->state == Program::State::ready;
        }
        if (body_wanted.load() && !alive && body_wanted.exchange(false)) xray::prepare("world shader", false);
    }
    if (!ready || !body_wanted.load()) s.body_ms = 0;
    if ((!ready || !body_wanted.load()) && (s.body_cleared || !s.body_target)) return;
    if (!build_body(s, width, height)) return;
    static xray::Pose pose; // (under the lock: one at a time; reused frame to frame)
    bool drawing = ready && body_wanted.load() && xray::latest(pose);
    const auto* mesh = drawing ? pose.mesh.get() : nullptr;
    const std::size_t count = mesh ? mesh->vertices.size() : 0;
    // Drawn with the view this depth copy was drawn with (`seen`), as the shader finds the world with it: the pose's own
    // camera can be up to 250 ms old (the x-ray's freshness), older than this depth. None known: not drawn.
    drawing = drawing && seen.camera_known && count > 0 && pose.positions.size() == count && pose.normals.size() == count &&
              mesh->triangles.size() >= 3 && pose.skin.size() >= mesh->bone_count;
    if (drawing && s.body_mesh != mesh) {
        // The skeleton's triangles (once a mesh), and room for its vertices in each allocator's part.
        retire(s, s.body_indices);
        retire(s, s.body_vertices);
        s.body_indices.Reset(), s.body_vertices.Reset();
        s.body_vertices_cpu = nullptr;
        s.body_mesh = nullptr;
        std::uint8_t* indices{};
        const UINT64 index_bytes = mesh->triangles.size() * sizeof(std::uint32_t);
        s.body_slice = (count * body_vertex_bytes + 255) / 256 * 256;
        if (!upload_buffer(s, index_bytes, s.body_indices, &indices) ||
            !upload_buffer(s, s.body_slice * s.allocators.size(), s.body_vertices, &s.body_vertices_cpu)) {
            s.body_failed = true;
            logging::printf(logging::Level::warning, logging::Channel::graphics, "World shader: no body coordinates (t5): no buffers for the skeleton");
            return;
        }
        std::memcpy(indices, mesh->triangles.data(), index_bytes);
        s.body_index_count = static_cast<UINT>(mesh->triangles.size() / 3 * 3);
        s.body_mesh = mesh;
    }
    if (drawing) {
        const auto& m = seen.picture.camera; // right, up, back, eye: three a row
        const std::array<float, 3> right{m[0], m[1], m[2]}, up{m[3], m[4], m[5]}, back{m[6], m[7], m[8]}, origin{m[9], m[10], m[11]};
        const float focal = seen.picture.focal;
        const float half_w = static_cast<float>(width) * 0.5f, half_h = static_cast<float>(height) * 0.5f;
        auto* out = reinterpret_cast<float*>(s.body_vertices_cpu + s.body_slice * at);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& p = pose.positions[i];
            const auto& n = pose.normals[i];
            const auto& rest = mesh->vertices[i];
            const std::array<float, 3> grown{p[0] + n[0] * body_reach - origin[0], p[1] + n[1] * body_reach - origin[1], p[2] + n[2] * body_reach - origin[2]};
            const float along = -(grown[0] * back[0] + grown[1] * back[1] + grown[2] * back[2]);
            // Clip space: x and y as the screen (the x-ray's projection), w how far along the view, and z a fixed near
            // distance, so z / w is the reversed depth (nearer, bigger) the target's depth keeps the front-most by.
            out[0] = (grown[0] * right[0] + grown[1] * right[1] + grown[2] * right[2]) * focal / half_w;
            out[1] = (grown[0] * up[0] + grown[1] * up[1] + grown[2] * up[2]) * focal / half_h;
            out[2] = 0.05f;
            out[3] = along;
            out[4] = rest.position[0] + rest.normal[0] * body_reach;
            out[5] = rest.position[1] + rest.normal[1] * body_reach;
            out[6] = rest.position[2] + rest.normal[2] * body_reach;
            out[7] = 1.0f + (i < mesh->parts.size() ? static_cast<float>(mesh->parts[i]) : 0.0f);
            // The camera's ray to it, in the rest pose, for each metre along the view: back through the vertex's skinning
            // (its bones' matrices by their weights; turned back by each row over its length squared, as a turn and a
            // scale), so a shader can follow the ray from this surface to the cloth's own depth and find where that is at
            // rest. And how far along the view the vertex is.
            std::array<std::array<float, 3>, 3> rows{};
            for (std::size_t slot = 0; slot < xray::max_influences && rest.weights[slot] > 0; ++slot) {
                if (rest.bones[slot] >= pose.skin.size()) continue;
                const auto& skin = pose.skin[rest.bones[slot]];
                for (std::size_t r = 0; r < 3; ++r)
                    for (std::size_t c = 0; c < 3; ++c) rows[r][c] += skin[r][c] * rest.weights[slot];
            }
            const float per_metre = along > 1e-3f ? 1.0f / along : 0.0f;
            for (std::size_t r = 0; r < 3; ++r) {
                const float squared = rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2];
                out[8 + r] = squared > 1e-8f ? (grown[0] * rows[r][0] + grown[1] * rows[r][1] + grown[2] * rows[r][2]) * per_metre / squared : 0.0f;
            }
            out[11] = along;
            out += 12;
        }
    }
    transition(list, s.body_target.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition(list, s.body_ray.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const UINT target_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 2> targets{s.targets->GetCPUDescriptorHandleForHeapStart(), s.targets->GetCPUDescriptorHandleForHeapStart()};
    targets[0].ptr += SIZE_T{target_step} * 5;
    targets[1].ptr += SIZE_T{target_step} * 6;
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = body_format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    s.device->CreateRenderTargetView(s.body_target.Get(), &target_view, targets[0]);
    target_view.Format = body_ray_format;
    s.device->CreateRenderTargetView(s.body_ray.Get(), &target_view, targets[1]);
    const auto depth = s.body_depth_view->GetCPUDescriptorHandleForHeapStart();
    constexpr float nothing[4]{};
    list->ClearRenderTargetView(targets[0], nothing, 0, nullptr);
    list->ClearRenderTargetView(targets[1], nothing, 0, nullptr);
    list->ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    if (drawing) {
        list->SetGraphicsRootSignature(s.body_root.Get());
        list->SetPipelineState(s.body_pipeline.Get());
        const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->OMSetRenderTargets(2, targets.data(), FALSE, &depth);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D12_VERTEX_BUFFER_VIEW vertices{};
        vertices.BufferLocation = s.body_vertices->GetGPUVirtualAddress() + s.body_slice * at;
        vertices.SizeInBytes = static_cast<UINT>(count * body_vertex_bytes);
        vertices.StrideInBytes = body_vertex_bytes;
        D3D12_INDEX_BUFFER_VIEW indices{};
        indices.BufferLocation = s.body_indices->GetGPUVirtualAddress();
        indices.SizeInBytes = s.body_index_count * sizeof(std::uint32_t);
        indices.Format = DXGI_FORMAT_R32_UINT;
        list->IASetVertexBuffers(0, 1, &vertices);
        list->IASetIndexBuffer(&indices);
        list->DrawIndexedInstanced(s.body_index_count, 1, 0, 0, 0);
    }
    transition(list, s.body_target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(list, s.body_ray.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    s.body_cleared = !drawing;
}

// The view format the game's stencil plane is read through (its stencil in .g), or UNKNOWN: a depth without one.
DXGI_FORMAT stencil_read_format(Shared& s, const D3D12_RESOURCE_DESC& d) {
    if (d.Format == DXGI_FORMAT_R32G8X24_TYPELESS) return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
    if (d.Format == DXGI_FORMAT_R24G8_TYPELESS) return DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    if (casting_typed(s.device)) {
        if (d.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
        if (d.Format == DXGI_FORMAT_D24_UNORM_S8_UINT) return DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    }
    return DXGI_FORMAT_UNKNOWN;
}

// Under the lock, right after a batch of the game's in which its depth became readable: our list
// draws it into our copy (read where it is, in the state the game left it; nothing of the game's is
// moved or written). The cover reads the copy later in the frame. The copy taken last before the
// cover is the one it reads.
bool snapshot_depth(Shared& s, ID3D12CommandQueue* queue, ExecuteFn original, std::uint64_t depth_frame) {
    if (s.failed || !s.main_depth || !s.device || !s.depth_state_known || !(s.depth_state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) ||
        (s.depth_state & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS)) || s.depth_elsewhere)
        return false;
    const auto d = s.main_depth->GetDesc();
    // Still the depth buffer it was found as.
    if (!depth_shaped(d, s.depth_width, s.depth_height) || d.Width != s.depth_width || d.Height != s.depth_height) return false;
    const DXGI_FORMAT read = depth_read_format(s, d);
    if (read == DXGI_FORMAT_UNKNOWN) {
        if (!s.said_depth) {
            s.said_depth = true;
            logging::printf(logging::Level::info, logging::Channel::graphics, "World shader: not drawn; the game's depth (format %u) cannot be read.",
                            static_cast<unsigned>(d.Format));
        }
        return false;
    }
    if (!build_list(s) || !build_depth_pipeline(s)) return false;
    // Our copies, the depth's size; ones replaced are kept until the GPU is done with them.
    bool stencil_new = false;
    if (!s.depth_copy || !s.stencil_copy || s.depth_copy->GetDesc().Width != d.Width || s.depth_copy->GetDesc().Height != d.Height) {
        retire(s, s.depth_copy);
        retire(s, s.stencil_copy);
        s.depth_copy.Reset();
        s.stencil_copy.Reset();
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = d.Width;
        desc.Height = d.Height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = depth_copy_format;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                     IID_PPV_ARGS(&s.depth_copy)))) {
            say_failed("no copy of the depth could be made.");
            return false;
        }
        desc.Format = stencil_copy_format;
        if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                     IID_PPV_ARGS(&s.stencil_copy)))) {
            s.depth_copy.Reset();
            say_failed("no copy of the stencil could be made.");
            return false;
        }
        stencil_new = true;
    }
    // The stencil is copied only while its plane is readable as well; otherwise the last copy stands (a new one is
    // cleared: nothing marked). With an upscaler (scene_depth) not here: it is copied from the scene's own depth as soon as
    // that is finished (snapshot_scene_stencil).
    const DXGI_FORMAT stencil_read = stencil_read_format(s, d);
    const bool stencil_readable = !s.scene_depth && stencil_read != DXGI_FORMAT_UNKNOWN && s.stencil_state_known &&
                                  (s.stencil_state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                                  !(s.stencil_state & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    if (!s.scene_depth && !stencil_readable && !s.said_stencil) {
        s.said_stencil = true;
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "World shader: the game's stencil is not copied this time (format %u, the world's depth, its plane %s); world shaders see the last copy.",
                        static_cast<unsigned>(d.Format),
                        stencil_read == DXGI_FORMAT_UNKNOWN ? "not readable" : s.stencil_state_known ? "not in a readable state" : "not seen moved yet");
    }
    const std::size_t at = s.next_allocator;
    if (s.fence->GetCompletedValue() < s.allocator_fence[at]) return false;
    if (FAILED(s.allocators[at]->Reset()) || FAILED(s.list->Reset(s.allocators[at].Get(), nullptr))) return false;
    s.next_allocator = (at + 1) % s.allocators.size();
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto view = s.views->GetCPUDescriptorHandleForHeapStart();
    view.ptr += SIZE_T{view_step} * (views_each * at + layer_block(0) + 1); // t1 of this allocator's first layer block
    D3D12_SHADER_RESOURCE_VIEW_DESC depth_view{};
    depth_view.Format = read;
    depth_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depth_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depth_view.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(s.main_depth, &depth_view, view);
    view.ptr += view_step; // t4: the game's stencil plane (plane 1)
    {
        // (a null view where it is not read: every view the root signature's table holds is a valid one)
        D3D12_SHADER_RESOURCE_VIEW_DESC stencil_view{};
        stencil_view.Format = stencil_readable ? stencil_read : DXGI_FORMAT_R8G8_UINT;
        stencil_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        stencil_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        stencil_view.Texture2D.MipLevels = 1;
        stencil_view.Texture2D.PlaneSlice = stencil_readable ? 1 : 0;
        s.device->CreateShaderResourceView(stencil_readable ? s.main_depth : nullptr, &stencil_view, view);
    }
    view.ptr += view_step; // t5: not read here
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC body_view{};
        body_view.Format = body_format;
        body_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        body_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        body_view.Texture2D.MipLevels = 1;
        s.device->CreateShaderResourceView(nullptr, &body_view, view);
        view.ptr += view_step; // t6: not read here
        body_view.Format = body_ray_format;
        s.device->CreateShaderResourceView(nullptr, &body_view, view);
        view.ptr += view_step; // the layers' t7: not read here
        create_memory_views(s, view, {});
    }
    {
        // t7 to t10, the plugin's pictures, and t11, t12, the display mapping's tables: not read here either.
        D3D12_SHADER_RESOURCE_VIEW_DESC picture_view{};
        picture_view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        picture_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        picture_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        picture_view.Texture2D.MipLevels = 1;
        for (std::size_t i = 0; i < image_count; ++i) {
            view.ptr += view_step;
            s.device->CreateShaderResourceView(nullptr, &picture_view, view);
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC table_view{};
        table_view.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
        table_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        table_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        table_view.Texture3D.MipLevels = 1;
        for (UINT i = 0; i < table_views; ++i) {
            view.ptr += view_step;
            s.device->CreateShaderResourceView(nullptr, &table_view, view);
        }
    }
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = depth_copy_format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    const UINT target_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T{target_step} * 3;
    s.device->CreateRenderTargetView(s.depth_copy.Get(), &target_view, target);
    auto stencil_target = s.targets->GetCPUDescriptorHandleForHeapStart();
    stencil_target.ptr += SIZE_T{target_step} * 2;
    target_view.Format = stencil_copy_format;
    s.device->CreateRenderTargetView(s.stencil_copy.Get(), &target_view, stencil_target);

    auto* list = s.list.Get();
    transition(list, s.depth_copy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12DescriptorHeap* heaps[] = {s.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.root.Get());
    list->SetPipelineState(s.depth_pipeline.Get());
    auto part = s.views->GetGPUDescriptorHandleForHeapStart();
    part.ptr += UINT64{view_step} * views_each * at;
    list->SetGraphicsRootDescriptorTable(1, {part.ptr + UINT64{view_step} * layer_block(0)});
    list->SetGraphicsRootDescriptorTable(4, {part.ptr + UINT64{view_step} * memory_views_first}); // (a null view: every table is set)
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(d.Width), static_cast<float>(d.Height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(d.Width), static_cast<LONG>(d.Height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    transition(list, s.depth_copy.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (stencil_readable || stencil_new) {
        transition(list, s.stencil_copy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->OMSetRenderTargets(1, &stencil_target, FALSE, nullptr);
        if (stencil_readable) {
            list->SetPipelineState(s.stencil_pipeline.Get());
            list->DrawInstanced(3, 1, 0, 0);
        } else {
            constexpr float nothing[4]{};
            list->ClearRenderTargetView(stencil_target, nothing, 0, nullptr);
        }
        transition(list, s.stencil_copy.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    // The local skater's body coordinates, for this frame's shader (t5): the renderer has drawn the skater by now. Timed (its
    // own two timestamps, after the shaders'), and shared out among the layers that asked for it, with their own time against
    // the budget (count_layers).
    if (s.body_timer_waiting[at] && s.timer_cpu && s.timer_frequency) {
        const auto start = s.timer_cpu[body_stamp(at)], end = s.timer_cpu[body_stamp(at) + 1];
        if (end > start) s.body_ms = static_cast<double>(end - start) * 1000.0 / static_cast<double>(s.timer_frequency);
    }
    s.body_timer_waiting[at] = false;
    const bool timing = s.timer_heap && body_wanted.load();
    if (timing) list->EndQuery(s.timer_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, body_stamp(at));
    // The renderer's view of this depth's own frame (the frame number its list recorded with the barrier), kept with the
    // copy once it is made (picture_camera.h). None kept for that frame: the guess, and reskate_view not known.
    detail::DepthView seen;
    if (body_wanted.load()) {
        xray::View own;
        if (xray::view_of_frame(depth_frame, own))
            seen = detail::view_for_depth(detail::RenderedView{own.camera, own.vertical_fov, own.near_plane, own.far_plane},
                                          static_cast<float>(d.Height));
    }
    draw_body(s, list, at, d.Width, d.Height, seen);
    if (timing) {
        list->EndQuery(s.timer_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, body_stamp(at) + 1);
        list->ResolveQueryData(s.timer_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, body_stamp(at), 2, s.timer_readback.Get(),
                               UINT64{body_stamp(at)} * sizeof(std::uint64_t));
    }
    if (FAILED(list->Close())) return false;
    ID3D12CommandList* ours[] = {list};
    original(queue, 1, ours);
    queue->Signal(s.fence.Get(), ++s.fence_value);
    s.allocator_fence[at] = s.fence_value;
    s.depth_copied_frame = s.frame;
    s.depth_view = seen;
    s.view = seen.planes;
    ++s.depth_copies;
    s.body_timer_waiting[at] = timing;
    return true;
}

// The skaters' stencil from the scene's own depth (an upscaler: Shared::scene_depth), straight after each batch that finished
// it. The game finishes it two or three times a frame (1200 to 1800 times in 600 frames, 2026-12-07): copied once a frame,
// the copy was the first, and the skaters' marks were not all in it yet; each copy now replaces the one before, so the
// shader reads the last one before it, in the queue's own order (no frame counting). Read later, with the world's depth (snapshot_depth), the game had at times already put something else in
// its memory (it is reused within the frame): the stencil came out as noise over most of the screen for a frame, all of it
// taken for skaters, and the snow blinked off (a video, 2026-12-07). Into our stencil copy (made by snapshot_depth, the
// world's size), each pixel of ours from the one under it. Under the lock.
bool snapshot_scene_stencil(Shared& s, ID3D12CommandQueue* queue, ExecuteFn original) {
    if (s.failed || !s.scene_depth || !s.device || !s.stencil_copy || !build_list(s) || !build_depth_pipeline(s)) return false;
    const auto desc = s.scene_depth->GetDesc();
    const DXGI_FORMAT read = stencil_read_format(s, desc);
    const bool readable = read != DXGI_FORMAT_UNKNOWN && s.scene_stencil_known && !s.scene_unsafe &&
                          (s.scene_stencil_state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                          !(s.scene_stencil_state & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    if (!readable) {
        if (!s.said_stencil && s.scene_stencil_known) {
            s.said_stencil = true;
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World shader: the game's stencil is not copied this time (format %u, the scene's own depth, its plane %s); world shaders see the last copy.",
                            static_cast<unsigned>(desc.Format), read == DXGI_FORMAT_UNKNOWN ? "not readable" : "not in a readable state");
        }
        return false;
    }
    const std::size_t at = s.next_allocator;
    if (s.fence->GetCompletedValue() < s.allocator_fence[at]) return false;
    if (FAILED(s.allocators[at]->Reset()) || FAILED(s.list->Reset(s.allocators[at].Get(), nullptr))) return false;
    s.next_allocator = (at + 1) % s.allocators.size();
    // This allocator's views: the raw block with t4 the scene's stencil plane, the others null (every view a table holds
    // is a valid one: the blocks as write_block writes them of nothing, the memories' views of nothing).
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto view = s.views->GetCPUDescriptorHandleForHeapStart();
    view.ptr += SIZE_T{view_step} * views_each * at;
    D3D12_SHADER_RESOURCE_VIEW_DESC null_view{};
    null_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    null_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    null_view.Texture2D.MipLevels = 1;
    null_view.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    auto at_view = view;
    for (UINT i = 0; i < most_mips; ++i, at_view.ptr += view_step) s.device->CreateShaderResourceView(nullptr, &null_view, at_view);
    for (UINT block = 0; block < 1 + static_cast<UINT>(most_layers); ++block, at_view.ptr += SIZE_T{view_step} * block_views) {
        write_block(s, at_view, view_step, nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr);
        if (block == 0) {
            D3D12_SHADER_RESOURCE_VIEW_DESC stencil_view = null_view;
            stencil_view.Format = read;
            stencil_view.Texture2D.PlaneSlice = 1;
            s.device->CreateShaderResourceView(s.scene_depth, &stencil_view, {at_view.ptr + SIZE_T{view_step} * 2});
        }
    }
    null_view.Format = memory_format; // (the layers' t7)
    for (UINT i = 0; i < static_cast<UINT>(most_layers); ++i, at_view.ptr += view_step) s.device->CreateShaderResourceView(nullptr, &null_view, at_view);
    const UINT target_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto stencil_target = s.targets->GetCPUDescriptorHandleForHeapStart();
    stencil_target.ptr += SIZE_T{target_step} * 2;
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = stencil_copy_format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    s.device->CreateRenderTargetView(s.stencil_copy.Get(), &target_view, stencil_target);
    const auto ours_desc = s.stencil_copy->GetDesc();
    auto* list = s.list.Get();
    transition(list, s.stencil_copy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12DescriptorHeap* heaps[] = {s.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.root.Get());
    list->SetPipelineState(s.stencil_pipeline.Get());
    auto part = s.views->GetGPUDescriptorHandleForHeapStart();
    part.ptr += UINT64{view_step} * views_each * at;
    list->SetGraphicsRootDescriptorTable(1, {part.ptr + UINT64{view_step} * raw_block});
    list->SetGraphicsRootDescriptorTable(4, {part.ptr + UINT64{view_step} * memory_views_first}); // (a null view: every table is set)
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(ours_desc.Width), static_cast<float>(ours_desc.Height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(ours_desc.Width), static_cast<LONG>(ours_desc.Height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &stencil_target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    transition(list, s.stencil_copy.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (FAILED(list->Close())) return false;
    ID3D12CommandList* ours[] = {list};
    original(queue, 1, ours);
    queue->Signal(s.fence.Get(), ++s.fence_value);
    s.allocator_fence[at] = s.fence_value;
    s.scene_copied_frame = s.frame;
    return true;
}

// One frame's measurements (ps_measure), as read back: the biggest group of them that agree (within
// 4% of each other) is the skater, and its middle is this frame's near distance; the distance held is
// the middle of the last 45 frames'. The game's near distance stays the same for a camera, so one held
// is steadier than any one frame's; a different camera's comes through within a second.
void take_measurements(Shared& s, const std::uint8_t* rows) {
    const auto* row = reinterpret_cast<const float*>(rows);
    std::vector<float> values;
    for (UINT i = 0; i < measure_columns; ++i)
        if (std::isfinite(row[i]) && row[i] > 1e-5f && row[i] < 100.0f) values.push_back(row[i]);
    std::sort(values.begin(), values.end());
    std::size_t best_from = 0, best_count = 0;
    for (std::size_t from = 0, to = 0; from < values.size(); ++from) {
        while (to < values.size() && values[to] <= values[from] * 1.04f) ++to;
        if (to - from > best_count) best_from = from, best_count = to - from;
    }
    if (best_count < 5) return;
    const float measured = values[best_from + best_count / 2];
    // The game's near distance is about 0.06 m; ten times less was measured on something else and held,
    // and the snow before the camera went wrong with it (2026-11-11).
    if (measured < 0.02f || measured > 1.0f) return;
    // A frame far from the distance held is let be, unless twenty in a row say so (a new camera): one
    // that measured the wrong thing moved the whole cover for a moment, and the snow at the bottom of the
    // screen thinned out with it (2026-11-11).
    // Twenty only within two seconds of the camera's field of view changing (a new camera); else five seconds' worth.
    // The points go straight up from the anchor, and a skater leaning into a steep transition is not there: they all
    // measured the ramp behind, agreed, and were taken for a new camera, and the distance went wrong for a second
    // until it was learnt again (2026-11-15).
    if (!s.relearning && s.held_near > 0 && std::abs(measured - s.held_near) > s.held_near * 0.2f) {
        const bool new_camera = s.frame - s.focal_changed_frame < 240;
        if (++s.near_disagreed < (new_camera ? 20u : 500u)) return;
        // A new camera: its own distance, from the start. The one held stays until the new one is known
        // (and is then eased into): set to nothing meanwhile, the snow went to each frame's own guess and
        // jumped (2026-11-12).
        s.nears.clear();
        s.relearning = true;
    }
    s.near_disagreed = 0;
    s.nears.push_back(measured);
    // About three seconds of them: a short spell of wrong ones (a change of time of day, a new depth
    // being found) no longer moves the middle.
    while (s.nears.size() > 400) s.nears.pop_front();
    std::vector<float> sorted(s.nears.begin(), s.nears.end());
    const auto half = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
    std::nth_element(sorted.begin(), half, sorted.end());
    // Only once a few frames agree on it. A measurement only ever comes out too far, never too near: the
    // depth is read on the skater's surface, which is a little before the point measured. So the
    // distance held only goes down, to the lowest middle measured (they were 0.060 to 0.072 m, the
    // game's own about 0.060), and in time it stops changing. The world is rebuilt from it: one that
    // went up and down with the measurements made the snow's pattern jump on the ground, plainest
    // while the snow was half melted (2026-11-12).
    if (sorted.size() >= (s.relearning ? 30u : 5u) && (s.held_near <= 0 || s.relearning || *half < s.held_near * 0.997f)) {
        s.relearning = false;
        if (s.held_near > 0)
            logging::printf(logging::Level::debug, logging::Channel::graphics, "World shader: near distance %.5f, was %.5f.", *half, s.held_near);
        s.held_near = *half;
    }
    if (++s.measured_frames % 1800 == 300)
        logging::printf(logging::Level::debug, logging::Channel::graphics, "World shader: near distance %.5f (%zu of %u points agree).", s.held_near,
                        best_count, measure_columns);
}

// The picture's brightness from one frame's measurements (ps_measure's grid), eased over about half a second
// (reskate_light), in steps of brightness (as the eye takes them), so a plugin's shader can light with it steadily: from
// one frame's own points, a dark or bright thing passing over them as the camera turned made the light jump (the snow's
// fog and flakes flickered, 2026-11-16).
void take_light(Shared& s, const std::uint8_t* rows) {
    const auto* row = reinterpret_cast<const float*>(rows) + measure_columns;
    double sum = 0, far_sum = 0;
    unsigned n = 0, far_n = 0;
    for (UINT i = 0; i < light_columns; ++i) {
        if (!std::isfinite(row[i]) || std::abs(row[i]) >= 1e6f) continue;
        sum += std::abs(row[i]), ++n;
        if (row[i] < 0) far_sum -= row[i], ++far_n; // (a far point's brightness comes negative)
    }
    if (!n) return;
    const float raw = std::max(static_cast<float>(sum / n), 1e-5f);
    const std::uint64_t now = now_us();
    // The open sky's: taken as it is the first time, then eased over about 30 s, and kept while none is on the screen
    // (looking at the ground): so a fog drawn with it stays the same as the camera turns, and follows only the light's own
    // changes (a time of day, when the world's depth is made anew, takes it afresh). The game's sky is not as bright
    // everywhere (lighter near the horizon), and eased over 2 to 4 s it still rose and fell as the camera panned up and
    // down; with the whole picture's, with what was in view (2026-11-16).
    if (far_n >= 2) {
        const float far_raw = std::max(static_cast<float>(far_sum / far_n), 1e-5f);
        if (!s.far_known) {
            s.far_light = far_raw;
            s.far_known = true;
            s.far_since_us = now;
        } else {
            // For its first 15 s it follows within about a second (the light settling: the snow's weather had only just
            // come on, the sky still dark, and taken then the fog spent minutes getting lighter, 2026-11-16); then over
            // about 30 s.
            const float seconds = std::clamp(static_cast<float>(now - s.light_at_us) / 1e6f, 0.0f, 1.0f);
            const float over = now - s.far_since_us < 15000000 ? 1.0f : 30.0f;
            s.far_light = std::exp(std::log(s.far_light) + (std::log(far_raw) - std::log(s.far_light)) * std::min(seconds / over, 1.0f));
        }
    }
    if (!s.light_known) {
        s.light = raw;
        s.light_known = true;
    } else {
        const float seconds = std::clamp(static_cast<float>(now - s.light_at_us) / 1e6f, 0.0f, 1.0f);
        const float k = std::min(seconds / 0.5f, 1.0f);
        s.light = std::exp(std::log(std::max(s.light, 1e-5f)) + (std::log(raw) - std::log(std::max(s.light, 1e-5f))) * k);
    }
    s.light_raw = raw;
    s.light_at_us = now;
}

// The measurements (ps_measure: the near distance's, then the picture's brightness) drawn into `measure` with the
// constants and views already set for the plugin's shader, and copied to the readback buffer's `slot`. `move` takes a
// resource from one state to another on `list` (our own list's barrier, or straight to a game list's).
template <typename Move>
void record_measure(Shared& s, ID3D12GraphicsCommandList* list, std::size_t slot, Move&& move) {
    auto measure_target = s.targets->GetCPUDescriptorHandleForHeapStart();
    measure_target.ptr += SIZE_T{s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)} * 4;
    D3D12_RENDER_TARGET_VIEW_DESC measure_view{};
    measure_view.Format = DXGI_FORMAT_R32_FLOAT;
    measure_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    s.device->CreateRenderTargetView(s.measure.Get(), &measure_view, measure_target);
    move(s.measure.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->SetPipelineState(s.measure_pipeline.Get());
    const D3D12_VIEWPORT measure_viewport{0, 0, static_cast<float>(measure_width), 1, 0, 1};
    const D3D12_RECT small_scissor{0, 0, static_cast<LONG>(measure_width), 1};
    list->RSSetViewports(1, &measure_viewport);
    list->RSSetScissorRects(1, &small_scissor);
    list->OMSetRenderTargets(1, &measure_target, FALSE, nullptr);
    list->DrawInstanced(3, 1, 0, 0);
    move(s.measure.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = s.measure_readback.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Offset = slot * measure_slice;
    to.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, measure_width, 1, 1, measure_pitch};
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = s.measure.Get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = 0;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
}

// Records our list: the picture copied, then drawn back through the plugin's shader. Under the lock.
// The camera the picture was drawn with (camera_delay), this frame's taken into the history first: between the two kept
// either side of it, blended (its axes made unit again); the oldest kept, until there are enough.
detail::PictureCamera picture_camera(Shared& s, const plugin_camera::Projector& projector) {
    {
        const auto& m = projector.m;
        for (std::size_t c = camera_history - 1; c > 0; --c) s.cameras[c] = s.cameras[c - 1];
        s.cameras[0] = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]};
        s.cameras_known = std::min(s.cameras_known + 1, camera_history);
    }
    const float back = std::min(camera_delay, static_cast<float>(s.cameras_known - 1));
    const auto delay = static_cast<std::size_t>(back);
    const std::size_t older = std::min(delay + 1, s.cameras_known - 1);
    const float blend = back - static_cast<float>(delay);
    detail::PictureCamera guessed;
    guessed.focal = projector.focal;
    auto& camera = guessed.camera;
    for (std::size_t k = 0; k < camera_floats; ++k) camera[k] = s.cameras[delay][k] + (s.cameras[older][k] - s.cameras[delay][k]) * blend;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        float* const v = camera.data() + axis * 3;
        const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (length > 1e-6f) v[0] /= length, v[1] /= length, v[2] /= length;
    }
    // The camera the renderer really drew the depth copy with, and its zoom, kept with that copy (snapshot_depth), where the
    // x-ray follows the main view (a shader with the body): the guess above is off when the frame rate is not the one it was
    // tried at, and world-fixed things then swam as the camera turned. Trails, which must lie within a few centimetres of the
    // ground found, faded out while the camera panned and came back once it stopped (2026-12-03). Not the view at the draw,
    // nor the latest one as the depth is copied: either can be another frame's than the depth's (the review, 2026-12-04).
    return body_wanted.load() ? detail::camera_for_picture(s.depth_view, guessed) : guessed;
}

// The anchored layer the near distance is measured with: the first drawn whose anchor is set (set_anchor), else none
// (drawn.count).
std::size_t anchored_layer(const Drawn& drawn, std::uint64_t now) {
    for (std::size_t i = 0; i < drawn.count; ++i)
        if (drawn.shader[i]->anchor && now < drawn.shader[i]->anchor_until) return i;
    return drawn.count;
}
// A part of an upload buffer for one draw of the layers: each one's cbuffer (by its place in the order drawn), and each
// one's data and the heights where they changed since they last went into that part (a part never written holds whatever
// the buffer had, so each is written once at least). `data_at`: where each one's data starts after data_offset. Under both
// locks.
void fill_slice(Shared& s, Asked& a, const Drawn& drawn, std::uint8_t* slice, DataUploaded& data_uploaded, std::uint64_t& heights_uploaded,
                std::array<UINT64, most_layers>& data_at, const std::array<float, camera_floats>& camera, float focal, float width, float height,
                bool have_last, UINT copy_mips) {
    const std::uint64_t now = GetTickCount64();
    // Each layer's data in its room, after the room of the one drawn before it (set keeps them all within data_pool_bytes).
    UINT64 room_at = 0;
    std::array<std::size_t, most_layers> data_floats4{};
    for (std::size_t i = 0; i < drawn.count; ++i) {
        const Shader& sh = *drawn.shader[i];
        data_at[i] = room_at;
        std::size_t data_bytes = std::min(sh.data.size(), sh.data_most) / 16 * 16;
        if (room_at + data_bytes > data_pool_bytes) data_bytes = 0;
        data_floats4[i] = data_bytes / 16;
        if (!data_bytes) data_uploaded[i] = {}; // (its room is free for the others to be copied over, frame to frame)
        else if (data_uploaded[i].version != sh.data_version || data_uploaded[i].at != room_at) {
            data_uploaded[i] = {sh.data_version, room_at};
            std::memcpy(slice + data_offset + room_at, sh.data.data(), data_bytes);
        }
        room_at += data_room(sh.data_most);
    }
    // What was at the places after the last drawn may have been written over by now (a room grown, fewer layers ready this
    // frame): taken as unknown, so a layer back in one of them is copied again.
    for (std::size_t i = drawn.count; i < most_layers; ++i) data_uploaded[i] = {};
    if (heights_wanted(a)) {
        float* const head = reinterpret_cast<float*>(slice + heights_offset);
        head[0] = 1.0f;
        head[1] = static_cast<float>(height_grids[0].cells), head[2] = height_grids[0].size, head[3] = static_cast<float>(height_grids[1].cells);
        head[4] = height_grids[1].size, head[5] = static_cast<float>(a.heights_near_first[0]), head[6] = static_cast<float>(a.heights_near_first[1]);
        head[7] = 0;
        if (heights_uploaded != a.heights_version + 1) {
            heights_uploaded = a.heights_version + 1;
            float* to = head + 8;
            std::memcpy(to, a.heights_cells[0].data(), a.heights_cells[0].size() * sizeof(a.heights_cells[0][0]));
            to += a.heights_cells[0].size() * 4;
            std::memcpy(to, a.heights_cells[1].data(), a.heights_cells[1].size() * sizeof(a.heights_cells[1][0]));
            to += a.heights_cells[1].size() * 4;
            std::memcpy(to, a.heights_near_top.data(), a.heights_near_top.size() * sizeof(float));
        }
    } else {
        reinterpret_cast<float*>(slice + heights_offset)[0] = 0.0f;
    }
    a.eye = {camera[9], camera[10], camera[11]};
    a.eye_known = true;
    // A change of the distance held slides over half a second instead of jumping.
    if (s.held_near <= 0 || s.shown_near <= 0 || now < s.shown_near_at) {
        s.shown_near = s.held_near;
    } else {
        const float step = std::min(static_cast<float>(now - s.shown_near_at) / 150.0f, 1.0f);
        s.shown_near += (s.held_near - s.shown_near) * step;
        if (std::abs(s.shown_near - s.held_near) < s.held_near * 1e-4f) s.shown_near = s.held_near;
    }
    s.shown_near_at = now;
    const double seconds = static_cast<double>(now_us()) / 1e6;
    const float frame_seconds = static_cast<float>(std::clamp(seconds - s.last_seconds, 0.0, 0.25));
    s.last_seconds = seconds;
    const auto& m = camera; // right, up, back, eye: three a row
    const auto& l = s.last_camera;
    const float clock = static_cast<float>(clock_seconds());
    // reskate_scene: the size the scene is drawn at, and against the picture's: smaller with an upscaler (DLSS, FSR), whose
    // picture is the scene made bigger (Shared::scene_depth); the picture's own without one. 1 in w: known. (The same for
    // every layer.)
    float scene_width = width, scene_height = height;
    if (s.scene_depth) {
        const auto scene_desc = s.scene_depth->GetDesc();
        scene_width = static_cast<float>(scene_desc.Width), scene_height = static_cast<float>(scene_desc.Height);
    }
    for (std::size_t layer = 0; layer < drawn.count; ++layer) {
        const Shader& sh = *drawn.shader[layer];
        const bool anchored = sh.anchor && now < sh.anchor_until;
        std::array<float, cbuffer_floats> constants{
            m[0], m[1], m[2], focal,
            m[3], m[4], m[5], width,
            m[6], m[7], m[8], height,
            m[9], m[10], m[11], s.shown_near, // the near distance measured (0: not yet)
            l[0], l[1], l[2], have_last ? 1.0f : 0.0f,
            l[3], l[4], l[5], 0,
            l[6], l[7], l[8], 0,
            l[9], l[10], l[11], 0,
            anchored ? (*sh.anchor)[0] : 0.0f, anchored ? (*sh.anchor)[1] : 0.0f, anchored ? (*sh.anchor)[2] : 0.0f, anchored ? 1.0f : 0.0f,
            clock, frame_seconds, static_cast<float>(data_floats4[layer]), sh.heights ? 1.0f : 0.0f};
        for (std::size_t i = 0; i < value_count; ++i) constants[40 + i] = sh.values[i];
        // reskate_light: the picture's brightness eased, the last measured, 1 once measured.
        constants[88] = s.light_known ? s.light : 0.0f;
        constants[89] = s.light_known ? s.light_raw : 0.0f;
        constants[90] = s.light_known ? 1.0f : 0.0f;
        constants[91] = s.far_known ? s.far_light : 0.0f;
        // reskate_view: the game's own view as the body was drawn (its near and far planes, its vertical field of view), 1 then.
        for (std::size_t i = 0; i < 4; ++i) constants[92 + i] = sh.body && body_wanted.load() ? s.view[i] : 0.0f;
        // reskate_display: an SDR screen (the tables are what it shows), the tables on the GPU, this layer's t0's mips, and
        // whether it is the picture as shown. reskate_scene: the size the scene is drawn at.
        constants[display_at] = s.transfer == 0 ? 1.0f : 0.0f;
        constants[display_at + 1] = tables_ready(s) ? 1.0f : 0.0f;
        constants[display_at + 2] = static_cast<float>(sh.mips ? copy_mips : 1);
        constants[display_at + 3] = sh.shown ? 1.0f : 0.0f;
        constants[scene_at] = scene_width;
        constants[scene_at + 1] = scene_height;
        constants[scene_at + 2] = width > 0 ? scene_width / width : 1.0f;
        constants[scene_at + 3] = 1.0f;
        std::memcpy(slice + layer * cbuffer_bytes, constants.data(), sizeof(constants));
    }
    s.last_camera = camera;
}
static_assert(cbuffer_floats * sizeof(float) <= cbuffer_bytes, "a layer's cbuffer fits its part");

// The layers drawn one after another into `picture` (a render target now, at `target`), each reading the picture as the
// one before it left it: the copy `c` made for each layer after the first (prepare_copy: as it is, or as shown, with its
// mips, as that layer asked; the first layer's was made before the measurements). Each with its own pipeline, cbuffer, data
// and block of views (`part` the part's first view: its block has its own t0 and pictures), the heights shared (set already,
// with the root signature), and its own two timestamps from `first_stamp` (none without the timer heap). `move` records a
// barrier, `move_mip` one for one of the copy's mips.
template <class Move, class MoveMip>
void draw_layers(Shared& s, ID3D12GraphicsCommandList* list, const Drawn& drawn, ID3D12Resource* picture, D3D12_CPU_DESCRIPTOR_HANDLE target,
                 D3D12_GPU_VIRTUAL_ADDRESS upload, const std::array<UINT64, most_layers>& data_at, UINT64 width, UINT height, UINT first_stamp,
                 const CopyOf& c, CopyRun& run, D3D12_GPU_DESCRIPTOR_HANDLE part, ID3D12PipelineState* shown_pipeline, UINT memory_targets, Move&& move,
                 MoveMip&& move_mip) {
    const UINT step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    for (std::size_t i = 0; i < drawn.count; ++i) {
        const UINT stamp = first_stamp + static_cast<UINT>(i * 2);
        if (s.timer_heap) list->EndQuery(s.timer_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, stamp);
        if (i > 0) prepare_copy(s, list, c, run, *drawn.shader[i], picture, upload + i * cbuffer_bytes, part, shown_pipeline, move, move_mip);
        auto table = part;
        table.ptr += UINT64{step} * layer_block(i);
        ID3D12DescriptorHeap* heaps[] = {s.views.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(s.root.Get());
        list->SetPipelineState(drawn.pipeline[i]);
        list->SetGraphicsRootConstantBufferView(0, upload + i * cbuffer_bytes);
        list->SetGraphicsRootDescriptorTable(1, table);
        list->SetGraphicsRootShaderResourceView(2, upload + data_offset + data_at[i]);
        list->SetGraphicsRootShaderResourceView(3, upload + heights_offset);
        list->SetGraphicsRootDescriptorTable(4, {part.ptr + UINT64{step} * (memory_views_first + i)}); // its own t7
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        auto* const memory = drawn.memory[i];
        if (memory) {
            const D3D12_CPU_DESCRIPTOR_HANDLE both[2] = {target, memory_begin(s, *memory, list, memory_targets + static_cast<UINT>(i), move)};
            list->OMSetRenderTargets(2, both, FALSE, nullptr);
        } else {
            list->OMSetRenderTargets(1, &target, FALSE, nullptr);
        }
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
        if (s.timer_heap) list->EndQuery(s.timer_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, stamp + 1);
        if (memory) memory_end(*memory, move);
    }
    if (s.timer_heap && drawn.count)
        list->ResolveQueryData(s.timer_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_stamp, static_cast<UINT>(drawn.count * 2), s.timer_readback.Get(),
                               UINT64{first_stamp} * sizeof(std::uint64_t));
}
// Before the layers: the root signature, the heaps, the first layer's views (`table`) and the heights, and the measurements
// on the copy made for the first layer (record_measure: the picture as the game drew it, or as shown when that layer asked
// for it), with the anchored layer's cbuffer (the first layer's without one).
template <class Move>
void begin_layers(Shared& s, ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS upload, D3D12_GPU_DESCRIPTOR_HANDLE table,
                  D3D12_GPU_DESCRIPTOR_HANDLE part, std::size_t measured_layer, bool measure, std::size_t measure_slot, Move&& move) {
    ID3D12DescriptorHeap* heaps[] = {s.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.root.Get());
    list->SetGraphicsRootDescriptorTable(1, table);
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    list->SetGraphicsRootDescriptorTable(4, {part.ptr + UINT64{view_step} * memory_views_first}); // (the measurements read none)
    list->SetGraphicsRootShaderResourceView(3, upload + heights_offset);
    list->SetGraphicsRootConstantBufferView(0, upload + measured_layer * cbuffer_bytes);
    list->SetGraphicsRootShaderResourceView(2, upload + data_offset);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (measure) record_measure(s, list, measure_slot, move);
}

// The camera for the shader: the game's now, else, for up to 5 s, the last one read for a picture of this size. While
// the game hitched (froze for a moment, then came back) no camera was read, and the shader went for 240 frames
// (2026-11-16); the camera does not move while the game is frozen.
std::optional<plugin_camera::Projector> camera_now(Shared& s, float width, float height) {
    const std::uint64_t now = GetTickCount64();
    if (auto projector = plugin_camera::projector(width, height)) {
        s.last_projector = projector;
        s.last_projector_at = now;
        return projector;
    }
    if (s.last_projector && s.last_projector->width == width && s.last_projector->height == height && now - s.last_projector_at < 5000) {
        ++s.outcomes["drawn with the last camera (none read)"];
        return s.last_projector;
    }
    return std::nullopt;
}

bool record_shader(Shared& s) {
    s.why = "nothing to draw into";
    if (s.failed || !s.colour) return false;
    const auto colour_desc = s.colour->GetDesc();
    // Our copy of the game's depth, taken this frame as soon as the game had finished it. Else the last frame's, still
    // there, up to six frames old: a frame now and then had none (the depth not readable when its batch went). Without
    // one, or with the picture and depth differing in size, only the layers that read no depth are drawn (ready_layers).
    const bool depth_ok = s.main_depth && s.depth_copy && s.stencil_copy && s.depth_copied_frame <= s.frame && s.frame - s.depth_copied_frame <= 6 &&
                          colour_desc.Width == s.depth_width && colour_desc.Height == s.depth_height;
    // Ours draws into it: a picture made only for compute (no render target views) is left alone.
    if (!(colour_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) {
        if (!s.said_target) {
            s.said_target = true;
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World shader: not drawn; the world's picture (format %u, flags 0x%x) takes no render target.",
                            static_cast<unsigned>(colour_desc.Format), static_cast<unsigned>(colour_desc.Flags));
        }
        return false;
    }
    // One plain 2D picture, which CopyResource can copy into ours as it is.
    if (colour_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || colour_desc.MipLevels != 1 || colour_desc.DepthOrArraySize != 1 ||
        colour_desc.SampleDesc.Count != 1)
        return false;
    // Only from states a graphics queue's own work leaves it in: never while compute writes it.
    constexpr auto usable = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (s.colour_state == D3D12_RESOURCE_STATE_COMMON || (s.colour_state & ~usable) != 0) return false;
    const auto projector = camera_now(s, static_cast<float>(colour_desc.Width), static_cast<float>(colour_desc.Height));
    if (!projector) {
        s.why = "no camera";
        return false;
    }
    if (std::abs(projector->focal - s.last_focal) > s.last_focal * 0.01f) s.focal_changed_frame = s.frame;
    s.last_focal = projector->focal;
    if (!build_list(s) || !build_single(s, "ps_measure", DXGI_FORMAT_R32_FLOAT, s.measure_pipeline)) return false;
    // What was replaced and the GPU has finished with goes now.
    if (s.fence) {
        const UINT64 done = s.fence->GetCompletedValue();
        settle_retiring(s);
        std::erase_if(s.retiring, [&](const auto& r) { return r.first <= done; });
    }
    // An allocator the GPU has finished with, or none this frame.
    const std::size_t at = s.next_allocator;
    if (s.fence->GetCompletedValue() < s.allocator_fence[at]) {
        s.why = "no command allocator free";
        return false;
    }
    auto& a = asked();
    std::lock_guard asked_lock(a.mutex);
    // What this allocator's last list measured: the GPU is done with it.
    if (s.measure_waiting[at] && s.measure_cpu) {
        const std::uint8_t* const rows = s.measure_cpu + at * measure_slice;
        take_light(s, rows);
        if (s.measure_anchored[at] && s.measure_fresh[at]) take_measurements(s, rows);
    }
    s.measure_waiting[at] = false;
    // And how long its layers took on the GPU, each against its budget (with the body pass's last time, from its own list
    // earlier in the frame, shared out among those that asked for it).
    if (s.timer_waiting[at]) count_layers(s, a, s.timer_layers[at], shader_stamp(at));
    s.timer_waiting[at] = false;
    // The plugins' shaders that are ready (those that read the depth only with a copy of it).
    const Drawn drawn = ready_layers(s, a, depth_ok, s.colour_format, false, colour_desc.Width, colour_desc.Height);
    if (!drawn.count) {
        s.why = depth_ok ? "no plugin's shader is ready (compiling, or refused)" : "no copy of this frame's depth";
        return false;
    }
    if (drawn.depth && s.depth_copied_frame != s.frame) ++s.outcomes["drawn with the last frame's depth"];
    // The copy, as the layers drawn ask for it (its mips, as shown).
    if (!build_resources(s, colour_desc, drawn.mips, drawn.shown)) return false;
    s.why = "recording failed";
    if (FAILED(s.allocators[at]->Reset()) || FAILED(s.list->Reset(s.allocators[at].Get(), nullptr))) return false;
    s.next_allocator = (at + 1) % s.allocators.size();
    const auto camera = picture_camera(s, *projector);
    if (++s.cost_frames >= 600) {
        s.cost_frames = 0;
        // What it costs: on the GPU a frame, and the heights' rays on the game's update thread a tick.
        const auto ticks = height_ticks.exchange(0), rays = height_rays.exchange(0), height_us = height_us_total.exchange(0),
                   height_most = height_us_most.exchange(0);
        // And the following of the game's lists, on its recording threads: how many of their calls a frame.
        const auto followed = followed_calls.exchange(0);
        const auto followed_frames = s.frame > s.cost_said_frame ? s.frame - s.cost_said_frame : 0;
        s.cost_said_frame = s.frame;
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "World shader cost: on the GPU %.2f ms a frame (at most %.2f) over %u frames; the ground heights %.2f ms a tick (at most %.2f), "
                        "%.1f rays a tick, over %llu ticks; %.0f calls on the game's lists followed a frame. The light given: the picture's %.4f "
                        "(this frame %.4f), the sky's %.4f%s.",
                        s.gpu_samples ? s.gpu_ms_total / s.gpu_samples : 0.0, s.gpu_ms_most, s.gpu_samples,
                        ticks ? static_cast<double>(height_us) / 1000.0 / static_cast<double>(ticks) : 0.0, static_cast<double>(height_most) / 1000.0,
                        ticks ? static_cast<double>(rays) / static_cast<double>(ticks) : 0.0, static_cast<unsigned long long>(ticks),
                        followed_frames ? static_cast<double>(followed) / static_cast<double>(followed_frames) : 0.0,
                        static_cast<double>(s.light), static_cast<double>(s.light_raw), static_cast<double>(s.far_light),
                        s.far_known ? "" : " (no sky seen yet)");
        s.gpu_ms_total = s.gpu_ms_most = 0;
        s.gpu_samples = 0;
    }
    const std::size_t anchored = anchored_layer(drawn, GetTickCount64()); // (drawn.count: none)
    // This allocator's part of the upload buffer.
    std::uint8_t* const slice = s.upload_cpu + at * upload_slice;
    // Views (write_part_views): the copy's mips, the game's picture, then each layer's block, in this allocator's part.
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto view = s.views->GetCPUDescriptorHandleForHeapStart();
    view.ptr += SIZE_T{view_step} * views_each * at; // this allocator's own views
    const CopyOf c = picture_copy(s, s.colour);
    write_part_views(s, view, view_step, c, drawn);
    {
        auto memory_view = view;
        memory_view.ptr += SIZE_T{view_step} * memory_views_first;
        create_memory_views(s, memory_view, drawn.memory);
    }
    // Last frame's camera counts only if the shader was drawn on the frame before this one.
    const bool have_last = s.last_drawn_frame + 1 == s.frame;
    // The target: the picture.
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = s.colour_format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    const auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    s.device->CreateRenderTargetView(s.colour, &target_view, target);

    auto* list = s.list.Get();
    const auto before = s.colour_state;
    const float width = static_cast<float>(colour_desc.Width), height = static_cast<float>(colour_desc.Height);
    std::array<UINT64, most_layers> data_at{};
    fill_slice(s, a, drawn, slice, s.data_uploaded[at], s.heights_uploaded[at], data_at, camera.camera, camera.focal, width, height, have_last, c.mips);
    const auto upload = s.upload->GetGPUVirtualAddress() + at * upload_slice;
    auto part = s.views->GetGPUDescriptorHandleForHeapStart();
    part.ptr += UINT64{view_step} * views_each * at;
    auto table = part;
    table.ptr += UINT64{view_step} * layer_block(0);
    const auto move = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to_state) { transition(list, r, from, to_state); };
    const auto move_mip = [&](UINT mip, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to_state) { transition(list, s.picture.Get(), from, to_state, mip); };
    // The copy for the first layer, then the measurements on it, copied out for the CPU (take_light, take_measurements):
    // every frame, for the picture's brightness; the near distance's only with an anchor set. Then the layers.
    transition(list, s.colour, before, D3D12_RESOURCE_STATE_RENDER_TARGET);
    CopyRun run;
    prepare_copy(s, list, c, run, *drawn.shader[0], s.colour, upload, part, s.shown_pipeline.Get(), move, move_mip);
    begin_layers(s, list, upload, table, part, anchored == drawn.count ? 0 : anchored, true, at, move);
    draw_layers(s, list, drawn, s.colour, target, upload, data_at, colour_desc.Width, colour_desc.Height, shader_stamp(at), c, run, part,
                s.shown_pipeline.Get(), memory_targets_ours, move, move_mip);

    transition(list, s.colour, D3D12_RESOURCE_STATE_RENDER_TARGET, before);
    finish_copy(c, run, move, move_mip);
    if (FAILED(list->Close())) {
        // Never run: the memories this list swapped hold no new history (their next draw starts afresh).
        for (std::size_t i = 0; i < drawn.count; ++i)
            if (drawn.memory[i]) drawn.memory[i]->fresh = true;
        return false;
    }
    // Only once the list is closed (it goes to the GPU now): one that failed to close never runs, and its slot read
    // back next time would be an older frame's, taken as this one's.
    s.measure_waiting[at] = true;
    s.measure_anchored[at] = anchored < drawn.count;
    s.measure_fresh[at] = s.depth_copied_frame == s.frame;
    s.timer_waiting[at] = s.timer_heap != nullptr;
    s.timer_layers[at] = times_of(drawn);
    s.last_drawn_frame = s.frame;
    s.why = nullptr;
    return true;
}

// ---- drawn inside the game's own list, on the frames there is no other moment ------------------------------------
// On some frames the game finishes the world's picture and post-processes it in one batch, before the batch that takes
// the screen to a render target: there is no moment between batches before the picture is used, and the shader went
// without that frame (a blink, about one frame in 6,000, 2026-11-16). On those frames it is drawn inside that list, just
// before the game's own barrier that finishes the picture, and the list is left as the game had it: what the game set on
// its graphics lists (pipeline, root signature and arguments, descriptor heaps, viewports, scissors, render targets,
// topology) is followed while a world shader is on, from each list's Reset, and put back after the draw. A list whose
// state is not all known (reset before the following began, or one that ran a bundle) is never drawn into.
// Slots of ID3D12GraphicsCommandList's table (d3d12.h's declaration order).
constexpr std::size_t list_reset = 10, list_clear_state = 11, list_topology = 20, list_viewports = 21, list_scissors = 22, list_pipeline = 25,
                      list_bundle = 27, list_heaps = 28, list_root_signature = 30, list_table_slot = 32, list_constant = 34, list_constants = 36,
                      list_cbv = 38, list_srv = 40, list_uav = 42, list_targets = 46;
// The compute ones, each just before its graphics one.
constexpr std::size_t list_compute_root_signature = 29, list_compute_table = 31, list_compute_constant = 33, list_compute_constants = 35,
                      list_compute_cbv = 37, list_compute_srv = 39, list_compute_uav = 41;

struct RootArg {
    std::uint8_t kind{}; // 0 none, 1 a table, 2 constants, 3 a constant buffer, 4 a shader resource, 5 an unordered access
    std::uint64_t value{};
    std::vector<UINT> constants;
};
struct ListState {
    bool complete{};
    unsigned calls{}; // the calls followed since its Reset: how much the game recorded on it
    std::uint64_t reset{}; // which Reset of the list this follows (list_resets)
    ID3D12PipelineState* pipeline{};
    UINT heap_count{};
    std::array<ID3D12DescriptorHeap*, 2> heaps{};
    // The graphics root signature and its arguments [0], and the compute ones [1]. Both are put back: our descriptor heap
    // set for the draw leaves the game's tables of either undefined, and the game's post-processing after it runs in
    // compute (left out, the picture came out wrong after a draw inside, 2026-11-16).
    std::array<ID3D12RootSignature*, 2> root{};
    std::array<std::vector<RootArg>, 2> args;
    bool has_topology{};
    D3D12_PRIMITIVE_TOPOLOGY topology{};
    UINT viewport_count{};
    std::array<D3D12_VIEWPORT, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports{};
    UINT scissor_count{};
    std::array<D3D12_RECT, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors{};
    bool has_targets{};
    UINT target_count{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
    BOOL single{};
    bool has_depth{};
    D3D12_CPU_DESCRIPTOR_HANDLE depth{};
};
std::atomic<bool> tracking{}; // a world shader is on: the game's lists are followed
// Each recording thread's lists (a list is recorded on one thread from its Reset to its Close; one that moves to another
// thread has no known state there).
thread_local std::unordered_map<ID3D12GraphicsCommandList*, ListState> list_states;
thread_local bool drawing_inside{}; // our own calls on a game's list: not the game's state
// Each list's render target and depth views as it bound them, copied (ListState::targets and depth point at these). D3D12
// reads the views a list binds at the moment it binds them, and the game may write others into the same places after: put
// back from where the game had them, a draw inside could have bound whatever was there by then. Made once a list, kept past
// its resets (a reset puts its ListState back to new).
struct TargetCopies {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12DescriptorHeap> targets, depth;
    UINT target_step{};
    bool failed{}; // they could not be made: not tried again for this list (its state is never known)
};
thread_local std::unordered_map<ID3D12GraphicsCommandList*, TargetCopies> target_copies;
TargetCopies* copies_of(ID3D12GraphicsCommandList* list) {
    auto& c = target_copies[list];
    if (c.targets && c.depth) return &c;
    if (c.failed) return nullptr;
    c.failed = true;
    if (!c.device && FAILED(list->GetDevice(IID_PPV_ARGS(&c.device)))) return nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT;
    if (!c.targets && FAILED(c.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&c.targets)))) return nullptr;
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap.NumDescriptors = 1;
    if (!c.depth && FAILED(c.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&c.depth)))) return nullptr;
    c.target_step = c.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    c.failed = false;
    return &c;
}
// A list's copies kept only while it is of the same device: checked as it is reset (a list made anew at the same address,
// after the device was, would have taken heaps of the old one).
void check_copies(ID3D12GraphicsCommandList* list) {
    const auto found = target_copies.find(list);
    if (found == target_copies.end()) return;
    ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || device != found->second.device) target_copies.erase(found);
}
// Each list's latest Reset, on whatever thread: what a thread followed of a list since reset on another is not its state.
std::mutex list_resets_mutex;
std::unordered_map<ID3D12GraphicsCommandList*, std::uint64_t> list_resets;
std::uint64_t list_resets_count{};
std::uint64_t note_reset(ID3D12GraphicsCommandList* list) {
    std::lock_guard lock(list_resets_mutex);
    return list_resets[list] = ++list_resets_count;
}
bool latest_reset(ID3D12GraphicsCommandList* list, std::uint64_t reset) {
    std::lock_guard lock(list_resets_mutex);
    const auto found = list_resets.find(list);
    return found != list_resets.end() && found->second == reset;
}
ListState& state_of(ID3D12GraphicsCommandList* list) {
    auto& st = list_states[list];
    ++st.calls; // every hook that follows the list comes through here
    return st;
}
bool following() { return tracking.load(std::memory_order_relaxed) && !drawing_inside; }
RootArg& arg_of(ListState& st, bool compute, UINT index) {
    auto& args = st.args[compute ? 1 : 0];
    if (args.size() <= index) args.resize(index + 1);
    return args[index];
}

using ResetFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
using ClearStateFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using TopologyFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, D3D12_PRIMITIVE_TOPOLOGY);
using ViewportsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_VIEWPORT*);
using ScissorsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RECT*);
using PipelineFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using BundleFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12GraphicsCommandList*);
using HeapsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
using RootSignatureFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);
using TableFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
using ConstantFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
using ConstantsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
using AddressFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
using TargetsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
std::atomic<ResetFn> original_reset{};
std::atomic<ClearStateFn> original_clear_state{};
std::atomic<TopologyFn> original_topology{};
std::atomic<ViewportsFn> original_viewports{};
std::atomic<ScissorsFn> original_scissors{};
std::atomic<PipelineFn> original_pipeline{};
std::atomic<BundleFn> original_bundle{};
std::atomic<HeapsFn> original_heaps{};
std::atomic<RootSignatureFn> original_root_signature{}, original_compute_root_signature{};
std::atomic<TableFn> original_table{}, original_compute_table{};
std::atomic<ConstantFn> original_constant{}, original_compute_constant{};
std::atomic<ConstantsFn> original_constants{}, original_compute_constants{};
std::atomic<AddressFn> original_cbv{}, original_srv{}, original_uav{}, original_compute_cbv{}, original_compute_srv{}, original_compute_uav{};
std::atomic<TargetsFn> original_targets{};

// A game's list reset while it holds a draw inside not yet submitted: once that Reset has succeeded, the recording is gone and
// the draw never runs, so its slot is free and what waited for it goes by the fence. A Reset that fails leaves the recording
// (and the slot, and what waits for it) as it was: it may still be submitted (the review, 2026-12-03). Only the recordings
// seen before the Reset are let go. Not our own list: it is reset under the lock.
detail::InsideSlots<inside_ring>::Reset inside_list_resetting(ID3D12GraphicsCommandList* list) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return s.inside.resetting(list);
}
void inside_list_reset(ID3D12GraphicsCommandList* list, const detail::InsideSlots<inside_ring>::Reset& reset, bool succeeded) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    const auto freed = s.inside.reset_done(reset, succeeded);
    // The list's note of that recording goes with it (kept, it was taken for the list's next recording's at its submission);
    // one of a newer recording, or with the Reset failed, stays. A draw into a replay export's video frame (draw_frame) is
    // noted as one into the world's picture is.
    using Slots = detail::InsideSlots<inside_ring>;
    if (const auto note = s.notes.find(list);
        note != s.notes.end() &&
        ((note->second.drawn_inside && Slots::thrown(reset, freed, note->second.inside_slot, note->second.inside_recording)) ||
         (note->second.frame_drawn && Slots::thrown(reset, freed, note->second.frame_slot, note->second.frame_recording))))
        s.notes.erase(note);
    bool any = false;
    for (std::size_t k = 0; k < inside_ring; ++k) {
        if (!freed[k]) continue;
        s.measure_waiting[s.allocators.size() + k] = false; // (it never ran: nothing measured, nothing timed)
        s.inside_timer_waiting[k] = false;
        s.memories.thrown(k); // (nor did its memories' swap: their history is not to be trusted)
        any = true;
    }
    if (!any) return;
    count_unsubmitted(s);
    settle_retiring(s);
}
HRESULT STDMETHODCALLTYPE hooked_reset(ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* allocator, ID3D12PipelineState* pipeline) {
    detail::InsideSlots<inside_ring>::Reset thrown{};
    if (inside_unsubmitted.load(std::memory_order_relaxed) > 0 && list != our_list.load(std::memory_order_relaxed)) thrown = inside_list_resetting(list);
    const HRESULT result = original_reset.load()(list, allocator, pipeline);
    if (thrown.any) inside_list_reset(list, thrown, SUCCEEDED(result));
    if (following()) {
        check_copies(list);
        auto& st = state_of(list);
        followed_calls.fetch_add(st.calls, std::memory_order_relaxed);
        st = ListState{};
        st.complete = SUCCEEDED(result);
        st.reset = note_reset(list);
        st.pipeline = pipeline;
    } else if (!drawing_inside) {
        list_states.erase(list);
        if (tracking.load(std::memory_order_relaxed)) (void)note_reset(list);
    }
    return result;
}
void STDMETHODCALLTYPE hooked_clear_state(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline) {
    original_clear_state.load()(list, pipeline);
    if (following()) {
        auto& st = state_of(list);
        const bool complete = st.complete;
        st = ListState{};
        st.complete = complete;
        st.pipeline = pipeline;
    }
}
void STDMETHODCALLTYPE hooked_topology(ID3D12GraphicsCommandList* list, D3D12_PRIMITIVE_TOPOLOGY topology) {
    original_topology.load()(list, topology);
    if (following()) {
        auto& st = state_of(list);
        st.has_topology = true;
        st.topology = topology;
    }
}
void STDMETHODCALLTYPE hooked_viewports(ID3D12GraphicsCommandList* list, UINT count, const D3D12_VIEWPORT* viewports) {
    original_viewports.load()(list, count, viewports);
    if (following()) {
        auto& st = state_of(list);
        st.viewport_count = std::min<UINT>(count, static_cast<UINT>(st.viewports.size()));
        if (viewports) std::copy_n(viewports, st.viewport_count, st.viewports.begin());
    }
}
void STDMETHODCALLTYPE hooked_scissors(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RECT* rects) {
    original_scissors.load()(list, count, rects);
    if (following()) {
        auto& st = state_of(list);
        st.scissor_count = std::min<UINT>(count, static_cast<UINT>(st.scissors.size()));
        if (rects) std::copy_n(rects, st.scissor_count, st.scissors.begin());
    }
}
void STDMETHODCALLTYPE hooked_pipeline(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline) {
    original_pipeline.load()(list, pipeline);
    if (following()) state_of(list).pipeline = pipeline;
}
void STDMETHODCALLTYPE hooked_bundle(ID3D12GraphicsCommandList* list, ID3D12GraphicsCommandList* bundle) {
    original_bundle.load()(list, bundle);
    if (following()) state_of(list).complete = false; // what the bundle set is not known
}
void STDMETHODCALLTYPE hooked_heaps(ID3D12GraphicsCommandList* list, UINT count, ID3D12DescriptorHeap* const* heaps) {
    original_heaps.load()(list, count, heaps);
    if (following()) {
        auto& st = state_of(list);
        st.heap_count = std::min<UINT>(count, 2);
        for (UINT i = 0; i < st.heap_count; ++i) st.heaps[i] = heaps ? heaps[i] : nullptr;
    }
}
template <std::atomic<RootSignatureFn>& original, bool compute>
void STDMETHODCALLTYPE hooked_root_signature(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root) {
    original.load()(list, root);
    if (following()) {
        auto& st = state_of(list);
        auto& current = st.root[compute ? 1 : 0];
        if (current != root) st.args[compute ? 1 : 0].clear(); // another root signature: its arguments are set afresh
        current = root;
    }
}
template <std::atomic<TableFn>& original, bool compute>
void STDMETHODCALLTYPE hooked_table(ID3D12GraphicsCommandList* list, UINT index, D3D12_GPU_DESCRIPTOR_HANDLE table) {
    original.load()(list, index, table);
    if (following()) {
        auto& arg = arg_of(state_of(list), compute, index);
        arg.kind = 1, arg.value = table.ptr;
    }
}
template <std::atomic<ConstantFn>& original, bool compute>
void STDMETHODCALLTYPE hooked_constant(ID3D12GraphicsCommandList* list, UINT index, UINT value, UINT offset) {
    original.load()(list, index, value, offset);
    if (following()) {
        auto& arg = arg_of(state_of(list), compute, index);
        if (arg.kind != 2) arg.constants.clear();
        arg.kind = 2;
        if (arg.constants.size() <= offset) arg.constants.resize(offset + 1);
        arg.constants[offset] = value;
    }
}
template <std::atomic<ConstantsFn>& original, bool compute>
void STDMETHODCALLTYPE hooked_constants(ID3D12GraphicsCommandList* list, UINT index, UINT count, const void* values, UINT offset) {
    original.load()(list, index, count, values, offset);
    if (following()) {
        auto& arg = arg_of(state_of(list), compute, index);
        if (arg.kind != 2) arg.constants.clear();
        arg.kind = 2;
        if (arg.constants.size() < offset + count) arg.constants.resize(offset + count);
        if (values) std::memcpy(arg.constants.data() + offset, values, std::size_t{count} * sizeof(UINT));
    }
}
template <std::atomic<AddressFn>& original, std::uint8_t kind, bool compute>
void STDMETHODCALLTYPE hooked_address(ID3D12GraphicsCommandList* list, UINT index, D3D12_GPU_VIRTUAL_ADDRESS address) {
    original.load()(list, index, address);
    if (following()) {
        auto& arg = arg_of(state_of(list), compute, index);
        arg.kind = kind, arg.value = address;
    }
}
void STDMETHODCALLTYPE hooked_targets(ID3D12GraphicsCommandList* list, UINT count, const D3D12_CPU_DESCRIPTOR_HANDLE* targets, BOOL single,
                                      const D3D12_CPU_DESCRIPTOR_HANDLE* depth) {
    original_targets.load()(list, count, targets, single, depth);
    if (following()) {
        auto& st = state_of(list);
        st.has_targets = true;
        st.target_count = std::min<UINT>(count, static_cast<UINT>(st.targets.size()));
        st.single = single;
        st.has_depth = depth != nullptr;
        // Copied now, as D3D12 read them (TargetCopies): one handle and a range from it, or a handle each, into a range of
        // ours. Without a copy the list's state is not known, and nothing is drawn inside it.
        const bool any = (st.target_count && targets) || depth;
        auto* const c = any ? copies_of(list) : nullptr;
        if (any && !c) {
            st.complete = false;
            return;
        }
        if (st.target_count && targets) {
            const auto own = c->targets->GetCPUDescriptorHandleForHeapStart();
            if (single) {
                c->device->CopyDescriptorsSimple(st.target_count, own, targets[0], D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            } else {
                for (UINT i = 0; i < st.target_count; ++i)
                    c->device->CopyDescriptorsSimple(1, {own.ptr + SIZE_T{c->target_step} * i}, targets[i], D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            }
            st.targets[0] = own;
            for (UINT i = 1; i < st.target_count; ++i) st.targets[i] = {own.ptr + SIZE_T{c->target_step} * i};
        }
        if (depth) {
            st.depth = c->depth->GetCPUDescriptorHandleForHeapStart();
            c->device->CopyDescriptorsSimple(1, st.depth, *depth, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        }
    }
}

// The game's state put back on its list, as it had it before our draw (our own calls, so not followed).
void restore(ID3D12GraphicsCommandList* list, const ListState& st) {
    if (st.heap_count) list->SetDescriptorHeaps(st.heap_count, st.heaps.data());
    if (st.pipeline) list->SetPipelineState(st.pipeline);
    if (st.root[0]) {
        list->SetGraphicsRootSignature(st.root[0]);
        for (UINT i = 0; i < st.args[0].size(); ++i) {
            const auto& arg = st.args[0][i];
            switch (arg.kind) {
            case 1: list->SetGraphicsRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{arg.value}); break;
            case 2:
                if (!arg.constants.empty()) list->SetGraphicsRoot32BitConstants(i, static_cast<UINT>(arg.constants.size()), arg.constants.data(), 0);
                break;
            case 3: list->SetGraphicsRootConstantBufferView(i, arg.value); break;
            case 4: list->SetGraphicsRootShaderResourceView(i, arg.value); break;
            case 5: list->SetGraphicsRootUnorderedAccessView(i, arg.value); break;
            default: break;
            }
        }
    }
    // The compute ones: not changed by our draw, but its descriptor heap left their tables undefined.
    if (st.root[1]) {
        list->SetComputeRootSignature(st.root[1]);
        for (UINT i = 0; i < st.args[1].size(); ++i) {
            const auto& arg = st.args[1][i];
            switch (arg.kind) {
            case 1: list->SetComputeRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{arg.value}); break;
            case 2:
                if (!arg.constants.empty()) list->SetComputeRoot32BitConstants(i, static_cast<UINT>(arg.constants.size()), arg.constants.data(), 0);
                break;
            case 3: list->SetComputeRootConstantBufferView(i, arg.value); break;
            case 4: list->SetComputeRootShaderResourceView(i, arg.value); break;
            case 5: list->SetComputeRootUnorderedAccessView(i, arg.value); break;
            default: break;
            }
        }
    }
    if (st.has_topology) list->IASetPrimitiveTopology(st.topology);
    if (st.viewport_count) list->RSSetViewports(st.viewport_count, st.viewports.data());
    if (st.scissor_count) list->RSSetScissorRects(st.scissor_count, st.scissors.data());
    if (st.has_targets) list->OMSetRenderTargets(st.target_count, st.target_count ? st.targets.data() : nullptr, st.single, st.has_depth ? &st.depth : nullptr);
    else list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
}

// The next slot for a draw inside a game's list (draw_inside, draw_frame), once the GPU is done with it: its views and its
// part of the upload buffer are written by the draw, and an earlier draw in it may still be waiting to run (its list not
// yet submitted, or submitted and not yet past). None free: none, and not drawn inside. What its last draw measured and
// the time its layers took are taken first. Under s's lock and the asked lock.
std::optional<std::size_t> take_inside_slot(Shared& s, Asked& a) {
    const std::size_t slot = s.inside_next;
    if (!s.inside.free(slot, s.fence ? s.fence->GetCompletedValue() : 0)) return std::nullopt;
    // Its last draw's time on the GPU (its list has run): each layer's, with its share of the body pass's, against its budget.
    if (s.inside_timer_waiting[slot] && s.inside.fence[slot] != 0) count_layers(s, a, s.inside_timer_layers[slot], inside_stamp(slot));
    s.inside_timer_waiting[slot] = false;
    s.inside_next = (slot + 1) % inside_ring;
    // This slot's last measurements, once the game's list they were in has run (its fence); until then none taken here.
    // Only the picture's brightness: the near distance is not taken from a draw inside a game's list, whose depth copy can
    // be the last frame's under this frame's camera (taken from it, the distance was learnt wrong and the snow round the
    // skater went, 2026-11-16). Drawn inside on every frame, the light was never measured at all.
    const std::size_t measured_at = s.allocators.size() + slot;
    // (The slot is free by now: its list has run, past its fence, or was thrown away, which left nothing waiting.)
    if (s.measure_waiting[measured_at]) {
        if (s.inside.fence[slot] != 0) take_light(s, s.measure_cpu + measured_at * measure_slice);
        s.measure_waiting[measured_at] = false;
    }
    return slot;
}

// The plugins' shaders drawn inside a game's list, into `picture` (the world's, of the kind locked onto, in `before`, which
// the game's own barrier is about to move to being read). Under s's lock, on the game's recording thread. True when drawn.
bool draw_inside(Shared& s, ID3D12GraphicsCommandList* list, ID3D12Resource* picture, D3D12_RESOURCE_STATES before,
                 void(STDMETHODCALLTYPE* barrier)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*)) {
    if (!barrier || !following() || s.failed || !s.device || !s.locked || !s.picture || !s.root || !s.upload_cpu || !s.views || !s.targets) return false;
    const auto known = list_states.find(list);
    if (known == list_states.end() || !known->second.complete || !latest_reset(list, known->second.reset)) return false;
    // A copy of the depth, this frame's or up to six frames old (as record_shader has it): without one, only the layers that
    // read no depth.
    const bool depth_ok = s.depth_copy && s.stencil_copy && s.depth_copied_frame <= s.frame && s.frame - s.depth_copied_frame <= 6;
    const auto desc = picture->GetDesc();
    // A picture of the kind the copy is made from (as shown, the copy is 16-bit float: not the game's format).
    if (desc.Width != s.picture_desc.Width || desc.Height != s.picture_desc.Height || desc.Format != s.picture_source ||
        !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))
        return false;
    const float width = static_cast<float>(desc.Width), height = static_cast<float>(desc.Height);
    const auto projector = camera_now(s, width, height);
    if (!projector) return false;
    auto& a = asked();
    std::lock_guard asked_lock(a.mutex);
    const Drawn drawn = ready_layers(s, a, depth_ok, s.colour_format, false, desc.Width, desc.Height);
    if (!drawn.count) return false;
    // The copy as record_shader last made it: one not made for what these layers ask (as shown, its mips) waits for it.
    if ((drawn.shown && (!s.picture_shown || !s.shown_pipeline || !s.copy_pipeline)) || (drawn.mips && s.picture_mips < 2) ||
        (s.picture_shown && !s.copy_pipeline))
        return false;
    // A slot the GPU is done with (take_inside_slot). None free: not drawn inside.
    const auto taken = take_inside_slot(s, a);
    if (!taken) {
        s.why = "the draws inside the game's lists are all still in use";
        return false;
    }
    const std::size_t slot = *taken;
    const std::size_t measured_at = s.allocators.size() + slot;
    const bool measure_here = s.measure && s.measure_pipeline && s.measure_cpu && s.fence;
    const auto camera = picture_camera(s, *projector);
    const bool have_last = s.last_drawn_frame + 1 == s.frame;
    const std::size_t part = s.allocators.size() + slot; // the upload buffer's parts after the allocators'
    std::uint8_t* const slice = s.upload_cpu + part * upload_slice;
    std::array<UINT64, most_layers> data_at{};
    const CopyOf c = picture_copy(s, picture);
    fill_slice(s, a, drawn, slice, s.inside_data_uploaded[slot], s.inside_heights_uploaded[slot], data_at, camera.camera, camera.focal, width, height,
               have_last, c.mips);
    // Views (write_part_views): the copy's mips, this picture, then each layer's block, in this draw's own part after the
    // allocators'.
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT first_view = views_each * static_cast<UINT>(part);
    auto view = s.views->GetCPUDescriptorHandleForHeapStart();
    view.ptr += SIZE_T{view_step} * first_view;
    write_part_views(s, view, view_step, c, drawn);
    {
        auto memory_view = view;
        memory_view.ptr += SIZE_T{view_step} * memory_views_first;
        create_memory_views(s, memory_view, drawn.memory);
    }
    // The target: the picture (the RTV heap's second slot).
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = s.colour_format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T{s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)};
    s.device->CreateRenderTargetView(picture, &target_view, target);

    drawing_inside = true;
    const auto move = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = resource;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = from;
        b.Transition.StateAfter = to;
        barrier(list, 1, &b); // straight to the game's list, past the depth tap
    };
    const auto move_mip = [&](UINT mip, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = s.picture.Get();
        b.Transition.Subresource = mip;
        b.Transition.StateBefore = from;
        b.Transition.StateAfter = to;
        barrier(list, 1, &b);
    };
    const auto upload = s.upload->GetGPUVirtualAddress() + part * upload_slice;
    auto part_views = s.views->GetGPUDescriptorHandleForHeapStart();
    part_views.ptr += UINT64{view_step} * first_view;
    auto table = part_views;
    table.ptr += UINT64{view_step} * layer_block(0);
    // The copy for the first layer, then the measurements on it (only its brightness is read from them: take_inside_slot),
    // then the layers, each timed on the game's list itself, as record_shader's are on ours: this slot's timestamps, read
    // back once the list has run (take_inside_slot), against the budget with the body pass's (the review, 2026-12-03).
    move(picture, before, D3D12_RESOURCE_STATE_RENDER_TARGET);
    CopyRun run;
    prepare_copy(s, list, c, run, *drawn.shader[0], picture, upload, part_views, s.shown_pipeline.Get(), move, move_mip);
    begin_layers(s, list, upload, table, part_views, 0, measure_here, measured_at, move);
    draw_layers(s, list, drawn, picture, target, upload, data_at, desc.Width, desc.Height, inside_stamp(slot), c, run, part_views, s.shown_pipeline.Get(),
                memory_targets_inside, move, move_mip);
    {
        // The memories this draw swapped, kept for its slot until its batch is submitted: thrown away with the game's
        // recording, their history is not what the swap says (layer_memories.h).
        Shared::Memories::Ids swapped{};
        for (std::size_t i = 0; i < drawn.count; ++i)
            if (drawn.memory[i]) swapped[i] = drawn.shader[i]->id;
        s.memories.recorded(slot, swapped);
    }
    s.inside_timer_waiting[slot] = s.timer_heap != nullptr;
    s.inside_timer_layers[slot] = times_of(drawn);
    if (measure_here) {
        s.measure_waiting[measured_at] = true;
        s.measure_anchored[measured_at] = false; // (its near distance's points are not read)
        s.measure_fresh[measured_at] = false;
    }
    // In use from now until its list is submitted and the GPU is past it (its fence, set as the batch goes), or the game
    // throws the list away (hooked_reset).
    s.inside.record(slot, list);
    count_unsubmitted(s);
    s.inside_last_slot = slot;
    move(picture, D3D12_RESOURCE_STATE_RENDER_TARGET, before);
    finish_copy(c, run, move, move_mip);
    restore(list, known->second);
    drawing_inside = false;
    s.last_drawn_frame = s.frame;
    return true;
}

// ---- drawn into a replay export's own video frames (set's `frame`) -------------------------------------------------
// A shader that grades or bends the finished picture can be drawn into each of an export's video frames as the game finishes
// it, on the list that films it, rather than into the world's picture: the game makes the video's frames in ways of its
// own (with a picture shape, from a scene finished before the frame on that list, post-processed and scaled to the video's
// size: drawn into the world's picture, the video went without it on most frames, 2026-11-22), and the frame is where they
// all end. t0 is the frame as the screen shows it (its sRGB undone), with mips for a layer that asked; reskate_display.x is
// 2 and reskate_unshown writes the screen's sRGB back. Drawn as draw_inside draws: in the game's list, its state put back
// after.
bool build_frame_copy(Shared& s, const D3D12_RESOURCE_DESC& frame, bool mips) {
    const UINT levels = mips ? mips_for(frame.Width, frame.Height) : 1;
    if (s.frame_copy && s.frame_desc.Width == frame.Width && s.frame_desc.Height == frame.Height && s.frame_mips == levels) return true;
    retire(s, s.frame_copy); // (a draw into a frame not yet submitted may still read it)
    s.frame_copy.Reset();
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = frame.Width;
    desc.Height = frame.Height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = static_cast<UINT16>(levels);
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&s.frame_copy)))) {
        s.frame_copy.Reset();
        return false;
    }
    s.frame_desc = desc;
    s.frame_mips = levels;
    return true;
}
bool draw_frame(Shared& s, ID3D12GraphicsCommandList* list, ID3D12Resource* frame, D3D12_RESOURCE_STATES before,
                void(STDMETHODCALLTYPE* barrier)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*)) {
    if (!barrier || !following() || s.failed || !s.device || !s.root || !s.upload_cpu || !s.views || !s.targets || !s.timer_heap || !s.timer_readback)
        return false;
    const auto known = list_states.find(list);
    if (known == list_states.end() || !known->second.complete || !latest_reset(list, known->second.reset)) return false;
    const auto desc = frame->GetDesc();
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return false;
    const float width = static_cast<float>(desc.Width), height = static_cast<float>(desc.Height);
    const auto projector = camera_now(s, width, height);
    if (!projector) return false;
    auto& a = asked();
    std::lock_guard asked_lock(a.mutex);
    const bool depth_ok = s.depth_copy && s.stencil_copy && s.depth_copied_frame <= s.frame && s.frame - s.depth_copied_frame <= 6;
    const Drawn drawn = ready_layers(s, a, depth_ok, DXGI_FORMAT_B8G8R8A8_UNORM, true, desc.Width, desc.Height);
    if (!drawn.count) return false;
    if (!build_frame_copy(s, desc, drawn.mips) || !build_single(s, "ps_frame", DXGI_FORMAT_R16G16B16A16_FLOAT, s.frame_pipeline)) return false;
    if (s.frame_mips > 1 && !build_single(s, "ps_down", DXGI_FORMAT_R16G16B16A16_FLOAT, s.down_pipeline, &s.down_format)) return false;
    // A slot the GPU is done with, as draw_inside takes one (take_inside_slot).
    const auto taken = take_inside_slot(s, a);
    if (!taken) return false;
    const std::size_t slot = *taken;
    auto camera = picture_camera(s, *projector);
    // The depth copy's own view (picture_camera, with the body) gives its focal length for the depth's height: the video
    // frame is another size (the world's picture scaled to it), so for the frame's height. The guess is the frame's already.
    if (body_wanted.load() && s.depth_view.camera_known && s.depth_copy) {
        const auto depth_height = static_cast<float>(s.depth_copy->GetDesc().Height);
        if (depth_height > 0.0f) camera.focal *= height / depth_height;
    }
    const std::size_t part = s.allocators.size() + slot;
    std::uint8_t* const slice = s.upload_cpu + part * upload_slice;
    std::array<UINT64, most_layers> data_at{};
    const CopyOf c{s.frame_copy.Get(), s.frame_desc, s.frame_mips, DXGI_FORMAT_R16G16B16A16_FLOAT, frame, DXGI_FORMAT_B8G8R8A8_UNORM};
    fill_slice(s, a, drawn, slice, s.inside_data_uploaded[slot], s.inside_heights_uploaded[slot], data_at, camera.camera, camera.focal, width, height, false,
               c.mips);
    // reskate_display for each layer: an export's video frame (2: the screen's sRGB), as shown.
    for (std::size_t i = 0; i < drawn.count; ++i) {
        float display[4]{};
        std::uint8_t* const at = slice + i * cbuffer_bytes + display_at * sizeof(float);
        std::memcpy(display, at, sizeof(display));
        display[0] = 2.0f;
        display[3] = 1.0f;
        std::memcpy(at, display, sizeof(display));
    }
    const UINT view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT first_view = views_each * static_cast<UINT>(part);
    auto view = s.views->GetCPUDescriptorHandleForHeapStart();
    view.ptr += SIZE_T{view_step} * first_view;
    write_part_views(s, view, view_step, c, drawn);
    {
        auto memory_view = view; // (no memories for an export's frames: views of nothing, every table set)
        memory_view.ptr += SIZE_T{view_step} * memory_views_first;
        create_memory_views(s, memory_view, {});
    }
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    auto target = s.targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T{s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)};
    s.device->CreateRenderTargetView(frame, &target_view, target);

    drawing_inside = true;
    const auto move = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = resource;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = from;
        b.Transition.StateAfter = to;
        barrier(list, 1, &b); // straight to the game's list, past the depth tap
    };
    const auto move_mip = [&](UINT mip, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = s.frame_copy.Get();
        b.Transition.Subresource = mip;
        b.Transition.StateBefore = from;
        b.Transition.StateAfter = to;
        barrier(list, 1, &b);
    };
    const auto upload = s.upload->GetGPUVirtualAddress() + part * upload_slice;
    auto part_views = s.views->GetGPUDescriptorHandleForHeapStart();
    part_views.ptr += UINT64{view_step} * first_view;
    auto table = part_views;
    table.ptr += UINT64{view_step} * layer_block(0);
    // The frame into the copy for the first layer (ps_frame: every layer drawn into frames asked for the picture as shown),
    // then the layers, each timed as draw_inside's are: an export's draws count against the budget as the screen's do.
    move(frame, before, D3D12_RESOURCE_STATE_RENDER_TARGET);
    CopyRun run;
    prepare_copy(s, list, c, run, *drawn.shader[0], frame, upload, part_views, s.frame_pipeline.Get(), move, move_mip);
    begin_layers(s, list, upload, table, part_views, 0, false, s.allocators.size() + slot, move);
    draw_layers(s, list, drawn, frame, target, upload, data_at, desc.Width, desc.Height, inside_stamp(slot), c, run, part_views, s.frame_pipeline.Get(),
                memory_targets_ours, move, move_mip);
    s.inside_timer_waiting[slot] = s.timer_heap != nullptr;
    s.inside_timer_layers[slot] = times_of(drawn);
    // In use from now until its list is submitted and the GPU is past it, or the game throws the list away, as draw_inside's.
    s.inside.record(slot, list);
    count_unsubmitted(s);
    s.inside_last_slot = slot;
    move(frame, D3D12_RESOURCE_STATE_RENDER_TARGET, before);
    finish_copy(c, run, move, move_mip);
    restore(list, known->second);
    drawing_inside = false;
    if (!s.said_frame) {
        s.said_frame = true;
        logging::printf(logging::Level::info, logging::Channel::graphics, "World shader: drawn into a replay export's own video frames (%llux%u).",
                        static_cast<unsigned long long>(desc.Width), desc.Height);
    }
    return true;
}

bool depth_shaped(const D3D12_RESOURCE_DESC& d, std::uint32_t width, std::uint32_t height) {
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !(d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) || d.SampleDesc.Count != 1 ||
        d.DepthOrArraySize != 1 || !width || !height)
        return false;
    if (d.Format != DXGI_FORMAT_R32G8X24_TYPELESS && d.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT && d.Format != DXGI_FORMAT_R32_TYPELESS &&
        d.Format != DXGI_FORMAT_D32_FLOAT)
        return false;
    // The screen's shape (a render scale below 100% gives a smaller one), at least half its width:
    // the shadow maps are square.
    const double screen = static_cast<double>(width) / height, ours = static_cast<double>(d.Width) / d.Height;
    return std::abs(ours - screen) < 0.02 * screen && d.Width * 2 >= width;
}

} // namespace
// The hooks and ReSkate's own shaders' compile, the first time a plugin asks for a world shader (and the overlay's
// graphics are up): a player whose plugins draw none has none of them. Installed at the overlay's start, every player had
// them. One function, through the table every one of the runtime's queues shares (found through the overlay's
// own): ExecuteCommandLists, the shader's moment (the rest it sees through the depth tap's ResourceBarrier hook).
// The game is running by then, so in a HookBatch. It is hooked where it is; where its code cannot be (Proton's
// D3D12, vkd3d-proton, refused one on a Steam Deck, 2026-11-13), its slot in the table is pointed at ours instead:
// calls through the interface, which are what the game makes, come to us the same.
static void ensure_hooks() noexcept {
    static std::mutex mutex;
    static bool hooked{};
    std::lock_guard once(mutex);
    void** const queues = queue_table.load();
    if (hooked || !queues) return;
    hooked = true;
    try {
        start_compiling();
        const auto hook = [](void** table, std::size_t slot, void* detour, auto& original, const char* name) {
            using Fn = std::remove_reference_t<decltype(original.load())>;
            void* const target = table[slot];
            void* trampoline{};
            if (hook_prepare(target, detour, &trampoline) == HookOk) {
                original.store(reinterpret_cast<Fn>(trampoline));
                if (hook_enable(target) == HookOk) return true; // (queued: the batch attaches it)
                original.store(nullptr);
            }
            // What the detour passes on to, stored before the slot is pointed at the detour: the game's render threads
            // come through these slots thousands of times a frame, and one that came between the two called nothing.
            original.store(reinterpret_cast<Fn>(target));
            if (patch_table_slot(name, &table[slot], target, detour) == HookOk) {
                logging::printf(logging::Level::info, logging::Channel::graphics, "World shader: %s is followed through its table slot.", name);
                return true;
            }
            original.store(nullptr);
            logging::printf(logging::Level::warning, logging::Channel::graphics, "World shader: %s hook could not be put in place.", name);
            return false;
        };
        bool ok = false;
        {
            HookBatch batch;
            ok = hook(queues, queue_execute, reinterpret_cast<void*>(&hooked_execute), original_execute, "ExecuteCommandLists");
            // What the game sets on its lists, for a draw inside one (draw_inside). Without all of them it is never drawn
            // inside one, and the shader goes on as before.
            if (void** const lists = list_table.load(); ok && lists) {
                bool all = true;
                all = hook(lists, list_reset, reinterpret_cast<void*>(&hooked_reset), original_reset, "Reset") && all;
                all = hook(lists, list_clear_state, reinterpret_cast<void*>(&hooked_clear_state), original_clear_state, "ClearState") && all;
                all = hook(lists, list_topology, reinterpret_cast<void*>(&hooked_topology), original_topology, "IASetPrimitiveTopology") && all;
                all = hook(lists, list_viewports, reinterpret_cast<void*>(&hooked_viewports), original_viewports, "RSSetViewports") && all;
                all = hook(lists, list_scissors, reinterpret_cast<void*>(&hooked_scissors), original_scissors, "RSSetScissorRects") && all;
                all = hook(lists, list_pipeline, reinterpret_cast<void*>(&hooked_pipeline), original_pipeline, "SetPipelineState") && all;
                all = hook(lists, list_bundle, reinterpret_cast<void*>(&hooked_bundle), original_bundle, "ExecuteBundle") && all;
                all = hook(lists, list_heaps, reinterpret_cast<void*>(&hooked_heaps), original_heaps, "SetDescriptorHeaps") && all;
                all = hook(lists, list_root_signature, reinterpret_cast<void*>(&hooked_root_signature<original_root_signature, false>),
                           original_root_signature, "SetGraphicsRootSignature") && all;
                all = hook(lists, list_table_slot, reinterpret_cast<void*>(&hooked_table<original_table, false>), original_table,
                           "SetGraphicsRootDescriptorTable") && all;
                all = hook(lists, list_constant, reinterpret_cast<void*>(&hooked_constant<original_constant, false>), original_constant,
                           "SetGraphicsRoot32BitConstant") && all;
                all = hook(lists, list_constants, reinterpret_cast<void*>(&hooked_constants<original_constants, false>), original_constants,
                           "SetGraphicsRoot32BitConstants") && all;
                all = hook(lists, list_cbv, reinterpret_cast<void*>(&hooked_address<original_cbv, 3, false>), original_cbv,
                           "SetGraphicsRootConstantBufferView") && all;
                all = hook(lists, list_srv, reinterpret_cast<void*>(&hooked_address<original_srv, 4, false>), original_srv,
                           "SetGraphicsRootShaderResourceView") && all;
                all = hook(lists, list_uav, reinterpret_cast<void*>(&hooked_address<original_uav, 5, false>), original_uav,
                           "SetGraphicsRootUnorderedAccessView") && all;
                all = hook(lists, list_compute_root_signature, reinterpret_cast<void*>(&hooked_root_signature<original_compute_root_signature, true>),
                           original_compute_root_signature, "SetComputeRootSignature") && all;
                all = hook(lists, list_compute_table, reinterpret_cast<void*>(&hooked_table<original_compute_table, true>), original_compute_table,
                           "SetComputeRootDescriptorTable") && all;
                all = hook(lists, list_compute_constant, reinterpret_cast<void*>(&hooked_constant<original_compute_constant, true>),
                           original_compute_constant, "SetComputeRoot32BitConstant") && all;
                all = hook(lists, list_compute_constants, reinterpret_cast<void*>(&hooked_constants<original_compute_constants, true>),
                           original_compute_constants, "SetComputeRoot32BitConstants") && all;
                all = hook(lists, list_compute_cbv, reinterpret_cast<void*>(&hooked_address<original_compute_cbv, 3, true>), original_compute_cbv,
                           "SetComputeRootConstantBufferView") && all;
                all = hook(lists, list_compute_srv, reinterpret_cast<void*>(&hooked_address<original_compute_srv, 4, true>), original_compute_srv,
                           "SetComputeRootShaderResourceView") && all;
                all = hook(lists, list_compute_uav, reinterpret_cast<void*>(&hooked_address<original_compute_uav, 5, true>), original_compute_uav,
                           "SetComputeRootUnorderedAccessView") && all;
                all = hook(lists, list_targets, reinterpret_cast<void*>(&hooked_targets), original_targets, "OMSetRenderTargets") && all;
                lists_followed.store(all);
            }
        }
        if (!ok) say_failed("its D3D12 hooks are not all in place.");
        else logging::write(logging::Level::info, logging::Channel::graphics, "World shader: hooks installed, as a plugin asked for a world shader.");
    } catch (...) {}
}

// HLSL compiled on a thread of its own; the program is ready or refused when it is done.
static void compile(std::shared_ptr<Program> program, std::string name, std::shared_ptr<const std::string> bytes) {
    std::thread([program = std::move(program), name = std::move(name), bytes = std::move(bytes)] {
        // As the screen shader's is (plugin_shader_compile.h): DXIL with the game's own compiler where it loads, else
        // DXBC. It was DXBC with the older compiler always, which took 65 s on a large shader (2026-11-15).
        plugin_shader_compile::Result made;
        try {
            made = plugin_shader_compile::compile_pixel_shader(prelude() + *bytes, name);
        } catch (...) {
            made.error = "an exception was raised";
        }
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        if (!made.code.empty()) {
            program->code = std::move(made.code);
            program->dxil = made.dxil; // (its pipeline takes the DXIL vertex shader then: plugin_pipeline)
            program->state = Program::State::ready;
        } else {
            refuse(*program, name, "it did not compile: " + made.error);
        }
    }).detach();
}

std::string set(std::string_view owner, std::string_view name, std::shared_ptr<const std::string> bytes, Kind kind,
                const std::array<float, value_count>& values, bool heights, bool body, std::size_t data_most, int layer, bool mips, bool shown, bool frame,
                bool depth, bool memory) noexcept {
    try {
        shader_choices::load(); // the player's say, before the lock (it is given through set_choices)
        if (!bytes) return "it has no content";
        if (data_most == 0 || data_most % 16 != 0 || data_most > largest_data_bytes) return "its data_most is whole float4s, at most 256 KB";
        if (layer < lowest_layer || layer > highest_layer) return std::format("its layer is from {} to {}", lowest_layer, highest_layer);
        auto& a = asked();
        std::shared_ptr<Program> start; // an HLSL program to compile, outside the lock
        {
            std::lock_guard lock(a.mutex);
            Shader* sh = shader_of(a, owner);
            // (A refused layer takes no place and no room: it is never drawn again this run. Nor does one the player turned
            // off: one of those is taken whatever the others take, and waits for a place once turned back on.)
            const auto gone = [&](const Shader& one) { return !live(a, one); };
            const bool turned_off = screen_shader::detail::listed(a.player_off, owner);
            const auto taking = static_cast<std::size_t>(std::count_if(a.shaders.begin(), a.shaders.end(), [&](const Shader& one) { return !gone(one); }));
            if (!turned_off && (!sh || gone(*sh)) && taking >= most_layers) // (one of its own refused takes a place again with another file)
                return std::format("{} other plugins' world shaders are on (at most {} at once)", taking, most_layers);
            // The data's room, with the others' (data_pool_bytes in all).
            if (const auto fit = screen_shader::detail::data_fits(a.shaders, owner, data_most, data_pool_bytes, gone); !turned_off && !fit.fits)
                return std::format("the other world shaders on leave {} KB for its data, not the {:g} KB of its data_most", fit.left / 1024,
                                   static_cast<double>(data_most) / 1024.0);
            const std::uint64_t key = key_of(name, *bytes);
            auto& program = a.programs[key];
            if (!program) {
                program = std::make_shared<Program>();
                if (kind == Kind::hlsl) {
                    start = program;
                } else {
                    program->code = *bytes;
                    program->dxil = kind == Kind::dxil;
                    program->state = Program::State::ready;
                }
            }
            if (program->state == Program::State::refused) return program->why;
            const auto& budget = a.budgets.of(owner, key);
            if (budget.refused) return budget.why;
            if (!sh) {
                // A new layer, with no data yet, after those turned on before it in its layer.
                sh = &a.shaders.emplace_back();
                sh->owner = std::string(owner);
                sh->id = ++a.counter;
                sh->arrival = sh->id;
                sh->data_version = ++a.counter;
            }
            if (sh->budget != budget.tag) sh->cost_ms.reset();
            sh->data_most = data_most;
            if (sh->data.size() > data_most) sh->data.resize(data_most), sh->data_version = ++a.counter; // (cut to a smaller room)
            sh->name = std::string(name);
            sh->key = key;
            sh->budget = budget.tag;
            sh->layer = layer;
            sh->heights = heights;
            sh->body = body;
            sh->mips = mips;
            sh->shown = shown;
            sh->frame = frame;
            sh->depth = depth;
            sh->memory = memory;
            for (std::size_t i = 0; i < value_count; ++i) sh->values[i] = std::isfinite(values[i]) ? values[i] : 0.0f;
            settle(a); // (sh points elsewhere after this)
        }
        if (start) compile(std::move(start), std::string(name), std::move(bytes));
        ensure_hooks();
        return {};
    } catch (...) {
        return "it could not be taken";
    }
}
void clear(std::string_view owner) noexcept {
    try {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        std::erase_if(a.shaders, [&](const Shader& sh) { return owner.empty() || sh.owner == owner; }); // (its pictures go with it: upload_images)
        settle(a);
    } catch (...) {}
}
namespace {
// A picture's decoding ended, with its pixels or without: it counts no more against those being decoded, and it is
// ready, or failed (said in the log). On the thread that decoded it.
void picture_decoded(Image& image, bool decoded, overlay::detail::CardPixels& pixels) noexcept {
    try {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        a.image_starts.decoded();
        if (decoded) {
            image.rgba = std::move(pixels.rgba);
            image.width = pixels.width;
            image.height = pixels.height;
            image.state = Image::State::ready;
        } else {
            image.state = Image::State::failed;
            logging::write(logging::Level::warning, logging::Channel::graphics,
                           std::format("World shader: the picture {} is not one of at most {} x {} pixels it can read.", image.name, most_image_side,
                                       most_image_side));
        }
    } catch (...) {}
}
// A picture decoded from its file's bytes on a thread of its own (a big one takes a while, and the plugin's call does not
// wait for it), into its pixels (picture_decoded). False when no thread could be made: it is not decoding then.
bool decode_picture(const std::shared_ptr<Image>& image) {
    try {
        std::thread([image] {
            overlay::detail::CardPixels pixels;
            bool decoded = false;
            try {
                decoded = image->bytes && overlay::detail::decode_picture_within(*image->bytes, pixels, most_image_side) && pixels.width && pixels.height;
            } catch (...) {}
            picture_decoded(*image, decoded, pixels);
        }).detach();
        return true;
    } catch (...) {
        return false;
    }
}
} // namespace
std::string set_image(std::string_view owner, std::size_t slot, std::string_view name, std::shared_ptr<const std::string> bytes) noexcept {
    try {
        if (slot >= image_count) return "a world shader has pictures 0 to 3";
        auto& a = asked();
        std::shared_ptr<Image> start; // a picture to decode, outside the lock
        {
            std::lock_guard lock(a.mutex);
            Shader* const sh = shader_of(a, owner);
            if (!sh) return "the plugin has no world shader on";
            if (!bytes || bytes->empty()) {
                sh->images[slot].reset();
                return {};
            }
            if (bytes->size() > most_image_bytes) return "a world shader's picture is at most 16 MB";
            const std::uint64_t key = key_of(name, *bytes);
            if (const auto& kept = sh->images[slot]; kept && kept->key == key) {
                if (kept->state == Image::State::failed) return "it is not a picture of at most 4096 x 4096 pixels (PNG, JPEG or BMP)";
                return {}; // the same picture: kept as it is
            }
            // A new one: within the caps on starting and decoding pictures, else refused (the slot keeps its own).
            if (auto why = a.image_starts.start(static_cast<double>(GetTickCount64())); !why.empty()) return why;
            start = std::make_shared<Image>();
            start->name = std::string(name);
            start->key = key;
            start->version = ++a.counter;
            start->bytes = bytes;
            sh->images[slot] = start;
        }
        if (!decode_picture(start)) {
            // No thread: the slot is let go (asked again, it starts anew), and the picture counts no more.
            std::lock_guard lock(a.mutex);
            a.image_starts.decoded();
            if (Shader* const sh = shader_of(a, owner); sh && sh->images[slot] == start) sh->images[slot].reset();
            return "it could not be taken";
        }
        return {};
    } catch (...) {
        return "it could not be taken";
    }
}
std::vector<Layer> layers() noexcept {
    std::vector<Layer> out;
    try {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        for (const auto& sh : a.shaders) {
            const std::string* why = refused_why(a, sh);
            const bool off = screen_shader::detail::listed(a.player_off, sh.owner);
            out.push_back({sh.owner, sh.name, sh.layer, sh.cost_ms,
                           why                 ? Layer::State::refused
                           : !off && !sh.placed ? Layer::State::no_room
                           : a.programs.find(sh.key)->second->state == Program::State::ready ? Layer::State::ready
                                                                                             : Layer::State::compiling,
                           off, why ? *why : std::string()});
        }
    } catch (...) {}
    return out;
}
void set_choices(std::vector<std::string> order, std::vector<std::string> off) noexcept {
    try {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        a.player_order = std::move(order);
        a.player_off = std::move(off);
        settle(a);
    } catch (...) {}
}
void allow_heavy() noexcept {
    try {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        // (A layer stopped for its time gave back its place and its room for data, and others may have taken them since:
        // let back, it takes only a place still free, else waits for one (settle).)
        a.budgets.each([](screen_shader::detail::Budget& budget) {
            budget.refused = false;
            budget.why.clear();
            budget.restart();
        });
        a.together = {};
        settle(a); // (their places, and their body asked for again)
        logging::write(logging::Level::info, logging::Channel::graphics, "World shaders: none is stopped for its time on the GPU now (the player's choice).");
    } catch (...) {}
}
std::string set_data(std::string_view owner, std::shared_ptr<const std::string> bytes, std::optional<std::size_t> at) noexcept {
    try {
        auto& a = asked();
        std::lock_guard lock(a.mutex);
        Shader* const sh = shader_of(a, owner);
        if (!sh) return "the plugin has no world shader on";
        const auto room = [&] { return std::format("at most {} KB (data_most)", sh->data_most / 1024.0); };
        if (!bytes) {
            sh->data.clear();
        } else if (bytes->size() % 16 != 0) {
            return "a world shader's data is whole float4s";
        } else if (!at) {
            if (bytes->size() > sh->data_most) return "a world shader's data is " + room();
            sh->data.assign(*bytes);
        } else {
            // (Counted in float4s, so a place far out cannot overflow.)
            const std::size_t room_floats4 = sh->data_most / 16, floats4 = bytes->size() / 16;
            if (*at > room_floats4 || floats4 > room_floats4 - *at) return "a world shader's data, with the float4s from " + std::to_string(*at) + ", is " + room();
            const std::size_t end = (*at + floats4) * 16;
            if (sh->data.size() < end) sh->data.resize(end, '\0');
            std::memcpy(sh->data.data() + *at * 16, bytes->data(), bytes->size());
        }
        sh->data_version = ++a.counter;
        return {};
    } catch (...) {
        return "it could not be taken";
    }
}
void set_anchor(std::string_view owner, std::optional<std::array<float, 3>> at) noexcept {
    auto& a = asked();
    std::lock_guard lock(a.mutex);
    Shader* const sh = shader_of(a, owner);
    if (!sh) return;
    sh->anchor = at;
    sh->anchor_until = at ? GetTickCount64() + 300 : 0;
}
double clock_seconds() noexcept { return std::fmod(static_cast<double>(now_us()) / 1e6, 1000.0); }
std::optional<double> cost_ms(std::string_view owner) noexcept {
    auto& a = asked();
    std::lock_guard lock(a.mutex);
    const Shader* const sh = shader_of(a, owner);
    return sh ? sh->cost_ms : std::nullopt;
}
void measure_heights(GroundTop ground_top) noexcept {
    try {
        if (!ground_top) return;
        auto& a = asked();
        std::array<float, 3> eye{};
        std::array<std::size_t, 2> next{};
        bool measuring = wanted.load() && allowed.load();
        {
            std::lock_guard lock(a.mutex);
            measuring = measuring && heights_wanted(a) && a.eye_known;
            eye = a.eye, next = a.heights_next;
        }
        // What this thread has measured, by slot: which cell, and its highest surface (the same as a.heights_cells,
        // without its lock). And each grid's window offsets, nearest the middle first.
        struct Known {
            std::vector<std::array<int, 2>> cell;
            std::vector<float> top;
            std::vector<bool> measured;
            std::vector<std::array<int, 2>> nearest_first;
            std::array<int, 2> complete_at{}; // the window's first cell when all of it was last found measured
            bool complete{};
        };
        static std::array<Known, 2> known;
        static std::uint64_t near_top_at{};
        static bool near_changed{};
        static bool any_measured{};
        // Not measuring (out of play: a menu, a level loading; or no shader asking for them), all of it is forgotten:
        // another level's heights are not this one's.
        if (!measuring) {
            if (any_measured) {
                any_measured = false;
                for (auto& k : known) {
                    std::fill(k.measured.begin(), k.measured.end(), false);
                    k.complete = false;
                }
                std::lock_guard lock(a.mutex);
                for (auto& grid_cells : a.heights_cells) std::fill(grid_cells.begin(), grid_cells.end(), std::array<float, 4>{});
                std::fill(a.heights_near_top.begin(), a.heights_near_top.end(), 1e30f);
                ++a.heights_version;
            }
            return;
        }
        // This tick's rays: at most height_tick_budget_ms of them, and how long they took (said every 600 frames).
        struct Timed {
            std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
            std::uint64_t rays{};
            double ms() const { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); }
            ~Timed() {
                const auto us = static_cast<std::uint64_t>(ms() * 1000.0);
                height_us_total.fetch_add(us), height_rays.fetch_add(rays), height_ticks.fetch_add(1);
                for (auto most = height_us_most.load(); us > most && !height_us_most.compare_exchange_weak(most, us);) {}
            }
        } timed;
        std::array<std::vector<std::pair<std::size_t, std::array<float, 4>>>, 2> found;
        std::array<int, 2> near_first{};
        for (std::size_t g = 0; g < height_grids.size(); ++g) {
            const auto& grid = height_grids[g];
            const auto cells = height_cells_of(grid);
            auto& k = known[g];
            if (k.cell.empty()) {
                k.cell.assign(cells, {0, 0});
                k.top.assign(cells, -1e30f);
                k.measured.assign(cells, false);
                for (int dz = 0; dz < grid.cells; ++dz)
                    for (int dx = 0; dx < grid.cells; ++dx) k.nearest_first.push_back({dx, dz});
                const int middle = grid.cells / 2;
                std::stable_sort(k.nearest_first.begin(), k.nearest_first.end(), [&](const auto& p, const auto& q) {
                    return (p[0] - middle) * (p[0] - middle) + (p[1] - middle) * (p[1] - middle) <
                           (q[0] - middle) * (q[0] - middle) + (q[1] - middle) * (q[1] - middle);
                });
            }
            const int first_x = static_cast<int>(std::floor(eye[0] / grid.size)) - grid.cells / 2;
            const int first_z = static_cast<int>(std::floor(eye[2] / grid.size)) - grid.cells / 2;
            if (g == 0) near_first = {first_x, first_z};
            const auto slot_of = [&](int cell_x, int cell_z) {
                return static_cast<std::size_t>(((cell_x % grid.cells) + grid.cells) % grid.cells +
                                                (((cell_z % grid.cells) + grid.cells) % grid.cells) * grid.cells);
            };
            // One cell's ray, if the tick's time allows (the clock is read here, before a ray, only: read for each
            // of the 16,384 cells looked over, the ones skipped too, it took the budget on a slow CPU). False when
            // the time is up: the rest next tick.
            bool out_of_time = false;
            const auto measure = [&](int cell_x, int cell_z) {
                if (out_of_time || timed.ms() >= height_tick_budget_ms) {
                    out_of_time = true;
                    return false;
                }
                ++timed.rays;
                any_measured = true;
                const float x = (static_cast<float>(cell_x) + 0.5f) * grid.size, z = (static_cast<float>(cell_z) + 0.5f) * grid.size;
                const auto top = ground_top(x, z, eye[1] + height_reach, eye[1] - height_reach);
                const auto slot = slot_of(cell_x, cell_z);
                const float value = top ? *top : -1e30f;
                if (k.measured[slot] && k.cell[slot] == std::array<int, 2>{cell_x, cell_z} && k.top[slot] == value) return true; // no change
                k.cell[slot] = {cell_x, cell_z}, k.top[slot] = value, k.measured[slot] = true;
                found[g].push_back({slot, {value, static_cast<float>(cell_x), static_cast<float>(cell_z), 1.0f}});
                if (g == 0) near_changed = true;
                return true;
            };
            // The window's cells not measured yet, the nearest first (none to look for while the window has not
            // moved since all of it was).
            if (!k.complete || k.complete_at != std::array<int, 2>{first_x, first_z}) {
                int left = grid.new_tick;
                for (const auto& [dx, dz] : k.nearest_first) {
                    if (left <= 0) break;
                    const int cell_x = first_x + dx, cell_z = first_z + dz;
                    const auto slot = slot_of(cell_x, cell_z);
                    if (k.measured[slot] && k.cell[slot] == std::array<int, 2>{cell_x, cell_z}) continue;
                    if (!measure(cell_x, cell_z)) break;
                    --left;
                }
                k.complete = left > 0 && !out_of_time;
                k.complete_at = {first_x, first_z};
            }
            // And some again, in turn.
            for (int again = 0; again < grid.again_tick; ++again) {
                const auto n = (next[g] + static_cast<std::size_t>(again)) % cells;
                if (!measure(first_x + static_cast<int>(n % static_cast<std::size_t>(grid.cells)), first_z + static_cast<int>(n / static_cast<std::size_t>(grid.cells))))
                    break;
            }
            next[g] = (next[g] + static_cast<std::size_t>(grid.again_tick)) % cells;
        }
        // The near grid's highest surface over each block and those round it (height_block), at most four times a
        // second: a cell of the window not measured yet counts as something over everything (unknown).
        std::vector<float> near_top;
        const auto now = GetTickCount64();
        if (near_changed && now - near_top_at >= 250) {
            near_changed = false;
            near_top_at = now;
            const auto& grid = height_grids[0];
            const auto& k = known[0];
            const int n = grid.cells;
            // The highest of each block, then of each block and those round it (blocks wrap round: across the
            // window's edge it only takes in more, so it is never too low).
            std::vector<float> block_top(static_cast<std::size_t>(height_blocks) * height_blocks, -1e30f);
            for (int sz = 0; sz < n; ++sz)
                for (int sx = 0; sx < n; ++sx) {
                    // The window's cell in this slot.
                    const int cell_x = near_first[0] + (((sx - near_first[0]) % n) + n) % n;
                    const int cell_z = near_first[1] + (((sz - near_first[1]) % n) + n) % n;
                    const auto slot = static_cast<std::size_t>(sx + sz * n);
                    const float value = k.measured[slot] && k.cell[slot] == std::array<int, 2>{cell_x, cell_z} ? k.top[slot] : 1e30f;
                    auto& block = block_top[static_cast<std::size_t>(sx / height_block + (sz / height_block) * height_blocks)];
                    block = std::max(block, value);
                }
            near_top.assign(block_top.size(), -1e30f);
            for (int bz = 0; bz < height_blocks; ++bz)
                for (int bx = 0; bx < height_blocks; ++bx) {
                    float most = -1e30f;
                    for (int dz = -1; dz <= 1; ++dz)
                        for (int dx = -1; dx <= 1; ++dx)
                            most = std::max(most, block_top[static_cast<std::size_t>((bx + dx + height_blocks) % height_blocks +
                                                                                      ((bz + dz + height_blocks) % height_blocks) * height_blocks)]);
                    near_top[static_cast<std::size_t>(bx + bz * height_blocks)] = most;
                }
        }
        if (found[0].empty() && found[1].empty() && near_top.empty()) {
            std::lock_guard lock(a.mutex);
            a.heights_next = next;
            return;
        }
        std::lock_guard lock(a.mutex);
        for (std::size_t g = 0; g < found.size(); ++g)
            for (const auto& [slot, cell] : found[g]) a.heights_cells[g][slot] = cell;
        if (!near_top.empty()) {
            a.heights_near_top = std::move(near_top);
            a.heights_near_first = near_first;
        }
        a.heights_next = next;
        ++a.heights_version;
    } catch (...) {}
}
void allow(bool playing, bool in_menu, bool replay_editor) noexcept {
    in_replay_editor.store(replay_editor, std::memory_order_relaxed);
    const std::uint64_t now = GetTickCount64();
    static std::uint64_t last_allowed{}; // when the shader was last allowed
    static std::uint64_t stopped_since{}; // when the level stopped being in play (0: it is)
    static bool said_off{};
    if (!playing) {
        // Off only once it has been so for a quarter of a second: the game said so for a single frame
        // now and then, and the shader went off, and its depth was given up and found again, so the snow
        // blinked out for a moment (2026-11-12). A menu opened is off a moment later. The game not ready without a
        // menu (a time of day's lighting loading as the weather changed, with the world still drawn) only after 2.5 s:
        // a quarter of a second took the shader off and on again while the world went on (2026-11-16).
        if (!stopped_since) stopped_since = now;
        if (allowed.load() && now - stopped_since < (in_menu ? 250u : 2500u)) return;
        if (allowed.load() && !said_off) {
            said_off = true;
            logging::printf(logging::Level::info, logging::Channel::graphics, "World shader: resting (%s).",
                            in_menu ? "a game menu is open" : "the game is not ready");
        }
        playing_since = 0;
        allowed.store(false);
        return;
    }
    if (said_off && stopped_since) {
        said_off = false;
        logging::printf(logging::Level::info, logging::Channel::graphics, "World shader: back after %llu ms.",
                        static_cast<unsigned long long>(now - stopped_since));
    }
    stopped_since = 0;
    // Back within a few seconds of being drawn (a teleport, a menu opened and closed): at once. The
    // wait is for the front page and a level loading, which take longer; a teleport took the snow
    // away for two seconds (2026-11-11).
    if (!playing_since) playing_since = last_allowed && now - last_allowed < 5000 ? now - 2000 : now;
    const bool yes = now - playing_since >= 2000;
    if (yes) last_allowed = now;
    allowed.store(yes);
}
bool on() noexcept { return wanted.load(); }
void install(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* list) noexcept {
    if (!device || !queue || !list) return;
    auto& s = shared();
    {
        std::lock_guard lock(s.mutex);
        s.device = device;
        s.queue = queue;
    }
    // Only where the hook would go: it goes in when a plugin first asks for a world shader (ensure_hooks).
    queue_table.store(*reinterpret_cast<void***>(queue));
    list_table.store(*reinterpret_cast<void***>(list));
    if (wanted.load()) ensure_hooks(); // one asked for before the overlay's graphics were up
}

void present(std::uint32_t width, std::uint32_t height, int transfer) noexcept {
    try {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        const bool ready = original_execute.load() && !s.failed && s.queue;
        active.store(ready && wanted.load() && allowed.load());
        tracking.store(active.load() && lists_followed.load());
        if (!active.load()) {
            s.active_frames = 0;
            s.notes.clear();
            // The world's depth is found again when the shader is back: a level loaded meanwhile has a
            // new one, and the old one is the game's to free.
            if (s.main_depth) {
                retire(s, s.main_depth_hold);
                s.main_depth_hold.Reset();
                s.main_depth = nullptr;
                forget_scene_depth(s);
                s.candidate = nullptr;
                s.candidate_run = 0;
                s.finals = {}; // (pictures known from before are not trusted after a rest)
                s.far_known = false; // (and the sky's light settles afresh when it is back)
                main_depth_now.store(nullptr);
                s.depth_state_known = false;
                s.depth_width = s.depth_height = 0;
                s.main_missed = 0;
                s.colour = nullptr;
                s.depth_copied_frame = ~std::uint64_t{0};
                s.depth_view = {};
                s.view = {};
            }
            // The layers' memories let go of, once the GPU is done with them: resting, nothing is drawn, so ready_layers (which
            // lets go of a layer's as it goes) never runs. The last world shader turned off kept its two textures (about
            // 127 MiB at 4K) until the next one came (the review, 2026-12-08).
            s.memories.release_all([&](ComPtr<ID3D12Resource>& texture) { retire(s, texture); });
            if (s.fence) {
                const UINT64 done = s.fence->GetCompletedValue();
                settle_retiring(s);
        std::erase_if(s.retiring, [&](const auto& r) { return r.first <= done; });
            }
            return;
        }
        if (s.pending && !s.drawn && !s.said_late) {
            s.said_late = true;
            logging::write(logging::Level::info, logging::Channel::graphics,
                           "World shader: the world's last drawing was in the frame's last batch, so the shader had no place before post-processing.");
        }
        s.width = width, s.height = height;
        s.transfer = transfer;
        if (upload_tables(s)) upload_images(s);
        if (const auto t = now_us(); s.last_present_us && t > s.last_present_us && t - s.last_present_us < 200000) {
            const double step = static_cast<double>(t - s.last_present_us);
            s.frame_us = s.frame_us > 0 ? s.frame_us + (step - s.frame_us) * 0.1 : step;
        }
        s.last_present_us = now_us();
        s.main_missed = s.main_seen ? 0 : s.main_missed + 1;
        // How this frame went, counted; every 600 frames (the first eight times) said in the log.
        if (s.main_depth) {
            ++s.outcomes[s.drawn ? "drawn" : !s.tried ? "the frame's last batch (to the screen) not seen" : (s.why ? s.why : "not drawn")];
            if (!s.drawn && !s.tried && s.finished_frame != s.frame) ++s.outcomes["no finished picture seen this frame"];
            if (!s.drawn && !s.tried && s.skipped_at.size() < 12) s.skipped_at.push_back(s.active_frames);
            if (s.depth_copies > 1) ++s.outcomes["the depth copied more than once"];
            if (s.scene_depth && s.scene_copied_frame != s.frame) ++s.outcomes["the scene's stencil not copied this frame"];
            if (s.unnamed_aliasing) ++s.outcomes["an aliasing barrier naming no resource (not taken for the picture's)"];
            if (++s.outcome_frames >= 600) {
                // Said whenever a frame of them went without the shader (a blink of it, 2026-11-16), else the first
                // eight times at debug.
                // Any frame without it, or drawn into a picture found another way (the snow vanished for an instant on
                // frames counted as drawn, 2026-11-16). Not for the depth copied twice (the game makes it readable twice
                // nearly every frame) or the last frame's copy (a frame or two a stretch): normal, said with the rest.
                bool missed = !s.outcomes.contains("drawn");
                for (const auto& [what, count] : s.outcomes)
                    if (what != "drawn" && what != "the depth copied more than once" && what != "drawn with the last frame's depth") missed = true;
                if (missed || s.outcome_reports < 8) {
                    if (!missed) ++s.outcome_reports;
                    std::string line = "World shader: the last 600 frames:";
                    for (const auto& [what, count] : s.outcomes) line += std::format(" {} {};", what, count);
                    if (!s.skipped_at.empty()) {
                        line += " skipped at frames";
                        for (const auto at : s.skipped_at) line += std::format(" {}", at);
                        line += " after it came on;";
                    }
                    logging::write(missed ? logging::Level::info : logging::Level::debug, logging::Channel::graphics, line);
                }
                s.outcomes.clear();
                s.skipped_at.clear();
                s.outcome_frames = 0;
            }
        }
        s.tried = false;
        s.why = nullptr;
        // The picture the shader goes into: voted for over 30 frames, then kept while it is still written.
        if (s.frame_last) {
            ++s.votes[s.frame_last].count;
            ++s.frames_voted;
        }
        if (s.locked) {
            s.locked_missed = s.locked_seen ? 0 : s.locked_missed + 1;
            if (s.locked_missed > 120) {
                logging::write(logging::Level::info, logging::Channel::graphics, "World shader: the world's picture is no longer written; choosing again.");
                s.locked = 0;
                colour_now.store(nullptr);
                s.votes.clear();
                s.frames_voted = 0;
            }
        } else if (s.frames_voted >= 30) {
            const auto best = std::max_element(s.votes.begin(), s.votes.end(),
                                               [](const auto& a, const auto& b) { return a.second.count < b.second.count; });
            if (best != s.votes.end() && best->second.count >= 20 && best->second.format != DXGI_FORMAT_UNKNOWN) {
                s.locked = best->first;
                s.colour_format = best->second.format;
                s.locked_missed = 0;
                logging::printf(logging::Level::debug, logging::Channel::graphics,
                                "World shader: the world's picture is the one written last after the depth in %u of %u frames (format %u).", best->second.count,
                                s.frames_voted, static_cast<unsigned>(best->second.format));
            }
            s.votes.clear();
            s.frames_voted = 0;
        }
        s.frame_last = 0;
        s.depth_copies = 0;
        ++s.active_frames;
        s.locked_seen = false;
        s.pending = s.drawn = s.depth_elsewhere = s.unsafe = s.main_seen = s.scene_unsafe = s.unnamed_aliasing = false;
        s.colour_state_known = false;
        ++s.frame;
        // Notes left from lists recorded but never submitted would otherwise grow without end.
        if (s.notes.size() > 4096) s.notes.clear();
        // Wanted for ten seconds or so and never drawn: say what of the frame was found.
        if (!s.said_drawn && !s.said_waiting && ++s.presents_wanted == 600) {
            s.said_waiting = true;
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World shader: not drawn yet; world depth %s, world picture %s.", s.main_depth ? "found" : "not found",
                            s.locked ? "found" : "not found");
        }
    } catch (...) {}
}
void release() noexcept {
    try {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        active.store(false);
        tracking.store(false);
        // The overlay waits for the GPU before it tears down; ours went on the same queue.
        our_list.store(nullptr);
        s.list.Reset();
        s.upload.Reset();
        s.upload_cpu = nullptr;
        for (auto& allocator : s.allocators) allocator.Reset();
        s.allocator_fence = {};
        s.fence.Reset();
        s.fence_value = 0;
        s.picture.Reset();
        s.images.clear(); // (put on the GPU again as the shaders are drawn again)
        s.tables = {};    // (and the tables)
        s.tables_failed = false;
        s.down_pipeline.Reset();
        s.down_format = DXGI_FORMAT_UNKNOWN;
        s.picture_mips = 1;
        s.picture_shown = false;
        s.picture_source = DXGI_FORMAT_UNKNOWN;
        s.shown_pipeline.Reset();
        s.copy_pipeline.Reset();
        s.copy_format = DXGI_FORMAT_UNKNOWN;
        s.frame_copy.Reset();
        s.frame_pipeline.Reset();
        s.frame_mips = 1;
        s.image_list.Reset();
        s.image_allocator.Reset();
        s.image_list_fence = 0;
        s.memories.by_layer.clear();
        s.memories.in_slot = {};
        s.retiring.clear(); // the overlay waits for the GPU before it tears down
        s.depth_copy.Reset();
        s.depth_pipeline.Reset();
        s.stencil_copy.Reset();
        s.stencil_pipeline.Reset();
        s.body_target.Reset(), s.body_ray.Reset(), s.body_depth.Reset(), s.body_indices.Reset(), s.body_vertices.Reset();
        s.body_depth_view.Reset();
        s.body_root.Reset();
        s.body_pipeline.Reset();
        s.body_mesh = nullptr;
        s.body_vertices_cpu = nullptr;
        s.body_cleared = false;
        s.measure.Reset();
        s.measure_readback.Reset();
        s.measure_cpu = nullptr;
        s.measure_pipeline.Reset();
        s.measure_waiting = {};
        s.measure_fresh = {};
        s.measure_anchored = {};
        s.inside = {};
        s.light_known = s.far_known = false;
        s.light = s.light_raw = s.far_light = 0;
        s.timer_heap.Reset();
        s.timer_readback.Reset();
        s.timer_cpu = nullptr;
        s.timer_waiting = {};
        s.body_timer_waiting = {};
        s.body_ms = 0;
        s.inside_timer_waiting = {};
        s.inside_timer_layers = {};
        inside_unsubmitted.store(0);
        s.relearning = false;
        s.cameras_known = 0;
        s.nears.clear();
        s.held_near = 0;
        s.shown_near = 0;
        s.near_disagreed = 0;
        s.last_focal = 0;
        s.focal_changed_frame = 0;
        s.measured_frames = 0;
        s.depth_copied_frame = ~std::uint64_t{0};
        s.depth_view = {};
        s.view = {};
        s.chosen_format = DXGI_FORMAT_UNKNOWN;
        s.last_drawn_frame = ~std::uint64_t{0};
        s.views.Reset();
        s.targets.Reset();
        s.pipelines.clear();
        s.root.Reset();
        s.notes.clear();
        s.heights_uploaded = {}; // the next upload buffer is new: the heights and data go into each of its parts again
        s.data_uploaded = {};
        s.inside_heights_uploaded = {};
        s.inside_data_uploaded = {};
        s.inside_frame = ~std::uint64_t{0};
        s.timer_layers = {};
        s.device = nullptr;
        s.queue = nullptr;
        s.colour = nullptr;
        s.main_depth = nullptr;
        s.candidate = nullptr;
        s.candidate_run = 0;
        s.main_depth_hold.Reset();
        main_depth_now.store(nullptr);
        s.scene_depth_hold.Reset();
        s.scene_depth = nullptr;
        scene_depth_now.store(nullptr);
        s.scene_candidate = nullptr;
        s.scene_frame_best.Reset();
        s.scene_run = 0;
        s.scene_first_frame = ~std::uint64_t{0};
        s.depth_state_known = false;
        s.failed = false;
    } catch (...) {}
}
// A screen-shaped depth finished (from being written to being read, whole or its depth plane, on a direct list): the
// largest of those smaller than the world's finished before it each frame is the scene's own (Shared::scene_depth). Taken
// as it once it has been that scene_take_frames frames in a row (about a second), and given up for none (the world's depth
// first) after three. Each frame's is settled as the next frame's first is seen. Under the lock.
// (The first of each frame was taken at first: at 1280x720 the game also keeps a 960x540 depth whose stencil is not the
// skaters' marks, finished first in some frames and not in others; it was taken and given up again dozens of times a
// minute, and each time the whole screen counted as skaters for a few frames and the snow blinked off, 2026-12-07.)
void settle_scene_depth(Shared& s, ID3D12Resource* first, std::uint64_t frame);
void note_finished_depth(Shared& s, ID3D12Resource* resource) {
    if (!s.main_depth) return;
    if (s.scene_first_frame != s.frame) {
        if (s.scene_first_frame != ~std::uint64_t{0}) settle_scene_depth(s, s.scene_frame_best.Get(), s.scene_first_frame);
        s.scene_first_frame = s.frame;
        s.scene_frame_best.Reset();
        s.scene_frame_area = 0;
        s.scene_main_done = false;
    }
    if (s.scene_main_done) return;
    if (resource == s.main_depth) {
        s.scene_main_done = true;
        return;
    }
    // Only a smaller one with a stencil plane: one of the world's own size is another of its kind, not the scene's.
    const auto desc = resource->GetDesc();
    if (!depth_shaped(desc, s.width, s.height) || desc.Width >= s.depth_width || desc.Height >= s.depth_height ||
        stencil_read_format(s, desc) == DXGI_FORMAT_UNKNOWN)
        return;
    const std::uint64_t area = desc.Width * std::uint64_t{desc.Height};
    if (area > s.scene_frame_area) {
        s.scene_frame_area = area;
        s.scene_frame_best = resource;
    }
}
// (Three at first: with no upscaler at all the game now and then finishes a 960x540 depth before the world's for a few frames
// running; it was taken for the scene's for a few frames each time, its stencil (not the skaters' marks) with it, and the
// snow blinked off, the whole screen marked as skaters (Show Skater Mask, 2026-12-08). With an upscaler the scene's is first
// in every frame, so it is taken all the same, a second later.)
constexpr unsigned scene_take_frames = 120;
void settle_scene_depth(Shared& s, ID3D12Resource* first, std::uint64_t frame) {
    if (first == s.scene_candidate && s.scene_candidate_frame + 1 == frame) ++s.scene_run;
    else s.scene_run = 1;
    s.scene_candidate = first;
    s.scene_candidate_frame = frame;
    if (s.scene_run < (first ? scene_take_frames : 3u) || first == s.scene_depth) return;
    retire(s, s.scene_depth_hold);
    s.scene_depth_hold = first;
    s.scene_depth = first;
    scene_depth_now.store(first);
    s.scene_stencil_known = false;
    s.said_stencil = false;
    if (first) {
        const auto desc = first->GetDesc();
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "World shader: the scene is drawn at %llux%u and upscaled: the skaters' stencil is taken from its own depth, "
                        "the world's (%ux%u) being an upscaled copy with none.",
                        static_cast<unsigned long long>(desc.Width), desc.Height, s.depth_width, s.depth_height);
    } else {
        logging::write(logging::Level::info, logging::Channel::graphics,
                       "World shader: the scene is drawn at the world's depth's size again: the stencil is the world depth's own.");
    }
}
void on_barrier(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_BARRIER& b, BarrierFn original) noexcept {
    if (!active.load(std::memory_order_relaxed) || list == our_list.load(std::memory_order_relaxed)) return;
    try {
        auto* const colour = colour_now.load(std::memory_order_relaxed);
        // Memory aliased onto (or off) the world's colour: it is not ours to touch this frame.
        if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
            const bool unnamed = !b.Aliasing.pResourceBefore || !b.Aliasing.pResourceAfter;
            if (colour && (b.Aliasing.pResourceBefore == colour || b.Aliasing.pResourceAfter == colour)) {
                auto& s = shared();
                std::lock_guard lock(s.mutex);
                s.notes[list].unsafe = true;
            }
            // The scene's own depth's memory reused (or any placed resource's, with none named): its stencil is copied after
            // the batch (snapshot_scene_stencil), so not from a batch where this comes after it was finished (the review,
            // 2026-12-08). Before it was finished in the batch it is no reason (a placed resource is made active so).
            auto* const scene = scene_depth_now.load(std::memory_order_relaxed);
            if (scene && (b.Aliasing.pResourceBefore == scene || b.Aliasing.pResourceAfter == scene || !b.Aliasing.pResourceBefore ||
                          !b.Aliasing.pResourceAfter)) {
                auto& s = shared();
                std::lock_guard lock(s.mutex);
                auto& n = s.notes[list];
                n.scene_aliasing = true;
                if (n.scene_finished_here) n.scene_aliased_after = true;
            }
            // One naming no resource can reach the colour too, but is not taken for it: if the game sends them every frame,
            // the shader would never draw. Counted, so the log says whether it does (2026-12-08).
            if (colour && unnamed) {
                auto& s = shared();
                std::lock_guard lock(s.mutex);
                s.unnamed_aliasing = true;
            }
            // The world's depth's memory reused (or any placed resource's, with none named): it is copied after the batch
            // (snapshot_depth), so not from a batch where this comes after it was finished. Before it was finished in the
            // batch it is no reason (a placed resource is made active so).
            auto* const depth = main_depth_now.load(std::memory_order_relaxed);
            if (depth && (b.Aliasing.pResourceBefore == depth || b.Aliasing.pResourceAfter == depth || unnamed)) {
                auto& s = shared();
                std::lock_guard lock(s.mutex);
                s.notes[list].depth_reuse.aliased();
            }
            return;
        }
        if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || !b.Transition.pResource) return;
        auto* const resource = b.Transition.pResource;
        // The frame's last list (Notes::composite): the screen made a render target, and the finished
        // scene's float picture moved from being written to being read on the same list.
        if (list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT && b.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE) {
            // A replay export's video frame made a render target (Notes::video_frame). Only in the replay editor.
            if (b.Transition.StateBefore == D3D12_RESOURCE_STATE_COPY_SOURCE && (b.Transition.StateAfter & D3D12_RESOURCE_STATE_RENDER_TARGET) &&
                in_replay_editor.load(std::memory_order_relaxed)) {
                const auto d = resource->GetDesc();
                if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.MipLevels == 1 && d.DepthOrArraySize == 1 && d.SampleDesc.Count == 1 &&
                    (d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)) {
                    auto& s = shared();
                    std::lock_guard lock(s.mutex);
                    auto& n = s.notes[list];
                    n.video_frame = n.video_made = true;
                    s.video_frame_seen = s.frame;
                    return;
                }
            }
            // That frame finished (made to be read, on the list that made it): the layers drawn into an export's frames are
            // drawn into it here, before the game's barrier (draw_frame).
            if ((b.Transition.StateBefore & D3D12_RESOURCE_STATE_RENDER_TARGET) && !(b.Transition.StateAfter & D3D12_RESOURCE_STATE_RENDER_TARGET) &&
                frame_wanted.load(std::memory_order_relaxed) && in_replay_editor.load(std::memory_order_relaxed)) {
                const auto d = resource->GetDesc();
                if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.MipLevels == 1 && d.DepthOrArraySize == 1 && d.SampleDesc.Count == 1 &&
                    d.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                    auto& s = shared();
                    std::lock_guard lock(s.mutex);
                    auto& n = s.notes[list];
                    if (n.video_made && !n.frame_drawn) {
                        n.frame_drawn = draw_frame(s, list, resource, b.Transition.StateBefore, original);
                        if (n.frame_drawn) {
                            n.frame_slot = s.inside_last_slot;
                            n.frame_recording = s.inside.recording[s.inside_last_slot];
                        }
                        ++s.outcomes[n.frame_drawn ? "drawn into an export's video frame" : "an export's video frame not drawn into"];
                    }
                    return;
                }
            }
            const bool to_screen = b.Transition.StateBefore == D3D12_RESOURCE_STATE_PRESENT && (b.Transition.StateAfter & D3D12_RESOURCE_STATE_RENDER_TARGET);
            const bool finished = (b.Transition.StateBefore & (D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS)) &&
                                  (b.Transition.StateAfter & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                                  !(b.Transition.StateAfter & (D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
            if (to_screen || finished) {
                const auto d = resource->GetDesc();
                auto& s = shared();
                std::lock_guard lock(s.mutex);
                if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.SampleDesc.Count == 1) {
                    auto& n = s.notes[list];
                    if (to_screen && d.Width == s.width && d.Height == s.height) n.composite = true;
                    const DXGI_FORMAT f = hdr_view_format(d.Format);
                    if (finished && !n.final_picture && f != DXGI_FORMAT_UNKNOWN && d.Width == s.depth_width && d.Height == s.depth_height &&
                        d.MipLevels == 1 && d.DepthOrArraySize == 1) {
                        n.final_picture = resource;
                        n.final_before = b.Transition.StateBefore;
                        n.final_after = b.Transition.StateAfter;
                        n.final_format = f;
                    }
                    if (finished && !n.composite && f != DXGI_FORMAT_UNKNOWN && d.Width == s.depth_width && d.Height == s.depth_height &&
                        d.MipLevels == 1 && d.DepthOrArraySize == 1) {
                        const std::uint64_t kind = std::uint64_t{static_cast<std::uint32_t>(f)} | (std::uint64_t{static_cast<std::uint32_t>(d.Flags)} << 8) |
                                                   ((b.Transition.StateBefore & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ? (std::uint64_t{1} << 40) : 0);
                        if (!s.locked || kind == s.locked) {
                            n.last_picture = resource;
                            n.last_after = b.Transition.StateAfter;
                            n.last_format = f;
                            ++n.finished_count;
                        }
                        // One of the pictures the screen takes (the final scene's, as the screen's list has finished it on the
                        // frames before), finished on a list before the screen's barrier: there may be no moment between
                        // batches before the game reads it, so the shader is drawn here, on this list, just before the game's
                        // barrier. Every finished one is looked at, not only a list's first. Only those: the game finishes
                        // pictures of the same kind on the way (the lit scene, before more passes and the water and glass
                        // drawn into the final one), and drawn into the first of them on every frame, the water drawn after
                        // it covered the shader, in a square (2026-11-16).
                        const auto known_final = std::find(s.finals.begin(), s.finals.end(), resource);
                        const bool final_one = known_final != s.finals.end() &&
                                               s.frame - s.finals_frame[static_cast<std::size_t>(known_final - s.finals.begin())] <= 4;
                        const auto depth_state = n.depth_state_known ? n.depth_state : s.depth_state;
                        const bool depth_done = (n.depth_state_known || s.depth_state_known) && (depth_state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                                                !(depth_state & D3D12_RESOURCE_STATE_DEPTH_WRITE);
                        // Or the picture a replay export's video frame is drawn from next on this list (Notes::video_frame),
                        // whichever picture of the kind it is: the game took the pictures of an export's frames in turn, one
                        // every fifth or ninth frame that the screen had not taken lately (2026-11-20).
                        const bool video_one = s.locked && kind == s.locked && n.video_frame;
                        if (video_one) n.video_frame = false;
                        if (s.locked && kind == s.locked && (final_one || video_one) && !n.drawn_inside) {
                            n.inside_why = s.drawn || s.inside_frame == s.frame ? "already drawn this frame"
                                         : !depth_done ? "the depth not done"
                                         : s.unsafe || n.unsafe || s.depth_elsewhere ? "a split or aliasing barrier, or another queue"
                                         : b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES ? "a barrier on one subresource"
                                         : nullptr;
                            if (!n.inside_why) {
                                if (draw_inside(s, list, resource, b.Transition.StateBefore, original)) {
                                    n.drawn_inside = true;
                                    n.inside_slot = s.inside_last_slot;
                                    n.inside_recording = s.inside.recording[s.inside_last_slot];
                                    s.inside_frame = s.frame;
                                } else {
                                    n.inside_why = "its state on that list not all known, or not ready";
                                }
                            }
                        } else if (s.locked && kind == s.locked && !final_one && !n.inside_why) {
                            n.inside_why = "not a picture the screen takes";
                        }
                    }
                }
            }
        }
        constexpr auto writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        constexpr auto reads = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                               D3D12_RESOURCE_STATE_COPY_SOURCE;
        const bool written = (b.Transition.StateBefore & writes) && (b.Transition.StateAfter & reads) && !(b.Transition.StateAfter & writes);
        // The world's colour changing state on this list: where it ends up when the list is submitted.
        if (resource == colour) {
            auto& s = shared();
            std::lock_guard lock(s.mutex);
            if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
                // Another queue works on the picture this frame, unsynchronised with a list of ours.
                s.unsafe = true;
                return;
            }
            auto& n = s.notes[list];
            if (!n.colour) n.colour = resource;
            // Half-way through a split barrier the picture is in no state at all.
            if (b.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) n.unsafe = true;
            if (written) {
                n.world = true; // the picture was drawn into on this list
                n.last_written = s.locked;
            }
            n.colour_state_known = true;
            n.colour_state = b.Transition.StateAfter;
            return;
        }
        // The world's lit picture as the game finishes writing it, drawn into or by compute (the game
        // lights the world in compute: no float target is ever bound with the world's depth, 2026-11-10):
        // a full-size, floating-point picture going from being written to being read. The last one
        // written before a batch with none is the one the shader goes into: still before the game's
        // tone mapping (its output is not floating point) and its UI.
        if (written && b.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE && resource != main_depth_now.load(std::memory_order_relaxed) &&
            list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            const auto desc = resource->GetDesc();
            const DXGI_FORMAT format = hdr_view_format(desc.Format);
            if (format == DXGI_FORMAT_UNKNOWN || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels != 1 ||
                desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))
                return;
            auto& s = shared();
            std::lock_guard lock(s.mutex);
            if (!s.depth_width || desc.Width != s.depth_width || desc.Height != s.depth_height) return;
            // Its kind: format, flags, and whether it was written by compute or drawn into.
            const std::uint64_t kind = std::uint64_t{static_cast<std::uint32_t>(format)} | (std::uint64_t{static_cast<std::uint32_t>(desc.Flags)} << 8) |
                                       ((b.Transition.StateBefore & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ? (std::uint64_t{1} << 40) : 0);
            auto& n = s.notes[list];
            n.last_written = kind;
            if (s.votes.size() < 16 || s.votes.contains(kind)) s.votes[kind].format = format;
            // One of the kind the shader goes into, just written: this frame's picture.
            if (s.locked && kind == s.locked) {
                n.world = true;
                n.colour = resource;
                n.colour_state_known = true;
                n.colour_state = b.Transition.StateAfter;
                colour_now.store(resource);
            }
            if (s.pictures_said.size() < 8 && s.pictures_said.insert(resource).second)
                logging::printf(logging::Level::debug, logging::Channel::graphics,
                                "World shader: a full-size float picture written (%llux%u, format %u, flags 0x%x, state 0x%x to 0x%x).",
                                static_cast<unsigned long long>(desc.Width), desc.Height, static_cast<unsigned>(desc.Format), static_cast<unsigned>(desc.Flags),
                                static_cast<unsigned>(b.Transition.StateBefore), static_cast<unsigned>(b.Transition.StateAfter));
            return;
        }
        constexpr auto read_states = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        // A depth finished: the scene's own is found among them (note_finished_depth).
        const bool finished = (b.Transition.StateBefore & D3D12_RESOURCE_STATE_DEPTH_WRITE) && (b.Transition.StateAfter & read_states) &&
                              b.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE &&
                              (b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || b.Transition.Subresource == 0) &&
                              list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
        // The scene's own depth (an upscaler: Shared::scene_depth): where its stencil plane goes, as the main depth's below.
        if (resource != nullptr && resource == scene_depth_now.load(std::memory_order_relaxed) &&
            resource != main_depth_now.load(std::memory_order_relaxed)) {
            auto& s = shared();
            std::lock_guard lock(s.mutex);
            // The world's depth not seen for smaller_after presents (a render scale below 100%, the screen smaller): this
            // one no longer the scene's, and on to the world's below, where a smaller one takes over. Returned here
            // whatever, it never could: the world's depth copy went stale and the shader stopped drawing after six
            // frames until it rested.
            if (s.main_missed >= smaller_after) {
                forget_scene_depth(s);
            } else {
                if (finished) note_finished_depth(s, resource);
                if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
                    s.scene_unsafe = true; // another queue moves it: not copied this frame
                    return;
                }
                auto& n = s.notes[list];
                if (b.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) n.scene_unsafe = true;
                if (b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || b.Transition.Subresource == 1) {
                    n.scene_stencil_known = true;
                    n.scene_stencil_state = b.Transition.StateAfter;
                    if ((b.Transition.StateAfter & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                        !(b.Transition.StateAfter & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS)))
                        n.scene_finished_here = true;
                }
                return;
            }
        }
        // The main depth buffer: where it goes, so our list knows whether it can read it as it is. Its copy is never
        // recorded on the game's lists (one put on them hung the GPU).
        if (resource == main_depth_now.load(std::memory_order_relaxed)) {
            auto& s = shared();
            std::lock_guard lock(s.mutex);
            // Seen only as it is finished (from being written to being read): the game went on moving the one it had
            // made before for something else after making the world's anew, so it was never missed, the new one never
            // took over, and the shader went without a copy of the depth for the 300 presents a smaller one waits, then
            // took the 960x540 one (the snow off for seconds at a time, 2026-11-16).
            constexpr auto depth_read = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            if ((b.Transition.StateBefore & D3D12_RESOURCE_STATE_DEPTH_WRITE) && (b.Transition.StateAfter & depth_read)) s.main_seen = true;
            if (finished) note_finished_depth(s, resource);
            if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
                s.depth_elsewhere = true; // another queue moves it: not this frame
                return;
            }
            auto& n = s.notes[list];
            if (b.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) n.unsafe = true;
            // The depth plane (subresource 0) where the barrier takes it: one on the stencil plane alone leaves the depth's
            // state as it was. Taken from any barrier on the buffer, the stencil made readable while the depth was still
            // being written counted the depth as done, and it could be read in the wrong state.
            if (b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || b.Transition.Subresource == 0) {
                n.depth_state_known = true;
                n.depth_state = b.Transition.StateAfter;
                n.depth_frame = xray::view_frame();
                n.depth_reuse.moved(b.Transition.StateAfter);
            }
            // The stencil plane (subresource 1: one mip, no array) where the barrier takes it.
            if (b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || b.Transition.Subresource == 1) {
                n.stencil_state_known = true;
                n.stencil_state = b.Transition.StateAfter;
            }
            return;
        }
        // Which depth buffer is the world's: the first screen-shaped one each frame that goes from being
        // written to being read, as the depth tap finds it.
        if (!(b.Transition.StateBefore & D3D12_RESOURCE_STATE_DEPTH_WRITE)) return;
        constexpr auto read = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        if (!(b.Transition.StateAfter & read) || b.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) return;
        // The whole buffer, or its depth plane alone (subresource 0): the game moves the planes apart.
        if (b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && b.Transition.Subresource != 0) return;
        if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        if (!s.device) return;
        const auto desc = resource->GetDesc();
        if (!depth_shaped(desc, s.width, s.height)) return;
        note_finished_depth(s, resource);
        // The largest such buffer is the world's: the game keeps smaller, screen-shaped ones too (a
        // 960x540 one at 1080p, 2026-11-10). A smaller one takes over only once the one known has
        // not been seen for smaller_after presents (the screen got smaller, or a render scale below 100%).
        // One of the same size takes over once the one known has been missed for two presents and it has
        // been seen in three frames in a row: the game makes the world's depth anew when some of its
        // settings change (the shadow and sky caches, held off after a change of time of day), and the
        // snow went off for the 30 presents it waited. Taken after two alone, a depth the game used for
        // half a second meanwhile was taken first, and the snow thinned out until the real one came
        // (2026-11-12).
        const bool same_size = desc.Width == s.depth_width && desc.Height == s.depth_height;
        if (s.main_depth && same_size && resource != s.main_depth) {
            if (resource != s.candidate) s.candidate = resource, s.candidate_run = 1;
            else if (s.candidate_frame + 1 == s.frame) ++s.candidate_run;
            else if (s.candidate_frame != s.frame) s.candidate_run = 1;
            s.candidate_frame = s.frame;
            if (s.main_missed < 2 || s.candidate_run < 3) return;
        } else if (s.main_depth && desc.Width * desc.Height <= UINT64{s.depth_width} * s.depth_height && s.main_missed < smaller_after) {
            return;
        }
        s.candidate = nullptr;
        s.candidate_run = 0;
        // None yet (the shader was resting): the screen's own size first; the 960x540 one came by first
        // and the shader went into a picture of another size until the big one took over (2026-11-11).
        if (!s.main_depth && desc.Width < s.width && s.main_missed < smaller_after) return;
        // A new main depth buffer (a resize, a level): its views are looked for afresh; and the game has made its pictures
        // anew too, so the screen's ones known from before are forgotten.
        s.finals = {};
        s.far_known = false; // (the sky's light taken afresh: a time of day changed, most often)
        forget_scene_depth(s); // (found again against the new one)
        retire(s, s.main_depth_hold);
        s.main_depth_hold = resource;
        s.main_depth = resource;
        main_depth_now.store(resource);
        s.depth_state_known = false;
        s.stencil_state_known = false;
        s.said_stencil = false;
        s.main_seen = true;
        s.main_missed = 0;
        s.depth_width = static_cast<std::uint32_t>(desc.Width);
        s.depth_height = desc.Height;
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "World shader: the world's depth is %llux%u, format %u, %u mip level(s), barrier on subresource %s, now in state 0x%x.",
                        static_cast<unsigned long long>(desc.Width), desc.Height, static_cast<unsigned>(desc.Format), static_cast<unsigned>(desc.MipLevels),
                        b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES ? "all" : "0",
                        static_cast<unsigned>(b.Transition.StateAfter));
        auto& n = s.notes[list];
        n.depth_state_known = true;
        n.depth_state = b.Transition.StateAfter;
        n.depth_frame = xray::view_frame();
        // (As for the depth already known: taken here, finishing it on this list was not noted, and its memory reused after
        // that later in the batch still had it copied; the review of #510.)
        n.depth_reuse.moved(b.Transition.StateAfter);
        if (b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            n.stencil_state_known = true;
            n.stencil_state = b.Transition.StateAfter;
        }
    } catch (...) {}
}
} // namespace dingosdk::world_shader
