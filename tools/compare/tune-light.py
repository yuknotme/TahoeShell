# Подбор светлого стекла Пункта управления сразу по двум эталонам Tahoe (светлое оформление):
# руководство Apple (cc-full.png, синие обои) и Mac пользователя (mac-cc.py, его оранжевые обои).
#   python -I tune-light.py <exe> <config> '{"adaptAmount":[...]}' ['{уже выбранное}']
import importlib.util
import json
import os
import subprocess
import sys
import numpy as np
from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
exe, cfg, grid_s = sys.argv[1:4]
fixed = json.loads(sys.argv[4]) if len(sys.argv) > 4 else {}
here = os.path.dirname(os.path.abspath(__file__))
def load(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", ""), os.path.join(here, name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m
ce, rp, mc = load("cc-error"), load("rim-peak"), load("mac-cc")
ref_full = np.asarray(Image.open(os.path.join(here, "../../reference/apple-guide-26/cc-full.png")).convert("RGB")).astype(float)
base = json.load(open(os.path.join(here, "cc-glass.json"), encoding="utf-8"))

def render(job, out):
    job["out"] = out
    p = os.path.join(here, "tune-light-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", cfg], check=True)
    return np.asarray(Image.open(os.path.join(here, out)).convert("RGB")).astype(float)

def run(over):
    j1 = dict(base); j1["glass"] = dict(base["glass"]); j1["glass"]["style"] = "control.light"; j1["glass"]["override"] = over
    o1 = render(j1, "../../build/compare/tune-light-a.png")
    e1 = [x[0] for x in ce.errors(ref_full, o1)]
    s1 = rp.stats(ref_full, o1)
    j2 = mc.job(None, "control.light"); j2["glass"]["override"] = over
    o2 = render(j2, "../../build/compare/tune-light-b.png")
    r2 = mc.errors(o2)
    rim1 = np.mean([abs(v[1] - v[0]) for v in s1.values()])
    rim2 = np.mean([abs(b - a) for a, b in r2["стороны"].values()])
    return e1, rim1, r2, rim2

for key, values in json.loads(grid_s).items():
    for v in values:
        over = dict(fixed); over[key] = v
        e1, rim1, r2, rim2 = run(over)
        total = e1[0] + e1[2] + rim1 * 0.5 + r2["внутри"][0] + r2["вокруг"][0] + rim2 * 0.5
        print(f"{key}={v}: Apple внутри {e1[0]:5.2f} вокруг {e1[2]:5.2f} кромка {rim1:4.1f} | Mac внутри {r2['внутри'][0]:5.2f} "
              f"({r2['внутри'][2] - r2['внутри'][3]:+.1f}) вокруг {r2['вокруг'][0]:5.2f} ({r2['вокруг'][2] - r2['вокруг'][3]:+.1f}) "
              f"кромка {rim2:4.1f}  сумма {total:5.2f}", flush=True)
