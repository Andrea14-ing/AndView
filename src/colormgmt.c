/* colormgmt.c - color management: images with an embedded ICC profile are converted to sRGB
 * for display and editing (LittleCMS, loaded at run time so building needs no lcms2 headers),
 * 16-bit and float TIFF/PNG files from their full-precision values. */
#include "common.h"
#include <png.h>
#include <stdio.h>
#include <string.h>
#include <tiffio.h>
#include <glib/gstdio.h>

/* ---------- LittleCMS, loaded at run time so building needs no lcms2 headers ---------- */

typedef void *(*FnOpenMem)(const void *, guint32);
typedef void *(*FnSrgb)(void);
typedef void *(*FnCreateXf)(void *, guint32, void *, guint32, guint32, guint32);
typedef void (*FnDoXf)(void *, const void *, void *, guint32);
typedef void (*FnFree)(void *);
typedef int (*FnClose)(void *);
typedef int (*FnSaveMem)(void *, void *, guint32 *);
typedef void (*FnSetVersion)(void *, double);
typedef struct { double x, y, Y; } XyY;
typedef void *(*FnCreateRGB)(const XyY *, const XyY *, void *const[3]);
typedef void *(*FnParamCurve)(void *, int, const double *);
typedef void (*FnFreeCurve)(void *);
typedef void *(*FnMLUalloc)(void *, guint32);
typedef int (*FnMLUset)(void *, const char *, const char *, const char *);
typedef int (*FnWriteTag)(void *, guint32, const void *);

static struct {
    gboolean ok;
    FnOpenMem open_mem;
    FnSrgb srgb;
    FnCreateXf create;
    FnDoXf run;
    FnFree delete_xf;
    FnClose close;
    FnSaveMem save_mem;
    FnSetVersion set_version;   /* optional */
    FnSrgb xyz;                 /* cmsCreateXYZProfile */
    FnCreateRGB create_rgb;     /* the rest builds the output profiles; optional */
    FnParamCurve param_curve;
    FnFreeCurve free_curve;
    FnMLUalloc mlu_alloc;
    FnMLUset mlu_set;
    FnFree mlu_free;
    FnWriteTag write_tag;
    GBytes *srgb_icc;           /* the sRGB profile written into saved files */
} lcms;

#define LCMS_TYPE_RGB_8 ((4 << 16) | (3 << 3) | 1)   /* COLORSPACE_SH(PT_RGB)|CHANNELS_SH(3)|BYTES_SH(1) */
#define LCMS_INTENT_RELATIVE_COLORIMETRIC 1

static gpointer lcms_init(gpointer unused)
{
    void *h = lib_open("liblcms2-2.dll");
    if (!h)
        return NULL;
    lcms.open_mem = (FnOpenMem)lib_symbol(h, "cmsOpenProfileFromMem");
    lcms.srgb = (FnSrgb)lib_symbol(h, "cmsCreate_sRGBProfile");
    lcms.create = (FnCreateXf)lib_symbol(h, "cmsCreateTransform");
    lcms.run = (FnDoXf)lib_symbol(h, "cmsDoTransform");
    lcms.delete_xf = (FnFree)lib_symbol(h, "cmsDeleteTransform");
    lcms.close = (FnClose)lib_symbol(h, "cmsCloseProfile");
    lcms.save_mem = (FnSaveMem)lib_symbol(h, "cmsSaveProfileToMem");
    lcms.set_version = (FnSetVersion)lib_symbol(h, "cmsSetProfileVersion");
    lcms.xyz = (FnSrgb)lib_symbol(h, "cmsCreateXYZProfile");
    lcms.create_rgb = (FnCreateRGB)lib_symbol(h, "cmsCreateRGBProfile");
    lcms.param_curve = (FnParamCurve)lib_symbol(h, "cmsBuildParametricToneCurve");
    lcms.free_curve = (FnFreeCurve)lib_symbol(h, "cmsFreeToneCurve");
    lcms.mlu_alloc = (FnMLUalloc)lib_symbol(h, "cmsMLUalloc");
    lcms.mlu_set = (FnMLUset)lib_symbol(h, "cmsMLUsetASCII");
    lcms.mlu_free = (FnFree)lib_symbol(h, "cmsMLUfree");
    lcms.write_tag = (FnWriteTag)lib_symbol(h, "cmsWriteTag");
    lcms.ok = lcms.open_mem && lcms.srgb && lcms.create && lcms.run && lcms.delete_xf && lcms.close && lcms.save_mem;
    if (lcms.ok) {   /* ICC v2: read by every program, old ones included */
        void *p = lcms.srgb();
        guint32 n = 0;
        if (lcms.set_version)
            lcms.set_version(p, 2.1);
        if (p && lcms.save_mem(p, NULL, &n) && n) {
            void *buf = g_malloc(n);
            if (lcms.save_mem(p, buf, &n))
                lcms.srgb_icc = g_bytes_new_take(buf, n);
            else
                g_free(buf);
        }
        if (p)
            lcms.close(p);
    }
    return NULL;
}

