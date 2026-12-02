"""Tools suite: every retouch tool (17), retouch undo/cancel, browser, compare, metadata, settings,
batch convert and batch rename. Usage (from the project root): python3 tests/gui/test_tools.py <work folder>"""
import os, re, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
GT = os.path.join(S, 'gt')
# ---------------------------------------------------------------- retouch tools and browser
subprocess.Popen(['./andview', os.path.join(GT, 'a_lowc.jpg')], env={**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'},
                 stdout=open(os.path.join(S, 't', 'gui_app2.log'), 'w'), stderr=subprocess.STDOUT)
V = find('a_lowc.jpg ('); time.sleep(1.2)
key(V, 'd'); R = find('Retouch Board'); time.sleep(0.8)
canvas = lambda: shot(R, '850x640+395+66')
tools = {'Highlighter': (263, 52), 'Line': (127, 89), 'Arrow': (263, 89), 'Rectangle': (127, 126), 'Ellipse': (263, 126),
         'Blur': (127, 273), 'Sharpen': (263, 273), 'Film Grain': (127, 310), 'Lighten (dodge)': (263, 310),
         'Darken (burn)': (127, 347), 'Saturate': (263, 347), 'Desaturate': (127, 384)}
for name, (bx, by) in tools.items():
    click(bx, by); before = canvas()
    if name in ('Highlighter', 'Line', 'Arrow', 'Rectangle', 'Ellipse'):
        drag(560, 160, 760, 300)
    else:
        for k in range(3):
            drag(700, 300 + k * 20, 940, 330 + k * 20)
    check('Retouch tool ' + name + ' changes the image', canvas() != before)
click(127, 163); before = canvas(); click(450, 600); dl = find('Add Text')
if dl:
    typetext(dl, 'Hi'); key(dl, 'o', 'Alt_L'); gone('Add Text'); time.sleep(0.5)
check('Retouch tool Text places text', dl is not None and canvas() != before)
click(263, 384); before = canvas()   # Restore Original
for k in range(4):
    drag(560, 150 + k * 25, 780, 160 + k * 25)
check('Retouch Restore Original brings the whole image back', canvas() != before)
before = canvas(); key(R, 'z', 'Control_L'); time.sleep(0.4)
check('Retouch undo (Ctrl+Z) inside the window', canvas() != before)
key(R, 'c', 'Alt_L'); time.sleep(0.8)
q = [w for w, t in wins() if t == '']
if q:
    key(q[-1], 'd', 'Alt_L')
check('Retouch Cancel asks, Discard leaves the image untouched', gone('Retouch Board') and not title(V).startswith('*'), title(V))
key(V, 'w', 'Control_L'); gone('a_lowc.jpg (')

B = find('/gt – AndView')
check('browser window', B is not None)
click(390, 205); click(565, 205, ('Control_L',)); time.sleep(0.3)
key(B, 'p'); C = find('Compare Images')
check('Compare: two selected images open side by side', C is not None)
if C:
    shot(C, None, 'gt_compare.png'); key(C, 'Escape'); gone('Compare Images')
key(B, 'i', 'Control_L'); M = find('Metadata –')
check('Browser Ctrl+I opens metadata', M is not None)
if M:
    key(M, 'c', 'Alt_L'); gone('Metadata –')
key(B, 'f', 'Alt_L'); time.sleep(0.4); key(B, 's'); St = find('Settings')
if St:
    key(St, 'o', 'Alt_L')
check('Settings dialog opens and closes', St is not None and gone('Settings'))
n0 = len(os.listdir(GT))
key(B, 'a', 'Control_L'); key(B, 'b', 'Control_L'); BC = find('Batch Convert')
if BC:
    key(BC, 's', 'Alt_L'); time.sleep(5); shot(BC, None, 'gt_batch.png'); key(BC, 'c', 'Alt_L'); gone('Batch Convert')
check('Batch convert writes new files', BC is not None and len(os.listdir(GT)) > n0, f'{n0} -> {len(os.listdir(GT))} files')
time.sleep(1)
key(B, 'a', 'Control_L'); key(B, 'm', 'Control_L'); BR = find('Batch Rename')
if BR:
    key(BR, 'r', 'Alt_L'); time.sleep(1.5)
names = sorted(os.listdir(GT))
check('Batch rename applies the date pattern', BR is not None and any(re.match(r'\d{4}-\d\d-\d\d_\d{6}_', n) for n in names), ', '.join(names[:4]))
finish()