/* colorboard.c - Color Analysis board, the C port of Color Inspector AA (ColorAnalysis.py,
 * Ing. Andrea Ancillao). Hovering shows the color under a circular sampling area as RGB,
 * RGB 0-1, hex, HSV, CIELAB, CIELCH and XYZ (D65), with the CIE 1931 xy diagram and an L*
 * bar; clicks record numbered measurements that can be exported to a text report.
 * Values come from the file's native data (16 bit for 16-bit TIFF and PNG); the image is
 * shown converted to sRGB through its embedded ICC profile when LittleCMS is available. */
#include "common.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_RADIUS 10

/* palette of the original program */
#define ACCENT 0x58 / 255.0, 0xa6 / 255.0, 0xff / 255.0
static const char *COL_ACCENT = "#58a6ff", *COL_GREEN = "#3fb950", *COL_ORANGE = "#d29922",
                  *COL_PROFILE = "#ffa657", *COL_FG1 = "#8b949e";

/* ---------- CIE 1931 2° standard observer, 380-780 nm in 5 nm steps ---------- */

#define N_CMF 81
static const double X_BAR[N_CMF] = {
    0.001368,0.002236,0.004243,0.007650,0.014310,0.023190,0.043510,0.077630,
    0.134380,0.214770,0.283900,0.328500,0.348280,0.348060,0.336200,0.318700,
    0.290800,0.251100,0.195360,0.142100,0.095640,0.057950,0.032010,0.014700,
    0.004900,0.002400,0.009300,0.029100,0.063270,0.109600,0.165500,0.225750,
    0.290400,0.359700,0.433450,0.512050,0.594500,0.678400,0.762100,0.842500,
    0.916300,0.978600,1.026300,1.056700,1.062200,1.045600,1.002600,0.938400,
    0.854450,0.751400,0.642400,0.541900,0.447900,0.360800,0.283500,0.218700,
    0.164900,0.121200,0.087400,0.063600,0.046770,0.032900,0.022700,0.015840,
    0.011359,0.008111,0.005790,0.004109,0.002899,0.002049,0.001440,0.001000,
    0.000690,0.000476,0.000332,0.000235,0.000166,0.000117,0.000083,0.000059,
    0.000042};
static const double Y_BAR[N_CMF] = {
    0.000039,0.000064,0.000120,0.000217,0.000396,0.000640,0.001210,0.002180,
    0.004000,0.007300,0.011600,0.016840,0.023000,0.029800,0.038000,0.048000,
    0.060000,0.073900,0.090980,0.112600,0.139020,0.169300,0.208020,0.258600,
    0.323000,0.407300,0.503000,0.608200,0.710000,0.793200,0.862000,0.914850,
    0.954000,0.980300,0.994950,1.000000,0.995000,0.978600,0.952000,0.915400,
    0.870000,0.816300,0.757000,0.694900,0.631000,0.566800,0.503000,0.441200,
    0.381000,0.321000,0.265000,0.217000,0.175000,0.138200,0.107000,0.081600,
    0.061000,0.044580,0.032000,0.023200,0.017000,0.011920,0.008210,0.005723,
    0.004102,0.002929,0.002091,0.001484,0.001047,0.000740,0.000520,0.000361,
    0.000249,0.000172,0.000120,0.000085,0.000060,0.000042,0.000030,0.000021,
    0.000015};
static const double Z_BAR[N_CMF] = {
    0.006450,0.010550,0.020050,0.036210,0.067850,0.110200,0.207400,0.371300,
    0.645600,1.039050,1.385600,1.622960,1.747060,1.782600,1.772110,1.744100,
    1.669200,1.528100,1.287640,1.041900,0.812950,0.616200,0.465180,0.353300,
    0.272000,0.212300,0.158200,0.111700,0.078250,0.057250,0.042160,0.029840,
    0.020300,0.013400,0.008750,0.005750,0.003900,0.002750,0.002100,0.001800,
    0.001650,0.001400,0.001100,0.001000,0.000800,0.000600,0.000340,0.000240,
    0.000190,0.000100,0.000050,0.000030,0.000020,0.000010,0.000000,0.000000,
    0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,
    0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,
    0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,0.000000,
    0.000000};

/* ---------- color math (the formulas of scikit-image and colorsys) ---------- */

static double srgb_to_linear(double c)
{
    return c > 0.04045 ? pow((c + 0.055) / 1.055, 2.4) : c / 12.92;
}

/* skimage.color.rgb2xyz: sRGB 0-1 to XYZ (D65) */
static void rgb_to_xyz(double r, double g, double b, double *X, double *Y, double *Z)
{
    r = srgb_to_linear(r), g = srgb_to_linear(g), b = srgb_to_linear(b);
    *X = 0.412453 * r + 0.357580 * g + 0.180423 * b;
    *Y = 0.212671 * r + 0.715160 * g + 0.072169 * b;
    *Z = 0.019334 * r + 0.119193 * g + 0.950227 * b;
}

static double lab_f(double t)
{
    return t > 0.008856 ? cbrt(t) : 7.787 * t + 16.0 / 116.0;
}

/* skimage.color.xyz2lab with the D65 2° white */
static void xyz_to_lab(double X, double Y, double Z, double *L, double *a, double *b)
{
    double fx = lab_f(X / 0.95047), fy = lab_f(Y / 1.0), fz = lab_f(Z / 1.08883);
    *L = 116.0 * fy - 16.0;
    *a = 500.0 * (fx - fy);
    *b = 200.0 * (fy - fz);
}

/* colorsys.rgb_to_hsv, h in 0..1 */
static void rgb_to_hsv(double r, double g, double b, double *h, double *s, double *v)
{
    double mx = MAX(r, MAX(g, b)), mn = MIN(r, MIN(g, b));
    *v = mx;
    if (mx == mn) {
        *h = *s = 0;
        return;
    }
    *s = (mx - mn) / mx;
    double rc = (mx - r) / (mx - mn), gc = (mx - g) / (mx - mn), bc = (mx - b) / (mx - mn);
    double hh = r == mx ? bc - gc : g == mx ? 2.0 + rc - bc : 4.0 + gc - rc;
    hh = fmod(hh / 6.0, 1.0);
    *h = hh < 0 ? hh + 1.0 : hh;
}

/* ---------- image data ---------- */

typedef struct {
    int w, h, bits;          /* bits per channel of the measured values: 8 or 16 */
    guint16 *v16;            /* 16-bit native values, w*h*3 */
    GdkPixbuf *v8;           /* 8-bit native values (RGB, alpha flattened on white) */
    GdkPixbuf *disp;         /* shown on screen, sRGB */
    char *mode;
    guchar *icc;
    gsize icc_len;
    void *xyz;               /* RGB -> XYZ through a profile other than sRGB, NULL for sRGB */
} Img;

static void img_clear(Img *im)
{
    g_free(im->v16);
    g_clear_object(&im->v8);
    g_clear_object(&im->disp);
    g_free(im->mode);
    g_free(im->icc);
    icc_xyz_free(im->xyz);
    memset(im, 0, sizeof *im);
}

