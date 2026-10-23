# Стекло Пункта управления по трём несжатым снимкам Mac на тестовых обоях: сетка модулей (mac-cc.png), подробные
# панели Wi-Fi и «Дисплей» (mac-wifi.png, mac-display.png). Тинт нейтральный (у Mac зелёный и синий под стеклом равны).
# Наш рендер переводится в профиль монитора из снимка — окно Пункта управления пересчитывается так же (architecture.md,
# «Цвет и профиль монитора»). Кадр видео на оранжевых обоях — с весом 0.1 (у видео сдвинут синий канал).
#   python -I tune-cc-png.py eval [override.json]       — ошибки по трём снимкам и по видео
#   python -I tune-cc-png.py tune <выход.json> [итераций] — Нелдер — Мид по тинту, насыщенности и сжатию яркости
import importlib.util
import io
import json
import os
import sys
import numpy as np
from PIL import Image, ImageCms

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))


def _load(name, file):
    spec = importlib.util.spec_from_file_location(name, os.path.join(here, file))
    m = importlib.util.module_from_spec(spec)
    argv = sys.argv
    sys.argv = ["x"]
    spec.loader.exec_module(m)
    sys.argv = argv
    return m


t = _load("tcc", "tune-cc-test.py")
ins = _load("ins", "inspect.py")

# Содержимое панелей (подписи, переключатель, ползунок, кнопки, разделители) — туда не смотрим; координаты куска
EXCL = {"wifi": [(24, 42, 180, 70), (272, 38, 336, 74), (16, 72, 353, 82), (24, 84, 200, 112)],
        "display": [(20, 42, 120, 70), (20, 70, 350, 102), (80, 100, 170, 170), (220, 100, 300, 170), (16, 176, 353, 182),
                    (24, 184, 220, 212)]}


def panels(override):
    res = {}
    for name in ("wifi", "display"):
        case = ins.CASES[name]
        macimg = Image.open(os.path.join(ins.TEST, case["mac"]))
        prof = ImageCms.ImageCmsProfile(io.BytesIO(macimg.info["icc_profile"]))
        T = ImageCms.buildTransform(ImageCms.createProfile("sRGB"), prof, "RGB", "RGB")
        mac = np.asarray(macimg.convert("RGB")).astype(float)[:case["crop"][3], :case["crop"][2]]
        ours = np.asarray(ImageCms.applyTransform(ins.render(name, case, override), T)).astype(float)
        H, W = mac.shape[:2]
        yy, xx = np.mgrid[0:H, 0:W]
        X, Y = xx + 0.5, yy + 0.5
        x, y, w, h = case["shapes"][0]["rect"]
        r = case["shapes"][0]["radius"]
        qx = np.abs(X - (x + w / 2)) - w / 2 + r
        qy = np.abs(Y - (y + h / 2)) - h / 2 + r
        d = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        m = d < -3
        for x0, y0, x1, y1 in EXCL[name]:
            m[y0:y1, x0:x1] = False
        dd = ours[m] - mac[m]
        res[name] = (np.abs(dd).mean(), dd.mean(0))
    return res


LO = np.array([0, 0, 0.8, 0.1, 0.0, 0.0])
HI = np.array([1, 0.5, 2.0, 0.7, 0.8, 0.8])


def override_of(q):
    q = np.clip(q, LO, HI)
    return {"tint": [float(q[0])] * 3 + [float(q[1])], "saturation": float(q[2]), "adaptTarget": float(q[3]),
            "adaptAmount": float(q[4]), "adaptAmountDark": float(q[5])}


def report(ov):
    e_test, bias, e_or, bias_or = t.errors(ov)
    p = panels(ov)
    cost = e_test + p["wifi"][0] + p["display"][0] + 0.1 * e_or
    line = "модули %.2f %s | Wi-Fi %.2f %s | Дисплей %.2f %s | видео %.2f %s" % (
        e_test, np.round(bias, 1), p["wifi"][0], np.round(p["wifi"][1], 1), p["display"][0], np.round(p["display"][1], 1),
        e_or, np.round(bias_or, 1))
    return cost, line


if __name__ == "__main__":
    if sys.argv[1] == "eval":
        ov = json.load(open(sys.argv[2], encoding="utf-8")) if len(sys.argv) > 2 else {}
        print(report(ov)[1])
    elif sys.argv[1] == "tune":
        t.LO, t.HI = LO, HI
        best, val = t.nelder_mead(lambda q: report(override_of(q)), [0.43, 0.095, 1.3, 0.38, 0.45, 0.22],
                                  [0.08, 0.04, 0.25, 0.08, 0.15, 0.1], int(sys.argv[3]) if len(sys.argv) > 3 else 50)
        ov = override_of(best)
        json.dump(ov, open(sys.argv[2], "w", encoding="utf-8"), indent=1)
        print("итог %.3f: %s" % (val, report(ov)[1]))
        print(json.dumps(ov))
