# fitedge.py <cfgdir> [snap|fit] — модель стекла окна настроек: размытые обои окрашивают стекло только «из-за края» окна.
# f(p) — доля гауссова пятна (σ) вокруг точки, попавшая за прямоугольник окна. Цвет в Lab:
#   M = (1 − f)·K + f·T(B), T: L' = kL·L + L0 + kC·C, a' = s·a + a0, b' = s·b + b0; K — цвет «сердцевины» стекла.
# B — наш размытый фон в той же точке (снимок со стеклом-тождеством). σ — перебором, остальное — линейно.
import sys, os, subprocess, json
import numpy as np
from math import erf, sqrt
from PIL import Image

sys.path.insert(0, os.path.dirname(__file__))
from labutil import srgb_to_lab, lab_to_srgb  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
S = os.path.join(ROOT, "build", "compare", "settings-glass")  # наши снимки — в S/ours
os.makedirs(os.path.join(S, "ours"), exist_ok=True)
PNG = os.path.join(ROOT, r"reference\user\mac\settings\png")
WALL = os.path.join(ROOT, r"reference\user\mac\test\settings-corners.png")
W = 845
CASES = [  # снимок, окно (без контура): x, y, высота; оформление, в фокусе
    ("c-00.22.47", 20, 43, 646, "dark", True), ("c-00.24.43", 27, 30, 959, "dark", True), ("c-00.25.27", 559, 30, 959, "dark", True),
    ("c-00.25.42", 1059, 30, 959, "dark", True), ("c-00.23.30", 18, 41, 647, "light", True), ("c-00.24.53", 26, 30, 959, "light", True),
]
cfg = sys.argv[1]
mode = sys.argv[2] if len(sys.argv) > 2 else "fit"
PART = sys.argv[3] if len(sys.argv) > 3 else "side"
XS = {"side": list(range(14, 106, 8)) + list(range(110, 246, 15)), "col": [3, 4], "content": range(300, 836, 24),
      "column": [3, 4, 266, 270]}[PART]  # боковая панель — по всей ширине: у левого края обои окрашивают сильнее
# «column» — стекло под всем окном: полоса у левого края, левое поле правой колонки (фон и у Mac, и у нас) и полоса
# панели инструментов над содержимым (y 30–58, x 420–820)
TOOLBAR = [(dx, dy) for dx in range(420, 821, 20) for dy in (30, 38, 46, 54)] if PART == "column" else []
ours_path = lambda n: os.path.join(S, "ours", "edge-" + n + ".png")

if mode == "snap":
    for name, bx, by, h, app, act in CASES:
        args = [os.path.join(ROOT, r"build\Release\TahoeShell.exe"), "--app", "settings", "--config", cfg, "--shaders",
                os.path.join(ROOT, "shaders"), "--pane", "wallpaper", "--backdrop", WALL, "--appearance", app, "--at",
                "%d,%d,%d" % (bx, by, h), "--snapshot", ours_path(name), "--exit-after"]
        subprocess.run(args, timeout=60)
        print("snap", name)
    sys.exit(0)

Phi = np.vectorize(lambda z: 0.5 * (1 + erf(z / sqrt(2))))

def outside(x, y, r, sig):
    L, T, R, B = r
    inside = (Phi((R - x) / sig) - Phi((L - x) / sig)) * (Phi((B - y) / sig) - Phi((T - y) / sig))
    return 1 - inside

pts = {}
for name, bx, by, h, app, act in CASES:
    mac = np.asarray(Image.open(os.path.join(PNG, name + ".png")).convert("RGB")).astype(float)
    ours = np.asarray(Image.open(ours_path(name)).convert("RGB")).astype(float)
    mg = 86  # поле тени вокруг окна на нашем снимке — из .txt рядом со снимком
    for line in open(ours_path(name)[:-4] + ".txt"):
        if line.startswith("margin"):
            mg = int(float(line.split()[1]))
    for dx, dy in TOOLBAR:
        m = mac[by + dy - 2:by + dy + 3, bx + dx - 2:bx + dx + 3].reshape(-1, 3)
        o = ours[mg + dy - 2:mg + dy + 3, mg + dx - 2:mg + dx + 3].reshape(-1, 3)
        if m.std(0).max() <= 2.5 and o.std(0).max() <= 2.5:
            pts.setdefault(app, []).append((bx + dx, by + dy, (bx, by, bx + W, by + h), np.median(o, 0), np.median(m, 0)))
    for part, xs in ((PART, XS),):
        for dx in xs:
            col = []
            edge = PART == "col" or (PART == "column" and dx < 10)
            for dy in range(40 if edge else 14, h - (40 if edge else 14), 8):
                m = mac[by + dy - 2:by + dy + 3, bx + dx - 2:bx + dx + 3].reshape(-1, 3)
                o = ours[mg + dy - 2:mg + dy + 3, mg + dx - 2:mg + dx + 3].reshape(-1, 3)
                if m.std(0).max() > 2.5 or o.std(0).max() > 2.5:
                    continue
                col.append((dy, np.median(o, 0), np.median(m, 0)))
            # выбросы по вертикали (плашка выделения, картинки): от соседей отличаются больше чем на 4
            for i, (dy, o, m) in enumerate(col):
                nb = [c[2] for c in col[max(0, i - 3):i + 4] if abs(c[0] - dy) <= 40 and c[0] != dy]
                if nb and np.abs(m - np.median(nb, 0)).max() > 4:
                    continue
                pts.setdefault(app, []).append((bx + dx, by + dy, (bx, by, bx + W, by + h), o, m))

