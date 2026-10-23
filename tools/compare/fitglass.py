# fitglass.py <cfgdir> [snap|fit] — стекло боковой панели и колонки окна настроек по несжатым снимкам Mac.
# snap: наши снимки с тем же положением окна и теми же обоями (стекло в cfgdir — тождественное: только размытие).
# fit: точки боковой панели (и колонки) Mac против нашего размытого фона → L' = kL·L + L0 + kC·C, a' = s·a + a0, b' = s·b + b0
import sys, os, subprocess, json
import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
S = os.path.join(ROOT, "build", "compare", "settings-glass")  # наши снимки — в S/ours
os.makedirs(os.path.join(S, "ours"), exist_ok=True)
PNG = os.path.join(ROOT, r"reference\user\mac\settings\png")
WALL = os.path.join(ROOT, r"reference\user\mac\test\settings-corners.png")
CASES = [  # снимок, левый верхний угол окна (без контура), оформление, в фокусе
    ("c-00.22.47", 20, 43, "dark", True), ("c-00.24.43", 27, 30, "dark", True), ("c-00.25.27", 559, 30, "dark", True),
    ("c-00.25.42", 1059, 30, "dark", True), ("c-00.23.30", 18, 41, "light", True), ("c-00.24.53", 26, 30, "light", True),
    ("c-00.23.18", 18, 41, "dark", False), ("c-00.24.38", 27, 30, "dark", False), ("c-00.23.36", 18, 41, "light", False),
    ("c-00.24.59", 26, 30, "light", False),
]
cfg = sys.argv[1]
mode = sys.argv[2] if len(sys.argv) > 2 else "fit"

def ours_path(name):
    return os.path.join(S, "ours", "fit-" + name + ".png")

if mode == "snap":
    for name, bx, by, app, act in CASES:
        args = [os.path.join(ROOT, r"build\Release\TahoeShell.exe"), "--app", "settings", "--config", cfg, "--shaders",
                os.path.join(ROOT, "shaders"), "--pane", "wallpaper", "--backdrop", WALL, "--appearance", app, "--at",
                "%d,%d,780" % (bx, by), "--snapshot", ours_path(name), "--exit-after"]
        if not act:
            args.append("--inactive")
        subprocess.run(args, timeout=60)
        print("snap", name)
    sys.exit(0)

def srgb_to_lab(rgb):
    c = np.asarray(rgb, float) / 255.0
    c = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    M = np.array([[0.4124564, 0.3575761, 0.1804375], [0.2126729, 0.7151522, 0.0721750], [0.0193339, 0.1191920, 0.9503041]])
    xyz = c @ M.T / np.array([0.95047, 1.0, 1.08883])
    f = np.where(xyz > 216 / 24389, np.cbrt(xyz), (24389 / 27 * xyz + 16) / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)

def lab_to_srgb(lab):
    lab = np.asarray(lab, float)
    fy = (lab[..., 0] + 16) / 116
    fx, fz = fy + lab[..., 1] / 500, fy - lab[..., 2] / 200
    f = np.stack([fx, fy, fz], -1)
    xyz = np.where(f ** 3 > 216 / 24389, f ** 3, (116 * f - 16) / (24389 / 27)) * np.array([0.95047, 1.0, 1.08883])
    Mi = np.linalg.inv(np.array([[0.4124564, 0.3575761, 0.1804375], [0.2126729, 0.7151522, 0.0721750], [0.0193339, 0.1191920, 0.9503041]]))
    c = np.clip(xyz @ Mi.T, 0, 1)
    c = np.where(c <= 0.0031308, 12.92 * c, 1.055 * c ** (1 / 2.4) - 0.055)
    return c * 255

def patch(a, x, y, r=3):
    p = a[y - r:y + r + 1, x - r:x + r + 1].reshape(-1, 3)
    return np.median(p, axis=0), p.std(axis=0).max()

groups = {}
for name, bx, by, app, act in CASES:
    mac = np.asarray(Image.open(os.path.join(PNG, name + ".png")).convert("RGB")).astype(float)
    ours = np.asarray(Image.open(ours_path(name)).convert("RGB")).astype(float)
    # наш снимок: окно с полем тени 86 (из .txt)
    margin = 86
    try:
        for line in open(ours_path(name)[:-4] + ".txt"):
            if line.startswith("margin"):
                margin = int(float(line.split()[1]))
    except OSError:
        pass
    for part, pts in (("side", [(232, dy) for dy in range(96, 640, 12)]), ("col", [(3, dy) for dy in range(60, 640, 20)])):
        for dx, dy in pts:
            m, ms = patch(mac, bx + dx, by + dy, 2 if part == "col" else 3)
            o, os_ = patch(ours, margin + dx, margin + dy, 2 if part == "col" else 3)
            if ms > 3 or os_ > 3:
                continue  # текст, значок, граница
            groups.setdefault((part, app, act), []).append((o, m, name, dy))

res = {}
for key, pts in sorted(groups.items()):
    O = srgb_to_lab(np.array([p[0] for p in pts]))
    Mm = srgb_to_lab(np.array([p[1] for p in pts]))
    C = np.hypot(O[:, 1], O[:, 2])
    A = np.stack([O[:, 0], np.ones(len(O)), C], 1)
    kL, L0, kC = np.linalg.lstsq(A, Mm[:, 0], rcond=None)[0]
    Aab = np.concatenate([np.stack([O[:, 1], np.ones(len(O)), np.zeros(len(O))], 1), np.stack([O[:, 2], np.zeros(len(O)), np.ones(len(O))], 1)])
    s, a0, b0 = np.linalg.lstsq(Aab, np.concatenate([Mm[:, 1], Mm[:, 2]]), rcond=None)[0]
    pred = np.stack([kL * O[:, 0] + L0 + kC * C, s * O[:, 1] + a0, s * O[:, 2] + b0], 1)
    err = np.abs(lab_to_srgb(pred) - np.array([p[1] for p in pts])).mean()
    cur = np.abs(np.array([p[0] for p in pts]) - np.array([p[1] for p in pts])).mean()
    print("%-5s %-5s %-8s n=%3d  lab [%.3f, %.1f, %.3f, %.2f, %.2f, %.3f]  err %.1f (identity %.1f)" %
          (key[0], key[1], "active" if key[2] else "inactive", len(pts), kL, L0, s, a0, b0, kC, err, cur))
    # пара примеров
    for i in range(0, len(pts), max(1, len(pts) // 5)):
        o, m, name, dy = pts[i]
        print("      %s dy=%d ours-blur %s mac %s fit %s" % (name, dy, o.astype(int), m.astype(int), lab_to_srgb(pred[i]).astype(int)))
    res["%s.%s.%s" % key] = [kL, L0, s, a0, b0, kC]
json.dump(res, open(os.path.join(S, "fitglass.json"), "w"), indent=1)
