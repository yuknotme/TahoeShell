# Углы подробных панелей (Mac: «Дисплей» x 1559..1896, y 36..216; Wi-Fi — та же ширина, высота 82; угол ≈ 14):
# Mac против нашего стекла с разными настройками линзы в углу. Сравнение — по сдвигу полос (glass-phase.py),
# без влияния материала; на полосах видны только углы слева (справа — миллиметровка и значок файла на столе Mac).
#   python -I corner-fit.py '{"lensCorner": 0}' '{"lensCorner": 1.5}' ...   — ошибка сдвига (px) в четырёх углах
import importlib.util
import json
import os
import subprocess
import sys
import numpy as np

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "../.."))
spec = importlib.util.spec_from_file_location("gp", os.path.join(here, "glass-phase.py"))
gp = importlib.util.module_from_spec(spec); spec.loader.exec_module(gp)
EXE = os.path.join(root, "build", "Release", "TahoeShell.exe")
X0 = 1543
PANELS = {
    "display": dict(mac="mac-display.png", h=180,
                    regions={"TL": (1559, 36, 44, 44), "BL": (1559, 172, 44, 44)},
                    content=[(1573, 49, 1645, 66), (1572, 76, 1602, 97), (1572, 193, 1720, 211), (1570, 182, 1720, 187)]),
    "wifi": dict(mac="mac-wifi.png", h=82,
                 regions={"TL": (1559, 36, 40, 40), "BL": (1559, 78, 40, 40)},
                 content=[(1572, 48, 1614, 64), (1570, 76, 1720, 81), (1572, 90, 1700, 106)]),
}


def shifts(img, rect, content):
    sh, err, M = gp.shift_map(img, X0, 0, rect, 3.0)
    x, y, w, h = rect
    ok = err < 10
    for a, b, c, d in content:
        ok[max(0, b - y):max(0, d - y), max(0, a - x):max(0, c - x)] = False
    return sh, ok


def main():
    macs = {}
    for pn, p in PANELS.items():
        img = gp.load(os.path.join(root, "reference/user/mac/test", p["mac"]))
        macs[pn] = {k: shifts(img, r, p["content"]) for k, r in p["regions"].items()}
    for arg in sys.argv[1:]:
        res = []
        tot = []
        for pn, p in PANELS.items():
            ov = json.loads(arg)
            job = {"out": "corner-fit.png", "scale": 1.0, "image": "../../reference/user/mac/test/glass-test.png",
                   "crop": [X0, 0, 377, 234],
                   "glass": {"style": "control.light", "shaders": "../../shaders", "override": ov,
                             "shapes": [{"rect": [16, 36, 337, p["h"]], "radius": ov.pop("radius", 14),
                                         "exponent": ov.pop("exponent", 2.0)}]},
                   "items": []}
            path = os.path.join(root, "build", "compare", "corner-fit.json")
            json.dump(job, open(path, "w", encoding="utf-8"))
            subprocess.run([EXE, "--specimen", path, "--config", os.path.join(root, "config")], check=True)
            ours = gp.load(os.path.join(root, "build", "compare", "corner-fit.png"))
            for k, r in p["regions"].items():
                sm, okm = macs[pn][k]
                so, oko = shifts(ours, r, p["content"])
                ok = okm & oko
                d = (so - sm + 12) % 24 - 12
                e = np.sqrt(np.mean(d[ok] ** 2))
                tot.append(e)
                res.append("%s-%s %.2f" % (pn, k, e))
        print("%-55s %s   среднее %.2f" % (arg, "  ".join(res), np.mean(tot)), flush=True)


if __name__ == "__main__":
    main()
