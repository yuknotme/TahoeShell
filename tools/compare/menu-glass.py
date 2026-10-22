# Стекло меню по кадрам Mac пользователя: размытие — перебором, переход «размытый фон → стекло Mac» в CIELAB
# (L' = s·L + o, a' = k·a + ta, b' = k·b + tb) — наименьшими квадратами по всем кадрам сразу.
#   python -I menu-glass.py <TahoeShell.exe> <menu.dark|menu.light> <кадр с меню> <кадр без меню> [ещё пары…]
# Наше стекло рисует --specimen поверх кадра без меню с «нейтральными» настройками (без налёта, Lab, кромки, тени) —
# это размытый фон, как его видит шейдер. Сравниваются только чистые места стекла: без текста, значков, разделителей
# и в 10 px от краёв (кромка и линза — отдельно).
import json
import os
import subprocess
import sys

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "..", ".."))
exe, style = sys.argv[1], sys.argv[2]
pairs = list(zip(sys.argv[3::2], sys.argv[4::2]))
work = os.path.join(root, "build", "compare")
os.makedirs(work, exist_ok=True)
import re
theme = open(os.path.join(root, "config", "theme.json"), encoding="utf-8").read()  # JSON с комментариями — числа регуляркой
exponent = float(re.search(r'"cornerExponent"\s*:\s*([\d.]+)', theme).group(1))
radius = float(re.search(r'"cornerRadius"\s*:\s*([\d.]+),\s*//\s*\[M\]\s*\n\s*"gap"', theme).group(1))
M = 80  # поле вокруг панели в задании (размытию есть что брать)


def lin(c):
    c = c / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def to_lab(rgb):
    l = lin(rgb.astype(float))
    xyz = l @ np.array([[0.4124, 0.3576, 0.1805], [0.2126, 0.7152, 0.0722], [0.0193, 0.1192, 0.9505]]).T
    xyz /= np.array([0.95047, 1.0, 1.08883])
    f = np.where(xyz > 0.008856, np.cbrt(xyz), xyz * 7.787 + 16 / 116)
    return np.stack([116 * f[:, 1] - 16, 500 * (f[:, 0] - f[:, 1]), 200 * (f[:, 1] - f[:, 2])], axis=1)


def from_lab(lab):
    fy = (lab[:, 0] + 16) / 116
    f = np.stack([fy + lab[:, 1] / 500, fy, fy - lab[:, 2] / 200], axis=1)
    xyz = np.where(f > 0.206893, f ** 3, (f - 16 / 116) / 7.787) * np.array([0.95047, 1.0, 1.08883])
    l = xyz @ np.array([[3.2406, -1.5372, -0.4986], [-0.9689, 1.8758, 0.0415], [0.0557, -0.2040, 1.0570]]).T
    l = np.clip(l, 0, 1)
    return np.where(l <= 0.0031308, l * 12.92, 1.055 * l ** (1 / 2.4) - 0.055) * 255


samples = []
for menu_path, bare_path in pairs:
    m = np.asarray(Image.open(menu_path).convert("RGB")).astype(int)
    b = np.asarray(Image.open(bare_path).convert("RGB")).astype(int)
    d = np.abs(m - b).sum(axis=2) > 60
    rows = np.where(d.sum(axis=1) > 150)[0]
    cols = np.where(d.sum(axis=0) > 150)[0]
    x0, y0, x1, y1 = int(cols.min()), int(rows.min()), int(cols.max()) + 1, int(rows.max()) + 1
    w, h = x1 - x0, y1 - y0
    crop = m[y0:y1, x0:x1].astype(float)
    # Текст и значки: заметно отличаются от медианы окрестности 9×9 (с запасом 2 px)
    med = np.median(sliding_window_view(np.pad(crop, ((4, 4), (4, 4), (0, 0)), mode="edge"), (9, 9), axis=(0, 1)), axis=(-2, -1))
    text = np.abs(crop - med).sum(axis=2) > 18
    text = sliding_window_view(np.pad(text, 2), (5, 5)).any(axis=(-2, -1))
    mask = ~text
    mask[:10, :] = mask[-10:, :] = False
    mask[:, :10] = mask[:, -10:] = False
    samples.append(dict(menu=crop, bare=os.path.abspath(bare_path), rect=(x0, y0, w, h), mask=mask, name=os.path.basename(menu_path)))
    print(f"{os.path.basename(menu_path)}: panel {x0},{y0} {w}x{h}, clean glass {mask.sum()} px", flush=True)


