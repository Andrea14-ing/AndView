"""Videos: listed in the browser, renamed by date (MP4 creation time, else file date),
skipped by batch convert, and played externally from the viewer and the browser.
Usage: python3 tests/gui/test_video.py <work folder>   (fixtures.py makes <work>/fixtures/vid)
The default video player is replaced by a stub that only records what it was given."""
import os, sys, time, shutil, subprocess, glob
sys.path.insert(0, os.path.dirname(__file__))
from xhelpers import *

WORK = sys.argv[1]
FIX = os.path.join(WORK, 'fixtures', 'vid')
APP = os.path.join(os.path.dirname(__file__), '..', '..', 'andview')
D = os.path.join(WORK, 'vid')
shutil.rmtree(D, ignore_errors=True)
shutil.copytree(FIX, D)
tm = time.mktime((2023, 8, 9, 7, 6, 5, 0, 0, -1))   # the MKV has no date of its own: its file date counts
os.utime(os.path.join(D, 'clip2.mkv'), (tm, tm))
played = os.path.join(WORK, 'played.txt')
if os.path.exists(played): os.remove(played)
cfg, data, cache = (os.path.join(WORK, n) for n in ('cfgv', 'xdg', 'cache'))
os.makedirs(os.path.join(data, 'applications'), exist_ok=True)
os.makedirs(cfg, exist_ok=True)
with open(os.path.join(data, 'applications', 'andview-test-player.desktop'), 'w') as f:
    f.write("[Desktop Entry]\nType=Application\nName=Test Player\nMimeType=video/mp4;video/x-matroska;\n"
            f"Exec=sh -c 'echo \"$1\" >> {played}' sh %f\n")
with open(os.path.join(cfg, 'mimeapps.list'), 'w') as f:
    f.write('[Default Applications]\nvideo/mp4=andview-test-player.desktop\nvideo/x-matroska=andview-test-player.desktop\n')

start_display()
env = {**ENV, 'XDG_CONFIG_HOME': cfg, 'XDG_DATA_HOME': data, 'XDG_CACHE_HOME': cache, 'GTK_THEME': 'Adwaita:dark'}
env.pop('GTK_USE_PORTAL', None)
subprocess.Popen(['dbus-run-session', '--', APP, D], env=env, stdout=open(os.path.join(WORK, 'app_video.log'), 'w'),
                 stderr=subprocess.STDOUT)
B = find('/vid – AndView'); time.sleep(3)   # thumbnails of the videos come from ffmpegthumbnailer
check('browser opens on a folder with photos and videos', B is not None)
shot(B, os.path.join(WORK, 'video_browser.png'))

# rename everything: photos by EXIF date, the MP4 by its creation time, the MKV by file date
key(B, 'a', 'Control_L'); key(B, 'm', 'Control_L'); N = find('Batch Rename –'); time.sleep(0.8)
check('Ctrl+A then Batch Rename counts photos and videos', N is not None and '4 files' in title(N), N and title(N))
if N:
    shot(N, os.path.join(WORK, 'video_rename.png'))
    key(N, 'r', 'Alt_L'); gone('Batch Rename –'); time.sleep(1)
lt = lambda t: time.strftime('%Y-%m-%d_%H%M%S', time.localtime(t))
expect = sorted(['2024-05-01_120000_IMG_0001.jpg', '2024-05-01_123000_IMG_0002.jpg',
                 lt(1714558830) + '_clip1.mp4', '2023-08-09_070605_clip2.mkv'])
check('names from EXIF, MP4 creation time and file date', sorted(os.listdir(D)) == expect,
      f'{sorted(os.listdir(D))} expected {expect}')

# batch convert of everything only takes the photos
key(B, 'a', 'Control_L'); key(B, 'b', 'Control_L'); C = find('Batch Convert –'); time.sleep(0.6)
check('Batch Convert skips the videos', C is not None and '2 images' in title(C), C and title(C))
if C: key(C, 'Escape'); gone('Batch Convert –')

# open the first entry (the MKV, oldest name) in the viewer
key(B, 'Home'); key(B, 'Return'); time.sleep(1.5)
t = title(B)
check('a video opens in the viewer as a video', '– Video –' in t and 'clip2.mkv' in t, t)
time.sleep(1.5); shot(B, os.path.join(WORK, 'video_viewer.png'))
key(B, 'p'); time.sleep(1.5)
got = open(played).read().split() if os.path.exists(played) else []
check('P plays it in the external player', got and got[-1].endswith('clip2.mkv'), str(got))
x, y, w, h = geom(B)
click(x + w // 2, y + 26 + (h - 26 - 26) // 2); time.sleep(1.5)   # the Play button sits in the middle
got = open(played).read().split() if os.path.exists(played) else []
check('the Play button plays it too', len(got) == 2, str(got))
key(B, 'Right'); time.sleep(1.2); t = title(B)
check('next entry is a photo again', 'clip' not in t and '800×600' in t, t)
key(B, 'Left'); time.sleep(0.8); key(B, 'Right'); time.sleep(0.8)
check('back and forth across a video works', '800×600' in title(B), title(B))

# browser: View > Play Video Externally on the selected video
key(B, 'Escape'); time.sleep(0.6)
key(B, 'Home'); time.sleep(0.8)
key(B, 'v', 'Alt_L'); time.sleep(0.5); key(B, 'p'); time.sleep(1.5)
got = open(played).read().split() if os.path.exists(played) else []
check('browser View > Play Video plays the selected video', len(got) == 3, str(got))
shot(B, os.path.join(WORK, 'video_preview.png'))
key(B, 'q', 'Control_L'); time.sleep(0.5)
sys.exit(0 if summary() else 1)
