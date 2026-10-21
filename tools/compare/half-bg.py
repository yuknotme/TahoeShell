# Фон для hud-dark.json: левая половина серая (141 — Земля на sc-volume-hud.png), правая чёрная (космос).
# На нём сверяется тёмное стекло: над чёрным внутри 45, кромка 145–150; над серым внутри 137, кромка 186–190.
#   python -I half-bg.py  → build/compare/half-bg.png
import os
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))
out = os.path.join(here, "../../build/compare/half-bg.png")
os.makedirs(os.path.dirname(out), exist_ok=True)
im = Image.new("RGB", (800, 300), (0, 0, 0))
im.paste((141, 141, 141), (0, 0, 400, 300))
im.save(out)
print(out)
