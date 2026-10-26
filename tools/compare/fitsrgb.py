# fitsrgb.py [snap|fit|stand] — стекло окна «Системных настроек» в sRGB, как у macOS: материал считается в sRGB, на
# монитор — пересчитанным в его профиль (config/display-WAM2700.icc). Снимки Mac — в цветах монитора: цели подбора —
# они же, переведённые обратно в sRGB; ошибки — в цветах монитора.
#   snap  — обои для своих снимков (снимки пользователя → sRGB, под окном — зеркально), папка настроек со стеклом-
#           тождеством и наши снимки в местах окон Mac (build/compare/settings-srgb)
#   fit   — фон окна (Lab от среднего цвета обоев под окном в линейном свете), колонка (за фоном окна), боковая панель
#           (гауссово размытие области с залитым окном, потом Lab-материал), кромка панели (во сколько раз ярче стекла)
#   stand — наше окно с текущими настройками в тех же местах и сравнение областей с Mac
# Нужны numpy и Pillow; основной TahoeShell — остановлен (stop.ps1).
import json, os, re, shutil, struct, subprocess, sys
from math import erf, sqrt

import numpy as np
from PIL import Image

sys.stdout.reconfigure(encoding='utf-8')  # вывод по-русски и в консоли с кодовой страницей Windows
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
EXE = os.path.join(ROOT, r'build\Release\TahoeShell.exe')
PNG = os.path.join(ROOT, r'reference\user\mac\settings\png')
WALL = os.path.join(ROOT, r'reference\user\mac\test\settings-corners.png')
OUT = os.path.join(ROOT, r'build\compare\settings-srgb')
W = 845  # ширина окна
# имя, снимок Mac, обои (None — со снимка), --at (x, y, высота), окно на снимке Mac (x, y), оформление, в фокусе.
# Снимки пользователя (окно над его обоями, 1 pt = 1 px) кладутся в (300, 100) экрана 1920×1080
CASES = [
    ('c-00.22.47', 'c-00.22.47.png', WALL, (20, 43, 646), (20, 43), 'dark', True),
    ('c-00.24.43', 'c-00.24.43.png', WALL, (27, 30, 959), (27, 30), 'dark', True),
    ('c-00.25.27', 'c-00.25.27.png', WALL, (559, 30, 959), (559, 30), 'dark', True),
    ('c-00.25.42', 'c-00.25.42.png', WALL, (1059, 30, 959), (1059, 30), 'dark', True),
    ('monterey', 'user-monterey.png', None, (316, 113, 862), (16, 13), 'dark', True),
    ('tahoe-day', 'user-tahoe-day.png', None, (315, 118, 862), (15, 18), 'dark', True),
    ('yellow-rays', 'user-yellow-rays.png', None, (522, 118, 862), (222, 18), 'dark', True),
    ('c-00.23.30', 'c-00.23.30.png', WALL, (18, 41, 647), (18, 41), 'light', True),
    ('c-00.24.53', 'c-00.24.53.png', WALL, (26, 30, 959), (26, 30), 'light', True),
    ('c-00.23.18', 'c-00.23.18.png', WALL, (18, 41, 647), (18, 41), 'dark', False),
    ('c-00.24.38', 'c-00.24.38.png', WALL, (27, 30, 959), (27, 30), 'dark', False),
]
os.makedirs(OUT, exist_ok=True)

# --- цвет: sRGB ↔ Lab, sRGB ↔ цвета монитора (матрица и гамма из профиля, как DisplayTransform в ColorProfile.cpp) ---
M709 = np.array([[0.4124564, 0.3575761, 0.1804375], [0.2126729, 0.7151522, 0.0721750], [0.0193339, 0.1191920, 0.9503041]])
WP = np.array([0.95047, 1.0, 1.08883])


def lin(c):
    c = np.asarray(c, float) / 255
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def enc(c):
    c = np.clip(c, 0, 1)
    return 255 * np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055)


def lab(rgb):
    xyz = lin(rgb) @ M709.T / WP
    f = np.where(xyz > 216 / 24389, np.cbrt(xyz), (24389 / 27 * xyz + 16) / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)