def render(s, override, tag):
    x0, y0, w, h = s["rect"]
    out = f"../../build/compare/mg-{tag}.png"
    job = {"out": out, "scale": 1.0, "image": s["bare"], "crop": [x0 - M, y0 - M, w + 2 * M, h + 2 * M],
           "glass": {"style": style, "shaders": "../../shaders", "override": override,
                     "shapes": [{"rect": [M, M, w, h], "radius": radius, "exponent": exponent}]}, "items": []}
    p = os.path.join(here, "menu-glass-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", os.path.join(root, "config")], check=True, capture_output=True)
    img = np.asarray(Image.open(os.path.join(here, out)).convert("RGB")).astype(float)
    return img[M:M + h, M:M + w]


NEUTRAL = {"tint": [0, 0, 0, 0], "saturation": 1.0, "brightness": 0.0, "adaptAmount": 0.0, "adaptAmountDark": 0.0, "lift": 0.0,
           "vibrance": 0.0, "clarity": 0.0, "specular": 0.0, "rim": 0.0, "innerLine": 0.0, "outline": [0, 0, 0, 0],
           "shadowOpacity": 0.0, "lab": [0, 0, 1, 0, 0]}


def fit(blur):
    bg, mac = [], []
    for i, s in enumerate(samples):
        img = render(s, dict(NEUTRAL, blur=blur), f"{i}")
        bg.append(img[s["mask"]])
        mac.append(s["menu"][s["mask"]])
    bg, mac = np.concatenate(bg), np.concatenate(mac)
    lb, lm = to_lab(bg), to_lab(mac)
    A = np.stack([lb[:, 0], np.ones(len(lb))], axis=1)
    so = np.linalg.lstsq(A, lm[:, 0], rcond=None)[0]
    n = len(lb)
    B = np.zeros((2 * n, 3))
    B[:n, 0], B[:n, 1] = lb[:, 1], 1
    B[n:, 0], B[n:, 2] = lb[:, 2], 1
    kt = np.linalg.lstsq(B, np.concatenate([lm[:, 1], lm[:, 2]]), rcond=None)[0]
    pred = np.stack([lb[:, 0] * so[0] + so[1], lb[:, 1] * kt[0] + kt[1], lb[:, 2] * kt[0] + kt[2]], axis=1)
    err = np.sqrt(((from_lab(pred) - mac) ** 2).mean())
    lab = [round(float(so[0]), 3), round(float(so[1]), 2), round(float(kt[0]), 3), round(float(kt[1]), 2), round(float(kt[2]), 2)]
    # Модель шейдера без Lab: насыщенность S, затем налёт цвета T с долей α (в sRGB, как в glass.hlsl):
    # c = (1−α)·(luma + S·(bg − luma)) + α·T = A·luma + B·bg + C — общие A и B, C по каналам
    luma = bg @ np.array([0.2126, 0.7152, 0.0722])
    rows = []
    for ch in range(3):
        r = np.zeros((n, 5))
        r[:, 0], r[:, 1], r[:, 2 + ch] = luma, bg[:, ch], 1
        rows.append(r)
    X = np.concatenate(rows)
    coef = np.linalg.lstsq(X, np.concatenate([mac[:, 0], mac[:, 1], mac[:, 2]]), rcond=None)[0]
    predT = np.stack([luma * coef[0] + bg[:, ch] * coef[1] + coef[2 + ch] for ch in range(3)], axis=1)
    errT = np.sqrt(((np.clip(predT, 0, 255) - mac) ** 2).mean())
    alpha = 1 - (coef[0] + coef[1])
    sat = coef[1] / max(coef[0] + coef[1], 1e-6)
    tint = [round(float(c / max(alpha, 1e-6) / 255), 3) for c in coef[2:]] + [round(float(alpha), 3)]
    # Lab со светлотой от насыщенности фона: L' = s·L + q·C + o (насыщенный фон просвечивает ярче), a/b — как выше
    C = np.hypot(lb[:, 1], lb[:, 2])
    A3 = np.stack([lb[:, 0], C, np.ones(n)], axis=1)
    sqo = np.linalg.lstsq(A3, lm[:, 0], rcond=None)[0]
    pred3 = np.stack([A3 @ sqo, pred[:, 1], pred[:, 2]], axis=1)
    err3 = np.sqrt(((from_lab(pred3) - mac) ** 2).mean())
    print(f"        Lab+C: rms {err3:5.2f}  L' = {sqo[0]:.3f}·L + {sqo[1]:.3f}·C + {sqo[2]:.2f}", flush=True)
    return err, lab, errT, round(float(sat), 3), tint


