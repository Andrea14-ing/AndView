"""Color Analysis across color spaces: the same nine colors are encoded in sRGB (no profile and
with one), Adobe RGB, ProPhoto, Wide Gamut, Rec. 709 and linear ProPhoto, as 16-bit TIFFs with the
profile embedded. The board must report the same CIELAB, XYZ and xy for every space, equal to the
colors' true values, and its gamut triangle at each profile's primaries; the measured values equal to the
colors' true values; RGB and HSV must be the file's own values. The encodings are computed here from
each profile's matrix and curves (ca_ref), without LittleCMS.
Usage (from the project root): python3 tests/gui/test_colorspaces.py <work folder>"""
import os, re, sys, glob, time, struct, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from legacy import *
import ca_ref

D = os.path.join(S, 'cs')
shutil.rmtree(D, ignore_errors=True); os.makedirs(D)
ICC = '/usr/share/color/icc/colord/'
COLORS = [(200, 40, 40), (40, 160, 70), (60, 90, 190), (230, 190, 150), (128, 128, 128),
          (25, 22, 28), (245, 235, 120), (120, 40, 140), (90, 200, 220)]   # sRGB, inside every gamut below
W = H = 300


def tags(icc):
    n = struct.unpack('>I', icc[128:132])[0]
    return [struct.unpack('>4sII', icc[132 + 12 * i:144 + 12 * i]) for i in range(n)]


def linear_version(icc, name):
    """the same profile with linear tone curves and a new name"""
    entries = tags(icc)
    data = {sig: icc[off:off + size] for sig, off, size in entries}
    curv = b'curv' + b'\0' * 4 + struct.pack('>I', 0)                       # count 0 = identity
    txt = name.encode() + b'\0'
    data[b'desc'] = b'desc' + b'\0' * 4 + struct.pack('>I', len(txt)) + txt + b'\0' * 8 + b'\0' * 3 + b'\0' * 67
    order = [sig for sig, _, _ in entries]
    hdr = bytearray(icc[:128]); body = b''; table = b''
    off = 128 + 4 + 12 * len(order)
    shared = {}
    for sig in order:
        blob = curv if sig in (b'rTRC', b'gTRC', b'bTRC') else data[sig]
        if blob in shared:   # the three curves may share one block
            table += struct.pack('>4sII', sig, shared[blob], len(blob)); continue
        shared[blob] = off + len(body)
        table += struct.pack('>4sII', sig, off + len(body), len(blob))
        body += blob + b'\0' * (-len(blob) % 4)
    out = bytes(hdr) + struct.pack('>I', len(order)) + table + body
    out = bytearray(out); out[0:4] = struct.pack('>I', len(out)); out[84:100] = b'\0' * 16   # size; no profile ID
    return bytes(out)


def inverse(icc):
    """XYZ D65 -> device RGB 0..1 for a matrix/TRC profile (the inverse of ca_ref.profile_xyz)"""
    fwd = ca_ref.profile_xyz(icc)
    cols = [fwd(1, 0, 0), fwd(0, 1, 0), fwd(0, 0, 1)]   # D65 primaries: linear RGB -> XYZ D65
    m = [[cols[c][k] for c in range(3)] for k in range(3)]
    det = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
           + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))
    inv = [[(m[(j + 1) % 3][(i + 1) % 3] * m[(j + 2) % 3][(i + 2) % 3] - m[(j + 1) % 3][(i + 2) % 3] * m[(j + 2) % 3][(i + 1) % 3]) / det
            for j in range(3)] for i in range(3)]
    n = struct.unpack('>I', icc[128:132])[0]
    t = {sig: icc[off:off + size] for sig, off, size in tags(icc)}
    curves = [ca_ref._trc(t[s]) for s in (b'rTRC', b'gTRC', b'bTRC')]
    def solve(f, y):   # monotonic curve: bisection
        lo, hi = 0.0, 1.0
        for _ in range(60):
            mid = (lo + hi) / 2
            lo, hi = (mid, hi) if f(mid) < y else (lo, mid)
        return (lo + hi) / 2
    def conv(X, Y, Z):
        lin = [sum(inv[k][j] * (X, Y, Z)[j] for j in range(3)) for k in range(3)]
        assert all(-1e-6 <= v <= 1 + 1e-6 for v in lin), f'out of gamut: {lin}'
        return [solve(curves[k], min(max(lin[k], 0), 1)) for k in range(3)]
    return conv