/* Images load in several threads at once (viewer preloading, thumbnails): the library is
 * looked up exactly once, and every caller waits for the answer. */
static gboolean lcms_load(void)
{
    static GOnce once = G_ONCE_INIT;
    g_once(&once, lcms_init, NULL);
    return lcms.ok;
}

/* The profile's description: 'desc' (ICC v2, ASCII) or 'mluc' (v4, UTF-16BE). */
char *icc_description(const guchar *d, gsize n)
{
    if (n < 132)
        return NULL;
    guint32 count = GUINT32_FROM_BE(*(const guint32 *)(d + 128));
    for (guint32 i = 0; i < count && 132 + 12 * (i + 1) <= n; i++) {
        const guchar *t = d + 132 + 12 * i;
        guint32 off = GUINT32_FROM_BE(*(const guint32 *)(t + 4)), len = GUINT32_FROM_BE(*(const guint32 *)(t + 8));
        if (memcmp(t, "desc", 4) || off + len > n || len < 12)
            continue;
        const guchar *e = d + off;
        if (!memcmp(e, "desc", 4)) {
            guint32 sl = GUINT32_FROM_BE(*(const guint32 *)(e + 8));
            if (12 + sl <= len && sl > 0)
                return g_strndup((const char *)e + 12, sl);
        } else if (!memcmp(e, "mluc", 4) && len >= 28) {
            guint32 sl = GUINT32_FROM_BE(*(const guint32 *)(e + 20)), so = GUINT32_FROM_BE(*(const guint32 *)(e + 24));
            if (so + sl <= len) {
                GString *s = g_string_new(NULL);
                for (guint32 k = 0; k + 1 < sl; k += 2)
                    g_string_append_unichar(s, (e[so + k] << 8) | e[so + k + 1]);
                return g_string_free(s, FALSE);
            }
        }
    }
    return NULL;
}

/* 16-bit values from n-channel rows (1 gray, 2 gray+alpha, 3 RGB, 4 RGBA); alpha over white */
static void put16(guint16 *dst, const double *src, int n)
{
    double r = src[0], g = n >= 3 ? src[1] : src[0], b = n >= 3 ? src[2] : src[0];
    if (n == 2 || n == 4) {
        double a = src[n - 1] / 65535.0;
        r = r * a + 65535.0 * (1 - a), g = g * a + 65535.0 * (1 - a), b = b * a + 65535.0 * (1 - a);
    }
    dst[0] = (guint16)r, dst[1] = (guint16)g, dst[2] = (guint16)b;
}

/* TIFFOpen() takes only names in the system code page */
static TIFF *tiff_open(const char *path)
{
    gunichar2 *w = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    TIFF *t = w ? TIFFOpenW((const wchar_t *)w, "r") : NULL;
    g_free(w);
    return t;
}

