# Задание для --specimen: модули Пункта управления нашим стеклом поверх обоев эталона без модулей
# (cleanbg.py). Сетка и радиусы — из theme.json → controlCenter (замеры по cc-full.png, 1.85 px/pt).
#   python -I make-cc-glass.py <выход.json> [style]
import json
import sys

out = sys.argv[1]
style = sys.argv[2] if len(sys.argv) > 2 else "control.light"
S = 1.85
CX, CY, CW, CH = 170, 340, 620, 910          # кусок эталона, px
X0, Y0, C, P = 195, 361, 124, 149            # сетка модулей, px
mods = [(0, 0, 2, 1, "tile"), (2, 0, 2, 2, "square"), (0, 1, 2, 1, "tile"), (0, 2, 2, 1, "tile"),
        (2, 2, 1, 1, "circle"), (3, 2, 1, 1, "circle"), (0, 3, 1, 1, "circle"), (1, 3, 1, 1, "circle"),
        (2, 3, 2, 1, "tile"), (0, 4, 4, 1, "slider"), (0, 5, 4, 1, "slider")]
cell_pt = 67
shapes = []
for col, row, w, h, kind in mods:
    x = (X0 + col * P - CX) / S
    y = (Y0 + row * P - CY) / S
    ww = (w * C + (w - 1) * 25) / S
    hh = (h * C + (h - 1) * 25) / S
    r = {"tile": hh / 2, "circle": ww / 2, "square": cell_pt * 0.44, "slider": cell_pt * 0.39}[kind]
    shapes.append({"rect": [round(x, 2), round(y, 2), round(ww, 2), round(hh, 2)], "radius": round(r, 2)})
job = {
    "out": "../../build/compare/cc-glass-ours.png",
    "scale": S,
    "image": "../../reference/apple-guide-26/cc-clean.png",
    "crop": [CX, CY, CW, CH],
    "glass": {"style": style, "shaders": "../../shaders", "shapes": shapes},
    "items": [],
}
with open(out, "w", encoding="utf-8") as f:
    json.dump(job, f, ensure_ascii=False, indent=1)
