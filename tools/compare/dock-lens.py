# Профиль линзы плашки Dock по снимкам Mac на тестовых обоях (reference/user/mac/test/mac-dock-*.png):
# сдвиг по вертикали поперёк плашки, по столбцам между иконками (сдвиг на прямом участке от x не зависит).
#   python -I dock-lens.py [наш.png x0 y0 верх низ]   — без аргументов: оба Dock с Mac
import importlib.util
import os
import sys
import numpy as np

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "../.."))
spec = importlib.util.spec_from_file_location("gp", os.path.join(here, "glass-phase.py"))
gp = importlib.util.module_from_spec(spec); spec.loader.exec_module(gp)
P = 24 * np.sqrt(2)
# снимок, x0, y0 куска на экране, верх и низ плашки (экранные px), края прямого участка по x
DOCKS = [("mac-dock-0.png", 259, 985, 993, 1074, 330, 1590), ("mac-dock-1.png", 67, 964, 974, 1074, 140, 1720)]


def robust_decode(px, sigma):
    ph, M, err = gp.decode(px, sigma)
    for _ in range(2):
        ok = err < np.percentile(err, 60)
        ph2, M2, err2 = gp.decode(px[ok], sigma)
        # те же M для всех точек: ближайшая фаза под найденным материалом
        steps, loop = gp.stripe_loop(sigma)
        A = np.hstack([loop, np.ones((len(loop), 1))])
        pred = A @ M2
        d = ((px[:, None, :] - pred[None, :, :]) ** 2).sum(-1)
        idx = d.argmin(1)
        ph, err = steps[idx], np.sqrt(d[np.arange(len(px)), idx] / 3.0)
    return ph, err


def profile(path, x0, y0, top, bottom, xa, xb, sigma=3.0):
    s = gp.load(path)
    rows = list(range(top, bottom))
    out = []
    for y in rows:
        line = s[y - y0, xa - x0:xb - x0]
        ph, err = robust_decode(line, sigma)
        xs = np.arange(xa, xb) + 0.5
        dy = (ph * 8 * np.sqrt(2) - xs - (y + 0.5)) % P
        ok = err < 8
        if ok.sum() < 20:
            out.append(None)
            continue
        c = np.exp(1j * dy[ok] / P * 2 * np.pi).mean()
        d = (np.angle(c) / (2 * np.pi) * P) % P
        out.append((d if d < P / 2 else d - P, 1 - abs(c), int(ok.sum())))
    return rows, out


def unwrap(vals, centre):
    res = [None] * len(vals)
    res[centre] = vals[centre]
    for rng in (range(centre + 1, len(vals)), range(centre - 1, -1, -1)):
        prev = vals[centre]
        for i in rng:
            if vals[i] is None:
                continue
            d = vals[i]
            while d - prev > P / 2: d -= P
            while d - prev < -P / 2: d += P
            res[i] = d; prev = d
    return res


if __name__ == "__main__":
    for name, x0, y0, top, bottom, xa, xb in DOCKS:
        rows, out = profile(os.path.join(root, "reference/user/mac/test", name), x0, y0, top, bottom, xa, xb)
        vals = [None if o is None else o[0] for o in out]
        c = len(rows) // 2
        u = unwrap(vals, c)
        base = np.median([v for v in u[c - 5:c + 5] if v is not None])
        print("==", name, "высота", bottom - top)
        for y, v, o in zip(rows, u, out):
            if v is None:
                print(y, "-")
            else:
                print(y, "t_top %3d t_bot %3d" % (y - top, bottom - 1 - y), "сдвиг %6.1f" % (v - base), "разброс %.2f n %d" % (o[1], o[2]))
