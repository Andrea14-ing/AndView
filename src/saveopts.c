/* saveopts.c - output formats, encoder options (JPEG through libjpeg for chroma subsampling,
 * progressive and Huffman optimization) and the format/options panel used by Save As and
 * Batch Convert. */
#include "common.h"
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <glib/gstdio.h>
#include <jpeglib.h>

const SaveFormat save_formats[] = {
    {"JPEG (.jpg)", "jpeg", "jpg"}, {"PNG (.png)", "png", "png"}, {"TIFF (.tif)", "tiff", "tif"},
    {"WebP (.webp)", "webp", "webp"}, {"BMP (.bmp)", "bmp", "bmp"}, {"ICO icon (.ico, max 256 px)", "ico", "ico"},
};
const int n_save_formats = G_N_ELEMENTS(save_formats);

static const char *subsampling_names[] = {"4:4:4 (best color, larger)", "4:2:2", "4:2:0 (smallest, standard)"};
static const struct { const char *name; const char *code; } tiff_comps[] = {
    {"None", "1"}, {"LZW (lossless)", "5"}, {"Deflate / ZIP (lossless)", "8"}, {"PackBits (lossless)", "32773"},
    {"JPEG (lossy)", "7"},
};
static const char *webp_presets[] = {"default", "photo", "picture", "drawing", "icon", "text"};

void save_opts_defaults(SaveOpts *o)
{
    o->quality = 90;
    o->subsampling = 2;
    o->progressive = FALSE;
    o->png_level = 6;
    o->tiff_comp = 1;
    o->webp_quality = 85;
    o->webp_preset = 1;
    o->out_space = OUT_ORIGINAL;
}

void save_opts_current(SaveOpts *o)
{
    *o = settings.save;
    o->quality = settings.jpeg_quality;
    o->out_space = OUT_ORIGINAL;
}

void save_opts_remember(const SaveOpts *o)
{
    settings.save = *o;
    settings.jpeg_quality = o->quality;
    settings_save();
}

const char *save_type_for_path(const char *path)
{
    static const char *map[][2] = {
        {"jpg", "jpeg"}, {"jpeg", "jpeg"}, {"jpe", "jpeg"}, {"png", "png"}, {"bmp", "bmp"},
        {"tif", "tiff"}, {"tiff", "tiff"}, {"ico", "ico"}, {"webp", "webp"}, {"avif", "avif"},
    };
    const char *dot = path_dot(path);
    if (!dot)
        return NULL;
    for (gsize i = 0; i < G_N_ELEMENTS(map); i++)
        if (!g_ascii_strcasecmp(dot + 1, map[i][0]))
            return map[i][1];
    return NULL;
}

const SaveFormat *save_format_for_type(const char *type)
{
    for (int i = 0; type && i < n_save_formats; i++)
        if (!strcmp(save_formats[i].type, type))
            return &save_formats[i];
    return NULL;
}

char *save_path_with_ext(const char *path, const SaveFormat *f)
{
    const char *t = save_type_for_path(path);
    if (t && !strcmp(t, f->type))
        return g_strdup(path);
    const char *dot = strrchr(path, '.');
    gsize keep = t && dot ? (gsize)(dot - path) : strlen(path);
    return g_strdup_printf("%.*s.%s", (int)keep, path, f->ext);
}

/* ---------- JPEG through libjpeg ---------- */

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
    char msg[JMSG_LENGTH_MAX];
} JErr;

static void jerr_exit(j_common_ptr c)
{
    JErr *e = (JErr *)c->err;
    c->err->format_message(c, e->msg);
    longjmp(e->jb, 1);
}

static void jwarn_quiet(j_common_ptr c)
{
}

/* The quality a JPEG was saved with, 1..100, from its quantization tables: the IJG quality
 * whose standard tables are closest. Cameras and other programs use their own tables, so for
 * them it is the nearest equivalent. 0 if the file is not a readable JPEG. */
