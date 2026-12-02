"""Retouch board, measured on the saved results: the panel keeps its width when the window grows,
the sharpen brush sharpens visibly without washing colors out and does not pile up within a
stroke, film grain (monochrome, color, size) and undo; Restore Original on the whole image; Adjust > Noise Reduction. RT_ONLY=layout,sharpen,
grain,restore,denoise runs only those parts. The test image has a noisy gray half and a blurred color-stripe half inside a magenta frame.
Usage (from the project root): python3 tests/gui/test_retouch.py <work folder>"""
import os, sys, time, random, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image, ImageChops, ImageFilter, ImageStat

D = os.path.join(S, 'rt')
shutil.rmtree(D, ignore_errors=True); os.makedirs(D)
W, H = 1600, 1200
random.seed(7)
im = Image.new('RGB', (W, H), (128, 128, 128))
noise = Image.effect_noise((W // 2, H), 12).point(lambda v: v)           # gray noise around 128
im.paste(Image.merge('RGB', [noise] * 3), (0, 0))
stripes = Image.new('RGB', (W // 2, H))
cols = [(200, 60, 50), (40, 150, 200), (230, 200, 60), (60, 160, 80), (150, 60, 170), (240, 240, 240), (30, 30, 40)]
for i, x in enumerate(range(0, W // 2, 24)):
    stripes.paste(cols[i % len(cols)], (x, 0, x + 24, H))
im.paste(stripes.filter(ImageFilter.GaussianBlur(2.0)), (W // 2, 0))
for k in range(8):   # magenta frame to find the image on screen
    im.paste((255, 0, 255), (0, k, W, k + 1)); im.paste((255, 0, 255), (0, H - 1 - k, W, H - k))
    im.paste((255, 0, 255), (k, 0, k + 1, H)); im.paste((255, 0, 255), (W - 1 - k, 0, W - k, H))
PRISTINE = os.path.join(D, 'pristine.png'); im.save(PRISTINE)
F = os.path.join(D, 'rt.png')
env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
SHARPEN, GRAIN = (211, 273), (75, 310)
WHOLE_GRAIN, GRAIN_SIZE, MONO, RESTORE = (142, 674), (243, 571), (113, 641), (211, 384)


def grab(wid):
    x, y, w, h = geom(wid)
    out = subprocess.run(['import', '-window', hex(wid), '-depth', '8', 'rgb:-'], capture_output=True, env=env).stdout
    return Image.frombytes('RGB', (w, h), out[:w * h * 3])


def magenta(p): return p[0] > 180 and p[1] < 90 and p[2] > 180   # also when scaled and blended


def frame(img):
    xs = [x for x in range(img.width) if magenta(img.getpixel((x, img.height // 2)))]
    ys = [y for y in range(img.height) if magenta(img.getpixel(((min(xs) + max(xs)) // 2, y)))] if xs else []
    return (min(xs), min(ys), max(xs), max(ys)) if xs and ys else None


def board():
    """fresh copy of the image in the viewer, retouch board open: (window, image->screen mapping)"""
    stop_test_apps(); time.sleep(0.4)
    shutil.copy(PRISTINE, F)
    subprocess.Popen(['./andview', F], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    V = find('rt.png (', 10); time.sleep(1.2)
    key(V, 'c'); R = find('Retouch Board', 8); time.sleep(1.5)
    rx, ry, rw, rh = geom(R)
    fr = frame(grab(R))
    s = (fr[2] - fr[0]) / (W - 1)
    to = lambda ix, iy: (rx + fr[0] + round(ix * s), ry + fr[1] + round(iy * s))
    return V, R, (rx, ry), to


def tool(R, org, xy):
    click(org[0] + xy[0], org[1] + xy[1]); time.sleep(0.4)


def stroke(to, x0, y0, x1, y1):
    a, b = to(x0, y0), to(x1, y1); drag(a[0], a[1], b[0], b[1]); time.sleep(0.3)


def wait_for(cond, timeout=10.0):
    end = time.time() + timeout
    while time.time() < end and not cond():
        time.sleep(0.2)


def apply_and_save(V, R):
    key(R, 'a', 'Alt_L'); gone('Retouch Board')
    wait_for(lambda: title(V).startswith('*'))              # the edit has reached the viewer
    m0 = os.path.getmtime(F)
    key(V, 's', 'Control_L'); time.sleep(0.8)
    c = [w for w, t in wins() if t == '']
    if c: key(c[-1], 'o', 'Alt_L')
    wait_for(lambda: os.path.getmtime(F) != m0 and not title(V).startswith('*'))   # written
    time.sleep(0.3)
    return Image.open(F).convert('RGB')


LAPLACE = ImageFilter.Kernel((3, 3), [-1, -1, -1, -1, 8, -1, -1, -1, -1], scale=1, offset=128)


def sharp(img):
    """rms of the luminance laplacian; FIND_EDGES would clip its negative half and hide most of it"""
    f = img.convert('L').filter(LAPLACE)
    st = ImageStat.Stat(f.crop((1, 1, f.width - 1, f.height - 1)))   # the filter leaves the border pixels as they are
    return (st.stddev[0] ** 2 + (st.mean[0] - 128) ** 2) ** 0.5


def chroma_lost(a, b):
    pa, pb = list(a.getdata()), list(b.getdata())
    sel = [(x, y) for x, y in zip(pa, pb) if max(x) - min(x) > 40]
    return sum((max(x) - min(x)) - (max(y) - min(y)) for x, y in sel) / max(1, len(sel))


def mdiff(a, b): return sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3


orig = Image.open(PRISTINE).convert('RGB')
BAND = (900, 590, 1500, 610)          # stripes, inside the sharpened band (y = 600)
FLAT = (60, 100, 700, 1100)           # noisy gray half

ONLY = [x for x in os.environ.get('RT_ONLY', '').split(',') if x]   # e.g. RT_ONLY=grain,restore,denoise
want = lambda part: not ONLY or part in ONLY


if want('layout'):
    # 1. the panel keeps its width when the window grows: the image gets the room
    V, R, org, to = board()
    time.sleep(0.5); x0 = frame(grab(R))
    win = d.create_resource_object('window', R); win.configure(x=0, y=0, width=1400, height=950); d.sync(); time.sleep(1.2)
    x1 = frame(grab(R))
    check('larger window: the image grows, the panel does not', x1 and x0 and x0[2] - x0[0] > 800 and (x1[2] - x1[0]) - (x0[2] - x0[0]) > 100
          and x1[2] - x1[0] >= 1090,
          f'image width {x0[2] - x0[0]} -> {x1[2] - x1[0]}, left edge {x1[0]}')

if want('sharpen'):
    # 2. one sharpen stroke, one way
    V, R, org, to = board(); tool(R, org, SHARPEN)
    stroke(to, 850, 600, 1550, 600)
    one = apply_and_save(V, R).crop(BAND)
    o = orig.crop(BAND)
    check('sharpen: one stroke sharpens visibly (≥ +40%)', sharp(one) >= 1.4 * sharp(o), f'{sharp(o):.1f} -> {sharp(one):.1f}')
    check('sharpen: colors kept', chroma_lost(o, one) < 1.0, f'chroma lost {chroma_lost(o, one):.2f}')

    # 3. back and forth within one stroke = the same as one pass
    V, R, org, to = board(); tool(R, org, SHARPEN)
    a, b, c = to(850, 600), to(1550, 600), to(850, 600)
    move(*a); from Xlib import X; from Xlib.ext import xtest
    xtest.fake_input(d, X.ButtonPress, 1); d.sync()
    for (p, q) in ((a, b), (b, c), (c, b)):
        for i in range(1, 21): move(p[0] + (q[0] - p[0]) * i // 20, p[1] + (q[1] - p[1]) * i // 20)
    xtest.fake_input(d, X.ButtonRelease, 1); d.sync(); time.sleep(0.4)
    back = apply_and_save(V, R).crop(BAND)
    check('sharpen: going back and forth in one stroke does not pile up', mdiff(back, one) < 0.5, f'mean diff vs one pass {mdiff(back, one):.2f}')

    # 4. six separate strokes: sharper, still no washed-out colors
    V, R, org, to = board(); tool(R, org, SHARPEN)
    for k in range(6):
        stroke(to, 850, 600, 1550, 600)
    six = apply_and_save(V, R).crop(BAND)
    check('sharpen: six strokes sharpen more', sharp(six) > sharp(one), f'{sharp(one):.1f} -> {sharp(six):.1f}')
    check('sharpen: six strokes keep colors (no gray)', chroma_lost(o, six) < 1.0, f'chroma lost {chroma_lost(o, six):.2f}')

if want('grain'):
    # 6. film grain, monochrome, on the whole image: the same grain in every channel
    V, R, org, to = board(); tool(R, org, GRAIN)
    click(org[0] + WHOLE_GRAIN[0], org[1] + WHOLE_GRAIN[1]); time.sleep(3)
    gm = apply_and_save(V, R)
    STR = (1000, 300, 1500, 900)
    dch = [ImageChops.subtract(gm.crop(STR).getchannel(c), orig.crop(STR).getchannel(c), 1, 128) for c in range(3)]
    amp = ImageStat.Stat(dch[1]).stddev[0]
    check('grain: adds visible grain', amp >= 4, f'grain std {amp:.1f} levels')
    check('grain: monochrome = the same in R, G and B', mdiff(dch[0].convert('RGB'), dch[1].convert('RGB')) < 1.5,
          f'R vs G grain difference {mdiff(dch[0].convert("RGB"), dch[1].convert("RGB")):.2f}')

    # 7. color grain: the channels differ
    V, R, org, to = board(); tool(R, org, GRAIN)
    click(org[0] + MONO[0], org[1] + MONO[1]); time.sleep(0.3)        # Monochrome off
    click(org[0] + WHOLE_GRAIN[0], org[1] + WHOLE_GRAIN[1]); time.sleep(3)
    gc = apply_and_save(V, R)
    dcc = [ImageChops.subtract(gc.crop(STR).getchannel(c), orig.crop(STR).getchannel(c), 1, 128) for c in range(3)]
    check('grain: color grain differs between channels', mdiff(dcc[0].convert('RGB'), dcc[1].convert('RGB')) > 3,
          f'R vs G grain difference {mdiff(dcc[0].convert("RGB"), dcc[1].convert("RGB")):.2f}')


    # 8. grain size: big grain is coarser (less fine detail per unit of grain)
    def fineness(delta): return ImageStat.Stat(delta.filter(ImageFilter.FIND_EDGES)).rms[0] / max(0.1, ImageStat.Stat(delta).stddev[0])


    fine = fineness(dch[1])
    V, R, org, to = board(); tool(R, org, GRAIN)
    click(org[0] + GRAIN_SIZE[0], org[1] + GRAIN_SIZE[1]); time.sleep(0.3)   # Grain size to the maximum
    click(org[0] + WHOLE_GRAIN[0], org[1] + WHOLE_GRAIN[1]); time.sleep(3)
    gb = apply_and_save(V, R)
    db = ImageChops.subtract(gb.crop(STR).getchannel(1), orig.crop(STR).getchannel(1), 1, 128)
    check('grain: a larger grain size gives coarser grain', fineness(db) < 0.6 * fine, f'fineness {fine:.2f} -> {fineness(db):.2f}')

    # 9. undo inside the board takes back the whole-image effect
    V, R, org, to = board(); tool(R, org, GRAIN)
    before = grab(R); click(org[0] + WHOLE_GRAIN[0], org[1] + WHOLE_GRAIN[1]); time.sleep(3)
    changed = grab(R); key(R, 'z', 'Control_L'); time.sleep(1)
    after = grab(R)
    fr = frame(before); box = (fr[0] + 20, fr[1] + 20, fr[2] - 20, fr[3] - 20)
    check('grain: undo restores the image', mdiff(changed.crop(box), before.crop(box)) > 1 and mdiff(after.crop(box), before.crop(box)) < 0.2,
          f'{mdiff(changed.crop(box), before.crop(box)):.2f} / {mdiff(after.crop(box), before.crop(box)):.2f}')
    shot(R, None, 'rt_board.png')


if want('restore'):
    # 9b. Restore Original: one click brings the whole image back, as one undo step
    V, R, org, to = board(); tool(R, org, GRAIN)
    fr = frame(grab(R)); box = (fr[0] + 20, fr[1] + 20, fr[2] - 20, fr[3] - 20)
    start = grab(R).crop(box)
    click(org[0] + WHOLE_GRAIN[0], org[1] + WHOLE_GRAIN[1]); time.sleep(3)            # grain on everything
    for k in range(3):
        stroke(to, 900, 300 + 200 * k, 1500, 300 + 200 * k)                            # and some brush strokes
    move(org[0] + 140, org[1] + 790); time.sleep(0.4)   # off the image: no brush outline in the captures
    grained = grab(R).crop(box)
    click(org[0] + RESTORE[0], org[1] + RESTORE[1]); time.sleep(1.5)
    back = grab(R).crop(box)
    check('Restore Original: the whole image is back to the start', mdiff(grained, start) > 1 and mdiff(back, start) == 0,
          f'after grain {mdiff(grained, start):.2f}, after restore {mdiff(back, start):.3f}')
    key(R, 'z', 'Control_L'); time.sleep(1)
    check('Restore Original: Ctrl+Z brings the edits back', mdiff(grab(R).crop(box), grained) < 0.05, f'{mdiff(grab(R).crop(box), grained):.3f}')
    saved = apply_and_save(V, R)
    key(V, 'z', 'Control_L'); time.sleep(0.5)
    V, R, org, to = board(); tool(R, org, GRAIN)
    click(org[0] + WHOLE_GRAIN[0], org[1] + WHOLE_GRAIN[1]); time.sleep(3)
    click(org[0] + RESTORE[0], org[1] + RESTORE[1]); time.sleep(1.5)
    res = apply_and_save(V, R)
    check('Restore Original then Apply: the saved file equals the original', mdiff(res, orig) == 0, f'{mdiff(res, orig):.3f}')

if want('denoise'):
    # 10. Adjust > Noise Reduction (non-local means): Strength starts low at 30%, 0% changes nothing,
    # more strength removes more noise, edges stay
    def denoise(page_downs, home=False):
        stop_test_apps(); time.sleep(0.4)
        shutil.copy(PRISTINE, F)
        subprocess.Popen(['./andview', F], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        V = find('rt.png (', 10); time.sleep(1.2)
        key(V, 'n', 'Control_L'); dl = find('Noise Reduction', 6); time.sleep(0.8)
        if home: key(dl, 'Home')                             # Strength has the focus: 0%
        for _ in range(page_downs): key(dl, 'Page_Down')     # +10% each on a horizontal scale
        time.sleep(1.0); shot(dl, None, f'nr_dialog_{page_downs}_{home}.png')
        key(dl, 'o', 'Alt_L'); gone('Noise Reduction', 20)
        wait_for(lambda: title(V).startswith('*'), 30)
        m0 = os.path.getmtime(F)
        key(V, 's', 'Control_L'); time.sleep(0.8)
        c = [w for w, t in wins() if t == '']
        if c: key(c[-1], 'o', 'Alt_L')
        wait_for(lambda: os.path.getmtime(F) != m0, 20); time.sleep(0.5)
        return Image.open(F).convert('RGB')


    noise = lambda img: ImageStat.Stat(img.crop(FLAT).convert('L')).stddev[0]
    n0 = noise(orig)
    zero, low, high = denoise(0, home=True), denoise(0), denoise(3)
    nz, nl, nh = noise(zero), noise(low), noise(high)
    check('noise reduction at 0%: nothing changes', mdiff(zero, orig) < 0.01, f'mean diff {mdiff(zero, orig):.3f}')
    check('noise reduction at the default 30%: noise down by at least 40%', nl <= 0.6 * n0, f'noise std {n0:.1f} -> {nl:.1f}')
    check('noise reduction at 60%: less noise than at 30%', nh < nl, f'30% {nl:.2f}, 60% {nh:.2f}')
    s0, s1 = sharp(orig.crop((1000, 300, 1500, 900))), sharp(low.crop((1000, 300, 1500, 900)))
    check('noise reduction: edges kept (sharpness within 25%)', s1 >= 0.75 * s0, f'{s0:.1f} -> {s1:.1f}')

stop_test_apps()
finish()
