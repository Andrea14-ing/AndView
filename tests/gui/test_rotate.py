"""Rotate / Straighten board: grid, arrow keys, auto crop size, straighten line (horizontal and
vertical), plus the viewer's batch menu entries. Usage: python3 tests/gui/test_rotate.py <work folder>"""
import os, re, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
GT = os.path.join(S, 'rtest')
import math
from PIL import Image

def dark_fit(png, region, vertical=False):
    """least-squares fit of the black line inside region (x0, y0, x1, y1); returns angle in degrees and endpoints"""
    im = Image.open(png).convert('RGB'); px = im.load()
    x0, y0, x1, y1 = region
    pts = [(x, y) for y in range(y0, y1) for x in range(x0, x1) if max(px[x, y]) < 12]
    if len(pts) < 50:
        return None
    if vertical:
        pts = [(y, x) for x, y in pts]
    n = len(pts); mx = sum(p[0] for p in pts) / n; my = sum(p[1] for p in pts) / n
    sxx = sum((p[0] - mx) ** 2 for p in pts); sxy = sum((p[0] - mx) * (p[1] - my) for p in pts)
    a = sxy / sxx; lo = min(p[0] for p in pts) + 15; hi = max(p[0] for p in pts) - 15
    e = [(lo, my + a * (lo - mx)), (hi, my + a * (hi - mx))]
    if vertical:
        e = [(y, x) for x, y in e]
    return math.degrees(math.atan(a)), e

def expect(w, h, deg):
    a = math.radians(deg); s, c = abs(math.sin(a)), abs(math.cos(a))
    k = min(w / (w * c + h * s), h / (w * s + h * c)); return int(w * k - 1e-6), int(h * k - 1e-6)

def vtitle():
    return title(V)

env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
subprocess.Popen(['./andview', os.path.join(GT, 'tilt_h.png')], env=env,
                 stdout=open(os.path.join(S, 't', 'gui_rot.log'), 'w'), stderr=subprocess.STDOUT)
V = find('tilt_h.png ('); time.sleep(1.2)
check('viewer opens', V is not None, vtitle())
gx, gy, gw, gh = geom(V)
shot(V, None, 'rot_v0.png')
fit = dark_fit(os.path.join(S, 't', 'rot_v0.png'), (0, 40, gw, gh - 30))
check('test image line is tilted ~5° on screen', fit and abs(fit[0] - 5) < 0.6, fit and f'{fit[0]:.2f}')

# --- board opens, grid toggles
key(V, 'r', 'Control_L', 'Shift_L'); R = find('Rotate / Straighten'); time.sleep(0.8)
check('Rotate board opens (Ctrl+Shift+R)', R is not None)
rx, ry, rw, rh = geom(R)
time.sleep(0.4); h0 = shot(R); key(R, 'g'); time.sleep(0.4); h1 = shot(R); key(R, 'g'); time.sleep(0.4); h2 = shot(R)
check('G toggles the guide grid', h0 != h1 and h0 == h2)

# --- arrow keys + cancel keeps image
key(R, 'Right', 'Shift_L'); key(R, 'Right', 'Shift_L'); key(R, 'Right', 'Shift_L')
check('arrow keys rotate the preview', shot(R) != h0)
key(R, 'Escape'); check('Escape closes the board', gone('Rotate / Straighten'))
time.sleep(0.4); check('Cancel leaves the image unmodified', not vtitle().startswith('*'), vtitle())

# --- 3° with keys + Enter applies auto crop (keep aspect)
key(V, 'r', 'Control_L', 'Shift_L'); R = find('Rotate / Straighten'); time.sleep(0.8)
for _ in range(3): key(R, 'Right', 'Shift_L')
key(R, 'Return'); gone('Rotate / Straighten'); time.sleep(1.0)
check('Enter applies 3° with auto crop (keep aspect)', dims(vtitle()) == expect(1200, 800, 3) and vtitle().startswith('*'),
      f'{vtitle()} expected {expect(1200, 800, 3)}')
key(V, 'z', 'Control_L'); time.sleep(0.8)
check('undo restores the original', dims(vtitle()) == (1200, 800) and not vtitle().startswith('*'), vtitle())

