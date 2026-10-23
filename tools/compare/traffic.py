# traffic.py <img> [gx gy] — светофор: найти зелёную кнопку (или взять её центр gx,gy), три кнопки через 23:
# средний цвет середины (r ≤ 4), радиальный профиль яркости и цвета по кольцам 0..9 px
import sys
import numpy as np
from PIL import Image

a = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(float)
if len(sys.argv) > 3:
    gx, gy = float(sys.argv[2]), float(sys.argv[3])
else:
    g = (a[:, :, 1] > 180) & (a[:, :, 0] < 90) & (a[:, :, 2] < 150)
    # кнопка — пятно 14 × 14: ищем первое такое в верхней части экрана
    ys, xs = np.where(g[:900])
    best = None
    for y, x in zip(ys, xs):
        blob = g[y:y + 14, x - 7:x + 7]
        if blob.sum() > 100:
            best = (x, y)
            break
    sub = g[best[1] - 2:best[1] + 16, best[0] - 9:best[0] + 9]
    yy, xx = np.where(sub)
    gx, gy = best[0] - 9 + xx.mean() + 0.5, best[1] - 2 + yy.mean() + 0.5
print("green center %.2f %.2f" % (gx, gy))
Y, X = np.mgrid[0:a.shape[0], 0:a.shape[1]]
for name, dx in (("red", -46), ("yellow", -23), ("green", 0)):
    cx, cy = gx + dx, gy
    d = np.hypot(X + 0.5 - cx, Y + 0.5 - cy)
    inner = a[d <= 4].mean(axis=0)
    rings = []
    for r in range(0, 10):
        m = (d >= r) & (d < r + 1)
        rings.append(tuple(int(v) for v in a[m].mean(axis=0)))
    print("%-6s inner %3d %3d %3d | rings %s" % (name, *[int(v) for v in inner], " ".join("%d/%d/%d" % c for c in rings[4:10])))
