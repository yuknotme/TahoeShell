# edgefit.py — эффект края под панелью инструментов «Системных настроек»: наша прокрученная страница против кадра Mac
# (запись reference/user/mac/settings/s8.mov) по строкам — яркость текста (тёмное: наибольшая, светлое: наименьшая) и
# наибольший перепад (резкость). Тёмное: «Объекты входа», прокрутка 225 ↔ кадр 10230; светлое: «Основные», 133 ↔ 33030.
#   edgefit.py [dark|light]
# Наш снимок — с нынешним config (подбор: меняйте prefs.edge* в theme.json и запускайте снова). Нужен остановленный
# TahoeShell (окно настроек снимается отдельным процессом).
import os, subprocess, sys
sys.stdout.reconfigure(encoding="utf-8")  # русские подписи в консоли Windows
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = os.path.join(ROOT, r"build\Release\TahoeShell.exe")
OUT = os.path.join(ROOT, r"build\compare\edgefit")
VIDEO = os.path.join(ROOT, r"reference\user\mac\settings\s8.mov")
CASES = {"dark": ("general/login", 225, 367.462, range(42, 68, 2), (340, 560), max),
         "light": ("general", 133, 1186.438, range(10, 62, 2), (200, 560), min)}
mode = sys.argv[1] if len(sys.argv) > 1 else "dark"
pane, scroll, t, rows, (x0, x1), pick = CASES[mode]
os.makedirs(OUT, exist_ok=True)
frames = os.path.join(OUT, "mac-" + mode)
if not os.path.isdir(frames) or not os.listdir(frames):
    os.makedirs(frames, exist_ok=True)
    subprocess.run([EXE, "--video-frames", VIDEO, frames, "%.3f" % (t - 0.08), "%.3f" % (t + 0.08), "1"], timeout=120)
# Страница в этот момент прокручивается — нужен кадр ровно этого времени (имя: f_номер_миллисекунды.png)
best = min(os.listdir(frames), key=lambda f: abs(int(f[:-4].split("_")[2]) - t * 1000))
mac = Image.open(os.path.join(frames, best)).convert("L")
ours_png = os.path.join(OUT, "ours-" + mode + ".png")
subprocess.run([EXE, "--app", "settings", "--config", os.path.join(ROOT, "config"), "--shaders", os.path.join(ROOT, "shaders"), "--pane", pane,
                "--appearance", mode, "--at", "517,150,795", "--scroll", str(scroll), "--snapshot", ours_png, "--exit-after"], timeout=60)
ours = Image.open(ours_png).convert("L")
mg = 118
for line in open(ours_png[:-4] + ".txt"):
    if line.startswith("margin"):
        mg = int(float(line.split()[1]))


def measure(img, ox, oy):
    out = []
    for y in rows:
        r = [img.getpixel((ox + x, oy + y)) for x in range(x0, x1)]
        out.append((pick(r), max(abs(r[i + 1] - r[i]) for i in range(len(r) - 1))))
    return out


m, o = measure(mac, 260, 5), measure(ours, mg + 260, mg)  # окно Mac на кадре — с 5-й строки, колонка — с 260
print("y     " + " ".join("%7d" % y for y in rows))
print("Mac   " + " ".join("%3d/%3d" % v for v in m))
print("наше  " + " ".join("%3d/%3d" % v for v in o))
print("средняя разница %.1f" % (sum(abs(a[0] - b[0]) + 0.5 * abs(a[1] - b[1]) for a, b in zip(m, o)) / len(rows)))
