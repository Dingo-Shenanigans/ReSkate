# The display mapping's tables

`Extension/UI/Overlay/display_mapping_table.h` holds two tables that world shaders read (`world_shader.h`: t11 and t12,
`reskate_shown` and `reskate_unshown`): the game's SDR display mapping as measured, and its inverse. This folder has
what they were made from and the tools to make them again:

| Path | What it is |
|---|---|
| `measured/` | the measurements, taken on 2026-11-21: `dmp-1.csv` to `dmp-61.csv` (the grid), `dmp-902.csv` to `dmp-998.csv` (greys) |
| `measured/greys-2026-11-18/` | the earlier measurements the per-channel curve was fitted to |
| `capture_plugin/` | a ReSkate plugin mod that draws the grid into the game's world picture, one set at a time |
| `capture.py` | reads a set back off the screen into `dmp-<set>.csv` |
| `solve/make_display_table.py` | the solver: reads the CSVs, writes the header |
| `solve/fit_curve.py` | fits the per-channel curve again from `measured/greys-2026-11-18/` |

None of it is part of the build. All of it is Python 3 with its standard library only, and the plugin; `capture.py`
runs on Windows only (it reads the screen through GDI with ctypes).

## What was measured

The game's last pass takes its world picture (linear light, floating point, not yet tone mapped) to the screen: the
display mapping, `Render.DisplayMappingVersion` 5 with `SdrPeakLuma` 200, as the game comes. It is not one curve a
channel: a bright, saturated colour's other channels are lifted toward white, and in the middle they are pushed down. So
it was measured on a grid of colours, not on greys alone.

### The grid

27 levels a channel, the picture value 2^((k - 12) / 2) for k = 0 to 26: 1/64 to 128 (log2 -6 to 7) in half stops.
Every mix of the three channels is 27³ = 19,683 colours. They were drawn in 61 sets of 324 blocks.

A set's blocks lie in three bands across the screen. A margin of 1/20 of the width is left on each side and 108 blocks
go across between the margins (16 pixels each on a screen 1920 wide). Band 0 is everything above 39.5% of the height,
band 1 runs from there to 54.5%, band 2 is everything below. The block in band `b`, `bx` from the left, holds grid
value

    g = (set - 1) * 324 + b * 108 + bx
    k_r = g mod 27,  k_g = (g / 27) mod 27,  k_b = g / 729   (whole-number division)

Set 61 ends at g = 19,682; its last 81 blocks hold a grey 0.179688 that is not part of the grid and is left out.

The greys, sets 902 to 998 in steps of 8, fill every block with one grey, 2^((set - 950) / 4): 1/4096 to 4096 in steps
of two stops. The three darkest (902, 910, 918) are too dark for the blocks to agree and none of their rows is used.

The colours were drawn into the world's picture, under the game's UI and before its post-processing and display
mapping, so the screen shows each as the game's own display mapping does. The measurements in `measured/` were taken
with a development build that drew the grid the same way; `capture_plugin/` is a reconstruction of it through
`reskate.world.shader` that draws the same blocks (its shader, `shaders/grid.hlsl`, says how), written so anyone can
draw the grid again.

### Reading it back

The screen was read back block by block at render scale 100%, on an SDR screen, with no world brightness adjustment
and the game's UI hidden. For each block its pixels were decoded from sRGB to linear light and averaged, and the block
was marked `even` when its pixels agreed.

Each CSV has the columns `picture_r, picture_g, picture_b, screen_r, screen_g, screen_b, even`, one row a block:

- `picture_*`: the value drawn in the world's picture. In `measured/` it is the value as the picture stored it, which
  keeps only a few bits of mantissa (2^-5.5 is 0.0219727, not 0.0220971); `capture.py` writes the value the shader drew.
  The solver uses only each value's half stop, so both read the same.
- `screen_*`: what the screen showed, linear light 0 to 1 (the pixels' sRGB decoded, then averaged).
- `even`: 1 when the block's pixels agreed, 0 when not. Rows with 0 are left out.

`capture.py` decides `even` by checking every pixel of the block against its middle pixel, within 2 of 255 in each
channel (`--tolerance`), a few pixels in from the block's edges. The development build's exact rule was not kept, so a
new capture may mark a few more or fewer blocks uneven than `measured/` does: compare the count of even blocks a set.
(In `measured/`, only the darkest corner of the grid and the three darkest greys are uneven.)

To capture a set:

1. Copy `capture_plugin/` into a mod folder (it is a plugin mod: `reskate-plugin.json` asks for `world.shader`,
   `console` and `hud`) and approve it in the launcher.
2. Start the game borderless or windowed at render scale 100%, on an SDR screen, display mapping as the game comes.
   Stand somewhere still; the plugin hides the HUD while a set is up.
3. In the ReSkate console: `dmgrid 1`. The log and the console say `display grid: set 1 is up`. Close the console and
   the overlay.
4. `python capture.py 1 --out measured --window "<the game window's title>"`.
5. `dmgrid next`, capture the next set, and so on through set 61 and the greys 902 to 998. `dmgrid off` ends it.

## The per-channel curve

The shaders and the solver also use one curve a channel: where the tables leave off (past 128, under 1/64), before the
tables are on the GPU, and to choose the colours the inverse table is laid out over. In t = log2(s / (1 - s)) of the
screen's value s against x = log2 of the picture's value, it is a smooth broken line:

    t(x) = t0 + s1 x + (s2 - s1) w log2(1 + 2^((x - x0) / w))

with slope s1 in the toe, s2 above the bend at x0, the bend w wide. The recorded parameters, the same in
`make_display_table.py` (`P`) and in `world_shader.h` (`reskate_dm_*`):

| t0 | s1 | s2 | x0 | w |
|---|---|---|---|---|
| 9.50878 | 2.87576 | 0.98509 | -5.10907 | 1.14271 |

They come from an earlier session, on 2026-11-18, before the grid was measured: `measured/greys-2026-11-18/`. Each
file there is one read-back of blocks of the game's own picture of the world, taken while the exposure (`t-*.csv`)
or the white point (`g-*.csv`) was swept, with the same columns as the grid's files (`picture_*` read from the world's
picture before the display mapping, `screen_*` off the screen, linear). The `c-*.csv` files are colour scenes from the
same session; the curve was not fitted to them.

