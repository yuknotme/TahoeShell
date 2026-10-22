# Тестовые обои для разбора стекла Пункта управления на Mac и у нас (1920×1080, 1 pt = 1 px).
#   python -I glass-wallpaper.py <выход.png>
# Под левой парой колонок Пункта управления (x < 1745, промежуток между колонками 1739..1751) и на всём остальном
# экране — диагональные полосы «тёмная / светлая / красная» по 8 px: у края стекла полосы изгибаются, изгиб и есть
# смещение линзы, а порядок цветов показывает, откуда берётся картинка (изнутри, снаружи, зеркально).
# Под правой парой — миллиметровка: линии 3 px через 12 px, каждая четвёртая красная: видно увеличение, углы, размытие.
# Полоса строки меню — ровная серая (строкой меню можно пользоваться, а кромка капсулы видна на ровном фоне).
# Квадратики из пикселей 1×1 слева сверху и снизу: если обои легли 1:1, на снимке они остаются чёткой шахматкой.
import sys
import numpy as np
from PIL import Image

W, H = 1920, 1080
SPLIT = 1745
BAR = 30
SS = 4                                           # подвыборок на пиксель по каждой оси — ровные края полос

DARK = (20, 20, 22)
LIGHT = (236, 236, 236)
RED = (220, 40, 40)
GRID_BG = (240, 240, 240)
GRID_LINE = (30, 30, 30)
GRID_MAJOR = (215, 35, 35)
BAR_GRAY = (217, 217, 217)


def render_rows(y0, y1):
    ys = (np.arange(y0 * SS, y1 * SS) + 0.5) / SS
    xs = (np.arange(W * SS) + 0.5) / SS
    X, Y = np.meshgrid(xs, ys)
    out = np.zeros(X.shape + (3,), np.float32)
    # полосы «/»: постоянны вдоль (1, −1), шаг 8 px поперёк
    u = (X + Y) / np.sqrt(2.0)
    k = np.floor(u / 8.0).astype(np.int64) % 3
    stripes = np.choose(k[..., None], [np.array(DARK, np.float32), np.array(LIGHT, np.float32),
                                       np.array(RED, np.float32)])
    # миллиметровка: центры линий на SPLIT + 12·n и BAR + 12·n, толщина 3, каждая четвёртая — красная
    def lines(c, origin):
        t = c - origin
        n = np.round(t / 12.0)
        on = np.abs(t - n * 12.0) < 1.5
        return on, (n.astype(np.int64) % 4) == 0
    vx, vmaj = lines(X, SPLIT)
    hy, hmaj = lines(Y, BAR)
    grid = np.broadcast_to(np.array(GRID_BG, np.float32), X.shape + (3,)).copy()
    grid[hy] = GRID_LINE
    grid[hy & hmaj] = GRID_MAJOR
    grid[vx] = GRID_LINE
    grid[vx & vmaj] = GRID_MAJOR
    left = X < SPLIT
    out[left] = stripes[left]
    out[~left] = grid[~left]
    out[Y < BAR] = BAR_GRAY
    # усреднение подвыборок
    h = (y1 - y0)
    return out.reshape(h, SS, W, SS, 3).mean(axis=(1, 3))


def main():
    path = sys.argv[1]
    img = np.zeros((H, W, 3), np.float32)
    for y0 in range(0, H, 40):
        y1 = min(H, y0 + 40)
        img[y0:y1] = render_rows(y0, y1)
    img = np.clip(np.round(img), 0, 255).astype(np.uint8)
    # шахматка 1×1 px — проверка масштаба 1:1
    for x0, y0 in ((16, 46), (16, 1024)):
        yy, xx = np.mgrid[0:40, 0:40]
        patch = np.where(((xx + yy) % 2 == 0)[..., None], 0, 255).astype(np.uint8)
        img[y0:y0 + 40, x0:x0 + 40] = patch
    Image.fromarray(img, "RGB").save(path, optimize=True)
    print(path, img.shape)


if __name__ == "__main__":
    main()
