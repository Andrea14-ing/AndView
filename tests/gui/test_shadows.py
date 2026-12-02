"""Shadows / Highlights suite: the image does not move when the dialog opens, each correction
stays inside its tonal range, midtone contrast keeps black and white, saturation leaves gray
alone, and the affected-areas mask is preview only. The test image is a gray ramp (top) and a
tinted ramp (bottom) inside a green frame, with flat black and white zones at its ends.
Samples are taken left of and above the dialog, which covers the bottom-right corner. Usage: python3 tests/gui/test_shadows.py <work folder>"""
import os, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image

D = os.path.join(S, 'sh')
os.makedirs(D, exist_ok=True)
W, H = 1000, 600
im = Image.new('RGB', (W, H), (0, 255, 0))
px = im.load()
R0, R1 = 150, 850   # the ramp; flat black before, flat white after
for x in range(4, W - 4):
    l = round(min(max((x - R0) * 255 / (R1 - R0), 0), 255))
    for y in range(4, H // 2):
        px[x, y] = (l, l, l)
    for y in range(H // 2, H - 4):
        px[x, y] = (l, round(l * 0.6), round(l * 0.3))
im.save(os.path.join(D, 'ramp.png'))

subprocess.Popen(['./andview', os.path.join(D, 'ramp.png')], env={**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'},
                 stdout=open(os.path.join(S, 't', 'sh_app.log'), 'w'), stderr=subprocess.STDOUT)
V = find('ramp.png (')
check('viewer opens', V is not None)
time.sleep(1.5)


def grab(wid):
    """the whole window as a PIL image"""
    x, y, w, h = geom(wid)
    out = subprocess.run(['import', '-window', hex(wid), '-depth', '8', 'rgb:-'], capture_output=True, env={**os.environ, 'DISPLAY': ':7'}).stdout
    return Image.frombytes('RGB', (w, h), out[:w * h * 3])


def frame(img):
    """screen box of the image: the extent of its green frame"""
    xs, ys = [], []
    for y in range(0, img.height, 2):
        for x in range(0, img.width, 2):
            if img.getpixel((x, y)) == (0, 255, 0):
                xs.append(x); ys.append(y)
    return min(xs), min(ys), max(xs), max(ys)


base = grab(V)
x0, y0, x1, y1 = frame(base)
sc = (x1 - x0) / (W - 1)


def at(img, level, gray=True):
    """pixel of the ramp at a given level, in the gray (top) or tinted (bottom) half;
    'black' and 'white' are the middle of the flat zones"""
    ix = {'black': R0 / 2, 'white': (R1 + W) / 2}.get(level)
    x = x0 + round((ix if ix is not None else R0 + level * (R1 - R0) / 255) * sc)
    y = y0 + round((H * (0.2 if gray else 0.75)) * sc)
    return img.getpixel((x, y))


def diff(a, b):
    return max(abs(p - q) for p, q in zip(a, b))


def opendlg():
    key(V, 'h', 'Control_L', 'Shift_L')
    dl = find('Shadows / Highlights')
    time.sleep(0.6)
    return dl


def tabs(dl, n):
    for _ in range(n):
        key(dl, 'Tab')


def close(dl, ok=False):
    key(dl, 'o', 'Alt_L') if ok else key(dl, 'Escape')
    gone('Shadows / Highlights'); time.sleep(0.5)


# opening the dialog moves nothing: the image keeps its place
left = shot(V, f'{x0 + 200}x{y1 - y0}+0+{y0}')
dl = opendlg()
check('dialog opens', dl is not None)
x, y, w, h = geom(dl)
shot(dl, None, 'sh_dialog.png')
check('dialog in the corner, image not shifted', x > 300 and shot(V, f'{x0 + 200}x{y1 - y0}+0+{y0}') == left, f'dialog at {x},{y}')
check('neutral values leave the image unchanged', diff(at(grab(V), 30), at(base, 30)) == 0)

# shadows +100, range down to its minimum (level 10): only the darkest levels move
key(dl, 'End'); tabs(dl, 1); key(dl, 'Home'); time.sleep(0.8)
pv = grab(V)
check('shadows: darkest levels lifted', at(pv, 'black')[0] > at(base, 'black')[0] + 40, f"{at(base, 'black')} -> {at(pv, 'black')}")
check('shadows: levels beyond the range untouched', all(diff(at(pv, l), at(base, l)) <= 1 for l in (60, 128, 200)),
      str([(at(base, l), at(pv, l)) for l in (60, 128, 200)]))
# widen the range: mid levels now lift too
key(dl, 'End'); time.sleep(0.8)
wide = grab(V)
check('shadows: wider range reaches the midtones', at(wide, 60)[0] > at(pv, 60)[0] + 5, f'{at(pv, 60)} -> {at(wide, 60)}')

# the affected-areas mask: preview only
tabs(dl, 6); key(dl, 'space'); time.sleep(0.8)
mk = grab(V)
p = at(mk, 20)
check('mask: shadow areas shown in blue', p[2] > p[0] + 60, str(p))
key(dl, 'space'); time.sleep(0.8)
check('mask off: back to the corrected preview', diff(at(grab(V), 60), at(wide, 60)) <= 1)
key(dl, 'space'); time.sleep(0.5)
close(dl, ok=True)
res = grab(V)
r = at(res, 60)
check('applied result is the correction, never the mask', diff(r, at(wide, 60)) <= 1 and title(V).startswith('*'), f'{r} {title(V)}')
key(V, 'z', 'Control_L'); time.sleep(0.5)
check('undo restores', diff(at(grab(V), 60), at(base, 60)) == 0)

# highlights +100, range from level 245: only the brightest levels come down
dl = opendlg()
tabs(dl, 2); key(dl, 'End'); tabs(dl, 1); key(dl, 'End'); time.sleep(0.8)
pv = grab(V)
check('highlights: brightest levels recovered', at(pv, 'white')[0] < at(base, 'white')[0] - 30, f"{at(base, 'white')} -> {at(pv, 'white')}")
check('highlights: levels below the range untouched', all(diff(at(pv, l), at(base, l)) <= 1 for l in (30, 128, 200)),
      str([(at(base, l), at(pv, l)) for l in (30, 128, 200)]))
shot(dl, None, 'sh_dialog_highlights.png')
close(dl)

# midtone contrast: midtones spread, black and white stay
dl = opendlg()
tabs(dl, 5); key(dl, 'End'); time.sleep(0.8)
pv = grab(V)
check('contrast: dark midtones darker, light midtones lighter',
      at(pv, 70)[0] < at(base, 70)[0] - 8 and at(pv, 185)[0] > at(base, 185)[0] + 8,
      f'{at(base, 70)}->{at(pv, 70)} {at(base, 185)}->{at(pv, 185)}')
check('contrast: black and white unchanged', diff(at(pv, 'black'), at(base, 'black')) <= 2 and diff(at(pv, 'white'), at(base, 'white')) <= 2)
close(dl)

# saturation: the tinted ramp changes, the gray ramp does not
dl = opendlg()
tabs(dl, 6); key(dl, 'End'); time.sleep(0.8)
pv = grab(V)
b, a = at(base, 110, False), at(pv, 110, False)
check('saturation: colors more saturated', (a[0] - a[2]) > (b[0] - b[2]) + 20, f'{b} -> {a}')
check('saturation: gray stays gray', diff(at(pv, 110), at(base, 110)) <= 1)
key(dl, 'Home'); time.sleep(0.8)
a = at(grab(V), 110, False)
check('saturation -100: colors become gray', max(a) - min(a) <= 3, str(a))
close(dl)

stop_test_apps()
finish()