static GdkPixbuf *flatten_white(GdkPixbuf *pb)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    GdkPixbuf *o = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
    gdk_pixbuf_fill(o, 0xffffffff);
    gdk_pixbuf_composite(pb, o, 0, 0, w, h, 0, 0, 1, 1, GDK_INTERP_NEAREST, 255);
    return o;
}

static gboolean has_ext(const char *path, const char *a, const char *b)
{
    const char *dot = strrchr(path, '.');
    return dot && (!g_ascii_strcasecmp(dot + 1, a) || (b && !g_ascii_strcasecmp(dot + 1, b)));
}

/* Native values from the file: 16 bit where the file has them, otherwise 8 bit. */
static gboolean img_load(Img *im, const char *path, GError **err)
{
    img_clear(im);
    HiDepth hd = {0};
    if ((has_ext(path, "tif", "tiff") || has_ext(path, "png", NULL)) && hidepth_load(path, &hd)) {
        im->w = hd.w, im->h = hd.h, im->bits = 16;
        im->v16 = hd.v16, im->icc = hd.icc, im->icc_len = hd.icc_len, im->mode = hd.mode;
        im->disp = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, im->w, im->h);
        guchar *px = gdk_pixbuf_get_pixels(im->disp);
        int rs = gdk_pixbuf_get_rowstride(im->disp);
        for (int y = 0; y < im->h; y++)
            for (int x = 0; x < im->w * 3; x++)
                px[(gsize)y * rs + x] = im->v16[(gsize)y * im->w * 3 + x] >> 8;
        return TRUE;
    }
    GdkPixbuf *raw = gdk_pixbuf_new_from_file(path, err);
    if (!raw)
        return FALSE;
    const char *b64 = gdk_pixbuf_get_option(raw, "icc-profile");
    if (b64)
        im->icc = g_base64_decode(b64, &im->icc_len);
    GdkPixbuf *pb = gdk_pixbuf_apply_embedded_orientation(raw);   /* as the viewer shows it */
    g_object_unref(raw);
    im->mode = g_strdup(gdk_pixbuf_get_has_alpha(pb) ? "RGBA" : "RGB");
    im->v8 = gdk_pixbuf_get_has_alpha(pb) ? flatten_white(pb) : g_object_ref(pb);
    g_object_unref(pb);
    im->w = gdk_pixbuf_get_width(im->v8), im->h = gdk_pixbuf_get_height(im->v8), im->bits = 8;
    im->disp = gdk_pixbuf_copy(im->v8);
    return TRUE;
}

static void img_from_pixbuf(Img *im, GdkPixbuf *pb)
{
    img_clear(im);
    im->mode = g_strdup("RGB (edited in AndView)");
    im->v8 = gdk_pixbuf_get_has_alpha(pb) ? flatten_white(pb) : gdk_pixbuf_copy(pb);
    im->w = gdk_pixbuf_get_width(im->v8), im->h = gdk_pixbuf_get_height(im->v8), im->bits = 8;
    im->disp = gdk_pixbuf_copy(im->v8);
}

static void img_px(const Img *im, int x, int y, double *r, double *g, double *b)
{
    if (im->v16) {
        const guint16 *p = im->v16 + ((gsize)y * im->w + x) * 3;
        *r = p[0], *g = p[1], *b = p[2];
    } else {
        const guchar *p = gdk_pixbuf_read_pixels(im->v8) + (gsize)y * gdk_pixbuf_get_rowstride(im->v8) +
                          (gsize)x * gdk_pixbuf_get_n_channels(im->v8);
        *r = p[0], *g = p[1], *b = p[2];
    }
}

/* ---------- a measurement ---------- */

typedef struct {
    int ix, iy, radius, n, bits;
    double rv, gv, bv, rn, gn, bn;
    int r8, g8, b8;
    double h, s, v, L, a, b, C, H, X, Y, Z, cx, cy;
} Sample;

/* XYZ (D65) of n RGB triplets given 0..1: through the file's profile when it has one other than
 * sRGB, otherwise with the sRGB formulas of the original program. */
static void to_xyz(const Img *im, const double *rgb, double *xyz, int n)
{
    if (im->xyz) {
        icc_xyz_run(im->xyz, rgb, xyz, n);
        return;
    }
    for (int i = 0; i < n; i++)
        rgb_to_xyz(rgb[3 * i], rgb[3 * i + 1], rgb[3 * i + 2], xyz + 3 * i, xyz + 3 * i + 1, xyz + 3 * i + 2);
}

/* Mean over the filled circle of the given radius around (ix, iy), clipped to the image:
 * RGB is averaged, and so is CIELAB computed pixel by pixel (as the original does);
 * HSV and XYZ come from the mean RGB. RGB and HSV are the file's own values; XYZ, CIELAB,
 * CIELCH and xy are colorimetric, so the same color gives the same numbers in any profile. */
static void sample_at(const Img *im, int ix, int iy, int r, Sample *s)
{
    double maxval = im->bits == 16 ? 65535.0 : 255.0;
    double sr = 0, sg = 0, sb = 0, sL = 0, sa = 0, sbl = 0;
    int n = 0;
    int x0 = MAX(0, ix - r), x1 = MIN(im->w - 1, ix + r), y0 = MAX(0, iy - r), y1 = MIN(im->h - 1, iy + r);
    double *rgb = g_new(double, 3 * (gsize)(x1 - x0 + 1) * (y1 - y0 + 1)), *xyz = g_new(double, 3 * (gsize)(x1 - x0 + 1) * (y1 - y0 + 1));
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            if ((x - ix) * (x - ix) + (y - iy) * (y - iy) > r * r)
                continue;
            double pr, pg, pb;
            img_px(im, x, y, &pr, &pg, &pb);
            rgb[3 * n] = pr / maxval, rgb[3 * n + 1] = pg / maxval, rgb[3 * n + 2] = pb / maxval;
            sr += pr, sg += pg, sb += pb;
            n++;
        }
    to_xyz(im, rgb, xyz, n);
    for (int i = 0; i < n; i++) {
        double L, a, b;
        xyz_to_lab(xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2], &L, &a, &b);
        sL += L, sa += a, sbl += b;
    }
    g_free(rgb);
    g_free(xyz);
    memset(s, 0, sizeof *s);
    s->ix = ix, s->iy = iy, s->radius = r, s->n = n, s->bits = im->bits;
    s->rv = sr / n, s->gv = sg / n, s->bv = sb / n;
    s->L = sL / n, s->a = sa / n, s->b = sbl / n;
    s->rn = s->rv / maxval, s->gn = s->gv / maxval, s->bn = s->bv / maxval;
    s->r8 = (int)(s->rn * 255 + 0.5), s->g8 = (int)(s->gn * 255 + 0.5), s->b8 = (int)(s->bn * 255 + 0.5);
    rgb_to_hsv(s->rn, s->gn, s->bn, &s->h, &s->s, &s->v);
    s->h *= 360;
    double mean[3] = {s->rn, s->gn, s->bn}, mx[3];
    to_xyz(im, mean, mx, 1);
    s->X = mx[0], s->Y = mx[1], s->Z = mx[2];
    s->C = sqrt(s->a * s->a + s->b * s->b);
    s->H = fmod(atan2(s->b, s->a) * 180.0 / G_PI, 360.0);
    if (s->H < 0)
        s->H += 360.0;
    double sum = s->X + s->Y + s->Z;
    s->cx = sum > 1e-6 ? s->X / sum : 0, s->cy = sum > 1e-6 ? s->Y / sum : 0;
}