result = {}
for app, P in pts.items():
    Bl = srgb_to_lab(np.array([p[3] for p in P]))
    Ml = srgb_to_lab(np.array([p[4] for p in P]))
    Mr = np.array([p[4] for p in P])
    C = np.hypot(Bl[:, 1], Bl[:, 2])
    best = None
    for sig in range(60, 400, 10):
        f = np.array([outside(p[0], p[1], p[2], sig) for p in P])
        A = np.stack([1 - f, f * Bl[:, 0], f, f * C], 1)
        xL = np.linalg.lstsq(A, Ml[:, 0], rcond=None)[0]
        n = len(P)
        Aab = np.zeros((2 * n, 5))
        Aab[:n, 0] = 1 - f; Aab[:n, 2] = f * Bl[:, 1]; Aab[:n, 3] = f
        Aab[n:, 1] = 1 - f; Aab[n:, 2] = f * Bl[:, 2]; Aab[n:, 4] = f
        xab = np.linalg.lstsq(Aab, np.concatenate([Ml[:, 1], Ml[:, 2]]), rcond=None)[0]
        pred = np.stack([A @ xL, Aab[:n] @ xab, Aab[n:] @ xab], 1)
        err = np.abs(lab_to_srgb(pred) - Mr).mean()
        if best is None or err < best[0]:
            best = (err, sig, xL, xab, pred, f)
    err, sig, xL, xab, pred, f = best
    KL, kL, L0, kC = xL
    Ka, Kb, s, a0, b0 = xab
    core = lab_to_srgb(np.array([KL, Ka, Kb]))
    print("%s: n=%d  sigma=%d  err %.2f  core Lab %.1f %.1f %.1f (sRGB %s)  T: kL %.3f L0 %.1f kC %.3f s %.3f a0 %.2f b0 %.2f" %
          (app, len(P), sig, err, KL, Ka, Kb, core.astype(int), kL, L0, kC, s, a0, b0))
    for i in range(0, len(P), max(1, len(P) // 12)):
        print("   x=%4d y=%4d f=%.2f ours-blur %s mac %s fit %s" % (P[i][0], P[i][1], f[i], P[i][3].astype(int), P[i][4].astype(int),
                                                              lab_to_srgb(pred[i]).astype(int)))
    result[app] = dict(sigma=sig, core=[KL, Ka, Kb], T=[kL, L0, s, a0, b0, kC], err=err)
json.dump(result, open(os.path.join(S, "fitedge.json"), "w"), indent=1)

# Сравнение: та же точность без края (f ≡ 1: цвет — только от размытого фона под точкой)
for app, P in pts.items():
    Bl = srgb_to_lab(np.array([p[3] for p in P])); Ml = srgb_to_lab(np.array([p[4] for p in P])); Mr = np.array([p[4] for p in P])
    C = np.hypot(Bl[:, 1], Bl[:, 2]); n = len(P)
    A = np.stack([Bl[:, 0], np.ones(n), C], 1)
    xL = np.linalg.lstsq(A, Ml[:, 0], rcond=None)[0]
    Aab = np.zeros((2 * n, 3)); Aab[:n, 0] = Bl[:, 1]; Aab[:n, 1] = 1; Aab[n:, 0] = Bl[:, 2]; Aab[n:, 2] = 1
    xab = np.linalg.lstsq(Aab, np.concatenate([Ml[:, 1], Ml[:, 2]]), rcond=None)[0]
    pred = np.stack([A @ xL, Aab[:n] @ xab, Aab[n:] @ xab], 1)
    print("%s without edge model: err %.2f  lab [kL, L0, s, a0, b0, kC] = [%.3f, %.1f, %.3f, %.2f, %.2f, %.3f]" %
          (app, np.abs(lab_to_srgb(pred) - Mr).mean(), xL[0], xL[1], xab[0], xab[1], xab[2], xL[2]))
