# knobcmp.py <mac.png> mx my <ours.png> ox oy <out.png> — зажатая ручка Mac и наша: центр стекла (mx,my) / (ox,oy).
# Печатает яркость минус фон вдоль столбца через центр и строк (верх, полоса, низ), рисует 8× рядом и разницу.
import sys
import numpy as np
from PIL import Image

def load(p):
    return np.asarray(Image.open(p).convert("RGB")).astype(float)

mac, ours = load(sys.argv[1]), load(sys.argv[4])
mx, my, ox, oy = map(int, (sys.argv[2], sys.argv[3], sys.argv[5], sys.argv[6]))
W, H = 22, 15
lum = lambda a: a @ np.array([0.299, 0.587, 0.114])
lm, lo = lum(mac), lum(ours)
# фон — над ручкой, за 10 px
bgm, bgo = lm[my - 14, mx], lo[oy - 14, ox]
print("bg mac %.0f ours %.0f" % (bgm, bgo))
print("column through center (dy: mac/ours, minus bg):")
print(" ".join("%d:%+.0f/%+.0f" % (dy, lm[my + dy, mx] - bgm, lo[oy + dy, ox] - bgo) for dy in range(-13, 14)))
for name, dy in (("top+3", -7), ("track", 0), ("bottom-2", 7)):
    print("row %s (dx):" % name)
    print(" ".join("%d:%+.0f/%+.0f" % (dx, lm[my + dy, mx + dx] - bgm, lo[oy + dy, ox + dx] - bgo) for dx in range(-16, 17)))
k = 8
a = mac[my - H:my + H, mx - W:mx + W]
b = ours[oy - H:oy + H, ox - W:ox + W]
d = np.clip(128 + (lum(b) - bgo - (lum(a) - bgm)) * 3, 0, 255)
img = Image.new("RGB", ((2 * W) * k * 3 + 20, (2 * H) * k), (255, 0, 255))
img.paste(Image.fromarray(a.astype(np.uint8)).resize((2 * W * k, 2 * H * k), Image.NEAREST), (0, 0))
img.paste(Image.fromarray(b.astype(np.uint8)).resize((2 * W * k, 2 * H * k), Image.NEAREST), (2 * W * k + 10, 0))
img.paste(Image.fromarray(d.astype(np.uint8)).convert("RGB").resize((2 * W * k, 2 * H * k), Image.NEAREST), (4 * W * k + 20, 0))
img.save(sys.argv[7])
print("mean |diff| (relative to bg): %.1f" % np.mean(np.abs((lum(b) - bgo) - (lum(a) - bgm))))
