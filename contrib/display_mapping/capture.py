"""Reads the display mapping's grid back off the screen: one set, drawn by capture_plugin (`dmgrid <set>` in the
ReSkate console), into dmp-<set>.csv. Windows, Python 3, standard library only (ctypes and GDI).

    python capture.py <set> [--out DIR] [--window TITLE] [--tolerance N]

It grabs the game's window (its client area; the whole primary screen without --window) and, for each of the set's
324 blocks laid out as capture_plugin/shaders/grid.hlsl lays them out, averages the block's pixels (each decoded from
sRGB to linear light first) and checks that they agree: `even` is 1 when every pixel of the block is within
--tolerance (default 2) of the block's middle pixel in each 8-bit channel. The picture columns are the values the
shader drew, the screen columns the averages, linear (0..1).

The game must run borderless or windowed (a grab of a full-screen exclusive window can be black), at render scale 100%,
SDR, with the HUD hidden (the plugin hides it), the ReSkate overlay and console closed, and nothing over the window.
Leave a second after `dmgrid` before capturing so the picture has settled.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import csv
import math
import os
import sys

BLOCKS_ACROSS = 108
BANDS = (0.0, 0.395, 0.545, 1.0)
GRID = 27 ** 3
FILLER = 0.179688  # what set 61's blocks past the grid hold


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG), ('biPlanes', wt.WORD),
                ('biBitCount', wt.WORD), ('biCompression', wt.DWORD), ('biSizeImage', wt.DWORD),
                ('biXPelsPerMeter', wt.LONG), ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                ('biClrImportant', wt.DWORD)]


def grab(window_title):
    """The pixels of the window's client area (or the primary screen) as (width, height, BGRA bytes, top row first)."""
    user32, gdi32 = ctypes.windll.user32, ctypes.windll.gdi32
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(2)  # pixels, not scaled points
    except OSError:
        user32.SetProcessDPIAware()
    if window_title:
        hwnd = user32.FindWindowW(None, window_title)
        if not hwnd:
            sys.exit('no window titled %r' % window_title)
        rect = wt.RECT()
        user32.GetClientRect(hwnd, ctypes.byref(rect))
        corner = wt.POINT(0, 0)
        user32.ClientToScreen(hwnd, ctypes.byref(corner))
        left, top, width, height = corner.x, corner.y, rect.right, rect.bottom
    else:
        left, top, width, height = 0, 0, user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
    screen = user32.GetDC(None)
    memory = gdi32.CreateCompatibleDC(screen)
    bitmap = gdi32.CreateCompatibleBitmap(screen, width, height)
    gdi32.SelectObject(memory, bitmap)
    SRCCOPY = 0x00CC0020
    gdi32.BitBlt(memory, 0, 0, width, height, screen, left, top, SRCCOPY)
    info = BITMAPINFOHEADER()
    info.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    info.biWidth, info.biHeight, info.biPlanes, info.biBitCount = width, -height, 1, 32  # negative: top row first
    pixels = ctypes.create_string_buffer(width * height * 4)
    gdi32.GetDIBits(memory, bitmap, 0, height, pixels, ctypes.byref(info), 0)
    gdi32.DeleteObject(bitmap)
    gdi32.DeleteDC(memory)
    user32.ReleaseDC(None, screen)
    return width, height, pixels.raw


def to_linear(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def picture_values(set_number, band, bx):
    """What grid.hlsl draws in that block."""
    if set_number >= 900:
        return (2.0 ** ((set_number - 950) / 4.0),) * 3
    g = (set_number - 1) * 3 * BLOCKS_ACROSS + band * BLOCKS_ACROSS + bx
    if g >= GRID:
        return (FILLER,) * 3
    return tuple(2.0 ** ((k - 12) / 2.0) for k in (g % 27, (g // 27) % 27, g // 729))


def main():
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('set', type=int, help='1 to 61, or a grey set 902 to 998')
    a.add_argument('--out', default='.')
    a.add_argument('--window', default=None, help="the game window's title (default: the whole primary screen)")
    a.add_argument('--tolerance', type=int, default=2)
    args = a.parse_args()
    if not (1 <= args.set <= 61 or 900 <= args.set <= 999):
        sys.exit('a set is 1 to 61, or 900 to 999')
    width, height, px = grab(args.window)
    margin = width / 20.0
    block = (width - 2.0 * margin) / BLOCKS_ACROSS
    lut = [to_linear(v) for v in range(256)]
    rows = []
    for band in range(3):
        # A few pixels in from every edge of the block, where a neighbour's colour can bleed in (anti-aliasing, bloom).
        y0 = int(math.ceil(BANDS[band] * height)) + 4
        y1 = int(math.floor(BANDS[band + 1] * height)) - 4
        for bx in range(BLOCKS_ACROSS):
            x0 = int(math.ceil(margin + bx * block)) + 3
            x1 = int(math.floor(margin + (bx + 1) * block)) - 3
            mid = ((y0 + y1) // 2 * width + (x0 + x1) // 2) * 4
            middle = px[mid + 2], px[mid + 1], px[mid]  # BGRA
            sums = [0.0, 0.0, 0.0]
            count, even = 0, 1
            for y in range(y0, y1):
                at = (y * width + x0) * 4
                for _ in range(x0, x1):
                    rgb = px[at + 2], px[at + 1], px[at]
                    for c in range(3):
                        sums[c] += lut[rgb[c]]
                        if abs(rgb[c] - middle[c]) > args.tolerance:
                            even = 0
                    count += 1
                    at += 4
            rows.append(picture_values(args.set, band, bx) + tuple(s / count for s in sums) + (even,))
    path = os.path.join(args.out, 'dmp-%d.csv' % args.set)
    with open(path, 'w', newline='\n') as f:
        w = csv.writer(f, lineterminator='\n')
        w.writerow(['picture_r', 'picture_g', 'picture_b', 'screen_r', 'screen_g', 'screen_b', 'even'])
        for r in rows:
            w.writerow(['%g' % v for v in r[:6]] + [r[6]])
    print('%s: %d blocks, %d even, from %dx%d' % (path, len(rows), sum(r[6] for r in rows), width, height))


if __name__ == '__main__':
    main()