/* ---------- CIE 1931 xy diagram ---------- */

#define XY_W 500
#define XY_H 531   /* x 0..0.80 and y 0..0.85 at the same scale */

static gboolean in_locus(double x, double y, const double *lx, const double *ly)
{
    gboolean in = FALSE;
    for (int i = 0, j = N_CMF - 1; i < N_CMF; j = i++)
        if ((ly[i] > y) != (ly[j] > y) && x < (lx[j] - lx[i]) * (y - ly[i]) / (ly[j] - ly[i]) + lx[i])
            in = !in;
    return in;
}

/* The horseshoe filled with the colors it stands for, rendered once (same recipe as the
 * original: XYZ to linear sRGB, normalized to the brightest channel, gamma, saturation x1.9). */
static cairo_surface_t *xy_diagram(void)
{
    static cairo_surface_t *s;
    if (s)
        return s;
    double lx[N_CMF], ly[N_CMF];
    for (int i = 0; i < N_CMF; i++) {
        double t = X_BAR[i] + Y_BAR[i] + Z_BAR[i];
        t = t == 0 ? 1e-9 : t;
        lx[i] = X_BAR[i] / t, ly[i] = Y_BAR[i] / t;
    }
    s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, XY_W, XY_H);
    guchar *px = cairo_image_surface_get_data(s);
    int st = cairo_image_surface_get_stride(s);
    for (int j = 0; j < XY_H; j++)
        for (int i = 0; i < XY_W; i++) {
            double x = 0.80 * (i + 0.5) / XY_W, y = 0.85 * (1 - (j + 0.5) / XY_H), rgb[3];
            if (!in_locus(x, y, lx, ly)) {
                rgb[0] = 0.07, rgb[1] = 0.07, rgb[2] = 0.09;
            } else {
                double sy = MAX(y, 1e-9), X = x / sy, Y = 1, Z = (1 - x - y) / sy;
                rgb[0] = 3.2406254 * X - 1.5372080 * Y - 0.4986286 * Z;
                rgb[1] = -0.9689307 * X + 1.8757561 * Y + 0.0415175 * Z;
                rgb[2] = 0.0557101 * X - 0.2040211 * Y + 1.0569959 * Z;
                double m = MAX(1e-9, MAX(rgb[0], MAX(rgb[1], rgb[2])));
                for (int c = 0; c < 3; c++) {
                    double v = CLAMP(rgb[c] / m, 0, 1);
                    v = v > 0.0031308 ? 1.055 * pow(MAX(v, 1e-9), 1 / 2.4) - 0.055 : 12.92 * v;
                    rgb[c] = CLAMP(v, 0, 1);
                }
                double lum = 0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2];
                for (int c = 0; c < 3; c++)
                    rgb[c] = CLAMP(lum + 1.9 * (rgb[c] - lum), 0, 1);
                double m2 = MAX(1e-9, MAX(rgb[0], MAX(rgb[1], rgb[2])));
                for (int c = 0; c < 3; c++)
                    rgb[c] = CLAMP(rgb[c] / m2, 0, 1);
            }
            guint32 *p = (guint32 *)(px + (gsize)j * st) + i;
            *p = ((guint32)(rgb[0] * 255) << 16) | ((guint32)(rgb[1] * 255) << 8) | (guint32)(rgb[2] * 255);
        }
    cairo_surface_mark_dirty(s);
    return s;
}

/* ---------- the board ---------- */

typedef struct {
    GtkWidget *win, *area, *swatch, *gamut, *lumbar, *radius, *export_btn, *clear_btn;
    GtkWidget *export_count, *sample_count, *file_label, *display_label, *profile_label, *lum_value;
    GtkWidget *rgb_key, *val[8];
    Img im;
    char *path, *profile_name, *display_text;
    double tri[3][2];        /* xy of the profile's red, green and blue: its gamut on the diagram */
    gboolean tri_srgb;       /* the profile is sRGB (or none): no extra sRGB reference to draw */
    cairo_surface_t *disp, *scaled;
    double scale, offx, offy, scaled_for;
    gboolean hover, has_sample;
    double mx, my;
    Sample cur;
    GArray *picks;           /* Sample */
    guint flash;
} Board;

enum { V_POS, V_RGB, V_RGB01, V_HEX, V_HSV, V_LAB, V_LCH, V_XYZ };
static const char *val_keys[] = {"Position", "RGB 0–255", "RGB 0–1", "Hex", "HSV", "LAB", "LCH", "XYZ (D65)"};

static int radius(Board *bd)
{
    return gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bd->radius));
}

static void layout(Board *bd)
{
    int cw = gtk_widget_get_allocated_width(bd->area), ch = gtk_widget_get_allocated_height(bd->area);
    if (!bd->disp || cw < 2 || ch < 2)
        return;
    bd->scale = MIN(MIN((double)cw / bd->im.w, (double)ch / bd->im.h), 1.0);
    int nw = MAX(1, (int)(bd->im.w * bd->scale)), nh = MAX(1, (int)(bd->im.h * bd->scale));
    bd->offx = (cw - nw) / 2, bd->offy = (ch - nh) / 2;
    if (bd->scaled && bd->scaled_for == bd->scale)
        return;
    if (bd->scaled)
        cairo_surface_destroy(bd->scaled);
    bd->scaled = cairo_image_surface_create(CAIRO_FORMAT_RGB24, nw, nh);
    cairo_t *cr = cairo_create(bd->scaled);
    cairo_scale(cr, (double)nw / bd->im.w, (double)nh / bd->im.h);
    cairo_set_source_surface(cr, bd->disp, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_destroy(cr);
    bd->scaled_for = bd->scale;
}

static void set_rgb_hex(cairo_t *cr, const char *hex, double alpha)
{
    GdkRGBA c;
    gdk_rgba_parse(&c, hex);
    cairo_set_source_rgba(cr, c.red, c.green, c.blue, alpha);
}

static void draw_marker(cairo_t *cr, double cx, double cy, int n)
{
    double r = 6;
    cairo_set_source_rgb(cr, ACCENT);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, cx - r, cy + 0.5);
    cairo_line_to(cr, cx + r, cy + 0.5);
    cairo_move_to(cr, cx + 0.5, cy - r);
    cairo_line_to(cr, cx + 0.5, cy + r);
    cairo_stroke(cr);
    cairo_arc(cr, cx + 0.5, cy + 0.5, r, 0, 2 * G_PI);
    cairo_stroke(cr);
    char t[16];
    g_snprintf(t, sizeof t, "%d", n);
    cairo_select_font_face(cr, "Consolas", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 10);
    cairo_move_to(cr, cx + r + 3, cy - r + 2);
    cairo_show_text(cr, t);
    cairo_new_path(cr);   /* show_text leaves a current point that the next arc would join */
}

