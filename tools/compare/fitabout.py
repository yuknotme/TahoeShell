# Подбор фона «Об этом Mac» (theme.desktopWindows.aboutBlur, aboutLabDark): снимок Mac с окном и снимок тех же обоев
# (окно и строка меню, Dock, значки — вырезаются маской; под окном обои восстанавливаются гауссом по окружению).
# Фон Mac = обои под окном, размытые гауссом σ, в CIELAB: L' = k·L + o, a'/b' = kc·a/b + сдвиг — печатает k, o, kc и
# ошибку для нескольких σ и для размытия в sRGB / в линейном свете.
# python tools/compare/fitabout.py <снимок Mac.png> <те же обои.png>   (оба 1920 × 1080, окно — 796…1122 × 142…657)
import sys
import numpy as np
from PIL import Image

mac_path, wall_path = sys.argv[1], sys.argv[2]
M = np.asarray(Image.open(mac_path).convert('RGB')).astype(float)
W = np.asarray(Image.open(wall_path).convert('RGB').resize((1920, 1080))).astype(float)
mask = np.ones(W.shape[:2])
mask[130:670, 785:1135] = 0
mask[0:30, :] = 0
mask[990:, :] = 0
mask[:, 1590:] = 0


def s2l(v):
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def l2s(v):
    v = np.clip(v, 0, 1)
    return np.where(v <= 0.0031308, v * 12.92, 1.055 * np.power(v, 1 / 2.4) - 0.055)


def lab(rgb):
    r, g, b = [s2l(rgb[..., i] / 255) for i in range(3)]
    X = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047
    Y = 0.2126 * r + 0.7152 * g + 0.0722 * b
    Z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883
    f = lambda t: np.where(t > 0.008856, np.cbrt(np.maximum(t, 0)), t * 7.787 + 16 / 116)
    fx, fy, fz = f(X), f(Y), f(Z)
    return np.stack([116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)], -1)


def gauss1d(a, s, axis):
    r = int(3 * s) + 1
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / s) ** 2)
    k /= k.sum()
    return np.apply_along_axis(lambda v: np.convolve(np.pad(v, r, mode='edge'), k, 'valid'), axis, a)


def gblur(img, mask, s, linear):
    # на картинке в 1/8 размера (размытие большое)
    f = 8
    src = s2l(img / 255) if linear else img / 255
    small = src[::f, ::f]
    m = mask[::f, ::f]
    ss = s / f
    mm = gauss1d(gauss1d(m, ss, 0), ss, 1)
    out = np.zeros_like(small)
    for c in range(3):
        out[..., c] = gauss1d(gauss1d(small[..., c] * m, ss, 0), ss, 1) / np.maximum(mm, 1e-4)
    if linear:
        out = l2s(out)
    out = np.kron(out, np.ones((f, f, 1)))[:1080, :1920]
    return out * 255


L = M.mean(2)
pts = [(x, y) for x in range(805, 1115, 6) for y in range(150, 652, 6)
       if L[y, x] < 75 and not (870 < x < 1050 and 225 < y < 335) and not (y < 170 and x < 875)]
Yl = lab(np.array([M[y, x] for x, y in pts]))
for lin in [False, True]:
    for sig in [32, 64, 96, 128, 192, 256]:
        B = gblur(W, mask, sig, lin)
        Xl = lab(np.array([B[y, x] for x, y in pts]))
        kL, oL = np.polyfit(Xl[:, 0], Yl[:, 0], 1)
        A = np.concatenate([Xl[:, 1], Xl[:, 2]])
        yy = np.concatenate([Yl[:, 1], Yl[:, 2]])
        D = np.zeros((len(A), 3))
        D[:, 0] = A
        D[:len(pts), 1] = 1
        D[len(pts):, 2] = 1
        kc, ta, tb = np.linalg.lstsq(D, yy, rcond=None)[0]
        eL = np.sqrt(np.mean((kL * Xl[:, 0] + oL - Yl[:, 0]) ** 2))
        ec = np.sqrt(np.mean((D @ [kc, ta, tb] - yy) ** 2))
        print('lin', lin, 'sig', sig, 'L: k %.3f o %.2f err %.2f | chroma k %.3f ta %.2f tb %.2f err %.2f' % (kL, oL, eL, kc, ta, tb, ec))
# Как ведёт себя формула «Системных настроек» (среднее под всем окном, одно на окно)
print('mac L range', Yl[:, 0].min(), Yl[:, 0].max(), 'a range', Yl[:, 1].min(), Yl[:, 1].max(), 'b', Yl[:, 2].min(), Yl[:, 2].max())
