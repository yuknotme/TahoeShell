# Проверка материала стекла Пункта управления на синих обоях пользователя (rec21-cc-glass.mov, светлое оформление,
# кусок экрана x 1371.., y 0..; плашка «Снимок экрана» сверху — ряды модулей с y = 70). Кадры — ffmpeg-извлечение
# в папке <кадры> (f_00000_*.png — голые обои, f_00080_*.png — Пункт управления открыт).
#   python -I eval-r21.py <кадры> [override.json ...]   — ошибка внутри модулей (без содержимого) для каждого набора
import glob
import json
import os
import subprocess
import sys
import numpy as np
from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "../.."))
EXE = os.path.join(root, "build", "Release", "TahoeShell.exe")
BUILD = os.path.join(root, "build", "compare")
import importlib.util
spec = importlib.util.spec_from_file_location("tct", os.path.join(here, "tune-cc-test.py"))
X0, Y0, DY = 1371, 0, 28


def main():
    d = sys.argv[1]
    bare = Image.open(glob.glob(os.path.join(d, "f_00000_*.png"))[0]).convert("RGB")
    mac = np.asarray(Image.open(glob.glob(os.path.join(d, "f_00080_*.png"))[0]).convert("RGB")).astype(float)
    canvas = Image.new("RGB", (1920, 1080), (128, 128, 128))
    canvas.paste(bare, (X0, Y0))
    canvas.save(os.path.join(BUILD, "r21-bare-screen.png"))
    # модули и содержимое — как на тестовых обоях, ниже на плашку «Снимок экрана»
    tct = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tct)
    mods = [(x, y + DY, w, h, r, e) for x, y, w, h, r, e in tct.cct.MODS]
    content = [(a, b + DY, c, e + DY) for a, b, c, e in tct.CONTENT]
    H, W = mac.shape[:2]
    yy, xx = np.mgrid[0:H, 0:W]
    X, Y = xx + X0 + 0.5, yy + Y0 + 0.5
    mask = np.zeros((H, W), bool)
    for x, y, w, h, r, e in mods:
        qx = np.abs(X - (x + w / 2)) - w / 2 + r
        qy = np.abs(Y - (y + h / 2)) - h / 2 + r
        dd = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        mask |= dd < -2.5
    for a, b, c, e in content:
        mask[max(0, b - Y0):e - Y0, max(0, a - X0):c - X0] = False
    sets = [("текущий", {})] + [(os.path.basename(p), json.load(open(p, encoding="utf-8"))) for p in sys.argv[2:]]
    for name, ov in sets:
        shapes = [{"rect": [x - X0, y - Y0, w, h], "radius": r, "exponent": e} for x, y, w, h, r, e in mods]
        job = {"out": "r21-ours.png", "scale": 1.0, "image": "r21-bare-screen.png", "crop": [X0, Y0, W, H],
               "glass": {"style": "control.light", "shaders": "../../shaders", "shapes": shapes, "override": ov}, "items": []}
        path = os.path.join(BUILD, "r21-job.json")
        json.dump(job, open(path, "w", encoding="utf-8"))
        subprocess.run([EXE, "--specimen", path, "--config", os.path.join(root, "config")], check=True)
        ours = np.asarray(Image.open(os.path.join(BUILD, "r21-ours.png")).convert("RGB")).astype(float)
        dlt = ours[mask] - mac[mask]
        print("%-22s MAE %.2f  смещение RGB %s" % (name, np.abs(dlt).mean(), np.round(dlt.mean(0), 1)))


if __name__ == "__main__":
    main()
