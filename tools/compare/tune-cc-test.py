# Подбор материала стекла Пункта управления сразу по двум эталонам Mac:
#   * тестовые обои (reference/user/mac/test/mac-cc.png, mac-cc-test.py) — внутри модулей без содержимого,
#     в цветах экрана Mac (наш рендер переводится из sRGB в профиль из снимка);
#   * оранжевые обои пользователя (mac-cc.py: cc-crop-3.4s.png поверх clean-2.0s.png) — «внутри».
#   python -I tune-cc-test.py eval [override.json]     — ошибки при текущем стиле (и поправках)
#   python -I tune-cc-test.py tune <выход.json> [итераций] — Нелдер — Мид по тинту, насыщенности и адаптивности
import io
import json
import os
import subprocess
import sys
import numpy as np
from PIL import Image, ImageCms

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "../.."))
EXE = os.path.join(root, "build", "Release", "TahoeShell.exe")
BUILD = os.path.join(root, "build", "compare")
sys.path.insert(0, here)
import importlib.util


def _mod(name, file):
    spec = importlib.util.spec_from_file_location(name, os.path.join(here, file))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


cct = _mod("cct", "mac-cc-test.py")
mcc = _mod("mcc", "mac-cc.py")

MAC_RAW = Image.open(os.path.join(root, "reference/user/mac/test/mac-cc.png"))
PROF = ImageCms.ImageCmsProfile(io.BytesIO(MAC_RAW.info["icc_profile"]))
TO_DISPLAY = ImageCms.buildTransform(ImageCms.createProfile("sRGB"), PROF, "RGB", "RGB")
MAC = np.asarray(MAC_RAW.convert("RGB")).astype(float)

# Содержимое модулей Mac (значки, подписи, полосы) — экранные прямоугольники x0, y0, x1, y1: туда не смотрим
CONTENT = [(1610, 53, 1652, 95), (1652, 50, 1718, 94), (1610, 129, 1652, 171), (1652, 126, 1718, 170),
           (1610, 205, 1652, 247), (1652, 202, 1718, 246), (1615, 286, 1647, 318), (1691, 286, 1723, 318),
           (1763, 54, 1807, 98), (1763, 110, 1886, 134), (1763, 138, 1882, 172), (1767, 210, 1799, 242),
           (1843, 210, 1875, 242), (1762, 281, 1802, 323), (1804, 278, 1884, 326), (1608, 350, 1690, 370),
           (1606, 372, 1886, 394), (1608, 426, 1668, 446), (1606, 446, 1886, 474), (1636, 514, 1716, 546),
           (1762, 509, 1802, 551), (1804, 502, 1886, 558)]


def test_mask():
    H, W = MAC.shape[:2]
    yy, xx = np.mgrid[0:H, 0:W]
    X, Y = xx + cct.X0 + 0.5, yy + cct.Y0 + 0.5
    m = np.zeros((H, W), bool)
    for x, y, w, h, r, e in cct.MODS:
        cx, cy = x + w / 2, y + h / 2
        qx = np.abs(X - cx) - w / 2 + r
        qy = np.abs(Y - cy) - h / 2 + r
        d = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        m |= d < -2.5
    for x0, y0, x1, y1 in CONTENT:
        m[max(0, y0 - cct.Y0):y1 - cct.Y0, max(0, x0 - cct.X0):x1 - cct.X0] = False
    return m


MASK = test_mask()


def run(job):
    path = os.path.join(BUILD, "tune-job.json")
    json.dump(job, open(path, "w", encoding="utf-8"))
    subprocess.run([EXE, "--specimen", path, "--config", os.path.join(root, "config")], check=True)


def errors(override):
    j = cct.job(None, "control.light", None)
    j["out"] = "tune-test.png"
    j["glass"]["override"] = override
    run(j)
    ours = Image.open(os.path.join(BUILD, "tune-test.png")).convert("RGB")
    ours = np.asarray(ImageCms.applyTransform(ours, TO_DISPLAY)).astype(float)
    d = ours[MASK] - MAC[MASK]
    e_test = np.abs(d).mean()
    bias = d.mean(0)
    j2 = mcc.job(None, "control.light")
    j2["out"] = "tune-orange.png"
    j2["glass"]["override"] = override
    run(j2)
    o2 = np.asarray(Image.open(os.path.join(BUILD, "tune-orange.png")).convert("RGB")).astype(float)
    r = mcc.errors(o2)
    e_or, bias_or = r["внутри"][0], r["внутри"][1]
    return e_test, bias, e_or, bias_or


PARAMS = ["tint.r", "tint.g", "tint.b", "tint.a", "saturation", "adaptTarget", "adaptAmount", "adaptAmountDark"]
LO = np.array([0, 0, 0, 0, 0.8, 0.1, 0.0, 0.0])
HI = np.array([1, 1, 1, 0.5, 2.0, 0.7, 0.8, 0.8])