The fit, which `solve/fit_curve.py` does:

- From each of `g-*.csv` and `t-*.csv`, the blocks marked even whose picture channels are within 1.25 times of each
  other (near neutral, so the mapping's lift of saturated colours does not bias it) and whose screen channels are all
  between 0.002 and 0.998. Each channel of such a block is one pair (x, t).
- The pairs binned in x a quarter octave wide (x - 1/8 to x + 1/8), every quarter octave from log2(0.02) to log2(40).
  A bin with at least 5 pairs gives one point, its median t, so every level weighs the same however many blocks it had.
- Nelder-Mead on the rms error in t over those points, from (t0, s1, s2, x0, w) = (-0.5, 1.8, 1.0, 0.0, 1.0), 20,000
  iterations, restarted 5 times from where it stopped.

To fit it again, from `solve/`:

    python fit_curve.py

    9 files, 1722 near-neutral pairs, 31 points
    this fit:   t0 9.50878 s1 2.87576 s2 0.98509 x0 -5.10907 w 1.14271  rms t error 0.0444
    recorded P: t0 9.50878 s1 2.87576 s2 0.98509 x0 -5.10907 w 1.14271
    largest difference: 5e-06
    recorded P on the 2026-11-21 greys: 9771 pairs, rms error (sRGB) 0.00420

It gives the recorded parameters to the five decimals they are recorded with. `--files` fits other files instead.

The curve is a stand-in where the tables are not used, and its five parameters trade off against each other in the
toe, so quite different numbers draw nearly the same curve. Changing them means changing `world_shader.h` and
`make_display_table.py` together and solving the inverse again, since the inverse is laid out over the curve.

## The tables

### Forward

The forward table is the measurements themselves: for each of the 27³ grid values (red fastest, then green, then blue)
the screen's colour, sRGB-encoded, as 16-bit unsigned normalised RGBA (alpha unused). The darkest corner, (1/64, 1/64,
1/64), is never even; it is given the darkest grey read (0.00172, 0.00172, 0.00171, linear).

The shader reads it trilinearly in log2 of the picture's value and decodes the sRGB, and below 1/64 a channel's own part
goes on down as the per-channel curve's does, at the slope of the table's first half stop (what the other channels lift
it by stays). `make_display_table.py`'s `Forward` does exactly the same, and the solver solves against it.

### Inverse

For a colour on screen, the picture value that shows it. It is laid out over the colours the per-channel curve gives:
33 levels a channel of x from -9 to 7.5 (33³ = 35,937 entries, red fastest), the target the curve's colour (t(x) for each
channel, in sRGB). For each entry, the log2 picture value whose forward colour is nearest the target in sRGB, found by
least squares:

- Levenberg-Marquardt on the three channels' error in sRGB, the Jacobian numeric (forward differences, step 2e-3 in
  log2; backwards at the upper bound), the damping starting at 1e-3, divided by 4 after a step that helps and
  multiplied by 6 after one that does not (10 when the system is singular), at most 8 tries a step.
- Log2 picture values kept within -14 to 7.
- At most 80 iterations; it stops when the squared error is under 1e-12 or no step helps.
- Several starts, the best kept: the per-channel curve's own answer (clamped to -6.5 to 6.5), the answers already
  found for the three neighbours one step lower in each channel, the grey at the mean of the first start, and 0. It
  stops trying starts once the error is under 0.01 of a 255th.

A colour past what the mapping can show gets the nearest one it can. The result is stored as (x + 16) / 32 in 16 bits.
The shader then takes two Gauss-Newton steps of its own from the table's answer.

Solving it took 16 minutes (959 s) in CPython 3.14 on one core of a desktop PC, with a C++ build sharing the machine.
It is plain Python, one entry after another, because each entry starts from its neighbours' answers. Solved again with
the files here, every one of the 35,937 answers came out bit for bit the same as the first time.

## Making the header again

From this folder:

    cd solve
    python make_display_table.py --out ../../../Extension/UI/Overlay/display_mapping_table.h

It reads `../measured/`, solves the inverse (the slow part) and keeps it in `inverse-33.json` in the current folder, so a
second run reads that instead of solving again (delete it after changing the measurements). With the files here it
writes the header in the repository byte for byte (line ends aside: it writes `\n`).

The header's comment names the script's version and the sha256 of the script (its line ends made `\n` first,
so a checkout with `\r\n` gives the same hash): `python make_display_table.py --version` prints the line it writes.
Change `VERSION` when a change to the script changes what it writes.
