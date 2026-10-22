# Меню рабочего стола: наше против кадра Mac (rec17/rec18) на тех же обоях.
#   python -I desktop-menu.py <TahoeShell.exe> <кадр Mac с меню> <кадр Mac без меню> <dark|light> <выход.png> [bg|folder|sort]
# Кадр без меню — фон (--backdrop) в 1920×1080 со смещением OX, OY (края продлены). Где меню Mac — по разнице кадров;
# наше открывается левым верхним углом туда же (--desktop-menu). Снимок нашего меню (-menu.png и место -menu.txt)
# ложится на фон, и оба режутся одним прямоугольником. Выход: «Mac | наше» ×2, в консоли — размеры и цвета стекла.
# Перед запуском закрыть TahoeShell (второй экземпляр не стартует).
import os
import subprocess
import sys

import numpy as np
from PIL import Image

OX, OY = 600, 60
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "..", ".."))
exe, mac_menu, mac_bare, appearance, out = sys.argv[1:6]
kind = sys.argv[6] if len(sys.argv) > 6 else "bg"
work = os.path.join(root, "build", "compare")
os.makedirs(work, exist_ok=True)

menu = np.asarray(Image.open(mac_menu).convert("RGB")).astype(int)
bare = np.asarray(Image.open(mac_bare).convert("RGB")).astype(int)
# Панель Mac — по тёмному контуру (порог 60 отсекает мягкую тень); наше стекло — на 1 px внутри контура, как у Mac
diff = np.abs(menu - bare).sum(axis=2) > 60
rows = np.where(diff.sum(axis=1) > 150)[0]
cols = np.where(diff.sum(axis=0) > 150)[0]
x0, y0, x1, y1 = int(cols.min()), int(rows.min()), int(cols.max()) + 1, int(rows.max()) + 1
print(f"Mac menu: {x0},{y0} {x1 - x0}x{y1 - y0} (with the outline)")

h, w = bare.shape[:2]
if (w, h) == (1920, 1080):  # запись во весь экран — кадр и есть фон, без сдвига
    OX = OY = 0
canvas = np.pad(bare, ((OY, 1080 - OY - h), (OX, 1920 - OX - w), (0, 0)), mode="edge").astype(np.uint8)
bg_path = os.path.join(work, f"dm-bg-{appearance}.png")
Image.fromarray(canvas).save(bg_path)
snap = os.path.join(work, f"dm-ours-{appearance}-{kind}.png")
for f in (snap[:-4] + "-menu.png", snap[:-4] + "-menu.txt"):
    if os.path.exists(f):
        os.remove(f)
subprocess.run([exe, "--child", "--config", os.path.join(root, "config"), "--shaders", os.path.join(root, "shaders"), "--snapshot", snap,
                "--backdrop", bg_path, "--appearance", appearance, "--desktop-menu", f"{OX + x0 + 1},{OY + y0 + 1},{kind}", "--exit-after"],
               check=True, timeout=90)

ours = np.asarray(Image.open(snap[:-4] + "-menu.png").convert("RGB"))
rect = [int(v) for v in open(snap[:-4] + "-menu.txt").read().split("\n")[0].split()[1:]]
l, t, r, b = rect
m = (ours.shape[1] - (r - l)) // 2
print(f"ours menu: {l - OX},{t - OY} {r - l}x{b - t} glass, {r - l + 2}x{b - t + 2} with the outline (margin {m})")
comp = canvas.copy()
comp[t - m:t - m + ours.shape[0], l - m:l - m + ours.shape[1]] = ours
# Наш снимок в координатах кадра Mac — для menu-layout.py (рядом с кадром без меню)
Image.fromarray(comp[OY:OY + h, OX:OX + w]).save(os.path.join(work, f"dm-comp-{appearance}-{kind}.png"))

pad = 24
mac_crop = menu[y0 - pad:y1 + pad, x0 - pad:x1 + pad].astype(np.uint8)
our_crop = comp[OY + y0 - pad:OY + y1 + pad, OX + x0 - pad:OX + x1 + pad]
both = np.concatenate([mac_crop, np.full((mac_crop.shape[0], 8, 3), 255, np.uint8), our_crop], axis=1)
Image.fromarray(both).resize((both.shape[1] * 2, both.shape[0] * 2), Image.NEAREST).save(out)


def glass(img, ox, oy, ww, hh):
    # Медиана по полосам без текста: правая четверть панели (там только шевроны) — сверху и снизу
    strip = img[oy + 10:oy + hh - 10, ox + int(ww * 0.72):ox + ww - 8].reshape(-1, 3)
    return np.median(strip, axis=0).round().astype(int)


print("glass median  Mac", glass(menu, x0, y0, x1 - x0, y1 - y0), " ours", glass(comp, l, t, r - l, b - t))
print("wallpaper     under Mac", np.median(bare[y0 + 10:y1 - 10, x0 + int((x1 - x0) * 0.72):x1 - 8].reshape(-1, 3), axis=0).round().astype(int))
