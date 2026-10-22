# Подбор стекла окна галереи («Изменить элементы управления») по кадру Mac пользователя.
#   python -I gallery-glass.py <TahoeShell.exe> [blur ...]
# Рисует стекло окна поверх обоев Mac (кадр до открытия галереи) с разными параметрами (--specimen, glass.override)
# и сравнивает с кадром пустой галереи (поиск без результатов): средняя ошибка по каналам в боковой панели и справа.
import json, os, subprocess, sys, itertools
import numpy as np
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "..", ".."))
exe = sys.argv[1]
ref = np.asarray(Image.open(os.path.join(root, "reference/user/mac/gallery-empty.png")).convert("RGB")).astype(float)
cx, cy = 585, 40                      # кусок кадра в задании
ref = ref[cy:cy + 912, cx:cx + 750]
side = (slice(110 - cy, 860 - cy), slice(600 - cx, 820 - cx))
cont = (slice(60 - cy, 860 - cy), slice(850 - cx, 1300 - cx))

def render(override, out):
    j = {"out": out, "scale": 1.0, "image": "../../reference/user/mac/gallery-wall.png", "crop": [cx, cy, 750, 912],
         "glass": {"style": "window.light", "shaders": "../../shaders", "override": override,
                   "shapes": [{"rect": [6.5, 5.5, 736, 900], "radius": 26, "exponent": 2.6}]}, "items": []}
    p = os.path.join(here, "gallery-tune-job.json")
    json.dump(j, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", os.path.join(root, "config")], check=True)
    return np.asarray(Image.open(os.path.join(here, out)).convert("RGB")).astype(float)

def err(img, area):
    d = img[area] - ref[area]
    return np.sqrt((d ** 2).mean()), d.reshape(-1, 3).mean(axis=0)

blurs = [float(b) for b in sys.argv[2:]] or [60, 90, 120]
best = None
for blur, ls, lo, ch in itertools.product(blurs, [0.30, 0.41], [54, 58], [0.62, 0.74]):
    ov = {"blur": blur, "lab": [ls, lo, ch, 1.4, -0.9]}
    img = render(ov, "../../build/compare/gallery-tune.png")
    es, ms = err(img, side)
    ec, mc = err(img, cont)
    tot = (es + ec) / 2
    print(f"blur {blur:5.0f} lab {ls:.2f} {lo:4.0f} {ch:.2f}: side {es:5.1f} {np.round(ms,1)}  content {ec:5.1f} {np.round(mc,1)}  = {tot:.2f}", flush=True)
    if best is None or tot < best[0]: best = (tot, ov)
print("best", best)
