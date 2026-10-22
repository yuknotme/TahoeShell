# Кромка стекла Пункта управления по направлениям: Mac (снимок на тестовых обоях) против нашего рендера.
#   python -I rim-cc-test.py <наш.png>             — яркость внешней полосы 1 px по 8 направлениям
#   python -I rim-cc-test.py grid                  — перебор specular / rimBase / rimPower (рендер через --specimen)
import io
import itertools
import json
import os
import subprocess
import sys
import numpy as np
from PIL import Image, ImageCms
import importlib.util

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "../.."))
spec = importlib.util.spec_from_file_location("cct", os.path.join(here, "mac-cc-test.py"))
cct = importlib.util.module_from_spec(spec); spec.loader.exec_module(cct)
RAW = Image.open(os.path.join(root, "reference/user/mac/test/mac-cc.png"))
PROF = ImageCms.ImageCmsProfile(io.BytesIO(RAW.info["icc_profile"]))
T = ImageCms.buildTransform(ImageCms.createProfile("sRGB"), PROF, "RGB", "RGB")
MAC = np.asarray(RAW.convert("RGB")).astype(float)
NAMES = ["top", "TR", "right", "BR", "bottom", "BL", "left", "TL"]


def luma(a):
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def masks():
    H, W = MAC.shape[:2]
    yy, xx = np.mgrid[0:H, 0:W]
    X, Y = xx + cct.X0 + 0.5, yy + cct.Y0 + 0.5
    out = {k: np.zeros((H, W), bool) for k in NAMES}
    for x, y, w, h, r, e in cct.MODS:
        cx, cy = x + w / 2, y + h / 2
        qx = np.abs(X - cx) - w / 2 + r
        qy = np.abs(Y - cy) - h / 2 + r
        d = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        band = (d > -1.0) & (d <= 0.0)
        corner = (qx > 0) & (qy > 0)
        gx = np.where(corner, np.sign(X - cx) * qx, np.where(qx >= qy, np.sign(X - cx), 0.0))
        gy = np.where(corner, np.sign(Y - cy) * qy, np.where(qy > qx, np.sign(Y - cy), 0.0))
        ang = np.degrees(np.arctan2(gy, gx))
        idx = (np.round((ang + 90) / 45).astype(int)) % 8   # 0 — вверх, по часовой
        for i, k in enumerate(NAMES):
            out[k] |= band & (idx == i)
    return out


M = masks()
MAC_L = luma(MAC)
TARGET = {k: MAC_L[m].mean() for k, m in M.items()}


def measure(path):
    o = luma(np.asarray(ImageCms.applyTransform(Image.open(path).convert("RGB"), T)).astype(float))
    return {k: o[m].mean() for k, m in M.items()}


def report(res):
    return "  ".join("%s %+.0f" % (k, res[k] - TARGET[k]) for k in NAMES)


if __name__ == "__main__":
    if sys.argv[1] != "grid":
        print("Mac:", "  ".join("%s %.0f" % (k, TARGET[k]) for k in NAMES))
        print("мы−Mac:", report(measure(sys.argv[1])))
    else:
        exe = os.path.join(root, "build", "Release", "TahoeShell.exe")
        best = []
        for sp, base, pw in itertools.product((0.32, 0.42, 0.52), (0.14, 0.3, 0.45), (1.5, 0.7, 0.35)):
            j = cct.job(None, "control.light", None)
            j["out"] = "rim-try.png"
            j["glass"]["override"] = {"specular": sp, "rimBase": base, "rimPower": pw}
            path = os.path.join(root, "build", "compare", "rim-job.json")
            json.dump(j, open(path, "w", encoding="utf-8"))
            subprocess.run([exe, "--specimen", path, "--config", os.path.join(root, "config")], check=True)
            res = measure(os.path.join(root, "build", "compare", "rim-try.png"))
            err = np.sqrt(np.mean([(res[k] - TARGET[k]) ** 2 for k in NAMES]))
            best.append((err, sp, base, pw, report(res)))
        best.sort()
        for b in best[:6]:
            print("%.1f  specular %.2f rimBase %.2f rimPower %.2f | %s" % b)