static gboolean load_tiff16(HiDepth *im, const char *path)
{
    TIFFSetWarningHandler(NULL);
    TIFF *t = tiff_open(path);
    if (!t)
        return FALSE;
    guint32 w = 0, h = 0;
    guint16 bps = 8, spp = 1, fmt = SAMPLEFORMAT_UINT, planar = PLANARCONFIG_CONTIG;
    TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(t, TIFFTAG_IMAGELENGTH, &h);
    TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLEFORMAT, &fmt);
    TIFFGetFieldDefaulted(t, TIFFTAG_PLANARCONFIG, &planar);
    gboolean is16 = bps == 16 && fmt == SAMPLEFORMAT_UINT, isf = fmt == SAMPLEFORMAT_IEEEFP && (bps == 32 || bps == 64);
    if (!(is16 || isf) || planar != PLANARCONFIG_CONTIG || spp < 1 || spp > 4 || !w || !h) {
        TIFFClose(t);
        return FALSE;   /* 8-bit TIFFs go through the normal loader, as in the original */
    }
    double *row = g_new(double, (gsize)w * spp);
    tdata_t buf = _TIFFmalloc(TIFFScanlineSize(t));
    double *all = isf ? g_new(double, (gsize)w * h * spp) : NULL;
    double mn = G_MAXDOUBLE, mx = -G_MAXDOUBLE;
    im->v16 = g_new(guint16, (gsize)w * h * 3);
    gboolean ok = TRUE;
    for (guint32 y = 0; y < h && ok; y++) {
        if (TIFFReadScanline(t, buf, y, 0) < 0) {
            ok = FALSE;
            break;
        }
        for (gsize i = 0; i < (gsize)w * spp; i++)
            row[i] = is16 ? ((guint16 *)buf)[i] : bps == 32 ? ((float *)buf)[i] : ((double *)buf)[i];
        if (isf) {
            memcpy(all + (gsize)y * w * spp, row, sizeof(double) * w * spp);
            for (gsize i = 0; i < (gsize)w * spp; i++)
                mn = MIN(mn, row[i]), mx = MAX(mx, row[i]);
        } else {
            for (guint32 x = 0; x < w; x++)
                put16(im->v16 + ((gsize)y * w + x) * 3, row + (gsize)x * spp, spp);
        }
    }
    if (ok && isf) {   /* floats: 0-1 data scaled to 16 bit, anything else stretched to the full range */
        for (gsize p = 0; p < (gsize)w * h; p++) {
            double s[4];
            for (int c = 0; c < spp; c++) {
                double v = all[p * spp + c];
                s[c] = mx <= 1.0 ? v * 65535.0 : (mx > mn ? (v - mn) / (mx - mn) * 65535.0 : 0);
                s[c] = CLAMP(s[c], 0, 65535);
            }
            put16(im->v16 + p * 3, s, spp);
        }
    }
    guint32 icclen = 0;
    void *icc = NULL;
    if (ok && TIFFGetField(t, TIFFTAG_ICCPROFILE, &icclen, &icc) && icc && icclen) {
        im->icc = g_memdup2(icc, icclen);
        im->icc_len = icclen;
    }
    guint16 orient = 0;
    if (TIFFGetField(t, TIFFTAG_ORIENTATION, &orient))
        im->orientation = orient;
    _TIFFfree(buf);
    g_free(row);
    g_free(all);
    TIFFClose(t);
    if (!ok) {
        g_clear_pointer(&im->v16, g_free);
        return FALSE;
    }
    im->w = w, im->h = h;
    im->mode = g_strdup_printf("%s;%s", spp >= 3 ? (spp == 4 ? "RGBA" : "RGB") : (spp == 2 ? "LA" : "L"),
                               isf ? "F" : "16");
    return TRUE;
}

