# Подбор кромки стекла Пункта управления по яркости кромки (rim-peak.py) и ошибке внутри/вокруг (cc-error.py).
#   python -I tune-rim.py <exe> <config> <base.json> '{"specular":[...]}' ['{уже выбранное}']
import importlib.util
import json
import os
import subprocess
import sys
import numpy as np
from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
exe, cfg, base_path, grid_s = sys.argv[1:5]
fixed = json.loads(sys.argv[5]) if len(sys.argv) > 5 else {}
here = os.path.dirname(os.path.abspath(base_path))
def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(here, name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m
ce, rp = load("cc-error"), load("rim-peak")
base = json.load(open(base_path, encoding="utf-8"))
ref = np.asarray(Image.open(os.path.join(here, "../../reference/apple-guide-26/cc-full.png")).convert("RGB")).astype(float)

def run(over):
    job = dict(base)
    job["glass"] = dict(base["glass"])
    job["glass"]["override"] = over
    job["out"] = "../../build/compare/tune.png"
    p = os.path.join(here, "tune-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", cfg], check=True)
    o = np.asarray(Image.open(os.path.join(here, "../../build/compare/tune.png")).convert("RGB")).astype(float)
    e = [x[0] for x in ce.errors(ref, o)]
    st = rp.stats(ref, o)
    light = np.mean([abs(v[1] - v[0]) for v in st.values()])
    dark = np.mean([abs(v[3] - v[2]) for v in st.values()])
    sides = " ".join(f"{k}{v[1] - v[0]:+.0f}" for k, v in st.items())
    return e, light, dark, sides

grid = json.loads(grid_s)
for key, values in grid.items():
    for v in values:
        over = dict(fixed)
        over[key] = v
        e, light, dark, sides = run(over)
        print(f"{key}={v}: внутри {e[0]:5.2f} вокруг {e[2]:5.2f}  кромка светлая {light:5.2f} тёмная {dark:5.2f}  [{sides}]", flush=True)
