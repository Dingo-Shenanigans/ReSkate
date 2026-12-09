"""Makes Extension/UI/Overlay/display_mapping_table.h from the measured CSVs: the game's SDR display mapping as the
screen showed it (the forward table) and its inverse, solved by least squares. Python 3, standard library only.

    python make_display_table.py [--measured DIR] [--inverse FILE] [--out FILE]

--measured  the folder of dmp-<set>.csv files (default: ../measured beside this folder).
--inverse   a JSON file of the solved inverse: read when it exists, else solved (slow: see README.md) and written there.
            Default: inverse-33.json in the current folder.
--out       the header to write (default: display_mapping_table.h in the current folder).
--version   print the version line written into the header and stop.

The arithmetic is kept in the same order as the shader's (world_shader.h, reskate_shown_log) and as the scripts the
table in the repository was first made with, so the same CSVs give the same header, byte for byte.
"""
import argparse
import csv
import glob
import hashlib
import json
import math
import os
import sys
import time

VERSION = 1

# The per-channel curve: logit2(screen) = t(log2(picture)), a smooth broken line (slope s1 below x0, s2 above, the bend
# w wide). The same numbers are in world_shader.h (reskate_dm_*); fit_curve.py refits them from the greys.
P = dict(t0=9.50878, s1=2.87576, s2=0.98509, x0=-5.10907, w=1.14271)

# The forward table: 27 levels a channel, log2 of the picture value from -6 to 7 in half stops.
NF = 27
FORWARD_FROM = -6.0
# The inverse: N levels a channel, the per-channel curve's colours for log2 picture values LO..HI.
NI, LO, HI = 33, -9.0, 7.5
# The solver: Levenberg-Marquardt on the error in sRGB, log2 picture values kept in BOUND_LO..BOUND_HI.
BOUND_LO, BOUND_HI, ITERATIONS, JACOBIAN_STEP = -14.0, 7.0, 80, 2e-3


def t_pc(x):
    z = (x - P['x0']) / P['w']
    soft = max(z, 0) + math.log2(1 + 2 ** (-abs(z)))
    return P['t0'] + P['s1'] * x + (P['s2'] - P['s1']) * P['w'] * soft


def sig(t):
    return 1 / (1 + 2 ** (-t))


def dm1(x):
    """The per-channel curve: what the screen shows (linear) of log2 picture value x."""
    return sig(t_pc(x))


def srgb(x):
    x = max(x, 0.0)
    return 12.92 * x if x <= 0.0031308 else 1.055 * x ** (1 / 2.4) - 0.055


def s2lin(x):
    return x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4


def x_pc(d):
    """The per-channel curve's inverse, by bisection."""
    d = min(max(d, 1e-7), 0.99995)
    lo, hi = -40.0, 40.0
    for _ in range(80):
        m = (lo + hi) / 2
        if dm1(m) < d:
            lo = m
        else:
            hi = m
    return (lo + hi) / 2


def is_excluded(v):
    # A block whose pixels did not agree, and the grey 0.179688 that fills set 61 past the grid's last value.
    return v[6] < 0.5 or (v[0] == v[1] == v[2] and abs(v[0] - 0.179688) < 1e-5)


def load_grid(folder):
    """The 27^3 grid from sets 1..61: {(k_r, k_g, k_b): (picture, screen)}, screen linear (the pixel's sRGB decoded).
    The picture values are as the game's picture stored them (a few bits of mantissa), so each is rounded to its
    half stop for its place in the grid."""
    grid = {}
    for path in sorted(glob.glob(os.path.join(folder, 'dmp-*.csv'))):
        n = int(os.path.basename(path)[4:-4])
        if n >= 900:
            continue
        with open(path, newline='') as f:
            for row in list(csv.reader(f))[1:]:
                v = [float(x) for x in row]
                if is_excluded(v):
                    continue
                k = tuple(round(math.log2(x) * 2) + 12 for x in v[0:3])
                grid[k] = (tuple(v[0:3]), tuple(v[3:6]))
    # The darkest corner is never even (the block is too dark to agree); its value is the darkest grey read.
    grid[(0, 0, 0)] = ((0.015625,) * 3, (0.00172, 0.00172, 0.00171))
    missing = [(r, g, b) for b in range(NF) for g in range(NF) for r in range(NF) if (r, g, b) not in grid]
    if missing:
        sys.exit('the grid lacks %d values, the first %s: capture those sets again' % (len(missing), missing[0]))
    return grid


