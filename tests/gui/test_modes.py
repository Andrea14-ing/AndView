"""One window, two modes: viewer and browser switch with Esc, Ctrl+W and the buttons, edits survive
the switch, opening another image or quitting asks about unsaved edits.
Usage: python3 tests/gui/test_modes.py <work folder>"""
import os, sys, time, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
GT = os.path.join(S, 'gt')


def andwins():   # real top-level windows only: tooltips and menus are override-redirect popups
    out = []
    for wid, t in wins():
        try:
            a = d.create_resource_object('window', wid).get_attributes()
        except Exception:
            continue
        if not a.override_redirect and a.map_state == X.IsViewable:
            out.append(t)
    return out


env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
subprocess.Popen(['./andview', os.path.join(GT, 'a_lowc.jpg')], env=env, stdout=open(os.path.join(S, 't', 'gui_mode.log'), 'w'), stderr=subprocess.STDOUT)
W = find('a_lowc.jpg ('); time.sleep(1.2)
check('opening a photo shows it in viewer mode', W is not None, title(W) if W else '')
check('only one window exists', len(andwins()) == 1, str(andwins()))
key(W, 'h', 'Alt_L'); time.sleep(0.5); key(W, 'a'); A = find('About AndView'); time.sleep(0.6)
check('viewer: Help > About opens', A is not None)
if A: shot(A, None, 'modes_about_viewer.png'); key(A, 'Escape'); time.sleep(0.8)
check('viewer: About closes', 'About AndView' not in andwins(), str(andwins()))
key(W, 'Escape'); time.sleep(0.6)
check('Esc switches the same window to browser mode', title(W).endswith('/gt – AndView') and len(andwins()) == 1, title(W))
key(W, 'h', 'Alt_L'); time.sleep(0.5); key(W, 'a'); A = find('About AndView'); time.sleep(0.6)
check('browser: Help > About opens', A is not None)
if A: shot(A, None, 'modes_about_browser.png'); key(A, 'Escape'); time.sleep(0.8)
check('browser: About closes', 'About AndView' not in andwins(), str(andwins()))
key(W, 'Escape'); time.sleep(0.6)
check('Esc in the browser goes back to the viewer', 'a_lowc.jpg (' in title(W), title(W))
# viewer shortcuts win in viewer mode: Ctrl+B is Blur here, Batch Convert in the browser
key(W, 'b', 'Control_L'); time.sleep(1)
check('viewer mode: Ctrl+B opens Blur, not Batch Convert', find('Blur', 2) is not None and not find('Batch Convert', 0.5))
bl = find('Blur', 1)
if bl: key(bl, 'Escape'); gone('Blur')
# edit, go to browser, come back: the edit is still there
key(W, 'g', 'Control_L'); time.sleep(0.8)
check('edit marks the image modified', title(W).startswith('*'), title(W))
key(W, 'w', 'Control_L'); time.sleep(0.6)
check('Ctrl+W goes to the browser', title(W).endswith('/gt – AndView'), title(W))
click(172, 48); time.sleep(0.8)   # toolbar camera button: back to the viewer
t = title(W)
check('camera button returns to the viewer, edit kept', t.startswith('*a_lowc.jpg'), t)
click(1262, 800); time.sleep(0.8)   # grid button in the viewer status bar
check('grid button returns to the browser', title(W).endswith('/gt – AndView'), title(W))
key(W, 'Escape'); time.sleep(0.6)
# browser mode, open another image: asks about the unsaved edit
key(W, 'Escape'); time.sleep(0.6)
key(W, 'Right'); key(W, 'Return'); time.sleep(1)
q = [w for w, t in wins() if t == '']
check('opening another image asks about unsaved changes', len(q) == 1)
if q: key(q[0], 'd', 'Alt_L'); time.sleep(1)
check('then shows the new image in the same window', 'b_photo.jpg (' in title(W) and len(andwins()) == 1, title(W))
# full screen from the browser, Esc returns to the browser
key(W, 'Escape'); time.sleep(0.6); key(W, 'f'); time.sleep(1.2)
check('F opens full screen viewer', '(' in title(W) and len(andwins()) == 1, str(andwins()))
key(W, 'Escape'); time.sleep(0.8)
check('Esc from full screen returns to the browser', title(W).endswith('/gt – AndView'), title(W))
# the boards are in the Tools menu of both modes; from the browser the selected image opens first
key(W, 't', 'Alt_L'); time.sleep(0.5); shot(W, None, 'modes_tools_browser.png'); key(W, 'm'); M = find('Measure Board')
check('browser Tools > Measure Board opens the selection in the viewer, then the board',
      M is not None and 'b_photo.jpg (' in title(W), title(W))
if M: key(M, 'Escape'); gone('Measure Board')
key(W, 't', 'Alt_L'); time.sleep(0.5); shot(W, None, 'modes_tools_viewer.png'); key(W, 'l'); L = find('Edit Lab')
check('viewer Tools > Edit Lab', L is not None)
if L: key(L, 'Escape'); gone('Edit Lab')
key(W, 'c'); R = find('Retouch Board')
check('C still opens the retouch board (one Tools entry, no duplicates)', R is not None)
if R: key(R, 'Escape'); gone('Retouch Board'); time.sleep(0.4)
key(W, 'Escape'); time.sleep(0.6)
check('back to the browser', title(W).endswith('/gt – AndView'), title(W))
# quit with an unsaved edit asks
key(W, 'Escape'); time.sleep(0.6); key(W, 'g', 'Control_L'); time.sleep(0.6); key(W, 'Escape'); time.sleep(0.5)
key(W, 'q', 'Control_L'); time.sleep(1)
q = [w for w, t in wins() if t == '']
check('Ctrl+Q with an unsaved edit asks first', len(q) == 1)
if q: key(q[0], 'd', 'Alt_L'); time.sleep(1)
check('Don\'t Save then quits', not andwins(), str(andwins()))
finish()
