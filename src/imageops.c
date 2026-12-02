/* imageops.c - pixel-level editing operations on GdkPixbuf (8-bit RGB/RGBA) */
#include "common.h"
#include <math.h>
#include <string.h>

static inline guchar clampb(double v)
{
    return v <= 0 ? 0 : v >= 255 ? 255 : (guchar)(v + 0.5);
}

/* Iterates over every pixel; p points at its first channel. */
#define PIX_LOOP(pb)                                                                  \
    int w_ = gdk_pixbuf_get_width(pb), h_ = gdk_pixbuf_get_height(pb);                \
    int rs_ = gdk_pixbuf_get_rowstride(pb), nc_ = gdk_pixbuf_get_n_channels(pb);      \
    guchar *px_ = gdk_pixbuf_get_pixels(pb);                                          \
    for (int y_ = 0; y_ < h_; y_++)                                                   \
        for (guchar *p = px_ + (gsize)y_ * rs_, *e_ = p + (gsize)w_ * nc_; p < e_; p += nc_)

void img_apply_lut(GdkPixbuf *pb, guchar lut[3][256])
{
    PIX_LOOP(pb) {
        p[0] = lut[0][p[0]];
        p[1] = lut[1][p[1]];
        p[2] = lut[2][p[2]];
    }
}

/* bright, contrast in [-100, 100]; gamma > 0 (1 = neutral). */
void img_lighting(GdkPixbuf *pb, double bright, double contrast, double gamma)
{
    guchar lut[3][256];
    double c = (contrast + 100.0) / 100.0;
    c *= c;
    for (int i = 0; i < 256; i++) {
        double v = CLAMP((i / 255.0 - 0.5) * c + 0.5, 0.0, 1.0), b = bright / 100.0;
        /* lifting towards white (or scaling towards black) never clips: white stays
         * white and every highlight level stays distinct */
        v = b >= 0 ? v + b * (1 - v) : v * (1 + b);
        v = pow(v, 1.0 / gamma);
        lut[0][i] = lut[1][i] = lut[2][i] = clampb(v * 255.0);
    }
    img_apply_lut(pb, lut);
}

/* sat, dr/dg/db in [-100, 100]; hue in degrees. */
void img_color(GdkPixbuf *pb, double sat, double hue, double dr, double dg, double db)
{
    double a = hue * G_PI / 180.0, c = cos(a), s = sin(a);
    const double m[3][3] = {
        {0.213 + c * 0.787 - s * 0.213, 0.715 - c * 0.715 - s * 0.715, 0.072 - c * 0.072 + s * 0.928},
        {0.213 - c * 0.213 + s * 0.143, 0.715 + c * 0.285 + s * 0.140, 0.072 - c * 0.072 - s * 0.283},
        {0.213 - c * 0.213 - s * 0.787, 0.715 - c * 0.715 + s * 0.715, 0.072 + c * 0.928 + s * 0.072},
    };
    double k = 1.0 + sat / 100.0;
    double o0 = dr * 2.55, o1 = dg * 2.55, o2 = db * 2.55;
    PIX_LOOP(pb) {
        double r = p[0] + o0, g = p[1] + o1, b = p[2] + o2;
        double r2 = m[0][0] * r + m[0][1] * g + m[0][2] * b;
        double g2 = m[1][0] * r + m[1][1] * g + m[1][2] * b;
        double b2 = m[2][0] * r + m[2][1] * g + m[2][2] * b;
        double l = 0.2126 * r2 + 0.7152 * g2 + 0.0722 * b2;
        p[0] = clampb(l + (r2 - l) * k);
        p[1] = clampb(l + (g2 - l) * k);
        p[2] = clampb(l + (b2 - l) * k);
    }
}

void img_grayscale(GdkPixbuf *pb)
{
    PIX_LOOP(pb) {
        guchar l = clampb(0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]);
        p[0] = p[1] = p[2] = l;
    }
}

void img_sepia(GdkPixbuf *pb)
{
    PIX_LOOP(pb) {
        double r = p[0], g = p[1], b = p[2];
        p[0] = clampb(0.393 * r + 0.769 * g + 0.189 * b);
        p[1] = clampb(0.349 * r + 0.686 * g + 0.168 * b);
        p[2] = clampb(0.272 * r + 0.534 * g + 0.131 * b);
    }
}

void img_negative(GdkPixbuf *pb)
{
    PIX_LOOP(pb) {
        p[0] = 255 - p[0];
        p[1] = 255 - p[1];
        p[2] = 255 - p[2];
    }
}

/* Per-channel stretch clipping 0.5% at each end; also removes color casts. */
void img_auto_levels(GdkPixbuf *pb)
{
    guint64 hist[3][256];
    memset(hist, 0, sizeof hist);
    {
        PIX_LOOP(pb) {
            hist[0][p[0]]++;
            hist[1][p[1]]++;
            hist[2][p[2]]++;
        }
    }
    guint64 cut = (guint64)gdk_pixbuf_get_width(pb) * gdk_pixbuf_get_height(pb) / 200;
    guchar lut[3][256];
    for (int ch = 0; ch < 3; ch++) {
        guint64 acc = 0;
        int lo = 0, hi = 255;
        while (lo < 255 && (acc += hist[ch][lo]) <= cut)
            lo++;
        acc = 0;
        while (hi > 0 && (acc += hist[ch][hi]) <= cut)
            hi--;
        for (int i = 0; i < 256; i++)
            lut[ch][i] = hi > lo ? clampb((i - lo) * 255.0 / (hi - lo)) : i;
    }
    img_apply_lut(pb, lut);
}

/* amount: darkening strength 0..100; size: radius (percent) where darkening starts. */
void img_vignette(GdkPixbuf *pb, double amount, double size)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    int rs = gdk_pixbuf_get_rowstride(pb), nc = gdk_pixbuf_get_n_channels(pb);
    guchar *px = gdk_pixbuf_get_pixels(pb);
    double cx = w / 2.0, cy = h / 2.0, maxd = sqrt(cx * cx + cy * cy);
    double inner = CLAMP(size / 100.0, 0.0, 0.99);
    for (int y = 0; y < h; y++) {
        guchar *p = px + (gsize)y * rs;
        for (int x = 0; x < w; x++, p += nc) {
            double d = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy)) / maxd;
            if (d <= inner)
                continue;
            double t = (d - inner) / (1.0 - inner);
            t = t * t * (3 - 2 * t);
            double f = 1.0 - amount / 100.0 * t;
            p[0] = clampb(p[0] * f);
            p[1] = clampb(p[1] * f);
            p[2] = clampb(p[2] * f);
        }
    }
}

void img_redeye(GdkPixbuf *pb, int x0, int y0, int w, int h)
{
    int rs = gdk_pixbuf_get_rowstride(pb), nc = gdk_pixbuf_get_n_channels(pb);
    guchar *px = gdk_pixbuf_get_pixels(pb);
    for (int y = y0; y < y0 + h; y++) {
        guchar *p = px + (gsize)y * rs + (gsize)x0 * nc;
        for (int x = 0; x < w; x++, p += nc) {
            double avg = (p[1] + p[2]) / 2.0;
            if (p[0] > 50 && p[0] > avg * 1.5)
                p[0] = clampb(avg);
        }
    }
}