class Forward:
    """The forward model exactly as the shader samples it: trilinear in the sRGB-encoded table, decoded, and below the
    table (log2 under -6) a channel's own part going on down as the per-channel curve's does."""

    def __init__(self, grid):
        self.table = {k: tuple(srgb(c) for c in s) for k, (p, s) in grid.items()}
        self.d64 = dm1(-6.0)

    def grid_at(self, x):
        f = [min(max((x[i] + 6) * 2, 0.0), 26.0) for i in range(3)]
        b = [min(int(f[i]), 25) for i in range(3)]
        w = [f[i] - b[i] for i in range(3)]
        o = [0.0, 0.0, 0.0]
        for dx in (0, 1):
            for dy in (0, 1):
                for dz in (0, 1):
                    ww = (w[0] if dx else 1 - w[0]) * (w[1] if dy else 1 - w[1]) * (w[2] if dz else 1 - w[2])
                    if ww == 0:
                        continue
                    r = self.table[(b[0] + dx, b[1] + dy, b[2] + dz)]
                    for c in range(3):
                        o[c] += ww * r[c]
        return [s2lin(v) for v in o]

    def __call__(self, x):
        f = [min(max((x[i] + 6) * 2, 0.0), 26.0) for i in range(3)]
        b = [min(int(f[i]), 25) for i in range(3)]
        w = [f[i] - b[i] for i in range(3)]
        o = [0.0, 0.0, 0.0]
        for dx in (0, 1):
            wx = w[0] if dx else 1 - w[0]
            if wx == 0:
                continue
            for dy in (0, 1):
                wy = wx * (w[1] if dy else 1 - w[1])
                if wy == 0:
                    continue
                for dz in (0, 1):
                    ww = wy * (w[2] if dz else 1 - w[2])
                    if ww == 0:
                        continue
                    r = self.table[(b[0] + dx, b[1] + dy, b[2] + dz)]
                    o[0] += ww * r[0]
                    o[1] += ww * r[1]
                    o[2] += ww * r[2]
        out = [s2lin(v) for v in o]
        for c in range(3):
            if x[c] < -6.0:
                # Below the table: the channel's own part goes on down as the per-channel curve's does, at the slope of
                # the table's first half stop (what the other channels lift it by stays).
                xn = list(x)
                xn[c] = -5.5
                up = self.grid_at(xn)[c]
                k = (up - out[c]) / (dm1(-5.5) - self.d64)
                out[c] = max(out[c] - k * (self.d64 - dm1(x[c])), 0.0)
        return out


