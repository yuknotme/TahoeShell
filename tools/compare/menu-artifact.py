# Откуда «ромбы» у углов стекла меню: одно и то же меню над кадром Mac (rec20: граница обоев и тёмного окна под углом
# меню) с разными настройками — как есть, без линзы, с другим размытием. Выход — полоса снимков ×2.
#   python -I menu-artifact.py <TahoeShell.exe> <кадр без меню> <x,y,w,h панели> <выход.png> [menu.dark]
import json
import os
import re
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "..", ".."))
exe, bare, rect, out = sys.argv[1:5]
style = sys.argv[5] if len(sys.argv) > 5 else "menu.dark"
x, y, w, h = (int(v) for v in rect.split(","))
theme = open(os.path.join(root, "config", "theme.json"), encoding="utf-8").read()
exponent = float(re.search(r'"cornerExponent"\s*:\s*([\d.]+)', theme).group(1))
M = 60
variants = [("as is", {}), ("no lens", {"refraction": 0.0}), ("blur 12", {"blur": 12.0}), ("no lens, blur 12", {"refraction": 0.0, "blur": 12.0})]
if len(sys.argv) > 6:  # свои варианты: JSON-файл [["подпись", {override}], …]
    variants = json.load(open(sys.argv[6], encoding="utf-8"))
tiles = []
for i, (name, ov) in enumerate(variants):
    o = f"../../build/compare/ma-{i}.png"
    job = {"out": o, "scale": 1.0, "image": os.path.abspath(bare), "crop": [x - M, y - M, w + 2 * M, h + 2 * M],
           "glass": {"style": style, "shaders": "../../shaders", "override": ov,
                     "shapes": [{"rect": [M, M, w, h], "radius": 13, "exponent": exponent}]}, "items": []}
    p = os.path.join(here, "menu-artifact-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", os.path.join(root, "config")], check=True, capture_output=True)
    im = Image.open(os.path.join(here, o)).convert("RGB")
    ImageDraw.Draw(im).text((6, 6), name, fill=(255, 255, 255))
    tiles.append(np.asarray(im))
strip = np.concatenate([np.pad(t, ((0, 0), (0, 6), (0, 0)), constant_values=255) for t in tiles], axis=1)
Image.fromarray(strip).resize((strip.shape[1] * 2, strip.shape[0] * 2), Image.NEAREST).save(out)
print("saved", out)
