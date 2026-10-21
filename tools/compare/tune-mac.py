# Подбор стекла по Пункту управления Tahoe с Mac пользователя (mac-cc.py): перебор по одному параметру.
#   python -I tune-mac.py <exe> <config> '{"adaptAmount":[...]}' ['{уже выбранное}'] [style]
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
style = sys.argv[5] if len(sys.argv) > 5 else "control.light"
here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("maccc", os.path.join(here, "mac-cc.py"))
mc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mc)

def run(over):
    job = mc.job(None, style)
    job["glass"]["override"] = over
    job["out"] = "../../build/compare/tune-mac.png"
    p = os.path.join(here, "tune-mac-job.json")
    json.dump(job, open(p, "w", encoding="utf-8"))
    subprocess.run([exe, "--specimen", p, "--config", cfg], check=True)
    o = np.asarray(Image.open(os.path.join(here, "../../build/compare/tune-mac.png")).convert("RGB")).astype(float)
    return mc.errors(o)

for key, values in json.loads(grid_s).items():
    for v in values:
        over = dict(fixed)
        over[key] = v
        r = run(over)
        sides = r["стороны"]
        rimd = np.mean([abs(b - a) for a, b in sides.values()])
        si = " ".join(f"{k}{b - a:+.0f}" for k, (a, b) in sides.items())
        print(f"{key}={v}: внутри {r['внутри'][0]:5.2f} (яркость {r['внутри'][2] - r['внутри'][3]:+.1f}, RGB {np.round(r['внутри'][1], 0)})  "
              f"вокруг {r['вокруг'][0]:5.2f} ({r['вокруг'][2] - r['вокруг'][3]:+.1f})  кромка {rimd:5.1f} [{si}]", flush=True)
