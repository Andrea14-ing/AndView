"""Builds every fixture the GUI suites use, under <work>/fixtures/<set>; run_all.sh copies a
fresh set into <work>/<set> before each suite. Usage: python3 fixtures.py <work folder>"""
import os, sys, math, struct, random, time, subprocess, shutil
from PIL import Image, ImageDraw

W16, H16 = 320, 240


def v16(x, y):   # truth of rgb16.tif
    return ((x * 197 + y * 13) * 7 % 65536, (y * 263 + x * 5) * 3 % 65536, ((x ^ y) * 251 + 1000) % 65536)


def write_tiff16(path, w, h, f):
    data = b''.join(struct.pack('<3H', *f(x, y)) for y in range(h) for x in range(w))
    entries = [(256, 4, 1, w), (257, 4, 1, h), (258, 3, 3, None), (259, 3, 1, 1), (262, 3, 1, 2),
               (273, 4, 1, None), (277, 3, 1, 3), (278, 4, 1, h), (279, 4, 1, len(data)), (284, 3, 1, 1)]
    ifd_off = 8; n = len(entries); bps_off = ifd_off + 2 + 12 * n + 4; data_off = bps_off + 6
    out = b'II*\x00' + struct.pack('<I', ifd_off) + struct.pack('<H', n)
    for tag, typ, cnt, val in entries:
        if tag == 258: out += struct.pack('<HHII', tag, typ, cnt, bps_off)
        elif tag == 273: out += struct.pack('<HHII', tag, typ, cnt, data_off)
        elif typ == 3: out += struct.pack('<HHIHH', tag, typ, cnt, val, 0)
        else: out += struct.pack('<HHII', tag, typ, cnt, val)
    out += struct.pack('<I', 0) + struct.pack('<3H', 16, 16, 16) + data
    open(path, 'wb').write(out)


def bands(w, h, seed):
    """colorful hue bands with a red ellipse, like the photos of the first test set"""
    im = Image.new('RGB', (w, h)); px = im.load()
    for x in range(w):
        for y in range(0, h, 4):
            t = x / w
            c = (int(255 * abs(math.sin(3 * t + seed))), int(255 * abs(math.sin(5 * t + 1 + seed))), int(255 * (y / h)))
            for k in range(4):
                if y + k < h: px[x, y + k] = c
    ImageDraw.Draw(im).ellipse([w * 0.35, h * 0.3, w * 0.65, h * 0.7], fill=(220, 40, 40))
    return im


def gt(d):
    random.seed(3)
    im = Image.new('RGB', (1600, 1200)); dr = ImageDraw.Draw(im)
    for y in range(1200):
        v = 60 + int(130 * y / 1200); dr.line([(0, y), (1599, y)], fill=(v, int(v * 0.9), int(v * 0.8)))
    dr.ellipse([500, 350, 1100, 850], fill=(170, 80, 70)); dr.rectangle([100, 100, 400, 300], fill=(80, 140, 90))
    px = im.load()
    for i in range(250000):
        x = random.randrange(1600); y = random.randrange(1200); r, g, b = px[x, y]; n = random.randint(-10, 10)
        px[x, y] = (max(0, min(255, r + n)), max(0, min(255, g + n)), max(0, min(255, b + n)))
    ex2 = Image.Exif(); ex2[0x010f] = 'TestCam'; ex2[0x0110] = 'Model X100'
    im.save(os.path.join(d, 'a_lowc.jpg'), quality=92, exif=ex2.tobytes())
    ex = Image.Exif()   # 4000x3000 stored, orientation 6: shown as 3000x4000
    ex[0x010f] = 'TestCam'; ex[0x0110] = 'Model X100'; ex[0x0112] = 6; ex[0x013b] = 'Andrea'
    ex[0x8769] = {0x9003: '2024:07:15 18:30:00', 0x829a: (1, 250), 0x829d: (28, 10), 0x8827: 200}
    ex[0x8825] = {1: 'N', 2: (45.0, 27.0, 50.4), 3: 'E', 4: (9.0, 11.0, 24.0), 6: 120.0}
    bands(4000, 3000, 0).save(os.path.join(d, 'b_photo.jpg'), quality=92, exif=ex.tobytes())
    bands(800, 600, 2).save(os.path.join(d, 'c_plain.png'))
    bands(1024, 768, 4).save(os.path.join(d, 'd_trash.jpg'), quality=90)


