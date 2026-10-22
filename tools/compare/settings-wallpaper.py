# Тестовые обои для стекла «Системных настроек» на Mac и у нас (1920×1080, 1 pt = 1 px).
#   python -I settings-wallpaper.py <выход.png>
# Окно настроек (845 × 676) переносят в углы экрана — его боковая панель (стекло, 8…260 от левого края окна) ложится
# на ровный цвет своего угла, и видно, как стекло его перекрашивает. Сетка 3 × 3:
#   красный      | светло-серый | синий        ← верх: окно у верхнего края (стекло y ≈ 32…404 на Mac, 41…404 у нас)
#   серый 50 %   | серый 50 %   | серый 50 %   ← середина: её видит низ стекла у окна сверху и верх — у окна снизу
#   зелёный      | тёмно-серый  | жёлтый       ← низ: окно у нижнего края (стекло 709…1072)
# Колонки — где стоит стекло окна: у левого края (8…260, допуск до 500), по центру (545…797 при окне 537…1382) и у
# правого (1083…1335, допуск от 860). Серые — точка отсчёта (у нейтрального стекла нет оттенка), цветные — насколько
# стекло берёт цвет обоев; яркости разные (жёлтый светлее, синий темнее) — видно, как стекло отвечает на яркость.
# Цвета умеренно насыщенные: монитор с профилем «Display» на Mac обрезает слишком яркие.
# Подписи углов и подсказка — только там, где их закрывает непрозрачная часть окна, а не стекло; шахматки 1 × 1 px
# в серой полосе — проверка, что обои легли 1:1.
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 1920, 1080
COL1, COL2 = 500, 860          # границы колонок
ROW1, ROW2 = 404, 709          # границы строк

RED = (215, 58, 58)
BLUE = (48, 96, 210)
GREEN = (52, 160, 80)
YELLOW = (236, 196, 52)
LIGHT_GRAY = (232, 232, 232)
MID_GRAY = (128, 128, 128)
DARK_GRAY = (44, 44, 44)

FONT_BOLD = r"C:\Windows\Fonts\SF-Pro-Display-Bold.otf"
FONT_TEXT = r"C:\Windows\Fonts\SF-Pro-Display-Medium.otf"


def font(path, size):
    try:
        return ImageFont.truetype(path, size)
    except OSError:
        return ImageFont.truetype(r"C:\Windows\Fonts\segoeuib.ttf", size)


def main():
    path = sys.argv[1]
    img = np.zeros((H, W, 3), np.uint8)
    cols = [(0, COL1), (COL1, COL2), (COL2, W)]
    rows = [(0, ROW1), (ROW1, ROW2), (ROW2, H)]
    grid = [[RED, LIGHT_GRAY, BLUE], [MID_GRAY, MID_GRAY, MID_GRAY], [GREEN, DARK_GRAY, YELLOW]]
    for r, (y0, y1) in enumerate(rows):
        for c, (x0, x1) in enumerate(cols):
            img[y0:y1, x0:x1] = grid[r][c]
    # Шахматки 1 × 1 px — в серой полосе, вне стекла окна в любом углу
    for x0, y0 in ((300, 536), (1000, 536)):
        yy, xx = np.mgrid[0:40, 0:40]
        img[y0:y0 + 40, x0:x0 + 40] = np.where(((xx + yy) % 2 == 0)[..., None], 0, 255).astype(np.uint8)
    pil = Image.fromarray(img, "RGB")
    d = ImageDraw.Draw(pil)
    big, small = font(FONT_BOLD, 40), font(FONT_TEXT, 22)
    # Подписи углов — правее стекла окна в своём углу (под непрозрачной частью окна)
    labels = [((400, 200), "↖ 1", "красный", (255, 255, 255)), ((1630, 200), "2 ↗", "синий", (255, 255, 255)),
              ((400, 890), "↙ 3", "зелёный", (255, 255, 255)), ((1630, 890), "4 ↘", "жёлтый", (40, 40, 40))]
    for (cx, cy), num, name, col in labels:
        d.text((cx, cy - 24), num, font=big, fill=col, anchor="mm")
        d.text((cx, cy + 22), name, font=small, fill=col, anchor="mm")
    # Подсказка — в серой полосе справа, где её закрывает окно у правого края, а не стекло
    hint = ["Перенесите окно «Системные настройки»", "в углы 1–4 (и к середине верха и низа):",
            "стекло слева в окне перекрасится"]
    for i, line in enumerate(hint):
        d.text((1640, 516 + i * 32), line, font=small, fill=(250, 250, 250), anchor="mm")
    pil.save(path, optimize=True)
    print(path, pil.size)


if __name__ == "__main__":
    main()