static gboolean load_png16(HiDepth *im, const char *path)
{
    FILE *f = g_fopen(path, "rb");
    if (!f)
        return FALSE;
    png_structp p = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = p ? png_create_info_struct(p) : NULL;
    png_bytep *volatile rows = NULL;
    volatile gboolean ok = FALSE;
    if (!info || setjmp(png_jmpbuf(p)))
        goto done;
    png_init_io(p, f);
    png_read_info(p, info);
    if (png_get_bit_depth(p, info) != 16)
        goto done;   /* 8-bit PNGs go through the normal loader */
    int ct = png_get_color_type(p, info);
    if (ct == PNG_COLOR_TYPE_PALETTE)
        goto done;
#if G_BYTE_ORDER == G_LITTLE_ENDIAN
    png_set_swap(p);   /* PNG stores 16-bit samples big-endian */
#endif
    png_read_update_info(p, info);
    guint32 w = png_get_image_width(p, info), h = png_get_image_height(p, info);
    int spp = png_get_channels(p, info);
    rows = g_new0(png_bytep, h);
    for (guint32 y = 0; y < h; y++)
        rows[y] = g_malloc(png_get_rowbytes(p, info));
    png_read_image(p, rows);
    im->v16 = g_new(guint16, (gsize)w * h * 3);
    double s[4];
    for (guint32 y = 0; y < h; y++)
        for (guint32 x = 0; x < w; x++) {
            for (int c = 0; c < spp; c++)
                s[c] = ((guint16 *)rows[y])[(gsize)x * spp + c];
            put16(im->v16 + ((gsize)y * w + x) * 3, s, spp);
        }
    png_charp name;
    int comp;
    png_bytep prof;
    png_uint_32 plen;
    if (png_get_iCCP(p, info, &name, &comp, &prof, &plen) && plen) {
        im->icc = g_memdup2(prof, plen);
        im->icc_len = plen;
    }
    im->w = w, im->h = h;
    im->mode = g_strdup(spp >= 3 ? (spp == 4 ? "RGBA;16" : "RGB;16") : (spp == 2 ? "LA;16" : "I;16"));
    ok = TRUE;
done:
    if (rows) {
        for (guint32 y = 0; y < png_get_image_height(p, info); y++)
            g_free(rows[y]);
        g_free(rows);
    }
    png_destroy_read_struct(&p, info ? &info : NULL, NULL);
    fclose(f);
    return ok;
}


#define LCMS_TYPE_RGBA_8 ((4 << 16) | (1 << 7) | (3 << 3) | 1)
#define LCMS_TYPE_RGB_16 ((4 << 16) | (3 << 3) | 2)
#define LCMS_FLAGS_NOCACHE 0x0040   /* no single-pixel cache: one transform can serve several threads */

gboolean cms_available(void)
{
    return lcms_load();
}

/* sRGB needs no conversion: most camera and web images carry this profile. Linear sRGB and
 * scRGB carry the name too but encode very differently, so they are converted. */
gboolean icc_is_srgb(const guchar *icc, gsize len)
{
    char *d = icc_description(icc, len);
    char *low = d ? g_ascii_strdown(d, -1) : NULL;
    gboolean srgb = d && (strstr(d, "sRGB") || strstr(d, "61966-2")) && !strstr(low, "linear") &&
                    !strstr(low, "scrgb") && !strstr(low, "lin ") && !strstr(low, "g10");
    g_free(low);
    g_free(d);
    return srgb;
}

typedef struct { void *xf; guchar *px; const guint16 *src; int w, rs, nc; } XfJob;

static void xf_rows(int y0, int y1, gpointer data)
{
    XfJob *j = data;
    for (int y = y0; y < y1; y++) {
        guchar *row = j->px + (gsize)y * j->rs;
        if (j->src)
            lcms.run(j->xf, j->src + (gsize)y * j->w * 3, row, j->w);
        else
            lcms.run(j->xf, row, row, j->w);
    }
}

typedef struct { XfJob *job; int y0, y1; } XfPart;

static gpointer xf_thread(gpointer p)
{
    XfPart *t = p;
    xf_rows(t->y0, t->y1, t->job);
    return NULL;
}

static void xf_parallel(XfJob *j, int h)
{
    int nt = CLAMP((int)g_get_num_processors(), 1, 16);
    nt = MIN(nt, MAX(1, h / 64));
    GThread *th[16];
    XfPart parts[16];
    for (int i = 0; i < nt; i++) {
        parts[i] = (XfPart){j, (int)((gint64)h * i / nt), (int)((gint64)h * (i + 1) / nt)};
        th[i] = nt > 1 ? g_thread_new("cms", xf_thread, &parts[i]) : NULL;
    }
    if (nt == 1)
        xf_rows(0, h, j);
    for (int i = 0; i < nt && nt > 1; i++)
        g_thread_join(th[i]);
}

/* Creates the profile -> sRGB transform (to_icc: sRGB -> profile), or NULL. Both go through
 * the ICC connection space (CIE XYZ / Lab) inside LittleCMS. */