def unlab(L):
    L = np.asarray(L, float)
    fy = (L[..., 0] + 16) / 116
    f = np.stack([fy + L[..., 1] / 500, fy, fy - L[..., 2] / 200], -1)
    return enc((np.where(f ** 3 > 216 / 24389, f ** 3, (116 * f - 16) / (24389 / 27)) * WP) @ np.linalg.inv(M709).T)


def display_profile():
    d = open(os.path.join(ROOT, r'config\display-WAM2700.icc'), 'rb').read()
    tags = {}
    for i in range(struct.unpack('>I', d[128:132])[0]):
        sig, off, size = struct.unpack('>4sII', d[132 + 12 * i:144 + 12 * i])
        tags[sig.decode('latin1')] = off
    M = np.array([[struct.unpack('>i', d[tags[t] + 8 + 4 * r:tags[t] + 12 + 4 * r])[0] / 65536 for t in ('rXYZ', 'gXYZ', 'bXYZ')]
                  for r in range(3)])
    gam = np.array([struct.unpack('>H', d[tags[t] + 12:tags[t] + 14])[0] / 256 for t in ('rTRC', 'gTRC', 'bTRC')])
    S = np.array([[0.4360747, 0.3850649, 0.1430804], [0.2225045, 0.7168786, 0.0606169], [0.0139322, 0.0971045, 0.7141733]])
    return np.linalg.inv(M) @ S, gam


S2D, GAM = display_profile()


def to_display(rgb):
    return 255 * np.clip(lin(rgb) @ S2D.T, 0, 1) ** (1 / GAM)


def from_display(rgb):
    return enc(((np.asarray(rgb, float) / 255) ** GAM) @ np.linalg.inv(S2D).T)


def load(p):
    return np.asarray(Image.open(p).convert('RGB')).astype(float)


def wall_of(case):
    name, macp, wall, at, org, app, act = case
    return wall or os.path.join(OUT, 'bg-%s.png' % name)


