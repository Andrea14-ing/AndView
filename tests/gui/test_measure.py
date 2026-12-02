"""Measure board suite: scale from the sensor size (landscape, portrait, in-camera 16:9 crop),
from EXIF and from a reference length, magnification, Shift snapping, two-click placement,
dragging an end, Escape, delete, clear, CSV export, settings kept between sessions and
drawing the measurements on the image. Lengths are checked against the exact endpoints in the
exported CSV. Usage: python3 tests/gui/test_measure.py <work folder>"""
import os, sys, time, math, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image, TiffImagePlugin
from Xlib import X
from Xlib.ext import xtest

D = os.path.join(S, 'msr')
os.makedirs(D, exist_ok=True)
for name, size in (('grid.png', (3000, 2000)), ('portrait.png', (2000, 3000)), ('wide.png', (3000, 1688))):
    Image.new('RGB', size, (235, 235, 235)).save(os.path.join(D, name))
# EXIF focal plane resolution of a 36 x 24 mm sensor: 3000 px over 36 mm, in pixels per inch
ex = Image.Exif()
ifd = ex.get_ifd(0x8769)
ifd[0xA20E] = TiffImagePlugin.IFDRational(3000 / 36 * 25.4)
ifd[0xA20F] = TiffImagePlugin.IFDRational(2000 / 24 * 25.4)
ifd[0xA210] = 2
ifd[0xA002], ifd[0xA003] = 3000, 2000
Image.new('RGB', (3000, 2000), (235, 235, 235)).save(os.path.join(D, 'exif.jpg'), exif=ex)

CFG = os.path.join(S, 'cfg', 'andview')
ENV = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}


def settings(text=None):
    f = os.path.join(CFG, 'settings.ini')
    if text is None:
        return open(f).read() if os.path.exists(f) else ''
    os.makedirs(CFG, exist_ok=True)
    open(f, 'w').write('[main]\n' + text)


def launch(name):
    stop_test_apps(); time.sleep(0.8)
    subprocess.Popen(['./andview', os.path.join(D, name)], env=ENV, stdout=open(os.path.join(S, 't', 'msr_app.log'), 'a'),
                     stderr=subprocess.STDOUT)
    v = find(name + ' (')
    time.sleep(1.5)
    return v


def board(v):
    key(v, 'm')
    m = find('Measure')
    time.sleep(1.2)
    return m


# window positions of the controls (sensor mode / reference mode), as in msr_sensor.png, msr_ref.png
WIDTH, HEIGHT, EXIF_BTN, MAG = (1040, 131), (1040, 169), (1069, 207), (1070, 247)
KNOWN, USE_REF = (1060, 93), (1069, 131)
DELETE, CLEAR, CSV, DRAW, CLOSE = (920, 779), (1018, 779), (1207, 779), (1137, 836), (1240, 836)


def shift_drag(x1, y1, x2, y2):
    xtest.fake_input(d, X.KeyPress, kc('Shift_L')); d.sync()
    drag(x1, y1, x2, y2)
    xtest.fake_input(d, X.KeyRelease, kc('Shift_L')); d.sync(); time.sleep(0.3)


def set_field(pos, text):
    click(*pos); click(*pos); click(*pos)   # triple click selects the value
    key(M, 'a', 'Control_L')
    typetext(M, text); key(M, 'Tab'); time.sleep(0.5)


def csv(name):
    """the board's table saved as CSV: (scale line, rows as lists of floats)"""
    path = os.path.join(D, os.path.splitext(name)[0] + '_measurements.csv')
    if os.path.exists(path):
        os.remove(path)
    click(*CSV)
    fc = find('Save Measurements')
    if not fc:
        return '', []
    time.sleep(0.8); key(fc, 'Return'); gone('Save Measurements'); time.sleep(0.5)
    if not os.path.exists(path):
        return '', []
    lines = open(path).read().splitlines()
    rows = [[float(x) if x else None for x in l.split(',')] for l in lines if not l.startswith('#')]
    return lines[0], rows


def per_px(head):
    """the '1 px = k unit' value of the CSV header"""
    return float(head.rsplit('1 px = ', 1)[1].split()[0]) if '1 px = ' in head else 0


def near(a, b, tol=1e-3):
    return abs(a - b) <= tol * max(1, abs(b))


# ---------------------------------------------------------------- sensor size, full frame
settings('measure_mode=0\nmeasure_unit=1\nmeasure_sensor=17\nmeasure_sensor_w=36\nmeasure_sensor_h=24\nmeasure_magnification=1\n')
V = launch('grid.png')
base = area(V)   # the viewer alone: the board covers it while open
M = board(V)
check('board opens (M)', M is not None)
shot(M, None, 'msr_sensor.png')