def write_tiff16(path, pixels, icc):
    data = b''.join(struct.pack('<3H', *p) for p in pixels)
    entries = [(256, 4, 1, W), (257, 4, 1, H), (258, 3, 3, 'bps'), (259, 3, 1, 1), (262, 3, 1, 2), (273, 4, 1, 'data'),
               (277, 3, 1, 3), (278, 4, 1, H), (279, 4, 1, len(data)), (284, 3, 1, 1)] + ([(34675, 7, len(icc), 'icc')] if icc else [])
    n = len(entries); bps_off = 8 + 2 + 12 * n + 4; icc_off = bps_off + 6; data_off = icc_off + (len(icc) if icc else 0)
    data_off += data_off % 2
    out = b'II*\x00' + struct.pack('<I', 8) + struct.pack('<H', n)
    for tag, typ, cnt, val in entries:
        v = {'bps': bps_off, 'data': data_off, 'icc': icc_off}.get(val, val)
        out += struct.pack('<HHIHH', tag, typ, cnt, v, 0) if typ == 3 and not isinstance(val, str) else struct.pack('<HHII', tag, typ, cnt, v)
    out += struct.pack('<I', 0) + struct.pack('<3H', 16, 16, 16) + (icc or b'')
    out += b'\0' * (data_off - len(out)) + data
    open(path, 'wb').write(out)


