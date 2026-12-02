"""Batch operations on the selection only, rename by EXIF date with @ text, Save As with file
type and per-format options. Usage: python3 tests/gui/test_save.py <work folder>"""
import os, re, sys, time, shutil, subprocess, time as _t
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image
GT = os.path.join(S, 'bt')


def ident(p, fmt):
    return subprocess.run(['identify', '-format', fmt, p], capture_output=True, text=True).stdout


# fresh fixtures, isolated settings
shutil.rmtree(GT, ignore_errors=True); os.makedirs(GT)
shutil.rmtree(os.path.join(S, 'cfg'), ignore_errors=True)
dates = {'IMG_0001.jpg': '2024:05:01 12:34:56', 'IMG_0002.jpg': '2024:05:01 12:35:10', 'IMG_0003.jpg': '2023:12:24 08:00:00'}
for i, (n, dt) in enumerate(dates.items()):
    im = Image.new('RGB', (800, 600), (40 * i + 60, 120, 200 - 40 * i))
    for x in range(0, 800, 8): im.paste((255, 0, 0), (x, 300, x + 4, 340))   # fine red detail for subsampling
    ex = Image.Exif(); ex.get_ifd(0x8769)[36867] = dt; im.save(os.path.join(GT, n), quality=90, exif=ex)
Image.new('RGB', (640, 480), (200, 80, 80)).save(os.path.join(GT, 'noexif.png'))
tm = _t.mktime((2022, 7, 15, 18, 5, 9, 0, 0, -1)); os.utime(os.path.join(GT, 'noexif.png'), (tm, tm))
env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark', 'XDG_CONFIG_HOME': os.path.join(S, 'cfg')}
subprocess.Popen(['./andview', GT], env=env, stdout=open(os.path.join(S, 't', 'gui_save.log'), 'w'), stderr=subprocess.STDOUT)
B = find('/bt – AndView'); time.sleep(1.5)
check('browser opens', B is not None)

# --- nothing selected: batch commands refuse instead of taking the whole folder
for k, name in (('b', 'Batch Convert'), ('m', 'Batch Rename')):
    key(B, k, 'Control_L'); time.sleep(0.8)
    q = [w for w, t in wins() if t == '']
    check(f'{name} with no selection asks to select first', q and not find(name, 0.5))
    if q: key(q[0], 'Return'); time.sleep(0.4)

# --- rename only the two selected, with date + text + name
click(390, 200); click(565, 200, ('Control_L',)); time.sleep(0.3)
key(B, 'm', 'Control_L'); N = find('Batch Rename –'); time.sleep(0.8)
check('Batch Rename counts only the selection', N is not None and '2 files' in title(N), N and title(N))
if N:
    x, y, w, h = geom(N); click(x + 400, y + 111); typetext(N, 'roma'); time.sleep(0.3)
    key(N, 'r', 'Alt_L'); gone('Batch Rename –'); time.sleep(0.8)
names = sorted(os.listdir(GT))
check('files named YYYY-MM-DD_hhmmss_@_* from EXIF', names == ['2024-05-01_123456_roma_IMG_0001.jpg',
      '2024-05-01_123510_roma_IMG_0002.jpg', 'IMG_0003.jpg', 'noexif.png'], str(names))

# --- no EXIF: file date, empty text collapses
click(912, 200); key(B, 'm', 'Control_L'); N = find('Batch Rename –'); time.sleep(0.8)
if N:
    x, y, w, h = geom(N); click(x + 400, y + 111)
    key(N, 'a', 'Control_L'); key(N, 'BackSpace'); time.sleep(0.3)
    key(N, 'r', 'Alt_L'); gone('Batch Rename –'); time.sleep(0.8)
check('no EXIF: uses the file date, empty @ leaves no double separator',
      os.path.exists(os.path.join(GT, '2022-07-15_180509_noexif.png')), str(sorted(os.listdir(GT))))