static gboolean on_area_draw(GtkWidget *w, cairo_t *cr, Board *bd)
{
    int cw = gtk_widget_get_allocated_width(w), ch = gtk_widget_get_allocated_height(w);
    set_rgb_hex(cr, "#161b22", 1);
    cairo_paint(cr);
    if (!bd->disp) {
        PangoLayout *l = gtk_widget_create_pango_layout(w, "No image");
        pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
        int tw, th;
        pango_layout_get_pixel_size(l, &tw, &th);
        set_rgb_hex(cr, COL_FG1, 1);
        cairo_move_to(cr, (cw - tw) / 2, (ch - th) / 2);
        pango_cairo_show_layout(cr, l);
        g_object_unref(l);
        return TRUE;
    }
    layout(bd);
    cairo_set_source_surface(cr, bd->scaled, bd->offx, bd->offy);
    cairo_paint(cr);

    for (guint i = 0; i < bd->picks->len; i++) {
        Sample *s = &g_array_index(bd->picks, Sample, i);
        draw_marker(cr, (int)(s->ix * bd->scale + bd->offx), (int)(s->iy * bd->scale + bd->offy), i + 1);
    }

    int r = radius(bd);
    if (bd->hover && r > 0) {   /* sampling circle: white ring between dark halos, visible on anything */
        double cx = bd->mx, cy = bd->my, rs = r * bd->scale;
        cairo_new_path(cr);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_set_line_width(cr, 3);
        cairo_arc(cr, cx, cy, rs + 2, 0, 2 * G_PI);
        cairo_stroke(cr);
        if (rs > 2) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx, cy, rs - 2, 0, 2 * G_PI);
            cairo_stroke(cr);
        }
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 2);
        cairo_arc(cr, cx, cy, rs, 0, 2 * G_PI);
        cairo_stroke(cr);
        double arm = MAX(5, (int)(rs * 0.15));
        for (int pass = 0; pass < 2; pass++) {
            cairo_set_source_rgb(cr, pass, pass, pass);
            cairo_set_line_width(cr, pass ? 1 : 3);
            cairo_move_to(cr, cx - arm, cy);
            cairo_line_to(cr, cx + arm, cy);
            cairo_move_to(cr, cx, cy - arm);
            cairo_line_to(cr, cx, cy + arm);
            cairo_stroke(cr);
        }
    }
    return TRUE;
}

static gboolean on_swatch_draw(GtkWidget *w, cairo_t *cr, Board *bd)
{
    if (bd->has_sample)
        cairo_set_source_rgb(cr, bd->cur.r8 / 255.0, bd->cur.g8 / 255.0, bd->cur.b8 / 255.0);
    else
        set_rgb_hex(cr, "#30363d", 1);
    cairo_paint(cr);
    return TRUE;
}

static gboolean on_gamut_draw(GtkWidget *w, cairo_t *cr, Board *bd)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    set_rgb_hex(cr, "#111116", 1);
    cairo_paint(cr);
    /* axes -0.01..0.81 by -0.01..0.86, equal scale */
    double k = MIN(aw / 0.82, ah / 0.87), ox = (aw - 0.82 * k) / 2, oy = (ah - 0.87 * k) / 2;
#define PX(x) (ox + ((x) + 0.01) * k)
#define PY(y) (oy + (0.86 - (y)) * k)
    cairo_save(cr);
    cairo_translate(cr, PX(0.0), PY(0.85));
    cairo_scale(cr, 0.80 * k / XY_W, 0.85 * k / XY_H);
    cairo_set_source_surface(cr, xy_diagram(), 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);

    /* gamut of the profile in use (solid) and, for another profile, sRGB for reference (dashed) */
    static const double srgb[3][2] = {{0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}};
    for (int pass = bd->tri_srgb ? 1 : 0; pass < 2 && bd->disp; pass++) {
        const double (*t)[2] = pass ? (const double (*)[2])bd->tri : srgb;
        for (int halo = 0; halo < 2; halo++) {   /* dark halo first: readable over every color */
            for (int i = 0; i <= 3; i++)
                (i ? cairo_line_to : cairo_move_to)(cr, PX(t[i % 3][0]), PY(t[i % 3][1]));
            static const double dash[] = {5, 4};
            cairo_set_dash(cr, dash, pass ? 0 : 2, 0);
            cairo_set_line_width(cr, halo ? (pass ? 1.6 : 1.0) : (pass ? 3.6 : 2.8));
            if (halo)
                cairo_set_source_rgba(cr, 1, 1, 1, pass ? 0.95 : 0.7);
            else
                cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
            cairo_stroke(cr);
        }
        cairo_set_dash(cr, NULL, 0, 0);
        if (pass)
            for (int i = 0; i < 3; i++) {
                cairo_arc(cr, PX(t[i][0]), PY(t[i][1]), 3.5, 0, 2 * G_PI);
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
                cairo_set_line_width(cr, 1);
                cairo_stroke(cr);
            }
    }
    if (bd->disp) {   /* legend, right-aligned in the empty corner under the purple line */
        cairo_select_font_face(cr, "Segoe UI", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 11);
        int n = bd->tri_srgb ? 1 : 2;
        double maxw = aw * 0.62 - 34, right = aw - 8, base = PY(0.02) - 16 * (n - 1);
        for (int i = 0; i < n; i++) {
            char *label = g_strdup(i ? "sRGB" : bd->profile_name ? bd->profile_name : "sRGB");
            cairo_text_extents_t te;
            cairo_text_extents(cr, label, &te);
            while (te.x_advance > maxw && g_utf8_strlen(label, -1) > 4) {   /* shorten with an ellipsis */
                glong len = g_utf8_strlen(label, -1);
                char *cut = g_utf8_substring(label, 0, len - 2);
                g_free(label);
                label = g_strconcat(cut, "…", NULL);
                g_free(cut);
                cairo_text_extents(cr, label, &te);
            }
            double y = base + 16 * i, tx = right - te.x_advance, lx = tx - 28;
            static const double dash[] = {5, 4};
            cairo_set_dash(cr, dash, i ? 2 : 0, 0);
            cairo_set_source_rgba(cr, 1, 1, 1, i ? 0.7 : 0.95);
            cairo_set_line_width(cr, i ? 1.0 : 1.6);
            cairo_move_to(cr, lx, y - 4);
            cairo_line_to(cr, lx + 22, y - 4);
            cairo_stroke(cr);
            cairo_set_dash(cr, NULL, 0, 0);
            cairo_move_to(cr, tx, y);
            cairo_show_text(cr, label);
            cairo_new_path(cr);
            g_free(label);
        }
    }

    cairo_set_source_rgba(cr, 1, 1, 1, 0.6);   /* D65 white point */
    cairo_set_line_width(cr, 1.5);
    double wx = PX(0.3127), wy = PY(0.3290), a = 6;
    cairo_move_to(cr, wx - a, wy);
    cairo_line_to(cr, wx + a, wy);
    cairo_move_to(cr, wx, wy - a);
    cairo_line_to(cr, wx, wy + a);
    cairo_stroke(cr);

    if (bd->has_sample && bd->cur.X + bd->cur.Y + bd->cur.Z > 1e-6) {
        double cx = PX(bd->cur.cx), cy = PY(bd->cur.cy);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
        cairo_set_line_width(cr, 0.8);
        cairo_move_to(cr, PX(-0.01), cy);
        cairo_line_to(cr, PX(0.81), cy);
        cairo_move_to(cr, cx, PY(-0.01));
        cairo_line_to(cr, cx, PY(0.86));
        cairo_stroke(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 1.8);
        cairo_arc(cr, cx, cy, 8, 0, 2 * G_PI);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy, 3, 0, 2 * G_PI);
        cairo_fill(cr);
    }