int jpeg_file_quality(const char *path)
{
    static const guint8 luma[64] = {
        16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56,
        14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
        49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
    static const guint8 chroma[64] = {
        17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99,
        47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
    if (!path)
        return 0;
    FILE *f = g_fopen(path, "rb");
    if (!f)
        return 0;
    struct jpeg_decompress_struct di;
    JErr je;
    di.err = jpeg_std_error(&je.pub);
    je.pub.error_exit = jerr_exit;
    je.pub.output_message = jwarn_quiet;   /* only the header is read: "premature end" is expected */
    if (setjmp(je.jb)) {
        jpeg_destroy_decompress(&di);
        fclose(f);
        return 0;
    }
    jpeg_create_decompress(&di);
    jpeg_stdio_src(&di, f);
    jpeg_read_header(&di, TRUE);
    int best = 0;
    long best_err = G_MAXLONG;
    const JQUANT_TBL *t0 = di.quant_tbl_ptrs[0], *t1 = di.quant_tbl_ptrs[1];
    for (int q = 1; t0 && q <= 100; q++) {
        long scale = q < 50 ? 5000 / q : 200 - 2 * q, e = 0;
        for (int i = 0; i < 64; i++) {   /* both in natural order */
            e += labs((long)t0->quantval[i] - CLAMP((luma[i] * scale + 50) / 100, 1, 255));
            if (t1)
                e += labs((long)t1->quantval[i] - CLAMP((chroma[i] * scale + 50) / 100, 1, 255));
        }
        if (e <= best_err)   /* ties: the higher quality */
            best_err = e, best = q;
    }
    jpeg_destroy_decompress(&di);
    fclose(f);
    return best;
}

int jpeg_quality_for(const char *src)
{
    int q = src && save_type_for_path(src) && !strcmp(save_type_for_path(src), "jpeg") ? jpeg_file_quality(src) : 0;
    return q ? q : settings.jpeg_quality;
}

/* pb must be 8-bit RGB without alpha */
static gboolean jpeg_write(GdkPixbuf *pb, const char *path, const SaveOpts *o, const guchar *icc, gsize icc_len,
                           GError **err)
{
    static const int hs[] = {1, 2, 2}, vs[] = {1, 1, 2};
    FILE *f = g_fopen(path, "wb");
    if (!f) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Cannot write %s: %s", path,
                    g_strerror(errno));
        return FALSE;
    }
    struct jpeg_compress_struct ci;
    JErr je;
    ci.err = jpeg_std_error(&je.pub);
    je.pub.error_exit = jerr_exit;
    if (setjmp(je.jb)) {
        jpeg_destroy_compress(&ci);
        fclose(f);
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_FAILED, "JPEG encoder: %s", je.msg);
        return FALSE;
    }
    jpeg_create_compress(&ci);
    jpeg_stdio_dest(&ci, f);
    ci.image_width = gdk_pixbuf_get_width(pb);
    ci.image_height = gdk_pixbuf_get_height(pb);
    ci.input_components = 3;
    ci.in_color_space = JCS_RGB;
    jpeg_set_defaults(&ci);
    jpeg_set_quality(&ci, CLAMP(o->quality, 1, 100), TRUE);
    int s = CLAMP(o->subsampling, 0, 2);
    ci.comp_info[0].h_samp_factor = hs[s];
    ci.comp_info[0].v_samp_factor = vs[s];
    for (int c = 1; c < 3; c++)
        ci.comp_info[c].h_samp_factor = ci.comp_info[c].v_samp_factor = 1;
    ci.optimize_coding = TRUE;   /* Huffman tables fitted to the image: smaller file, identical pixels */
    if (o->progressive)
        jpeg_simple_progression(&ci);
    jpeg_start_compress(&ci, TRUE);
    if (icc)
        jpeg_write_icc_profile(&ci, icc, (unsigned int)icc_len);
    const guchar *px = gdk_pixbuf_read_pixels(pb);
    int rs = gdk_pixbuf_get_rowstride(pb);
    while (ci.next_scanline < ci.image_height) {
        JSAMPROW row = (JSAMPROW)(px + (gsize)ci.next_scanline * rs);
        jpeg_write_scanlines(&ci, &row, 1);
    }
    jpeg_finish_compress(&ci);
    jpeg_destroy_compress(&ci);
    if (fclose(f) != 0) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Cannot write %s: %s", path,
                    g_strerror(errno));
        return FALSE;
    }
    return TRUE;
}