# --- batch convert counts and writes only the selection
click(390, 200); click(565, 200, ('Control_L',)); time.sleep(0.3)
before = set(os.listdir(GT))
key(B, 'b', 'Control_L'); C = find('Batch Convert –'); time.sleep(0.8)
check('Batch Convert counts only the selection', C is not None and '2 images' in title(C), C and title(C))
if C:
    shot(C, None, 'gs_convert.png')
    key(C, 's', 'Alt_L'); time.sleep(3)
    new = sorted(set(os.listdir(GT)) - before)
    check('Batch Convert wrote exactly the selected images', new == ['2022-07-15_180509_noexif.jpg', '2024-05-01_123456_roma_IMG_0001-2.jpg'], str(new))
    key(C, 'c', 'Alt_L'); gone('Batch Convert –')

# --- Save As: choose PNG from the file type list, extension follows
key(B, 'q', 'Control_L'); time.sleep(0.8)
subprocess.Popen(['./andview', os.path.join(GT, 'IMG_0003.jpg')], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
V = find('IMG_0003.jpg ('); time.sleep(1.0)
key(V, 's', 'Control_L', 'Shift_L'); F = find('Save As'); time.sleep(1.0)
fx, fy, fw, fh = geom(F)
click(fx + 170, fy + fh - 110); time.sleep(0.6); key(F, 'Down'); key(F, 'Return'); time.sleep(0.6)   # File type
shot(F, None, 'gs_saveas_png.png')
click(fx + 500, fy + 27); key(F, 'Return'); gone('Save As'); time.sleep(1.2)
p = os.path.join(GT, 'IMG_0003.png')
check('Save As PNG: extension follows the file type, file is PNG', os.path.exists(p) and ident(p, '%m') == 'PNG',
      str(sorted(os.listdir(GT))))

# --- Save As JPEG 4:4:4 progressive under a new name
key(V, 's', 'Control_L', 'Shift_L'); F = find('Save As'); time.sleep(1.0)
fx, fy, fw, fh = geom(F)
key(F, 'a', 'Control_L'); typetext(F, 'out444')
# bottom rows of the dialog: File type and chroma subsampling, then Color profile and Progressive.
# The wheel over a list steps through it and stops at the first item: JPEG, then 4:4:4.
def wheel_up(x, y, n):
    move(x, y)
    for _ in range(n):
        xtest.fake_input(d, X.ButtonPress, 4); xtest.fake_input(d, X.ButtonRelease, 4); d.sync(); time.sleep(0.15)
from Xlib import X
from Xlib.ext import xtest
wheel_up(fx + 170, fy + fh - 110, 8); time.sleep(0.5)
wheel_up(fx + 762, fy + fh - 110, 4); time.sleep(0.4)
click(fx + 385, fy + fh - 75); time.sleep(0.3)
shot(F, None, 'gs_saveas_jpg.png')
click(fx + 500, fy + 27); key(F, 'Return'); gone('Save As'); time.sleep(1.2)
p = os.path.join(GT, 'out444.jpg')
check('Save As JPEG 4:4:4 progressive', os.path.exists(p) and ident(p, '%[jpeg:sampling-factor] %[interlace]') == '1x1,1x1,1x1 JPEG',
      ident(p, '%[jpeg:sampling-factor] %[interlace]') if os.path.exists(p) else str(sorted(os.listdir(GT))))
ini = open(os.path.join(S, 'cfg', 'andview', 'settings.ini')).read() if os.path.exists(os.path.join(S, 'cfg', 'andview', 'settings.ini')) else ''
check('options remembered in settings', 'jpeg_subsampling=0' in ini and 'jpeg_progressive=1' in ini, ini.replace('\n', ' ')[:200])
q = os.path.join(GT, '2024-05-01_123456_roma_IMG_0001-2.jpg')
check('Batch Convert keeps the EXIF date', os.path.exists(q) and ident(q, '%[EXIF:DateTimeOriginal]') == '2024:05:01 12:34:56', ident(q, '%[EXIF:DateTimeOriginal]'))
finish()