def solve(forward, g, x0, lo=BOUND_LO, hi=BOUND_HI, it=ITERATIONS):
    """The log2 picture value whose colour is nearest g (sRGB), from x0: Levenberg-Marquardt with a numeric Jacobian.
    Returns it and the distance left (sRGB, root of the sum of squares)."""
    x = [min(max(v, lo), hi) for v in x0]

    def err(x):
        s = forward(x)
        return [srgb(s[i]) - g[i] for i in range(3)]

    e = err(x)
    E = e[0] * e[0] + e[1] * e[1] + e[2] * e[2]
    lam = 1e-3
    for _ in range(it):
        if E < 1e-12:
            break
        J = [[0.0] * 3 for _ in range(3)]
        h = JACOBIAN_STEP
        for j in range(3):
            xp = list(x)
            xp[j] += h if xp[j] + h <= hi else -h
            ep = err(xp)
            sg = xp[j] - x[j]
            for i in range(3):
                J[i][j] = (ep[i] - e[i]) / sg
        A = [[sum(J[k][i] * J[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
        bb = [-sum(J[k][i] * e[k] for k in range(3)) for i in range(3)]
        improved = False
        for _t in range(8):
            M = [[A[i][j] + (lam * (A[i][i] + 1e-9) if i == j else 0) for j in range(3)] + [bb[i]] for i in range(3)]
            ok = True
            for i in range(3):
                piv = max(range(i, 3), key=lambda r: abs(M[r][i]))
                M[i], M[piv] = M[piv], M[i]
                if abs(M[i][i]) < 1e-30:
                    ok = False
                    break
                for r in range(3):
                    if r != i:
                        fct = M[r][i] / M[i][i]
                        M[r] = [M[r][c] - fct * M[i][c] for c in range(4)]
            if not ok:
                lam *= 10
                continue
            d = [M[i][3] / M[i][i] for i in range(3)]
            xn = [min(max(x[i] + d[i], lo), hi) for i in range(3)]
            en = err(xn)
            En = en[0] * en[0] + en[1] * en[1] + en[2] * en[2]
            if En < E:
                x, e, E = xn, en, En
                lam = max(lam / 4, 1e-9)
                improved = True
                break
            lam *= 6
        if not improved:
            break
    return x, math.sqrt(E)


def solve_multi(forward, g, d, starts=()):
    """solve from several starts, the best kept: the per-channel curve's answer (clamped to -6.5..6.5), the neighbours'
    answers given, the grey of the first's mean, and 0. Stops early once within 0.01 of a 255th."""
    best = None
    cands = [[min(max(x_pc(v), -6.5), 6.5) for v in d]] + list(starts)
    m = sum(cands[0]) / 3
    cands.append([m, m, m])
    cands.append([0.0, 0.0, 0.0])
    for s in cands:
        x, e = solve(forward, g, s)
        if best is None or e < best[1] - 1e-9:
            best = (x, e)
        if best[1] * 255 < 0.01:
            break
    return best


def solve_inverse(forward, progress=True):
    """The inverse table: for each (i, j, k) the colour the per-channel curve gives LO..HI's levels, solved, red index
    i. Each solve also starts from the answers already found for the neighbours below it, so the order matters."""
    X = {}
    ax = [LO + (HI - LO) * i / (NI - 1) for i in range(NI)]
    dv = [dm1(x) for x in ax]
    start = time.time()
    for i in range(NI):
        for j in range(NI):
            for k in range(NI):
                d = [dv[i], dv[j], dv[k]]
                g = [srgb(v) for v in d]
                st = [X[n] for n in ((i - 1, j, k), (i, j - 1, k), (i, j, k - 1)) if n in X]
                x, _ = solve_multi(forward, g, d, st)
                X[(i, j, k)] = x
        if progress:
            print('inverse: %d of %d done, %.0f s' % (i + 1, NI, time.time() - start), flush=True)
    return X


def script_hash():
    # Of this file with its line ends made \n, so a checkout with \r\n gives the same.
    with open(os.path.abspath(__file__), 'rb') as f:
        return hashlib.sha256(f.read().replace(b'\r\n', b'\n')).hexdigest()


def version_line():
    return ('// Made by contrib/display_mapping/solve/make_display_table.py version %d\n// (sha256 of the script: %s).'
            % (VERSION, script_hash()))


def u16(v):
    return max(0, min(65535, int(round(v * 65535))))


def body(a):
    return '\n'.join('    ' + ','.join(str(v) for v in a[i:i + 24]) + ',' for i in range(0, len(a), 24))


def header(forward, X):
    fwd = []
    for b in range(NF):
        for g in range(NF):
            for r in range(NF):
                s = forward.table[(r, g, b)]
                fwd += [u16(s[0]), u16(s[1]), u16(s[2]), 0]
    inv = []
    for b in range(NI):
        for g in range(NI):
            for r in range(NI):
                x = X[(r, g, b)]
                inv += [u16((min(max(v, BOUND_LO), BOUND_HI) + 16.0) / 32.0) for v in x] + [0]
    return f"""#pragma once
// The game's SDR display mapping (its last pass: the world's picture to the screen, Render.DisplayMappingVersion 5,
// SdrPeakLuma 200, as the game comes), measured on the game on 2026-11-21 and made into two tables for world shaders
// (world_shader.h: t11, t12, reskate_shown and reskate_unshown). Every mix of 27 levels a channel, 1/64 to 128 in half
// stops, was drawn into the picture before that pass and read back off an SDR screen at render scale 100%. The mapping
// is not one curve a channel: a bright, saturated colour's other channels are lifted toward white, and in the middle
// they are pushed down. The inverse was solved from the forward table, read as the shaders read it, by least squares in
// sRGB: a colour past what the mapping can show is the nearest one it can. Not edited by hand.
{version_line()}
// The measurements and how to make this again: contrib/display_mapping/README.md.
#include <cstdint>

namespace dingosdk::display_mapping {{
// The game's SDR display mapping, as the screen showed it: for each picture value (r, g, b), log2 of each from -6 to 7
// in half stops (red fastest), the screen's colour sRGB-encoded (RGBA, 16-bit unsigned normalised; alpha unused).
inline constexpr int forward_size = {NF};
inline constexpr float forward_from = -6.0f, forward_step = 0.5f;
inline constexpr std::uint16_t forward[forward_size * forward_size * forward_size * 4] = {{
{body(fwd)}
}};
// Its inverse: for the picture values the per-channel curve gives a colour (each channel's log2 from {LO:g} to {HI:g},
// {NI} steps), the log2 picture value that shows that colour, or the nearest the mapping can show (sRGB), stored
// as (x + 16) / 32.
inline constexpr int inverse_size = {NI};
inline constexpr float inverse_from = {LO:.1f}f, inverse_to = {HI:.1f}f, inverse_offset = 16.0f, inverse_range = 32.0f;
inline constexpr std::uint16_t inverse[inverse_size * inverse_size * inverse_size * 4] = {{
{body(inv)}
}};
}} // namespace dingosdk::display_mapping
"""


def save_inverse(path, X):
    # repr of a float reads back as the same float, so the file keeps the solve exactly.
    rows = [[i, j, k] + [repr(v) for v in X[(i, j, k)]] for (i, j, k) in sorted(X)]
    with open(path, 'w', newline='\n') as f:
        json.dump({'size': NI, 'from': LO, 'to': HI, 'version': VERSION, 'x': rows}, f, separators=(',', ':'))


def load_inverse(path):
    with open(path) as f:
        data = json.load(f)
    if data['size'] != NI or data['from'] != LO or data['to'] != HI:
        sys.exit('%s is an inverse of another size or range' % path)
    return {(r[0], r[1], r[2]): [float(v) for v in r[3:6]] for r in data['x']}


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--measured', default=os.path.join(here, '..', 'measured'))
    a.add_argument('--inverse', default='inverse-33.json')
    a.add_argument('--out', default='display_mapping_table.h')
    a.add_argument('--version', action='store_true')
    args = a.parse_args()
    if args.version:
        print(version_line())
        return
    forward = Forward(load_grid(args.measured))
    if os.path.exists(args.inverse):
        X = load_inverse(args.inverse)
        print('inverse read from', args.inverse)
    else:
        start = time.time()
        X = solve_inverse(forward)
        save_inverse(args.inverse, X)
        print('inverse solved in %.0f s, kept in %s' % (time.time() - start, args.inverse))
    with open(args.out, 'w', newline='\n') as f:
        f.write(header(forward, X))
    print('wrote', args.out)


if __name__ == '__main__':
    main()