/* ---------- parallel helper ---------- */

typedef void (*RangeFn)(int start, int end, gpointer data);
typedef struct { RangeFn fn; gpointer data; int s, e; } RangeJob;

static gpointer range_thread(gpointer p)
{
    RangeJob *j = p;
    j->fn(j->s, j->e, j->data);
    return NULL;
}

/* Splits [0, n) into contiguous ranges, one per CPU core. */
static void parallel_for(int n, int min_chunk, RangeFn fn, gpointer data)
{
    int nt = MIN(MIN((int)g_get_num_processors(), 16), n / MAX(1, min_chunk));
    if (nt <= 1) {
        fn(0, n, data);
        return;
    }
    GThread *th[16];
    RangeJob jobs[16];
    for (int i = 0; i < nt; i++) {
        jobs[i] = (RangeJob){fn, data, (int)((gint64)n * i / nt), (int)((gint64)n * (i + 1) / nt)};
        th[i] = g_thread_new("imageop", range_thread, &jobs[i]);
    }
    for (int i = 0; i < nt; i++)
        g_thread_join(th[i]);
}

static inline int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* ---------- gaussian blur on interleaved 8-bit buffers ---------- */

typedef struct {
    guchar *buf, *tmp;
    int w, h, rs, nc;
    int *k, kr;      /* gaussian kernel in 16.16 fixed point and its radius */
    int box[3];      /* widths of the three box passes */
    int pass;
} Blur;

static void hgauss_rows(int y0, int y1, gpointer data)
{
    Blur *b = data;
    int w = b->w, nc = b->nc, r = b->kr;
    guchar *row = g_malloc((gsize)(w + 2 * r) * nc);
    for (int y = y0; y < y1; y++) {
        guchar *p = b->buf + (gsize)y * b->rs;
        for (int i = 0; i < r; i++) {
            memcpy(row + (gsize)i * nc, p, nc);
            memcpy(row + (gsize)(r + w + i) * nc, p + (gsize)(w - 1) * nc, nc);
        }
        memcpy(row + (gsize)r * nc, p, (gsize)w * nc);
        for (int x = 0; x < w; x++)
            for (int c = 0; c < nc; c++) {
                const guchar *q = row + (gsize)x * nc + c;
                int acc = 32768;
                for (int j = 0; j <= 2 * r; j++)
                    acc += b->k[j] * q[j * nc];
                p[x * nc + c] = acc >> 16;
            }
    }
    g_free(row);
}

/* Vertical passes sweep down the rows over a range of byte columns, so memory is
 * read sequentially instead of one column at a time. */
static void vgauss_cols(int j0, int j1, gpointer data)
{
    Blur *b = data;
    int n = j1 - j0, r = b->kr;
    int *acc = g_new(int, n);
    for (int y = 0; y < b->h; y++) {
        for (int i = 0; i < n; i++)
            acc[i] = 32768;
        for (int t = 0; t <= 2 * r; t++) {
            const guchar *s = b->tmp + (gsize)clampi(y + t - r, 0, b->h - 1) * b->rs + j0;
            int kt = b->k[t];
            for (int i = 0; i < n; i++)
                acc[i] += kt * s[i];
        }
        guchar *d = b->buf + (gsize)y * b->rs + j0;
        for (int i = 0; i < n; i++)
            d[i] = acc[i] >> 16;
    }
    g_free(acc);
}

/* Running-sum box filter of one row with clamped edges. */
static void box_line(const guchar *src, guchar *dst, int n, int nc, int r)
{
    int win = 2 * r + 1, inv = (65536 + win / 2) / win;
    for (int c = 0; c < nc; c++) {
        int sum = 0;
        for (int i = -r; i <= r; i++)
            sum += src[clampi(i, 0, n - 1) * nc + c];
        for (int i = 0; i < n; i++) {
            dst[i * nc + c] = (sum * inv + 32768) >> 16;
            sum += src[MIN(i + r + 1, n - 1) * nc + c] - src[MAX(i - r, 0) * nc + c];
        }
    }
}

static void hbox_rows(int y0, int y1, gpointer data)
{
    Blur *b = data;
    gsize len = (gsize)b->w * b->nc;
    guchar *t = g_malloc(len);
    for (int y = y0; y < y1; y++) {
        guchar *p = b->buf + (gsize)y * b->rs;
        for (int k = 0; k < 3; k++) {
            box_line(p, t, b->w, b->nc, (b->box[k] - 1) / 2);
            memcpy(p, t, len);
        }
    }
    g_free(t);
}

static void vbox_cols(int j0, int j1, gpointer data)
{
    Blur *b = data;
    int n = j1 - j0, r = (b->box[b->pass] - 1) / 2, win = 2 * r + 1, inv = (65536 + win / 2) / win;
    int *sum = g_new0(int, n);
    for (int t = -r; t <= r; t++) {
        const guchar *s = b->tmp + (gsize)clampi(t, 0, b->h - 1) * b->rs + j0;
        for (int i = 0; i < n; i++)
            sum[i] += s[i];
    }
    for (int y = 0; y < b->h; y++) {
        guchar *d = b->buf + (gsize)y * b->rs + j0;
        for (int i = 0; i < n; i++)
            d[i] = (sum[i] * inv + 32768) >> 16;
        const guchar *add = b->tmp + (gsize)MIN(y + r + 1, b->h - 1) * b->rs + j0;
        const guchar *rem = b->tmp + (gsize)MAX(y - r, 0) * b->rs + j0;
        for (int i = 0; i < n; i++)
            sum[i] += add[i] - rem[i];
    }
    g_free(sum);
}

/* Gaussian blur of standard deviation sigma, in place. Small sigmas use an exact
 * separable kernel (below 4); larger ones three box passes whose widths are chosen so the
 * variance matches sigma (Kovesi's method), at a cost independent of the radius. */
static void blur_u8(guchar *buf, int w, int h, int rs, int nc, double sigma)
{
    if (sigma < 0.3 || w < 1 || h < 1)
        return;
    Blur b = {.buf = buf, .w = w, .h = h, .rs = rs, .nc = nc};
    gsize len = (gsize)rs * (h - 1) + (gsize)w * nc;
    b.tmp = g_malloc(len);
    if (sigma < 4.0) {
        b.kr = MAX(1, (int)ceil(3 * sigma));
        b.k = g_new(int, 2 * b.kr + 1);
        double *g = g_new(double, 2 * b.kr + 1), sum = 0;
        for (int i = -b.kr; i <= b.kr; i++)
            sum += g[i + b.kr] = exp(-i * i / (2 * sigma * sigma));
        int acc = 0;
        for (int i = 0; i <= 2 * b.kr; i++)
            acc += b.k[i] = (int)round(g[i] / sum * 65536);
        b.k[b.kr] += 65536 - acc;
        g_free(g);
        parallel_for(h, 32, hgauss_rows, &b);
        memcpy(b.tmp, buf, len);
        parallel_for(w * nc, 256, vgauss_cols, &b);
        g_free(b.k);
    } else {
        int wl = (int)floor(sqrt(4 * sigma * sigma + 1));
        if (wl % 2 == 0)
            wl--;
        int m = (int)round((12 * sigma * sigma - 3.0 * wl * wl - 12.0 * wl - 9) / (-4.0 * wl - 4));
        for (int i = 0; i < 3; i++)
            b.box[i] = i < m ? wl : wl + 2;
        parallel_for(h, 32, hbox_rows, &b);
        for (b.pass = 0; b.pass < 3; b.pass++) {
            memcpy(b.tmp, buf, len);
            parallel_for(w * nc, 256, vbox_cols, &b);
        }
    }
    g_free(b.tmp);
}

