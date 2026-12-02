/* bench.c - quality and speed checks for AndView's image operations */
#include "common.h"
#include <math.h>
#include <string.h>

static GdkPixbuf *mk(int w, int h) { return gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h); }
static guchar *px(GdkPixbuf *p, int x, int y) { return gdk_pixbuf_get_pixels(p) + y * gdk_pixbuf_get_rowstride(p) + x * gdk_pixbuf_get_n_channels(p); }
static void fill(GdkPixbuf *p, int r, int g, int b) { gdk_pixbuf_fill(p, (guint32)r << 24 | g << 16 | b << 8 | 255); }
static double lum(const guchar *q) { return 0.2126 * q[0] + 0.7152 * q[1] + 0.0722 * q[2]; }
static double now(void) { return g_get_monotonic_time() / 1000.0; }
static double gauss_rand(GRand *r) { double u = g_rand_double(r) + 1e-12, v = g_rand_double(r); return sqrt(-2 * log(u)) * cos(2 * G_PI * v); }

static double psnr(GdkPixbuf *a, GdkPixbuf *b)
{
    int w = gdk_pixbuf_get_width(a), h = gdk_pixbuf_get_height(a);
    double se = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++) {
        double d = px(a, x, y)[c] - px(b, x, y)[c]; se += d * d; }
    return 10 * log10(255.0 * 255 / (se / (3.0 * w * h)));
}

/* width (px) of the 10%-90% rise across a vertical step edge, on the column means */
static double edge_width(GdkPixbuf *p, int x0, int x1, double lo, double hi)
{
    int h = gdk_pixbuf_get_height(p);
    double a = lo + 0.1 * (hi - lo), b = lo + 0.9 * (hi - lo), xa = -1, xb = -1, prev = 0;
    for (int x = x0; x < x1; x++) {
        double l = 0; for (int y = 0; y < h; y++) l += lum(px(p, x, y)); l /= h;
        if (xa < 0 && l > a) xa = x - 1 + (a - prev) / (l - prev);
        if (xb < 0 && l > b) xb = x - 1 + (b - prev) / (l - prev);
        prev = l;
    }
    return xb - xa;
}

static double chroma(GdkPixbuf *p)
{
    int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p); double s = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { guchar *q = px(p, x, y); double l = lum(q);
        s += fabs(q[0] - l) + fabs(q[1] - l) + fabs(q[2] - l); }
    return s / (w * (double)h);
}

static GdkPixbuf *big_photo(void)
{
    GdkPixbuf *p = mk(6000, 4000); GRand *r = g_rand_new_with_seed(1);
    for (int y = 0; y < 4000; y++) for (int x = 0; x < 6000; x++) { guchar *q = px(p, x, y);
        int base = (x / 300 + y / 300) % 2 ? 180 : 60;
        for (int c = 0; c < 3; c++) q[c] = CLAMP(base + c * 10 + gauss_rand(r) * 8, 0, 255); }
    g_rand_free(r); return p;
}