def override_of(p):
    p = np.clip(p, LO, HI)
    return {"tint": [float(p[0]), float(p[1]), float(p[2]), float(p[3])], "saturation": float(p[4]),
            "adaptTarget": float(p[5]), "adaptAmount": float(p[6]), "adaptAmountDark": float(p[7])}


def cost(p):
    e_test, bias, e_or, bias_or = errors(override_of(p))
    return e_test + 0.5 * e_or, (e_test, bias, e_or, bias_or)  # снимок PNG точнее видео — ему вес больше


def nelder_mead(f, x0, step, iters):
    n = len(x0)
    pts = [np.array(x0, float)]
    for i in range(n):
        x = np.array(x0, float)
        x[i] += step[i]
        pts.append(x)
    vals = [f(x)[0] for x in pts]
    for it in range(iters):
        order = np.argsort(vals)
        pts = [pts[i] for i in order]
        vals = [vals[i] for i in order]
        print("it %d best %.3f  %s" % (it, vals[0], np.round(np.clip(pts[0], LO, HI), 3).tolist()), flush=True)
        c = np.mean(pts[:-1], axis=0)
        xr = c + (c - pts[-1]); fr = f(xr)[0]
        if fr < vals[0]:
            xe = c + 2 * (c - pts[-1]); fe = f(xe)[0]
            pts[-1], vals[-1] = (xe, fe) if fe < fr else (xr, fr)
        elif fr < vals[-2]:
            pts[-1], vals[-1] = xr, fr
        else:
            xc = c + 0.5 * (pts[-1] - c); fc = f(xc)[0]
            if fc < vals[-1]:
                pts[-1], vals[-1] = xc, fc
            else:
                for i in range(1, len(pts)):
                    pts[i] = pts[0] + 0.5 * (pts[i] - pts[0])
                    vals[i] = f(pts[i])[0]
    i = int(np.argmin(vals))
    return pts[i], vals[i]


if __name__ == "__main__":
    if sys.argv[1] == "eval":
        ov = json.load(open(sys.argv[2], encoding="utf-8")) if len(sys.argv) > 2 else {}
        e_test, bias, e_or, bias_or = errors(ov)
        print("тестовые обои: MAE %.2f  смещение RGB %s" % (e_test, np.round(bias, 1)))
        print("оранжевые обои: MAE %.2f  смещение RGB %s" % (e_or, np.round(bias_or, 1)))
    elif sys.argv[1] == "tune-neutral":
        # Тинт серый (r = g = b): тестовые обои почти все красные — цветной тинт подгоняется под них и портит синие обои
        def ov_n(q):
            q = np.clip(q, [0, 0, 0.8, 0.1, 0.0, 0.0], [1, 0.5, 2.0, 0.7, 0.8, 0.8])
            return {"tint": [float(q[0])] * 3 + [float(q[1])], "saturation": float(q[2]), "adaptTarget": float(q[3]),
                    "adaptAmount": float(q[4]), "adaptAmountDark": float(q[5])}
        def cost_n(q):
            e_test, bias, e_or, bias_or = errors(ov_n(q))
            return e_test + 0.5 * e_or, (e_test, bias, e_or, bias_or)
        LO = np.array([0, 0, 0.8, 0.1, 0.0, 0.0]); HI = np.array([1, 0.5, 2.0, 0.7, 0.8, 0.8])
        best, val = nelder_mead(cost_n, [0.55, 0.10, 1.3, 0.30, 0.26, 0.26], [0.15, 0.06, 0.2, 0.08, 0.1, 0.1],
                                int(sys.argv[3]) if len(sys.argv) > 3 else 50)
        ov = ov_n(best)
        json.dump(ov, open(sys.argv[2], "w", encoding="utf-8"), indent=1)
        e = cost_n(best)[1]
        print("итог %.3f: тест %.2f %s, оранжевые %.2f %s" % (val, e[0], np.round(e[1], 1), e[2], np.round(e[3], 1)))
        print(json.dumps(ov))
    elif sys.argv[1] == "tune":
        x0 = [0.45, 0.50, 0.75, 0.10, 1.3, 0.30, 0.26, 0.26]
        step = [0.15, 0.15, 0.15, 0.06, 0.2, 0.08, 0.1, 0.1]
        best, val = nelder_mead(cost, x0, step, int(sys.argv[3]) if len(sys.argv) > 3 else 60)
        ov = override_of(best)
        json.dump(ov, open(sys.argv[2], "w", encoding="utf-8"), indent=1)
        e = cost(best)[1]
        print("итог %.3f: тест %.2f %s, оранжевые %.2f %s" % (val, e[0], np.round(e[1], 1), e[2], np.round(e[3], 1)))
        print(json.dumps(ov))