static void *xf_dir(const guchar *icc, gsize len, guint32 in_type, guint32 out_type, gboolean to_icc)
{
    if (!icc || !len || !lcms_load())
        return NULL;
    void *in = lcms.open_mem(icc, (guint32)len), *out = lcms.srgb();
    if (to_icc) {
        void *t = in;
        in = out, out = t;
    }
    void *xf = in && out ? lcms.create(in, in_type, out, out_type, LCMS_INTENT_RELATIVE_COLORIMETRIC,
                                       LCMS_FLAGS_NOCACHE) : NULL;
    if (in)
        lcms.close(in);
    if (out)
        lcms.close(out);
    return xf;
}

static void *xf_new(const guchar *icc, gsize len, guint32 in_type, guint32 out_type)
{
    return xf_dir(icc, len, in_type, out_type, FALSE);
}

/* Converts 8-bit RGB(A) pixels in place from the ICC profile to sRGB; alpha is left alone. */
gboolean icc_to_srgb8(const guchar *icc, gsize len, GdkPixbuf *pb)
{
    int nc = gdk_pixbuf_get_n_channels(pb);
    void *xf = xf_new(icc, len, nc == 4 ? LCMS_TYPE_RGBA_8 : LCMS_TYPE_RGB_8, nc == 4 ? LCMS_TYPE_RGBA_8 : LCMS_TYPE_RGB_8);
    if (!xf)
        return FALSE;
    XfJob j = {xf, gdk_pixbuf_get_pixels(pb), NULL, gdk_pixbuf_get_width(pb), gdk_pixbuf_get_rowstride(pb), nc};
    xf_parallel(&j, gdk_pixbuf_get_height(pb));
    lcms.delete_xf(xf);
    return TRUE;
}

/* Converts 8-bit RGB(A) sRGB pixels in place to the ICC profile, for saving. */
gboolean srgb_to_icc8(const guchar *icc, gsize len, GdkPixbuf *pb)
{
    int nc = gdk_pixbuf_get_n_channels(pb);
    guint32 t = nc == 4 ? LCMS_TYPE_RGBA_8 : LCMS_TYPE_RGB_8;
    void *xf = xf_dir(icc, len, t, t, TRUE);
    if (!xf)
        return FALSE;
    XfJob j = {xf, gdk_pixbuf_get_pixels(pb), NULL, gdk_pixbuf_get_width(pb), gdk_pixbuf_get_rowstride(pb), nc};
    xf_parallel(&j, gdk_pixbuf_get_height(pb));
    lcms.delete_xf(xf);
    return TRUE;
}

/* ---------- output color spaces ---------- */

/* From their standard definitions: white point, primaries (CIE xy) and the tone curve as an ICC
 * parametric curve of type 4: Y = (aX + b)^g for X >= d, else cX. */
static const struct {
    const char *name;
    double wx, wy, rx, ry, gx, gy, bx, by;
    double g, a, b, c, d;
} spaces[] = {
    [OUT_SRGB] = {"sRGB", 0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045},
    [OUT_P3] = {"Display P3", 0.3127, 0.3290, 0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045},
    [OUT_ADOBE] = {"Adobe RGB (1998)", 0.3127, 0.3290, 0.64, 0.33, 0.21, 0.71, 0.15, 0.06, 563.0 / 256, 1, 0, 0, 0},
    [OUT_PROPHOTO] = {"ProPhoto RGB", 0.3457, 0.3585, 0.7347, 0.2653, 0.1596, 0.8404, 0.0366, 0.0001, 1.8, 1, 0, 1 / 16.0, 1 / 32.0},
    [OUT_REC2020] = {"Rec. 2020", 0.3127, 0.3290, 0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 1 / 0.45, 1 / 1.0993, 0.0993 / 1.0993, 1 / 4.5, 0.08145},
};

const char *out_space_name(int i)
{
    return i > OUT_ORIGINAL && i < OUT_COUNT ? spaces[i].name : "Original";
}

