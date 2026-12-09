"""QR Code board: a rectangle reads only the codes inside it; a link is shown and opened only
after the user confirms (Cancel is the default); other content is shown and copied.
Usage: python3 tests/gui/test_qr.py <work folder>"""
import os, sys, time, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
import qrcode
from PIL import Image
D = os.path.join(S, 'qr')
shutil.rmtree(D, ignore_errors=True); os.makedirs(D)
URL = 'https://www.example.org/andview?q=1'
TEXT = 'WIFI:T:WPA;S:CasaMia;P:segreta;;'
img = Image.effect_noise((1600, 800), 50).convert('RGB')
img.paste(qrcode.make(TEXT, box_size=12, border=4).convert('RGB').resize((500, 500)), (150, 150))
img.paste(qrcode.make(URL, box_size=12, border=4).convert('RGB').resize((500, 500)), (950, 150))
img.save(os.path.join(D, 'codes.jpg'), quality=92)
# the test's own "web browser": it writes the address to a file, so no real browser opens
MARK = os.path.join(S, 'qr_opened.txt')
apps = os.path.join(os.environ['XDG_DATA_HOME'], 'applications'); os.makedirs(apps, exist_ok=True)
open(os.path.join(apps, 'andview-test-browser.desktop'), 'w').write(
    '[Desktop Entry]\nType=Application\nName=Test browser\nNoDisplay=true\n'
    f'Exec=sh -c \'printf %s "$1" > {MARK}\' sh %u\n'
    'MimeType=x-scheme-handler/http;x-scheme-handler/https;\n')
cfg = os.environ['XDG_CONFIG_HOME']; os.makedirs(cfg, exist_ok=True)
open(os.path.join(cfg, 'mimeapps.list'), 'w').write(
    '[Default Applications]\nx-scheme-handler/http=andview-test-browser.desktop\n'
    'x-scheme-handler/https=andview-test-browser.desktop\n')
if os.path.exists(MARK): os.remove(MARK)
env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
log = open(os.path.join(S, 't', 'gui_qr.log'), 'w')


def clipboard():
    return subprocess.run(['xsel', '-b', '-o'], capture_output=True, text=True, env={**os.environ, 'DISPLAY': ':7'},
                          timeout=5).stdout


def press_drag(x1, y1, x2, y2):
    move(x1, y1)
    xtest.fake_input(d, X.ButtonPress, 1); d.sync(); time.sleep(0.1)
    for i in range(1, 11):
        move(x1 + (x2 - x1) * i // 10, y1 + (y2 - y1) * i // 10)
    xtest.fake_input(d, X.ButtonRelease, 1); d.sync(); time.sleep(1.0)


subprocess.Popen(['./andview', os.path.join(D, 'codes.jpg')], env=env, stdout=log, stderr=subprocess.STDOUT)
V = find('codes.jpg ('); time.sleep(1.0)
check('viewer opens', V is not None)
key(V, 'q'); Q = find('QR Code Board'); time.sleep(1.0)
check('Q opens the QR Code board', Q is not None)
qx, qy, qw, qh = geom(Q)
aw = qw - 372   # the image area, left of the results panel

# --- left half: only the Wi-Fi code, no link question
press_drag(qx + 10, qy + 60, qx + aw // 2 - 5, qy + qh - 60)
check('no link question for a Wi-Fi code', not find('Open Link?', 1.5))
shot(Q, None, 'qr_wifi.png')
click(qx + aw + 100, qy + qh - 75)   # Copy Text
check('the rectangle reads only the code inside it (Wi-Fi)', clipboard() == TEXT, repr(clipboard()))

# --- right half: the link, which asks first; Enter means Cancel
press_drag(qx + aw // 2 + 5, qy + 60, qx + aw - 10, qy + qh - 60)
L = find('Open Link?', 4)
check('a link asks before opening', L is not None)
if L:
    shot(L, None, 'qr_ask.png')
    key(L, 'Return'); check('Enter cancels (the default)', gone('Open Link?', 3))
time.sleep(0.5)
click(qx + aw + 100, qy + qh - 75)
check('the link is shown and copied', clipboard() == URL, repr(clipboard()))

check('nothing opened after Cancel', not os.path.exists(MARK))

# --- Open Link… asks again; confirmed, the link goes to the web browser
click(qx + aw + 270, qy + qh - 75)
L = find('Open Link?', 3)
check('Open Link… asks again', L is not None)
if L:
    key(L, 'o', 'Alt_L'); gone('Open Link?', 3); time.sleep(2)
check('confirmed: the link is opened in the web browser', os.path.exists(MARK) and open(MARK).read() == URL,
      open(MARK).read() if os.path.exists(MARK) else 'not opened')

# --- Whole Image finds both
key(Q, 'w', 'Alt_L'); time.sleep(1.0)
L = find('Open Link?', 3)
if L:
    key(L, 'Escape'); gone('Open Link?', 3)
click(qx + aw + 100, qy + qh - 75)
check('Whole Image reads both codes', sorted(clipboard().split('\n')) == sorted([TEXT, URL]), repr(clipboard()))
shot(Q, None, 'qr_both.png')
key(Q, 'Escape'); check('Esc closes the board', gone('QR Code Board', 3))
finish()