#undef PX
#undef PY
    return TRUE;
}

static gboolean on_lumbar_draw(GtkWidget *w, cairo_t *cr, Board *bd)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, ah);
    cairo_pattern_add_color_stop_rgb(g, 0, 1, 1, 1);
    cairo_pattern_add_color_stop_rgb(g, 1, 0, 0, 0);
    cairo_set_source(cr, g);
    cairo_paint(cr);
    cairo_pattern_destroy(g);
    if (bd->has_sample) {
        double y = (int)((1.0 - bd->cur.L / 100.0) * (ah - 1)) + 0.5;
        cairo_set_source_rgb(cr, ACCENT);
        cairo_set_line_width(cr, 1);
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, aw, y);
        cairo_stroke(cr);
        cairo_move_to(cr, 0, y - 5);
        cairo_line_to(cr, 0, y + 5);
        cairo_line_to(cr, 5, y);
        cairo_close_path(cr);
        cairo_fill(cr);
    }
    return TRUE;
}

static void set_markup(GtkWidget *l, const char *color, gboolean bold, const char *text)
{
    char *m = bold ? g_markup_printf_escaped("<span foreground=\"%s\" weight=\"bold\">%s</span>", color, text)
                   : g_markup_printf_escaped("<span foreground=\"%s\">%s</span>", color, text);
    gtk_label_set_markup(GTK_LABEL(l), m);
    g_free(m);
}

static void show_values(Board *bd)
{
    Sample *s = &bd->cur;
    char t[160];
    if (s->radius > 0)
        g_snprintf(t, sizeof t, "x=%d   y=%d   r=%d", s->ix, s->iy, s->radius);
    else
        g_snprintf(t, sizeof t, "x=%d   y=%d", s->ix, s->iy);
    gtk_label_set_text(GTK_LABEL(bd->val[V_POS]), t);
    if (s->bits == 16) {
        g_snprintf(t, sizeof t, "R=%7.1f   G=%7.1f   B=%7.1f  (16 bit)", s->rv, s->gv, s->bv);
        gtk_label_set_text(GTK_LABEL(bd->val[V_RGB]), t);
        g_snprintf(t, sizeof t, "R=%.4f  G=%.4f  B=%.4f", s->rn, s->gn, s->bn);
        gtk_label_set_text(GTK_LABEL(bd->val[V_RGB01]), t);
        g_snprintf(t, sizeof t, "#%02X%02X%02X  (≈8 bit)", s->r8, s->g8, s->b8);
    } else {
        g_snprintf(t, sizeof t, "R=%5.1f   G=%5.1f   B=%5.1f", s->rv, s->gv, s->bv);
        gtk_label_set_text(GTK_LABEL(bd->val[V_RGB]), t);
        g_snprintf(t, sizeof t, "R=%.3f  G=%.3f  B=%.3f", s->rn, s->gn, s->bn);
        gtk_label_set_text(GTK_LABEL(bd->val[V_RGB01]), t);
        g_snprintf(t, sizeof t, "#%02X%02X%02X", s->r8, s->g8, s->b8);
    }
    gtk_label_set_text(GTK_LABEL(bd->val[V_HEX]), t);
    g_snprintf(t, sizeof t, "H=%5.1f°  S=%.3f  V=%.3f", s->h, s->s, s->v);
    gtk_label_set_text(GTK_LABEL(bd->val[V_HSV]), t);
    g_snprintf(t, sizeof t, "L=%6.2f  a=%+6.2f  b=%+6.2f", s->L, s->a, s->b);
    gtk_label_set_text(GTK_LABEL(bd->val[V_LAB]), t);
    g_snprintf(t, sizeof t, "L=%6.2f  C=%6.2f  H=%5.1f°", s->L, s->C, s->H);
    gtk_label_set_text(GTK_LABEL(bd->val[V_LCH]), t);
    g_snprintf(t, sizeof t, "X=%.4f  Y=%.4f  Z=%.4f", s->X, s->Y, s->Z);
    gtk_label_set_text(GTK_LABEL(bd->val[V_XYZ]), t);
    g_snprintf(t, sizeof t, "%.1f", s->L);
    set_markup(bd->lum_value, COL_ACCENT, TRUE, t);
    gtk_widget_queue_draw(bd->swatch);
    gtk_widget_queue_draw(bd->gamut);
    gtk_widget_queue_draw(bd->lumbar);
}

static gboolean to_image(Board *bd, double x, double y, int *ix, int *iy)
{
    if (!bd->disp)
        return FALSE;
    layout(bd);
    *ix = (int)((x - bd->offx) / bd->scale);   /* truncation, like int() in the original */
    *iy = (int)((y - bd->offy) / bd->scale);
    return *ix >= 0 && *ix < bd->im.w && *iy >= 0 && *iy < bd->im.h;
}

static void update_sample_count(Board *bd)
{
    int r = radius(bd);
    char t[64] = "";
    if (bd->hover && r > 0)
        g_snprintf(t, sizeof t, "⌀%d px · %d samples", 2 * r + 1, bd->cur.n);
    set_markup(bd->sample_count, COL_ORANGE, FALSE, t);
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Board *bd)
{
    int ix, iy;
    if (!to_image(bd, e->x, e->y, &ix, &iy)) {
        if (bd->hover) {
            bd->hover = FALSE;
            gtk_widget_queue_draw(w);
        }
        return TRUE;
    }
    bd->hover = TRUE;
    bd->mx = e->x, bd->my = e->y;
    sample_at(&bd->im, ix, iy, radius(bd), &bd->cur);
    bd->has_sample = TRUE;
    show_values(bd);
    update_sample_count(bd);
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, Board *bd)
{
    bd->hover = FALSE;
    update_sample_count(bd);
    gtk_widget_queue_draw(w);
    return FALSE;
}

