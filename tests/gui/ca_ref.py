"""Pure-Python reference of ColorAnalysis.py's measurement (no numpy/skimage needed):
circle mask, mean RGB, mean of per-pixel skimage LAB, colorsys HSV, skimage rgb2xyz of the mean.
For a file with a profile other than sRGB, XYZ comes from that profile instead, read here from
its matrix and tone curves (no LittleCMS) and adapted from D50 to D65 with Bradford."""
import colorsys, math, re, struct

NUM = r'([-+]?\d+\.\d+|[-+]?\d+)'


def lin(c): return ((c + 0.055) / 1.055) ** 2.4 if c > 0.04045 else c / 12.92


def rgb2xyz(r, g, b):
    r, g, b = lin(r), lin(g), lin(b)
    return (0.412453*r + 0.357580*g + 0.180423*b, 0.212671*r + 0.715160*g + 0.072169*b, 0.019334*r + 0.119193*g + 0.950227*b)


def f(t): return t ** (1/3) if t > 0.008856 else 7.787 * t + 16/116


def xyz2lab(X, Y, Z):
    fx, fy, fz = f(X / 0.95047), f(Y), f(Z / 1.08883)
    return 116*fy - 16, 500*(fx - fy), 200*(fy - fz)


def _s15(b): return struct.unpack('>i', b)[0] / 65536.0


def _trc(d):
    """the tone curve of a 'curv' or 'para' tag as a function of 0..1"""
    kind = d[:4]
    if kind == b'curv':
        n = struct.unpack('>I', d[8:12])[0]
        if n == 0:
            return lambda x: x
        if n == 1:
            g = struct.unpack('>H', d[12:14])[0] / 256.0
            return lambda x: x ** g
        tab = [v / 65535.0 for v in struct.unpack('>%dH' % n, d[12:12 + 2 * n])]
        def interp(x):
            t = min(max(x, 0.0), 1.0) * (n - 1); i = min(int(t), n - 2)
            return tab[i] + (tab[i + 1] - tab[i]) * (t - i)
        return interp
    if kind == b'para':
        ft = struct.unpack('>H', d[8:10])[0]
        P = [_s15(d[12 + 4 * i:16 + 4 * i]) for i in range({0: 1, 1: 3, 2: 4, 3: 5, 4: 7}[ft])]
        g = P[0]
        if ft == 0: return lambda x: x ** g
        a, b = P[1], P[2]
        if ft == 1: return lambda x: (a * x + b) ** g if x >= -b / a else 0.0
        c = P[3]
        if ft == 2: return lambda x: (a * x + b) ** g + c if x >= -b / a else c
        dd = P[4]
        if ft == 3: return lambda x: (a * x + b) ** g if x >= dd else c * x
        e, f = P[5], P[6]
        return lambda x: (a * x + b) ** g + e if x >= dd else c * x + f
    raise ValueError('unsupported curve ' + repr(kind))


BRADFORD_D50_D65 = ((0.9555766, -0.0230393, 0.0631636), (-0.0282895, 1.0099416, 0.0210077), (0.0122982, -0.0204830, 1.3299098))


def profile_xyz(icc):
    """rgb (0..1, in the profile's space) -> XYZ D65, for a matrix/TRC RGB profile"""
    n = struct.unpack('>I', icc[128:132])[0]
    tags = {}
    for i in range(n):
        sig, off, size = struct.unpack('>4sII', icc[132 + 12 * i:144 + 12 * i])
        tags[sig] = icc[off:off + size]
    col = [[_s15(tags[t][8 + 4 * k:12 + 4 * k]) for k in range(3)] for t in (b'rXYZ', b'gXYZ', b'bXYZ')]
    curves = [_trc(tags[t]) for t in (b'rTRC', b'gTRC', b'bTRC')]
    def conv(r, g, b):
        lin = [curves[0](r), curves[1](g), curves[2](b)]
        d50 = [sum(col[c][k] * lin[c] for c in range(3)) for k in range(3)]
        return tuple(sum(BRADFORD_D50_D65[k][j] * d50[j] for j in range(3)) for k in range(3))
    return conv


def sample(get, w, h, ix, iy, r, maxval, icc=None):
    rgb2xyz_ = profile_xyz(icc) if icc else rgb2xyz
    pts = [(x, y) for y in range(max(0, iy-r), min(h-1, iy+r)+1) for x in range(max(0, ix-r), min(w-1, ix+r)+1)
           if (x-ix)**2 + (y-iy)**2 <= r*r] if r > 0 else [(ix, iy)]
    n = len(pts); sr = sg = sb = sL = sa = sbb = 0.0
    for x, y in pts:
        R, G, B = get(x, y); sr += R; sg += G; sb += B
        L, a, b = xyz2lab(*rgb2xyz_(R/maxval, G/maxval, B/maxval)); sL += L; sa += a; sbb += b
    rv, gv, bv, L, a, b = sr/n, sg/n, sb/n, sL/n, sa/n, sbb/n
    rn, gn, bn = rv/maxval, gv/maxval, bv/maxval
    hh, ss, vv = colorsys.rgb_to_hsv(rn, gn, bn)
    X, Y, Z = rgb2xyz_(rn, gn, bn); s = X + Y + Z
    return dict(n=n, rv=rv, gv=gv, bv=bv, rn=rn, gn=gn, bn=bn, r8=int(rn*255+.5), g8=int(gn*255+.5), b8=int(bn*255+.5),
                h=hh*360, s=ss, v=vv, L=L, a=a, b=b, C=math.hypot(a, b), H=math.degrees(math.atan2(b, a)) % 360,
                X=X, Y=Y, Z=Z, cx=X/s if s > 1e-6 else 0, cy=Y/s if s > 1e-6 else 0)


def parse(txt):
    """the measurements of an exported PixelData report"""
    meas = []
    for blk in txt.split('┌── Measure')[1:]:
        blk = re.sub(' +', ' ', blk)
        g = lambda pat: [float(v) for v in re.search(pat, blk).groups()]
        m = {}
        m['ix'], m['iy'] = g(r'x = (\d+)\s+y = (\d+)')
        smp = re.search(r'Sampling\s+(.*)', blk).group(1)
        m['n'] = int(re.search(r'of (\d+) samples', smp).group(1)) if 'samples' in smp else 1
        m['r'] = int(re.search(r'r=(\d+)', smp).group(1)) if 'r=' in smp else 0
        m['rv'], m['gv'], m['bv'] = g(r'RGB 0–(?:255|65535)\s+R = ' + NUM + r'\s+G = ' + NUM + r'\s+B = ' + NUM)
        m['h'], m['s'], m['v'] = g(r'HSV\s+H = ' + NUM + r'°\s+S = ' + NUM + r'\s+V = ' + NUM)
        m['L'], m['a'], m['b'] = g(r'CIELAB\s+L\* = ' + NUM + r'\s+a\* = ' + NUM + r'\s+b\* = ' + NUM)
        _, m['C'], m['H'] = g(r'CIELCH\s+L\* = ' + NUM + r'\s+C\* = ' + NUM + r'\s+H = ' + NUM)
        m['X'], m['Y'], m['Z'] = g(r'XYZ \(D65\)\s+X = ' + NUM + r'\s+Y = ' + NUM + r'\s+Z = ' + NUM)
        m['cx'], m['cy'] = g(r'CIE xy\s+x = ' + NUM + r'\s+y = ' + NUM)
        m['hex'] = re.search(r'Hex[^#]*#([0-9A-F]{6})', blk).group(1)
        meas.append(m)
    return meas


