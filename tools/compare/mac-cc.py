# Пункт управления Tahoe с Mac пользователя (светлое оформление — в тёмном он такой же; его обои, монитор 1080p, 1 px = 1 pt):
# раскладка модулей по кромкам на кадре видео 3.4 с (с плашкой «Снимок экрана» сверху — ряды с y = 70).
#   python -I mac-cc.py job <выход.json> [style]   — задание --specimen: наше стекло на чистых обоях (кадр 2.0 с)
#   python -I mac-cc.py err <наш.png>               — ошибка «наш ↔ Tahoe»: внутри / кромка / вокруг + яркость кромки
import json
import os
import sys
import numpy as np
from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
REF = os.path.join(here, "../../reference/user/mac")
CX, CY, CW, CH = 1560, 20, 360, 540       # кусок кадра
# (x, y, w, h, r, вид) — экранные px, по кромкам кадра 3.4 с
MODS = [(1599, 70, 140, 64, 32, "tile"), (1751, 70, 140, 140, 32, "square"), (1599, 146, 140, 64, 32, "tile"),
        (1599, 222, 140, 64, 32, "tile"), (1751, 222, 64, 64, 32, "circle"), (1827, 222, 64, 64, 32, "circle"),
        (1599, 298, 64, 64, 32, "circle"), (1675, 298, 64, 64, 32, "circle"), (1751, 298, 140, 64, 32, "tile"),
        (1599, 374, 292, 64, 23, "slider"), (1599, 450, 292, 64, 23, "slider"), (1673, 530, 144, 24, 12, "button")]


def job(out, style):
    shapes = [{"rect": [x - CX, y - CY, w, h], "radius": r} for x, y, w, h, r, _ in MODS]
    return {"out": "../../build/compare/mac-cc-ours.png", "scale": 1.0, "image": "../../reference/user/mac/clean-2.0s.png",
            "crop": [CX, CY, CW, CH], "glass": {"style": style, "shaders": "../../shaders", "shapes": shapes}, "items": []}


def luma(a):
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def masks(H, W):
    yy, xx = np.mgrid[0:H, 0:W]
    inner = np.zeros((H, W), bool)
    rim = np.zeros((H, W), bool)
    around = np.zeros((H, W), bool)
    sides = {k: np.zeros((H, W), bool) for k in ("TL", "TR", "BR", "BL")}
    for x, y, w, h, r, kind in MODS:
        x0, y0 = x - CX, y - CY
        cx, cy = x0 + w / 2, y0 + h / 2
        qx = np.abs(xx + 0.5 - cx) - w / 2 + r
        qy = np.abs(yy + 0.5 - cy) - h / 2 + r
        d = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        body = d < -5
        # без содержимого: правая треть плиток, кольцо круглых, верх-право слайдеров, верх-право квадрата
        if kind == "tile": body &= xx > x0 + w * 0.68
        if kind == "circle": body &= np.hypot(xx - cx, yy - cy) > w * 0.33
        if kind == "slider": body &= (yy < y0 + h * 0.42) & (xx > x0 + w * 0.3)
        if kind == "square": body &= (yy < y0 + h * 0.45) & (xx > x0 + w * 0.5)
        if kind == "button": body &= np.zeros_like(body)
        inner |= body
        band = (d > -3) & (d < 1)
        rim |= band
        around |= (d > 1.5) & (d < 9)
        ang = np.degrees(np.arctan2(yy - cy, xx - cx))
        sides["TL"] |= band & (ang < -100) & (ang > -170)
        sides["TR"] |= band & (ang > -80) & (ang < -10)
        sides["BR"] |= band & (ang > 10) & (ang < 80)
        sides["BL"] |= band & (ang > 100) & (ang < 170)
    return inner, rim, around, sides


def errors(ours):
    ref = np.asarray(Image.open(os.path.join(REF, "cc-crop-3.4s.png")).convert("RGB")).astype(float)
    inner, rim, around, sides = masks(*ours.shape[:2])
    res = {}
    for name, m in (("внутри", inner), ("кромка", rim), ("вокруг", around)):
        d = ours[m] - ref[m]
        res[name] = (np.abs(d).mean(), d.mean(0), luma(ours[m]).mean(), luma(ref[m]).mean())
    lo, lr = luma(ours), luma(ref)
    res["стороны"] = {k: (np.percentile(lr[m], 92), np.percentile(lo[m], 92)) for k, m in sides.items()}
    return res


if __name__ == "__main__":
    if sys.argv[1] == "job":
        json.dump(job(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else "control.light"), open(sys.argv[2], "w", encoding="utf-8"), indent=1)
    else:
        ours = np.asarray(Image.open(sys.argv[2]).convert("RGB")).astype(float)
        r = errors(ours)
        for name in ("внутри", "кромка", "вокруг"):
            mae, bias, lo, lr = r[name]
            print(f"{name:7s} MAE {mae:5.1f}  смещение RGB {np.round(bias, 1)}  яркость наш {lo:5.1f} Tahoe {lr:5.1f}")
        print("кромка (92-й перцентиль):", "  ".join(f"{k} Tahoe {a:5.1f} наш {b:5.1f} ({b - a:+.1f})" for k, (a, b) in r["стороны"].items()))
