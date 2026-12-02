"""Edit Lab suite: channels, gray channel, every edge algorithm, invert, blur / sharpen,
brightness, kept steps that stack, undo step, reset to original, hold to see the original,
cancel and apply. The test image is two flat color halves, so flat areas and the edge between
them can be told apart. Usage: python3 tests/gui/test_lab.py <work folder>"""
import os, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image

D = os.path.join(S, 'lab')
os.makedirs(D, exist_ok=True)
W, H = 800, 600
LEFT, RIGHT = (200, 60, 30), (30, 150, 210)   # luminance 87 and 129: edges work on luminance
im = Image.new('RGB', (W, H), LEFT)
im.paste(RIGHT, (W // 2, 0, W, H))
im.save(os.path.join(D, 'halves.png'))

subprocess.Popen(['./andview', os.path.join(D, 'halves.png')], env={**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'},
                 stdout=open(os.path.join(S, 't', 'lab_app.log'), 'w'), stderr=subprocess.STDOUT)
V = find('halves.png (')
check('viewer opens', V is not None)
time.sleep(1.5)


def grab(wid):
    x, y, w, h = geom(wid)
    out = subprocess.run(['import', '-window', hex(wid), '-depth', '8', 'rgb:-'], capture_output=True,
                         env={**os.environ, 'DISPLAY': ':7'}).stdout
    return Image.frombytes('RGB', (w, h), out[:w * h * 3])


def bbox(img, xmax, colors):
    """box of the pixels having one of the given colors, left of xmax"""
    xs, ys = [], []
    for y in range(0, img.height, 3):
        for x in range(0, min(xmax, img.width), 3):
            if img.getpixel((x, y)) in colors:
                xs.append(x); ys.append(y)
    return (min(xs), min(ys), max(xs), max(ys)) if xs else None


def diff(a, b):
    return max(abs(p - q) for p, q in zip(a, b))


vb = bbox(grab(V), 10000, (LEFT, RIGHT))
def vpix(fx):   # viewer pixel at a fraction of the image width, mid height
    img = grab(V)
    return img.getpixel((vb[0] + round((vb[2] - vb[0]) * fx), (vb[1] + vb[3]) // 2))


key(V, 'l', 'Control_L', 'Shift_L')
L = find('Edit Lab')
check('edit lab opens (Ctrl+Shift+L)', L is not None)
if not L:
    finish(); sys.exit()
time.sleep(1.5)
lx, ly, lw, lh = geom(L)
shot(L, None, 'lab_open.png')
lb = bbox(grab(L), lw - 400, (LEFT, RIGHT))
check('preview shows the image', lb is not None, str(lb))


def at(fx, img=None):
    """preview pixel at a fraction of the image width, mid height (0.5 = the edge)"""
    img = img or grab(L)
    return img.getpixel((lb[0] + round((lb[2] - lb[0]) * fx), (lb[1] + lb[3]) // 2))


def press(x, y, wait=0.8):   # window coordinates of the lab, as in lab_open.png
    click(lx + x, ly + y); time.sleep(wait)


CH = {'All': 943, 'R': 1035, 'G': 1125, 'B': 1216}
EDGES = {'None': (941, 355), 'Sobel': (1034, 355), 'Prewitt': (1125, 355), 'Scharr': (1217, 355),
         'Roberts': (941, 391), 'Laplacian': (1034, 391), 'Canny': (1125, 391), 'DoG': (1217, 391)}
GRAY, INVERT, KEEP, UNDO, RESET = (909, 85), (909, 575), (945, 648), (1047, 648), (1169, 648)
BLUR_KNOB, BRIGHT_KNOB = (1121, 158), (1103, 237)
CANCEL, APPLY = (1161, 836), (1238, 836)

check('neutral preview equals the image', diff(at(0.25), LEFT) <= 1 and diff(at(0.75), RIGHT) <= 1, f'{at(0.25)} {at(0.75)}')

# channels
press(CH['R'], 52)
check('R channel: only red left', diff(at(0.25), (200, 0, 0)) <= 1 and diff(at(0.75), (30, 0, 0)) <= 1, f'{at(0.25)} {at(0.75)}')
press(CH['G'], 52)
check('G channel', diff(at(0.25), (0, 60, 0)) <= 1 and diff(at(0.75), (0, 150, 0)) <= 1, f'{at(0.25)} {at(0.75)}')
press(CH['B'], 52)
check('B channel', diff(at(0.25), (0, 0, 30)) <= 1 and diff(at(0.75), (0, 0, 210)) <= 1, f'{at(0.25)} {at(0.75)}')
press(*GRAY)
check('B channel as gray', diff(at(0.25), (30, 30, 30)) <= 1 and diff(at(0.75), (210, 210, 210)) <= 1, f'{at(0.25)} {at(0.75)}')
press(*GRAY); press(CH['All'], 52)
check('All: back to the color image', diff(at(0.25), LEFT) <= 1)

# every edge algorithm: flat areas black, the boundary bright
for name in ('Sobel', 'Prewitt', 'Scharr', 'Roberts', 'Laplacian', 'Canny', 'DoG'):
    press(*EDGES[name])
    img = grab(L)
    edge = max(max(at(0.5 + d / (lb[2] - lb[0]), img)) for d in range(-4, 5))
    check(f'{name}: flat areas dark, edge bright', max(at(0.25, img)) <= 5 and max(at(0.75, img)) <= 5 and edge >= 30,
          f'flat {at(0.25, img)} {at(0.75, img)} edge max {edge}')
    if name == 'Canny':
        shot(L, None, 'lab_canny.png')
press(*INVERT)
check('Invert: dark edges on white', min(at(0.25)) >= 250, str(at(0.25)))
press(*INVERT); press(*EDGES['None'])
check('None: no edge detection', diff(at(0.25), LEFT) <= 1)

# blur / sharpen
press(*BLUR_KNOB, 0.3); key(L, 'Home'); time.sleep(1.0)
img = grab(L)
near = at(0.5 - 3 / (lb[2] - lb[0]), img)
check('blur: the boundary softens', diff(near, LEFT) >= 20 and diff(at(0.25, img), LEFT) <= 1, f'{near}')
key(L, 'End'); time.sleep(1.0)
img = grab(L)
halo = max(diff(at(0.5 - k / (lb[2] - lb[0]), img), LEFT) for k in (1, 2, 3))
check('sharpen: halo along the boundary', halo >= 10, f'largest change near the boundary {halo}')
key(L, 'Home')   # on a horizontal GTK scale Page_Down moves right (+10)
for _ in range(10): key(L, 'Page_Down')
time.sleep(0.8)
check('blur / sharpen back at 0', diff(at(0.5 - 2 / (lb[2] - lb[0])), LEFT) <= 1)

# brightness
press(*BRIGHT_KNOB, 0.3); key(L, 'Page_Down'); key(L, 'Page_Down'); key(L, 'Page_Down'); time.sleep(0.8)
check('brightness: image brighter', sum(at(0.25)) > sum(LEFT) + 60, str(at(0.25)))

# steps: keep brightness, then R channel on top; undo returns to editing it
press(*KEEP)
check('keep step: controls reset, result kept', sum(at(0.25)) > sum(LEFT) + 60, str(at(0.25)))
kept = at(0.25)
press(CH['R'], 52)
check('second step works on the kept result', at(0.25)[1] == 0 and at(0.25)[0] == kept[0], f'{kept} -> {at(0.25)}')
press(*KEEP); press(*EDGES['Sobel'])
check('three steps stack: brightness, R, edges', max(at(0.25)) <= 5, str(at(0.25)))
press(*EDGES['None']); press(*UNDO)
check('undo step: back to editing the R step', diff(at(0.25), (kept[0], 0, 0)) <= 1, str(at(0.25)))

# hold the left button on the image: the original
x0 = lx + (lb[0] + lb[2]) // 4
move(x0, ly + (lb[1] + lb[3]) // 2)
from Xlib import X
from Xlib.ext import xtest
xtest.fake_input(d, X.ButtonPress, 1); d.sync(); time.sleep(0.6)
held = at(0.25)
xtest.fake_input(d, X.ButtonRelease, 1); d.sync(); time.sleep(0.6)
check('hold on the image: original shown, release: edit back', diff(held, LEFT) <= 1 and diff(at(0.25), (kept[0], 0, 0)) <= 1,
      f'{held} {at(0.25)}')

press(*RESET)
check('reset to original', diff(at(0.25), LEFT) <= 1 and diff(at(0.75), RIGHT) <= 1)

# cancel leaves the viewer image alone
press(CH['R'], 52); press(*CANCEL)
check('cancel: lab closes, image unchanged', gone('Edit Lab') and not title(V).startswith('*') and diff(vpix(0.25), LEFT) <= 1,
      title(V))

# apply: gray G channel after a kept Sobel step on the full image
key(V, 'l', 'Control_L', 'Shift_L'); L = find('Edit Lab'); time.sleep(1.5)
press(CH['G'], 52); press(*GRAY); press(*KEEP); press(*EDGES['Sobel']); press(*INVERT)
press(*APPLY, 1.5)
gone('Edit Lab'); time.sleep(0.8)
check('apply: steps replayed on the image', title(V).startswith('*') and min(vpix(0.25)) >= 250, f'{vpix(0.25)} {title(V)}')
key(V, 'z', 'Control_L'); time.sleep(0.6)
check('undo in the viewer restores the image', diff(vpix(0.25), LEFT) <= 1 and not title(V).startswith('*'), title(V))

# Escape closes without applying
key(V, 'l', 'Control_L', 'Shift_L'); L = find('Edit Lab'); time.sleep(1.5)
press(CH['R'], 52); key(L, 'Escape')
check('Escape cancels', gone('Edit Lab') and not title(V).startswith('*'), title(V))

stop_test_apps()
finish()
