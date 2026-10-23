# verifyglass.py [snap] — наше окно настроек (настоящий config) против несжатых снимков Mac в тех же точках:
# боковая панель, колонка, фон содержимого — средняя ошибка и худшие точки
import sys, os, subprocess
import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
S = os.path.join(ROOT, "build", "compare", "settings-glass")  # наши снимки — в S/ours
os.makedirs(os.path.join(S, "ours"), exist_ok=True)
PNG = os.path.join(ROOT, r"reference\user\mac\settings\png")
WALL = os.path.join(ROOT, r"reference\user\mac\test\settings-corners.png")
CASES = [
    ("c-00.22.47", 20, 43, 646, "dark", True), ("c-00.24.43", 27, 30, 959, "dark", True), ("c-00.25.27", 559, 30, 959, "dark", True),
    ("c-00.25.42", 1059, 30, 959, "dark", True), ("c-00.23.30", 18, 41, 647, "light", True), ("c-00.24.53", 26, 30, 959, "light", True),
    ("c-00.23.18", 18, 41, 647, "dark", False), ("c-00.24.38", 27, 30, 959, "dark", False), ("c-00.23.36", 18, 41, 647, "light", False),
    ("c-00.24.59", 26, 30, 959, "light", False),
]
path = lambda n: os.path.join(S, "ours", "ver-" + n + ".png")
if len(sys.argv) > 1 and sys.argv[1] == "snap":
    for name, bx, by, h, app, act in CASES:
        args = [os.path.join(ROOT, r"build\Release\TahoeShell.exe"), "--app", "settings", "--config", os.path.join(ROOT, "config"),
                "--shaders", os.path.join(ROOT, "shaders"), "--pane", "wallpaper", "--backdrop", WALL, "--appearance", app,
                "--at", "%d,%d,%d" % (bx, by, h), "--snapshot", path(name), "--exit-after"]
        if not act:
            args.append("--inactive")
        subprocess.run(args, timeout=60)
PARTS = {"sideL": (range(14, 106, 8), 14), "side": (range(110, 246, 15), 14), "col": ([3, 4], 40)}
tot = {}
for name, bx, by, h, app, act in CASES:
    mac = np.asarray(Image.open(os.path.join(PNG, name + ".png")).convert("RGB")).astype(float)
    ours = np.asarray(Image.open(path(name)).convert("RGB")).astype(float)
    mg = 86  # поле тени вокруг окна на нашем снимке — из .txt рядом со снимком
    for line in open(path(name)[:-4] + ".txt"):
        if line.startswith("margin"):
            mg = int(float(line.split()[1]))
    for part, (xs, m0) in PARTS.items():
        for dx in xs:
            col = []
            for dy in range(m0, h - m0, 8):
                m = mac[by + dy - 2:by + dy + 3, bx + dx - 2:bx + dx + 3].reshape(-1, 3)
                o = ours[mg + dy - 2:mg + dy + 3, mg + dx - 2:mg + dx + 3].reshape(-1, 3)
                if m.std(0).max() > 2.5 or o.std(0).max() > 2.5:
                    continue
                col.append((dy, np.median(o, 0), np.median(m, 0)))
            # разное содержимое (значок, плашка выделения): Mac или наше отличается от соседей по вертикали больше чем на 4
            for i, (dy, o, m) in enumerate(col):
                nb = [c for c in col[max(0, i - 3):i + 4] if abs(c[0] - dy) <= 40 and c[0] != dy]
                if nb and (np.abs(m - np.median([c[2] for c in nb], 0)).max() > 4 or np.abs(o - np.median([c[1] for c in nb], 0)).max() > 4):
                    continue
                if np.abs(o - m).max() > 40:  # разное содержимое (плашка выделения у нас, стекло у Mac) — не стекло
                    continue
                d = np.abs(o - m).mean()
                tot.setdefault((part, app, act), []).append((d, name, dx, dy, o.astype(int), m.astype(int)))
for key, v in sorted(tot.items()):
    ds = np.array([x[0] for x in v])
    worst = sorted(v, key=lambda x: -x[0])[:3]
    print("%-5s %-5s %-8s n=%4d mean %.2f  p90 %.1f  worst: %s" % (key[0], key[1], "active" if key[2] else "inactive", len(v), ds.mean(),
          np.percentile(ds, 90), "; ".join("%s %d,%d ours %s mac %s" % (w[1], w[2], w[3], w[4], w[5]) for w in worst)))