GdkPixbuf *img_blur(GdkPixbuf *src, double radius)
{
    GdkPixbuf *a = gdk_pixbuf_copy(src);
    blur_u8(gdk_pixbuf_get_pixels(a), gdk_pixbuf_get_width(a), gdk_pixbuf_get_height(a),
            gdk_pixbuf_get_rowstride(a), gdk_pixbuf_get_n_channels(a), radius);
    return a;
}

/* Rec. 709 luminance as one byte per pixel. */
static guchar *luma_plane(GdkPixbuf *pb)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    int rs = gdk_pixbuf_get_rowstride(pb), nc = gdk_pixbuf_get_n_channels(pb);
    const guchar *px = gdk_pixbuf_read_pixels(pb);
    guchar *L = g_malloc((gsize)w * h);
    for (int y = 0; y < h; y++) {
        const guchar *p = px + (gsize)y * rs;
        guchar *l = L + (gsize)y * w;
        for (int x = 0; x < w; x++, p += nc)
            l[x] = (54 * p[0] + 183 * p[1] + 19 * p[2] + 128) >> 8;
    }
    return L;
}

/* Adds the same amount to R, G and B, limited so that no channel clips: clipping one channel
 * while the others still move would wash the color out towards gray or white. */
static inline void add_luma(guchar *p, int delta)
{
    int mx = MAX(p[0], MAX(p[1], p[2])), mn = MIN(p[0], MIN(p[1], p[2]));
    delta = clampi(delta, -mn, 255 - mx);
    p[0] += delta;
    p[1] += delta;
    p[2] += delta;
}

typedef struct { GdkPixbuf *out; const guchar *L, *B; double amount, t2; } Sharp;

static void sharp_rows(int y0, int y1, gpointer data)
{
    Sharp *s = data;
    int w = gdk_pixbuf_get_width(s->out), rs = gdk_pixbuf_get_rowstride(s->out), nc = gdk_pixbuf_get_n_channels(s->out);
    guchar *px = gdk_pixbuf_get_pixels(s->out);
    for (int y = y0; y < y1; y++) {
        guchar *p = px + (gsize)y * rs;
        const guchar *l = s->L + (gsize)y * w, *b = s->B + (gsize)y * w;
        for (int x = 0; x < w; x++, p += nc) {
            double d = l[x] - b[x];
            if (s->t2 > 0)
                d *= d * d / (d * d + s->t2);   /* soft threshold: fades out tiny differences (noise) */
            int delta = (int)lround(s->amount * d);
            if (delta)
                add_luma(p, delta);
        }
    }
}

/* Unsharp mask on luminance only: sharpening each colour channel separately
 * would also amplify colour noise and create colour fringes along edges. */
GdkPixbuf *img_unsharp(GdkPixbuf *src, double amount, double radius, int threshold)
{
    GdkPixbuf *out = gdk_pixbuf_copy(src);
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    guchar *L = luma_plane(src), *B = g_memdup2(L, (gsize)w * h);
    blur_u8(B, w, h, w, 1, radius);
    Sharp s = {out, L, B, amount, (double)threshold * threshold};
    parallel_for(h, 64, sharp_rows, &s);
    g_free(L);
    g_free(B);
    return out;
}

static cairo_surface_t *surface_for(GdkPixbuf *src, int w, int h)
{
    return cairo_image_surface_create(gdk_pixbuf_get_has_alpha(src) ? CAIRO_FORMAT_ARGB32
                                                                    : CAIRO_FORMAT_RGB24, w, h);
}

/* Output size of a rotation by degrees for each ROT_* mode. ROT_CROP is the largest centered
 * rectangle with the original aspect ratio that has no empty corners; ROT_CROP_MAX drops the
 * aspect constraint and maximizes the area. */
void img_rotate_size(int w, int h, double degrees, int mode, double *ow, double *oh)
{
    double a = degrees * G_PI / 180.0, sn = fabs(sin(a)), cs = fabs(cos(a));
    switch (mode) {
    case ROT_CROP: {
        double k = MIN(w / (w * cs + h * sn), h / (w * sn + h * cs));
        *ow = w * k, *oh = h * k;
        break;
    }
    case ROT_CROP_MAX: {
        gboolean wide = w >= h;
        double lng = wide ? w : h, sht = wide ? h : w;
        if (sht <= 2 * sn * cs * lng || fabs(sn - cs) < 1e-10) {
            double x = 0.5 * sht;   /* half-constrained: two corners touch the long sides */
            *ow = wide ? x / sn : x / cs, *oh = wide ? x / cs : x / sn;
        } else {
            double c2 = cs * cs - sn * sn;
            *ow = (w * cs - h * sn) / c2, *oh = (h * cs - w * sn) / c2;
        }
        break;
    }
    case ROT_EXPAND:
        *ow = w * cs + h * sn, *oh = w * sn + h * cs;
        break;
    default:
        *ow = w, *oh = h;
        break;
    }
}

/* Rotates clockwise around the center; mode picks the output size (see img_rotate_size),
 * empty areas get bg. */
