# Дотошная сверка стекла с Mac на тестовых обоях: наше стекло рисуется ровно там и такого же размера, как на снимке
# Mac, и для каждого стекла собирается лист «Mac | мы» из увеличенных углов и середин краёв.
#   python -I inspect.py <папка для листов> [имя ...]   — имена: dock0 dock1 menu0 menu1 menu2 wifi display cc
import json
import os
import subprocess
import sys
from PIL import Image, ImageDraw

sys.stdout.reconfigure(encoding="utf-8")
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "../.."))
EXE = os.path.join(root, "build", "Release", "TahoeShell.exe")
TEST = os.path.join(root, "reference", "user", "mac", "test")
WALL = "../../reference/user/mac/test/glass-test.png"

# снимок Mac, кусок экрана (x0, y0, w, h) для нашего рендера, стиль, фигуры (в координатах куска)
# Для меню (полосы «/») кусок обоев берётся с той же суммой x0 + y0, что у снимка (по ней совпадает рисунок)
CASES = {
    "dock0": dict(mac="mac-dock-0.png", crop=(259, 985, 1402, 95), style="dock.light",
                  shapes=[dict(rect=[266 - 259, 995 - 985, 1387, 80], radius=32, exponent=2.6)]),
    "dock1": dict(mac="mac-dock-1.png", crop=(67, 964, 1802, 116), style="dock.light",
                  shapes=[dict(rect=[68 - 67, 977 - 964, 1783, 98], radius=40, exponent=2.6)]),
    "menu0": dict(mac="mac-menu-0.png", crop=(29, 0, 261, 258), style="menu.dark",
                  shapes=[dict(rect=[4, 5, 252, 248], radius=13, exponent=2.6)]),
    "menu1": dict(mac="mac-menu-1.png", crop=(7, 0, 402, 320), style="menu.dark",
                  shapes=[dict(rect=[38, 17, 323, 283], radius=13, exponent=2.6)]),
    "menu2": dict(mac="mac-menu-2.png", crop=(28, 0, 402, 320), style="menu.dark",
                  shapes=[dict(rect=[6, 3, 383, 305], radius=13, exponent=2.6)]),
    "wifi": dict(mac="mac-wifi.png", crop=(1543, 0, 377, 234), style="control.light",
                 shapes=[dict(rect=[16, 36, 337, 82], radius=14, exponent=2.0)]),
    "display": dict(mac="mac-display.png", crop=(1543, 0, 377, 234), style="control.light",
                    shapes=[dict(rect=[16, 36, 337, 180], radius=14, exponent=2.0)]),
}


def render(name, case, override=None, tag=""):
    out = "inspect-%s%s.png" % (name, tag)
    job = {"out": out, "scale": 1.0, "image": WALL, "crop": list(case["crop"]),
           "glass": {"style": case["style"], "shaders": "../../shaders", "shapes": case["shapes"]}, "items": []}
    if override:
        job["glass"]["override"] = override
    path = os.path.join(root, "build", "compare", "inspect-job.json")
    json.dump(job, open(path, "w", encoding="utf-8"))
    subprocess.run([EXE, "--specimen", path, "--config", os.path.join(root, "config")], check=True)
    return Image.open(os.path.join(root, "build", "compare", out)).convert("RGB")


LABELS = {"верх-лево": "TL", "верх": "top", "верх-право": "TR", "право": "right", "низ-право": "BR", "низ": "bottom",
          "низ-лево": "BL", "лево": "left"}


def sheet(name, case, outdir, k=5, box=44):
    mac = Image.open(os.path.join(TEST, case["mac"])).convert("RGB")
    ours = render(name, case)
    alt = render(name, case, json.loads(os.environ["ALT"]), "-alt") if os.environ.get("ALT") else None
    x, y, w, h = case["shapes"][0]["rect"]
    pts = {"верх-лево": (x, y), "верх": (x + w // 2, y), "верх-право": (x + w, y), "право": (x + w, y + h // 2),
           "низ-право": (x + w, y + h), "низ": (x + w // 2, y + h), "низ-лево": (x, y + h), "лево": (x, y + h // 2)}
    tiles = []
    for label, (px, py) in pts.items():
        b = (max(0, px - box // 2), max(0, py - box // 2))
        b = (min(b[0], mac.width - box), min(b[1], mac.height - box))
        crop = (b[0], b[1], b[0] + box, b[1] + box)
        a = mac.crop(crop).resize((box * k, box * k), Image.NEAREST)
        o = ours.crop(crop).resize((box * k, box * k), Image.NEAREST)
        n = 3 if alt else 2
        t = Image.new("RGB", (box * k * n + 6 * (n - 1), box * k + 18), (255, 255, 255))
        t.paste(a, (0, 18)); t.paste(o, (box * k + 6, 18))
        if alt:
            t.paste(alt.crop(crop).resize((box * k, box * k), Image.NEAREST), (2 * (box * k + 6), 18))
        ImageDraw.Draw(t).text((4, 2), "%s %s: Mac | ours%s" % (name, LABELS[label], " | alt" if alt else ""), fill=(0, 0, 0))
        tiles.append(t)
    cols = 2
    W = tiles[0].width * cols + 8
    H = (tiles[0].height + 8) * ((len(tiles) + 1) // cols)
    s = Image.new("RGB", (W, H), (200, 200, 200))
    for i, t in enumerate(tiles):
        s.paste(t, ((i % cols) * (t.width + 8), (i // cols) * (t.height + 8)))
    path = os.path.join(outdir, "inspect-%s.png" % name)
    s.save(path)
    print(path)


if __name__ == "__main__":
    outdir = sys.argv[1]
    names = sys.argv[2:] or list(CASES)
    for n in names:
        sheet(n, CASES[n], outdir)
