# Эталон и наш образец одного куска (координаты эталона), бок о бок и увеличенные.
#   python -I pair.py <эталон.png> <наш.png> <ox> <oy> x y w h <выход.png> [zoom]
# ox, oy — где в эталоне начинается наш образец (его левый верхний угол).
import sys
from PIL import Image

ref_path, ours_path = sys.argv[1], sys.argv[2]
ox, oy, x, y, w, h = map(int, sys.argv[3:9])
out_path = sys.argv[9]
zoom = int(sys.argv[10]) if len(sys.argv) > 10 else 3
ref = Image.open(ref_path).convert("RGB").crop((x, y, x + w, y + h))
ours = Image.open(ours_path).convert("RGB").crop((x - ox, y - oy, x - ox + w, y - oy + h))
out = Image.new("RGB", (w * 2 * zoom + 6, h * zoom), (20, 20, 20))
out.paste(ref.resize((w * zoom, h * zoom), Image.NEAREST), (0, 0))
out.paste(ours.resize((w * zoom, h * zoom), Image.NEAREST), (w * zoom + 6, 0))
out.save(out_path)
