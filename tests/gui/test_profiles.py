"""Color profiles suite: images are edited in sRGB and saved with the profile of their source
file (converted to it), or with sRGB when the source has none; checked with Pillow and LittleCMS,
independently of AndView. Usage (from the project root): python3 tests/gui/test_profiles.py <work folder>"""
import io, os, sys, time, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image, ImageChops, ImageCms, ImageStat

D = os.path.join(S, 'pf')
shutil.rmtree(D, ignore_errors=True); os.makedirs(D)
PROPHOTO = open('/usr/share/color/icc/colord/ProPhotoRGB.icc', 'rb').read()
ADOBE = open('/usr/share/color/icc/colord/AdobeRGB1998.icc', 'rb').read()
SRGB = ImageCms.createProfile('sRGB')


def pattern(w, h):
    im = Image.new('RGB', (w, h))
    for i, c in enumerate([(200, 60, 40), (40, 160, 90), (50, 80, 200), (230, 200, 60), (120, 120, 120), (20, 30, 40)]):
        im.paste(c, (i * w // 6, 0, (i + 1) * w // 6, h))
    return im


pattern(600, 400).save(os.path.join(D, 'pro.png'), icc_profile=PROPHOTO)
pattern(600, 400).save(os.path.join(D, 'cam.jpg'), quality=95, icc_profile=ADOBE)
pattern(600, 400).save(os.path.join(D, 'plain.png'))


def profile(p):
    icc = Image.open(p).info.get('icc_profile')
    return ImageCms.getProfileDescription(ImageCms.ImageCmsProfile(io.BytesIO(icc))).strip() if icc else None


def as_srgb(p, rot=0):
    """the file's colors in sRGB, through its own profile"""
    im = Image.open(p)
    icc = im.info.get('icc_profile')
    im = im.convert('RGB')
    if icc:
        im = ImageCms.profileToProfile(im, ImageCms.ImageCmsProfile(io.BytesIO(icc)), SRGB, renderingIntent=1)
    return im.rotate(rot, expand=True) if rot else im


def diff(a, b):
    return round(sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3, 2)


ref = {n: as_srgb(os.path.join(D, n)) for n in ('pro.png', 'cam.jpg', 'plain.png')}
env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}


def accept_overwrite():
    time.sleep(0.8)
    cands = [w for w, t in wins() if t == '']   # the untitled confirmation dialog
    if cands:
        key(cands[-1], 'o', 'Alt_L')
    time.sleep(1.5)


# 1. ProPhoto PNG: rotate, Ctrl+S over the original -> still ProPhoto, same colors
subprocess.Popen(['./andview', os.path.join(D, 'pro.png')], env=env, stdout=open(os.path.join(S, 't', 'pf_app.log'), 'w'), stderr=subprocess.STDOUT)
V = find('pro.png (', 10); time.sleep(1.5)
check('viewer opens the ProPhoto image', V is not None)
key(V, 'r'); time.sleep(0.5); key(V, 's', 'Control_L'); accept_overwrite()
p = os.path.join(D, 'pro.png')
check('save over a ProPhoto file keeps its profile', profile(p) == 'ProPhoto RGB', profile(p))
d1 = diff(as_srgb(p), ref['pro.png'].rotate(-90, expand=True))
check('…and its colors (through the profile, vs the rotated original)', d1 < 1.5, f'mean diff {d1}')

# 2. Save As under a new name (same file type) -> the copy carries ProPhoto too
key(V, 's', 'Control_L', 'Shift_L'); F = find('Save As'); time.sleep(1.0)
fx, fy, fw, fh = geom(F)
key(F, 'a', 'Control_L'); typetext(F, 'pro_out')
key(F, 'Return'); gone('Save As'); time.sleep(1.5)
q = os.path.join(D, 'pro_out.png')
check('Save As from a ProPhoto image embeds ProPhoto', os.path.exists(q) and profile(q) == 'ProPhoto RGB',
      profile(q) if os.path.exists(q) else str(sorted(os.listdir(D))))
if os.path.exists(q):
    d2 = diff(as_srgb(q), ref['pro.png'].rotate(-90, expand=True))
    check('…with the right colors', d2 < 1.5, f'mean diff {d2}')

# 2b. Save As with a chosen color space: Display P3, then sRGB, from the ProPhoto image
def save_as_space(name, downs):
    key(V, 's', 'Control_L', 'Shift_L'); F = find('Save As'); time.sleep(1.0)
    fx, fy, fw, fh = geom(F)
    key(F, 'a', 'Control_L'); typetext(F, name)
    click(fx + 225, fy + fh - 69); time.sleep(0.6)           # Color profile list
    for _ in range(downs): key(F, 'Down')
    key(F, 'Return'); time.sleep(0.5)
    shot(F, None, f'pf_saveas_{name}.png')
    click(fx + 500, fy + 27); key(F, 'Return'); gone('Save As'); time.sleep(1.5)
    return os.path.join(D, name + '.png')


for name, downs, expect in (('pro_p3', 2, 'Display P3'), ('pro_srgb', 1, 'sRGB')):
    q = save_as_space(name, downs)
    check(f'Save As with the color profile set to {expect}', os.path.exists(q) and (profile(q) or '').startswith(expect),
          profile(q) if os.path.exists(q) else str(sorted(os.listdir(D))))
    if os.path.exists(q):
        dq = diff(as_srgb(q), ref['pro.png'].rotate(-90, expand=True))
        check(f'…colors right after the conversion to {expect}', dq < 1.5, f'mean diff {dq}')

# 3. the info overlay names the profile
key(V, 'i'); time.sleep(0.8); shot(V, '600x200+0+20', 'pf_info.png'); key(V, 'i')
stop_test_apps(); time.sleep(0.5)

# 4. no profile -> saved with sRGB
subprocess.Popen(['./andview', os.path.join(D, 'plain.png')], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
V = find('plain.png (', 10); time.sleep(1.5)
key(V, 'r'); time.sleep(0.5); key(V, 's', 'Control_L'); accept_overwrite()
p = os.path.join(D, 'plain.png')
check('a file without a profile is saved with sRGB', (profile(p) or '').startswith('sRGB'), profile(p))
d4 = diff(as_srgb(p), ref['plain.png'].rotate(-90, expand=True))
check('…and unchanged colors', d4 < 0.5, f'mean diff {d4}')
stop_test_apps(); time.sleep(0.5)

# 5. Batch Convert of every image to JPEG (EXIF copied too): each output carries its source's profile
subprocess.Popen(['./andview', D], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
B = find('/pf – AndView', 10); time.sleep(2)
key(B, 'a', 'Control_L'); key(B, 'b', 'Control_L'); C = find('Batch Convert –'); time.sleep(1)
if C:
    cx, cy, cw, ch = geom(C)
    click(cx + 500, cy + 58); key(C, 'a', 'Control_L'); typetext(C, 'out'); time.sleep(0.3)
    key(C, 's', 'Alt_L'); time.sleep(4)
    shot(C, None, 'pf_batch.png')
    key(C, 'c', 'Alt_L'); gone('Batch Convert –')
outs = sorted(os.listdir(os.path.join(D, 'out'))) if os.path.isdir(os.path.join(D, 'out')) else []
sources = {os.path.splitext(f)[0]: f for f in os.listdir(D) if os.path.isfile(os.path.join(D, f))}
check('Batch Convert wrote every image', len(outs) == len(sources), f'{outs} from {sorted(sources.values())}')
for o in outs:
    src = sources.get(os.path.splitext(o)[0])
    expect = profile(os.path.join(D, src)) or 'sRGB' if src else '?'
    got = profile(os.path.join(D, 'out', o)) or ''
    same = got == expect or (expect == 'sRGB' and got.startswith('sRGB'))
    check(f'batch output {o} carries the profile of {src} ({expect})', same, got)
    if src == 'cam.jpg':
        d5 = diff(as_srgb(os.path.join(D, 'out', o)), ref['cam.jpg'])
        check(f'…{o} colors match the camera JPEG', d5 < 3, f'mean diff {d5}')

# 6. Batch Convert with the color profile set to Adobe RGB, into a subfolder
stop_test_apps(); time.sleep(0.5)
for f in os.listdir(D):
    if f.startswith('pro_p3') or f.startswith('pro_srgb'): os.remove(os.path.join(D, f))
subprocess.Popen(['./andview', D], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
B = find('/pf – AndView', 10); time.sleep(2)
key(B, 'a', 'Control_L'); key(B, 'b', 'Control_L'); C = find('Batch Convert –'); time.sleep(1)
if C:
    cx, cy, cw, ch = geom(C)
    click(cx + 500, cy + 58); key(C, 'a', 'Control_L'); typetext(C, 'adobe'); time.sleep(0.3)
    click(cx + 238, cy + 196); time.sleep(0.6); key(C, 'Down'); key(C, 'Down'); key(C, 'Down'); key(C, 'Return'); time.sleep(0.5)
    shot(C, None, 'pf_batch_adobe.png')
    key(C, 's', 'Alt_L'); time.sleep(4)
    key(C, 'c', 'Alt_L'); gone('Batch Convert –')
ad = os.path.join(D, 'adobe')
outs = sorted(os.listdir(ad)) if os.path.isdir(ad) else []
check('Batch Convert to Adobe RGB wrote every image', len(outs) == 4, str(outs))
check('…all with the Adobe RGB profile', outs and all('Adobe RGB' in (profile(os.path.join(ad, o)) or '') for o in outs),
      str({o: profile(os.path.join(ad, o)) for o in outs}))
for o in outs:
    src = {'cam': 'cam.jpg', 'pla': 'plain.png'}.get(o[:3])
    if src:
        dd = diff(as_srgb(os.path.join(ad, o)), ref[src] if src == 'cam.jpg' else ref[src].rotate(-90, expand=True))
        check(f'…{o} colors right after the conversion', dd < 3, f'mean diff {dd}')

finish()
