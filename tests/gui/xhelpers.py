"""Helpers to drive AndView in an isolated Xephyr display (:7) with XTest.
Nothing touches the user's own desktop: every window lives inside Xephyr."""
import os, re, time, hashlib, subprocess
from Xlib import X, XK, display
from Xlib.ext import xtest
import testbus   # private session bus: never the user's own AndView over D-Bus

DISPLAY = ':7'
ENV = {**os.environ, 'DISPLAY': DISPLAY}
_d = None
results = []


def start_display(w=1400, h=950):
    global _d
    if subprocess.run(['pgrep', '-x', 'Xephyr'], capture_output=True).returncode != 0:
        subprocess.Popen(['setsid', 'Xephyr', DISPLAY, '-screen', f'{w}x{h}', '-ac', '-br', '-noreset'],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
        time.sleep(2)
    _d = display.Display(DISPLAY)
    for m in ('Alt_L', 'Shift_L', 'Control_L'):   # a stuck modifier breaks every shortcut
        xtest.fake_input(_d, X.KeyRelease, kc(m))
    _d.sync()
    return _d


def check(name, ok, detail=''):
    results.append((name, bool(ok), detail))
    print(('PASS ' if ok else 'FAIL ') + name + (f'  [{detail}]' if detail else ''), flush=True)


def summary():
    print(f"{sum(r[1] for r in results)}/{len(results)} passed")
    return all(r[1] for r in results)


def wins():
    """(id, title) of AndView's real top-level windows (no tooltips or menus)."""
    out = subprocess.run(['xwininfo', '-root', '-tree'], capture_output=True, text=True, env=ENV).stdout
    res = []
    for l in out.splitlines():
        m = re.match(r'\s+(0x[0-9a-f]+) (?:"(.*)"|\(has no name\)): \("andview"', l)
        if not m or '10x10' in l or ' 1x1+' in l:
            continue
        wid = int(m.group(1), 16)
        try:
            a = _d.create_resource_object('window', wid).get_attributes()
        except Exception:
            continue
        if not a.override_redirect and a.map_state == X.IsViewable:
            res.append((wid, m.group(2) or ''))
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
    w = _d.create_resource_object('window', wid)
    p = w.get_full_property(_d.intern_atom('_NET_WM_NAME'), _d.intern_atom('UTF8_STRING'))
    return p.value.decode() if p else ''


def kc(name):
    return _d.keysym_to_keycode(XK.string_to_keysym(name))


def key(wid, name, *mods):
    w = _d.create_resource_object('window', wid)
    w.set_input_focus(X.RevertToParent, X.CurrentTime); _d.sync(); time.sleep(0.15)
    for m in mods: xtest.fake_input(_d, X.KeyPress, kc(m))
    xtest.fake_input(_d, X.KeyPress, kc(name)); xtest.fake_input(_d, X.KeyRelease, kc(name))
    for m in reversed(mods): xtest.fake_input(_d, X.KeyRelease, kc(m))
    _d.sync(); time.sleep(0.25)


def typetext(wid, text):
    names = {'.': 'period', '_': 'underscore', ' ': 'space', '/': 'slash', '-': 'minus'}
    for ch in text:
        key(wid, names.get(ch, ch), *(['Shift_L'] if ch == '_' or ch.isupper() else []))


def move(x, y):
    xtest.fake_input(_d, X.MotionNotify, x=x, y=y); _d.sync(); time.sleep(0.05)


def click(x, y, mods=(), double=False):
    move(x, y)
    for m in mods: xtest.fake_input(_d, X.KeyPress, kc(m))
    for _ in range(2 if double else 1):
        xtest.fake_input(_d, X.ButtonPress, 1); xtest.fake_input(_d, X.ButtonRelease, 1)
    for m in mods: xtest.fake_input(_d, X.KeyRelease, kc(m))
    _d.sync(); time.sleep(0.3)


def geom(wid):
    out = subprocess.run(['xwininfo', '-id', hex(wid)], capture_output=True, text=True, env=ENV).stdout
    g = {k: int(v) for k, v in re.findall(r'(Absolute upper-left [XY]|Width|Height):\s+(-?\d+)', out)}
    return g['Absolute upper-left X'], g['Absolute upper-left Y'], g['Width'], g['Height']


def shot(wid, path, crop=None):
    args = ['import', '-window', hex(wid) if wid else 'root'] + (['-crop', crop] if crop else []) + [path]
    subprocess.run(args, env=ENV)
    return path
