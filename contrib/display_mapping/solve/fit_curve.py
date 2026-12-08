"""Fits the per-channel curve (make_display_table.py's P, world_shader.h's reskate_dm_*) to the near-neutral blocks of
the 2026-11-18 measurements, as it was first fitted. Python 3, standard library only.

    python fit_curve.py [--files GLOB ...]

The curve, in t = log2(screen / (1 - screen)) against x = log2(picture):

    t(x) = t0 + s1 x + (s2 - s1) w log2(1 + 2^((x - x0) / w))

a smooth broken line: slope s1 in the toe, s2 above the bend at x0, the bend w wide.

The fit: from each file, the blocks marked even whose picture channels are within 1.25 times of each other (near
neutral, so the mapping's lift of saturated colours does not bias it) and whose screen channels are all between 0.002
and 0.998; each channel of each such block is one pair. The pairs are binned a quarter octave wide in x, from
log2(0.02) to log2(40) in quarter-octave steps, each bin x - 1/8 to x + 1/8; a bin with at least 5 pairs gives one point,
the median t of its pairs, so every level weighs the same however many blocks it had. The curve is fitted to those
points by Nelder-Mead on the rms error in t, from (-0.5, 1.8, 1.0, 0.0, 1.0), 20,000 iterations, restarted 5 times
from where it stopped. The default files are measured/greys-2026-11-18/g-*.csv and t-*.csv, which are what P was
fitted to.

It prints the fit beside the recorded P, and the recorded P's error on the 2026-11-21 greys. It does not change
make_display_table.py.
"""
import argparse
import csv
import glob
import math
import os
import statistics

import make_display_table as table


def model_t(x, q):
    t0, s1, s2, x0, w = q
    w = max(abs(w), 0.05)
    z = (x - x0) / w
    soft = z + math.log2(1 + 2 ** -z) if z > 0 else math.log2(1 + 2 ** z)
    return t0 + s1 * x + (s2 - s1) * w * soft


def logit(d):
    return math.log2(d / (1.0 - d))


def near_neutral_pairs(path, neutral=1.25):
    pairs = []
    with open(path, newline='') as f:
        for r in csv.DictReader(f):
            if r['even'] != '1':
                continue
            p = [float(r[k]) for k in ('picture_r', 'picture_g', 'picture_b')]
            d = [float(r[k]) for k in ('screen_r', 'screen_g', 'screen_b')]
            if min(p) <= 0 or min(d) <= 0.002 or max(d) >= 0.998 or max(p) / min(p) > neutral:
                continue
            pairs += [(p[c], d[c]) for c in range(3)]
    return pairs


def binned(pairs):
    points = []
    x = math.log2(0.02)
    while x < math.log2(40):
        sel = [logit(d) for p, d in pairs if x - 0.125 <= math.log2(p) < x + 0.125]
        if len(sel) >= 5:
            points.append((x, statistics.median(sel)))
        x += 0.25
    return points


def nelder_mead(f, start, iterations, tol=1e-12):
    n = len(start)
    steps = [abs(v) * 0.2 + 0.05 for v in start]
    simplex = [list(start)] + [[start[j] + (steps[j] if j == i else 0.0) for j in range(n)] for i in range(n)]
    values = [f(p) for p in simplex]
    for _ in range(iterations):
        order = sorted(range(n + 1), key=lambda i: values[i])
        simplex = [simplex[i] for i in order]
        values = [values[i] for i in order]
        if abs(values[-1] - values[0]) < tol:
            break
        centroid = [sum(simplex[i][j] for i in range(n)) / n for j in range(n)]
        worst = simplex[-1]
        reflected = [centroid[j] + (centroid[j] - worst[j]) for j in range(n)]
        fr = f(reflected)
        if fr < values[0]:
            expanded = [centroid[j] + 2 * (centroid[j] - worst[j]) for j in range(n)]
            fe = f(expanded)
            simplex[-1], values[-1] = (expanded, fe) if fe < fr else (reflected, fr)
        elif fr < values[-2]:
            simplex[-1], values[-1] = reflected, fr
        else:
            contracted = [centroid[j] + 0.5 * (worst[j] - centroid[j]) for j in range(n)]
            fc = f(contracted)
            if fc < values[-1]:
                simplex[-1], values[-1] = contracted, fc
            else:
                best = simplex[0]
                simplex = [best] + [[best[j] + 0.5 * (p[j] - best[j]) for j in range(n)] for p in simplex[1:]]
                values = [values[0]] + [f(p) for p in simplex[1:]]
    i = min(range(n + 1), key=lambda k: values[k])
    return simplex[i], values[i]


def fit(points):
    def error(q):
        return math.sqrt(sum((model_t(x, q) - t) ** 2 for x, t in points) / len(points))

    q = [-0.5, 1.8, 1.0, 0.0, 1.0]
    for _ in range(5):
        q, e = nelder_mead(error, q, iterations=20000)
    return q, e


def probe_greys_error(folder):
    """The recorded P's rms error in sRGB on the 2026-11-21 greys (the grey sets and the grid's own greys)."""
    errors = []
    for path in sorted(glob.glob(os.path.join(folder, 'dmp-*.csv'))):
        with open(path, newline='') as f:
            for row in list(csv.reader(f))[1:]:
                v = [float(x) for x in row]
                if table.is_excluded(v) or not v[0] == v[1] == v[2]:
                    continue
                errors += [table.srgb(table.dm1(math.log2(v[c]))) - table.srgb(v[3 + c]) for c in range(3)]
    return len(errors), math.sqrt(sum(e * e for e in errors) / len(errors))


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    measured = os.path.join(here, '..', 'measured')
    greys = os.path.join(measured, 'greys-2026-11-18')
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--files', nargs='+', default=[os.path.join(greys, 'g-*.csv'), os.path.join(greys, 't-*.csv')])
    args = a.parse_args()
    paths = sorted(p for pattern in args.files for p in glob.glob(pattern))
    pairs = [pair for path in paths for pair in near_neutral_pairs(path)]
    points = binned(pairs)
    q, e = fit(points)
    names = ('t0', 's1', 's2', 'x0', 'w')
    recorded = [table.P[k] for k in names]
    print('%d files, %d near-neutral pairs, %d points' % (len(paths), len(pairs), len(points)))
    print('this fit:   %s  rms t error %.4f' % (' '.join('%s %.5f' % (k, v) for k, v in zip(names, q)), e))
    print('recorded P: %s' % ' '.join('%s %.5f' % (k, v) for k, v in zip(names, recorded)))
    print('largest difference: %.2g' % max(abs(a - b) for a, b in zip(q, recorded)))
    n, rms = probe_greys_error(measured)
    print('recorded P on the 2026-11-21 greys: %d pairs, rms error (sRGB) %.5f' % (n, rms))


if __name__ == '__main__':
    main()