shift_drag(150, 300, 700, 318)            # Shift: snapped level
drag(200, 500, 600, 640)                  # a free line
click(300, 600); move(500, 650); time.sleep(0.3); click(520, 660)   # two clicks
head, rows = csv('grid.png')
check('CSV export with the default name', len(rows) == 3, f'{len(rows)} rows')
k = per_px(head)
check('scale: 36 mm over 3000 px = 0.012 mm/px', near(k, 0.012), head)
if len(rows) == 3:
    r1, r2, r3 = rows
    check('Shift snaps the line level', abs(r1[2] - r1[4]) < 1e-6 and r1[8] is not None and r1[9] == 0, str(r1))
    check('length = pixels × scale', all(near(r[7], r[5] * 0.012) for r in rows), str([(r[5], r[7]) for r in rows]))
    check('Δx, Δy and angle agree with the endpoints',
          near(r2[8], abs(r2[3] - r2[1]) * 0.012) and near(r2[9], abs(r2[4] - r2[2]) * 0.012) and
          near(r2[6], math.degrees(math.atan2(-(r2[4] - r2[2]), r2[3] - r2[1])), 1e-2), str(r2))
    check('two clicks make a measurement', r3[5] > 50, str(r3))

    # drag the far end of measurement 1: its start stays, its length changes
    s = (200 - 150) / (r2[1] - r1[1])
    ex, ey = 150 + (r1[3] - r1[1]) * s, 300 + (r1[4] - r1[2]) * s
    drag(round(ex), round(ey), round(ex) + 100, round(ey) - 80)
    head, rows2 = csv('grid.png')
    check('dragging an end moves only that end', len(rows2) == 3 and rows2[0][1:3] == r1[1:3] and rows2[0][5] != r1[5],
          f'{r1[1:6]} -> {rows2[0][1:6] if rows2 else None}')

# Escape while placing the second point cancels that measurement only
click(400, 200); move(600, 250); time.sleep(0.3); key(M, 'Escape'); time.sleep(0.4)
head, rows = csv('grid.png')
check('Escape cancels the measurement being placed', find('Measure', 1.0) is not None and len(rows) == 3, f'{len(rows)} rows')

# magnification 0.5: lengths on the object are twice those on the sensor
set_field(MAG, '0.5')
head, rows = csv('grid.png')
check('magnification 0.5 doubles the lengths', near(per_px(head), 0.024) and 'magnification 0.5' in head, head)

# select measurement 2 by clicking its start on the image (the table moves with the info text), delete it
click(200, 500); time.sleep(0.3); click(*DELETE); time.sleep(0.4)
head, rows = csv('grid.png')
check('delete removes the selected measurement', len(rows) == 2 and [r[0] for r in rows] == [1, 3], str([r[0] for r in rows]))

# draw on the image: the viewer gets the image with the lines, undoable
click(*DRAW); gone('Measure'); time.sleep(1.0)
check('Draw on Image: lines in the image, marked modified', area(V) != base and title(V).startswith('*'), title(V))
shot(V, None, 'msr_drawn.png')
key(V, 'z', 'Control_L'); time.sleep(0.6)
check('undo removes them', area(V) == base and not title(V).startswith('*'), title(V))

# settings are kept: magnification 0.5 and the sensor come back
check('settings saved on close', 'measure_magnification=0.5' in settings() and 'measure_sensor_w=36' in settings(),
      settings().replace('\n', ' ')[-200:])
M = board(V)
drag(150, 300, 400, 300)
head, rows = csv('grid.png')
check('reopened board uses the saved scale', near(per_px(head), 0.024), head)
click(*CLEAR); time.sleep(0.3)
click(*CSV); time.sleep(1.0)
check('Clear All empties the table (nothing to save)', find('Save Measurements', 1.0) is None)
click(*CLOSE)
check('Close', gone('Measure'))

# ---------------------------------------------------------------- portrait and cropped images
settings('measure_mode=0\nmeasure_unit=1\nmeasure_sensor=17\nmeasure_sensor_w=36\nmeasure_sensor_h=24\n')
for name in ('portrait.png', 'wide.png'):
    V = launch(name); M = board(V)
    drag(150, 300, 400, 300)
    head, rows = csv(name)
    check(f'{name}: same 0.012 mm/px ({"sensor turned" if "portrait" in name else "16:9 crop"})', near(per_px(head), 0.012), head)
    if 'wide' in name:
        shot(M, None, 'msr_crop_note.png')
    click(*CLOSE); gone('Measure')

# ---------------------------------------------------------------- sensor size from EXIF
settings('measure_mode=0\nmeasure_unit=1\nmeasure_sensor=7\nmeasure_sensor_w=7.18\nmeasure_sensor_h=5.32\n')
V = launch('exif.jpg'); M = board(V)
click(*EXIF_BTN); time.sleep(0.5)
drag(150, 300, 400, 300)
head, rows = csv('exif.jpg')
check('sensor size from EXIF focal plane resolution: 36 × 24 mm', 'sensor 36.00 x 24.00 mm' in head and near(per_px(head), 0.012), head)
click(*CLOSE); gone('Measure')

# ---------------------------------------------------------------- reference length, in cm
settings('measure_mode=2\nmeasure_unit=2\n')
V = launch('grid.png'); M = board(V)
shot(M, None, 'msr_ref.png')
drag(150, 300, 700, 300)                  # the reference, selected after drawing
set_field(KNOWN, '5')
click(*USE_REF); time.sleep(0.4)
drag(150, 500, 450, 600)
head, rows = csv('grid.png')
ok = len(rows) == 2 and rows[0][7] is not None
check('reference: its own length is the known 5 cm', ok and near(rows[0][7], 5.0, 1e-4), str(rows[0] if rows else None))
check('reference: other lengths scale with it', ok and near(rows[1][7], rows[1][5] / rows[0][5] * 5.0, 1e-4) and 'cm' in head,
      f'{head} | {rows[1] if len(rows) > 1 else None}')
click(*CLOSE); gone('Measure')

finish()