def rtest(d):
    for name, ang, vert in (('tilt_h.png', 5.0, False), ('tilt_v.png', -4.0, True)):
        im = Image.new('RGB', (1200, 800), (235, 235, 235)); dr = ImageDraw.Draw(im)
        for x in range(0, 1200, 60):
            dr.rectangle([x, 0, x + 29, 20], fill=(180, 200, 230))
        a = math.radians(ang); cx, cy = 600, 400
        dx, dy = (math.cos(a) * 500, math.sin(a) * 500) if not vert else (math.sin(-a) * 350, math.cos(a) * 350)
        dr.line([cx - dx, cy - dy, cx + dx, cy + dy], fill=(0, 0, 0), width=7)
        im.save(os.path.join(d, name))


def ca(d):
    im = Image.new('RGB', (640, 480)); px = im.load()
    for y in range(480):
        for x in range(640):
            px[x, y] = ((x * 3 + y) % 256, (y * 2 + (x * 7) % 31) % 256, (x * y // 50 + 40) % 256)
    im.save(os.path.join(d, 'noise8.png'))
    im.save(os.path.join(d, 'prophoto.png'), icc_profile=open('/usr/share/color/icc/colord/ProPhotoRGB.icc', 'rb').read())
    Image.new('RGB', (300, 300), (255, 0, 0)).save(
        os.path.join(d, 'swapped.png'), icc_profile=open('/usr/share/color/icc/colord/SwappedRedAndGreen.icc', 'rb').read())
    write_tiff16(os.path.join(d, 'rgb16.tif'), W16, H16, v16)
    g = Image.new('I;16', (300, 200)); gp = g.load()
    for y in range(200):
        for x in range(300):
            gp[x, y] = (x * 211 + y * 97) % 65536
    g.save(os.path.join(d, 'gray16.png'))


def vid(d):
    gst = ['gst-launch-1.0', '-q', 'videotestsrc', 'num-buffers=50']
    subprocess.run(gst + ['pattern=smpte', '!', 'video/x-raw,width=640,height=360,framerate=25/1', '!', 'avenc_mpeg4',
                          '!', 'mp4mux', '!', 'filesink', 'location=' + os.path.join(d, 'clip1.mp4')], check=True)
    subprocess.run(gst + ['pattern=ball', '!', 'video/x-raw,width=320,height=240,framerate=25/1', '!', 'avenc_mpeg4',
                          '!', 'matroskamux', '!', 'filesink', 'location=' + os.path.join(d, 'clip2.mkv')], check=True)
    p = os.path.join(d, 'clip1.mp4'); b = bytearray(open(p, 'rb').read())
    i = b.find(b'mvhd'); t = 1714558830 + 2082844800   # 2024-05-01 10:20:30 UTC
    if b[i + 4] == 0: b[i + 8:i + 12] = struct.pack('>I', t)
    else: b[i + 8:i + 16] = struct.pack('>Q', t)
    open(p, 'wb').write(b)
    for n, dt in (('IMG_0001.jpg', '2024:05:01 12:00:00'), ('IMG_0002.jpg', '2024:05:01 12:30:00')):
        im = Image.new('RGB', (800, 600), (90, 140, 200)); ex = Image.Exif(); ex.get_ifd(0x8769)[36867] = dt
        im.save(os.path.join(d, n), exif=ex)
    tm = time.mktime((2023, 8, 9, 7, 6, 5, 0, 0, -1)); os.utime(os.path.join(d, 'clip2.mkv'), (tm, tm))


if __name__ == '__main__':
    root = os.path.join(sys.argv[1], 'fixtures')
    for name, fn in (('gt', gt), ('rtest', rtest), ('ca', ca), ('vid', vid)):
        d = os.path.join(root, name)
        if os.path.isdir(d) and os.listdir(d):
            continue
        os.makedirs(d, exist_ok=True)
        fn(d)
        print('fixtures:', name, sorted(os.listdir(d)))
