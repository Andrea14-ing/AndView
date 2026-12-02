"""Single instance suite: a second launch hands its file or folder to the AndView already
running and quits; the first window shows it. Over an open board the request waits until the
board closes. Runs on the suite's private session bus (testbus), never the user's own.
Usage (from the project root): python3 tests/gui/test_single.py <work folder>"""
import os, sys, time, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
from PIL import Image

D = os.path.join(S, 'si')
shutil.rmtree(D, ignore_errors=True); os.makedirs(os.path.join(D, 'other'))
for name, c in (('a.png', (200, 40, 40)), ('b.png', (40, 160, 70)), ('c.png', (60, 90, 190))):
    Image.new('RGB', (400, 300), c).save(os.path.join(D, name))
Image.new('RGB', (400, 300), (230, 190, 150)).save(os.path.join(D, 'other', 'd.png'))
APP = os.path.abspath('./andview')
env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}


def launch(*args, cwd=None):
    return subprocess.Popen([APP, *args], env=env, cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)


def handed_over(p, what):
    try:
        st = p.wait(5)
    except subprocess.TimeoutExpired:
        st = None
    check(f'{what}: the second launch quits at once', st == 0, f'exit status {st}')


def top_windows():   # the main window and the boards; dialogs have no title of their own here
    return [t for _, t in wins() if t]


stop_test_apps(); time.sleep(0.5)
first = launch(os.path.join(D, 'a.png'))
V = find('a.png (', 10); time.sleep(1.0)
check('first launch opens a.png', V is not None)

p = launch(os.path.join(D, 'b.png'))
handed_over(p, 'image')
check('…b.png opens in the window already running', find('b.png (', 5) == V, title(V))
check('…and there is still one AndView window', len(top_windows()) == 1, str(top_windows()))
check('…the first instance is still the same process', first.poll() is None)

p = launch('c.png', cwd=D)   # a relative path, from the second launch's own folder
handed_over(p, 'relative path')
check('…c.png opens', find('c.png (', 5) == V, title(V))

p = launch(os.path.join(D, 'other', 'd.png'))
handed_over(p, 'image in another folder')
check('…d.png opens, in the folder list of its own folder', find('d.png (', 5) == V, title(V))
key(V, 'Right'); time.sleep(0.8)
check('…next image stays in that folder (only d.png there)', 'd.png (' in title(V), title(V))

p = launch(D)
handed_over(p, 'folder')
check('…the folder opens in the browser', find('/si – AndView', 5) == V, title(V))

p = launch()
handed_over(p, 'no arguments')
check('…the window stays as it was', title(V).startswith('/') or 'si – AndView' in title(V), title(V))

p = launch(os.path.join(D, 'missing.png'))
handed_over(p, 'missing file')
check('…nothing changes', 'si – AndView' in title(V) and len(top_windows()) == 1, title(V))

# over an open board the image waits until the board closes
p = launch(os.path.join(D, 'a.png')); handed_over(p, 'reopen a.png'); find('a.png (', 5); time.sleep(0.8)
key(V, 'l', 'Control_L', 'Shift_L'); L = find('Edit Lab', 6); time.sleep(1.2)
check('Edit Lab is open', L is not None)
p = launch(os.path.join(D, 'b.png'))
handed_over(p, 'image over a board')
time.sleep(1.2)
check('…the board stays open with its image', find('Edit Lab', 1) is not None and 'a.png (' in title(V), title(V))
if L: key(L, 'Escape')
check('…after closing it b.png opens', gone('Edit Lab') and find('b.png (', 5) == V, title(V))

check('the first instance never quit', first.poll() is None)
stop_test_apps()
finish()
