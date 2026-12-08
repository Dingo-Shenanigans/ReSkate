"""Fits the per-channel curve (make_display_table.py's P) to the greys: the grey sets (dmp-9xx.csv) and the grid's
own greys (r = g = b in sets 1..61). Python 3, standard library only.

    python fit_curve.py [--measured DIR]

The curve, in t = log2(screen / (1 - screen)) against x = log2(picture):

    t(x) = t0 + s1 x + (s2 - s1) w log2(1 + 2^((x - x0) / w))

a smooth broken line: slope s1 in the toe, s2 above the bend at x0, the bend w wide. It is fitted by Nelder-Mead to the
least squares error in sRGB (0..1), starting from the recorded P, and prints the fit beside the recorded P and the error
of each. It does not change make_display_table.py: the recorded P is what world_shader.h and the tables use.
"""
import argparse
import csv
import glob
import math
import os

import make_display_table as table


def t_of(x, q):
    t0, s1, s2, x0, w = q
    w = max(abs(w), 0.05)
    z = (x - x0) / w
    soft = max(z, 0) + math.log2(1 + 2 ** (-abs(z)))
    return t0 + s1 * x + (s2 - s1) * w * soft


def greys(folder):
    pairs = []
    for path in sorted(glob.glob(os.path.join(folder, 'dmp-*.csv'))):
        with open(path, newline='') as f:
            for row in list(csv.reader(f))[1:]:
                v = [float(x) for x in row]
                if table.is_excluded(v) or not v[0] == v[1] == v[2]:
                    continue
                pairs += [(math.log2(v[c]), table.srgb(v[3 + c])) for c in range(3)]
    return pairs


def nelder_mead(f, start, iterations=20000, tol=1e-14):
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
    return simplex[0], values[0]


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--measured', default=os.path.join(here, '..', 'measured'))
    args = a.parse_args()
    pairs = greys(args.measured)

    def error(q):
        return sum((table.srgb(table.sig(t_of(x, q))) - s) ** 2 for x, s in pairs) / len(pairs)

    names = ('t0', 's1', 's2', 'x0', 'w')
    recorded = [table.P[k] for k in names]
    q = recorded
    for _ in range(3):  # restarted, as Nelder-Mead can stall
        q, e = nelder_mead(error, q)
    print('%d grey pairs' % len(pairs))
    print('recorded P: %s  rms error (sRGB) %.5f' % (' '.join('%s %.5f' % (k, v) for k, v in zip(names, recorded)),
                                                      math.sqrt(error(recorded))))
    print('this fit:   %s  rms error (sRGB) %.5f' % (' '.join('%s %.5f' % (k, v) for k, v in zip(names, q)), math.sqrt(e)))


if __name__ == '__main__':
    main()
