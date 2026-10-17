# Сравнение «наш ↔ эталон»: эталон, наш образец и наложение, увеличенные без сглаживания.
#   python -I compare.py <эталон.png> x y w h <наш.png> <выход.png> [zoom]
# Наш образец должен быть отрисован в том же масштабе (px на pt), что и эталон (см. --specimen).
import sys
from PIL import Image, ImageChops

ref_path, x, y, w, h, ours_path, out_path = sys.argv[1], *map(int, sys.argv[2:6]), sys.argv[6], sys.argv[7]
zoom = int(sys.argv[8]) if len(sys.argv) > 8 else 3

ref = Image.open(ref_path).convert("RGB").crop((x, y, x + w, y + h))
ours = Image.open(ours_path).convert("RGB").resize(ref.size, Image.NEAREST)
diff = ImageChops.difference(ref, ours).point(lambda v: min(255, v * 3))

tiles = [ref, ours, diff]
out = Image.new("RGB", (w * zoom * len(tiles) + 8 * (len(tiles) - 1), h * zoom), (40, 40, 40))
for i, t in enumerate(tiles):
    out.paste(t.resize((w * zoom, h * zoom), Image.NEAREST), (i * (w * zoom + 8), 0))
out.save(out_path)
