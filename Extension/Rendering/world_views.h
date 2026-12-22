#pragma once
#include <array>
#include <cstdint>
#include <d3d12.h>
#include <optional>
#include <string>
#include <string_view>
#include <wrl/client.h>

// Other views of the world, drawn by the game each frame beside its own (reskate.world.view): what a camera
// somewhere else sees, as a picture the plugins' world shaders read (Extension/UI/Overlay/world_shader.h, t8 and t9),
// and, when asked for, the depth it was drawn with (t10 and t11).
// A doorway to another place, a mirror, a screen in the world showing a camera's view.
//
// How (Engine/Game/Build/20260929/world_views.h says what was found in the game): each frame the game builds a list of
// the views it will draw, one for each camera, and has a kind of its own that is drawn into a texture instead of the
// screen. A view asked for here is one more entry in that list: a copy of the player's own view with another camera
// and a texture of ours for it, made by the game's own call for such textures. Everything after that is the game's:
// the view is culled, lit, shadowed and finished as the player's own is, skaters and all, and costs as much again as
// its size is of the screen's.
//
// The picture: the game draws a view into pictures of its own, of the size of the view's texture (a size nothing else
// of the game's has). The one taken is the view's lit picture before the game's tone mapping, of the kind the world
// shader is drawn into in the player's own view (world_shader::picture_kind), so a shader that shows it adds light of
// the same measure as the picture it is drawn into. It is copied where the game's command lists move it out of being
// written, on the game's own list, into a texture of ours that the world shader reads. So the picture read is the last
// one the game finished: this frame's or the one before, by where in its frame the game draws the view.
//
// The depth (Ask::depth): the view's own depth buffer, told by its size as the picture is, copied the same way each time
// the game has finished writing it and goes on to read it: the last of them before the picture is read is the whole view's.
namespace dingosdk::world_views {
inline constexpr int most = 2;

// A view asked for: a camera of the plugin's own (`pose`: rows right, up, back and position; `fov` its vertical field
// of view in degrees, 0 the game's camera's), or the game's camera of each frame carried through the rigid move that
// takes `from` to `to` turned by `rotation` (`through`). `clipped`: only what is in front of the plane through
// `clip_point` is drawn, `clip_normal` pointing at what is (view_clip.h): cut along the plane itself, or, where the game's
// clipping cannot take it (the plane not facing the way the view looks, seen edge on from far off) and for a view whose
// `depth` a plugin reads, the view's near plane brought out to the plane where the view's edges meet it nearest, so some
// of what is behind it, towards the edges, may still be drawn. `clip_strict` (with `opening`, where the near plane is
// brought out): out to the opening's farthest point along the view instead, so nothing behind the plane is drawn in the
// opening and what is in front of it nearer than that point is lost. `scale`: the picture's size against the screen's.
struct Ask {
    bool through{};
    std::array<float, 16> pose{};
    float fov{};
    std::array<float, 3> from{}, to{};
    std::array<float, 4> rotation{0, 0, 0, 1};
    bool clipped{};
    std::array<float, 3> clip_point{}, clip_normal{};
    bool clip_strict{};
    float scale{0.5f};
    // A view through a move that takes in only an opening at `to` (a doorway's far side): its half width and half
    // height there, as vectors. The view's camera stays where the game's is carried to, is aimed at the opening and
    // turned so its picture's long side lies along the opening's longer one, and its field of view is the opening's:
    // the picture's pixels all go to what the doorway shows, and the game draws no more of the world than that.
    // Its picture no longer lies over the game's own pixel for pixel: a shader finds a pixel's place in it by the
    // pixel's direction and the view's camera (Picture::fit_x and fit_y are 0 then). While the opening takes up more
    // than the screen (the camera is at it), the view is the whole one, as without.
    bool opening{};
    std::array<float, 3> opening_right{}, opening_up{};
    // What the view may leave out, for its cost: how far its sun shadows reach against the game's own view's (1 the
    // same, 0 none: the far side is lit flat), and whether what is seen through (particles, glass, flares) is drawn.
    float shadows{1};
    bool seen_through{true};
    // How long its texture is kept after it was last drawn (ms), for the view to come back without the game making it
    // and its depth anew (a world shader over it would lose the scene's depth for a moment). 0 to 120000.
    std::uint32_t keep_ms{5000};
    // Its depth copied beside its picture (Picture::depth): how far off what each pixel shows is.
    bool depth{};
};
// Client thread. The owner's view in `slot` (0 or 1) for the next 300 ms (so every tick), or none. The first one
// asked for hooks the game's view list. Both views together are at most the screen's size (their scales' squares add
// up to 1 at most): each is the world drawn again at its size. Empty, or why it is not drawn.
std::string set(std::uintptr_t image_base, std::string_view owner, int slot, std::optional<Ask> ask) noexcept;
// Client thread. The game's view list (and its detailed world) hooked now, as the first view asked for would: ReSkate's
// own tick calls it while a plugin that may ask for views is loaded, so installing the hooks (which holds every thread of
// the game, and waits on one that is ending) is not counted in that plugin's handler's time. Once a session; after that
// it costs one atomic load.
void prepare(std::uintptr_t image_base) noexcept;
// Client thread. Observe the game's camera setters during the list build for zoom and
// shift. These requests draw no additional view and need no detailed world hook.
bool prepare_changes(std::uintptr_t image_base) noexcept;
// The owner's views let go of, their textures with them (as with keep_ms 0): the plugin is gone.
void clear(std::string_view owner) noexcept;
// "off", "waiting" (asked for, no picture yet), "drawn" or "refused" (and why); its picture's size; how old the newest
// picture is (ms; -1 without one).
struct Status {
    std::string state{"off"}, why; // why: refused, or what a waiting view waits for
    int width{}, height{};
    double age_ms{-1};
    bool fitted{}; // drawn of its opening alone now (Ask::opening), not whole
    bool depth{};  // with its depth (Ask::depth)
};
Status status(std::string_view owner, int slot) noexcept;
// Client thread, every tick: whether the world is being played now (a level in play), and whether a game menu is open over
// it (not Quick Drop or Build Kit, where an object is placed in the world, nor the replay editor). Views are only added in
// play; in a menu only a plugin's whose world shader is drawn in menus too (world_shader.h's drawn_in_menus).
void allow(bool playing, bool in_menu) noexcept;
// Each present: the screen's size (a view's own is `scale` of it). The presents are counted: a copy replaced is let go of
// only some presents later (the GPU is past every list that can use it by then).
void screen(std::uint32_t width, std::uint32_t height) noexcept;
// The overlay's graphics torn down (a resize, or the end): the copies let go of, as when replaced. The game's own
// textures for the views are its renderer's, kept.
void release() noexcept;

// For the world shader, each frame it draws. The picture of the view in `slot`: our copy (a pixel shader resource
// between the game's command lists; a reference of the world shader's own, which it lets go of once the GPU is past the
// lists that read it), the format to read it as,
// a number that changes with the texture, the camera the copied picture was drawn with (right, up, back, eye; the
// newest built until the renderer is seen drawing one), its focal length in
// its own pixels and its size, and for a view through a move how the screen lies in it (a screen position uv is the
// picture's 0.5 + (uv - 0.5) * fit). False without a picture newer than half a second.
struct Picture {
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    DXGI_FORMAT format{};
    std::uint64_t generation{};
    std::array<float, 12> camera{};
    float focal{}, width{}, height{};
    float fit_x{1}, fit_y{1};
    // Its depth, when asked for and copied as newly as the picture (null without): a float a pixel, 1 at the near plane and
    // 0 far away, so a pixel's distance along the view is near_plane / depth. The number changes with the texture.
    Microsoft::WRL::ComPtr<ID3D12Resource> depth;
    DXGI_FORMAT depth_format{}; // the format to read it as
    std::uint64_t depth_generation{};
    float near_plane{};
};
bool picture(int slot, Picture& out) noexcept;
// Whether any view's picture is being looked for: the barrier hook asks before anything else.
bool on() noexcept;
// Whether a picture of this size is one of a view's own (no other of the game's has a view's size), or was until half
// a second ago (frames under way still draw it): the world shader's searches for the world's depth and the scene's own
// leave those out.
bool sized(std::uint64_t width, std::uint64_t height) noexcept;
// Any thread (the renderer's): whether a view the renderer draws is one of these, by its camera (rows right, up, back,
// place, in the world, four floats each) being the one a view was built with in its last frames. A copy of the game's
// own view, it is otherwise told from it by nothing: the camera of the game's picture was taken from one now and then,
// and the world shaders were drawn from a doorway's far side (a world shader over a view's picture blinked away, 2026-12-15).
// `fov`: the renderer's copy's own, in radians, or 0 when it is not known.
bool added_camera(const std::array<float, 16>& world, float fov) noexcept;
// Where a view's camera is (rows right, up, back, position), while the view is among the game's, and where the game's own
// camera was when it was built: for what follows a view's place (world_detail).
bool place(int slot, std::array<float, 12>& camera, std::array<float, 3>* game_eye = nullptr) noexcept;
// From the depth tap's ResourceBarrier hook, for each barrier the game records, before the game's own is recorded.
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
void on_barrier(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_BARRIER& barrier, BarrierFn original) noexcept;
}