GdkPixbuf *img_rotate_any(GdkPixbuf *src, double degrees, int mode, const GdkRGBA *bg)
{
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    double fw, fh;
    img_rotate_size(w, h, degrees, mode, &fw, &fh);
    gboolean crop = mode == ROT_CROP || mode == ROT_CROP_MAX;
    /* cropped sizes round down so no partly empty edge pixel survives */
    int ow = MAX(1, crop ? (int)floor(fw - 1e-6) : (int)ceil(fw - 1e-6));
    int oh = MAX(1, crop ? (int)floor(fh - 1e-6) : (int)ceil(fh - 1e-6));
    cairo_surface_t *s = surface_for(src, ow, oh);
    cairo_t *cr = cairo_create(s);
    gdk_cairo_set_source_rgba(cr, bg);
    cairo_paint(cr);
    cairo_translate(cr, ow / 2.0, oh / 2.0);
    cairo_rotate(cr, degrees * G_PI / 180.0);
    cairo_translate(cr, -w / 2.0, -h / 2.0);
    gdk_cairo_set_source_pixbuf(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    if (crop)   /* avoid a dark fringe from blending the edge with transparency */
        cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_paint(cr);
    cairo_destroy(cr);
    GdkPixbuf *out = gdk_pixbuf_get_from_surface(s, 0, 0, ow, oh);
    cairo_surface_destroy(s);
    return out;
}

GdkPixbuf *img_border(GdkPixbuf *src, int bw, const GdkRGBA *c)
{
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    GdkPixbuf *out = gdk_pixbuf_new(GDK_COLORSPACE_RGB, gdk_pixbuf_get_has_alpha(src), 8,
                                    w + 2 * bw, h + 2 * bw);
    guint32 px = ((guint32)clampb(c->red * 255) << 24) | ((guint32)clampb(c->green * 255) << 16) |
                 ((guint32)clampb(c->blue * 255) << 8) | 0xff;
    gdk_pixbuf_fill(out, px);
    gdk_pixbuf_copy_area(src, 0, 0, w, h, out, bw, bw);
    return out;
}

/* position: 0 TL, 1 TR, 2 BL, 3 BR, 4 center, 5 at rect (x, y, w, h). The font size
 * is interpreted in image pixels so text looks the same at any resolution. */
GdkPixbuf *img_text(GdkPixbuf *src, const char *text, const char *font, const GdkRGBA *color,
                    int position, const int *rect, gboolean shadow)
{
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    cairo_surface_t *s = surface_for(src, w, h);
    cairo_t *cr = cairo_create(s);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    gdk_cairo_set_source_pixbuf(cr, src, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string(font);
    int size = pango_font_description_get_size(fd);
    if (size <= 0)
        size = 48 * PANGO_SCALE;
    pango_font_description_set_absolute_size(fd, size);
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, text, -1);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);

    int m = MAX(10, h / 50);
    double x, y;
    switch (position) {
    case 0: x = m; y = m; break;
    case 1: x = w - tw - m; y = m; break;
    case 2: x = m; y = h - th - m; break;
    case 4: x = (w - tw) / 2.0; y = (h - th) / 2.0; break;
    case 5:
        if (rect) {
            x = rect[0];
            y = rect[1];
            break;
        }
        /* fall through */
    default: x = w - tw - m; y = h - th - m; break;
    }
    if (shadow) {
        double off = MAX(1.0, size / PANGO_SCALE / 20.0);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
        cairo_move_to(cr, x + off, y + off);
        pango_cairo_show_layout(cr, l);
    }
    gdk_cairo_set_source_rgba(cr, color);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);

    pango_font_description_free(fd);
    g_object_unref(l);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    GdkPixbuf *out = gdk_pixbuf_get_from_surface(s, 0, 0, w, h);
    cairo_surface_destroy(s);
    return out;
}

/* Samples at most ~250k pixels, enough for a display histogram. */
void img_histogram(GdkPixbuf *pb, guint hist[3][256])
{
    memset(hist, 0, sizeof(guint) * 3 * 256);
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    int rs = gdk_pixbuf_get_rowstride(pb), nc = gdk_pixbuf_get_n_channels(pb);
    const guchar *px = gdk_pixbuf_get_pixels(pb);
    int step = MAX(1, (int)sqrt((double)w * h / 250000.0));
    for (int y = 0; y < h; y += step)
        for (int x = 0; x < w; x += step) {
            const guchar *p = px + (gsize)y * rs + (gsize)x * nc;
            hist[0][p[0]]++;
            hist[1][p[1]]++;
            hist[2][p[2]]++;
        }
}

/* ---------- guided filter (He, Sun, Tang) ----------
 * An edge-aware smoother: where the local variance is below eps it averages, where
 * it is above (an edge) it keeps the pixel, so no halos form along strong edges. */

/* Box mean of radius r with clamped edges; src and dst may be the same array. */
static void box_mean_f(const float *src, float *dst, float *tmp, int w, int h, int r)
{
    double inv = 1.0 / (2 * r + 1);
    for (int y = 0; y < h; y++) {
        const float *s = src + (gsize)y * w;
        float *t = tmp + (gsize)y * w;
        double sum = 0;
        for (int i = -r; i <= r; i++)
            sum += s[clampi(i, 0, w - 1)];
        for (int x = 0; x < w; x++) {
            t[x] = sum * inv;
            sum += s[MIN(x + r + 1, w - 1)] - s[MAX(x - r, 0)];
        }
    }
    double *acc = g_new0(double, w);
    for (int i = -r; i <= r; i++) {
        const float *t = tmp + (gsize)clampi(i, 0, h - 1) * w;
        for (int x = 0; x < w; x++)
            acc[x] += t[x];
    }
    for (int y = 0; y < h; y++) {
        float *d = dst + (gsize)y * w;
        for (int x = 0; x < w; x++)
            d[x] = acc[x] * inv;
        const float *add = tmp + (gsize)MIN(y + r + 1, h - 1) * w, *rem = tmp + (gsize)MAX(y - r, 0) * w;
        for (int x = 0; x < w; x++)
            acc[x] += add[x] - rem[x];
    }
    g_free(acc);
}

/* Self-guided filter coefficients: the result is A*I + B (I itself is not touched). */
static void guided_coeffs(const float *I, float *A, float *B, float *tmp, int w, int h, int r, double eps)
{
    gsize n = (gsize)w * h;
    box_mean_f(I, B, tmp, w, h, r);
    for (gsize i = 0; i < n; i++)
        A[i] = I[i] * I[i];
    box_mean_f(A, A, tmp, w, h, r);
    for (gsize i = 0; i < n; i++) {
        float var = MAX(0.f, A[i] - B[i] * B[i]);
        float a = var / (var + (float)eps);
        A[i] = a;
        B[i] -= a * B[i];
    }
    box_mean_f(A, A, tmp, w, h, r);
    box_mean_f(B, B, tmp, w, h, r);
}

/* ---------- noise reduction ---------- */

typedef struct { GdkPixbuf *src, *dst; int r, rc, band; double epsy, epsc; } Denoise;

/* Each worker handles bands of rows (plus a margin), so memory stays small even on large photos. */
static void denoise_bands(int b0, int b1, gpointer data)
{
    Denoise *d = data;
    int w = gdk_pixbuf_get_width(d->src), h = gdk_pixbuf_get_height(d->src);
    int rs = gdk_pixbuf_get_rowstride(d->src), nc = gdk_pixbuf_get_n_channels(d->src);
    const guchar *sp = gdk_pixbuf_read_pixels(d->src);
    guchar *dp = gdk_pixbuf_get_pixels(d->dst);
    int m = 2 * MAX(d->r, d->rc) + 1;
    gsize cap = (gsize)w * (d->band + 2 * m);
    float *P[3] = {g_new(float, cap), g_new(float, cap), g_new(float, cap)};
    float *A = g_new(float, cap), *B = g_new(float, cap), *T = g_new(float, cap);
    for (int bi = b0; bi < b1; bi++) {
        int y0 = bi * d->band, y1 = MIN(h, y0 + d->band);
        int ly0 = MAX(0, y0 - m), ly1 = MIN(h, y1 + m), hl = ly1 - ly0;
        for (int y = ly0; y < ly1; y++) {
            const guchar *p = sp + (gsize)y * rs;
            gsize o = (gsize)(y - ly0) * w;
            for (int x = 0; x < w; x++, p += nc) {
                P[0][o + x] = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
                P[1][o + x] = -0.168736f * p[0] - 0.331264f * p[1] + 0.5f * p[2];
                P[2][o + x] = 0.5f * p[0] - 0.418688f * p[1] - 0.081312f * p[2];
            }
        }
        /* luminance keeps detail; colour noise is smoothed over a wider area */
        for (int c = 0; c < 3; c++) {
            guided_coeffs(P[c], A, B, T, w, hl, c ? d->rc : d->r, c ? d->epsc : d->epsy);
            for (gsize i = (gsize)(y0 - ly0) * w; i < (gsize)(y1 - ly0) * w; i++)
                P[c][i] = A[i] * P[c][i] + B[i];
        }
        for (int y = y0; y < y1; y++) {
            guchar *p = dp + (gsize)y * rs;
            gsize o = (gsize)(y - ly0) * w;
            for (int x = 0; x < w; x++, p += nc) {
                float Y = P[0][o + x], cb = P[1][o + x], cr = P[2][o + x];
                p[0] = clampb(Y + 1.402f * cr);
                p[1] = clampb(Y - 0.344136f * cb - 0.714136f * cr);
                p[2] = clampb(Y + 1.772f * cb);
            }
        }
    }
    for (int c = 0; c < 3; c++)
        g_free(P[c]);
    g_free(A);
    g_free(B);
    g_free(T);
}

