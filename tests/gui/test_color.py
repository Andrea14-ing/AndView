"""Color Analysis board against a pure-Python reference of ColorAnalysis.py: 8-bit, radius 0,
ICC profiles (name and display conversion), 16-bit TIFF and PNG, report export.
Usage: python3 tests/gui/test_color.py <work folder>"""
import os, re, sys, time, glob, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image
import ca_ref, fixtures
GT = os.path.join(S, 'ca')
env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
NUM = r'([-+]?\d+\.\d+|[-+]?\d+)'


parse = ca_ref.parse


TOL = dict(rv=0.006, gv=0.006, bv=0.006, h=0.006, s=6e-5, v=6e-5, L=6e-4, a=6e-4, b=6e-4, C=6e-4, H=0.006,
           X=6e-6, Y=6e-6, Z=6e-6, cx=6e-6, cy=6e-6)
# through an ICC profile: LittleCMS in AndView against the profile read in Python
TOL_ICC = dict(TOL, L=0.03, a=0.03, b=0.03, C=0.03, H=0.05, X=3e-4, Y=3e-4, Z=3e-4, cx=3e-4, cy=3e-4)


def run(fname, getter, w, h, maxval, radius0=False, profile=None, icc=None):
    for f in glob.glob(os.path.join(GT, '*PixelData.txt')): os.remove(f)
    stop_test_apps(); time.sleep(0.5)
    subprocess.Popen(['./andview', os.path.join(GT, fname)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    V = find(fname + ' ('); time.sleep(1.0)
    key(V, 'a'); C = find('Color Analysis'); time.sleep(1.5)
    if not C:
        check(fname + ': board opens', False); return None
    if radius0:   # the Radius field
        click(458, 22); key(C, 'End'); key(C, 'BackSpace'); key(C, 'BackSpace'); key(C, 'BackSpace')
        typetext(C, '0'); key(C, 'Return'); time.sleep(0.3)
    time.sleep(1.0)   # under load the board may still be loading the image: early clicks get lost
    for (x, y) in ((440, 400), (400, 360), (470, 430)):
        click(x, y); time.sleep(0.4)
    key(C, 'e', 'Alt_L'); fc = find('Export Pixel Data'); time.sleep(1.0)
    if fc: key(fc, 'Return'); time.sleep(1.0)
    files = glob.glob(os.path.join(GT, '*PixelData.txt'))
    check(fname + ': export written with the default name', len(files) == 1 and re.search(r'_\d{8}_PixelData\.txt$', files[0]) is not None, str(files))
    if not files: return C
    txt = open(files[0], encoding='utf-8').read()
    meas = parse(txt)
    worst = {}
    ok = len(meas) == 3
    for m in meas:
        ref = ca_ref.sample(getter, w, h, int(m['ix']), int(m['iy']), m['r'], maxval, icc)
        if ref['n'] != m['n']: ok = False; worst['n'] = (m['n'], ref['n'])
        if m['hex'] != '%02X%02X%02X' % (ref['r8'], ref['g8'], ref['b8']): ok = False; worst['hex'] = m['hex']
        for k, tol in (TOL_ICC if icc else TOL).items():
            if k == 'H' and ref['C'] < 1e-3: continue
            dlt = abs(m[k] - ref[k])
            worst[k] = max(worst.get(k, 0), dlt)
            if dlt > tol: ok = False
    ok = ok and all(m['r'] == (0 if radius0 else 10) for m in meas)
    check(fname + ': 3 measurements match the reference (r=%d)' % (0 if radius0 else 10), ok,
          f"n_meas={len(meas)} radii={[m['r'] for m in meas]} " + ' '.join(f'{k}:{v:.1e}' if isinstance(v, float) else f'{k}:{v}' for k, v in worst.items()))
    if profile:
        check(fname + ': profile reported', profile in txt, re.search(r'Color profile: (.*)', txt).group(1))
    return C


def getter_img(path):
    im = Image.open(path).convert('RGB'); px = im.load(); return (lambda x, y: px[x, y]), im.size


g, (w, h) = getter_img(os.path.join(GT, 'noise8.png'))
run('noise8.png', g, w, h, 255.0)
run('noise8.png', g, w, h, 255.0, radius0=True)
g, (w, h) = getter_img(os.path.join(GT, 'prophoto.png'))
run('prophoto.png', g, w, h, 255.0, profile='ProPhoto', icc=Image.open(os.path.join(GT, 'prophoto.png')).info['icc_profile'])
run('rgb16.tif', fixtures.v16, fixtures.W16, fixtures.H16, 65535.0)
gim = Image.open(os.path.join(GT, 'gray16.png')); gp = gim.load()
run('gray16.png', lambda x, y: (gp[x, y],) * 3, 300, 200, 65535.0)
fl = glob.glob(os.path.join(GT, '*PixelData.txt'))
txt = open(fl[0], encoding='utf-8').read() if fl else ''
check('16-bit report has 16-bit lines', 'Bit depth       16 bpc' in txt and 'RGB 0–65535' in txt and 'Hex (≈8 bit)' in txt)

C = run('swapped.png', lambda x, y: (255, 0, 0), 300, 300, 255.0, profile='Swapped',
        icc=Image.open(os.path.join(GT, 'swapped.png')).info['icc_profile'])
if C:
    shot(C, None, 'ca_swapped.png')
    im = Image.open(os.path.join(S, 't', 'ca_swapped.png')).convert('RGB'); p = im.getpixel((441, 300))
    check('display converted through the ICC profile (red shows as green)', p[1] > 150 and p[0] < 100, str(p))
finish()
