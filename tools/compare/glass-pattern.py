# Тестовые картинки для съёмки Dock на Mac (1920×1080, ставятся обоями на тот же монитор, 1 px = 1 pt).
# Нижние 220 px — там, где лежит Dock — заполнены линейками: по ним видно, как стекло гнёт фон
# (преломление), сколько размывает, как меняет яркость и цвет.
#   python -I glass-pattern.py <папка-вывода>
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 1920, 1080
ZONE = 220                      # высота зоны с узорами внизу
out = sys.argv[1]


def base(gray=235):
    im = Image.new("RGB", (W, H), (gray, gray, gray))
    d = ImageDraw.Draw(im)
    try:
        font = ImageFont.truetype("arial.ttf", 22)
    except OSError:
        font = ImageFont.load_default()
    d.text((20, 20), "TahoeShell glass test — set as wallpaper, 1920x1080, Actual size", fill=(60, 60, 60), font=font)
    return im, d, font


def ruler():
    im, d, font = base()
    top = H - ZONE
    # верхняя полоса зоны: серый клин 0→255 (30 px) и радуга (25 px)
    ramp = np.linspace(0, 255, W).astype(np.uint8)
    im.paste(Image.fromarray(np.tile(ramp, (30, 1))).convert("RGB"), (0, top))
    hsv = np.zeros((25, W, 3), np.uint8)
    hsv[..., 0] = (np.arange(W) * 255 // W).astype(np.uint8)
    hsv[..., 1] = 255
    hsv[..., 2] = 255
    im.paste(Image.fromarray(hsv, "HSV").convert("RGB"), (0, top + 30))
    y0 = top + 55                 # отсюда до низа — три колонки узоров
    white, black = (255, 255, 255), (0, 0, 0)
    d.rectangle([0, y0, W, H], fill=white)
    # колонка 1: горизонтальные линии 1 px через 8, каждая пятая — 2 px
    for i, y in enumerate(range(y0, H, 8)):
        d.line([(0, y), (640, y)], fill=black, width=2 if i % 5 == 0 else 1)
    # колонка 2: сетка 8 px
    for y in range(y0, H, 8):
        d.line([(640, y), (1280, y)], fill=black, width=1)
    for x in range(640, 1280, 8):
        d.line([(x, y0), (x, H)], fill=black, width=1)
    # колонка 3: шахматка 4 px сверху, вертикальные полосы 2 px снизу, текст между ними
    mid = y0 + (H - y0) // 2
    arr = np.zeros((mid - y0, 640), np.uint8)
    yy, xx = np.mgrid[0:mid - y0, 0:640]
    arr[((yy // 4) + (xx // 4)) % 2 == 0] = 255
    im.paste(Image.fromarray(arr).convert("RGB"), (1280, y0))
    for x in range(1280, W, 4):
        d.line([(x, mid), (x, H)], fill=black, width=2)
    d.rectangle([1280, mid - 14, W, mid + 14], fill=white)
    d.text((1290, mid - 12), "Liquid Glass 0123456789 abcdefghijklmnop ABCDEFGHIJKLMNOP", fill=black, font=font)
    # диагонали поверх первых двух колонок — видно изгиб в углах
    for x in range(0, 1280, 160):
        d.line([(x, H), (x + 160, y0)], fill=(200, 0, 0), width=1)
    im.save(f"{out}/glass-ruler.png")


def tones():
    im, d, font = base()
    top = H - ZONE
    n = 32                        # 32 вертикальные полосы серого 0…255 по 60 px
    for i in range(n):
        g = round(i * 255 / (n - 1))
        d.rectangle([i * 60, top, (i + 1) * 60, H], fill=(g, g, g))
        d.text((i * 60 + 4, top + 4), str(g), fill=(255 - g if g > 128 else 255, 255 - g if g > 128 else 255, 255 - g if g > 128 else 255), font=font)
    # нижние 24 px — цветные полосы, чтобы видеть насыщенность и тинт
    cols = [(255, 0, 0), (255, 128, 0), (255, 255, 0), (0, 255, 0), (0, 255, 255), (0, 0, 255), (255, 0, 255), (255, 255, 255),
            (128, 0, 0), (128, 64, 0), (128, 128, 0), (0, 128, 0), (0, 128, 128), (0, 0, 128), (128, 0, 128), (0, 0, 0)]
    wcol = W // len(cols)
    for i, c in enumerate(cols):
        d.rectangle([i * wcol, H - 24, (i + 1) * wcol, H], fill=c)
    im.save(f"{out}/glass-tones.png")


def flat(name, g):
    Image.new("RGB", (W, H), (g, g, g)).save(f"{out}/glass-{name}.png")


ruler()
tones()
flat("white", 255)
flat("black", 0)
print("ok")
