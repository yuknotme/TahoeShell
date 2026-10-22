# Лист «углы и края» для любого стеклянного окна на снимке: 4 угла и середины 4 краёв, увеличенные.
# Прямоугольник стекла находится сам — по кромке (светлая линия) и отличию от обоев под ним.
#   python -I edges.py <снимок экрана.png> <обои.png> <x0 y0 x1 y1 — где искать> <выход.png> [увеличение] [поле]
#   python -I edges.py <снимок экрана.png> - <L T R B — сам прямоугольник> <выход.png> [увеличение] [поле]
import sys
import numpy as np
from PIL import Image, ImageDraw


def find_rect(shot, wall, box):
    x0, y0, x1, y1 = box
    d = np.abs(shot[y0:y1, x0:x1].astype(int) - wall[y0:y1, x0:x1].astype(int)).sum(axis=2) > 90
    rows = np.where(d.sum(axis=1) > (x1 - x0) * 0.35)[0]
    cols = np.where(d.sum(axis=0) > (y1 - y0) * 0.35)[0]
    return x0 + cols.min(), y0 + rows.min(), x0 + cols.max() + 1, y0 + rows.max() + 1


def main():
    shot = np.asarray(Image.open(sys.argv[1]).convert("RGB"))
    box = [int(v) for v in sys.argv[3:7]]
    out = sys.argv[7]
    k = int(sys.argv[8]) if len(sys.argv) > 8 else 5
    m = int(sys.argv[9]) if len(sys.argv) > 9 else 40
    if sys.argv[2] == "-":
        L, T, R, B = box
    else:
        L, T, R, B = find_rect(shot, np.asarray(Image.open(sys.argv[2]).convert("RGB")), box)
    im = Image.fromarray(shot)
    pts = [("TL", L, T), ("top", (L + R) // 2, T), ("TR", R, T), ("right", R, (T + B) // 2),
           ("BR", R, B), ("bottom", (L + R) // 2, B), ("BL", L, B), ("left", L, (T + B) // 2)]
    tiles = []
    for name, px, py in pts:
        c = im.crop((px - m // 2, py - m // 2, px + m // 2, py + m // 2)).resize((m * k, m * k), Image.NEAREST)
        t = Image.new("RGB", (m * k, m * k + 16), (255, 255, 255))
        t.paste(c, (0, 16))
        ImageDraw.Draw(t).text((3, 2), name, fill=(0, 0, 0))
        tiles.append(t)
    W = (m * k + 6) * 4
    H = (m * k + 22) * 2
    s = Image.new("RGB", (W, H), (180, 180, 180))
    for i, t in enumerate(tiles):
        s.paste(t, ((i % 4) * (m * k + 6), (i // 4) * (m * k + 22)))
    s.save(out)
    print(out, "rect", L, T, R, B)


if __name__ == "__main__":
    main()