def cell(x, y):   # which of the 3x3 colors a pixel belongs to
    return COLORS[min(y // 100, 2) * 3 + min(x // 100, 2)]


truth_xyz = {c: ca_ref.rgb2xyz(*(v / 255 for v in c)) for c in COLORS}
pro = open(ICC + 'ProPhotoRGB.icc', 'rb').read()
SPACES = [('none', None), ('srgb', open(ICC + 'sRGB.icc', 'rb').read()), ('adobe', open(ICC + 'AdobeRGB1998.icc', 'rb').read()),
          ('prophoto', pro), ('widegamut', open(ICC + 'WideGamutRGB.icc', 'rb').read()),
          ('rec709', open(ICC + 'Rec709.icc', 'rb').read()), ('linear_prophoto', linear_version(pro, 'Linear ProPhoto RGB'))]
enc = {}
for name, icc in SPACES:
    to_dev = inverse(icc) if icc else (lambda X, Y, Z: None)
    table = {c: ([round(v * 65535) for v in to_dev(*truth_xyz[c])] if icc else [v * 257 for v in c]) for c in COLORS}
    enc[name] = table
    write_tiff16(os.path.join(D, f'{name}.tif'), [table[cell(x, y)] for y in range(H) for x in range(W)], icc)
check('9 colors encoded in 7 spaces (all inside each gamut)', len(enc) == 7)
check('the encodings really differ between spaces', len({tuple(enc[n][COLORS[0]]) for n in enc}) >= 5,
      str({n: enc[n][COLORS[0]] for n in enc}))

env = {**os.environ, 'DISPLAY': ':7', 'GTK_THEME': 'Adwaita:dark'}
POINTS = [(400, 302), (400, 402), (500, 502)]   # centers of three cells of the 3x3 grid (image at +250, +252 on screen)


def measure(fname):
    for f in glob.glob(os.path.join(D, '*PixelData.txt')): os.remove(f)
    stop_test_apps(); time.sleep(0.5)
    subprocess.Popen(['./andview', os.path.join(D, fname)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    V = find(fname + ' (', 10); time.sleep(1.0)
    key(V, 'a'); C = find('Color Analysis', 8); time.sleep(2.5)
    if not C:
        return None, ''
    for (x, y) in POINTS:
        click(x, y); time.sleep(0.4)
    key(C, 'e', 'Alt_L'); fc = find('Export Pixel Data'); time.sleep(1.0)
    if fc: key(fc, 'Return'); time.sleep(1.0)
    files = glob.glob(os.path.join(D, '*PixelData.txt'))
    txt = open(files[0], encoding='utf-8').read() if files else ''
    return ca_ref.parse(txt), txt


def lab(xyz): return ca_ref.xyz2lab(*xyz)


results = {}
for name, icc in SPACES:
    meas, txt = measure(f'{name}.tif')
    if not meas or len(meas) != 3:
        check(f'{name}: 3 measurements', False, str(meas)); continue
    worst_e, worst_xyz, own_ok = 0.0, 0.0, True
    for m in meas:
        ix, iy = int(m['ix']), int(m['iy'])
        c = cell(ix, iy)
        L, a, b = lab(truth_xyz[c])
        worst_e = max(worst_e, ((m['L'] - L) ** 2 + (m['a'] - a) ** 2 + (m['b'] - b) ** 2) ** 0.5)
        worst_xyz = max(worst_xyz, max(abs(m[k] - v) for k, v in zip('XYZ', truth_xyz[c])))
        dev = enc[name][c]
        own_ok &= all(abs(m[k] - v) < 0.6 for k, v in zip(('rv', 'gv', 'bv'), dev))   # the file's own 16-bit values
    results[name] = [(int(m['ix']), int(m['iy']), round(m['L'], 2), round(m['a'], 2), round(m['b'], 2)) for m in meas]
    check(f'{name}: CIELAB equals the true color (ΔE ≤ 0.1)', worst_e <= 0.1, f'worst ΔE {worst_e:.4f}')
    # an sRGB-tagged file is measured with the sRGB formulas of the original program, whose matrix
    # differs from colord's sRGB profile by a few 1e-4 (0.03 ΔE); every other profile goes through it
    tol = 4e-4 if name == 'srgb' else 5e-5
    check(f'{name}: XYZ equals the true color', worst_xyz <= tol, f'worst {worst_xyz:.2e}')
    check(f'{name}: RGB shows the file\'s own values', own_ok, str([(m['rv'], m['gv'], m['bv']) for m in meas]))
    # the gamut triangle: the profile's primaries, as computed here from its matrix and curves
    g = re.search(r'Gamut \(CIE xy, D65\): R ([\d.]+), ([\d.]+)\s+G ([\d.]+), ([\d.]+)\s+B ([\d.]+), ([\d.]+)', txt)
    conv = ca_ref.profile_xyz(icc) if icc and name != 'srgb' else ca_ref.rgb2xyz
    want = []
    for e in ((1, 0, 0), (0, 1, 0), (0, 0, 1)):
        X, Y, Z = conv(*e); want += [X / (X + Y + Z), Y / (X + Y + Z)]
    got = [float(v) for v in g.groups()] if g else []
    check(f'{name}: gamut triangle at the profile\'s primaries', len(got) == 6 and max(abs(a - b) for a, b in zip(got, want)) < 2e-4,
          f'got {got} want {[round(v, 4) for v in want]}')
    if icc:
        desc = re.search(r'Color profile: (.*)', txt)
        check(f'{name}: profile named in the report', desc is not None and desc.group(1).strip() != '', desc and desc.group(1))
check('same positions measured in every space', len({tuple((p[0], p[1]) for p in v) for v in results.values()}) == 1,
      str({k: [(p[0], p[1]) for p in v] for k, v in results.items()}))
stop_test_apps()
finish()