/* ---------- saving ---------- */

static void put_le(guchar *p, guint32 v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (v >> (8 * i)) & 0xFF;
}

/* The WebP writer of gdk-pixbuf drops the profile, so it is added here: an ICCP chunk after the
 * VP8X header, which is created (with the canvas size) when the file is a simple VP8/VP8L one. */
static gboolean webp_add_icc(const char *path, const guchar *icc, gsize icc_len, int w, int h, gboolean alpha,
                             GError **err)
{
    gchar *d;
    gsize n;
    if (!g_file_get_contents(path, &d, &n, err))
        return FALSE;
    if (n < 20 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WEBP", 4)) {
        g_free(d);
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Unexpected WebP file layout");
        return FALSE;
    }
    GByteArray *o = g_byte_array_sized_new(n + icc_len + 40);
    g_byte_array_append(o, (guchar *)d, 12);
    gsize rest = 12;
    guchar hdr[8], vp8x[10] = {0};
    if (!memcmp(d + 12, "VP8X", 4)) {
        guint32 sz = (guchar)d[16] | (guchar)d[17] << 8 | (guchar)d[18] << 16 | (guint32)(guchar)d[19] << 24;
        g_byte_array_append(o, (guchar *)d + 12, 8 + sz + (sz & 1));
        o->data[20] |= 0x20;   /* ICC flag */
        rest = 12 + 8 + sz + (sz & 1);
    } else {
        vp8x[0] = 0x20 | (alpha ? 0x10 : 0);
        put_le(vp8x + 4, w - 1, 3);
        put_le(vp8x + 7, h - 1, 3);
        memcpy(hdr, "VP8X", 4);
        put_le(hdr + 4, 10, 4);
        g_byte_array_append(o, hdr, 8);
        g_byte_array_append(o, vp8x, 10);
    }
    memcpy(hdr, "ICCP", 4);
    put_le(hdr + 4, (guint32)icc_len, 4);
    g_byte_array_append(o, hdr, 8);
    g_byte_array_append(o, icc, icc_len);
    if (icc_len & 1)
        g_byte_array_append(o, (const guchar *)"", 1);
    g_byte_array_append(o, (guchar *)d + rest, n - rest);
    put_le(o->data + 4, o->len - 8, 4);
    gboolean ok = g_file_set_contents(path, (gchar *)o->data, o->len, err);
    g_byte_array_unref(o);
    g_free(d);
    return ok;
}

/* Formats whose files can carry an ICC profile (the others are written as plain sRGB). */
static gboolean takes_profile(const char *type)
{
    return !strcmp(type, "jpeg") || !strcmp(type, "png") || !strcmp(type, "tiff") || !strcmp(type, "webp");
}

/* pb holds sRGB working pixels. The file gets the profile of profile_from when that file has
 * an RGB profile (the pixels are converted to it), otherwise sRGB; see output_profile(). */
