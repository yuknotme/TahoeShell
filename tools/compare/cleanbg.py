# Обои без модулей Пункта управления: модули вырезаются по известной сетке и заполняются
# плавным продолжением фона от краёв (уравнение Лапласа). На таком фоне наше стекло можно
# сравнить с эталоном пиксель в пиксель.
#   python -I cleanbg.py <cc-full.png> <выход.png>
import sys
import numpy as np
from PIL import Image

src, dst = sys.argv[1], sys.argv[2]
im = np.asarray(Image.open(src).convert("RGB")).astype(np.float32)
H, W, _ = im.shape

# Сетка модулей [M]: начало (195, 361) px, ячейка 124, шаг 149 (1.85 px/pt)
X0, Y0, C, P = 195, 361, 124, 149
mods = [(0, 0, 2, 1), (2, 0, 2, 2), (0, 1, 2, 1), (0, 2, 2, 1), (2, 2, 1, 1), (3, 2, 1, 1),
        (0, 3, 1, 1), (1, 3, 1, 1), (2, 3, 2, 1), (0, 4, 4, 1), (0, 5, 4, 1)]
mask = np.zeros((H, W), bool)
yy, xx = np.mgrid[0:H, 0:W]
pad = 5
for col, row, w, h in mods:
    x0, y0 = X0 + col * P - pad, Y0 + row * P - pad
    x1, y1 = X0 + col * P + w * C + (w - 1) * 25 + pad, Y0 + row * P + h * C + (h - 1) * 25 + pad
    mask[max(0, y0):y1, max(0, x0):x1] = True

out = im.copy()
# Начальное приближение — среднее по строке снаружи маски, затем итерации Якоби
for y in range(H):
    row = mask[y]
    if row.any() and (~row).any():
        xs = np.where(~row)[0]
        for c in range(3):
            out[y, row, c] = np.interp(np.where(row)[0], xs, im[y, xs, c])
for it in range(1500):
    avg = 0.25 * (np.roll(out, 1, 0) + np.roll(out, -1, 0) + np.roll(out, 1, 1) + np.roll(out, -1, 1))
    out[mask] = avg[mask]
Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).save(dst)
