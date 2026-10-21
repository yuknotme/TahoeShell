# Яркость кромки модулей «наш ↔ эталон», не чувствительная к сдвигу на пиксель: по каждому модулю —
# 90-й перцентиль яркости в полосе кромки (светлая линия) и 10-й (тёмная линия внутри), по сторонам света.
#   python -I rim-peak.py <cc-full.png> <наш.png>
import importlib.util
import os
import sys
import numpy as np
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("ccerror", os.path.join(here, "cc-error.py"))
ce = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ce)


def luma(a):
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def stats(ref_full, ours):
    H, W = ours.shape[:2]
    ref = ref_full[ce.CY:ce.CY + H, ce.CX:ce.CX + W]
    X0, Y0, C, P = 195 - ce.CX, 361 - ce.CY, 124, 149
    yy, xx = np.mgrid[0:H, 0:W]
    lr, lo = luma(ref), luma(ours)
    rows = []
    for col, row, w, h, kind in ce.MODS:
        x0, y0 = X0 + col * P, Y0 + row * P
        ww, hh = w * C + (w - 1) * 25, h * C + (h - 1) * 25
        r = {"tile": hh / 2, "circle": ww / 2, "square": 124 * 0.44, "slider": 124 * 0.39}[kind]
        cx, cy = x0 + ww / 2, y0 + hh / 2
        qx = np.abs(xx - cx) - ww / 2 + r
        qy = np.abs(yy - cy) - hh / 2 + r
        d = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        band = (d > -6) & (d < 2)
        ang = np.degrees(np.arctan2(yy - cy, xx - cx))
        for side, sel in (("TL", (ang < -100) & (ang > -170)), ("TR", (ang > -80) & (ang < -10)),
                          ("BR", (ang > 10) & (ang < 80)), ("BL", (ang > 100) & (ang < 170))):
            m = band & sel
            if m.sum() < 20: continue
            rows.append((side, np.percentile(lr[m], 92), np.percentile(lo[m], 92), np.percentile(lr[m], 8), np.percentile(lo[m], 8)))
    out = {}
    for side in ("TL", "TR", "BR", "BL"):
        v = np.array([r[1:] for r in rows if r[0] == side])
        out[side] = v.mean(0)
    return out


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    ref = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(float)
    ours = np.asarray(Image.open(sys.argv[2]).convert("RGB")).astype(float)
    for side, (pr, po, dr, do) in stats(ref, ours).items():
        print(f"{side}: светлая кромка эталон {pr:5.1f} наш {po:5.1f} ({po - pr:+5.1f})   тёмная эталон {dr:5.1f} наш {do:5.1f} ({do - dr:+5.1f})")