gboolean save_pixbuf_opts(GdkPixbuf *pb, const char *path, const char *type, const SaveOpts *o,
                          const char *profile_from, GError **err)
{
    SaveOpts cur;
    if (!o) {
        save_opts_current(&cur);
        o = &cur;
    }
    if (!type)
        type = save_type_for_path(path);
    if (!type || !format_writable(type)) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Unsupported output format: %s", path);
        return FALSE;
    }

    char *base = g_path_get_basename(path);
    gboolean valid = file_name_valid(base);
    g_free(base);
    if (!valid) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "A file name cannot contain  \\ / : * ? \" < > |");
        return FALSE;
    }

    GdkPixbuf *src = g_object_ref(pb);
    if (!strcmp(type, "jpeg") && (gdk_pixbuf_get_has_alpha(pb) || gdk_pixbuf_get_bits_per_sample(pb) != 8)) {
        int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
        GdkPixbuf *flat = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
        gdk_pixbuf_fill(flat, 0xffffffff);
        gdk_pixbuf_composite(pb, flat, 0, 0, w, h, 0, 0, 1, 1, GDK_INTERP_NEAREST, 255);
        g_object_unref(src);
        src = flat;
    }

    /* read before anything is written: profile_from may be the file being replaced */
    gsize icc_len = 0;
    gboolean convert = FALSE;
    guchar *icc = takes_profile(type) ? output_profile(profile_from, o->out_space, &icc_len, &convert) : NULL;
    if (icc && convert) {
        GdkPixbuf *c = src == pb ? gdk_pixbuf_copy(src) : g_object_ref(src);
        if (srgb_to_icc8(icc, icc_len, c)) {
            g_object_unref(src);
            src = c;
        } else {   /* cannot convert after all: plain sRGB */
            g_object_unref(c);
            g_free(icc);
            icc = output_profile(NULL, OUT_SRGB, &icc_len, &convert);
        }
    }
    char *icc64 = icc && strcmp(type, "jpeg") ? g_base64_encode(icc, icc_len) : NULL;

    char *tmp = g_strconcat(path, ".avtmp", NULL);
    char v[16];
    char *keys[6] = {NULL}, *vals[6] = {NULL};
    int n = 0;
#define OPT(k, val) (keys[n] = (char *)(k), vals[n] = (char *)(val), n++)
    gboolean ok;
    if (!strcmp(type, "jpeg")) {
        ok = jpeg_write(src, tmp, o, icc, icc_len, err);
        if (ok)
            meta_set_software(tmp);   /* replaced by the source EXIF, also tagged, when that is copied */
    } else {
        if (!strcmp(type, "png")) {
            g_snprintf(v, sizeof v, "%d", CLAMP(o->png_level, 0, 9));
            OPT("compression", v);
            OPT("tEXt::Software", APP_SOFTWARE);
        } else if (!strcmp(type, "tiff")) {
            OPT("compression", tiff_comps[CLAMP(o->tiff_comp, 0, (int)G_N_ELEMENTS(tiff_comps) - 1)].code);
        } else if (!strcmp(type, "webp")) {
            g_snprintf(v, sizeof v, "%d", CLAMP(o->webp_quality, 1, 100));
            OPT("quality", v);
            OPT("preset", webp_presets[CLAMP(o->webp_preset, 0, (int)G_N_ELEMENTS(webp_presets) - 1)]);
        }
        if (icc64 && strcmp(type, "webp"))
            OPT("icc-profile", icc64);
        ok = gdk_pixbuf_savev(src, tmp, type, keys, vals, err);
        if (ok && icc && !strcmp(type, "webp"))
            ok = webp_add_icc(tmp, icc, icc_len, gdk_pixbuf_get_width(src), gdk_pixbuf_get_height(src),
                              gdk_pixbuf_get_has_alpha(src), err);
    }
#undef OPT
    if (ok && !file_replace(tmp, path)) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Cannot write %s: %s", path,
                    g_strerror(errno));
        ok = FALSE;
    }
    if (!ok)
        g_unlink(tmp);
    g_free(tmp);
    g_free(icc64);
    g_free(icc);
    g_object_unref(src);
    return ok;
}

gboolean save_pixbuf(GdkPixbuf *pb, const char *path, int quality, const char *profile_from, GError **err)
{
    SaveOpts o;
    save_opts_current(&o);
    o.quality = quality;
    return save_pixbuf_opts(pb, path, NULL, &o, profile_from, err);
}

/* ---------- options panel ---------- */

