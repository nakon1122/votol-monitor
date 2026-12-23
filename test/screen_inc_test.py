# The dashboard is repainted piece by piece while riding. After a few speed changes the picture
# must be the same as a full redraw (no leftovers). python3 test/screen_inc_test.py
import subprocess, sys, tempfile
from pathlib import Path
import numpy as np
ROOT = Path(__file__).resolve().parents[1]; sys.path.insert(0, str(ROOT / 'tools'))
import render_screens as r
with tempfile.TemporaryDirectory() as td:
    exe = Path(td) / 'sim'
    subprocess.run(['g++', '-std=c++17', '-O1', '-w', '-I', str(ROOT / 'include'), '-o', str(exe)] + [str(ROOT / f) for f in
        ('tools/sim/sim_main.cpp', 'src/ui.cpp', 'src/fonts_vlw.cpp', 'src/i18n.cpp', 'src/bms_defs.cpp')], check=True)
    out = subprocess.run([str(exe), 'inc'], check=True, capture_output=True, text=True).stdout.splitlines()
s = dict(r.replay(out, r.load_fonts()))
d = np.abs(np.asarray(s['inc_a']).astype(int) - np.asarray(s['inc_b']).astype(int)).max(axis=2) > 40
print('pixels that differ:', int(d.sum()))
if len(sys.argv) > 1: s['inc_a'].save(sys.argv[1])
sys.exit(1 if d.sum() > 60 else 0)
