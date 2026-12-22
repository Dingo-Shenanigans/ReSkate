#pragma once
#include "Engine/Game/Build/fingerprint.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace dingosdk::game::build::v20260929::world_views {
// Supported SHA-256 fbce74d5e28ef525dbba2cb4adbebc13405bdbd88f31bc940bca45e4ae88b8f9.
// The views of the world the game draws each frame, and one more beside them
// (Extension/Rendering/world_views.h). Read in the game's code 2026-12-14.
//
// Each frame the render loop's state stream builds a list of view descriptions, one for each view
// source (the player's camera, and the game's own render-to-texture views): 0x3eb88f0(list, context),
// whose own string names it "buildGameRenderViewParams". The list is {descriptions, view pointers,
// count}: the descriptions an array of 15 in the render loop's own object, 0x1240 bytes each, the
// pointers naming the same descriptions 0x150 in. The frame's renderer copies each description into
// a view of its own later (0x3f0bab0), so what the list holds as that function returns is what is
// drawn.
inline constexpr Fingerprint build_views_contract{0x3eb88f0, {
    0x40,0x55,0x48,0x8d,0xac,0x24,0xc0,0xe8,0xff,0xff,0xb8,0x40,0x18,0x00,0x00,0xe8,
    0x5c,0x31,0x5b,0x01,0x48,0x2b,0xe0,0x48,0x8b,0x05,0xb2,0xba,0x30,0x03,0x48,0x33}};
inline constexpr std::size_t most_views = 15;
inline constexpr std::size_t description_size = 0x1240;
inline constexpr std::uintptr_t description_pointer_offset = 0x150; // what the list's pointer names in it

// A description: the view that is drawn at +0, a second one for culling used only when the byte at
// +0x1140 is set, the part of the screen it takes (u16 x, y, width, height; all 0 for all of its
// target), the screen it is on (0 the game's, -1 none), its view id (a key the renderer keeps what
// it keeps from frame to frame under: 0 the player's; the game's own names end at 5), whether its
// camera jumped this frame (nothing of last frame's is blended in then), a name, and the texture it
// is drawn into instead of the screen (none: the screen).
inline constexpr std::uintptr_t description_cull_view_offset = 0x1140; // u8
// (A copy of the camera of the description's own, 0x90 bytes as the view's below, from another field of the game's
// camera: what the renderer does with it was not read. A view added gets its camera here too.)
inline constexpr std::uintptr_t description_camera_offset = 0x1160;
inline constexpr std::uintptr_t description_rectangle_offset = 0x1148; // u16[4]
inline constexpr std::uintptr_t description_screen_offset = 0x1150;    // i32
inline constexpr std::uintptr_t description_id_offset = 0x1154;        // u16
inline constexpr std::uintptr_t description_cut_offset = 0x1220;       // u8
inline constexpr std::uintptr_t description_target_offset = 0x1230;    // texture (the name before it, at +0x1228, is left as copied)
// The view ids for the views added: the last two of the game's own names for them
// (LocalPlayerViewId's Custom3 and Custom4), which the game is not known to use.
inline constexpr std::array<std::uint16_t, 2> added_view_ids{4, 5};