int main(int argc, char **argv)
{
    formats_init();
    GRand *rnd = g_rand_new_with_seed(42);

    g_print("== Gaussian blur accuracy (impulse response, sigma 1/3/10) ==\n");
    for (int k = 0; k < 3; k++) {
        double sig = (double[]){1, 3, 10}[k];
        int n = 161, c = n / 2; GdkPixbuf *p = mk(n, n); fill(p, 0, 0, 0);
        /* impulse scaled up so 8-bit rounding does not dominate */
        GdkPixbuf *q = mk(n, n); fill(q, 0, 0, 0);
        for (int y = c - 2; y <= c + 2; y++) for (int x = c - 2; x <= c + 2; x++) px(p, x, y)[0] = 255;
        GdkPixbuf *b = img_blur(p, sig);
        double m2 = 0, tot = 0;
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) { double v = px(b, x, y)[0]; tot += v; m2 += v * ((x - c) * (x - c)); }
        double meas = sqrt(m2 / tot - 2.0);   /* subtract the 5x5 source variance (2.0) */
        g_print("  sigma %4.1f -> measured %5.2f (%+.0f%%), energy kept %.3f\n", sig, meas, 100 * (meas / sig - 1), tot / (25 * 255.0));
        g_object_unref(p); g_object_unref(q); g_object_unref(b);
    }

    g_print("== Unsharp mask ==\n");
    {
        GdkPixbuf *p = mk(200, 50); fill(p, 100, 100, 100);
        GdkPixbuf *s = img_unsharp(p, 1.0, 2.0, 0);
        g_print("  flat image unchanged: %s\n", psnr(p, s) > 99 ? "yes" : "NO");
        for (int y = 0; y < 50; y++) for (int x = 100; x < 200; x++) memset(px(p, x, y), 160, 3);
        GdkPixbuf *s2 = img_unsharp(p, 1.0, 2.0, 0);
        int mn = 255, mx = 0; for (int x = 0; x < 200; x++) { int v = px(s2, x, 25)[0]; mn = MIN(mn, v); mx = MAX(mx, v); }
        g_print("  step 100->160, amount 100%% r2: undershoot %d, overshoot %d\n", 100 - mn, mx - 160);
        GdkPixbuf *n = mk(400, 400);
        for (int y = 0; y < 400; y++) for (int x = 0; x < 400; x++) { guchar *q = px(n, x, y); int g = 120 + (int)(gauss_rand(rnd) * 6);
            q[0] = CLAMP(g + gauss_rand(rnd) * 3, 0, 255); q[1] = g; q[2] = CLAMP(g + gauss_rand(rnd) * 3, 0, 255); }
        GdkPixbuf *ns = img_unsharp(n, 1.5, 1.0, 0);
        g_print("  colour noise after sharpening: x%.2f (1.00 = no colour fringing added)\n", chroma(ns) / chroma(n));
        g_object_unref(p); g_object_unref(s); g_object_unref(s2); g_object_unref(n); g_object_unref(ns);
    }

    g_print("== Noise reduction (blocks + gradient, noise sigma 12) ==\n");
    {
        int W = 512, H = 256; GdkPixbuf *clean = mk(W, H), *noisy = mk(W, H);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            int v = x < W / 2 ? ((x / 64) % 2 ? 70 : 170) : 40 + (x - W / 2) * 180 / (W / 2);
            for (int c = 0; c < 3; c++) { px(clean, x, y)[c] = v; px(noisy, x, y)[c] = CLAMP(v + gauss_rand(rnd) * 12, 0, 255); } }
        GdkPixbuf *d = img_denoise(noisy, 1.5, 15);
        GdkPixbuf *d2 = img_denoise(noisy, 3, 30);
        g_print("  PSNR noisy %.2f dB -> default %.2f dB, strong %.2f dB\n", psnr(clean, noisy), psnr(clean, d), psnr(clean, d2));
        g_print("  edge 10-90%% width: clean %.1f px, noisy %.1f, default %.1f px, strong %.1f px\n",
                edge_width(clean, 100, 160, 70, 170), edge_width(noisy, 100, 160, 70, 170),
                edge_width(d, 100, 160, 70, 170), edge_width(d2, 100, 160, 70, 170));
        g_object_unref(clean); g_object_unref(noisy); g_object_unref(d); g_object_unref(d2);
    }

    g_print("== Shadows/highlights and clarity: halo at a dark|bright edge ==\n");
    {
        int W = 600, H = 60; GdkPixbuf *p = mk(W, H);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) memset(px(p, x, y), x < W / 2 ? 30 : 220, 3);
        ShadowsHL sh = {35, 128, 25, 128, 40, 0, 0};
        GdkPixbuf *s = img_shadows_highlights(p, &sh, FALSE);
        double dark_far = px(s, 50, 30)[0], dark_near = px(s, W / 2 - 3, 30)[0];
        double br_far = px(s, W - 50, 30)[0], br_near = px(s, W / 2 + 3, 30)[0];
        g_print("  shadows/highlights: dark side far %.0f near edge %.0f | bright side far %.0f near edge %.0f\n",
                dark_far, dark_near, br_far, br_near);
        g_print("  -> halo %.0f levels (0 = uniform lift)\n", fabs(dark_far - dark_near) + fabs(br_far - br_near));
        GdkPixbuf *c = img_clarity(p, 0.6, 25);
        g_print("  clarity: dark near edge %d (was 30), bright near edge %d (was 220)\n", px(c, W / 2 - 3, 30)[0], px(c, W / 2 + 3, 30)[0]);
        GdkPixbuf *tx = mk(400, 400);
        for (int y = 0; y < 400; y++) for (int x = 0; x < 400; x++) memset(px(tx, x, y), 128 + (int)(8 * sin(x / 4.0) * sin(y / 5.0)), 3);
        GdkPixbuf *tc = img_clarity(tx, 0.6, 25);
        double s0 = 0, s1 = 0; for (int y = 50; y < 350; y++) for (int x = 50; x < 350; x++) { s0 += pow(px(tx, x, y)[0] - 128, 2); s1 += pow(px(tc, x, y)[0] - 128, 2); }
        g_print("  clarity on fine texture: contrast x%.2f (>1 = detail boosted)\n", sqrt(s1 / s0));
        g_object_unref(tx); g_object_unref(tc);
        g_object_unref(p); g_object_unref(s); g_object_unref(c);
    }

    g_print("== Tone and colour identities ==\n");
    {
        GdkPixbuf *p = mk(256, 64);
        for (int y = 0; y < 64; y++) for (int x = 0; x < 256; x++) { guchar *q = px(p, x, y); q[0] = x; q[1] = (x * 7 + y * 3) & 255; q[2] = 255 - x; }
        GdkPixbuf *a = gdk_pixbuf_copy(p); img_lighting(a, 0, 0, 1); g_print("  lighting neutral = identity: %s\n", psnr(p, a) > 99 ? "yes" : "NO");
        GdkPixbuf *b = gdk_pixbuf_copy(p); img_color(b, 0, 0, 0, 0, 0); g_print("  colors neutral = identity: %s (PSNR %.1f)\n", psnr(p, b) > 99 ? "yes" : "NO", psnr(p, b));
        GdkPixbuf *c = gdk_pixbuf_copy(p); img_color(c, 0, 360, 0, 0, 0); g_print("  hue +360 = identity: PSNR %.1f dB\n", psnr(p, c));
        GdkPixbuf *d = gdk_pixbuf_copy(p); img_color(d, -100, 0, 0, 0, 0);
        int maxspread = 0; for (int x = 0; x < 256; x++) { guchar *q = px(d, x, 10); maxspread = MAX(maxspread, MAX(abs(q[0] - q[1]), abs(q[1] - q[2]))); }
        g_print("  saturation -100 gives gray: max channel spread %d\n", maxspread);
        GdkPixbuf *e = gdk_pixbuf_copy(p); img_color(e, 0, 90, 0, 0, 0);
        double dl = 0; for (int x = 0; x < 256; x++) dl += fabs(lum(px(e, x, 10)) - lum(px(p, x, 10)));
        g_print("  hue +90 keeps luminance: mean change %.2f levels\n", dl / 256);
        GdkPixbuf *f = mk(256, 8); for (int x = 0; x < 256; x++) for (int y = 0; y < 8; y++) memset(px(f, x, y), 50 + x * 150 / 255, 3);
        img_auto_levels(f); g_print("  auto levels on range 50..200 -> %d..%d\n", px(f, 0, 0)[0], px(f, 255, 0)[0]);
        GdkPixbuf *g = gdk_pixbuf_copy(p); img_lighting(g, 30, 0, 1);
        int clipped = 0; for (int x = 0; x < 256; x++) clipped += px(g, x, 0)[0] == 255;
        g_print("  brightness +30: %d of 256 levels clipped to white\n", clipped);
        g_object_unref(p); g_object_unref(a); g_object_unref(b); g_object_unref(c); g_object_unref(d); g_object_unref(e); g_object_unref(f); g_object_unref(g);
    }

    g_print("== Downscale aliasing (1-px checkerboard to 33%%; ideal = flat gray) ==\n");
    {
        GdkPixbuf *p = mk(900, 900);
        for (int y = 0; y < 900; y++) for (int x = 0; x < 900; x++) memset(px(p, x, y), (x + y) % 2 ? 255 : 0, 3);
        GdkInterpType t[3] = {GDK_INTERP_BILINEAR, GDK_INTERP_HYPER, 0}; const char *nm[3] = {"bilinear", "hyper", "img_resize"};
        for (int i = 0; i < 3; i++) { GdkPixbuf *s = i < 2 ? gdk_pixbuf_scale_simple(p, 300, 300, t[i]) : img_resize(p, 300, 300); double m = 0, v = 0;
            for (int y = 0; y < 300; y++) for (int x = 0; x < 300; x++) m += px(s, x, y)[0]; m /= 90000;
            for (int y = 0; y < 300; y++) for (int x = 0; x < 300; x++) v += pow(px(s, x, y)[0] - m, 2);
            g_print("  %-8s mean %.0f, std %.1f\n", nm[i], m, sqrt(v / 90000)); g_object_unref(s); }
        g_object_unref(p);
    }

    g_print("== Speed on a 24 MP photo (6000x4000) ==\n");
    {
        GdkPixbuf *p = big_photo(); double t;
        guchar lut[3][256]; for (int c = 0; c < 3; c++) for (int i = 0; i < 256; i++) lut[c][i] = 255 - i;
#define TIME(name, expr) do { t = now(); GdkPixbuf *r_ = (expr); g_print("  %-22s %6.0f ms\n", name, now() - t); if (r_) g_object_unref(r_); } while (0)
#define TIMEI(name, stmt) do { GdkPixbuf *c_ = gdk_pixbuf_copy(p); t = now(); stmt; g_print("  %-22s %6.0f ms\n", name, now() - t); g_object_unref(c_); } while (0)
        TIMEI("lighting (LUT)", img_lighting(c_, 10, 10, 1.1));
        TIMEI("curves/levels (LUT)", img_apply_lut(c_, lut));
        TIMEI("colors", img_color(c_, 20, 10, 0, 0, 0));
        TIMEI("auto levels", img_auto_levels(c_));
        TIME("blur r3", img_blur(p, 3));
        TIME("blur r20", img_blur(p, 20));
        TIME("sharpen", img_unsharp(p, 0.8, 1.0, 2));
        TIME("clarity", img_clarity(p, 0.6, 25));
        TIME("noise reduction", img_denoise(p, 1.5, 15));
        ShadowsHL sh = {35, 128, 25, 128, 40, 0, 0}, tone = {35, 128, 25, 128, 40, 20, 15};
        TIME("shadows/highlights", img_shadows_highlights(p, &sh, FALSE));
        TIME("shadows/highlights + contrast, saturation", img_shadows_highlights(p, &tone, FALSE));
        TIME("resize to 1920 (gdk hyper)", gdk_pixbuf_scale_simple(p, 1920, 1280, GDK_INTERP_HYPER));
        TIME("resize to 1920 (img_resize)", img_resize(p, 1920, 1280));
        g_object_unref(p);
    }
    return 0;
}
