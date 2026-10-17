# «Масса чернил» строк образца weights.png (светлый текст на фоне яркости ~120): сумма покрытия
# и ширина. Нужна для подбора толщины начертания и гаммы растеризации под эталон Apple.
#   python -I ink.py <png> <scale> <baseline1> <baseline2> ...   (базовые линии в pt)
import sys
import numpy as np
from PIL import Image

a = np.asarray(Image.open(sys.argv[1]).convert("L")).astype(int)
s = float(sys.argv[2])
for b in sys.argv[3:]:
    y = int(float(b) * s)
    strip = a[y - int(13 * s): y + int(3 * s), :]
    m = np.clip((strip - 120) / 135, 0, 1)
    xs = np.where((strip > 200).any(0))[0]
    print(b, round(float(m.sum()), 1), "w", int(xs.max() - xs.min()) if len(xs) else 0)
