# Пункт управления Tahoe на тестовых обоях (glass-wallpaper.py): снимок с Mac reference/user/mac/test/mac-cc.png
# (кусок экрана x 1579.., y 0..; модули без плашки «Снимок экрана» — ряды с y = 42).
#   python -I mac-cc-test.py job <выход.json> [style] [override.json]  — задание --specimen: наше стекло там же, где у Mac
#   python -I mac-cc-test.py pair <наш.png> <выход.png>               — бок о бок: Mac | мы, ×2
import json
import os
import sys
from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
X0, Y0, W, H = 1579, 0, 341, 613
# (x, y, w, h, r, показатель угла) — экранные px, по кромкам на снимке
MODS = [(1599, 42, 140, 64, 32, 2.0), (1751, 42, 140, 140, 32, 2.0), (1599, 118, 140, 64, 32, 2.0),
        (1599, 194, 140, 64, 32, 2.0), (1751, 194, 64, 64, 32, 2.0), (1827, 194, 64, 64, 32, 2.0),
        (1599, 270, 64, 64, 32, 2.0), (1675, 270, 64, 64, 32, 2.0), (1751, 270, 140, 64, 32, 2.0),
        (1599, 346, 292, 64, 23, 2.0), (1599, 422, 292, 64, 23, 2.0), (1599, 498, 140, 64, 32, 2.0),
        (1751, 498, 140, 64, 32, 2.0)]


def job(out, style, override):
    shapes = [{"rect": [x - X0, y - Y0, w, h], "radius": r, "exponent": e} for x, y, w, h, r, e in MODS]
    j = {"out": "../../build/compare/mac-cc-test-ours.png", "scale": 1.0, "image": "../../reference/user/mac/test/glass-test.png",
         "crop": [X0, Y0, W, H], "glass": {"style": style, "shaders": "../../shaders", "shapes": shapes}, "items": []}
    if override:
        j["glass"]["override"] = json.load(open(override, encoding="utf-8"))
    return j


if __name__ == "__main__":
    if sys.argv[1] == "job":
        style = sys.argv[3] if len(sys.argv) > 3 else "control.light"
        override = sys.argv[4] if len(sys.argv) > 4 else None
        json.dump(job(sys.argv[2], style, override), open(sys.argv[2], "w", encoding="utf-8"))
    elif sys.argv[1] == "pair":
        mac = Image.open(os.path.join(here, "../../reference/user/mac/test/mac-cc.png")).convert("RGB")
        ours = Image.open(sys.argv[2]).convert("RGB")
        out = Image.new("RGB", (W * 2 + 8, H), (255, 255, 255))
        out.paste(mac, (0, 0)); out.paste(ours, (W + 8, 0))
        out = out.resize((out.width * 2, out.height * 2), Image.NEAREST)
        out.save(sys.argv[3])
