#include "world_views.h"
#include "picture_copy.h"
#include "world_detail.h"
#include "game_view_change.h"
#include "game_view_list.h"
#include "view_requests.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/world_views.h"
#include "Engine/Game/UI/game_view.h"
#include "Extension/UI/Overlay/world_shader.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <numbers>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace dingosdk::world_views {
namespace {
namespace build = addr::world_views;
using Microsoft::WRL::ComPtr;
using picture_copy::reads, picture_copy::writes;

using BuildViews = void* (*)(ViewList* list, void* context);
using SetCamera = void (*)(void* view, const void* camera);
using SetNumber = void (*)(void* view, float value); // (the number in xmm1, as the game passes it)
using SetObliqueFlag = void (*)(void* view, std::uint8_t value);
using SetObliquePlane = void (*)(void* view, const float* plane);
using DescribeTexture = void (*)(void* description, const char* name, std::uint32_t type, std::uint32_t format, std::uint32_t width,
                                 std::uint32_t height, std::uint32_t depth, bool sized_by_screen, std::uint64_t scales, bool mips,
                                 std::uint32_t output, void* more);
using MakeTarget = std::uintptr_t (*)(std::uintptr_t renderer, void* description, bool resized_with_screen);
using ForgetTarget = void (*)(std::uintptr_t renderer, std::uintptr_t texture);
using TextureCall = std::uintptr_t (*)(std::uintptr_t texture);

constexpr std::uint64_t lease_ms = 300;        // a view is asked for again every tick
// A texture is given back when it was not drawn for its view's keep_ms. Each texture made or given back has the game make
// its own depth anew, up to ten times over a few seconds, and the world shaders lose the scene's depth for a second or
// two each time (a world shader drawn over a view's picture blinked away whenever the view came back into sight,
// 2026-12-15): a plugin whose view comes and goes keeps it longer.
constexpr std::uint64_t retry_ms = 5000;       // a texture the game did not make is asked for again after this
constexpr std::uint64_t remake_ms = 250;       // a texture of another size is asked for this long after the last was given back
constexpr std::uint64_t fresh_ms = 500;        // a picture older than this is no picture
// A copy replaced is kept for this many presents: lists the game recorded with it may still be waiting to be submitted
// or to run. A list is submitted before its frame's present, and the GPU is at most the swap chain's frame latency (3
// unless the game sets more) behind the presents. Presents, not time: a stall stops them as well.
constexpr std::uint64_t kept_presents = 8;
constexpr std::uint64_t dropped_known_ms = 500; // a view's size is still its this long after it was dropped (sized)
constexpr unsigned most_said = 12;             // lines of each kind a view says in the log in a session
// Where the camera block's rows in the world begin, and the origin its first rows are measured from (floats, from its
// start: the block is read from camera_relative_offset).
constexpr std::size_t camera_world_at = build::camera_world_offset / sizeof(float), camera_origin_at = build::camera_origin_offset / sizeof(float);
static_assert(build::camera_relative_offset == 0 && camera_origin_at + 3 <= build::camera_block_size / sizeof(float));
constexpr std::size_t description_room = 0x100; // a texture's description as make_texture fills it: more than the game's own
static_assert(description_room >= build::texture_description_size);
constexpr D3D12_RESOURCE_STATES depth_reads = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

struct Slot {
    // What is asked (the client thread writes, the game's view builder reads).
    std::string owner;
    Ask ask;
    std::uint64_t until{};
    std::string why; // why it is not drawn, from the builder
    // The game's texture (the builder's).
    std::uintptr_t texture{}, renderer{};
    std::uint32_t width{}, height{};
    std::uint64_t used{}, retry_at{}, added_at{};
    bool added{};               // in the game's list last frame (and every frame since added_at)
    bool making{};              // its texture asked of the game, the lock let go meanwhile (add_views): not asked twice
    std::array<float, 3> eye{}; // where its camera was then
    std::array<float, 3> game_eye{}; // and the game's own
    // The view as last built: for the shaders.
    std::array<float, 12> camera{};
    float focal{}, near_plane{}, fit_x{1}, fit_y{1};
    // (The same of the frames before, newest first: the renderer draws a frame some frames after it was built.)
    struct Built {
        std::array<float, 12> camera{};
        float focal{}, near_plane{}, fov{}; // (fov: in radians, as the renderer's copy has it)
        bool operator==(const Built&) const = default;
    };
    std::array<Built, 6> built{}; // (added_camera)
    // The one of them the renderer last drew the view with (added_camera), and the one of the picture last copied
    // (on_barrier): the picture's own camera, a frame or two older than the newest built.
    Built drawn{}, copy_built{};
    Built depth_built{}; // and the one of the depth last copied (on_depth_barrier)
    // Its picture (the threads recording the game's command lists).
    ID3D12Resource* target{};          // the game's own resource it was last copied from (not ours to keep)
    std::uint64_t target_kind{};       // its kind then (world_shader::picture_kind_of)
    unsigned events_said{}, copies{};
    ComPtr<ID3D12Resource> copy;
    DXGI_FORMAT format{};
    std::uint64_t generation{}, copied{}, copy_made{}, copy_retry_at{};
    // Its depth (Ask::depth), copied the same way: the copy, and the game's own it was last copied from.
    ComPtr<ID3D12Resource> depth_copy;
    ID3D12Resource* depth_from{};
    std::uint64_t depth_generation{}, depth_copied{}, depth_retry_at{};
    unsigned depth_copies{}, depth_said{};
    std::string copy_why; // why its picture is not copied (on_barrier's own: what the builder finds leaves it as it is)
    bool said_added{}, said_unseen{};
};
struct Old {
    ComPtr<ID3D12Resource> resource;
    std::uint64_t after{}; // let go of once this many presents were counted
};
struct State {
    std::mutex mutex;
    std::array<Slot, most> slots;
    std::vector<Old> old;
    std::atomic<bool> keeping{}; // old has any: let go of when its while is over, asked for or not (build_views_hook)
    std::uint64_t generations{};
    std::uintptr_t base{};
    BuildViews original{};
    SetNumber original_fov{};
    SetCamera original_camera{};
    std::optional<bool> observing;
    bool started{}, sound{};
    std::atomic<bool> playing{};
    std::atomic<std::uint32_t> screen_width{}, screen_height{};
    std::atomic<std::uint64_t> presents{}; // (screen)
    std::atomic<std::uint64_t> wanted_until{};
    std::atomic<int> textures{};                         // slots with a texture of the game's
    std::array<std::atomic<std::uint64_t>, most> sizes{}; // each one's size (width << 32 | height), 0 without
    // And each one's last size, until a while after it was dropped: frames the game had under way still draw it.
    std::array<std::atomic<std::uint64_t>, most> dropped_sizes{}, dropped_until{};
    unsigned refusals_said{}, views_said{}; // (under the lock)
    ViewAdjustments<build::most_views> changes; // only on the thread building the list
    bool change_said{}, change_refused_said{}; // (once a session each: the first change put on, the first not)
};
State& state() {
    static auto* value = new State; // the process's lifetime: the game's threads call in until the end
    return *value;
}

template <class T> T at(std::uintptr_t address) noexcept { return *reinterpret_cast<T*>(address); }

// What the game is asked or told, each behind a guard of its own: a fault in the game's code is the view's loss, not
// the game's.
std::uintptr_t make_texture(std::uintptr_t base, std::uintptr_t renderer, std::uint32_t type, std::uint32_t width, std::uint32_t height,
                            const char* name) noexcept {
    // A size the game's device refuses is no texture, not the game's error box and the session's end with it: both of
    // the game's boxes for it are off for this one call.
    volatile std::uint8_t* const shown[2]{reinterpret_cast<volatile std::uint8_t*>(base + build::resource_errors_shown[0]),
                                          reinterpret_cast<volatile std::uint8_t*>(base + build::resource_errors_shown[1])};
    volatile std::uint8_t before[2]{};
    volatile bool hidden = false;
    __try {
        alignas(16) unsigned char description[description_room];
        std::memset(description, 0, sizeof(description));
        const float one = 1.0f;
        std::uint32_t bits;
        std::memcpy(&bits, &one, sizeof(bits));
        reinterpret_cast<DescribeTexture>(base + build::describe_texture_contract.rva)(
            description, name, type, build::texture_format_rgba8, width, height, 1, false,
            (std::uint64_t{bits} << 32) | bits, false, 0, nullptr);
        const auto make = at<MakeTarget>(at<std::uintptr_t>(renderer) + build::renderer_make_target_slot);
        for (int i = 0; i < 2; ++i) before[i] = *shown[i], *shown[i] = 0;
        hidden = true;
        const std::uintptr_t texture = make(renderer, description, false);
        hidden = false;
        for (int i = 0; i < 2; ++i) *shown[i] = before[i];
        if (texture) (void)at<TextureCall>(at<std::uintptr_t>(texture) + build::texture_add_reference_slot)(texture);
        return texture;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (hidden)
            for (int i = 0; i < 2; ++i) *shown[i] = before[i];
        return 0;
    }
}
bool texture_size(std::uintptr_t texture, std::uint32_t& width, std::uint32_t& height) noexcept {
    __try {
        const auto table = at<std::uintptr_t>(texture);
        width = static_cast<std::uint32_t>(at<TextureCall>(table + build::texture_width_slot)(texture));
        height = static_cast<std::uint32_t>(at<TextureCall>(table + build::texture_height_slot)(texture));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void free_texture(std::uintptr_t renderer, std::uintptr_t texture) noexcept {
    __try {
        at<ForgetTarget>(at<std::uintptr_t>(renderer) + build::renderer_forget_target_slot)(renderer, texture);
        (void)at<TextureCall>(at<std::uintptr_t>(texture) + build::texture_release_slot)(texture);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
// The game's renderer, when it is the one this build's addresses describe: its vtable, and the two calls in it.
std::uintptr_t renderer_of(std::uintptr_t base) noexcept {
    std::uintptr_t renderer{}, table{}, make{}, forget{};
    if (!memory::peek(base + build::renderer_pointer, renderer) || !renderer || (renderer & 7)) return 0;
    if (!memory::peek(renderer, table) || table != base + build::renderer_vtable) return 0;
    if (!memory::peek(table + build::renderer_make_target_slot, make) || make != base + build::make_target_contract.rva) return 0;
    if (!memory::peek(table + build::renderer_forget_target_slot, forget) || forget != base + build::forget_target_contract.rva) return 0;
    return renderer;
}

// A view's description made from the player's own: the copy, then what differs.
struct Fill {
    std::uintptr_t base, from, to, texture;
    float camera[36]; // the camera block: 0x90 bytes
    float fov, aspect, near_plane;
    bool nearer, cut, plain;
    bool oblique;                  // cut along oblique_plane, the near plane left at the game's own
    alignas(16) float oblique_plane[4]; // (in the camera's measure: nx, ny, nz, d)
    float shadows;
    std::uint16_t id;
    ViewList* list; // the game's list, and the place in it
    std::uintptr_t* pointer;
    std::uint32_t count;
};
static_assert(sizeof(Fill::camera) == build::camera_block_size);
bool fill(const Fill& f) noexcept {
    __try {
        auto* const d = reinterpret_cast<unsigned char*>(f.to);
        std::memcpy(d, reinterpret_cast<const void*>(f.from), build::description_size);
        alignas(16) float camera[36];
        std::memcpy(camera, f.camera, sizeof(camera));
        reinterpret_cast<SetCamera>(f.base + build::set_camera_contract.rva)(d, camera);
        std::memcpy(d + build::description_camera_offset, camera, sizeof(camera)); // the description's own copy of the camera
        reinterpret_cast<SetNumber>(f.base + build::set_fov_contract.rva)(d, f.fov);
        reinterpret_cast<SetNumber>(f.base + build::set_aspect_contract.rva)(d, f.aspect);
        if (f.nearer) reinterpret_cast<SetNumber>(f.base + build::set_near_contract.rva)(d, f.near_plane);
        if (f.oblique) reinterpret_cast<SetObliquePlane>(f.base + build::set_oblique_plane_contract.rva)(d, f.oblique_plane);
        reinterpret_cast<SetObliqueFlag>(f.base + build::set_oblique_flag_contract.rva)(d, f.oblique ? 1 : 0);
        // What the game's streaming takes of the view (its meshes' detail, and what it loads), from the view's own field of
        // view, as 0x3e776e0 works it out: the narrower view asks for the more detail.
        {
            float reference{};
            std::memcpy(&reference, d + build::view_reference_fov_offset, sizeof(reference));
            const float own = std::tan(f.fov * 0.5f), ref = std::tan(reference * 0.5f);
            if (std::isfinite(own) && own > 1e-4f && std::isfinite(ref) && ref > 1e-4f) {
                const float focal = 1.0f / (2.0f * own), factor = own / ref, squared = factor * factor;
                std::memcpy(d + build::view_focal_offset, &focal, sizeof(focal));
                std::memcpy(d + build::view_streaming_scale_offset, &factor, sizeof(factor));
                std::memcpy(d + build::view_streaming_scale_squared_offset, &squared, sizeof(squared));
                std::uint32_t marks{};
                std::memcpy(&marks, d + build::view_marks_offset, sizeof(marks));
                marks &= ~build::view_mark_streaming;
                std::memcpy(d + build::view_marks_offset, &marks, sizeof(marks));
            }
        }
        d[build::description_cull_view_offset] = 0;
        if (f.plain) {
            std::uint32_t mask{};
            std::memcpy(&mask, d + build::description_mask_offset, sizeof(mask));
            mask &= ~build::description_mask_seen_through;
            std::memcpy(d + build::description_mask_offset, &mask, sizeof(mask));
        }
        if (f.shadows < 1.0f) {
            float reach{};
            std::memcpy(&reach, d + build::description_shadow_distance_offset, sizeof(reach));
            if (std::isfinite(reach)) { // (what is no number is left as the game has it)
                reach *= f.shadows;
                std::memcpy(d + build::description_shadow_distance_offset, &reach, sizeof(reach));
            }
        }
        std::memset(d + build::description_rectangle_offset, 0, 8); // all of its target
        const std::int32_t screen = 0; // (the game's own views into a texture say a screen too: the renderer takes it away)
        std::memcpy(d + build::description_screen_offset, &screen, sizeof(screen));
        std::memcpy(d + build::description_id_offset, &f.id, sizeof(f.id));
        if (f.cut) d[build::description_cut_offset] = 1;
        std::memcpy(d + build::description_target_offset, &f.texture, sizeof(f.texture));
        *f.pointer = f.to + build::description_pointer_offset;
        f.list->count = f.count;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

using Vec = std::array<float, 3>;
float dot(const Vec& a, const Vec& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec cross(const Vec& a, const Vec& b) noexcept { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
// v turned by the rotation q ({x, y, z, w}, of length 1).
Vec turned(const std::array<float, 4>& q, const Vec& v) noexcept {
    const Vec u{q[0], q[1], q[2]};
    const Vec t = cross(u, v);
    const Vec tt = cross(u, t);
    return {v[0] + 2 * (q[3] * t[0] + tt[0]), v[1] + 2 * (q[3] * t[1] + tt[1]), v[2] + 2 * (q[3] * t[2] + tt[2])};
}

// Why a view is not drawn, said in the log as it changes: the builder's (Slot::why) or its picture's copy's (Slot::copy_why).
void refuse(State& s, Slot& slot, std::string& field, std::string why) {
    if (field == why) return;
    field = std::move(why);
    if (s.refusals_said < 24) {
        ++s.refusals_said;
        logging::log(logging::Level::warning, logging::Channel::graphics, "World view {}: not drawn: {}.", &slot - s.slots.data() + 1, field);
    }
}
void refuse(State& s, Slot& slot, std::string why) { refuse(s, slot, slot.why, std::move(why)); }
void keep_a_while(State& s, ComPtr<ID3D12Resource>& resource) {
    if (resource) {
        s.old.push_back({std::move(resource), s.presents.load(std::memory_order_relaxed) + kept_presents});
        s.keeping.store(true, std::memory_order_relaxed);
    }
    resource.Reset();
}
// A view's depth's copy let go of: not asked for any more, or of another texture.
void drop_depth(State& s, Slot& slot) {
    keep_a_while(s, slot.depth_copy);
    slot.depth_from = nullptr;
    slot.depth_copied = slot.depth_retry_at = 0;
    slot.depth_copies = 0;
    slot.depth_built = {};
}
// The copies kept a while let go of once their presents are counted (released after the lock is let go).
void prune(State& s) {
    std::vector<Old> done;
    std::lock_guard lock(s.mutex);
    const auto presents = s.presents.load(std::memory_order_relaxed);
    for (auto& one : s.old)
        if (one.after <= presents) done.push_back(std::move(one));
    std::erase_if(s.old, [](const Old& one) { return !one.resource; });
    s.keeping.store(!s.old.empty(), std::memory_order_relaxed);
}
void know(State& s) noexcept {
    int textures = 0;
    const auto now = GetTickCount64();
    for (std::size_t i = 0; i < s.slots.size(); ++i) {
        const auto& slot = s.slots[i];
        textures += slot.texture ? 1 : 0;
        const std::uint64_t size = slot.texture ? (std::uint64_t{slot.width} << 32) | slot.height : 0;
        if (const auto was = s.sizes[i].exchange(size, std::memory_order_acq_rel); was && was != size) {
            s.dropped_sizes[i].store(was, std::memory_order_relaxed);
            s.dropped_until[i].store(now + dropped_known_ms, std::memory_order_release);
        }
    }
    s.textures.store(textures, std::memory_order_release);
}
// A texture of the game's owed back to its renderer.
struct Freed {
    std::uintptr_t renderer, texture;
};
// The game's texture taken from its slot, to be given back once the lock is let go (`freed`, give_back), and what was
// known of its resource with it (its picture's copy is kept a while).
void drop_texture(State& s, Slot& slot, std::vector<Freed>& freed) {
    if (!slot.texture) return;
    freed.push_back({slot.renderer, slot.texture});
    slot.texture = slot.renderer = 0;
    slot.target = nullptr;
    slot.target_kind = 0;
    slot.added = false;
    slot.copies = 0;
    slot.copied = 0;
    slot.copy_built = {};
    slot.copy_why.clear();
    slot.copy_retry_at = 0;
    // (Its cameras built are kept: frames already under way are still the view's, and added_camera lets them go a second
    // after it was last used.)
    keep_a_while(s, slot.copy);
    drop_depth(s, slot);
    know(s);
}
// The textures owed given back, never under the lock: the game's renderer may wait on its render threads, and they ask
// the views (added_camera, on_barrier). Only to the renderer that made each: after the game made its renderer anew, the
// texture went with the old one.
void give_back(State& s, std::vector<Freed>& freed) noexcept {
    if (freed.empty()) return;
    const std::uintptr_t renderer = renderer_of(s.base);
    for (const auto& one : freed)
        if (renderer == one.renderer) free_texture(one.renderer, one.texture);
    freed.clear();
}

PlayerView read_game_view(const ViewList* list, ViewList& snapshot) noexcept {
    if (!memory::peek(reinterpret_cast<std::uintptr_t>(list), snapshot)) return {0, 0, "the view list is unreadable"};
    return game_view_in(snapshot, [](std::uintptr_t address, auto& value) { return memory::peek(address, value); });
}

// After the game built its list: each view asked for, added to it.
void add_views(State& s, ViewList* list) {
    const auto now = GetTickCount64();
    prune(s);
    // (What is owed is given back however this ends, after the lock: it is let go of first.)
    struct Owed {
        State* views;
        std::vector<Freed> freed;
        ~Owed() { give_back(*views, freed); }
    } owed{&s, {}};
    owed.freed.reserve(most); // (a slot's at most each frame: nothing taken from a slot is lost to a failed allocation)
    std::unique_lock lock(s.mutex);
    ViewList l{};
    const auto player = read_game_view(list, l);
    const std::uintptr_t game_view = player.description;
    const std::uint32_t screen_width = s.screen_width.load(std::memory_order_relaxed), screen_height = s.screen_height.load(std::memory_order_relaxed);
    const bool playing = s.playing.load(std::memory_order_relaxed);
    std::array<std::pair<std::uint32_t, std::uint32_t>, most> sizes_now{}; // (this frame's, to keep each view's its own)
    for (std::size_t i = 0; i < s.slots.size(); ++i) {
        auto& slot = s.slots[i];
        const bool asked = !slot.owner.empty() && slot.until > now;
        if (!asked || !playing || !screen_width || !screen_height) {
            slot.added = false;
            if (!asked) slot.why.clear();
            if (slot.texture && now - slot.used > slot.ask.keep_ms) drop_texture(s, slot, owed.freed);
            continue;
        }
        if (!game_view) {
            slot.added = false;
            refuse(s, slot, player.why);
            continue;
        }
        // Its size: the screen's by its scale, in whole fours, and a few rows fewer that no other texture of the game's
        // has, so its pictures are told from the others (on_barrier). (Fewer rather than more: never bigger than the
        // screen. Sizes the game's device refused before: Engine/Game/Build/20260929/world_views.h, texture_type_flat.)
        const float scale = std::clamp(slot.ask.scale, 0.125f, 1.0f);
        auto width = std::max<std::uint32_t>(64, static_cast<std::uint32_t>(std::lround(screen_width * scale)) & ~3u);
        auto height = std::max<std::uint32_t>(64, static_cast<std::uint32_t>(std::lround(screen_height * scale)) & ~3u) -
                            4 * static_cast<std::uint32_t>(i + 1);
        // (Two views of scales a few rows apart could come to one size, or one to the size of another's texture kept while
        // that one is not asked for: this one four rows fewer again.)
        const auto taken = [&](std::uint32_t w, std::uint32_t h) {
            const std::uint64_t size = (std::uint64_t{w} << 32) | h;
            for (std::size_t j = 0; j < s.slots.size(); ++j)
                if (j != i && ((j < i && sizes_now[j] == std::pair{w, h}) ||
                               // (A later view's texture only if it is not asked for: one asked for chooses its own after this.)
                               ((j < i || s.slots[j].owner.empty() || s.slots[j].until <= now) && s.sizes[j].load(std::memory_order_relaxed) == size)))
                    return true;
            return false;
        };
        while (taken(width, height)) height -= 4;
        sizes_now[i] = {width, height};
        const std::uintptr_t renderer = renderer_of(s.base);
        // (No renderer as ReSkate knows it for a moment: the texture kept, not drawn, until one is; dropped now, it would
        // be given back to none (give_back), and kept by the renderer that made it.)
        if (slot.texture && !renderer) {
            slot.added = false;
            continue;
        }
        if (slot.texture && (slot.width != width || slot.height != height || slot.renderer != renderer)) {
            drop_texture(s, slot, owed.freed);
            slot.retry_at = now + remake_ms; // (not in the frame the game was told to forget the last one)
        }
        if (!slot.texture) {
            slot.added = false;
            if (slot.making || now < slot.retry_at) continue;
            if (!renderer) {
                slot.retry_at = now + retry_ms;
                refuse(s, slot, "the game's renderer is not as ReSkate knows it");
                continue;
            }
            static constexpr std::array<const char*, most> texture_names{"ReSkateWorldView1", "ReSkateWorldView2"};
            // (Made with the lock let go, and what is owed given back first, in the order the game was asked before: the
            // game's renderer may wait on its render threads, which ask the views too. Only this thread changes a slot's
            // texture: it is still none after.)
            slot.making = true;
            lock.unlock();
            give_back(s, owed.freed);
            const std::uintptr_t texture = make_texture(s.base, renderer, build::texture_type_flat, width, height, texture_names[i]);
            std::uint32_t made_width{}, made_height{};
            const bool made = texture && texture_size(texture, made_width, made_height) && made_width == width && made_height == height;
            if (texture && !made) free_texture(renderer, texture);
            lock.lock();
            slot.making = false;
            if (!made) {
                logging::printf(logging::Level::warning, logging::Channel::graphics,
                                "World view %zu: asked the game for a %ux%u texture and got %p (%ux%u).", i + 1, width, height,
                                reinterpret_cast<void*>(texture), made_width, made_height);
                slot.retry_at = now + retry_ms;
                refuse(s, slot, "the game made no picture for it");
                continue;
            }
            slot.texture = texture, slot.renderer = renderer, slot.width = width, slot.height = height;
            slot.used = now;
            slot.said_unseen = false;
            know(s);
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World view %zu: the game made its %ux%u texture (%p), on thread %lu.", i + 1, width, height,
                            reinterpret_cast<void*>(texture), GetCurrentThreadId());
            // (Let go of while it was made, the lock let go: kept as a texture not asked for is, and not added.)
            if (slot.owner.empty() || slot.until <= now) {
                slot.added = false;
                continue;
            }
        }
        if (l.count >= build::most_views) {
            slot.added = false;
            refuse(s, slot, "the game is drawing as many views as it can");
            continue;
        }
        // The player's own view's camera (rows right, up, back, position; its position in the world and against the
        // view's origin), field of view, shape and near plane.
        std::array<float, 36> block{};
        float main_fov{}, main_aspect{}, main_near{};
        const bool read = memory::peek(game_view + build::camera_relative_offset, block) && memory::peek(game_view + build::view_fov_offset, main_fov) &&
                          memory::peek(game_view + build::view_aspect_offset, main_aspect) && memory::peek(game_view + build::view_near_offset, main_near);
        // Three numbers a row: the fourth is nothing the game keeps (it is often no number at all: every view was
        // refused for it, 2026-12-14).
        bool camera_sound = read;
        for (std::size_t r = 0; r < 9 && camera_sound; ++r)
            camera_sound = std::isfinite(block[r * 4]) && std::isfinite(block[r * 4 + 1]) && std::isfinite(block[r * 4 + 2]);
        if (!camera_sound || !(main_fov > 0.05f && main_fov < 3.0f) || !(main_aspect > 0.2f && main_aspect < 10.0f) ||
            !(main_near > 0.0f && main_near < 100.0f)) {
            slot.added = false;
            if (s.views_said < 4) {
                ++s.views_said;
                logging::printf(logging::Level::warning, logging::Channel::graphics,
                                "World views: the game's own view %s: its camera %s, field of view %.4f, shape %.4f, near plane %.4f.",
                                read ? "was read" : "could not be read", camera_sound ? "is whole" : "has what is no number", main_fov, main_aspect,
                                main_near);
            }
            refuse(s, slot, "the game's own view is not as ReSkate knows it");
            continue;
        }
        const auto row = [&](std::size_t r) {
            return Vec{block[camera_world_at + r * 4], block[camera_world_at + r * 4 + 1], block[camera_world_at + r * 4 + 2]};
        };
        Vec right = row(0), up = row(1), back = row(2), eye = row(3);
        const Vec game_eye = eye;
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const float main_tan = std::tan(main_fov * 0.5f);
        float view_tan = main_tan;
        slot.fit_x = slot.fit_y = 1;
        if (slot.ask.through) {
            const auto& a = slot.ask;
            right = turned(a.rotation, right), up = turned(a.rotation, up), back = turned(a.rotation, back);
            const Vec carried = turned(a.rotation, {eye[0] - a.from[0], eye[1] - a.from[1], eye[2] - a.from[2]});
            eye = {a.to[0] + carried[0], a.to[1] + carried[1], a.to[2] + carried[2]};
            // All the screen shows is in it: where its picture is narrower than the screen its field of view is wider.
            view_tan = main_tan * std::max(1.0f, main_aspect / aspect);
            slot.fit_y = main_tan / view_tan;
            slot.fit_x = slot.fit_y * main_aspect / aspect;
            // Only the opening at the far side: the camera aimed at its middle, turned so the picture's long side lies
            // along the opening's longer one, with the field of view its four corners need. Not while a corner is
            // beside or behind the camera, or the opening needs more than the whole view: the camera is at it then.
            if (a.opening) {
                const Vec middle{a.to[0] - eye[0], a.to[1] - eye[1], a.to[2] - eye[2]};
                const float far_off = std::sqrt(dot(middle, middle));
                const bool tall = dot(a.opening_up, a.opening_up) >= dot(a.opening_right, a.opening_right);
                const Vec& along = tall ? a.opening_up : a.opening_right;
                if (far_off > 0.05f) {
                    const Vec ahead{middle[0] / far_off, middle[1] / far_off, middle[2] / far_off};
                    const float lean = dot(along, ahead);
                    Vec side{along[0] - ahead[0] * lean, along[1] - ahead[1] * lean, along[2] - ahead[2] * lean};
                    const float side_length = std::sqrt(dot(side, side));
                    if (side_length > 1e-3f) {
                        for (auto& v : side) v /= side_length;
                        const Vec behind{-ahead[0], -ahead[1], -ahead[2]};
                        const Vec above = cross(behind, side);
                        float across = 0, high = 0;
                        bool whole = true;
                        for (int corner = 0; corner < 4; ++corner) {
                            const float x = corner & 1 ? 1.0f : -1.0f, y = corner & 2 ? 1.0f : -1.0f;
                            const Vec p{middle[0] + a.opening_right[0] * x + a.opening_up[0] * y, middle[1] + a.opening_right[1] * x + a.opening_up[1] * y,
                                        middle[2] + a.opening_right[2] * x + a.opening_up[2] * y};
                            const float deep = dot(p, ahead);
                            if (deep < 0.05f) {
                                whole = false;
                                break;
                            }
                            across = std::max(across, std::abs(dot(p, side)) / deep);
                            high = std::max(high, std::abs(dot(p, above)) / deep);
                        }
                        // (No narrower than six degrees or so: a far opening has room around it in its picture.)
                        const float needed = std::max(std::max(high, across / aspect) * 1.06f, 0.05f);
                        if (whole && needed < view_tan) {
                            right = side, up = above, back = behind;
                            view_tan = needed;
                            slot.fit_x = slot.fit_y = 0;
                        }
                    }
                }
            }
        } else {
            const auto& p = slot.ask.pose;
            right = {p[0], p[1], p[2]}, up = {p[4], p[5], p[6]}, back = {p[8], p[9], p[10]}, eye = {p[12], p[13], p[14]};
            if (slot.ask.fov > 0) view_tan = std::tan(slot.ask.fov * 0.5f * std::numbers::pi_v<float> / 180.0f);
        }
        Fill f{};
        f.base = s.base, f.from = game_view, f.to = l.descriptions + l.count * build::description_size, f.texture = slot.texture;
        std::memcpy(f.camera, block.data(), sizeof(f.camera));
        const Vec origin{block[camera_origin_at], block[camera_origin_at + 1], block[camera_origin_at + 2]};
        const std::array<Vec, 4> rows{right, up, back, eye};
        for (std::size_t r = 0; r < 4; ++r)
            for (std::size_t c = 0; c < 3; ++c) {
                f.camera[camera_world_at + r * 4 + c] = rows[r][c];
                f.camera[r * 4 + c] = r == 3 ? rows[r][c] - origin[c] : rows[r][c];
            }
        f.fov = 2 * std::atan(view_tan);
        f.aspect = aspect;
        f.id = build::added_view_ids[i];
        // Only what is in front of a plane. Cut along the plane itself (the game's oblique clipping), the near plane left
        // at the game's own (a near plane pushed out metres cut the ground and the skater near the opening, and the
        // shadows, lights and hair worked out for the view with it); else, where the plane is seen edge on, the near
        // plane brought out as far as the plane lets it everywhere in the view.
        if (slot.ask.clipped) {
            const auto& n = slot.ask.clip_normal;
            const float behind = -dot(n, {eye[0] - slot.ask.clip_point[0], eye[1] - slot.ask.clip_point[1], eye[2] - slot.ask.clip_point[2]});
            const float reach = -dot(n, back) + view_tan * aspect * std::abs(dot(n, right)) + view_tan * std::abs(dot(n, up));
            // (In the camera's measure, the plane 1.5 cm out along its normal. Not for a view whose depth a plugin reads:
            // that depth is read as made with a plain near plane.)
            const float nz = dot(n, back);
            if (!slot.ask.depth && behind > 0.03f && nz < -0.02f && reach > 0.05f) {
                const Vec nudged{slot.ask.clip_point[0] + n[0] * 0.015f, slot.ask.clip_point[1] + n[1] * 0.015f, slot.ask.clip_point[2] + n[2] * 0.015f};
                f.oblique_plane[0] = dot(n, right), f.oblique_plane[1] = dot(n, up), f.oblique_plane[2] = nz;
                f.oblique_plane[3] = dot(n, {eye[0] - nudged[0], eye[1] - nudged[1], eye[2] - nudged[2]});
                f.oblique = std::isfinite(f.oblique_plane[0]) && std::isfinite(f.oblique_plane[1]) && std::isfinite(f.oblique_plane[2]) &&
                            std::isfinite(f.oblique_plane[3]);
            }
            if (!f.oblique && behind > 0 && reach > 1e-4f) {
                // (At most 1000 m: turned almost away from the plane, reach goes to nothing and the near plane past
                // anything the view draws.)
                f.near_plane = std::clamp(behind / reach, main_near, std::max(main_near, 1000.0f));
                // (Strict: as far as the opening's farthest point along the view. Seen slantwise, the back of the wall
                // behind the far side lies past the nearest one over most of the opening; 2026-12-15.)
                if (slot.ask.clip_strict && slot.ask.opening) {
                    const Vec ahead{-back[0], -back[1], -back[2]};
                    const auto& c = slot.ask.to; // (the opening's middle)
                    const float farthest = dot(ahead, {c[0] - eye[0], c[1] - eye[1], c[2] - eye[2]}) +
                                           std::abs(dot(ahead, slot.ask.opening_right)) + std::abs(dot(ahead, slot.ask.opening_up));
                    if (std::isfinite(farthest) && farthest > f.near_plane) f.near_plane = std::min(farthest, 1000.0f);
                }
                f.nearer = f.near_plane > main_near;
            }
        }
        // Its camera somewhere else than last frame's by more than a camera moves in one: nothing of last frame's is its.
        const float jump = std::hypot(eye[0] - slot.eye[0], eye[1] - slot.eye[1], eye[2] - slot.eye[2]);
        // (Or turned at once, as when it goes from the whole view to an opening's or back.)
        const float turned_by = std::hypot(back[0] - slot.camera[6], back[1] - slot.camera[7], back[2] - slot.camera[8]);
        f.cut = !slot.added || jump > 6.0f || turned_by > 0.75f;
        f.plain = !slot.ask.seen_through;
        f.shadows = std::clamp(slot.ask.shadows, 0.0f, 1.0f);
        f.list = list, f.pointer = l.pointers + l.count, f.count = l.count + 1;
        if (!fill(f)) {
            slot.added = false;
            refuse(s, slot, "the game's view could not be copied");
            continue;
        }
        ++l.count;
        if (!slot.added) slot.added_at = now;
        slot.added = true;
        slot.used = now;
        slot.eye = eye;
        slot.game_eye = game_eye;
        slot.why.clear();
        slot.camera = {right[0], right[1], right[2], up[0], up[1], up[2], back[0], back[1], back[2], eye[0], eye[1], eye[2]};
        slot.focal = static_cast<float>(height) * 0.5f / view_tan;
        slot.near_plane = f.nearer ? f.near_plane : main_near;
        std::move_backward(slot.built.begin(), slot.built.end() - 1, slot.built.end());
        slot.built[0] = {slot.camera, slot.focal, slot.near_plane, f.fov};
        if (!slot.said_added) {
            slot.said_added = true;
            // (Once: what the game's streaming takes of the view, beside the game's own view's.)
            float reference[2]{}, factor[2]{};
            std::uint8_t streamed[2]{};
            const std::uintptr_t both[2]{game_view, f.to};
            for (std::size_t v = 0; v < 2; ++v) {
                memory::peek(both[v] + build::view_reference_fov_offset, reference[v]);
                memory::peek(both[v] + build::view_streaming_scale_offset, factor[v]);
                memory::peek(both[v] + build::description_streamed_offset, streamed[v]);
            }
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World view %zu: for the game's streaming its reference field of view is %.4f (the game's own view's %.4f), its "
                            "distance factor %.4f (%.4f), its streaming byte %u (%u).",
                            i + 1, reference[1], reference[0], factor[1], factor[0], static_cast<unsigned>(streamed[1]),
                            static_cast<unsigned>(streamed[0]));
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World view %zu: added to the game's views as number %u (id %u, %ux%u, field of view %.1f of the game's %.1f "
                            "degrees, near %.2f of %.2f%s), on thread %lu.",
                            i + 1, l.count, static_cast<unsigned>(f.id), width, height, f.fov * (180.0f / std::numbers::pi_v<float>), main_fov * (180.0f / std::numbers::pi_v<float>),
                            f.nearer ? f.near_plane : main_near, main_near, f.oblique ? ", cut along its plane" : "", GetCurrentThreadId());
        }
        if (!slot.said_unseen && !slot.copies && now - slot.added_at > 3000) {
            slot.said_unseen = true;
            logging::printf(logging::Level::warning, logging::Channel::graphics,
                            "World view %zu: three seconds in the game's views and no picture of it was copied%s.", i + 1,
                            world_shader::picture_kind() ? "" : " (no world shader has chosen the picture it draws into yet)");
        }
    }
}

bool set_view_fov(std::uintptr_t base, std::uintptr_t view, float fov) noexcept {
    __try {
        reinterpret_cast<SetNumber>(base + build::set_fov_contract.rva)(reinterpret_cast<void*>(view), fov);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool set_view_camera(std::uintptr_t base, std::uintptr_t view, const shifted_view::Camera& camera) noexcept {
    __try {
        alignas(16) float block[36];
        std::memcpy(block, camera.data(), sizeof(block));
        reinterpret_cast<SetCamera>(base + build::set_camera_contract.rva)(reinterpret_cast<void*>(view), block);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool write_camera_copy(std::uintptr_t view, const shifted_view::Camera& camera) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(view + build::description_camera_offset), camera.data(), sizeof(camera));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The setters return early on equal input. Observe their calls during the game's own
// build, even when the resulting bytes match our previous adjustment. Our setters
// and those used by add_views run outside this scope.
thread_local ViewAdjustments<build::most_views>* building{};
void observe_fov(void* view, float value) {
    state().original_fov(view, value);
    if (!building) return;
    if (auto* entry = building->find(reinterpret_cast<std::uintptr_t>(view))) entry->native_fov();
}
void observe_camera(void* view, const void* value) {
    state().original_camera(view, value);
    if (!building) return;
    if (auto* entry = building->find(reinterpret_cast<std::uintptr_t>(view))) {
        shifted_view::Camera input{};
        entry->native_camera(memory::peek(reinterpret_cast<std::uintptr_t>(value), input) ? &input : nullptr);
    }
}

void change_game_view(State& s, ViewList* list) {
    const auto requested = view_requests().current(GetTickCount64);
    const bool asked = requested != ViewChange{};
    if (!asked && std::none_of(s.changes.entries.begin(), s.changes.entries.end(), [](const auto& e) { return e.description() != 0; })) {
        set_drawn_view_change({});
        return;
    }
    ViewList l{};
    const auto player = read_game_view(list, l);
    const std::uintptr_t view = player.description;
    auto* entry = s.changes.for_build(view, requested);
    float fov{};
    bool read{};
    if (entry) {
        if (memory::peek(view + build::view_fov_offset, fov))
            entry->apply_zoom(view, fov, requested.zoom, [&](float value) { return set_view_fov(s.base, view, value); });
        if (entry->main.view || entry->copy.view || requested.shift != std::array<float, 3>{}) {
            shifted_view::Camera camera{}, copy{};
            const bool have_main = memory::peek(view + build::camera_relative_offset, camera);
            const bool have_copy = memory::peek(view + build::description_camera_offset, copy);
            read = have_main && have_copy;
            entry->apply_shift(view, have_main ? &camera : nullptr, have_copy ? &copy : nullptr, requested.shift,
                               [&](const auto& value) { return set_view_camera(s.base, view, value); },
                               [&](const auto& value) { return write_camera_copy(view, value); });
        } else read = true;
    }
    const auto drawn = entry ? entry->drawn() : ViewChange{};
    set_drawn_view_change(drawn);
    const bool applied = drawn != ViewChange{};
    if (entry && applied && !s.change_said) {
        s.change_said = true;
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "World views: the plugins' zoom %.3f and shift %.2f %.2f %.2f put on the game's view (id %u, field of view %.4f).",
                        drawn.zoom, drawn.shift[0], drawn.shift[1], drawn.shift[2], static_cast<unsigned>(player.id),
                        entry->zoom.view ? entry->zoom.own : fov);
    } else if (asked && !applied && !s.change_refused_said) {
        s.change_refused_said = true;
        logging::printf(logging::Level::warning, logging::Channel::graphics, "World views: the plugins' zoom and shift are not put on: %s.",
                        !view ? player.why
                              : !read ? "the game's own view's camera could not be read"
                                      : "its camera is not whole, or the game's setter refused it");
    }
}

void* build_views_hook(ViewList* list, void* context) {
    auto& s = state();
    struct Building {
        ViewAdjustments<build::most_views>* previous{building};
        ~Building() { building = previous; }
    } scope;
    building = &s.changes;
    void* const result = s.original(list, context);
    building = nullptr; // exclude our own setters even in a nested build
    // (Nothing asked for and nothing to give back: the game's list as it is, and the copies kept a while let go of.)
    if (const auto now = GetTickCount64(); s.wanted_until.load(std::memory_order_relaxed) < now && !s.textures.load(std::memory_order_relaxed)) {
        if (s.keeping.load(std::memory_order_relaxed)) {
            try {
                prune(s);
            } catch (...) {}
        }
    } else {
        try {
            add_views(s, list);
        } catch (...) { /* A view not added is never worth the game's frame. */ }
    }
    // (Last: the views added are copies of the player's own as the game set it. A change not put on is never worth the
    // game's frame either.)
    try {
        change_game_view(s, list);
    } catch (...) {
        set_drawn_view_change({});
    }
    return result;
}

// Whether a view has a depth to read: asked for, copied as newly as its picture has to be (only once a second copy is
// recorded, as the picture's: until the first has run on the GPU the copy is all far away), and with the camera it was
// drawn with known.
bool has_depth(const Slot& slot, std::uint64_t now) noexcept {
    return slot.ask.depth && slot.depth_copy && slot.depth_copies >= 2 && slot.depth_built.focal > 0 && now - slot.depth_copied < fresh_ms;
}

// What a copy of a depth buffer is made as: the game's own typeless format (a copy from one texture to another is only
// allowed within one), or unknown for one whose depth plane is not a 32-bit float (the game's own are). And what that
// plane of it is read as.
DXGI_FORMAT depth_family(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
DXGI_FORMAT depth_read_as(DXGI_FORMAT family) noexcept {
    return family == DXGI_FORMAT_R32G8X24_TYPELESS ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R32_FLOAT;
}

// The view whose size this is, which nothing else of the game's has (add_views), or `most`.
std::size_t slot_of_size(const State& s, std::uint64_t width, std::uint64_t height) noexcept {
    const std::uint64_t size = (width << 32) | height;
    std::size_t found = most;
    for (std::size_t i = 0; i < most; ++i)
        if (s.sizes[i].load(std::memory_order_relaxed) == size) found = i;
    return found;
}

// A depth buffer of a view's own, finished: its depth plane (subresource 0) copied, when the view asks for it.
void on_depth_barrier(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_TRANSITION_BARRIER& b, BarrierFn original) {
    auto& s = state();
    auto* const resource = b.pResource;
    const auto desc = resource->GetDesc();
    const std::size_t at_slot = slot_of_size(s, desc.Width, desc.Height);
    if (at_slot == most || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1) return;
    const auto family = depth_family(desc.Format);
    if (family == DXGI_FORMAT_UNKNOWN) return;
    const auto now = GetTickCount64();
    std::unique_lock lock(s.mutex);
    auto& slot = s.slots[at_slot];
    const auto wanted = [&] { return slot.ask.depth && !slot.owner.empty() && slot.texture && desc.Width == slot.width && desc.Height == slot.height; };
    if (!wanted()) return;
    if (resource != slot.depth_from && slot.depth_said < most_said) {
        ++slot.depth_said;
        logging::printf(logging::Level::info, logging::Channel::graphics,
                        "World view %zu: its depth copied from %p (format %d, flags 0x%x, state 0x%x to 0x%x), on thread %lu.", at_slot + 1,
                        static_cast<void*>(resource), static_cast<int>(desc.Format), static_cast<unsigned>(desc.Flags),
                        static_cast<unsigned>(b.StateBefore), static_cast<unsigned>(b.StateAfter), GetCurrentThreadId());
    }
    slot.depth_from = resource;
    if (slot.depth_copy) {
        const auto ours = slot.depth_copy->GetDesc();
        if (ours.Width != desc.Width || ours.Height != desc.Height || ours.Format != family || !picture_copy::same_device(slot.depth_copy.Get(), resource)) {
            keep_a_while(s, slot.depth_copy);
            slot.depth_copies = 0;
        }
    }
    if (!slot.depth_copy) {
        if (now < slot.depth_retry_at) return;
        // (Made with the lock let go, as the picture's copy is.)
        lock.unlock();
        ComPtr<ID3D12Device> device;
        if (FAILED(resource->GetDevice(IID_PPV_ARGS(&device))) || !device) return;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC copy{};
        copy.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        copy.Width = desc.Width;
        copy.Height = desc.Height;
        copy.DepthOrArraySize = 1;
        copy.MipLevels = 1;
        copy.Format = family;
        copy.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL; // (a format with a depth plane is made no other way)
        copy.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> made;
        const bool failed = FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &copy, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                   nullptr, IID_PPV_ARGS(&made)));
        lock.lock();
        if (!wanted()) return;
        if (slot.depth_copy) return keep_a_while(s, made);
        if (failed) { // (the view is drawn without it, and it is asked for again a while later)
            slot.depth_retry_at = now + retry_ms;
            return;
        }
        slot.depth_copy = std::move(made);
        slot.depth_generation = ++s.generations;
        slot.depth_copies = 0;
    }
    picture_copy::record(list, original, resource, b.Subresource, b.StateBefore, slot.depth_copy.Get());
    ++slot.depth_copies;
    slot.depth_copied = now;
    if (slot.drawn.focal > 0) slot.depth_built = slot.drawn;
}

// The game's code is as it was read, and its list's builder hooked. Once: the game is running, so in a batch.
bool start(State& s, std::uintptr_t base) noexcept {
    if (s.started) return s.sound;
    s.started = true;
    for (const auto& contract : build::contracts) {
        std::array<unsigned char, 32> actual{};
        if (!memory::peek(base + contract.rva, actual) || actual != contract.bytes) {
            logging::log(logging::Level::warning, logging::Channel::graphics,
                         "World views: this game is not the one they were made for (the native contract at 0x{:x} did not match).", contract.rva);
            return false;
        }
    }
    s.base = base;
    void* const target = reinterpret_cast<void*>(base + build::build_views_contract.rva);
    void* original{};
    HookStatus status;
    {
        HookBatch batch;
        status = hook_prepare(target, reinterpret_cast<void*>(&build_views_hook), &original);
        if (status == HookOk && !original) status = HookUnsupportedFunction;
        if (status == HookOk) {
            s.original = reinterpret_cast<BuildViews>(original); // published before the hook is on
            status = hook_enable(target);
            if (status != HookOk) (void)hook_remove(target);
        }
    }
    // (In a batch it is only put down to be attached: whether it was is told by asking again.)
    if (status == HookOk && (status = hook_enable(target)) != HookOk) (void)hook_remove(target);
    if (status != HookOk) {
        logging::log(logging::Level::warning, logging::Channel::graphics, "World views: hooking the game's view list failed ({}).",
                     hook_status_string(status));
        return false;
    }
    logging::write(logging::Level::info, logging::Channel::graphics, "World views: the game's view list is hooked for this session.");
    return s.sound = true;
}

}

bool prepare_list(std::uintptr_t base) noexcept {
    if (!base) return false;
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        return start(s, base); // (once a session: tried again, it gives what the first try found)
    } catch (...) {
        return false;
    }
}

// Only zoom and shift need to observe the two native inputs. Keep ordinary world
// views available if either observer cannot be installed.
bool prepare_changes(std::uintptr_t base) noexcept {
    if (!prepare_list(base)) return false;
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        if (s.observing) return *s.observing;
        s.observing = false;
        // start() checked all contracts, possibly long before the first camera request.
        for (const auto& contract : {build::set_fov_contract, build::set_camera_contract}) {
            std::array<unsigned char, 32> bytes{};
            if (!memory::peek(base + contract.rva, bytes) || bytes != contract.bytes) return false;
        }
        auto* const fov = reinterpret_cast<void*>(base + build::set_fov_contract.rva);
        auto* const camera = reinterpret_cast<void*>(base + build::set_camera_contract.rva);
        void* original_fov{};
        void* original_camera{};
        bool queued{};
        {
            HookBatch batch;
            if (hook_prepare(fov, reinterpret_cast<void*>(&observe_fov), &original_fov) != HookOk) return false;
            if (hook_prepare(camera, reinterpret_cast<void*>(&observe_camera), &original_camera) != HookOk) {
                (void)hook_remove(fov);
                return false;
            }
            s.original_fov = reinterpret_cast<SetNumber>(original_fov);
            s.original_camera = reinterpret_cast<SetCamera>(original_camera);
            queued = original_fov && original_camera && hook_enable(fov) == HookOk && hook_enable(camera) == HookOk;
        }
        if (!queued || hook_enable(fov) != HookOk || hook_enable(camera) != HookOk) {
            (void)hook_remove(camera);
            (void)hook_remove(fov);
            logging::write(logging::Level::warning, logging::Channel::graphics, "World views: could not observe the game's camera inputs.");
            return false;
        }
        s.observing = true;
        return true;
    } catch (...) {
        return false;
    }
}

void prepare(std::uintptr_t base) noexcept {
    static std::atomic<bool> prepared{};
    if (!base || prepared.load(std::memory_order_acquire)) return;
    if (prepare_list(base)) world_detail::start(base); // (a view without it is still a view)
    prepared.store(true, std::memory_order_release); // (as set() would find it: not tried again every tick)
}

std::string set(std::uintptr_t base, std::string_view owner, int slot_index, std::optional<Ask> ask) noexcept {
    try {
        if (slot_index < 0 || slot_index >= most) return "there is no such view";
        auto& s = state();
        std::lock_guard lock(s.mutex);
        const auto now = GetTickCount64(); // (under the lock: no tick stored by another thread is after it)
        auto& slot = s.slots[static_cast<std::size_t>(slot_index)];
        const bool theirs = slot.owner == owner;
        if (!ask) {
            if (theirs) {
                slot.owner.clear();
                slot.until = 0;
                slot.why.clear();
            }
            return {};
        }
        if (!base) return "the game is not ready";
        if (!start(s, base)) return "this game's views are not as ReSkate knows them";
        world_detail::start(base); // (a view without it is still a view)
        if (!theirs && !slot.owner.empty() && slot.until > now) return "another plugin's view is in that place";
        // (Each view is the world drawn again at its size: both together at most the screen's.)
        float area = ask->scale * ask->scale;
        for (int j = 0; j < most; ++j) {
            const auto& other = s.slots[static_cast<std::size_t>(j)];
            if (j != slot_index && !other.owner.empty() && other.until > now) area += other.ask.scale * other.ask.scale;
        }
        if (area > 1.0001f) return "the two views together are at most the screen's size (their scales' squares add up to 1 at most)";
        if (!theirs) {
            // (Another's view now: nothing of the last one's is its. Its picture is copied anew before anything reads it.
            // The cameras built are kept: frames already under way are still a view's, not the game's own.)
            slot.why.clear();
            slot.copy_why.clear();
            slot.copies = 0;
            slot.copy_built = {};
            slot.depth_copies = 0;
            slot.depth_built = {};
        }
        if (!ask->depth && slot.depth_copy) drop_depth(s, slot);
        slot.owner = owner;
        slot.ask = *ask;
        slot.until = now + lease_ms;
        s.wanted_until.store(slot.until, std::memory_order_release);
        return slot.why.empty() ? slot.copy_why : slot.why;
    } catch (...) {
        return "the view could not be asked for";
    }
}

void clear(std::string_view owner) noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        for (auto& slot : s.slots)
            if (slot.owner == owner) {
                slot.owner.clear();
                slot.until = 0;
                slot.why.clear();
                slot.ask.keep_ms = 0; // (its texture given back in the next frame)
            }
    } catch (...) {}
}

Status status(std::string_view owner, int slot_index) noexcept {
    Status out;
    try {
        if (slot_index < 0 || slot_index >= most) return out;
        auto& s = state();
        std::lock_guard lock(s.mutex);
        const auto now = GetTickCount64(); // (under the lock: no tick stored by another thread is after it)
        const auto& slot = s.slots[static_cast<std::size_t>(slot_index)];
        if (slot.owner != owner || slot.until <= now) return out;
        if (const std::string& why = slot.why.empty() ? slot.copy_why : slot.why; !why.empty()) {
            out.state = "refused";
            out.why = why;
            return out;
        }
        out.state = "waiting";
        // (Why, while it is: what it waits for.)
        if (!slot.added || !slot.texture) out.why = "not in the game's views yet (a level in play, no menu open but Quick Drop or Build Kit)";
        else if (!world_shader::picture_kind()) out.why = "no world shader has drawn yet: a view is copied in the picture they are drawn into";
        else if (!slot.copies) out.why = "no picture of it copied yet";
        if (slot.texture) out.width = static_cast<int>(slot.width), out.height = static_cast<int>(slot.height);
        out.fitted = slot.added && slot.ask.opening && slot.fit_x == 0;
        if (slot.copy && slot.copies >= 2 && now - slot.copied < fresh_ms) {
            out.state = "drawn";
            out.why.clear();
            out.age_ms = static_cast<double>(now - slot.copied);
            out.depth = has_depth(slot, now);
        }
    } catch (...) {}
    return out;
}

void allow(bool playing) noexcept { state().playing.store(playing, std::memory_order_release); }
void screen(std::uint32_t width, std::uint32_t height) noexcept {
    auto& s = state();
    s.presents.fetch_add(1, std::memory_order_relaxed);
    s.screen_width.store(width, std::memory_order_relaxed);
    s.screen_height.store(height, std::memory_order_relaxed);
}

bool picture(int slot_index, Picture& out) noexcept {
    try {
        if (slot_index < 0 || slot_index >= most) return false;
        auto& s = state();
        if (!s.textures.load(std::memory_order_relaxed)) return false;
        std::lock_guard lock(s.mutex);
        const auto now = GetTickCount64(); // (under the lock: no tick stored by another thread is after it)
        const auto& slot = s.slots[static_cast<std::size_t>(slot_index)];
        // (Only once a second copy is recorded: until the first has run on the GPU the copy is black, as a committed
        // resource starts zeroed, and by the time the game records another frame's the first's has most often run. A
        // frame of black is the worst of it, never what was in its memory before.)
        if (!slot.copy || slot.copies < 2 || now - slot.copied >= fresh_ms) return false;
        out.texture = slot.copy;
        out.format = slot.format;
        out.generation = slot.generation;
        // (The camera the copied picture was drawn with, when known: else the newest built.)
        const bool known = slot.copy_built.focal > 0;
        out.camera = known ? slot.copy_built.camera : slot.camera;
        out.focal = known ? slot.copy_built.focal : slot.focal;
        out.width = static_cast<float>(slot.width), out.height = static_cast<float>(slot.height);
        out.fit_x = slot.fit_x, out.fit_y = slot.fit_y;
        // (The depth is copied before the picture: in between, it is a newer frame's, and goes with no camera here.)
        if (has_depth(slot, now) && slot.depth_built == slot.copy_built) {
            out.depth = slot.depth_copy;
            out.depth_format = depth_read_as(slot.depth_copy->GetDesc().Format);
            out.depth_generation = slot.depth_generation;
            out.near_plane = slot.depth_built.near_plane;
        }
        return true;
    } catch (...) {
        return false;
    }
}

void release() noexcept {
    try {
        auto& s = state();
        std::lock_guard lock(s.mutex);
        for (auto& slot : s.slots) {
            keep_a_while(s, slot.copy);
            drop_depth(s, slot);
            slot.target = nullptr;
            slot.target_kind = 0;
            slot.copies = 0;
            slot.copy_built = {};
            slot.copy_why.clear();
            slot.copy_retry_at = 0;
        }
    } catch (...) {}
}

bool on() noexcept { return state().textures.load(std::memory_order_relaxed) != 0; }

bool sized(std::uint64_t width, std::uint64_t height) noexcept {
    auto& s = state();
    const std::uint64_t size = (width << 32) | height;
    for (const auto& one : s.sizes)
        if (one.load(std::memory_order_relaxed) == size) return true;
    std::uint64_t now = 0;
    for (std::size_t i = 0; i < most; ++i) {
        const auto until = s.dropped_until[i].load(std::memory_order_acquire);
        if (!until) continue;
        if (!now) now = GetTickCount64();
        if (now < until && s.dropped_sizes[i].load(std::memory_order_relaxed) == size) return true;
    }
    return false;
}

bool added_camera(const std::array<float, 16>& m, float fov) noexcept {
    try {
        auto& s = state();
        if (!s.textures.load(std::memory_order_relaxed)) return false;
        std::lock_guard lock(s.mutex);
        const auto now = GetTickCount64(); // (under the lock: no tick stored by another thread is after it)
        // The nearest of them all: a camera that only turns a little is as good as the same from one frame to the next, and
        // two views may look from one place, each as wide as it is.
        Slot* of = nullptr;
        Slot::Built found;
        float nearest = 0;
        for (auto& slot : s.slots) {
            // (Not a second after it was last among the game's views, its owner's lease over or not: no frame the renderer
            // has under way is its then. Until then the frames under way may still be, after it stopped.)
            if (!slot.used || now - slot.used > 1000) continue;
            for (const auto& b : slot.built) {
                const auto& c = b.camera;
                if (!(b.focal > 0)) continue;
                // (One built where the game's own camera was is not told apart from the game's: the game's it is.)
                if (std::hypot(c[9] - slot.game_eye[0], c[10] - slot.game_eye[1], c[11] - slot.game_eye[2]) < 0.01f) continue;
                const float place = std::hypot(m[12] - c[9], m[13] - c[10], m[14] - c[11]);
                const float back = std::hypot(m[8] - c[6], m[9] - c[7], m[10] - c[8]);
                const float up = std::hypot(m[4] - c[3], m[5] - c[4], m[6] - c[5]); // (one that only rolls)
                const float apart = place + back + up + (fov > 0 ? std::abs(fov - b.fov) : 0.0f);
                if (place < 0.01f && back < 0.01f && (!of || apart < nearest)) of = &slot, found = b, nearest = apart;
            }
        }
        if (of) {
            of->drawn = found;
            return true;
        }
    } catch (...) {}
    return false;
}

bool place(int slot_index, std::array<float, 12>& camera, std::array<float, 3>* game_eye) noexcept {
    try {
        if (slot_index < 0 || slot_index >= most) return false;
        auto& s = state();
        if (!s.textures.load(std::memory_order_relaxed)) return false;
        std::lock_guard lock(s.mutex);
        const auto now = GetTickCount64(); // (under the lock: no tick stored by another thread is after it)
        const auto& slot = s.slots[static_cast<std::size_t>(slot_index)];
        if (!slot.added || now - slot.used > 1000) return false;
        camera = slot.camera;
        if (game_eye) *game_eye = slot.game_eye;
        return true;
    } catch (...) {
        return false;
    }
}

void on_barrier(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_BARRIER& b, BarrierFn original) noexcept {
    if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || !b.Transition.pResource || !original) return;
    // The game is done writing a picture, by drawing or by compute, and goes on to read it. (Half of a split barrier
    // leaves it in no state at all.)
    if (b.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) return;
    const auto before = b.Transition.StateBefore, after = b.Transition.StateAfter;
    const bool depth = before == D3D12_RESOURCE_STATE_DEPTH_WRITE && (after & depth_reads);
    if (depth && (b.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || b.Transition.Subresource == 0)) {
        try {
            on_depth_barrier(list, b.Transition, original);
        } catch (...) { /* (nor a depth) */ }
        return;
    }
    if (!(before & writes) || !(after & reads) || (after & writes)) return;
    if (b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && b.Transition.Subresource != 0) return;
    try {
        auto& s = state();
        auto* const resource = b.Transition.pResource;
        const auto desc = resource->GetDesc();
        // A view's own: of its size, which nothing else of the game's has (add_views).
        const std::size_t at_slot = slot_of_size(s, desc.Width, desc.Height);
        if (at_slot == most) return;
        if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
        // The world as the game lit it, before its tone mapping, of the kind the shaders are drawn into in the game's own
        // view: the same place in the view's drawing, so the same light. Until that kind is chosen no shader draws, so
        // nothing reads a view: nothing is copied. (Each copy is a whole picture of the view's size: no other lit picture
        // of it is copied. The game's texture the view was given is not the one written; the other pictures of its size
        // are what the game lights it from, in false colours.)
        const std::uint64_t wanted = world_shader::picture_kind();
        if (!wanted) return;
        const std::uint64_t kind = world_shader::picture_kind_of(desc, before);
        if (!kind) return;
        // (Read as the shaders' own picture of that kind is: the kind's low byte, a typeless format's float one.)
        const auto read = static_cast<DXGI_FORMAT>(kind & 0xff);
        const auto now = GetTickCount64();
        std::unique_lock lock(s.mutex);
        auto& slot = s.slots[at_slot];
        const auto mine = [&] { return slot.texture && desc.Width == slot.width && desc.Height == slot.height; };
        if (!mine()) return;
        // One taken is the view's from then on, whatever is done to it later in the frame.
        if (!(kind == wanted || (resource == slot.target && slot.target_kind == wanted))) return;
        if (resource != slot.target && slot.events_said < most_said) {
            ++slot.events_said;
            logging::printf(logging::Level::info, logging::Channel::graphics,
                            "World view %zu: copied from %p (format %d, flags 0x%x, state 0x%x to 0x%x), on thread %lu.", at_slot + 1,
                            static_cast<void*>(resource), static_cast<int>(desc.Format), static_cast<unsigned>(desc.Flags),
                            static_cast<unsigned>(before), static_cast<unsigned>(after), GetCurrentThreadId());
        }
        if (resource != slot.target || kind == wanted) slot.target_kind = kind;
        slot.target = resource;
        // Our copy: the same size and format, made the first time and when the game's changed.
        if (slot.copy) {
            // (Made again at once when the game's device was made anew, and its pictures with it.)
            if (!picture_copy::same_device(slot.copy.Get(), resource)) {
                keep_a_while(s, slot.copy);
            } else {
                const auto ours = slot.copy->GetDesc();
                const bool same = ours.Width == desc.Width && ours.Height == desc.Height && ours.Format == desc.Format;
                // (Pictures of two formats taken in turn are not a copy made anew each time: the one it has stays a while.)
                if (!same && now - slot.copy_made < 1000) return;
                if (!same) keep_a_while(s, slot.copy);
            }
        }
        if (!slot.copy) {
            if (now < slot.copy_retry_at) return; // (one the device did not make is asked for again a while later)
            // (Made with the lock let go: the device may take a while, and the game's other threads ask the views too.)
            lock.unlock();
            ComPtr<ID3D12Device> device;
            if (FAILED(resource->GetDevice(IID_PPV_ARGS(&device))) || !device) return;
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC copy = desc;
            copy.Alignment = 0;
            copy.MipLevels = 1;
            copy.Flags = D3D12_RESOURCE_FLAG_NONE;
            ComPtr<ID3D12Resource> made;
            const bool failed = FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &copy, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                       nullptr, IID_PPV_ARGS(&made)));
            lock.lock();
            // (The view dropped or made anew meanwhile, or another thread made its copy: this one is not its.)
            if (!mine() || slot.target != resource) return;
            if (slot.copy) return keep_a_while(s, made);
            if (failed) {
                slot.copy_retry_at = now + retry_ms;
                return refuse(s, slot, slot.copy_why, "no room for its picture's copy");
            }
            slot.copy = std::move(made);
            slot.copy_why.clear();
            slot.format = read;
            slot.copy_made = now;
            slot.generation = ++s.generations;
            slot.copies = 0;
            slot.copy_built = {};
        }
        picture_copy::record(list, original, resource, b.Transition.Subresource, before, slot.copy.Get());
        ++slot.copies;
        slot.copied = now;
        if (slot.drawn.focal > 0) slot.copy_built = slot.drawn;
    } catch (...) { /* A picture not copied is never worth the game's frame. */ }
}
}