static void update_export_ui(Board *bd)
{
    guint n = bd->picks->len;
    gtk_widget_set_sensitive(bd->export_btn, n > 0);
    gtk_widget_set_sensitive(bd->clear_btn, n > 0);
    char t[64] = "";
    if (n)
        g_snprintf(t, sizeof t, "%u pixel%s selected", n, n == 1 ? "" : "s");
    set_markup(bd->export_count, COL_GREEN, FALSE, t);
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Board *bd)
{
    int ix, iy;
    gtk_widget_grab_focus(w);
    if (e->button != 1 || e->type != GDK_BUTTON_PRESS || !to_image(bd, e->x, e->y, &ix, &iy))
        return TRUE;
    Sample s;
    sample_at(&bd->im, ix, iy, radius(bd), &s);
    g_array_append_val(bd->picks, s);
    update_export_ui(bd);
    gtk_widget_queue_draw(w);
    return TRUE;
}

static void on_radius(GtkSpinButton *sb, Board *bd)
{
    if (bd->hover) {   /* refresh the circle and the values under the pointer */
        int ix, iy;
        if (to_image(bd, bd->mx, bd->my, &ix, &iy)) {
            sample_at(&bd->im, ix, iy, radius(bd), &bd->cur);
            show_values(bd);
        }
    }
    update_sample_count(bd);
    gtk_widget_queue_draw(bd->area);
}

static void on_clear(GtkButton *b, Board *bd)
{
    g_array_set_size(bd->picks, 0);
    update_export_ui(bd);
    gtk_widget_queue_draw(bd->area);
}

static void set_file_label(Board *bd, const char *extra)
{
    char *t;
    if (!bd->disp) {
        t = g_strdup("No file open");
    } else {
        char *name = bd->path ? g_path_get_basename(bd->path) : g_strdup("(image)");
        t = g_strdup_printf("%s   %d×%d px   %d bpc   Mode: %s", name, bd->im.w, bd->im.h, bd->im.bits, bd->im.mode);
        g_free(name);
    }
    gtk_label_set_text(GTK_LABEL(bd->file_label), extra ? extra : t);
    g_free(t);
}

static gboolean unflash(gpointer data)
{
    Board *bd = data;
    bd->flash = 0;
    set_file_label(bd, NULL);
    return G_SOURCE_REMOVE;
}

/* Installs a loaded image: profile name, display conversion, labels. */
static void adopt(Board *bd)
{
    g_free(bd->profile_name);
    g_free(bd->display_text);
    char *desc = bd->im.icc ? icc_description(bd->im.icc, bd->im.icc_len) : NULL;
    if (desc && *g_strstrip(desc)) {
        bd->profile_name = desc;
    } else {
        g_free(desc);
        bd->profile_name = g_strdup(bd->im.icc ? "Embedded ICC profile" : "sRGB (default)");
    }
    icc_xyz_free(bd->im.xyz);
    bd->im.xyz = bd->im.icc && !icc_is_srgb(bd->im.icc, bd->im.icc_len) ? icc_xyz_new(bd->im.icc, bd->im.icc_len) : NULL;
    /* the gamut: the primaries through the same conversion the measurements use */
    static const double prim[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    double pxyz[9];
    to_xyz(&bd->im, prim, pxyz, 3);
    for (int i = 0; i < 3; i++) {
        double sum = pxyz[3 * i] + pxyz[3 * i + 1] + pxyz[3 * i + 2];
        bd->tri[i][0] = sum > 1e-9 ? pxyz[3 * i] / sum : 0.3127;
        bd->tri[i][1] = sum > 1e-9 ? pxyz[3 * i + 1] / sum : 0.3290;
    }
    bd->tri_srgb = bd->im.xyz == NULL;
    if (bd->im.icc && icc_to_srgb8(bd->im.icc, bd->im.icc_len, bd->im.disp))
        bd->display_text = g_strdup_printf("Displayed as: sRGB  (converted from %s)", bd->profile_name);
    else if (bd->im.icc)
        bd->display_text = g_strdup_printf("Displayed as: native profile (%s)", bd->profile_name);
    else
        bd->display_text = g_strdup("Displayed as: sRGB  (no profile, sRGB assumed)");
    set_markup(bd->profile_label, COL_PROFILE, TRUE, bd->profile_name);
    set_markup(bd->display_label, COL_FG1, FALSE, bd->display_text);
    gtk_label_set_text(GTK_LABEL(bd->rgb_key), bd->im.bits == 16 ? "RGB 0–65535:" : "RGB 0–255:");

    if (bd->disp)
        cairo_surface_destroy(bd->disp);
    bd->disp = pixbuf_to_surface(bd->im.disp);
    if (bd->scaled)
        cairo_surface_destroy(bd->scaled);
    bd->scaled = NULL;
    bd->has_sample = FALSE;
    g_array_set_size(bd->picks, 0);
    update_export_ui(bd);
    set_file_label(bd, NULL);
    gtk_widget_queue_draw(bd->win);
}

static gboolean board_load(Board *bd, const char *path)
{
    GError *e = NULL;
    GdkWindow *gw = gtk_widget_get_window(bd->win);
    GdkCursor *c = gw ? gdk_cursor_new_from_name(gdk_window_get_display(gw), "wait") : NULL;
    if (gw)
        gdk_window_set_cursor(gw, c);
    while (gtk_events_pending())
        gtk_main_iteration();
    gboolean ok = img_load(&bd->im, path, &e);
    if (gw)
        gdk_window_set_cursor(gw, NULL);
    if (c)
        g_object_unref(c);
    if (!ok) {
        msg(GTK_WINDOW(bd->win), GTK_MESSAGE_ERROR, "Could not open the image:\n%s", e ? e->message : path);
        g_clear_error(&e);
        return FALSE;
    }
    g_free(bd->path);
    bd->path = g_strdup(path);
    adopt(bd);
    return TRUE;
}

#define RULE "═══════════════════════════════════════════════════════════════"

static char *report(Board *bd)
{
    GDateTime *now = g_date_time_new_now_local();
    char *when = g_date_time_format(now, "%Y-%m-%d  %H:%M:%S");
    char *base = bd->path ? g_path_get_basename(bd->path) : g_strdup("(image edited in AndView)");
    GString *s = g_string_new(NULL);
    g_string_append_printf(s, RULE "\n  COLOR INSPECTOR AA — Selected pixel data\n  %s\n  Source file: %s\n"
                              "  Color profile: %s\n  Gamut (CIE xy, D65): R %.4f, %.4f   G %.4f, %.4f   B %.4f, %.4f\n"
                              "  %s\n  Total measurements: %u\n" RULE "\n",
                           when, base, bd->profile_name, bd->tri[0][0], bd->tri[0][1], bd->tri[1][0], bd->tri[1][1],
                           bd->tri[2][0], bd->tri[2][1], bd->display_text, bd->picks->len);
    for (guint i = 0; i < bd->picks->len; i++) {
        Sample *d = &g_array_index(bd->picks, Sample, i);
        char area[64];
        if (d->radius > 0)
            g_snprintf(area, sizeof area, "r=%d px · mean of %d samples", d->radius, d->n);
        else
            g_strlcpy(area, "single pixel", sizeof area);
        g_string_append_printf(s, "\n  ┌── Measure #%3u ─────────────────────────────────────────────\n"
                                  "  │  Center          x = %d   y = %d\n"
                                  "  │  Sampling        %s\n"
                                  "  │  Bit depth       %d bpc\n",
                               i + 1, d->ix, d->iy, area, d->bits);
        if (d->bits == 16)
            g_string_append_printf(s, "  │  RGB 0–65535    R = %8.2f   G = %8.2f   B = %8.2f\n"
                                      "  │  RGB 0–1        R = %.5f   G = %.5f   B = %.5f\n"
                                      "  │  RGB ≈8 bit     R = %3d   G = %3d   B = %3d\n"
                                      "  │  Hex (≈8 bit)   #%02X%02X%02X\n",
                                   d->rv, d->gv, d->bv, d->rn, d->gn, d->bn, d->r8, d->g8, d->b8, d->r8, d->g8, d->b8);
        else
            g_string_append_printf(s, "  │  RGB 0–255      R = %7.2f   G = %7.2f   B = %7.2f\n"
                                      "  │  RGB 0–1        R = %.4f   G = %.4f   B = %.4f\n"
                                      "  │  Hex            #%02X%02X%02X\n",
                                   d->rv, d->gv, d->bv, d->rn, d->gn, d->bn, d->r8, d->g8, d->b8);
        g_string_append_printf(s, "  │  HSV            H = %6.2f°   S = %.4f   V = %.4f\n"
                                  "  │  CIELAB         L* = %7.3f   a* = %+7.3f   b* = %+7.3f\n"
                                  "  │  CIELCH         L* = %7.3f   C* = %7.3f   H  = %6.2f°\n"
                                  "  │  XYZ (D65)      X  = %.5f   Y  = %.5f   Z  = %.5f\n"
                                  "  └─ CIE xy         x  = %.5f   y  = %.5f\n",
                               d->h, d->s, d->v, d->L, d->a, d->b, d->L, d->C, d->H, d->X, d->Y, d->Z, d->cx, d->cy);
    }
    g_string_append(s, "\n" RULE "\n");
    g_free(base);
    g_free(when);
    g_date_time_unref(now);
    return g_string_free(s, FALSE);
}

static void on_export(GtkButton *b, Board *bd)
{
    if (!bd->picks->len)
        return;
    GDateTime *now = g_date_time_new_now_local();
    char *date = g_date_time_format(now, "%Y%m%d");
    g_date_time_unref(now);
    char *base = NULL, *dir = NULL;
    if (bd->path) {
        char *bn = g_path_get_basename(bd->path), *dot = strrchr(bn, '.');
        if (dot && dot != bn)
            *dot = 0;
        base = bn;
        dir = g_path_get_dirname(bd->path);
    }
    char *name = g_strdup_printf("%s_%s_PixelData.txt", base ? base : "image", date);
    GtkWidget *d = gtk_file_chooser_dialog_new("Export Pixel Data", GTK_WINDOW(bd->win), GTK_FILE_CHOOSER_ACTION_SAVE,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), dir ? dir : g_get_home_dir());
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), name);
    char *path = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d)) : NULL;
    gtk_widget_destroy(d);
    if (path) {
        char *txt = report(bd);
        GError *e = NULL;
        if (g_file_set_contents(path, txt, -1, &e)) {
            char *bn = g_path_get_basename(path), *t = g_strdup_printf("✓  Saved: %s", bn);
            set_markup(bd->file_label, COL_GREEN, FALSE, t);
            if (bd->flash)
                g_source_remove(bd->flash);
            bd->flash = g_timeout_add(3000, unflash, bd);
            g_free(t);
            g_free(bn);
        } else {
            msg(GTK_WINDOW(bd->win), GTK_MESSAGE_ERROR, "Could not save:\n%s", e->message);
            g_error_free(e);
        }
        g_free(txt);
    }
    g_free(path);
    g_free(name);
    g_free(base);
    g_free(dir);
    g_free(date);
}

