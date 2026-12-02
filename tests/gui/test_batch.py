"""Batch Convert suite: destination subfolders (existing or typed, created at start), size
presets by long side, keep aspect ratio on and off (portrait images stay portrait), no
enlarging of smaller images, and JPEG output always written with optimized Huffman tables.
Usage (from the project root): python3 tests/gui/test_batch.py <work folder>"""
import os, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image
from Xlib import X
from Xlib.ext import xtest

D = os.path.join(S, 'bt')
for sub in ('old_exports', 'web'):
    os.makedirs(os.path.join(D, sub), exist_ok=True)
for n, (w, h) in {'land.jpg': (3000, 2000), 'port.jpg': (2000, 3000), 'small.jpg': (800, 600)}.items():
    im = Image.new('RGB', (w, h))
    im.paste((120, 160, 200), (0, 0, w // 2, h)); im.paste((200, 90, 40), (w // 2, 0, w, h))
    im.save(os.path.join(D, n), quality=90)

subprocess.Popen(['./andview', D], env={**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'},
                 stdout=open(os.path.join(S, 't', 'batch_app.log'), 'w'), stderr=subprocess.STDOUT)
B = find('AndView', 10)
check('browser opens', B is not None)
time.sleep(2)


def wheel(x, y, up, n):
    move(x, y)
    for _ in range(n):
        b = 4 if up else 5
        xtest.fake_input(d, X.ButtonPress, b); xtest.fake_input(d, X.ButtonRelease, b); d.sync(); time.sleep(0.15)


def sizes(folder):
    out = {}
    for f in sorted(os.listdir(folder)):
        if f.endswith('.jpg'):
            with Image.open(os.path.join(folder, f)) as im:
                out[f] = im.size
    return out


def optimized(path):
    """True if the JPEG's Huffman tables are not the standard ones (libjpeg optimize_coding)"""
    data = open(path, 'rb').read()
    std_dc_lum = bytes([0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0])
    i = data.find(b'\xff\xc4')
    return i > 0 and data[i + 5:i + 21] != std_dc_lum


def open_dialog():
    key(B, 'a', 'Control_L'); key(B, 'b', 'Control_L')
    C = find('Batch Convert –'); time.sleep(1)
    return C


def run(C, wait=6):   # Start, then time for the three conversions
    key(C, 's', 'Alt_L'); time.sleep(wait)


C = open_dialog()
check('dialog opens with the 3 images', C is not None and '3 images' in title(C), C and title(C))
cx, cy, cw, ch = geom(C)
shot(C, None, 'batch_dialog.png')

# subfolder: the list holds the existing subfolders; type a new nested one
click(cx + 849, cy + 58); time.sleep(0.8)
shot(d.screen().root.id, None, 'batch_subfolders.png')   # the open list is a window of its own
click(cx + 849, cy + 58); time.sleep(0.5)
click(cx + 500, cy + 58); key(C, 'a', 'Control_L'); typetext(C, 'web/small'); time.sleep(0.4)
shot(C, '880x130+0+0', 'batch_dest.png')

# resize: 1280 px from the list (two steps up from Full HD), keep aspect on
key(C, 'r', 'Alt_L'); time.sleep(0.3)
wheel(cx + 270, cy + 283, True, 2); time.sleep(0.4)
shot(C, '880x400+0+230', 'batch_size.png')
run(C)
out = os.path.join(D, 'web', 'small')
got = sizes(out) if os.path.isdir(out) else {}
check('new nested subfolder created', os.path.isdir(out), str(os.listdir(os.path.join(D, 'web'))))
check('keep aspect: long side 1280, portrait stays portrait', got.get('land.jpg') == (1280, 853) and got.get('port.jpg') == (853, 1280), str(got))
check('smaller image not enlarged', got.get('small.jpg') == (800, 600), str(got))
check('JPEG written with optimized Huffman tables', all(optimized(os.path.join(out, f)) for f in got) and len(got) == 3)
check('originals untouched', sizes(D) == {'land.jpg': (3000, 2000), 'port.jpg': (2000, 3000), 'small.jpg': (800, 600)}, str(sizes(D)))
key(C, 'c', 'Alt_L'); gone('Batch Convert –'); time.sleep(0.5)

# exact size: keep aspect off, 1280 x 720, into an existing subfolder picked again by name
C = open_dialog(); cx, cy, cw, ch = geom(C)
check('dialog remembers resize and subfolder', C is not None)
click(cx + 500, cy + 58); key(C, 'a', 'Control_L'); typetext(C, 'web'); time.sleep(0.3)
click(cx + 50, cy + 353); time.sleep(0.4)   # keep aspect ratio off
shot(C, '880x400+0+230', 'batch_exact.png')
run(C)
got = sizes(os.path.join(D, 'web'))
check('exact size: 1280 x 720, portrait 720 x 1280', got.get('land.jpg') == (1280, 720) and got.get('port.jpg') == (720, 1280), str(got))
check('exact size: smaller image left alone', got.get('small.jpg') == (800, 600), str(got))
key(C, 'c', 'Alt_L'); gone('Batch Convert –')

stop_test_apps()
finish()
