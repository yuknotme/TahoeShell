# Карта смещений стекла по снимку на тестовых обоях (glass-wallpaper.py).
#   python -I glass-phase.py reg  <снимок.png> <обои.png>                       — где кусок снимка лежит на экране
#   python -I glass-phase.py map  <снимок.png> x0 y0 <выход.png> [x y w h ...]  — сдвиг поперёк полос (px) в прямоугольниках
# Полосы «/» идут по три (тёмная, светлая, красная) по 8 px. Цвет точки под стеклом — размытая полоса, пропущенная
# через материал; материал подбираем аффинным преобразованием цвета, фазу — ближайшей точкой «петли» цветов
# размытых полос. Разница с фазой обоев в той же точке — сдвиг картинки вдоль (1, 1)/√2 по модулю периода 24 px.
import sys
import numpy as np
from PIL import Image

SPLIT, BAR, STRIPE = 1745, 30, 8.0
DARK, LIGHT, RED = (20, 20, 22), (236, 236, 236), (220, 40, 40)


def load(path):
    return np.asarray(Image.open(path).convert("RGB")).astype(np.float32)


def stripe_loop(sigma, steps=360):
    # цвет размытых полос как функция фазы (в полосах, 0..3): свёртка ступенек с гауссом поперёк полос
    u = np.linspace(0, 3 * STRIPE, steps, endpoint=False)
    xs = np.arange(-3 * STRIPE * 3, 3 * STRIPE * 6, 0.25)
    cols = np.array([DARK, LIGHT, RED], np.float32)
    base = cols[(np.floor(xs / STRIPE).astype(int)) % 3]
    out = np.zeros((steps, 3), np.float32)
    for i, ui in enumerate(u):
        if sigma > 0:
            k = np.exp(-0.5 * ((xs - ui) / sigma) ** 2)
        else:
            k = (np.abs(xs - ui) < 0.13).astype(float)
        out[i] = (base * k[:, None]).sum(0) / k.sum()
    return u / STRIPE, out


def decode(px, sigma, iters=6):
    # px: N×3. Возвращает фазу (0..3) каждой точки, матрицу цвета и ошибку
    ph, loop = stripe_loop(sigma)
    A = np.hstack([loop, np.ones((len(loop), 1))])
    # начальное приближение: совпасть средним и разбросом
    M = np.zeros((4, 3), np.float32)
    for c in range(3):
        sd = px[:, c].std() / max(loop[:, c].std(), 1e-3)
        M[c, c] = sd
        M[3, c] = px[:, c].mean() - loop[:, c].mean() * sd
    for _ in range(iters):
        pred = A @ M                                           # 360×3
        d = ((px[:, None, :] - pred[None, :, :]) ** 2).sum(-1)  # N×360
        idx = d.argmin(1)
        X = A[idx]
        M, *_ = np.linalg.lstsq(X, px, rcond=None)
    pred = A @ M
    d = ((px[:, None, :] - pred[None, :, :]) ** 2).sum(-1)
    idx = d.argmin(1)
    err = np.sqrt(d[np.arange(len(px)), idx] / 3.0)
    return ph[idx], M, err


def reg(shot, wall):
    s = load(shot)
    w = load(wall)
    h, wd = s.shape[:2]
    best = []
    for y0 in range(-2, 3):
        for x0 in range(1920 - wd - 40, 1920 - wd + 1):
            sub = w[max(0, y0):max(0, y0) + h - abs(y0), x0:x0 + wd]
            ss = s[max(0, -y0):max(0, -y0) + sub.shape[0], :sub.shape[1]]
            if sub.shape != ss.shape:
                continue
            d = np.abs(sub - ss).mean(axis=2)
            best.append((np.percentile(d, 20), x0, y0))
    best.sort()
    for b in best[:4]:
        print("x0=%d y0=%d  p20=%.1f" % (b[1], b[2], b[0]))


def shift_map(s, x0, y0, rect, sigma):
    x, y, w, h = rect
    sub = s[y - y0:y - y0 + h, x - x0:x - x0 + w].reshape(-1, 3)
    ph, M, err = decode(sub, sigma)
    yy, xx = np.mgrid[y:y + h, x:x + w]
    phi0 = (((xx + 0.5) + (yy + 0.5)) / np.sqrt(2.0) / STRIPE) % 3.0
    d = (ph.reshape(h, w) - phi0 + 1.5) % 3.0 - 1.5
    return d * STRIPE, err.reshape(h, w), M


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "reg":
        reg(sys.argv[2], sys.argv[3])
    elif cmd == "map":
        s = load(sys.argv[2])
        x0, y0, out = int(sys.argv[3]), int(sys.argv[4]), sys.argv[5]
        r = [int(v) for v in sys.argv[6:]]
        for i in range(0, len(r), 4):
            sh, err, M = shift_map(s, x0, y0, r[i:i + 4], 2.7)
            np.save(out.replace(".png", "-%d.npy" % (i // 4)), np.stack([sh, err]))
            print(r[i:i + 4], "err median %.1f" % np.median(err))
