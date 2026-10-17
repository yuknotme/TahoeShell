# Ошибка «наше стекло ↔ эталон» по модулям Пункта управления (без значков и подписей):
# средняя разница по каналам внутри модулей, на кромке и вокруг (тень).
#   python -I cc-error.py <cc-full.png> <наш.png>
import sys
import numpy as np
from PIL import Image

CX, CY = 170, 340   # где в эталоне начинается наш образец
MODS = [(0, 0, 2, 1, "tile"), (2, 0, 2, 2, "square"), (0, 1, 2, 1, "tile"), (0, 2, 2, 1, "tile"),
        (2, 2, 1, 1, "circle"), (3, 2, 1, 1, "circle"), (0, 3, 1, 1, "circle"), (1, 3, 1, 1, "circle"),
        (2, 3, 2, 1, "tile"), (0, 4, 4, 1, "slider"), (0, 5, 4, 1, "slider")]


def masks(H, W):
    X0, Y0, C, P = 195 - CX, 361 - CY, 124, 149
    yy, xx = np.mgrid[0:H, 0:W]

    def sdf_box(x0, y0, w, h, r):
        cx, cy = x0 + w / 2, y0 + h / 2
        qx = np.abs(xx - cx) - w / 2 + r
        qy = np.abs(yy - cy) - h / 2 + r
        return np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r

    inner = np.zeros((H, W), bool)
    rim = np.zeros((H, W), bool)
    around = np.zeros((H, W), bool)
    for col, row, w, h, kind in MODS:
        x0, y0 = X0 + col * P, Y0 + row * P
        ww, hh = w * C + (w - 1) * 25, h * C + (h - 1) * 25
        r = {"tile": hh / 2, "circle": ww / 2, "square": 124 * 0.44, "slider": 124 * 0.39}[kind]
        d = sdf_box(x0, y0, ww, hh, r)
        # Пустые от содержимого части: правая часть плиток, кольцо круглых кнопок, края слайдеров
        body = d < -6
        if kind == "tile": body &= xx > x0 + ww * 0.62
        if kind == "circle": body &= np.hypot(xx - (x0 + ww / 2), yy - (y0 + hh / 2)) > ww * 0.3
        if kind == "slider": body &= (yy > y0 + hh * 0.75) | (yy < y0 + hh * 0.18)
        if kind == "square": body &= yy > y0 + hh * 0.75
        inner |= body
        rim |= (d > -3) & (d < 1)
        around |= (d > 1.5) & (d < 10)
    return inner, rim, around


def errors(ref_full, ours):
    ref = ref_full[CY:CY + ours.shape[0], CX:CX + ours.shape[1]]
    out = []
    for m in masks(*ours.shape[:2]):
        diff = ours[m] - ref[m]
        out.append((np.abs(diff).mean(), diff.mean(0), ours[m].mean(), ref[m].mean()))
    return out


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    ref = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(float)
    ours = np.asarray(Image.open(sys.argv[2]).convert("RGB")).astype(float)
    for name, (mae, bias, lo, lr) in zip(("внутри", "кромка", "вокруг"), errors(ref, ours)):
        print(f"{name:7s} MAE {mae:5.1f}  смещение RGB {np.round(bias, 1)}  яркость наш {lo:5.1f} эталон {lr:5.1f}")