/* Enter in the radius field applies it, as in the original, instead of pressing a button. */
static gboolean on_key(GtkWidget *w, GdkEventKey *e, Board *bd)
{
    if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) &&
        gtk_window_get_focus(GTK_WINDOW(bd->win)) == bd->radius) {
        gtk_spin_button_update(GTK_SPIN_BUTTON(bd->radius));
        gtk_widget_grab_focus(bd->area);
        return TRUE;
    }
    return FALSE;
}

static void on_size(GtkWidget *w, GdkRectangle *a, Board *bd)
{
    gtk_widget_queue_draw(w);
}

static void on_destroy(GtkWidget *w, Board *bd)
{
    if (bd->flash)
        g_source_remove(bd->flash);
    img_clear(&bd->im);
    if (bd->disp)
        cairo_surface_destroy(bd->disp);
    if (bd->scaled)
        cairo_surface_destroy(bd->scaled);
    g_array_unref(bd->picks);
    g_free(bd->path);
    g_free(bd->profile_name);
    g_free(bd->display_text);
    g_free(bd);
}

static GtkWidget *section(const char *title, GtkWidget *child)
{
    GtkWidget *f = gtk_frame_new(NULL);
    GtkWidget *l = gtk_label_new(NULL);
    char *m = g_markup_printf_escaped("<span foreground=\"%s\" weight=\"bold\" size=\"small\"> %s </span>", COL_ACCENT, title);
    gtk_label_set_markup(GTK_LABEL(l), m);
    g_free(m);
    gtk_frame_set_label_widget(GTK_FRAME(f), l);
    gtk_container_add(GTK_CONTAINER(f), child);
    return f;
}

static GtkWidget *mono_label(const char *text, gboolean dim)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    PangoAttrList *at = pango_attr_list_new();
    pango_attr_list_insert(at, pango_attr_family_new("Consolas"));
    gtk_label_set_attributes(GTK_LABEL(l), at);
    pango_attr_list_unref(at);
    if (dim)
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    return l;
}