if os.environ.get("EVAL"):
    # Проверка готовых наборов: EVAL='[{"blur": 24, "lab": [...]}, ...]' — ошибка на каждой паре и в среднем
    for k, ov in enumerate(json.loads(os.environ["EVAL"])):
        errs = []
        for i, s in enumerate(samples):
            img = render(s, dict(NEUTRAL, **ov), f"e{k}-{i}")
            e = np.sqrt(((img[s["mask"]] - s["menu"][s["mask"]]) ** 2).mean())
            errs.append(e)
            med_m = np.median(s["menu"][s["mask"]], axis=0).round().astype(int)
            med_o = np.median(img[s["mask"]], axis=0).round().astype(int)
            print(f"  {k} {s['name']}: rms {e:5.2f}  median Mac {med_m}  ours {med_o}")
        print(f"{k} {json.dumps(ov)}: mean rms {np.mean(errs):.2f}", flush=True)
    sys.exit(0)

if os.environ.get("CURVE"):
    # Как светлота и хрома стекла Mac зависят от размытого фона (по корзинам светлоты фона), размытие CURVE pt
    bg, mac = [], []
    for i, s in enumerate(samples):
        img = render(s, dict(NEUTRAL, blur=float(os.environ["CURVE"])), f"c{i}")
        bg.append(img[s["mask"]])
        mac.append(s["menu"][s["mask"]])
    lb, lm = to_lab(np.concatenate(bg)), to_lab(np.concatenate(mac))
    for lo in range(0, 100, 4):
        sel = (lb[:, 0] >= lo) & (lb[:, 0] < lo + 4)
        if sel.sum() < 200:
            continue
        cb, cm = np.hypot(lb[sel, 1], lb[sel, 2]), np.hypot(lm[sel, 1], lm[sel, 2])
        print(f"  bg L {lo:3}-{lo + 4:3}: Mac L {np.median(lm[sel, 0]):5.1f}   chroma bg {np.median(cb):5.1f} Mac {np.median(cm):5.1f}   n={sel.sum()}")
    sys.exit(0)

best = bestT = None
for blur in [8, 12, 16, 20, 24, 28, 32, 40, 48]:
    err, lab, errT, sat, tint = fit(blur)
    print(f"blur {blur:3}: Lab rms {err:5.2f} {lab}   tint rms {errT:5.2f} saturation {sat} tint {tint}", flush=True)
    if best is None or err < best[0]:
        best = (err, blur, lab)
    if bestT is None or errT < bestT[0]:
        bestT = (errT, blur, sat, tint)
print("best Lab ", best)
print("best tint", bestT)
# Проверка: шейдер с найденными числами против кадров Mac
use_tint = bestT[0] < best[0]
for i, s in enumerate(samples):
    if use_tint:
        img = render(s, dict(NEUTRAL, blur=bestT[1], saturation=bestT[2], tint=bestT[3]), f"check{i}")
    else:
        img = render(s, dict(NEUTRAL, blur=best[1], lab=best[2]), f"check{i}")
    e = np.sqrt(((img[s["mask"]] - s["menu"][s["mask"]]) ** 2).mean())
    med_m = np.median(s["menu"][s["mask"]], axis=0).round().astype(int)
    med_o = np.median(img[s["mask"]], axis=0).round().astype(int)
    print(f"  {s['name']}: shader rms {e:5.2f}  median Mac {med_m}  ours {med_o}")
