# Dock: обои под плашкой эталона (apple-guide-26/dock-full.png) восстанавливаются по вертикали
# между полосками фона над и под плашкой; затем — задание --specimen с нашим стеклом Dock той же формы.
#   python -I dock-glass.py <dock-full.png> <clean.png> <job.json>
import json
import sys
import numpy as np
from PIL import Image

src, clean_path, job_path = sys.argv[1:4]
im = np.asarray(Image.open(src).convert("RGB")).astype(np.float32)
top, bottom = 56, 121          # строки чистого фона над и под плашкой [M]
out = im.copy()
for y in range(top + 1, bottom):
    t = (y - top) / (bottom - top)
    out[y] = im[top] * (1 - t) + im[bottom] * t
Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).save(clean_path)

# Плашка [M]: края 4.5…1139 по x, 58.5…119 по y, радиус 15.5 px; масштаб картинки — 1 px на pt (≈)
job = {
    "out": "../../build/compare/dock-glass-ours.png",
    "scale": 1.0,
    "image": "../../reference/apple-guide-26/dock-clean.png",
    "crop": [0, 50, 1144, 76],
    "glass": {"style": "dock.light", "shaders": "../../shaders",
              "shapes": [{"rect": [4.5, 8.5, 1134.5, 60.5], "radius": 15.5}]},
    "items": [],
}
json.dump(job, open(job_path, "w", encoding="utf-8"), indent=1)
