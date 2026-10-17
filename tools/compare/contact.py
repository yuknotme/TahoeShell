# Лист-раскадровка: кадры папки сеткой с подписью (номер кадра и время).
#   python -I contact.py <папка> <выход.png> [колонок] [ширина миниатюры] [первый] [сколько]
import os
import sys
from PIL import Image, ImageDraw

d, out = sys.argv[1], sys.argv[2]
cols = int(sys.argv[3]) if len(sys.argv) > 3 else 6
tw = int(sys.argv[4]) if len(sys.argv) > 4 else 320
first = int(sys.argv[5]) if len(sys.argv) > 5 else 0
count = int(sys.argv[6]) if len(sys.argv) > 6 else 10 ** 9
files = sorted(f for f in os.listdir(d) if f.endswith(".png"))[first:first + count]
ims = [Image.open(os.path.join(d, f)).convert("RGB") for f in files]
th = round(ims[0].height * tw / ims[0].width)
rows = (len(ims) + cols - 1) // cols
sheet = Image.new("RGB", (cols * tw, rows * (th + 14)), (20, 20, 20))
dr = ImageDraw.Draw(sheet)
for i, (f, im) in enumerate(zip(files, ims)):
    x, y = (i % cols) * tw, (i // cols) * (th + 14)
    sheet.paste(im.resize((tw, th), Image.BILINEAR), (x, y))
    _, n, t = f[:-4].split("_")
    dr.text((x + 3, y + th + 1), f"#{int(n)}  {int(t) / 1000:.2f}s", fill=(230, 230, 230))
sheet.save(out)