// The view that is drawn (0x5c0 bytes) begins with its camera, 0x90 bytes: the camera's matrix (rows
// right, up, back and position, as skater_render.h reads them from the copy made for the shaders)
// with its position measured from an origin, the same with its position in the world, and that
// origin. Then the vertical field of view (radians) at +0x104, the near plane's distance at +0x114
// and the picture's width over its height at +0x11c. What the renderer works out from them is made
// again when they change: the setters store the value and mark it, and are called as the game calls
// them (the view in rcx, the camera by pointer in rdx, a number in xmm1).
inline constexpr std::size_t camera_block_size = 0x90;
inline constexpr std::uintptr_t camera_relative_offset = 0x00; // float[16]
inline constexpr std::uintptr_t camera_world_offset = 0x40;    // float[16]
inline constexpr std::uintptr_t camera_origin_offset = 0x80;   // float[4]
inline constexpr std::uintptr_t view_fov_offset = 0x104;       // float, radians
inline constexpr std::uintptr_t view_near_offset = 0x114;      // float, metres
inline constexpr std::uintptr_t view_far_offset = 0x118;       // float, metres
inline constexpr std::uintptr_t view_aspect_offset = 0x11c;    // float
// What the game's mesh and texture streaming take of each drawn view (read in its code 2026-12-14, 0x50864b0 and
// 0x3e776e0): a reference field of view at +0x110 and, worked out from it, the factor a view's distances are
// multiplied by at +0x2b8 (tan(fov / 2) / tan(reference / 2): smaller asks for more detail); and a byte of the
// description at +0x1208 that, 0 in any view, has the frame's mesh streaming update left out. ReSkate says them
// in the log once for each view added beside the game's own.
inline constexpr std::uintptr_t view_reference_fov_offset = 0x110;   // float, radians
inline constexpr std::uintptr_t view_streaming_scale_offset = 0x2b8; // float
// 0x3e776e0 works them out only when asked, with the mark 4 (bit 2) of the marks at +0x140 (the setters mark 0xf): 1 / (2 tan(fov /
// 2)) at +0x2b4, the factor at +0x2b8 and its square at +0x2bc. A view added beside the game's own kept the factor of
// the game's view it was copied from, its mark never taken (1.2238 at 14 and 22 degrees, three seconds on: 2026-12-16).
inline constexpr std::uintptr_t view_marks_offset = 0x140, view_focal_offset = 0x2b4, view_streaming_scale_squared_offset = 0x2bc;
inline constexpr std::uint32_t view_mark_streaming = 4;
inline constexpr std::uintptr_t description_streamed_offset = 0x1208; // u8
// What a view may leave out. Its mask: one bit says that what is seen through (particles, glass, flares) is drawn in
// it. (The bits beside it are the solid world and the sky: not touched.) And how far its sun shadows reach, against
// the game's setting: 1 as the game's own view has it, at 0 the view has none.
inline constexpr std::uintptr_t description_mask_offset = 0x1204;            // u32
inline constexpr std::uint32_t description_mask_seen_through = 0x10000000;
inline constexpr std::uintptr_t description_shadow_distance_offset = 0x1210; // float
inline constexpr Fingerprint set_camera_contract{0x3e745a0, {
    0xc5,0xf8,0x10,0x02,0xc5,0xf8,0xc2,0x09,0x00,0xc5,0xf8,0x50,0xc1,0x83,0xe0,0x07,
    0x3c,0x07,0x75,0x5e,0xc5,0xf8,0x10,0x42,0x10,0xc5,0xf8,0xc2,0x49,0x10,0x00,0xc5}};
inline constexpr Fingerprint set_fov_contract{0x3e743a0, {
    0x40,0x53,0x48,0x83,0xec,0x20,0xc5,0xfa,0x10,0x81,0x04,0x01,0x00,0x00,0xc5,0xf8,
    0x2e,0xc1,0xc5,0xf8,0x28,0xd1,0x48,0x8b,0xd9,0x7a,0x02,0x74,0x28,0xc5,0xfa,0x10}};
inline constexpr Fingerprint set_aspect_contract{0x3e741a0, {
    0x40,0x53,0x48,0x83,0xec,0x20,0xc5,0xfa,0x10,0x81,0x1c,0x01,0x00,0x00,0xc5,0xf8,
    0x2e,0xc1,0x48,0x8b,0xd9,0x7a,0x02,0x74,0x24,0xc5,0xfa,0x10,0x81,0x04,0x01,0x00}};
inline constexpr Fingerprint set_near_contract{0x3e74470, {
    0xc5,0xfa,0x10,0x81,0x14,0x01,0x00,0x00,0xc5,0xf8,0x2e,0xc1,0x7a,0x02,0x74,0x0f,
    0x83,0x89,0x40,0x01,0x00,0x00,0x0b,0xc5,0xfa,0x11,0x89,0x14,0x01,0x00,0x00,0xc3}};
// A view's oblique clip plane: 0x3e744a0 sets whether it is used (the byte at view+135), 0x3e744c0 sets the plane (four
// floats to view+b0, in the camera's measure, what has dot(n, p) + d >= 0 kept); each marks the view changed (+140 |= b).
// The projection builder (0x3e63ea0, from 0x3e63d30) hands them to 0x3e5db60, which makes the projection's near plane
// that plane while +135 is set.
inline constexpr Fingerprint set_oblique_flag_contract{0x3e744a0, {
    0x38,0x91,0x35,0x01,0x00,0x00,0x74,0x0d,0x83,0x89,0x40,0x01,0x00,0x00,0x0b,0x88,
    0x91,0x35,0x01,0x00,0x00,0xc3,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc}};
inline constexpr Fingerprint set_oblique_plane_contract{0x3e744c0, {
    0xc5,0xf8,0x10,0x02,0xc5,0xf8,0xc2,0x89,0xb0,0x00,0x00,0x00,0x00,0xc5,0xf8,0x50,
    0xc1,0x83,0xf8,0x0f,0x74,0x0f,0x83,0x89,0x40,0x01,0x00,0x00,0x0b,0xc5,0xf8,0x11}};

