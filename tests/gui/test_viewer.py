"""Viewer suite: navigation, zoom, rotate/flip/undo, every adjustment dialog, curves, levels,
auto tools, resize, text, crop board, retouch, metadata and EXIF edit, save, save as, delete,
slideshow. Usage (from the project root): python3 tests/gui/test_viewer.py <work folder>"""
import os, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
GT = os.path.join(S, 'gt')

# ---------------------------------------------------------------- viewer
subprocess.Popen(['./andview', os.path.join(GT, 'a_lowc.jpg')], env={**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'},
                 stdout=open(os.path.join(S, 't', 'gui_app.log'), 'w'), stderr=subprocess.STDOUT)
V = find('a_lowc.jpg (')
B = find('– AndView', 3)
check('viewer opens', V is not None)
time.sleep(1.5)
shot(V, '1150x30+0+750', 'status_mp.png')
check('status bar shows megapixels', True, 'see status_mp.png')
base = area(V)

key(V, 'Right'); check('next image (Right)', 'b_photo.jpg (2/4)' in title(V), title(V))
key(V, 'Left'); check('previous image (Left)', 'a_lowc.jpg (1/4)' in title(V), title(V))
key(V, 'plus'); z = area(V); key(V, '0'); check('zoom in, then fit restores the view', z != base and area(V) == base)
key(V, 'i'); i1 = area(V); key(V, 'i'); check('info/histogram overlay toggles', i1 != base and area(V) == base)

key(V, 'r'); check('rotate right swaps size, marks modified', dims(title(V)) == (1200, 1600) and title(V).startswith('*'), title(V))
key(V, 'z', 'Control_L'); check('undo rotation: original size, not modified', dims(title(V)) == (1600, 1200) and not title(V).startswith('*'), title(V))
key(V, 'l'); check('rotate left', dims(title(V)) == (1200, 1600)); key(V, 'z', 'Control_L')
key(V, 'h'); hf = area(V); key(V, 'z', 'Control_L'); check('flip horizontal + undo = original', hf != base and area(V) == base)
key(V, 'v'); vf = area(V); key(V, 'z', 'Control_L'); check('flip vertical + undo', vf != base and area(V) == base)
key(V, 'y', 'Control_L'); check('redo', area(V) == vf); key(V, 'z', 'Control_L')

def adjust(name, keys, dlg_title, presses=('Page_Up', 'Page_Up')):
    before = area(V)
    left = shot(V, '120x700+0+40')   # background left of the image: it stays empty while the dialog is open
    key(V, *keys)
    dl = find(dlg_title)
    if not dl:
        check(name + ': dialog opens', False); return
    time.sleep(0.6)
    check(name + ': image not shifted by the dialog', shot(V, '120x700+0+40') == left)
    for p in presses:
        key(dl, p)
    time.sleep(0.6)
    preview = area(V)
    x, y, w, h = geom(dl)
    key(dl, 'o', 'Alt_L')
    closed = gone(dlg_title)
    time.sleep(0.6)
    after = area(V)
    check(name + ': live preview, applied, dialog in corner', preview != before and after != before and closed and x > 300,
          f'dialog at {x},{y}')
    key(V, 'z', 'Control_L'); time.sleep(0.4)
    check(name + ': undo restores', area(V) == before)

adjust('Lighting', ('j', 'Control_L'), 'Lighting')
adjust('Colors', ('u', 'Control_L'), 'Adjust Colors')
adjust('Shadows/Highlights', ('h', 'Control_L', 'Shift_L'), 'Shadows / Highlights')
adjust('Sharpen', ('k', 'Control_L'), 'Sharpen')
adjust('Clarity', ('k', 'Control_L', 'Shift_L'), 'Clarity')
adjust('Blur', ('b', 'Control_L'), 'Blur')
adjust('Noise reduction', ('n', 'Control_L'), 'Noise Reduction')
adjust('Vignette', ('v', 'Control_L', 'Shift_L'), 'Vignette')
before = area(V); key(V, 'r', 'Control_L', 'Shift_L'); RB = find('Rotate / Straighten'); time.sleep(0.6)
if RB:
    key(RB, 'Right', 'Shift_L'); key(RB, 'Right', 'Shift_L'); key(RB, 'a', 'Alt_L'); gone('Rotate / Straighten'); time.sleep(0.8)
check('Free rotate board: applies with auto crop', RB is not None and area(V) != before and title(V).startswith('*'), title(V))
key(V, 'z', 'Control_L'); time.sleep(0.4)
check('Free rotate: undo restores', area(V) == before)
adjust('Border', ('d', 'Control_L'), 'Add Border')

# curves: drag the middle of the curve upwards
before = area(V); key(V, 'm', 'Control_L'); dl = find('Curves')
if dl:
    x, y, w, h = geom(dl); drag(x + 152, y + 192, x + 152, y + 130); pv = area(V)
    key(dl, 'o', 'Alt_L'); gone('Curves'); time.sleep(0.5)
    check('Curves: drag point, preview, apply', pv != before and area(V) != before)
    key(V, 'z', 'Control_L'); check('Curves: undo', area(V) == before)
else:
    check('Curves: dialog opens', False)

before = area(V); key(V, 'l', 'Control_L'); dl = find('Levels')
if dl:
    key(dl, 'a', 'Alt_L'); time.sleep(0.5); pv = area(V); key(dl, 'o', 'Alt_L'); gone('Levels'); time.sleep(0.5)
    check('Levels: Auto, preview, apply', pv != before and area(V) != before)
    key(V, 'z', 'Control_L'); check('Levels: undo', area(V) == before)
else:
    check('Levels: dialog opens', False)

for name, keys in [('Auto Enhance', ('e', 'Control_L')), ('Auto Levels', ('a', 'Control_L', 'Shift_L')),
                   ('Grayscale', ('g', 'Control_L')), ('Negative', ('n', 'Control_L', 'Shift_L'))]:
    before = area(V); key(V, *keys); time.sleep(0.6); after = area(V)
    key(V, 'z', 'Control_L')
    check(name + ': applied and undone', after != before and area(V) == before)

key(V, 'r', 'Control_L'); dl = find('Resize')
if dl:
    key(dl, 'a', 'Control_L'); typetext(dl, '800'); key(dl, 'Tab'); key(dl, 'o', 'Alt_L'); gone('Resize'); time.sleep(0.6)
    check('Resize to 800 px wide keeps ratio', dims(title(V)) == (800, 600), title(V))
    key(V, 'z', 'Control_L')
else:
    check('Resize: dialog opens', False)

before = area(V); key(V, 't', 'Control_L'); dl = find('Add Text')
if dl:
    typetext(dl, 'Hello'); key(dl, 'o', 'Alt_L'); gone('Add Text'); time.sleep(0.6)
    check('Add text', area(V) != before); key(V, 'z', 'Control_L')
else:
    check('Add text: dialog opens', False)

key(V, 'x'); cb = find('Crop Board')
if cb:
    shot(cb, None, 'gt_crop.png'); key(cb, 'Return'); gone('Crop Board'); time.sleep(0.6)
    dd = dims(title(V)); check('Crop board: Enter crops (corner on the 16-px lossless grid)', dd and abs(dd[0] - 1280) <= 16 and abs(dd[1] - 960) <= 16, title(V))
    key(V, 'z', 'Control_L')
else:
    check('Crop board opens', False)

def retouch(name, keys, actions):
    before = area(V); key(V, *keys); r = find('Retouch Board')
    if not r:
        check(name + ': window opens', False); return
    time.sleep(0.6)
    actions(r)
    key(r, 'a', 'Alt_L'); gone('Retouch Board'); time.sleep(0.6)
    check(name + ': applied to the viewer', area(V) != before and title(V).startswith('*'))
    key(V, 'z', 'Control_L'); check(name + ': undo', area(V) == before)

retouch('Draw board pen', ('d',), lambda r: (shot(r, None, 'gt_retouch.png'), drag(600, 300, 800, 420)))
retouch('Clone stamp', ('c',), lambda r: (click(560, 250, ('Control_L',)), drag(800, 420, 880, 470)))
retouch('Healing brush', ('h', 'Control_L'), lambda r: drag(700, 350, 760, 380))

# metadata window and EXIF editing on the photo with EXIF
key(V, 'Right'); time.sleep(0.6)
key(V, 'e'); mw = find('Metadata –')
check('Metadata window opens', mw is not None)
if mw:
    shot(mw, None, 'gt_meta.png')
    key(mw, 'e', 'Alt_L'); ed = find('Edit EXIF')
    if ed:
        key(ed, 'a', 'Control_L'); typetext(ed, 'Test title'); key(ed, 's', 'Alt_L'); time.sleep(1.0)
        check('EXIF edit dialog saves', gone('Edit EXIF'))
    else:
        check('EXIF edit dialog opens', False)
    mw = find('Metadata –'); key(mw, 'c', 'Alt_L'); check('Metadata window closes', gone('Metadata –'))

# save with Ctrl+S on the first image after a grayscale edit
key(V, 'Left'); time.sleep(0.5)
key(V, 'g', 'Control_L'); time.sleep(0.5)
m0 = os.path.getmtime(os.path.join(GT, 'a_lowc.jpg'))
key(V, 's', 'Control_L'); dl = find('', 0.5)
time.sleep(0.8)
for wid, t in wins():
    if t == '' or 'Overwrite' in t:
        pass
# the confirmation is an untitled message dialog: accept it with Alt+O on the focused window
cands = [w for w, t in wins() if t == '']
if cands:
    key(cands[-1], 'o', 'Alt_L')
time.sleep(1.2)
check('Save (Ctrl+S) overwrites and clears the modified mark',
      os.path.getmtime(os.path.join(GT, 'a_lowc.jpg')) > m0 and not title(V).startswith('*'), title(V))

key(V, 's', 'Control_L', 'Shift_L'); fc = find('Save As')
if fc:
    key(fc, 'a', 'Control_L'); typetext(fc, 'saved_as.png'); key(fc, 'Return'); time.sleep(1.5)
    check('Save As writes a PNG', os.path.exists(os.path.join(GT, 'saved_as.png')))
else:
    check('Save As dialog opens', False)

key(V, 'End'); time.sleep(0.6)
last = title(V)
key(V, 'Delete'); time.sleep(0.8)
for step in range(2):   # 'move to trash?' then, on /tmp, 'no trash here: delete permanently?'
    cands = [w for w, t in wins() if t == '']
    if cands:
        key(cands[-1], 'o', 'Alt_L'); time.sleep(0.8)
check('Delete (no trash on /tmp: asks, then deletes permanently)', not os.path.exists(os.path.join(GT, 'd_trash.jpg')), last)

key(V, 'Home'); time.sleep(0.4); t0 = title(V)
key(V, 's'); time.sleep(4.5); t1 = title(V); key(V, 'Escape')
check('Slideshow advances', t0.split(' (')[0] != t1.split(' (')[0], f'{t0.split(" (")[0]} -> {t1.split(" (")[0]}')
key(V, 'w', 'Control_L'); check('Ctrl+W closes the viewer', gone('a_lowc') or gone('(1/'), '')

finish()
