# Dock над тестовыми обоями: наше стекло ↔ кадры Mac пользователя (reference/user/mac/video, см. docs/tahoe-reference.md).
# Для каждого случая рисует плашку той же формы (--specimen) над тем же обоем и считает среднюю разницу
# по областям: верхнее/нижнее поле плашки (тон, размытие, линза у края), строка кромки, углы, тень вокруг.
#   python -I dock-mac.py <exe> <config> ['{"blur": 4}'] [имя-вывода] ['{"bezel": [6, 8]}' — перебор сетки] [случаи через запятую]
#   Переменная DOCK_SHADERS — другой каталог шейдеров (по умолчанию shaders/).
# Кадры: build/macvid/recN/f_XXXX.png (ffmpeg fps=2 из записей). Обои: build/glass-test/glass-*.png.
import json
import os
import subprocess
import sys

import numpy as np
from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
exe, cfg = sys.argv[1:3]
over = json.loads(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3] else {}
tag = sys.argv[4] if len(sys.argv) > 4 else "dock-mac"
grid = json.loads(sys.argv[5]) if len(sys.argv) > 5 and sys.argv[5] else {}
only = sys.argv[6].split(",") if len(sys.argv) > 6 and sys.argv[6] else None
shaders = os.environ.get("DOCK_SHADERS", "../../shaders")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "../.."))
Y0 = 960  # кусок экрана: нижние 120 px
RADIUS = float(os.environ.get("DOCK_RADIUS", "0.7"))     # радиус угла плашки в долях размера значка [M]
EXPONENT = float(os.environ.get("DOCK_EXPONENT", "2.6"))  # показатель суперэллипса угла [M]

# Геометрия плашки [M]: x0, x1, top, bot (строки кромки включительно), размер значка
GEO = {"S": (341, 1579, 1002, 1073, 40), "M": (235, 1685, 992, 1074, 51), "L": (80, 1839, 977, 1074, 57)}
CASES = [  # имя, обои, кадр Mac, геометрия
    ("white", "white", "rec6/f_0002.png", "M"),
    ("black", "black", "rec5/f_0001.png", "M"),
    ("tones", "tones", "rec4/f_0002.png", "M"),
    ("rulerS", "ruler", "rec1/f_0002.png", "S"),
    ("rulerL", "ruler", "rec7/f_0062.png", "L"),
]


def load(p):
    return np.asarray(Image.open(p).convert("RGB")).astype(np.float32)


def render(name, wall, geo, over):
    x0, x1, top, bot, icon = GEO[geo]
    h = bot - top + 1
    job = {
        "out": f"../../build/compare/{tag}-{name}-ours.png",
        "scale": 1.0,
        "image": f"../../build/glass-test/glass-{wall}.png",
        "crop": [0, Y0, 1920, 1080 - Y0],
        "glass": {"style": "dock.light", "shaders": shaders, "override": over,
                  "shapes": [{"rect": [x0, top - Y0, x1 - x0 + 1, h], "radius": round(icon * RADIUS, 1), "exponent": EXPONENT}]},
        "items": [],
    }
    p = os.path.join(here, f"{tag}-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", cfg], check=True)
    return load(os.path.join(root, "build/compare", f"{tag}-{name}-ours.png"))


def masks(geo, H, W):
    x0, x1, top, bot, _ = GEO[geo]
    top -= Y0; bot -= Y0
    yy, xx = np.mgrid[0:H, 0:W]
    mid = (xx > x0 + 40) & (xx < x1 - 40)
    m = {}
    m["верх"] = mid & (yy >= top + 1) & (yy <= top + 15)
    m["низ"] = mid & (yy >= bot - 15) & (yy <= bot - 1)
    m["кромка"] = mid & ((yy == top) | (yy == bot))
    corner = ((xx < x0 + 12) | (yy < top + 16) | (yy > bot - 16)) & (xx >= x0) & (xx < x0 + 40) & (yy >= top) & (yy <= bot)
    m["угол"] = corner
    m["тень"] = mid & (((yy > bot) & (yy < H)) | ((yy < top) & (yy > top - 14)))
    return m


def side_by_side(mac, ours, geo, name):
    x0, x1, top, bot, _ = GEO[geo]
    top -= Y0; bot -= Y0
    z = 3
    crops = [(x0 - 20, top - 16, 300, 120 - (top - 16)), (x1 - 280, top - 16, 300, 120 - (top - 16))]
    tiles = []
    for cx, cy, cw, ch in crops:
        cy = max(cy, 0); ch = min(ch, 120 - cy)
        a = Image.fromarray(mac[cy:cy + ch, cx:cx + cw].astype(np.uint8)).resize((cw * z, ch * z), Image.NEAREST)
        b = Image.fromarray(ours[cy:cy + ch, cx:cx + cw].astype(np.uint8)).resize((cw * z, ch * z), Image.NEAREST)
        d = np.clip(np.abs(mac[cy:cy + ch, cx:cx + cw] - ours[cy:cy + ch, cx:cx + cw]) * 3, 0, 255).astype(np.uint8)
        d = Image.fromarray(d).resize((cw * z, ch * z), Image.NEAREST)
        tiles.append((a, b, d))
    W = sum(t[0].width for t in tiles) + 8
    Hh = tiles[0][0].height
    out = Image.new("RGB", (W, Hh * 3 + 16), (40, 40, 40))
    x = 0
    for a, b, d in tiles:
        out.paste(a, (x, 0)); out.paste(b, (x, Hh + 8)); out.paste(d, (x, 2 * Hh + 16))
        x += a.width + 8
    out.save(os.path.join(root, "build/compare", f"{tag}-{name}-cmp.png"))


def evaluate(over, verbose=True):
    total = 0.0
    rows = []
    for name, wall, frame, geo in CASES:
        if only and name not in only: continue
        mac = load(os.path.join(root, "build/macvid", frame))[Y0:, :, :]
        ours = render(name, wall, geo, over)
        ms = masks(geo, mac.shape[0], mac.shape[1])
        line = []
        for k, mk in ms.items():
            e = np.abs(mac[mk] - ours[mk]).mean()
            bias = (ours[mk] - mac[mk]).mean()
            total += e
            line.append(f"{k} {e:5.1f} ({bias:+5.1f})")
        rows.append(f"{name:7s} " + "  ".join(line))
        if verbose: side_by_side(mac, ours, geo, name)
    if verbose:
        print("\n".join(rows))
        print(f"сумма {total:6.1f}")
    return total, rows


if grid:
    import itertools
    keys = list(grid)
    best = None
    for combo in itertools.product(*(grid[k] for k in keys)):
        o = dict(over); o.update(dict(zip(keys, combo)))
        t, rows = evaluate(o, verbose=False)
        print(f"{t:7.1f}  " + " ".join(f"{k}={v}" for k, v in zip(keys, combo)), flush=True)
        if best is None or t < best[0]: best = (t, o, rows)
    print("лучший:", json.dumps({k: best[1][k] for k in keys}))
    print("\n".join(best[2]))
else:
    evaluate(over)
