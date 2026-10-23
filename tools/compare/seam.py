# seam.py — переход колонки под боковой панелью «Системных настроек» в фон окна (у верхнего и нижнего края окна) и полоса
# под панелью: Mac (несжатые снимки reference/user/mac/settings/png) против нашего снимка в той же точке над теми же обоями.
# Сначала: verifyglass.py snap (наши снимки build/compare/settings-glass/ours/ver-*.png).
# Печатает, где доля тона обоев проходит 84 / 50 / 16 % (центр и ширина перехода, px от левого края окна), и яркость
# полосы под панелью.
import os, sys
sys.stdout.reconfigure(encoding="utf-8")  # русские подписи в консоли Windows
import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
PNG = os.path.join(ROOT, r"reference\user\mac\settings\png")
OURS = os.path.join(ROOT, r"build\compare\settings-glass\ours")
CASES = [("c-00.24.53", 26, 30, 959), ("c-00.24.43", 27, 30, 959), ("c-00.23.30", 18, 41, 647), ("c-00.22.47", 20, 43, 646)]


def margin(name):
    for line in open(os.path.join(OURS, "ver-" + name + ".txt")):
        if line.startswith("margin"):
            return int(float(line.split()[1]))
    return 86


def profile(img, ox, oy, dys):
    v = np.array([np.median([img[oy + dy, ox + dx, 0] - img[oy + dy, ox + dx, 1] for dy in dys]) for dx in range(200, 330)])
    hi, lo = np.median(v[:20]), np.median(v[-15:])
    return (v - lo) / (hi - lo) if abs(hi - lo) > 2 else None


def cross(p, level):
    for i in range(len(p) - 1):
        if p[i] >= level > p[i + 1]:
            return 200 + i + (p[i] - level) / (p[i] - p[i + 1])
    return float("nan")


for name, bx, by, h in CASES:
    mac = np.asarray(Image.open(os.path.join(PNG, name + ".png")).convert("RGB")).astype(float)
    ours = np.asarray(Image.open(os.path.join(OURS, "ver-" + name + ".png")).convert("RGB")).astype(float)
    mg = margin(name)
    for label, dys in (("верх", range(3, 7)), ("низ", range(h - 6, h - 3))):
        pm, po = profile(mac, bx, by, dys), profile(ours, mg, mg, dys)
        if pm is None or po is None:
            continue
        print("%s %-4s Mac 84/50/16 %%: %5.1f %5.1f %5.1f   наше: %5.1f %5.1f %5.1f" % (
            name, label, cross(pm, .84), cross(pm, .5), cross(pm, .16), cross(po, .84), cross(po, .5), cross(po, .16)))
    strip_m = mac[by + h - 6:by + h - 3, bx + 20:bx + 240].mean()
    strip_o = ours[mg + h - 6:mg + h - 3, mg + 20:mg + 240].mean()
    print("%s полоса под панелью: Mac %.1f, наше %.1f" % (name, strip_m, strip_o))