/* radius: smoothing radius in px; threshold: noise level (in 0..255 units) to remove.
 * Variations well above the threshold (edges, real detail) are kept. */
GdkPixbuf *img_denoise(GdkPixbuf *src, double radius, double threshold)
{
    GdkPixbuf *dst = gdk_pixbuf_copy(src);
    int h = gdk_pixbuf_get_height(src);
    Denoise d = {src, dst, MAX(1, (int)round(radius)), 0, 64, 0, 0};
    d.rc = 2 * d.r;
    d.epsy = pow(1.6 * threshold, 2);
    d.epsc = pow(2.0 * threshold, 2);
    parallel_for((h + d.band - 1) / d.band, 1, denoise_bands, &d);
    return dst;
}

/* ---------- edge-aware luminance base (fast guided filter) ----------
 * Coefficients are computed on an s-times smaller copy and upsampled, then applied to
 * the full-resolution luminance: large radii stay cheap and edges stay sharp. */

typedef struct { float *A, *B; int ws, hs, s; } Guide;

static void guide_build(const guchar *L, int w, int h, double radius, double eps, Guide *g)
{
    int s = MAX(1, (int)(radius / 4));
    int ws = (w + s - 1) / s, hs = (h + s - 1) / s;
    gsize n = (gsize)ws * hs;
    float *I = g_new(float, n), *T = g_new(float, n);
    for (int Y = 0; Y < hs; Y++)
        for (int X = 0; X < ws; X++) {
            int x1 = MIN(w, (X + 1) * s), y1 = MIN(h, (Y + 1) * s), cnt = 0, sum = 0;
            for (int y = Y * s; y < y1; y++)
                for (int x = X * s; x < x1; x++, cnt++)
                    sum += L[(gsize)y * w + x];
            I[(gsize)Y * ws + X] = (float)sum / cnt;
        }
    g->A = g_new(float, n);
    g->B = g_new(float, n);
    guided_coeffs(I, g->A, g->B, T, ws, hs, MAX(1, (int)round(radius / s)), eps);
    g_free(I);
    g_free(T);
    g->ws = ws, g->hs = hs, g->s = s;
}

static inline float guide_at(const Guide *g, int x, int y, float l)
{
    float fx = CLAMP((x + 0.5f) / g->s - 0.5f, 0, g->ws - 1), fy = CLAMP((y + 0.5f) / g->s - 0.5f, 0, g->hs - 1);
    int x0 = (int)fx, y0 = (int)fy, x1 = MIN(x0 + 1, g->ws - 1), y1 = MIN(y0 + 1, g->hs - 1);
    float tx = fx - x0, ty = fy - y0;
    gsize r0 = (gsize)y0 * g->ws, r1 = (gsize)y1 * g->ws;
    float a = (g->A[r0 + x0] * (1 - tx) + g->A[r0 + x1] * tx) * (1 - ty) + (g->A[r1 + x0] * (1 - tx) + g->A[r1 + x1] * tx) * ty;
    float b = (g->B[r0 + x0] * (1 - tx) + g->B[r0 + x1] * tx) * (1 - ty) + (g->B[r1 + x0] * (1 - tx) + g->B[r1 + x1] * tx) * ty;
    return a * l + b;
}

static void guide_free(Guide *g)
{
    g_free(g->A);
    g_free(g->B);
}

typedef struct { GdkPixbuf *out; const guchar *L; Guide g; double p1, p2; const ShadowsHL *sh; gboolean mask; } Local;

/* Weight of the shadows (dark = TRUE) or highlights correction for a pixel whose
 * surroundings have luminance m (0..1): full at the end of the tonal scale, fading
 * smoothly to nothing at the range level. */
