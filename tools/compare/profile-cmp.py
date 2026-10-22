# Профиль сдвига линзы поперёк прямого участка: Mac (снимок на тестовых обоях) против нашего рендера.
#   python -I profile-cmp.py <наш.png> [x y w h x_from x_to]  (экранные px; по умолчанию — плитка «Аккумулятор»)
import importlib.util, sys, os
import numpy as np
here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("gp", os.path.join(here, "glass-phase.py"))
gp = importlib.util.module_from_spec(spec); spec.loader.exec_module(gp)
P = 24 * np.sqrt(2)


def profile(path, x0, tile, xs, sigma):
    s = gp.load(path)
    X, Y, W, H = tile
    sub = s[Y:Y + H, X - x0:X - x0 + W].reshape(-1, 3)
    ph, M, err = gp.decode(sub, sigma)
    ph = ph.reshape(H, W); err = err.reshape(H, W)
    out = []
    for v in range(H):
        vals = [(ph[v, xx - X] * 8 * np.sqrt(2) - (xx + 0.5) - (Y + v + 0.5)) % P for xx in xs if err[v, xx - X] <= 10]
        if len(vals) < 3:
            out.append(None); continue
        c = np.exp(1j * np.array(vals) / P * 2 * np.pi).mean()
        d = (np.angle(c) / (2 * np.pi) * P) % P
        out.append(d if d < P / 2 else d - P)
    return out


def unwrap(p, centre):
    res = [None] * len(p)
    res[centre] = p[centre]
    for rng in (range(centre + 1, len(p)), range(centre - 1, -1, -1)):
        prev = p[centre]
        for v in rng:
            if p[v] is None:
                continue
            d = p[v]
            while d - prev > P / 2: d -= P
            while d - prev < -P / 2: d += P
            res[v] = d; prev = d
    return res


if __name__ == "__main__":
    ours = sys.argv[1]
    a = [int(v) for v in sys.argv[2:8]] if len(sys.argv) > 7 else [1599, 498, 140, 64, 1632, 1707]
    tile, xs = tuple(a[:4]), list(range(a[4], a[5]))
    c = a[3] // 2 - 2
    m = unwrap(profile(os.path.join(here, "../../reference/user/mac/test/mac-cc.png"), 1579, tile, xs, 2.7), c)
    o = unwrap(profile(ours, 1579, tile, xs, 3.5), c)
    base_m = np.nanmedian([v for v in m[c - 6:c + 6] if v is not None])
    base_o = np.nanmedian([v for v in o[c - 6:c + 6] if v is not None])
    err = []
    for v in range(len(m)):
        mm = None if m[v] is None else m[v] - base_m
        oo = None if o[v] is None else o[v] - base_o
        if mm is not None and oo is not None and 0 < v < len(m) - 1:
            err.append(oo - mm)
        print(v, "mac %6s" % ("-" if mm is None else "%.1f" % mm), "ours %6s" % ("-" if oo is None else "%.1f" % oo))
    print("rms ours-mac (без крайних строк): %.2f" % np.sqrt(np.mean(np.square(err))))