/* An output profile built by LittleCMS (cached), NULL if it cannot be made. */
static GBytes *space_icc(int i)
{
    static GBytes *cache[OUT_COUNT];
    static GMutex lock;
    if (i == OUT_SRGB)
        return lcms.srgb_icc;
    if (!lcms.create_rgb || !lcms.param_curve || !lcms.free_curve)
        return NULL;
    g_mutex_lock(&lock);
    if (!cache[i]) {
        double par[5] = {spaces[i].g, spaces[i].a, spaces[i].b, spaces[i].c, spaces[i].d};
        void *curve = lcms.param_curve(NULL, 4, par);
        void *const trc[3] = {curve, curve, curve};
        XyY w = {spaces[i].wx, spaces[i].wy, 1.0};
        XyY prim[3] = {{spaces[i].rx, spaces[i].ry, 1.0}, {spaces[i].gx, spaces[i].gy, 1.0}, {spaces[i].bx, spaces[i].by, 1.0}};
        void *h = curve ? lcms.create_rgb(&w, prim, trc) : NULL;
        if (h) {
            if (lcms.mlu_alloc && lcms.mlu_set && lcms.mlu_free && lcms.write_tag) {
                void *mlu = lcms.mlu_alloc(NULL, 1);
                if (mlu && lcms.mlu_set(mlu, "en", "US", spaces[i].name))
                    lcms.write_tag(h, 0x64657363 /* 'desc' */, mlu);
                if (mlu)
                    lcms.mlu_free(mlu);
            }
            if (lcms.set_version)
                lcms.set_version(h, 2.1);
            guint32 n = 0;
            if (lcms.save_mem(h, NULL, &n) && n) {
                void *buf = g_malloc(n);
                if (lcms.save_mem(h, buf, &n))
                    cache[i] = g_bytes_new_take(buf, n);
                else
                    g_free(buf);
            }
            lcms.close(h);
        }
        if (curve)
            lcms.free_curve(curve);
    }
    g_mutex_unlock(&lock);
    return cache[i];
}

/* The profile a saved file gets (new buffer, NULL without LittleCMS). space OUT_ORIGINAL: the
 * profile of the source file when it has an RGB one other than sRGB, otherwise sRGB; any other
 * value: that color space. *convert is TRUE when the sRGB working pixels must be converted. */
guchar *output_profile(const char *source, int space, gsize *len, gboolean *convert)
{
    *len = 0;
    *convert = FALSE;
    if (!lcms_load() || !lcms.srgb_icc)
        return NULL;
    if (space > OUT_SRGB && space < OUT_COUNT) {
        GBytes *b = space_icc(space);
        if (b) {
            gsize n;
            const void *d = g_bytes_get_data(b, &n);
            *len = n;
            *convert = TRUE;
            return g_memdup2(d, n);
        }
        space = OUT_SRGB;   /* cannot be built: sRGB */
    }
    if (space == OUT_SRGB)
        source = NULL;
    gsize n = 0;
    guchar *icc = source ? icc_from_file(source, &n) : NULL;
    if (icc && n >= 128 && !memcmp(icc + 16, "RGB ", 4) && !icc_is_srgb(icc, n)) {
        void *xf = xf_dir(icc, n, LCMS_TYPE_RGB_8, LCMS_TYPE_RGB_8, TRUE);
        if (xf) {   /* usable as an output profile */
            lcms.delete_xf(xf);
            *len = n;
            *convert = TRUE;
            return icc;
        }
    }
    g_free(icc);
    gsize sl;
    const void *sd = g_bytes_get_data(lcms.srgb_icc, &sl);
    *len = sl;
    return g_memdup2(sd, sl);
}

/* 16-bit RGB values in the ICC profile -> a new 8-bit sRGB pixbuf, or NULL. */
GdkPixbuf *icc_to_srgb16(const guchar *icc, gsize len, const guint16 *v16, int w, int h)
{
    void *xf = xf_new(icc, len, LCMS_TYPE_RGB_16, LCMS_TYPE_RGB_8);
    if (!xf)
        return NULL;
    GdkPixbuf *pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
    XfJob j = {xf, gdk_pixbuf_get_pixels(pb), v16, w, gdk_pixbuf_get_rowstride(pb), 3};
    xf_parallel(&j, h);
    lcms.delete_xf(xf);
    return pb;
}