double sh_weight(const ShadowsHL *p, double m, gboolean dark)
{
    double t = dark ? 1.0 - m / MAX(p->shadow_range / 255.0, 0.01)
                    : (m - p->highlight_range / 255.0) / MAX(1.0 - p->highlight_range / 255.0, 0.01);
    t = CLAMP(t, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

static void sh_rows(int y0, int y1, gpointer data)
{
    Local *c = data;
    const ShadowsHL *p = c->sh;
    int w = gdk_pixbuf_get_width(c->out), rs = gdk_pixbuf_get_rowstride(c->out), nc = gdk_pixbuf_get_n_channels(c->out);
    guchar *px = gdk_pixbuf_get_pixels(c->out);
    double ks = p->shadows / 100.0, kh = p->highlights / 100.0, kc = p->contrast / 100.0, sat = 1.0 + p->saturation / 100.0;
    for (int y = y0; y < y1; y++) {
        guchar *o = px + (gsize)y * rs;
        for (int x = 0; x < w; x++, o += nc) {
            double l = c->L[(gsize)y * w + x];
            double m = CLAMP(guide_at(&c->g, x, y, l) / 255.0, 0, 1);
            double ws = sh_weight(p, m, TRUE), wh = sh_weight(p, m, FALSE), t = l / 255.0;
            if (c->mask) {   /* affected areas: shadows in blue, highlights in orange, over gray */
                double g = 0.35 * l;
                o[0] = clampb(g + 255 * wh);
                o[1] = clampb(g + 110 * ws + 140 * wh);
                o[2] = clampb(g + 255 * ws);
                continue;
            }
            double nl = CLAMP(l + 255.0 * 0.7 * (ks * ws * (1 - t) - kh * wh * t), 0, 255) / 255.0;
            if (kc)   /* midtone contrast: an S curve that keeps black and white in place */
                nl += kc * (nl * nl * (3 - 2 * nl) - nl);
            /* scaling keeps the hue; what a capped scale cannot reach (near-black pixels)
             * is added as a neutral lift */
            double k = CLAMP((nl * 255.0 + 1) / (l + 1), 0.0, 4.0), add = MAX(0.0, nl * 255.0 - l * k);
            double r = o[0] * k + add, g = o[1] * k + add, b = o[2] * k + add;
            if (sat != 1.0) {
                double y2 = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                r = y2 + (r - y2) * sat, g = y2 + (g - y2) * sat, b = y2 + (b - y2) * sat;
            }
            o[0] = clampb(r), o[1] = clampb(g), o[2] = clampb(b);
        }
    }
}

/* Shadows/highlights: an edge-aware luminance map tells each pixel whether it lies in a
 * dark or bright region, so whole regions are lifted or recovered without halos along
 * their borders. Each correction reaches only up to (or down to) its range level; midtone
 * contrast and saturation are applied on top. With mask set, the affected areas are
 * painted instead of corrected. */
GdkPixbuf *img_shadows_highlights(GdkPixbuf *src, const ShadowsHL *p, gboolean mask)
{
    if (!mask && p->shadows == 0 && p->highlights == 0 && p->contrast == 0 && p->saturation == 0)
        return gdk_pixbuf_copy(src);   /* neutral: the dialog opens without changing the image */
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    Local c = {gdk_pixbuf_copy(src), luma_plane(src), {0}, 0, 0, p, mask};
    guide_build(c.L, w, h, MAX(1.0, p->radius), pow(0.12 * 255, 2), &c.g);
    parallel_for(h, 64, sh_rows, &c);
    guide_free(&c.g);
    g_free((guchar *)c.L);
    return c.out;
}

static void clarity_rows(int y0, int y1, gpointer data)
{
    Local *c = data;
    int w = gdk_pixbuf_get_width(c->out), rs = gdk_pixbuf_get_rowstride(c->out), nc = gdk_pixbuf_get_n_channels(c->out);
    guchar *px = gdk_pixbuf_get_pixels(c->out);
    for (int y = y0; y < y1; y++) {
        guchar *o = px + (gsize)y * rs;
        for (int x = 0; x < w; x++, o += nc) {
            float l = c->L[(gsize)y * w + x];
            int delta = (int)lround(c->p1 * (l - guide_at(&c->g, x, y, l)));
            if (delta)
                add_luma(o, delta);
        }
    }
}

/* Clarity: boosts mid-size detail (luminance minus an edge-aware base), so textures gain
 * punch while strong edges, which the base keeps, do not get halos. */
GdkPixbuf *img_clarity(GdkPixbuf *src, double amount, double radius)
{
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    Local c = {gdk_pixbuf_copy(src), luma_plane(src), {0}, amount, 0, NULL, FALSE};
    guide_build(c.L, w, h, radius, pow(0.1 * 255, 2), &c.g);
    parallel_for(h, 64, clarity_rows, &c);
    guide_free(&c.g);
    g_free((guchar *)c.L);
    return c.out;
}

/* ---------- resampling ---------- */

/* gdk-pixbuf's HYPER filter integrates over the source area: alias-free reductions
 * (a 1-px checkerboard comes out flat gray) and still ~0.1 s for 24 MP -> 2 MP. */
GdkPixbuf *img_resize(GdkPixbuf *src, int w, int h)
{
    return gdk_pixbuf_scale_simple(src, w, h, GDK_INTERP_HYPER);
}

/* ---------- channels and edge detection (Edit Lab) ---------- */

/* Keeps one channel (1 = R, 2 = G, 3 = B): the others go to zero, or with gray set the
 * channel is shown as a gray image. 0 leaves the image as it is. */
void img_channel(GdkPixbuf *pb, int channel, gboolean gray)
{
    if (channel < 1 || channel > 3)
        return;
    int c = channel - 1;
    PIX_LOOP(pb) {
        guchar v = p[c];
        if (gray)
            p[0] = p[1] = p[2] = v;
        else
            for (int i = 0; i < 3; i++)
                if (i != c)
                    p[i] = 0;
    }
}

typedef struct { const float *in; float *out; int w, h, r; const float *k; } FGauss;

static void fg_rows(int y0, int y1, gpointer data)
{
    FGauss *g = data;
    for (int y = y0; y < y1; y++) {
        const float *row = g->in + (gsize)y * g->w;
        float *o = g->out + (gsize)y * g->w;
        for (int x = 0; x < g->w; x++) {
            float s = 0;
            for (int i = -g->r; i <= g->r; i++)
                s += g->k[i + g->r] * row[CLAMP(x + i, 0, g->w - 1)];
            o[x] = s;
        }
    }
}

static void fg_cols(int y0, int y1, gpointer data)
{
    FGauss *g = data;
    for (int y = y0; y < y1; y++) {
        float *o = g->out + (gsize)y * g->w;
        memset(o, 0, sizeof(float) * g->w);
        for (int i = -g->r; i <= g->r; i++) {
            const float *row = g->in + (gsize)CLAMP(y + i, 0, g->h - 1) * g->w;
            float wk = g->k[i + g->r];
            for (int x = 0; x < g->w; x++)
                o[x] += wk * row[x];
        }
    }
}

/* Gaussian blur of a float plane; a new plane (a copy when sigma is negligible). */
static float *gauss_plane(const float *in, int w, int h, double sigma)
{
    gsize n = (gsize)w * h;
    float *out = g_new(float, n);
    if (sigma < 0.3) {
        memcpy(out, in, n * sizeof(float));
        return out;
    }
    int r = (int)ceil(3 * sigma);
    float *k = g_new(float, 2 * r + 1), *tmp = g_new(float, n), sum = 0;
    for (int i = -r; i <= r; i++)
        sum += k[i + r] = (float)exp(-i * i / (2 * sigma * sigma));
    for (int i = 0; i <= 2 * r; i++)
        k[i] /= sum;
    FGauss g = {in, tmp, w, h, r, k};
    parallel_for(h, 32, fg_rows, &g);
    g = (FGauss){tmp, out, w, h, r, k};
    parallel_for(h, 32, fg_cols, &g);
    g_free(tmp);
    g_free(k);
    return out;
}

typedef struct { const float *L; float *mag, *gx, *gy; int w, h, method; } Grad;

static void grad_rows(int y0, int y1, gpointer data)
{
    Grad *g = data;
    int w = g->w, h = g->h;
    /* side and center weights of the 3x3 derivative kernels, and their normalization, so a
     * full black-to-white step reads about 255 with every operator */
    float a = 1, b = 2, nrm = 4;
    if (g->method == EDGE_PREWITT)
        b = 1, nrm = 3;
    else if (g->method == EDGE_SCHARR)
        a = 3, b = 10, nrm = 16;
    for (int y = y0; y < y1; y++) {
        int ym = MAX(y - 1, 0), yp = MIN(y + 1, h - 1);
        const float *r0 = g->L + (gsize)ym * w, *r1 = g->L + (gsize)y * w, *r2 = g->L + (gsize)yp * w;
        for (int x = 0; x < w; x++) {
            int xm = MAX(x - 1, 0), xp = MIN(x + 1, w - 1);
            gsize i = (gsize)y * w + x;
            float dx, dy;
            if (g->method == EDGE_ROBERTS) {
                dx = r1[x] - r2[xp];
                dy = r1[xp] - r2[x];
                g->mag[i] = hypotf(dx, dy);
                continue;
            }
            if (g->method == EDGE_LAPLACIAN) {
                float s = r0[xm] + r0[x] + r0[xp] + r1[xm] + r1[xp] + r2[xm] + r2[x] + r2[xp];
                g->mag[i] = fabsf(8 * r1[x] - s);   /* weak after smoothing: kept at full scale */
                continue;
            }
            dx = (a * (r0[xp] - r0[xm]) + b * (r1[xp] - r1[xm]) + a * (r2[xp] - r2[xm])) / nrm;
            dy = (a * (r2[xm] - r0[xm]) + b * (r2[x] - r0[x]) + a * (r2[xp] - r0[xp])) / nrm;
            g->mag[i] = hypotf(dx, dy);
            if (g->gx)
                g->gx[i] = dx, g->gy[i] = dy;
        }
    }
}

/* Canny: non-maximum suppression along the gradient, then hysteresis from strong edges
 * (above high) through weak ones (above 0.4 high). Writes 0 or 255 into out. */
static void canny(const float *mag, const float *gx, const float *gy, int w, int h, double high, guchar *out)
{
    gsize n = (gsize)w * h;
    double low = 0.4 * high;
    guchar *st = g_malloc0(n);   /* 0 none, 1 weak, 2 strong */
    for (int y = 1; y < h - 1; y++)
        for (int x = 1; x < w - 1; x++) {
            gsize i = (gsize)y * w + x;
            float m = mag[i];
            if (m < low)
                continue;
            double ang = atan2(gy[i], gx[i]) * 180 / G_PI;
            if (ang < 0)
                ang += 180;
            int dx, dy;
            if (ang < 22.5 || ang >= 157.5) dx = 1, dy = 0;
            else if (ang < 67.5) dx = 1, dy = 1;
            else if (ang < 112.5) dx = 0, dy = 1;
            else dx = -1, dy = 1;
            if (m < mag[i + dy * w + dx] || m < mag[i - dy * w - dx])
                continue;
            st[i] = m >= high ? 2 : 1;
        }
    memset(out, 0, n);
    gsize *stack = g_new(gsize, n), sp = 0;
    for (gsize i = 0; i < n; i++)
        if (st[i] == 2) {
            out[i] = 255;
            stack[sp++] = i;
        }
    while (sp) {
        gsize i = stack[--sp];
        int x = i % w, y = i / w;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int xx = x + dx, yy = y + dy;
                if (xx < 0 || yy < 0 || xx >= w || yy >= h)
                    continue;
                gsize j = (gsize)yy * w + xx;
                if (st[j] == 1 && !out[j]) {
                    out[j] = 255;
                    stack[sp++] = j;
                }
            }
    }
    g_free(stack);
    g_free(st);
}

const char *edge_names[EDGE_COUNT] = {"None", "Sobel", "Prewitt", "Scharr", "Roberts", "Laplacian", "Canny", "DoG"};

/* Edge map of the luminance, white edges on black. sigma smooths the image first (DoG: the
 * smaller of its two gaussians), gain scales the edge strength, and edges weaker than
 * threshold (0..255) are dropped; for Canny, threshold is the strong-edge level. */
GdkPixbuf *img_edges(GdkPixbuf *src, int method, double sigma, double gain, double threshold)
{
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    gsize n = (gsize)w * h;
    GdkPixbuf *dst = gdk_pixbuf_copy(src);
    if (method <= EDGE_NONE || method >= EDGE_COUNT)
        return dst;
    guchar *L8 = luma_plane(src);
    float *L = g_new(float, n);
    for (gsize i = 0; i < n; i++)
        L[i] = L8[i];
    g_free(L8);
    float *mag = g_new(float, n);
    guchar *bin = NULL;
    if (method == EDGE_DOG) {
        double s1 = MAX(sigma, 0.5);
        float *g1 = gauss_plane(L, w, h, s1), *g2 = gauss_plane(L, w, h, 1.6 * s1);
        for (gsize i = 0; i < n; i++)
            mag[i] = 8 * fabsf(g1[i] - g2[i]);
        g_free(g1);
        g_free(g2);
    } else {
        float *S = gauss_plane(L, w, h, method == EDGE_CANNY ? MAX(sigma, 0.8) : sigma);
        Grad g = {S, mag, NULL, NULL, w, h, method == EDGE_CANNY ? EDGE_SOBEL : method};
        if (method == EDGE_CANNY)
            g.gx = g_new(float, n), g.gy = g_new(float, n);
        parallel_for(h, 32, grad_rows, &g);
        if (method == EDGE_CANNY) {
            bin = g_malloc(n);
            canny(mag, g.gx, g.gy, w, h, MAX(threshold, 1.0), bin);
            g_free(g.gx);
            g_free(g.gy);
        }
        g_free(S);
    }
    g_free(L);
    int rs = gdk_pixbuf_get_rowstride(dst), nc = gdk_pixbuf_get_n_channels(dst);
    guchar *px = gdk_pixbuf_get_pixels(dst);
    for (int y = 0; y < h; y++) {
        guchar *p = px + (gsize)y * rs;
        for (int x = 0; x < w; x++, p += nc) {
            gsize i = (gsize)y * w + x;
            guchar v = bin ? bin[i] : mag[i] < threshold ? 0 : clampb(mag[i] * gain);
            p[0] = p[1] = p[2] = v;
        }
    }
    g_free(bin);
    g_free(mag);
    return dst;
}

/* ---------- film grain ---------- */

/* Gaussian-like value (mean 0, std ~1) for a lattice point, the same every time. */
static inline float lattice(int x, int y, guint32 seed)
{
    guint32 h = (guint32)x * 0x8da6b343u ^ (guint32)y * 0xd8163841u ^ seed * 0xcb1ab31fu;
    float s = 0;
    for (int i = 0; i < 3; i++) {
        h ^= h >> 15;
        h *= 0x2c1b3c6du;
        h ^= h >> 12;
        h *= 0x297a2d39u;
        h ^= h >> 15;
        s += (h & 0xffffff) / 16777216.0f;
    }
    return (s - 1.5f) * 2.0f;   /* sum of three uniforms: variance 1/4 -> scaled to 1 */
}

/* Smoothly interpolated lattice noise with points every 'cell' pixels. */
static float value_noise(double x, double y, double cell, guint32 seed)
{
    double gx = x / cell, gy = y / cell;
    int ix = (int)floor(gx), iy = (int)floor(gy);
    float fx = (float)(gx - ix), fy = (float)(gy - iy);
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    float a = lattice(ix, iy, seed), b = lattice(ix + 1, iy, seed);
    float c = lattice(ix, iy + 1, seed), d = lattice(ix + 1, iy + 1, seed);
    /* interpolation lowers the spread; 1.6 brings it back to about 1 */
    return 1.6f * ((a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy);
}

typedef struct { GdkPixbuf *pb; int ox, oy; double size, amount, rough; gboolean mono; } Grain;

/* Two lattices turned 37 degrees from each other: a single lattice shows its square grid when
 * the grain is large. */
static float grain_layer(double x, double y, double cell, guint32 seed)
{
    const double c = 0.7986, s = 0.6018;
    return 0.7071f * (value_noise(x, y, cell, seed) + value_noise(c * x - s * y + 17.3, s * x + c * y - 41.9, cell, seed + 53));
}

static float grain_at(const Grain *g, double x, double y, guint32 seed)
{
    float n = grain_layer(x, y, g->size, seed);
    if (g->rough > 0)
        n = (n + g->rough * grain_layer(x, y, MAX(0.5, g->size / 2.5), seed + 101)) / sqrtf(1 + g->rough * g->rough);
    return n;
}

static void grain_rows(int y0, int y1, gpointer data)
{
    Grain *g = data;
    int w = gdk_pixbuf_get_width(g->pb), rs = gdk_pixbuf_get_rowstride(g->pb), nc = gdk_pixbuf_get_n_channels(g->pb);
    guchar *px = gdk_pixbuf_get_pixels(g->pb);
    for (int y = y0; y < y1; y++) {
        guchar *p = px + (gsize)y * rs;
        for (int x = 0; x < w; x++, p += nc) {
            double ax = x + g->ox + 0.5, ay = y + g->oy + 0.5;
            double l = (0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) / 255.0;
            double k = g->amount * (0.3 + 2.8 * l * (1 - l));   /* like film: strongest in the midtones */
            float n = grain_at(g, ax, ay, 1);
            if (g->mono) {
                for (int c = 0; c < 3; c++)
                    p[c] = clampb(p[c] + k * n);
            } else {
                for (int c = 0; c < 3; c++)
                    p[c] = clampb(p[c] + k * (0.55f * n + 0.45f * grain_at(g, ax, ay, 7 + c)));
            }
        }
    }
}

/* Film grain in place. (ox, oy) is where pb sits in the whole image, so a piece of the image
 * gets the same grain as the whole would. size: grain size in px; amount: strength in levels;
 * rough: 0..1, a finer second layer; mono: the same grain in every channel. */
void img_grain(GdkPixbuf *pb, int ox, int oy, double size, double amount, double rough, gboolean mono)
{
    Grain g = {pb, ox, oy, MAX(0.5, size), amount, CLAMP(rough, 0, 1), mono};
    parallel_for(gdk_pixbuf_get_height(pb), 32, grain_rows, &g);
}

/* ---------- local sharpening (retouch brush) ---------- */

typedef struct { GdkPixbuf *out; const float *L, *B; int w, h; double amount; } LocalSharp;

static void local_sharp_rows(int y0, int y1, gpointer data)
{
    LocalSharp *c = data;
    int rs = gdk_pixbuf_get_rowstride(c->out), nc = gdk_pixbuf_get_n_channels(c->out);
    guchar *px = gdk_pixbuf_get_pixels(c->out);
    for (int y = y0; y < y1; y++) {
        guchar *p = px + (gsize)y * rs;
        for (int x = 0; x < c->w; x++, p += nc) {
            gsize i = (gsize)y * c->w + x;
            float l = c->L[i], lo = l, hi = l;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    float v = c->L[(gsize)CLAMP(y + dy, 0, c->h - 1) * c->w + CLAMP(x + dx, 0, c->w - 1)];
                    lo = MIN(lo, v), hi = MAX(hi, v);
                }
            float m = 0.2f * (hi - lo);   /* a little overshoot keeps edges crisp */
            float nl = CLAMP(l + c->amount * (l - c->B[i]), lo - m, hi + m);
            int delta = (int)lroundf(nl - l);
            if (delta)
                add_luma(p, delta);
        }
    }
}

/* Unsharp mask on luminance whose result stays within the darkest and brightest of the 3x3
 * neighbours (plus 20% of their spread): no halos, and going over the same area again stays
 * under control instead of turning edges into noise. Colors never clip (see add_luma).
 * amount 1 = 100%, radius = gaussian sigma in px. */
GdkPixbuf *img_sharpen_local(GdkPixbuf *src, double amount, double radius)
{
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    gsize n = (gsize)w * h;
    guchar *L8 = luma_plane(src);
    float *L = g_new(float, n);
    for (gsize i = 0; i < n; i++)
        L[i] = L8[i];
    g_free(L8);
    float *B = gauss_plane(L, w, h, MAX(0.3, radius));
    LocalSharp c = {gdk_pixbuf_copy(src), L, B, w, h, amount};
    parallel_for(h, 32, local_sharp_rows, &c);
    g_free(L);
    g_free(B);
    return c.out;
}

/* ---------- noise reduction: non-local means ---------- */

typedef struct { const float *L; const guchar *src; guchar *dst; int w, h, rs, nc, R; float inv_h2, sub; } NLMeans;

static void nlm_rows(int y0, int y1, gpointer data)
{
    NLMeans *j = data;
    int w = j->w, h = j->h;
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < w; x++) {
            float sw = 0, acc[3] = {0, 0, 0};
            for (int dy = -j->R; dy <= j->R; dy++)
                for (int dx = -j->R; dx <= j->R; dx++) {
                    int qx = CLAMP(x + dx, 0, w - 1), qy = CLAMP(y + dy, 0, h - 1);
                    float d2 = 0;   /* 3x3 luminance patches around the two pixels */
                    for (int py = -1; py <= 1; py++) {
                        const float *ra = j->L + (gsize)CLAMP(y + py, 0, h - 1) * w, *rb = j->L + (gsize)CLAMP(qy + py, 0, h - 1) * w;
                        for (int px = -1; px <= 1; px++) {
                            float t = ra[CLAMP(x + px, 0, w - 1)] - rb[CLAMP(qx + px, 0, w - 1)];
                            d2 += t * t;
                        }
                    }
                    float wt = expf(-MAX(d2 / 9 - j->sub, 0) * j->inv_h2);
                    const guchar *q = j->src + (gsize)qy * j->rs + (gsize)qx * j->nc;
                    sw += wt;
                    acc[0] += wt * q[0], acc[1] += wt * q[1], acc[2] += wt * q[2];
                }
            guchar *o = j->dst + (gsize)y * j->rs + (gsize)x * j->nc;
            for (int c = 0; c < 3; c++)
                o[c] = clampb(acc[c] / sw);
        }
}

