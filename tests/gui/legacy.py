"""Shared preamble of the AndView GUI suites: drives the program inside the isolated Xephyr
display :7 with XTest (never the real desktop). Run the suites from the project root with the
work folder as the only argument; fixtures.py fills it, run_all.sh does both."""
import os, re, sys, time, hashlib, subprocess
from Xlib import X, XK, display
from Xlib.ext import xtest
from stop_apps import stop_test_apps   # never the user's own AndView
import testbus   # private session bus: never the user's own AndView over D-Bus

S = sys.argv[1]
os.makedirs(os.path.join(S, 't'), exist_ok=True)
os.environ['XDG_CONFIG_HOME'] = os.path.join(S, 'cfg')   # never touch the user's settings
os.environ.setdefault('XDG_DATA_HOME', os.path.join(S, 'data'))   # nor the user's icon theme
if subprocess.run(['pgrep', '-x', 'Xephyr'], capture_output=True).returncode != 0:
    subprocess.Popen(['setsid', 'Xephyr', ':7', '-screen', '1400x950', '-ac', '-br', '-noreset'],
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
    time.sleep(2)
d = display.Display(':7')
NET = d.intern_atom('_NET_WM_NAME'); UTF = d.intern_atom('UTF8_STRING')
results = []
for m in ('Alt_L', 'Shift_L', 'Control_L'):   # release stuck modifiers
    xtest.fake_input(d, X.KeyRelease, d.keysym_to_keycode(XK.string_to_keysym(m)))
d.sync()


def check(name, ok, detail=''):
    results.append((name, bool(ok), detail))
    print(('PASS ' if ok else 'FAIL ') + name + (f'  [{detail}]' if detail else ''), flush=True)


def finish():
    print(f"{sum(r[1] for r in results)}/{len(results)} passed")
    stop_test_apps()
    sys.exit(0 if all(r[1] for r in results) else 1)


def wins():
    out = subprocess.run(['xwininfo', '-root', '-tree'], capture_output=True, text=True, env={**os.environ, 'DISPLAY': ':7'}).stdout
    res = []
    for l in out.splitlines():
        m = re.match(r'\s+(0x[0-9a-f]+) (?:"(.*)"|\(has no name\)): \("andview"', l)
        if m and '10x10' not in l and ' 1x1+' not in l:
            res.append((int(m.group(1), 16), m.group(2) or ''))
    return res


def find(sub, timeout=6.0):
    t = time.time()
    while time.time() - t < timeout:
        for wid, title in wins():
            if sub in title:
                return wid
        time.sleep(0.1)
    return None


def gone(sub, timeout=6.0):
    t = time.time()
    while time.time() - t < timeout:
        if not any(sub in title for _, title in wins()):
            return True
        time.sleep(0.1)
    return False


def title(wid):
    w = d.create_resource_object('window', wid)
    p = w.get_full_property(NET, UTF)
    return p.value.decode() if p else ''


def kc(name):
    return d.keysym_to_keycode(XK.string_to_keysym(name))


def key(wid, name, *mods):
    w = d.create_resource_object('window', wid)
    w.set_input_focus(X.RevertToParent, X.CurrentTime); d.sync(); time.sleep(0.15)
    for m in mods: xtest.fake_input(d, X.KeyPress, kc(m))
    xtest.fake_input(d, X.KeyPress, kc(name)); xtest.fake_input(d, X.KeyRelease, kc(name))
    for m in reversed(mods): xtest.fake_input(d, X.KeyRelease, kc(m))
    d.sync(); time.sleep(0.25)


def typetext(wid, text):
    for ch in text:
        name = {'.': 'period', '_': 'underscore', ' ': 'space', '/': 'slash', '-': 'minus'}.get(ch, ch)
        key(wid, name, *(['Shift_L'] if ch == '_' else []))


def move(x, y):
    xtest.fake_input(d, X.MotionNotify, x=x, y=y); d.sync(); time.sleep(0.05)


def click(x, y, mods=()):
    move(x, y)
    for m in mods: xtest.fake_input(d, X.KeyPress, kc(m))
    xtest.fake_input(d, X.ButtonPress, 1); xtest.fake_input(d, X.ButtonRelease, 1)
    for m in mods: xtest.fake_input(d, X.KeyRelease, kc(m))
    d.sync(); time.sleep(0.3)


def drag(x1, y1, x2, y2):
    move(x1, y1); xtest.fake_input(d, X.ButtonPress, 1); d.sync()
    for i in range(1, 16):
        move(x1 + (x2 - x1) * i // 15, y1 + (y2 - y1) * i // 15)
    xtest.fake_input(d, X.ButtonRelease, 1); d.sync(); time.sleep(0.4)


def geom(wid):
    out = subprocess.run(['xwininfo', '-id', hex(wid)], capture_output=True, text=True, env={**os.environ, 'DISPLAY': ':7'}).stdout
    g = {k: int(v) for k, v in re.findall(r'(Absolute upper-left [XY]|Width|Height):\s+(-?\d+)', out)}
    return g['Absolute upper-left X'], g['Absolute upper-left Y'], g['Width'], g['Height']


def shot(wid, crop=None, save=None):
    """md5 of the window (or crop) contents; with save also writes S/t/<save>"""
    args = ['import', '-window', hex(wid)]
    if crop: args += ['-crop', crop]
    if save:
        subprocess.run(args + [os.path.join(S, 't', save)], env={**os.environ, 'DISPLAY': ':7'})
    out = subprocess.run(args + ['rgb:-'], capture_output=True, env={**os.environ, 'DISPLAY': ':7'}).stdout
    return hashlib.md5(out).hexdigest()


def area(V):   # the image area of the viewer, without menu and status bar
    return shot(V, '1150x700+0+40')


def dims(t):
    m = re.search(r'(\d+)×(\d+)', t); return (int(m.group(1)), int(m.group(2))) if m else None
