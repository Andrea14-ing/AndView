"""A JPEG is saved by default at its own quality: Save, Save As and Batch Convert. Other sources
use the JPEG quality preference (90), which the source's quality never replaces.
Usage: python3 tests/gui/test_quality.py <work folder>"""
import os, sys, time, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image
Q = os.path.join(S, 'jq')
shutil.rmtree(Q, ignore_errors=True); os.makedirs(Q)
shutil.rmtree(os.path.join(S, 'cfg'), ignore_errors=True)
im = Image.effect_noise((640, 480), 40).convert('RGB')
im.save(os.path.join(Q, 'a75.jpg'), quality=75)
im.save(os.path.join(Q, 'b60.jpg'), quality=60)
im.save(os.path.join(Q, 'c.png'))
REF = {}


def quality(p):
    """The quality whose tables PIL writes for this file (same IJG tables as libjpeg)."""
    if not os.path.exists(p):
        return None
    qt = Image.open(p).quantization
    for q in range(1, 101):
        if q not in REF:
            t = os.path.join(S, 't', 'ref.jpg'); im.save(t, quality=q); REF[q] = Image.open(t).quantization
        if REF[q] == qt:
            return q
    return 'other'


def pref():
    f = os.path.join(S, 'cfg', 'andview', 'settings.ini')
    for l in open(f).read().splitlines() if os.path.exists(f) else []:
        if l.startswith('jpeg_quality='):
            return int(l.split('=')[1])
    return 90


env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
log = open(os.path.join(S, 't', 'gui_quality.log'), 'w')

# --- Save (Ctrl+S) over a quality 75 JPEG after rotating it
subprocess.Popen(['./andview', os.path.join(Q, 'a75.jpg')], env=env, stdout=log, stderr=subprocess.STDOUT)
V = find('a75.jpg ('); time.sleep(1.0)
check('viewer opens', V is not None)
key(V, 'r'); time.sleep(0.6)
key(V, 's', 'Control_L'); time.sleep(0.8)
c = [w for w, t in wins() if t == '']
if c: key(c[0], 'Return'); time.sleep(1.5)
check('Save keeps the quality of the original (75)', quality(os.path.join(Q, 'a75.jpg')) == 75, quality(os.path.join(Q, 'a75.jpg')))
check('  the file was saved (rotated)', Image.open(os.path.join(Q, 'a75.jpg')).size == (480, 640))

# --- Save As from a quality 60 JPEG: the slider starts at 60
key(V, 'Right'); time.sleep(0.8)
check('next image is b60.jpg', find('b60.jpg (', 3) is not None)
key(V, 's', 'Control_L', 'Shift_L'); F = find('Save As'); time.sleep(1.0)
key(F, 'a', 'Control_L'); typetext(F, 'b60copy.jpg'); key(F, 'Return'); gone('Save As'); time.sleep(1.2)
p = os.path.join(Q, 'b60copy.jpg')
check('Save As starts from the quality of the original (60)', quality(p) == 60, quality(p))
check('  the preference is not changed by it', pref() == 90, pref())

# --- Save As from a PNG: the preference
key(V, 'Right'); time.sleep(0.8)
V2 = find('c.png (', 3)
check('next image is c.png', V2 is not None)
key(V, 's', 'Control_L', 'Shift_L'); F = find('Save As'); time.sleep(1.0)
key(F, 'a', 'Control_L'); typetext(F, 'cjpg.jpg'); key(F, 'Return'); gone('Save As'); time.sleep(1.2)
p = os.path.join(Q, 'cjpg.jpg')
check('Save As from a PNG uses the preference (90)', quality(p) == 90, quality(p))
stop_test_apps(); time.sleep(0.5)

# --- Batch Convert: each JPEG keeps its quality, the PNG gets the slider's
for n in ('b60copy.jpg', 'cjpg.jpg'): os.remove(os.path.join(Q, n))
subprocess.Popen(['./andview', Q], env=env, stdout=log, stderr=subprocess.STDOUT)
B = find('/jq – AndView'); time.sleep(1.5)
key(B, 'a', 'Control_L'); time.sleep(0.4)
key(B, 'b', 'Control_L'); C = find('Batch Convert –'); time.sleep(1.0)
check('Batch Convert opens', C is not None)
if C:
    shot(C, None, 'gq_batch.png')
    key(C, 's', 'Alt_L'); time.sleep(3)
    key(C, 'c', 'Alt_L'); gone('Batch Convert –')
out = {n: quality(os.path.join(Q, n)) for n in ('a75-2.jpg', 'b60-2.jpg', 'c.jpg')}
check('Batch Convert: JPEGs keep 75 and 60, the PNG gets 90', out == {'a75-2.jpg': 75, 'b60-2.jpg': 60, 'c.jpg': 90},
      f'{out} {sorted(os.listdir(Q))}')
ini = open(os.path.join(S, 'cfg', 'andview', 'settings.ini')).read()
check('  the choice is remembered', 'batch_keep_jpeg_quality=1' in ini)
finish()