/* The ICC profile embedded in a JPEG (APP2 chunks, in sequence order), PNG (iCCP), TIFF or WebP (ICCP). */
guchar *icc_from_file(const char *path, gsize *len)
{
    *len = 0;
    FILE *f = g_fopen(path, "rb");
    if (!f)
        return NULL;
    guchar sig[8] = {0};
    size_t n = fread(sig, 1, 8, f);
    guchar *icc = NULL;
    if (n >= 3 && sig[0] == 0xFF && sig[1] == 0xD8) {
        GByteArray *chunk[256] = {NULL};
        int count = 0;
        fseek(f, 2, SEEK_SET);
        for (;;) {
            int c = fgetc(f);
            if (c != 0xFF)
                break;
            int m;
            while ((m = fgetc(f)) == 0xFF)
                ;
            if (m == EOF || m == 0xDA || m == 0xD9)
                break;
            int hi = fgetc(f), lo = fgetc(f);
            if (lo == EOF)
                break;
            int sl = (hi << 8 | lo) - 2;
            if (sl < 0)
                break;
            guchar *seg = g_malloc(sl + 1);
            if (fread(seg, 1, sl, f) != (size_t)sl) {
                g_free(seg);
                break;
            }
            if (m == 0xE2 && sl > 14 && !memcmp(seg, "ICC_PROFILE", 12) && !chunk[seg[12]]) {
                chunk[seg[12]] = g_byte_array_new();
                g_byte_array_append(chunk[seg[12]], seg + 14, sl - 14);
                count = seg[13];
            }
            g_free(seg);
        }
        GByteArray *all = g_byte_array_new();
        gboolean complete = count > 0;
        for (int i = 1; i <= count; i++)
            if (chunk[i])
                g_byte_array_append(all, chunk[i]->data, chunk[i]->len);
            else
                complete = FALSE;
        for (int i = 0; i < 256; i++)
            if (chunk[i])
                g_byte_array_unref(chunk[i]);
        if (complete && all->len) {
            *len = all->len;
            icc = g_byte_array_free(all, FALSE);
        } else {
            g_byte_array_unref(all);
        }
    } else if (n == 8 && !png_sig_cmp(sig, 0, 8)) {
        rewind(f);
        png_structp p = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
        png_infop info = p ? png_create_info_struct(p) : NULL;
        if (info && !setjmp(png_jmpbuf(p))) {
            png_init_io(p, f);
            png_read_info(p, info);
            png_charp name;
            int comp;
            png_bytep prof;
            png_uint_32 plen;
            if (png_get_iCCP(p, info, &name, &comp, &prof, &plen) && plen) {
                icc = g_memdup2(prof, plen);
                *len = plen;
            }
        }
        png_destroy_read_struct(&p, info ? &info : NULL, NULL);
    } else if (n == 8 && !memcmp(sig, "RIFF", 4)) {   /* WebP: the ICCP chunk */
        guchar h[8];
        if (fread(h, 1, 4, f) == 4 && !memcmp(h, "WEBP", 4))
            while (fread(h, 1, 8, f) == 8) {
                guint32 sz = h[4] | h[5] << 8 | h[6] << 16 | (guint32)h[7] << 24;
                if (!memcmp(h, "ICCP", 4)) {
                    icc = g_malloc(sz ? sz : 1);
                    if (sz && fread(icc, 1, sz, f) == sz)
                        *len = sz;
                    else
                        g_clear_pointer(&icc, g_free);
                    break;
                }
                if (!memcmp(h, "VP8 ", 4) || !memcmp(h, "VP8L", 4) || fseek(f, sz + (sz & 1), SEEK_CUR))
                    break;   /* the image data comes after any ICCP chunk */
            }
    } else if (n >= 4 && (!memcmp(sig, "II*\0", 4) || !memcmp(sig, "MM\0*", 4))) {
        fclose(f);
        f = NULL;
        TIFFSetWarningHandler(NULL);
        TIFFSetErrorHandler(NULL);
        TIFF *t = tiff_open(path);
        guint32 l = 0;
        void *d = NULL;
        if (t && TIFFGetField(t, TIFFTAG_ICCPROFILE, &l, &d) && d && l) {
            icc = g_memdup2(d, l);
            *len = l;
        }
        if (t)
            TIFFClose(t);
    }
    if (f)
        fclose(f);
    return icc;
}