typedef struct {
    GtkWidget *fmt, *stack, *space;
    GtkWidget *quality, *subsampling, *progressive, *png_level, *tiff_comp, *webp_quality, *webp_preset;
    int map[G_N_ELEMENTS(save_formats)];
    int n;
    GCallback on_format;
    gpointer data;
} OptsUI;

static GtkWidget *page_grid(void)
{
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 6);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    return g;
}

static void grid_row(GtkWidget *g, int r, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(g), l, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(g), w, 1, r, 1, 1);
}

static GtkWidget *names_combo(const char **names, int n, int active)
{
    GtkWidget *c = gtk_combo_box_text_new();
    for (int i = 0; i < n; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(c), active);
    return c;
}

/* A slider with its value next to it, for quality. */
static GtkWidget *quality_scale(int value)
{
    GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1);
    gtk_scale_set_digits(GTK_SCALE(s), 0);
    gtk_scale_set_value_pos(GTK_SCALE(s), GTK_POS_RIGHT);
    gtk_range_set_value(GTK_RANGE(s), value);
    gtk_widget_set_size_request(s, 170, -1);
    return s;
}

static void on_fmt(GtkComboBox *c, GtkWidget *panel)
{
    OptsUI *u = g_object_get_data(G_OBJECT(panel), "ui");
    const SaveFormat *f = save_opts_widget_format(panel);
    gtk_stack_set_visible_child_name(GTK_STACK(u->stack), !strcmp(f->type, "ico") ? "bmp" : f->type);
    gboolean prof = cms_available() && (!strcmp(f->type, "jpeg") || !strcmp(f->type, "png") || !strcmp(f->type, "tiff") ||
                                        !strcmp(f->type, "webp"));
    gtk_widget_set_sensitive(u->space, prof);
    if (u->on_format)
        ((void (*)(GtkWidget *, gpointer))u->on_format)(panel, u->data);
}