/* Non-local means: each pixel becomes the average of the pixels within radius whose 3x3
 * neighbourhood looks like its own, so noise goes while edges and textures, which only match
 * themselves, stay. sigma: the noise level in levels (0 = nothing); detail 0..1: how strict
 * the likeness must be (1 keeps the most texture). Colour noise goes too: all three channels
 * are averaged with the weights found on luminance. */
GdkPixbuf *img_nlmeans(GdkPixbuf *src, double sigma, int radius, double detail)
{
    GdkPixbuf *dst = gdk_pixbuf_copy(src);
    if (sigma <= 0.05)
        return dst;
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    int rs = gdk_pixbuf_get_rowstride(src), nc = gdk_pixbuf_get_n_channels(src);
    const guchar *px = gdk_pixbuf_read_pixels(src);
    float *L = g_new(float, (gsize)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const guchar *p = px + (gsize)y * rs + (gsize)x * nc;
            L[(gsize)y * w + x] = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
        }
    double hk = 0.9 - 0.55 * CLAMP(detail, 0, 1);   /* filter width relative to the noise */
    NLMeans j = {L, px, gdk_pixbuf_get_pixels(dst), w, h, rs, nc, CLAMP(radius, 1, 12),
                 (float)(1.0 / (hk * hk * sigma * sigma)), (float)(2 * sigma * sigma)};
    parallel_for(h, 16, nlm_rows, &j);
    g_free(L);
    return dst;
}
