# Бок о бок в одном масштабе: эталон (уменьшенный до 1 px/pt) и наш снимок.
#   python -I side.py <эталон.png> <px_на_pt> x y w h <наш.png> <выход.png> [zoom]
import sys
from PIL import Image

ref_path, s = sys.argv[1], float(sys.argv[2])
x, y, w, h = map(int, sys.argv[3:7])
ours_path, out_path = sys.argv[7], sys.argv[8]
zoom = int(sys.argv[9]) if len(sys.argv) > 9 else 2

ref = Image.open(ref_path).convert("RGB").crop((x, y, x + w, y + h))
ref = ref.resize((round(w / s), round(h / s)), Image.LANCZOS)
ours = Image.open(ours_path).convert("RGB")
H = max(ref.height, ours.height)
out = Image.new("RGB", (ref.width + ours.width + 10, H), (30, 30, 30))
out.paste(ref, (0, 0))
out.paste(ours, (ref.width + 10, 0))
out = out.resize((out.width * zoom, out.height * zoom), Image.NEAREST)
out.save(out_path)
