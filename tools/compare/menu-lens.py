# Линза меню Tahoe по снимкам Mac на тестовых обоях (reference/user/mac/test/mac-menu-*.png).
# Положение куска на экране по полосам «/» определяется лишь суммой x0 + y0 (сдвиг вдоль полос не виден) — её и ищем
# по голым обоям рядом с меню; дальше — сдвиг поперёк краёв меню (glass-phase.py).
#   python -I menu-lens.py                  — профили у верхнего, нижнего, левого и правого края каждого меню
#   python -I menu-lens.py <наш.png> c L T R B — то же для нашего рендера (c = x0 + y0 куска, края меню в куске)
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
COLS = np.array([gp.DARK, gp.LIGHT, gp.RED], np.float32)


def pattern(h, w, c):
    # резкие полосы с подвыборкой 4×4, кусок с суммой x0 + y0 = c (y0 = 0)
    ys = (np.arange(h * 4) + 0.5) / 4
    xs = (np.arange(w * 4) + 0.5) / 4 + c
    X, Y = np.meshgrid(xs, ys)
    k = np.floor((X + Y) / np.sqrt(2) / 8.0).astype(int) % 3
    img = COLS[k]
    return img.reshape(h, 4, w, 4, 3).mean(axis=(1, 3))


def find_c(s, rect):
    x, y, w, h = rect
    sub = s[y:y + h, x:x + w].reshape(-1, 3)
    best = None
    for c in np.arange(0, 34, 0.25):
        pat = pattern(y + h, x + w, c)[y:y + h, x:x + w].reshape(-1, 3)
        A = np.hstack([pat, np.ones((len(pat), 1))])
        coef, *_ = np.linalg.lstsq(A, sub, rcond=None)
        e = np.sqrt(np.mean((A @ coef - sub) ** 2))
        if best is None or e < best[0]:
            best = (e, c)
    return best


def band_profile(s, c, axis, line_range, depth_range, sigma=4.0, edge=0, sign=1):
    # axis 0: строки (сдвиг по y), берём столбцы line_range; axis 1: столбцы (сдвиг по x), строки line_range
    out = []
    for t in depth_range:
        if axis == 0:
            y = edge + sign * t
            px = s[y, line_range[0]:line_range[1]]
            xs = np.arange(line_range[0], line_range[1]) + 0.5
            ys = np.full_like(xs, y + 0.5)
        else:
            x = edge + sign * t
            px = s[line_range[0]:line_range[1], x]
            ys = np.arange(line_range[0], line_range[1]) + 0.5
            xs = np.full_like(ys, x + 0.5)
        ph, M, err = gp.decode(px.astype(np.float32), sigma)
        u = ph * 8.0
        u0 = (xs + c + ys) / np.sqrt(2)
        d = ((u - u0) * np.sqrt(2)) % P          # сдвиг по оси (по x или по y — для полос «/» одно и то же)
        ok = err < 10
        if ok.sum() < 8:
            out.append((t, None, 0)); continue
        z = np.exp(1j * d[ok] / P * 2 * np.pi).mean()
        v = (np.angle(z) / (2 * np.pi) * P) % P
        out.append((t, v if v < P / 2 else v - P, 1 - abs(z)))
    return out


if __name__ == "__main__":
    MENUS = {
        # снимок: голый кусок обоев (x, y, w, h), края меню L, T, R, B (в куске), строки/столбцы без текста
        "mac-menu-0.png": dict(bare=(240, 238, 20, 18), menu=(5, 5, 236, 233)),
        "mac-menu-1.png": dict(bare=(0, 60, 22, 240), menu=(285, 16, 583, 276)),
        "mac-menu-2.png": dict(bare=(385, 40, 16, 240), menu=(3, 3, 988, 284)),
    }
    for name, cfg in MENUS.items():
        s = gp.load(os.path.join(root, "reference/user/mac/test", name))
        e, c = find_c(s, cfg["bare"])
        print("==", name, "x0+y0 = %.2f (ошибка %.1f)" % (c, e))