def user_backdrop(case):
    # Обои под окном Mac не видны: снимок → sRGB (как эти обои показал бы Windows), под окном — зеркально полосы слева и
    # справа от окна, за краями снимка — зеркально; снимок — в (300, 100) экрана 1920×1080
    name, macp, wall, at, (ox, oy), app, act = case
    src = from_display(load(os.path.join(PNG, macp)))
    h, w = src.shape[:2]
    wl, wt, wr, wb = ox - 1, oy - 1, ox + W + 1, oy + at[2] + 1
    Y, X = np.mgrid[0:1080, 0:1920]
    cx, cy = np.abs(X - (at[0] - ox)), np.abs(Y - (at[1] - oy))
    cx = np.where(cx >= w, 2 * w - 2 - cx, cx).clip(0, w - 1)
    cy = np.where(cy >= h, 2 * h - 2 - cy, cy).clip(0, h - 1)
    inside = (cx >= wl) & (cx < wr) & (cy >= wt) & (cy < wb)
    mid = (wl + wr) // 2
    lx = wl - 1 - (cx - wl) % max(1, wl)
    rx = wr + (wr - 1 - cx) % max(1, w - wr)
    nx = np.where(cx < mid, lx, rx).clip(0, w - 1)
    ny = np.where(cy < (wt + wb) // 2, max(0, wt - 1), min(h - 1, wb))
    nin = (nx >= wl) & (nx < wr)
    cx = np.where(inside, nx, cx)
    cy = np.where(inside & nin, ny, cy)
    Image.fromarray(np.clip(np.round(src[cy, cx]), 0, 255).astype(np.uint8)).save(wall_of(case))


def snapshot(case, cfg, out):
    name, macp, wall, at, org, app, act = case
    args = [EXE, '--app', 'settings', '--config', cfg, '--shaders', os.path.join(ROOT, 'shaders'), '--pane', 'wallpaper', '--backdrop',
            wall_of(case), '--appearance', app, '--at', '%d,%d,%d' % at, '--snapshot', out, '--exit-after']
    if not act:
        args.append('--inactive')
    subprocess.run(args, timeout=120)


mode = sys.argv[1] if len(sys.argv) > 1 else 'fit'
if mode == 'snap':
    for c in CASES:
        if c[2] is None:
            user_backdrop(c)
    # стекло колонки и панели — тождество (только размытие); без пересчёта в профиль; колонка не идёт за фоном окна
    cfg = os.path.join(OUT, 'cfg-identity')
    if os.path.exists(cfg):
        shutil.rmtree(cfg)
    shutil.copytree(os.path.join(ROOT, 'config'), cfg)
    p = os.path.join(cfg, 'theme.json')
    s = open(p, encoding='utf-8').read()
    a, b = s.index('"prefsColumn": {'), s.index('"menu": {')
    part = re.sub(r'"lab": \[[^\]]*\]', '"lab": [1, 0, 1, 0, 0, 0]', s[a:b])
    part = re.sub(r'"rim": [0-9.]+', '"rim": 0', part)
    s = s[:a] + part + s[b:]
    s = re.sub(r'"colorProfiles": \{[^}]*\}', '"colorProfiles": {}', s).replace('"columnFollowsWindow": 1', '"columnFollowsWindow": 0')
    open(p, 'w', encoding='utf-8', newline='\n').write(s)
    for c in CASES:
        snapshot(c, cfg, os.path.join(OUT, 'id-%s.png' % c[0]))
        print('snap', c[0], flush=True)
    sys.exit(0)

if mode == 'stand':
    REG = [('winTop', 500, 4, 300, 8), ('col', 2, 60, 3, 400), ('sbEdge', 12, 300, 5, 200), ('sbMid', 225, 300, 25, 120),
           ('sbTop', 225, 12, 25, 6), ('rimL', 8, 200, 1, 300), ('rimT', 100, 8, 100, 1), ('rimR', 259, 60, 1, 30), ('winRim', 0, 200, 1, 300)]
    tot = []
    for c in CASES:
        name, macp, wall, at, (ox, oy), app, act = c
        out = os.path.join(OUT, 'now-%s.png' % name)
        snapshot(c, os.path.join(ROOT, 'config'), out)
        mac, ours = load(os.path.join(PNG, macp)), load(out)
        print('== %s %s%s' % (name, app, '' if act else ' (не в фокусе)'))
        for r, x, y, w, h in REG:
            m = np.median(mac[oy + y:oy + y + h, ox + x:ox + x + w].reshape(-1, 3), 0)
            o = np.median(ours[118 + y:118 + y + h, 118 + x:118 + x + w].reshape(-1, 3), 0)
            tot.append(np.abs(o - m).mean())
            print('   %-7s Mac %-15s наше %-15s %s' % (r, np.round(m).astype(int), np.round(o).astype(int), np.round(o - m).astype(int)))
    print('средняя разница %.2f' % np.mean(tot))
    sys.exit(0)

# --- fit: точки боковой панели и колонки (как прежде fitedge.py) ---
SIDE_X = list(range(14, 106, 8)) + list(range(110, 246, 15))
pts = {'side': {}, 'col': {}}
data = {}
for c in CASES:
    name, macp, wall, at, (bx, by), app, act = c
    if not act:
        continue
    mac, ours, h = load(os.path.join(PNG, macp)), load(os.path.join(OUT, 'id-%s.png' % name)), at[2]
    data[name] = (mac, bx, by, h, at, app, wall_of(c))
    for part, xs in (('side', SIDE_X), ('col', [3, 4])):
        for dx in xs:
            col = []
            for dy in range(40 if part == 'col' else 14, h - (40 if part == 'col' else 14), 8):
                m = mac[by + dy - 2:by + dy + 3, bx + dx - 2:bx + dx + 3].reshape(-1, 3)
                o = ours[118 + dy - 2:118 + dy + 3, 118 + dx - 2:118 + dx + 3].reshape(-1, 3)
                if m.std(0).max() <= 2.5 and o.std(0).max() <= 2.5:
                    col.append((dy, np.median(o, 0), np.median(m, 0)))
            for i, (dy, o, m) in enumerate(col):
                nb = [q[2] for q in col[max(0, i - 3):i + 4] if abs(q[0] - dy) <= 40 and q[0] != dy]
                if nb and np.abs(m - np.median(nb, 0)).max() > 4:
                    continue
                # без плашки выбранного пункта (синяя — у нас и у Mac в разных местах)
                if part == 'side' and (m[2] - m[0] >= 80 or o[2] - o[0] >= 80):
                    continue
                pts[part].setdefault(app, []).append((at[0] + dx, at[1] + dy, o, m, name))


def report(title, P, pr, extra=''):
    shown, Mr = to_display(unlab(pr)), np.array([p[3] for p in P])
    print('%s: ошибка %.2f %s' % (title, np.abs(shown - Mr).mean(), extra))
    for nm in sorted(set(p[4] for p in P)):
        idx = [i for i, p in enumerate(P) if p[4] == nm]
        print('   %-11s n=%4d ошибка %.2f  Mac %s модель %s' % (nm, len(idx), np.abs(shown[idx] - Mr[idx]).mean(), np.round(Mr[idx].mean(0), 1),
                                                           np.round(shown[idx].mean(0), 1)))


def affine(Xl, Mt):
    n = len(Xl)
    C = np.hypot(Xl[:, 1], Xl[:, 2])
    A = np.stack([Xl[:, 0], np.ones(n), C], 1)
    xL = np.linalg.lstsq(A, Mt[:, 0], rcond=None)[0]
    Aab = np.zeros((2 * n, 3)); Aab[:n, 0] = Xl[:, 1]; Aab[:n, 1] = 1; Aab[n:, 0] = Xl[:, 2]; Aab[n:, 2] = 1
    xab = np.linalg.lstsq(Aab, np.concatenate([Mt[:, 1], Mt[:, 2]]), rcond=None)[0]
    return np.stack([A @ xL, Aab[:n] @ xab, Aab[n:] @ xab], 1), [xL[0], xL[1], xab[0], xab[1], xab[2], xL[2]]


# 1) фон окна (тёмное): Lab от среднего цвета обоев под окном в линейном свете
wb = []
for name, (mac, bx, by, h, at, app, wall) in data.items():
    if app == 'dark':
        under = load(wall)[at[1]:at[1] + h, at[0]:at[0] + W].reshape(-1, 3)
        wb.append((name, enc(lin(under).mean(0)), np.median(mac[by + 4:by + 12, bx + 500:bx + 800].reshape(-1, 3), 0)))
WL, T = lab(np.array([w[1] for w in wb])), lab(from_display(np.array([w[2] for w in wb])))
n = len(wb)
(L0, kL), *_ = np.linalg.lstsq(np.stack([np.ones(n), WL[:, 0]], 1), T[:, 0], rcond=None)
Aab = np.zeros((2 * n, 3)); Aab[:n, 0] = WL[:, 1]; Aab[:n, 1] = 1; Aab[n:, 0] = WL[:, 2]; Aab[n:, 2] = 1
(ka, a0, b0), *_ = np.linalg.lstsq(Aab, np.concatenate([T[:, 1], T[:, 2]]), rcond=None)
winLab = {w[0]: np.array([L0 + kL * WL[i, 0], ka * WL[i, 1] + a0, ka * WL[i, 2] + b0]) for i, w in enumerate(wb)}
avgLab = {w[0]: WL[i] for i, w in enumerate(wb)}
pred = to_display(unlab(np.array([winLab[w[0]] for w in wb])))
print('ФОН ОКНА (glass.prefsWindow.dark): "lab": [%.4f, %.2f, %.4f, %.2f, %.2f, 0]  ошибка %.2f' % (kL, L0, ka, a0, b0,
                                                                                               np.abs(pred - np.array([w[2] for w in wb])).mean()))

# 2) колонка: тёмное — за фоном окна (сдвиги от него), светлое — Lab-материал размытых обоев
for app, P in pts['col'].items():
    Bl, Mt = lab(np.array([p[2] for p in P])), lab(from_display(np.array([p[3] for p in P])))
    if app == 'dark':
        Wl, Al = np.array([winLab[p[4]] for p in P]), np.array([avgLab[p[4]] for p in P])
        C = np.hypot(Bl[:, 1], Bl[:, 2])
        A = np.stack([Bl[:, 0] - Al[:, 0], C], 1)
        kk = np.linalg.lstsq(A, Mt[:, 0] - Wl[:, 0], rcond=None)[0]
        d = np.concatenate([Bl[:, 1] - Al[:, 1], Bl[:, 2] - Al[:, 2]])[:, None]
        s2 = np.linalg.lstsq(d, np.concatenate([Mt[:, 1] - Wl[:, 1], Mt[:, 2] - Wl[:, 2]]), rcond=None)[0][0]
        pr = np.stack([Wl[:, 0] + A @ kk, Wl[:, 1] + s2 * (Bl[:, 1] - Al[:, 1]), Wl[:, 2] + s2 * (Bl[:, 2] - Al[:, 2])], 1)
        report('КОЛОНКА dark (за фоном окна)', P, pr, '"lab": [%.4f, 0, %.4f, 0, 0, %.4f]' % (kk[0], s2, kk[1]))
    else:
        pr, x = affine(Bl, Mt)
        report('КОЛОНКА %s' % app, P, pr, '"lab": [%.4f, %.2f, %.4f, %.2f, %.2f, %.4f]' % tuple(x))

# 3) боковая панель: X = гауссово размытие области окна (поле 118 px, дальше — продолжение края) с окном, залитым его
# фоном (светлое — белым); цвет = Lab-материал от X. Размытие — на уменьшенной вчетверо картинке
DS, MARGIN = 4, 118


def gauss_blur(img, sig):
    r = int(3 * sig) + 1
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sig) ** 2)
    k /= k.sum()
    p = np.pad(img, ((r, r), (r, r), (0, 0)), mode='edge')
    p = np.apply_along_axis(lambda v: np.convolve(v, k, mode='valid'), 0, p)
    return np.apply_along_axis(lambda v: np.convolve(v, k, mode='valid'), 1, p)