GtkWidget *save_opts_widget(const char *type, GCallback on_format, gpointer data)
{
    OptsUI *u = g_new0(OptsUI, 1);
    SaveOpts o;
    save_opts_current(&o);

    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
    g_object_set_data_full(G_OBJECT(panel), "ui", u, g_free);
    GtkWidget *top = page_grid();
    u->fmt = gtk_combo_box_text_new();
    int active = 0;
    for (int i = 0; i < n_save_formats; i++)
        if (format_writable(save_formats[i].type)) {
            if (type && !strcmp(type, save_formats[i].type))
                active = u->n;
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->fmt), save_formats[i].label);
            u->map[u->n++] = i;
        }
    grid_row(top, 0, "File type", u->fmt);
    u->space = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->space), "Original (the file's profile, else sRGB)");
    for (int i = OUT_SRGB; i < OUT_COUNT; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->space), out_space_name(i));
    gtk_combo_box_set_active(GTK_COMBO_BOX(u->space), OUT_ORIGINAL);
    gtk_widget_set_tooltip_text(u->space,
        "The color space of the saved file; its profile is embedded and the colors are converted to it. "
        "Original keeps the profile of the source image (sRGB when it has none). "
        "BMP and ICO cannot hold a profile and are always sRGB.");
    grid_row(top, 1, "Color profile", u->space);
    gtk_widget_set_valign(top, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(panel), top, FALSE, FALSE, 0);

    u->stack = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(u->stack), FALSE);

    GtkWidget *g = page_grid();
    u->quality = quality_scale(o.quality);
    grid_row(g, 0, "Quality", u->quality);
    u->subsampling = names_combo(subsampling_names, G_N_ELEMENTS(subsampling_names), o.subsampling);
    gtk_widget_set_tooltip_text(u->subsampling,
        "Color resolution: 4:4:4 keeps full color detail (sharp red text, graphics); "
        "4:2:0 halves it in both directions, which photos rarely show");
    gtk_grid_attach(GTK_GRID(g), gtk_label_new("Chroma subsampling"), 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(g), u->subsampling, 3, 0, 1, 1);
    u->progressive = gtk_check_button_new_with_label("Progressive");
    gtk_widget_set_tooltip_text(u->progressive, "Loads coarse to fine in web browsers");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->progressive), o.progressive);
    gtk_grid_attach(GTK_GRID(g), u->progressive, 0, 1, 2, 1);
    gtk_stack_add_named(GTK_STACK(u->stack), g, "jpeg");

    g = page_grid();
    u->png_level = gtk_spin_button_new_with_range(0, 9, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(u->png_level), o.png_level);
    grid_row(g, 0, "Compression level", u->png_level);
    GtkWidget *l = gtk_label_new("0 = fastest, 9 = smallest file; PNG is always lossless");
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    gtk_grid_attach(GTK_GRID(g), l, 2, 0, 1, 1);
    gtk_stack_add_named(GTK_STACK(u->stack), g, "png");

    g = page_grid();
    const char *tn[G_N_ELEMENTS(tiff_comps)];
    for (gsize i = 0; i < G_N_ELEMENTS(tiff_comps); i++)
        tn[i] = tiff_comps[i].name;
    u->tiff_comp = names_combo(tn, G_N_ELEMENTS(tn), o.tiff_comp);
    grid_row(g, 0, "Compression", u->tiff_comp);
    gtk_stack_add_named(GTK_STACK(u->stack), g, "tiff");

    g = page_grid();
    u->webp_quality = quality_scale(o.webp_quality);
    grid_row(g, 0, "Quality", u->webp_quality);
    u->webp_preset = names_combo(webp_presets, G_N_ELEMENTS(webp_presets), o.webp_preset);
    gtk_widget_set_tooltip_text(u->webp_preset, "Tunes the encoder for the kind of image");
    gtk_grid_attach(GTK_GRID(g), gtk_label_new("Content"), 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(g), u->webp_preset, 3, 0, 1, 1);
    gtk_stack_add_named(GTK_STACK(u->stack), g, "webp");

    g = page_grid();
    l = gtk_label_new("No options for this format.");
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(g), l, 0, 0, 1, 1);
    gtk_stack_add_named(GTK_STACK(u->stack), g, "bmp");

    gtk_box_pack_start(GTK_BOX(panel), u->stack, FALSE, FALSE, 0);
    gtk_widget_show_all(panel);
    gtk_combo_box_set_active(GTK_COMBO_BOX(u->fmt), active);
    on_fmt(NULL, panel);
    u->on_format = on_format;
    u->data = data;
    g_signal_connect(u->fmt, "changed", G_CALLBACK(on_fmt), panel);
    return panel;
}

const SaveFormat *save_opts_widget_format(GtkWidget *w)
{
    OptsUI *u = g_object_get_data(G_OBJECT(w), "ui");
    int a = gtk_combo_box_get_active(GTK_COMBO_BOX(u->fmt));
    return &save_formats[u->map[CLAMP(a, 0, u->n - 1)]];
}

void save_opts_widget_set_quality(GtkWidget *w, int quality, const char *note)
{
    OptsUI *u = g_object_get_data(G_OBJECT(w), "ui");
    gtk_range_set_value(GTK_RANGE(u->quality), quality);
    gtk_widget_set_tooltip_text(u->quality, note);
}

void save_opts_widget_get(GtkWidget *w, SaveOpts *o)
{
    OptsUI *u = g_object_get_data(G_OBJECT(w), "ui");
    o->quality = (int)gtk_range_get_value(GTK_RANGE(u->quality));
    o->subsampling = gtk_combo_box_get_active(GTK_COMBO_BOX(u->subsampling));
    o->progressive = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->progressive));
    o->png_level = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->png_level));
    o->tiff_comp = gtk_combo_box_get_active(GTK_COMBO_BOX(u->tiff_comp));
    o->webp_quality = (int)gtk_range_get_value(GTK_RANGE(u->webp_quality));
    o->webp_preset = gtk_combo_box_get_active(GTK_COMBO_BOX(u->webp_preset));
    o->out_space = MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(u->space)));
}