// A texture for a view to be drawn into, made as the game makes its own render textures
// (0x143e9bb04 on): a description filled by 0x3e32dc0(description, name, type, format, width,
// height, depth, sized by the screen, two scales in one qword, mips, output type, nothing), then
// the renderer's own call for it (its vtable's +0xa0: renderer, description, resized with the
// screen), which also enters it among the renderer's targets: a view whose texture is not among
// them gets no target at all. It comes back without a reference for the caller, who takes one
// (the texture's +0x10) and, to end it, has the renderer forget it (+0xa8: renderer, texture; the
// renderer frees its own a few frames later) and lets its own go (+0x18).
inline constexpr std::uintptr_t renderer_pointer = 0x76fbaa0;
inline constexpr std::uintptr_t renderer_vtable = 0x64f0ef8;
inline constexpr std::uintptr_t renderer_make_target_slot = 0xa0;
inline constexpr std::uintptr_t renderer_forget_target_slot = 0xa8;
inline constexpr Fingerprint make_target_contract{0x3ef6340, {
    0x48,0x8b,0x89,0x60,0x0d,0x00,0x00,0xe9,0x44,0xc5,0xf3,0xff,0xcc,0xcc,0xcc,0xcc,
    0x4c,0x8b,0xdc,0x49,0x89,0x5b,0x10,0x57,0x48,0x81,0xec,0x90,0x00,0x00,0x00,0x45}};
inline constexpr Fingerprint forget_target_contract{0x3f02e00, {
    0x44,0x8b,0x81,0xb0,0x0c,0x00,0x00,0x48,0x8b,0x89,0x60,0x0d,0x00,0x00,0xe9,0xcd,
    0x4e,0xf3,0xff,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc}};
inline constexpr Fingerprint describe_texture_contract{0x3e32dc0, {
    0x40,0x53,0x55,0x57,0x48,0x83,0xec,0x30,0x80,0xbc,0x24,0x88,0x00,0x00,0x00,0x00,
    0x48,0x8b,0xd9,0x48,0x89,0x74,0x24,0x50,0x4c,0x89,0x64,0x24,0x58,0x45,0x8b,0xe0}};
inline constexpr std::size_t texture_description_size = 0xc0;
// The format as the order of the game's own names has it (RenderFormat_R8G8B8A8_UNORM: the format the game's own call
// falls back on, 0x143e9bafe). The type is not as the order of its names has it: 0 is a flat texture of one layer to the
// game's device (D3D12_RESOURCE_DIMENSION_TEXTURE2D), where 2, TextureType_2d by that order, is one of three dimensions,
// which Direct3D makes no wider than 2048 (a view of a 2560 screen's size was refused as one). Seen in what the game asks
// Direct3D for each type; the game's own callers take theirs from data.
inline constexpr std::uint32_t texture_type_flat = 0;
inline constexpr std::uint32_t texture_format_rgba8 = 18;
inline constexpr std::uintptr_t texture_add_reference_slot = 0x10;
inline constexpr std::uintptr_t texture_release_slot = 0x18;
inline constexpr std::uintptr_t texture_width_slot = 0x90;
inline constexpr std::uintptr_t texture_height_slot = 0x98;

// Where the game's device made no resource (a size or kind Direct3D refused) the game shows an error box, and the
// session may end with it. The game makes a resource in a heap it has (0x40eb152) or on its own (0x40eb275), and
// each of the two looks at a byte of its own first and shows no box when it is 0 (the box's own "do not show again"
// clears it); the texture comes back null either way. Scale 1 of a 2560x1440 screen (2560x1444, then 2560x1436) was
// refused on its own so, 2026-12-14: the box of that day was the second's, and turning off the first's did nothing.
inline constexpr Fingerprint resource_error_contract{0x40eb158, {
    0x80,0x3d,0xcd,0x4c,0x0a,0x03,0x00,0x0f,0x84,0x8f,0x00,0x00,0x00,0x85,0xc0,0x0f,
    0x89,0x87,0x00,0x00,0x00,0x48,0x8d,0x4d,0xdf,0x41,0xb9,0x5e,0x04,0x00,0x00,0x48}};
inline constexpr Fingerprint resource_error_own_contract{0x40eb27b, {
    0x80,0x3d,0xab,0x4b,0x0a,0x03,0x00,0x74,0x4c,0x85,0xc0,0x79,0x48,0x48,0x8d,0x4d,
    0xdf,0x41,0xb9,0x6e,0x04,0x00,0x00,0x48,0x89,0x4c,0x24,0x30,0x4c,0x8d,0x05,0x92}};
inline constexpr std::array<std::uintptr_t, 2> resource_errors_shown{0x718fe2c, 0x718fe2d};

inline constexpr std::array<Fingerprint, 12> contracts{build_views_contract, set_camera_contract, set_fov_contract, set_aspect_contract,
    set_near_contract, set_oblique_flag_contract, set_oblique_plane_contract, make_target_contract, forget_target_contract, describe_texture_contract, resource_error_contract,
    resource_error_own_contract};
}