/* Converts a freshly loaded pixbuf in place when the file carries a profile other than sRGB.
 * The loader's "icc-profile" option is used when present, otherwise the file is read. */
gboolean color_manage(GdkPixbuf *pb, const char *path)
{
    gsize len = 0;
    guchar *icc = NULL;
    const char *b64 = gdk_pixbuf_get_option(pb, "icc-profile");
    if (b64)
        icc = g_base64_decode(b64, &len);
    else if (path)
        icc = icc_from_file(path, &len);
    gboolean done = icc && !icc_is_srgb(icc, len) && icc_to_srgb8(icc, len, pb);
    g_free(icc);
    return done;
}

/* What the info overlay says about the file's color profile and what was done with it. */
char *icc_profile_label(const char *path)
{
    gsize len = 0;
    guchar *icc = icc_from_file(path, &len);
    if (!icc)
        return g_strdup("none (sRGB assumed)");
    char *d = icc_description(icc, len);
    const char *name = d && *d ? d : "embedded, unnamed";
    char *r = icc_is_srgb(icc, len) ? g_strdup(name)
            : cms_available() ? g_strdup_printf("%s, shown converted to sRGB", name)
                              : g_strdup_printf("%s, not converted (LittleCMS missing)", name);
    g_free(d);
    g_free(icc);
    return r;
}

static gboolean has_ext(const char *path, const char *a, const char *b)
{
    const char *dot = strrchr(path, '.');
    return dot && (!g_ascii_strcasecmp(dot + 1, a) || (b && !g_ascii_strcasecmp(dot + 1, b)));
}

/* 16-bit or float TIFF / 16-bit PNG: full-precision values and profile; FALSE for 8-bit files. */
gboolean hidepth_load(const char *path, HiDepth *hd)
{
    memset(hd, 0, sizeof *hd);
    return (has_ext(path, "tif", "tiff") && load_tiff16(hd, path)) || (has_ext(path, "png", NULL) && load_png16(hd, path));
}

void hidepth_clear(HiDepth *hd)
{
    g_free(hd->v16);
    g_free(hd->icc);
    g_free(hd->mode);
    memset(hd, 0, sizeof *hd);
}

/* ---------- colorimetry for the Color Analysis board ---------- */

#define LCMS_TYPE_RGB_DBL ((1 << 22) | (4 << 16) | (3 << 3))
#define LCMS_TYPE_XYZ_DBL ((1 << 22) | (9 << 16) | (3 << 3))

/* A transform from the profile's RGB (0..1 doubles) to CIE XYZ, or NULL. */
void *icc_xyz_new(const guchar *icc, gsize len)
{
    if (!icc || !len || !lcms_load() || !lcms.xyz)
        return NULL;
    void *in = lcms.open_mem(icc, (guint32)len), *out = lcms.xyz();
    void *xf = in && out ? lcms.create(in, LCMS_TYPE_RGB_DBL, out, LCMS_TYPE_XYZ_DBL, LCMS_INTENT_RELATIVE_COLORIMETRIC,
                                       LCMS_FLAGS_NOCACHE) : NULL;
    if (in)
        lcms.close(in);
    if (out)
        lcms.close(out);
    return xf;
}

/* n RGB triplets (0..1, in the profile's space) to XYZ relative to D65 (white Y = 1): the ICC
 * connection space is D50, so the result is adapted with the Bradford transform, which maps
 * the profile's white to the D65 white the board's CIELAB uses. */
void icc_xyz_run(void *xf, const double *rgb, double *xyz, int n)
{
    static const double M[3][3] = {
        {0.9555766, -0.0230393, 0.0631636},
        {-0.0282895, 1.0099416, 0.0210077},
        {0.0122982, -0.0204830, 1.3299098},
    };
    lcms.run(xf, rgb, xyz, (guint32)n);
    for (int i = 0; i < n; i++) {
        double *p = xyz + 3 * i, X = p[0], Y = p[1], Z = p[2];
        for (int r = 0; r < 3; r++)
            p[r] = M[r][0] * X + M[r][1] * Y + M[r][2] * Z;
    }
}

void icc_xyz_free(void *xf)
{
    if (xf)
        lcms.delete_xf(xf);
}
