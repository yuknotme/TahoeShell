# Подбор параметров стекла Пункта управления под эталон: для каждого набора поправок рисует
# модули (--specimen) и считает ошибку (cc-error.py). Поиск — по одному параметру за раз.
#   python -I tune.py <exe> <config> <base.json> '{"saturation":[1.2,1.3]}' ['{"blur":12}']
#   второй JSON — уже выбранные значения (подставляются в каждый прогон)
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
spec = importlib.util.spec_from_file_location("ccerror", os.path.join(here, "cc-error.py"))
ccerror = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ccerror)
base = json.load(open(base_path, encoding="utf-8"))
ref_full = np.asarray(Image.open(os.path.join(here, "../../reference/apple-guide-26/cc-full.png")).convert("RGB")).astype(float)


def score(over):
    job = dict(base)
    job["glass"] = dict(base["glass"])
    job["glass"]["override"] = over
    job["out"] = "../../build/compare/tune.png"
    p = os.path.join(here, "tune-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", cfg], check=True)
    o = np.asarray(Image.open(os.path.join(here, "../../build/compare/tune.png")).convert("RGB")).astype(float)
    return [e[0] for e in ccerror.errors(ref_full, o)]


grid = json.loads(grid_s)
for key, values in grid.items():
    for v in values:
        over = dict(fixed)
        over[key] = v
        a, b, c = score(over)
        print(f"{key}={v}: внутри {a:5.2f} кромка {b:5.2f} вокруг {c:5.2f}  сумма {a + b * 0.5 + c:5.2f}", flush=True)