# --- straighten line along the tilted line
key(V, 'r', 'Control_L', 'Shift_L'); R = find('Rotate / Straighten'); time.sleep(0.8)
rx, ry, rw, rh = geom(R)
shot(R, None, 'rot_b0.png')
f = dark_fit(os.path.join(S, 't', 'rot_b0.png'), (0, 90, rw, rh - 50))
check('board shows the tilted line', f is not None and abs(f[0] - 5) < 0.8, f and f'{f[0]:.2f}')
if f:
    (ax, ay), (bx, by) = f[1]
    drag(int(rx + ax), int(ry + ay), int(rx + bx), int(ry + by)); time.sleep(0.5)
    shot(R, None, 'rot_b1.png')
    f2 = dark_fit(os.path.join(S, 't', 'rot_b1.png'), (0, 90, rw, rh - 50))
    check('straighten line makes the line level in the preview', f2 is not None and abs(f2[0]) < 0.35, f2 and f'{f2[0]:.2f}')
    key(R, 'a', 'Alt_L'); gone('Rotate / Straighten'); time.sleep(1.2)
    t = vtitle(); e = expect(1200, 800, -5)
    dd = dims(t)
    check('Apply: result auto-cropped for ~-5°', dd and abs(dd[0] - e[0]) <= 12 and abs(dd[1] - e[1]) <= 8, f'{t} expected ~{e}')
    gx, gy, gw, gh = geom(V)
    shot(V, None, 'rot_v1.png')
    f3 = dark_fit(os.path.join(S, 't', 'rot_v1.png'), (0, 40, gw, gh - 30))
    check('viewer: line is now horizontal', f3 is not None and abs(f3[0]) < 0.35, f3 and f'{f3[0]:.2f}')
    im = Image.open(os.path.join(S, 't', 'rot_v1.png')).convert('RGB')
    key(V, 'z', 'Control_L'); time.sleep(0.6)

# --- vertical straightening on the second image (Auto mode)
key(V, 'Right'); time.sleep(1.0)
check('next image is tilt_v', 'tilt_v.png' in vtitle(), vtitle())
key(V, 'r', 'Control_L', 'Shift_L'); R = find('Rotate / Straighten'); time.sleep(0.8)
rx, ry, rw, rh = geom(R)
shot(R, None, 'rot_c0.png')
f = dark_fit(os.path.join(S, 't', 'rot_c0.png'), (0, 90, rw, rh - 50), vertical=True)
check('board shows the leaning vertical line', f is not None and abs(abs(f[0]) - 4) < 0.8, f and f'{f[0]:.2f}')
if f:
    (ax, ay), (bx, by) = f[1]
    drag(int(rx + ax), int(ry + ay), int(rx + bx), int(ry + by)); time.sleep(0.5)
    shot(R, None, 'rot_c1.png')
    f2 = dark_fit(os.path.join(S, 't', 'rot_c1.png'), (0, 90, rw, rh - 50), vertical=True)
    check('Auto line mode makes a near-vertical line upright', f2 is not None and abs(f2[0]) < 0.35, f2 and f'{f2[0]:.2f}')
    key(R, 'Escape'); gone('Rotate / Straighten')

# --- batch dialogs from the viewer Tools menu: nothing selected in the browser -> the image shown
key(V, 't', 'Alt_L'); time.sleep(0.5); key(V, 'b'); B = find('Batch Convert –'); time.sleep(0.5)
check('viewer Tools > Batch Convert takes the shown image', B is not None and '1 image' in title(B), B and title(B))
if B:
    key(B, 'Escape'); gone('Batch Convert –')
key(V, 't', 'Alt_L'); time.sleep(0.5); key(V, 'n'); N = find('Batch Rename –'); time.sleep(0.5)
check('viewer Tools > Batch Rename takes the shown image', N is not None and '1 file' in title(N), N and title(N))
if N:
    key(N, 'r', 'Alt_L'); gone('Batch Rename –'); time.sleep(1.2)
    names = sorted(os.listdir(GT))
    check('batch rename renamed only that file', len(names) == 2 and 'tilt_h.png' in names and
          any(re.match(r'\d{4}-\d\d-\d\d_\d{6}_tilt_v\.png', n) for n in names), str(names))
    check('viewer follows the new name', '_tilt_v.png' in vtitle(), vtitle())
    key(V, 'Left'); time.sleep(0.8)
    check('viewer can still browse', 'tilt_h.png' in vtitle() and dims(vtitle()) == (1200, 800), vtitle())

key(V, 'w', 'Control_L'); Bw = find('/rtest – AndView')
check('browser shows after closing viewer', Bw is not None)
if Bw:
    click(390, 200); time.sleep(0.3)
    key(Bw, 'm', 'Control_L'); N = find('Batch Rename –')
    check('browser Ctrl+M still opens Batch Rename', N is not None)
    if N: key(N, 'Escape'); gone('Batch Rename –')
    key(Bw, 'b', 'Control_L'); B = find('Batch Convert –')
    check('browser Ctrl+B still opens Batch Convert', B is not None)
    if B: key(B, 'Escape'); gone('Batch Convert –')
    key(Bw, 'q', 'Control_L')
finish()
