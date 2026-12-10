#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// The game's picture in a shape a plugin asks for (reskate.screen.shape): a real 4:3 (or any shape), not the screen's
// picture stretched or cut. The game renders a picture of that shape when its swap chain is (RenderDevice.FullscreenWidth
// and Height, which it takes while it runs), and shows it 1:1 when its window is that size too. So the window is sized to
// it, as big as fits, in the middle of its monitor, with a black window of ReSkate's own behind it over the rest of the
// monitor (the taskbar told the game is full screen, so it stays out of the way), and the render size is the window's in
// the monitor's own pixels (with Windows' display scaling the game's threads see a scaled screen in scaled units: a 4:3
// picture at 200% was rendered at half size and stretched). All of it is put back as it was once no plugin asks for a
// shape. It needs the game full screen, its window borderless and over its whole monitor (not_full_screen): windowed, or in a
// borderless window smaller than its monitor, a shape is refused, and one held
// is let go while the game is windowed (taken up again once it is not). Nothing changes while a video is exported
// (Extension/Rendering/replay_export.h): its frames' size must not change under it.
namespace dingosdk::picture_shape {
// Client thread: `owner`'s shape, width over height (0.25 to 4), or none (its own given back). One owner at a time: another's
// is refused while one holds, as is any while the game is windowed. Empty, or why not.
std::string set(std::string_view owner, std::optional<float> aspect) noexcept;
void clear(std::string_view owner) noexcept;
// Client thread (the game's update thread, which the game's settings need), every tick: the window and the render size
// kept as asked, or put back.
void tick() noexcept;
// Client thread, before the game's level state changes to `next`: as the game shuts down (24, 25), a shape held is let go
// and its render size put back before the game's own shutdown runs, so the game never closes with (or saves) the shaped
// picture's size in RenderDevice.FullscreenWidth and Height; and no shape is taken after.
void before_level_transition(unsigned next) noexcept;

// The graphics card's memory as Windows gives this process it now (its budget and what it uses), and how much the PC can
// still commit (RAM and page file): bytes. Nothing when the card's is not known (Engine/Game/UI/game_window.h). Read at most
// about once a second; asked again sooner, the last answer.
struct Memory {
    std::uint64_t budget{}, usage{}, commit_free{};
};
std::optional<Memory> memory() noexcept;

// Pure (tested; picture_shape_math.cpp). The size (even numbers) of a picture of `aspect` as big as fits in `monitor`.
struct Size {
    int width{}, height{};
    bool operator==(const Size&) const = default;
};
Size fitted(float aspect, Size monitor) noexcept;
// Pure (tested; picture_shape_math.cpp). A window's size, as the game's threads see the screen (`seen`, in scaled units), in the monitor's own pixels: each side
// by its own share, to even numbers, within the monitor. The same when the screen is not scaled.
Size in_pixels(Size window, Size seen, Size pixels) noexcept;
// Pure (tested). Why the game's window is not one a shape is put on (empty: it is): full screen, the game's window is
// borderless, with no title bar and no sizing border (`style`, its GWL_STYLE); windowed, it has them. (The game's
// RenderDevice.FullscreenModeEnable says nothing of it: it is on in the game's full screen, which is shaped like any.)
inline std::string not_borderless(std::uint32_t style) {
    constexpr std::uint32_t title_bar = 0x00c00000, sizing_border = 0x00040000; // WS_CAPTION, WS_THICKFRAME
    if ((style & title_bar) == title_bar || (style & sizing_border)) return "it needs the game full screen, and it is in a window";
    return {};
}
// A window's or a monitor's rectangle, as Windows gives it (left and top in, right and bottom out).
struct Rect {
    int left{}, top{}, right{}, bottom{};
};
// Pure (tested). The same, and the window (`window`, before any shape was put on it) over the whole of its monitor
// (`monitor`): the game's windowed-borderless mode (RenderDevice.WindowedBorderless) has no title bar or sizing border
// either, but its window can be smaller than the monitor, and a shape put on it would cover the rest of the desktop.
inline std::string not_full_screen(std::uint32_t style, Rect window, Rect monitor) {
    if (auto why = not_borderless(style); !why.empty()) return why;
    if (window.left > monitor.left || window.top > monitor.top || window.right < monitor.right || window.bottom < monitor.bottom)
        return "it needs the game full screen, and its window does not fill the monitor";
    return {};
}
} // namespace dingosdk::picture_shape