void color_board_open(GtkWindow *parent, const char *path, GdkPixbuf *edited)
{
    Board *bd = g_new0(Board, 1);
    bd->picks = g_array_new(FALSE, FALSE, sizeof(Sample));

    bd->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(bd->win), "Color Analysis – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(bd->win), parent);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(bd->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(bd->win), 1280, 780);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    bd->export_btn = gtk_button_new_with_mnemonic("_Export Pixels…");
    gtk_style_context_add_class(gtk_widget_get_style_context(bd->export_btn), "suggested-action");
    gtk_widget_set_tooltip_text(bd->export_btn, "Write the clicked measurements to a text report");
    bd->clear_btn = gtk_button_new_with_mnemonic("C_lear");
    gtk_widget_set_tooltip_text(bd->clear_btn, "Remove the clicked measurements");
    bd->export_count = mono_label("", FALSE);
    bd->radius = gtk_spin_button_new_with_range(0, 50, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(bd->radius), DEFAULT_RADIUS);
    gtk_widget_set_tooltip_text(bd->radius, "Sampling area radius in image pixels (0 = single pixel)");
    bd->sample_count = mono_label("", FALSE);
    gtk_label_set_width_chars(GTK_LABEL(bd->export_count), 18);   /* fixed, so the toolbar does not shift */
    gtk_label_set_width_chars(GTK_LABEL(bd->sample_count), 24);
    bd->file_label = gtk_label_new("No file open");
    gtk_label_set_ellipsize(GTK_LABEL(bd->file_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign(GTK_LABEL(bd->file_label), 0);
    gtk_widget_set_focus_on_click(bd->export_btn, FALSE);
    gtk_widget_set_focus_on_click(bd->clear_btn, FALSE);
    gtk_box_pack_start(GTK_BOX(bar), bd->export_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), bd->clear_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), bd->export_count, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(bar), mono_label("Radius:", TRUE), FALSE, FALSE, 8);
    gtk_box_pack_start(GTK_BOX(bar), bd->radius, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), mono_label("px", TRUE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), bd->sample_count, FALSE, FALSE, 6);
    gtk_box_pack_start(GTK_BOX(bar), bd->file_label, TRUE, TRUE, 6);

    /* left: the image */
    bd->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(bd->area, TRUE);
    gtk_widget_set_vexpand(bd->area, TRUE);
    gtk_widget_add_events(bd->area, GDK_BUTTON_PRESS_MASK | GDK_POINTER_MOTION_MASK | GDK_LEAVE_NOTIFY_MASK);
    gtk_widget_set_can_focus(bd->area, TRUE);
    bd->display_label = mono_label("", FALSE);
    gtk_widget_set_margin_start(bd->display_label, 6);
    gtk_widget_set_margin_top(bd->display_label, 2);
    gtk_widget_set_margin_bottom(bd->display_label, 2);
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(left), bd->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(left), bd->display_label, FALSE, FALSE, 0);

    /* right: swatch, values, profile, gamut and L* */
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(right), 8);
    gtk_widget_set_size_request(right, 380, -1);
    bd->swatch = gtk_drawing_area_new();
    gtk_widget_set_size_request(bd->swatch, -1, 44);
    gtk_box_pack_start(GTK_BOX(right), bd->swatch, FALSE, FALSE, 0);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 6);
    for (int i = 0; i < 8; i++) {
        char *k = g_strdup_printf("%s:", val_keys[i]);
        GtkWidget *kl = mono_label(k, TRUE);
        g_free(k);
        if (i == V_RGB)
            bd->rgb_key = kl;
        bd->val[i] = mono_label("─", FALSE);
        gtk_label_set_selectable(GTK_LABEL(bd->val[i]), TRUE);
        gtk_grid_attach(GTK_GRID(grid), kl, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), bd->val[i], 1, i, 1, 1);
    }
    gtk_box_pack_start(GTK_BOX(right), section("PIXEL VALUES", grid), FALSE, FALSE, 0);

    bd->profile_label = mono_label("sRGB (default)", FALSE);
    gtk_label_set_line_wrap(GTK_LABEL(bd->profile_label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(bd->profile_label), 40);
    gtk_widget_set_margin_start(bd->profile_label, 6);
    gtk_widget_set_margin_top(bd->profile_label, 4);
    gtk_widget_set_margin_bottom(bd->profile_label, 4);
    gtk_box_pack_start(GTK_BOX(right), section("ICC COLOR PROFILE", bd->profile_label), FALSE, FALSE, 0);

    GtkWidget *grow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(grow), 4);
    bd->gamut = gtk_drawing_area_new();
    gtk_widget_set_size_request(bd->gamut, 250, 250);
    gtk_box_pack_start(GTK_BOX(grow), bd->gamut, TRUE, TRUE, 0);
    GtkWidget *lum = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    bd->lumbar = gtk_drawing_area_new();
    gtk_widget_set_size_request(bd->lumbar, 22, -1);
    bd->lum_value = mono_label("─", FALSE);
    gtk_label_set_width_chars(GTK_LABEL(bd->lum_value), 5);
    gtk_box_pack_start(GTK_BOX(lum), mono_label("L*", TRUE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lum), mono_label("100", TRUE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lum), bd->lumbar, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(lum), mono_label("  0", TRUE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lum), bd->lum_value, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(grow), lum, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right), section("GAMUT  CIE 1931 xy", grow), TRUE, TRUE, 0);

    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_pack1(GTK_PANED(paned), left, TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(paned), right, FALSE, FALSE);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), paned, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(bd->win), box);

    g_signal_connect(bd->area, "draw", G_CALLBACK(on_area_draw), bd);
    g_signal_connect(bd->area, "motion-notify-event", G_CALLBACK(on_motion), bd);
    g_signal_connect(bd->area, "leave-notify-event", G_CALLBACK(on_leave), bd);
    g_signal_connect(bd->area, "button-press-event", G_CALLBACK(on_press), bd);
    g_signal_connect(bd->area, "size-allocate", G_CALLBACK(on_size), bd);
    g_signal_connect(bd->swatch, "draw", G_CALLBACK(on_swatch_draw), bd);
    g_signal_connect(bd->gamut, "draw", G_CALLBACK(on_gamut_draw), bd);
    g_signal_connect(bd->lumbar, "draw", G_CALLBACK(on_lumbar_draw), bd);
    g_signal_connect(bd->radius, "value-changed", G_CALLBACK(on_radius), bd);
    g_signal_connect(bd->export_btn, "clicked", G_CALLBACK(on_export), bd);
    g_signal_connect(bd->clear_btn, "clicked", G_CALLBACK(on_clear), bd);
    g_signal_connect(bd->win, "key-press-event", G_CALLBACK(on_key), bd);
    g_signal_connect(bd->win, "destroy", G_CALLBACK(on_destroy), bd);

    gtk_widget_show_all(bd->win);
    gtk_widget_grab_focus(bd->area);
    GdkWindow *aw = gtk_widget_get_window(bd->area);
    GdkCursor *cross = gdk_cursor_new_from_name(gdk_window_get_display(aw), "crosshair");
    gdk_window_set_cursor(aw, cross);
    g_object_unref(cross);
    update_export_ui(bd);

    if (edited) {   /* the viewer's unsaved edit: measure what is on screen */
        img_from_pixbuf(&bd->im, edited);
        bd->path = path ? g_strdup(path) : NULL;
        adopt(bd);
    } else if (path) {
        board_load(bd, path);
    }
}