xcache = {}


def xfield(name, sig):
    if (name, sig) not in xcache:
        mac, bx, by, h, at, app, wall = data[name]
        Wimg = load(wall)
        x0, y0 = at[0] - MARGIN, at[1] - MARGIN
        ys = np.clip(np.arange(y0, at[1] + h + MARGIN), 0, Wimg.shape[0] - 1)
        xs = np.clip(np.arange(x0, at[0] + W + MARGIN), 0, Wimg.shape[1] - 1)
        reg = Wimg[ys][:, xs].copy()
        reg[MARGIN:MARGIN + h, MARGIN:MARGIN + W] = unlab(winLab[name]) if app == 'dark' else 255.0
        small = np.asarray(Image.fromarray(np.clip(reg, 0, 255).astype(np.uint8)).resize((reg.shape[1] // DS, reg.shape[0] // DS), Image.BOX))
        xcache[(name, sig)] = (gauss_blur(small.astype(float), sig / DS), x0, y0)
    return xcache[(name, sig)]


for app, P in pts['side'].items():
    Mt = lab(from_display(np.array([p[3] for p in P])))
    best = None
    for sig in (100, 120, 140, 170, 200, 250):
        X = []
        for p in P:
            F, x0, y0 = xfield(p[4], sig)
            X.append(F[min(max(int((p[1] - y0) / DS), 0), F.shape[0] - 1), min(max(int((p[0] - x0) / DS), 0), F.shape[1] - 1)])
        pr, x = affine(lab(np.array(X)), Mt)
        err = np.abs(to_display(unlab(pr)) - np.array([p[3] for p in P])).mean()
        if best is None or err < best[0]:
            best = (err, sig, pr, x)
    err, sig, pr, x = best
    report('БОКОВАЯ ПАНЕЛЬ %s, "blur": %d' % (app, sig), P, pr, '"lab": [%.4f, %.2f, %.4f, %.2f, %.2f, %.4f]' % tuple(x))

# 4) кромка панели (тёмное): во сколько раз она ярче стекла рядом — в sRGB, по светлоте
W709 = np.array([0.2126, 0.7152, 0.0722])
g = []
for name, (mac, bx, by, h, at, app, wall) in data.items():
    if app != 'dark':
        continue
    for wy in range(40, h - 40, 6):
        for rim, inn in ((mac[by + wy, bx + 8], mac[by + wy, bx + 9]), (mac[by + wy, bx + 259], mac[by + wy, bx + 258])):
            r, i = from_display(rim), from_display(inn)
            if 8 < W709 @ i < 120 and W709 @ r < 250:
                g.append((W709 @ r) / (W709 @ i))
print('КРОМКА: ярче стекла рядом в %.2f раза (медиана; 10–90 %%: %.2f–%.2f) → "rimPlus": %.2f' %
      (np.median(g), np.percentile(g, 10), np.percentile(g, 90), np.median(g) - 1))
