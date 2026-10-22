# Раскладка меню на кадре (Mac или наш снимок), 1 px = 1 pt: строки текста, разделители, начало текста, значки, шевроны.
#   python -I menu-layout.py <кадр с меню> <кадр без меню | L,T,R,B> [dark|light]
# Панель — по контуру (разница с кадром без меню > 60) или прямо заданная рамка контура (включительно).
# Текст — пиксели ярче (тёмное) или темнее (светлое) стекла.
import sys

import numpy as np
from PIL import Image

menu_path, bare_path = sys.argv[1], sys.argv[2]
dark = (sys.argv[3] if len(sys.argv) > 3 else "dark") == "dark"
m = np.asarray(Image.open(menu_path).convert("RGB")).astype(float)
if bare_path.count(",") == 3:
    L, T, R, B = (int(v) for v in bare_path.split(","))
else:
    b = np.asarray(Image.open(bare_path).convert("RGB")).astype(float)
    d = np.abs(m - b).sum(axis=2) > 60
    rows = np.where(d.sum(axis=1) > 150)[0]
    cols = np.where(d.sum(axis=0) > 150)[0]
    L, T, R, B = int(cols.min()), int(rows.min()), int(cols.max()), int(rows.max())
print(f"panel (with outline) x {L}..{R} ({R - L + 1}), y {T}..{B} ({B - T + 1})")
lum = (m * np.array([0.2126, 0.7152, 0.0722])).sum(axis=2)
p = lum[T + 3:B - 2, L + 3:R - 2]
glass = np.median(p)
ink = p > glass + 70 if dark else p < glass - 70
off_x, off_y = L + 3, T + 3
# Строки текста: горизонтальная проекция в колонке текста
text = ink[:, 34:-34]
proj = text.sum(axis=1)
runs, start = [], None
for y, v in enumerate(proj):
    if v > 0 and start is None:
        start = y
    elif v == 0 and start is not None:
        runs.append((start, y - 1))
        start = None
centers = [(a + b2) / 2 + off_y - T for a, b2 in runs if b2 - a >= 4]
print("text rows (center from outer top):", [round(c, 1) for c in centers])
print("row pitch:", [round(b2 - a, 1) for a, b2 in zip(centers, centers[1:])])
# Разделители: строки, где отличие от стекла тонкой полосой почти во всю ширину
diffrow = np.abs(p - glass)
sep = [y + off_y - T for y in range(p.shape[0]) if (diffrow[y, 20:-20] > 6).mean() > 0.8 and proj[y] < 3]
print("separator rows (from outer top):", sep)
if sep:
    y = sep[0] - 3
    xs = np.where(diffrow[y] > 6)[0]
    print(f"separator x from {xs.min() + 3} to {xs.max() + 3} (outer width {R - L + 1}) -> inset left {xs.min() + 3}, right {R - L - (xs.max() + 3)}")
# Начало текста, значки, шевроны — по строкам
for a, b2 in runs:
    if b2 - a < 4:
        continue
    xs = np.where(ink[a:b2 + 1].any(axis=0))[0]
    icon = xs[xs < 32]
    textx = xs[(xs >= 32) & (xs < (R - L) - 40)]
    chev = xs[xs >= (R - L) - 34]
    cy = (a + b2) / 2 + off_y - T
    s = f"  row {cy:5.1f}: text from {textx.min() + 3 if len(textx) else '-'}"
    if len(icon):
        s += f", icon {icon.min() + 3}..{icon.max() + 3} (center {(icon.min() + icon.max()) / 2 + 3:.1f})"
    if len(chev):
        s += f", chevron {chev.min() + 3}..{chev.max() + 3} (right gap {R - L - (chev.max() + 3)})"
    print(s)
