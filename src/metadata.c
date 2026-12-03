/* metadata.c - EXIF/GPS/XMP/ICC viewing, EXIF editing and lossless JPEG metadata rewriting */
#include "common.h"
#include <libexif/exif-data.h>
#include <libexif/exif-loader.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib/gstdio.h>

#define TAG_LENS_MODEL ((ExifTag)0xa434)

/* ---------- JPEG segments ---------- */

typedef struct { guint8 marker; gsize off, len; } Seg;   /* len includes the FFxx marker */

/* Lists the header segments; *scan is set to the start of the SOS segment. */
static GArray *jpeg_segments(const guchar *d, gsize n, gsize *scan)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return NULL;
    GArray *a = g_array_new(FALSE, FALSE, sizeof(Seg));
    gsize p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF)
            break;
        while (p + 1 < n && d[p + 1] == 0xFF)
            p++;
        guint8 m = d[p + 1];
        if (m == 0xDA || m == 0xD9) {
            *scan = p;
            return a;
        }
        if ((m >= 0xD0 && m <= 0xD7) || m == 0x01) {
            p += 2;
            continue;
        }
        gsize len = (gsize)d[p + 2] << 8 | d[p + 3];
        if (len < 2 || p + 2 + len > n)
            break;
        Seg s = {m, p, len + 2};
        g_array_append_val(a, s);
        p += len + 2;
    }
    g_array_unref(a);
    return NULL;
}

static gboolean seg_is(const guchar *d, const Seg *s, guint8 marker, const char *id, gsize idlen)
{
    return s->marker == marker && s->len >= 4 + idlen && !memcmp(d + s->off + 4, id, idlen);
}

#define IS_EXIF(d, s) seg_is(d, s, 0xE1, "Exif\0\0", 6)
#define IS_XMP(d, s) seg_is(d, s, 0xE1, "http://ns.adobe.com/xap/1.0/", 29)
#define IS_ICC(d, s) seg_is(d, s, 0xE2, "ICC_PROFILE", 12)

/* Rebuilds a JPEG without touching the compressed data: the old EXIF block is
 * replaced by exif (or dropped if NULL); strip also drops XMP, IPTC and comments.
 * ICC profiles and Adobe segments are kept because they change how colors look. */
static GByteArray *jpeg_rebuild(const guchar *d, gsize n, const guchar *exif, gsize exlen, gboolean strip)
{
    gsize scan = 0;
    GArray *segs = jpeg_segments(d, n, &scan);
    if (!segs || exlen + 2 > 0xFFFF) {
        if (segs)
            g_array_unref(segs);
        return NULL;
    }
    GByteArray *o = g_byte_array_sized_new(n + exlen + 16);
    g_byte_array_append(o, d, 2);
    if (exif) {
        guint8 hdr[4] = {0xFF, 0xE1, (exlen + 2) >> 8, (exlen + 2) & 0xFF};
        g_byte_array_append(o, hdr, 4);
        g_byte_array_append(o, exif, exlen);
    }
    for (guint i = 0; i < segs->len; i++) {
        Seg *s = &g_array_index(segs, Seg, i);
        if (IS_EXIF(d, s))
            continue;
        if (strip && (s->marker == 0xE1 || s->marker == 0xED || s->marker == 0xFE))
            continue;
        g_byte_array_append(o, d + s->off, s->len);
    }
    g_byte_array_append(o, d + scan, n - scan);
    g_array_unref(segs);
    return o;
}

static gboolean write_atomic(const char *path, const guint8 *data, gsize len, GError **err)
{
    /* a file that is being read (a thumbnail, the virus scanner) cannot be replaced: try again */
    for (int i = 0; i < 20; i++) {
        if (g_file_set_contents(path, (const char *)data, len, NULL))
            return TRUE;
        g_usleep(50000);
    }
    return g_file_set_contents(path, (const char *)data, len, err);
}

/* ---------- EXIF helpers ---------- */

/* exif_data_new_from_file() opens only names in the system code page: this one takes any. */
ExifData *exif_from_file(const char *path)
{
    FILE *f = g_fopen(path, "rb");
    if (!f)
        return NULL;
    ExifLoader *l = exif_loader_new();
    guchar buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && exif_loader_write(l, buf, n))
        ;
    fclose(f);
    ExifData *ed = exif_loader_get_data(l);
    exif_loader_unref(l);
    return ed;
}

static char *entry_value(ExifEntry *e)
{
    char buf[1024];
    exif_entry_get_value(e, buf, sizeof buf);
    return g_strstrip(g_strdup(buf));
}

static const char *entry_title(ExifEntry *e)
{
    const char *t = exif_tag_get_title_in_ifd(e->tag, exif_content_get_ifd(e->parent));
    return t ? t : "Unknown tag";
}

static gboolean gps_coord(ExifData *ed, ExifTag tag, ExifTag reftag, double *out)
{
    ExifEntry *e = exif_content_get_entry(ed->ifd[EXIF_IFD_GPS], tag);
    ExifEntry *r = exif_content_get_entry(ed->ifd[EXIF_IFD_GPS], reftag);
    if (!e || e->format != EXIF_FORMAT_RATIONAL || e->components < 3)
        return FALSE;
    ExifByteOrder bo = exif_data_get_byte_order(ed);
    double v[3];
    for (int i = 0; i < 3; i++) {
        ExifRational q = exif_get_rational(e->data + 8 * i, bo);
        v[i] = q.denominator ? (double)q.numerator / q.denominator : 0;
    }
    *out = v[0] + v[1] / 60.0 + v[2] / 3600.0;
    if (r && r->data && (r->data[0] == 'S' || r->data[0] == 'W'))
        *out = -*out;
    return TRUE;
}

static gboolean gps_position(ExifData *ed, double *lat, double *lon)
{
    return gps_coord(ed, EXIF_TAG_GPS_LATITUDE, EXIF_TAG_GPS_LATITUDE_REF, lat) &&
           gps_coord(ed, EXIF_TAG_GPS_LONGITUDE, EXIF_TAG_GPS_LONGITUDE_REF, lon);
}

static const ExifTag summary_tags[] = {
    EXIF_TAG_MAKE, EXIF_TAG_MODEL, TAG_LENS_MODEL, EXIF_TAG_DATE_TIME_ORIGINAL, EXIF_TAG_EXPOSURE_TIME,
    EXIF_TAG_FNUMBER, EXIF_TAG_ISO_SPEED_RATINGS, EXIF_TAG_FOCAL_LENGTH, EXIF_TAG_EXPOSURE_BIAS_VALUE,
    EXIF_TAG_FLASH,
};

char *exif_summary(const char *path)
{
    ExifData *ed = exif_from_file(path);
    if (!ed)
        return NULL;
    GString *s = g_string_new(NULL);
    for (gsize i = 0; i < G_N_ELEMENTS(summary_tags); i++) {
        ExifEntry *e = exif_data_get_entry(ed, summary_tags[i]);
        if (!e || exif_content_get_ifd(e->parent) == EXIF_IFD_GPS)
            continue;
        char *v = entry_value(e);
        if (*v)
            g_string_append_printf(s, "%s%s: %s", s->len ? "\n" : "", entry_title(e), v);
        g_free(v);
    }
    double lat, lon;
    if (gps_position(ed, &lat, &lon))
        g_string_append_printf(s, "%sGPS: %.6f, %.6f", s->len ? "\n" : "", lat, lon);
    exif_data_unref(ed);
    return g_string_free(s, s->len == 0);
}

static void set_ascii(ExifData *ed, ExifIfd ifd, ExifTag tag, const char *val)
{
    ExifEntry *e = exif_content_get_entry(ed->ifd[ifd], tag);
    if (!val || !*val) {
        if (e)
            exif_content_remove_entry(ed->ifd[ifd], e);
        return;
    }
    if (!e) {
        e = exif_entry_new();
        exif_content_add_entry(ed->ifd[ifd], e);
        exif_entry_initialize(e, tag);
        exif_entry_unref(e);
    }
    gsize n = strlen(val) + 1;
    free(e->data);
    e->data = malloc(n);
    memcpy(e->data, val, n);
    e->format = EXIF_FORMAT_ASCII;
    e->components = e->size = n;
}

static void set_user_comment(ExifData *ed, const char *val)
{
    ExifEntry *e = exif_content_get_entry(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_USER_COMMENT);
    if (!val || !*val) {
        if (e)
            exif_content_remove_entry(ed->ifd[EXIF_IFD_EXIF], e);
        return;
    }
    if (!e) {
        e = exif_entry_new();
        exif_content_add_entry(ed->ifd[EXIF_IFD_EXIF], e);
        exif_entry_initialize(e, EXIF_TAG_USER_COMMENT);
        exif_entry_unref(e);
    }
    gsize n = strlen(val);
    free(e->data);
    e->data = malloc(8 + n);
    memcpy(e->data, "ASCII\0\0\0", 8);
    memcpy(e->data + 8, val, n);
    e->format = EXIF_FORMAT_UNDEFINED;
    e->components = e->size = 8 + n;
}

static void set_short_or_long(ExifEntry *e, ExifByteOrder bo, guint v)
{
    if (!e || !e->data)
        return;
    if (e->format == EXIF_FORMAT_LONG)
        exif_set_long(e->data, bo, v);
    else if (e->format == EXIF_FORMAT_SHORT)
        exif_set_short(e->data, bo, v);
}

/* Serializes ed and writes it into the JPEG at path, replacing its EXIF block. */
static gboolean write_exif(ExifData *ed, const char *path, GError **err)
{
    unsigned char *buf = NULL;
    unsigned int sz = 0;
    exif_data_save_data(ed, &buf, &sz);
    if (!buf || sz + 2 > 0xFFFF) {
        /* too big for one APP1 segment: drop the embedded thumbnail and retry */
        free(buf);
        buf = NULL;
        free(ed->data);
        ed->data = NULL;
        ed->size = 0;
        exif_data_save_data(ed, &buf, &sz);
    }
    gchar *data;
    gsize len;
    gboolean ok = FALSE;
    if (buf && g_file_get_contents(path, &data, &len, err)) {
        GByteArray *o = jpeg_rebuild((guchar *)data, len, buf, sz, FALSE);
        if (o) {
            ok = write_atomic(path, o->data, o->len, err);
            g_byte_array_unref(o);
        } else {
            g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Not a valid JPEG file or EXIF block too large.");
        }
        g_free(data);
    }
    free(buf);
    return ok;
}

gboolean meta_copy_exif(const char *src, const char *dst, int width, int height)
{
    ExifData *ed = exif_from_file(src);
    if (!ed)
        return FALSE;
    ExifByteOrder bo = exif_data_get_byte_order(ed);
    /* pixels were already rotated on load, so the stored orientation must be reset */
    set_short_or_long(exif_data_get_entry(ed, EXIF_TAG_ORIENTATION), bo, 1);
    set_short_or_long(exif_content_get_entry(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_PIXEL_X_DIMENSION), bo, width);
    set_short_or_long(exif_content_get_entry(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_PIXEL_Y_DIMENSION), bo, height);
    set_ascii(ed, EXIF_IFD_0, EXIF_TAG_SOFTWARE, APP_SOFTWARE);
    free(ed->data);   /* the embedded thumbnail no longer matches the image */
    ed->data = NULL;
    ed->size = 0;
    gboolean ok = write_exif(ed, dst, NULL);
    exif_data_unref(ed);
    return ok;
}

/* Records AndView as the processing software in a JPEG, creating a minimal EXIF block
 * when the file has none. */
gboolean meta_set_software(const char *path)
{
    ExifData *ed = exif_from_file(path);
    if (!ed) {
        ed = exif_data_new();
        if (!ed)
            return FALSE;
        exif_data_set_byte_order(ed, EXIF_BYTE_ORDER_INTEL);
    }
    set_ascii(ed, EXIF_IFD_0, EXIF_TAG_SOFTWARE, APP_SOFTWARE);
    gboolean ok = write_exif(ed, path, NULL);
    exif_data_unref(ed);
    return ok;
}

gboolean meta_strip(const char *path, GError **err)
{
    gchar *data;
    gsize len;
    if (!g_file_get_contents(path, &data, &len, err))
        return FALSE;
    GByteArray *o = jpeg_rebuild((guchar *)data, len, NULL, 0, TRUE);
    gboolean ok = FALSE;
    if (o) {
        ok = write_atomic(path, o->data, o->len, err);
        g_byte_array_unref(o);
    } else {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                    "Lossless metadata removal is only supported for JPEG files.");
    }
    g_free(data);
    return ok;
}

/* ---------- metadata window ---------- */

typedef struct {
    GtkWidget *win;
    char *path;
    GtkListStore *exif;
    GtkTreeModel *filter;
    GtkWidget *search;
    double lat, lon;
    gboolean has_gps;
} Meta;

static void add_row(GtkListStore *s, const char *a, const char *b)
{
    gtk_list_store_insert_with_values(s, NULL, -1, 0, a, 1, b ? b : "", -1);
}

static void add_rowf(GtkListStore *s, const char *a, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static void add_rowf(GtkListStore *s, const char *a, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *v = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    add_row(s, a, v);
    g_free(v);
}

static GtkWidget *kv_view(GtkTreeModel *m, int ncols, const char **titles)
{
    GtkWidget *tv = gtk_tree_view_new_with_model(m);
    for (int i = 0; i < ncols; i++) {
        GtkCellRenderer *r = gtk_cell_renderer_text_new();
        if (i == ncols - 1)
            g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(titles[i], r, "text", i, NULL);
        gtk_tree_view_column_set_resizable(c, TRUE);
        gtk_tree_view_column_set_sort_column_id(c, i);
        if (i == ncols - 1)
            gtk_tree_view_column_set_expand(c, TRUE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tv), c);
    }
    gtk_tree_view_set_tooltip_column(GTK_TREE_VIEW(tv), ncols - 1);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(sw), tv);
    gtk_widget_set_vexpand(sw, TRUE);
    return sw;
}

static void file_rows(Meta *m, GtkListStore *s)
{
    char *base = g_filename_display_basename(m->path), *dir = g_path_get_dirname(m->path);
    char *ddir = g_filename_display_name(dir);
    add_row(s, "File name", base);
    add_row(s, "Folder", ddir);
    g_free(base);
    g_free(dir);
    g_free(ddir);

    GFile *f = g_file_new_for_path(m->path);
    GFileInfo *fi = g_file_query_info(f, "standard::*,time::*,unix::mode,owner::user", 0, NULL, NULL);
    if (fi) {
        goffset size = g_file_info_get_size(fi);
        char *fs = g_format_size(size);
        add_rowf(s, "File size", "%s (%" G_GINT64_FORMAT " bytes)", fs, (gint64)size);
        g_free(fs);
        const char *ct = g_file_info_get_content_type(fi);
        char *mime = ct ? g_content_type_get_mime_type(ct) : NULL;   /* ct is an extension on Windows */
        if (mime)
            add_row(s, "MIME type", mime);
        g_free(mime);
        const char *times[][2] = {{"time::modified", "Modified"}, {"time::access", "Accessed"},
                                  {"time::created", "Created"}};
        for (gsize i = 0; i < G_N_ELEMENTS(times); i++)
            if (g_file_info_has_attribute(fi, times[i][0])) {
                GDateTime *dt = g_date_time_new_from_unix_local(
                    (gint64)g_file_info_get_attribute_uint64(fi, times[i][0]));
                char *t = g_date_time_format(dt, "%Y-%m-%d %H:%M:%S");
                add_row(s, times[i][1], t);
                g_free(t);
                g_date_time_unref(dt);
            }
        if (g_file_info_has_attribute(fi, "owner::user"))
            add_row(s, "Owner", g_file_info_get_attribute_string(fi, "owner::user"));
        if (g_file_info_has_attribute(fi, "unix::mode"))
            add_rowf(s, "Permissions", "%o", g_file_info_get_attribute_uint32(fi, "unix::mode") & 0777);
        g_object_unref(fi);
    }
    g_object_unref(f);

    int w = 0, h = 0;
    GdkPixbufFormat *fmt = gdk_pixbuf_get_file_info(m->path, &w, &h);
    if (fmt) {
        char *desc = gdk_pixbuf_format_get_description(fmt), *name = gdk_pixbuf_format_get_name(fmt);
        add_rowf(s, "Format", "%s (%s)", desc, name);
        g_free(desc);
        g_free(name);
    }
    if (w > 0) {
        int g = w, r = h;
        while (r) {
            int t = g % r;
            g = r;
            r = t;
        }
        add_rowf(s, "Dimensions", "%d × %d px", w, h);
        add_rowf(s, "Megapixels", "%.2f MP", w * (double)h / 1e6);
        add_rowf(s, "Aspect ratio", "%d:%d (%.3f)", w / g, h / g, (double)w / h);
    }

    /* options the loader attached: PNG text chunks, DPI, ICC, orientation... */
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(m->path, NULL);
    if (pb) {
        add_rowf(s, "Channels", "%d%s, %d bits per sample", gdk_pixbuf_get_n_channels(pb),
                 gdk_pixbuf_get_has_alpha(pb) ? " (with alpha)" : "", gdk_pixbuf_get_bits_per_sample(pb));
        GHashTable *opts = gdk_pixbuf_get_options(pb);
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, opts);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            if (!strcmp(k, "icc-profile"))
                add_rowf(s, "ICC profile", "embedded (%zu bytes)", strlen(v) * 3 / 4);
            else if (g_str_has_prefix(k, "tEXt::"))
                add_row(s, (const char *)k + 6, v);
            else if (!strcmp(k, "orientation"))
                add_rowf(s, "EXIF orientation", "%s (corrected when displayed)", (const char *)v);
            else if (!strcmp(k, "x-dpi") || !strcmp(k, "y-dpi"))
                add_rowf(s, !strcmp(k, "x-dpi") ? "Horizontal DPI" : "Vertical DPI", "%s", (const char *)v);
            else
                add_row(s, k, v);
        }
        g_hash_table_unref(opts);
        g_object_unref(pb);
    }

    /* JPEG-only segments */
    gchar *data;
    gsize len, scan;
    if (g_file_get_contents(m->path, &data, &len, NULL)) {
        GArray *segs = jpeg_segments((guchar *)data, len, &scan);
        if (segs) {
            gsize icc = 0, iptc = 0;
            for (guint i = 0; i < segs->len; i++) {
                Seg *sg = &g_array_index(segs, Seg, i);
                if (IS_ICC((guchar *)data, sg))
                    icc += sg->len;
                else if (sg->marker == 0xED)
                    iptc += sg->len;
                else if (sg->marker == 0xFE) {
                    char *c = g_strndup(data + sg->off + 4, sg->len - 4);
                    add_row(s, "JPEG comment", g_utf8_validate(c, -1, NULL) ? c : "(binary)");
                    g_free(c);
                } else if (sg->marker == 0xC0 || sg->marker == 0xC2) {
                    add_row(s, "JPEG encoding", sg->marker == 0xC2 ? "Progressive" : "Baseline");
                    if (sg->len >= 12) {
                        int nc = (guchar)data[sg->off + 9];
                        add_rowf(s, "JPEG components", "%d", nc);
                        if (nc == 3 && sg->len >= 19) {
                            int h0 = (guchar)data[sg->off + 11] >> 4, v0 = (guchar)data[sg->off + 11] & 15;
                            add_row(s, "Chroma subsampling", h0 == 2 && v0 == 2 ? "4:2:0" : h0 == 2 ? "4:2:2" : "4:4:4");
                        }
                    }
                }
            }
            if (icc)
                add_rowf(s, "ICC profile (JPEG)", "embedded (%zu bytes)", icc);
            if (iptc)
                add_rowf(s, "IPTC / Photoshop", "present (%zu bytes)", iptc);
            g_array_unref(segs);
        }
        g_free(data);
    }
}

static void exif_entry_cb(ExifEntry *e, void *data)
{
    static const char *sections[EXIF_IFD_COUNT] = {"Image", "Thumbnail", "Photo", "GPS", "Interop"};
    Meta *m = data;
    char *v = entry_value(e);
    ExifIfd ifd = exif_content_get_ifd(e->parent);
    gtk_list_store_insert_with_values(m->exif, NULL, -1, 0, ifd < EXIF_IFD_COUNT ? sections[ifd] : "?",
                                      1, entry_title(e), 2, v, -1);
    g_free(v);
}

static void exif_content_cb(ExifContent *c, void *data)
{
    exif_content_foreach_entry(c, exif_entry_cb, data);
}

static gboolean exif_visible(GtkTreeModel *model, GtkTreeIter *it, gpointer data)
{
    Meta *m = data;
    const char *q = gtk_entry_get_text(GTK_ENTRY(m->search));
    if (!*q)
        return TRUE;
    char *tag, *val;
    gtk_tree_model_get(model, it, 1, &tag, 2, &val, -1);
    char *lq = g_utf8_casefold(q, -1), *lt = g_utf8_casefold(tag ? tag : "", -1),
         *lv = g_utf8_casefold(val ? val : "", -1);
    gboolean r = strstr(lt, lq) || strstr(lv, lq);
    g_free(lq);
    g_free(lt);
    g_free(lv);
    g_free(tag);
    g_free(val);
    return r;
}

static void on_search(GtkEntry *e, Meta *m)
{
    gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(m->filter));
}

static void on_open_map(GtkButton *b, Meta *m)
{
    char *uri = g_strdup_printf("https://www.openstreetmap.org/?mlat=%.6f&mlon=%.6f#map=16/%.6f/%.6f",
                                m->lat, m->lon, m->lat, m->lon);
    open_with_system(uri);
    g_free(uri);
}

static GtkWidget *gps_page(Meta *m, ExifData *ed)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    if (!ed || !gps_position(ed, &m->lat, &m->lon)) {
        gtk_box_pack_start(GTK_BOX(box), gtk_label_new("This image has no GPS position."), FALSE, FALSE, 0);
        return box;
    }
    m->has_gps = TRUE;
    GtkListStore *s = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    add_rowf(s, "Latitude", "%.6f° %s", fabs(m->lat), m->lat >= 0 ? "N" : "S");
    add_rowf(s, "Longitude", "%.6f° %s", fabs(m->lon), m->lon >= 0 ? "E" : "W");
    add_rowf(s, "Decimal", "%.6f, %.6f", m->lat, m->lon);
    ExifEntry *alt = exif_content_get_entry(ed->ifd[EXIF_IFD_GPS], EXIF_TAG_GPS_ALTITUDE);
    if (alt && alt->format == EXIF_FORMAT_RATIONAL) {
        ExifRational q = exif_get_rational(alt->data, exif_data_get_byte_order(ed));
        ExifEntry *ref = exif_content_get_entry(ed->ifd[EXIF_IFD_GPS], EXIF_TAG_GPS_ALTITUDE_REF);
        double a = q.denominator ? (double)q.numerator / q.denominator : 0;
        if (ref && ref->data && ref->data[0] == 1)
            a = -a;
        add_rowf(s, "Altitude", "%.1f m", a);
    }
    for (ExifTag t = EXIF_TAG_GPS_TIME_STAMP; t <= EXIF_TAG_GPS_DATE_STAMP; t++) {
        ExifEntry *e = exif_content_get_entry(ed->ifd[EXIF_IFD_GPS], t);
        if (e && (t == EXIF_TAG_GPS_TIME_STAMP || t == EXIF_TAG_GPS_DATE_STAMP ||
                  t == EXIF_TAG_GPS_IMG_DIRECTION || t == EXIF_TAG_GPS_SPEED)) {
            char *v = entry_value(e);
            add_row(s, entry_title(e), v);
            g_free(v);
        }
    }
    const char *titles[] = {"Property", "Value"};
    gtk_box_pack_start(GTK_BOX(box), kv_view(GTK_TREE_MODEL(s), 2, titles), TRUE, TRUE, 0);
    g_object_unref(s);
    GtkWidget *btn = gtk_button_new_with_label("Open in OpenStreetMap");
    gtk_widget_set_halign(btn, GTK_ALIGN_START);
    g_signal_connect(btn, "clicked", G_CALLBACK(on_open_map), m);
    gtk_box_pack_start(GTK_BOX(box), btn, FALSE, FALSE, 0);
    return box;
}

static GtkWidget *xmp_page(Meta *m)
{
    GString *s = g_string_new(NULL);
    gchar *data;
    gsize len, scan;
    if (g_file_get_contents(m->path, &data, &len, NULL)) {
        GArray *segs = jpeg_segments((guchar *)data, len, &scan);
        if (segs) {
            for (guint i = 0; i < segs->len; i++) {
                Seg *sg = &g_array_index(segs, Seg, i);
                if (IS_XMP((guchar *)data, sg))
                    g_string_append_len(s, data + sg->off + 4 + 29, sg->len - 4 - 29);
            }
            g_array_unref(segs);
        } else {
            /* PNG, TIFF, WebP...: look for an XMP packet anywhere in the file */
            const char *a = g_strstr_len(data, len, "<x:xmpmeta");
            const char *b = a ? g_strstr_len(a, len - (a - data), "</x:xmpmeta>") : NULL;
            if (a && b)
                g_string_append_len(s, a, b - a + 12);
        }
        g_free(data);
    }
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *tv = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
    gboolean valid = s->len && g_utf8_validate(s->str, s->len, NULL);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)),
                             valid ? s->str : "This image has no XMP metadata.", -1);
    gtk_container_add(GTK_CONTAINER(sw), tv);
    g_string_free(s, TRUE);
    return sw;
}

static char *get_ascii(ExifData *ed, ExifIfd ifd, ExifTag tag)
{
    ExifEntry *e = ed ? exif_content_get_entry(ed->ifd[ifd], tag) : NULL;
    return e ? entry_value(e) : g_strdup("");
}

static void meta_edit(Meta *m);
static void meta_reopen(Meta *m);

static void on_response(GtkDialog *d, int resp, Meta *m)
{
    if (resp == 1) {
        meta_edit(m);
    } else if (resp == 2) {
        if (confirm(GTK_WINDOW(d), "Remove EXIF, GPS, XMP, IPTC and comments from this file?\n\n"
                                   "The image data is not recompressed. The orientation flag is removed too, "
                                   "so a photo shot in portrait may then display rotated.")) {
            GError *e = NULL;
            if (meta_strip(m->path, &e))
                meta_reopen(m);
            else {
                msg(GTK_WINDOW(d), GTK_MESSAGE_ERROR, "%s", e->message);
                g_error_free(e);
            }
        }
    } else if (resp == 3) {
        GString *s = g_string_new(NULL);
        GtkTreeIter it;
        gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(m->exif), &it);
        for (; ok; ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(m->exif), &it)) {
            char *a, *b, *c;
            gtk_tree_model_get(GTK_TREE_MODEL(m->exif), &it, 0, &a, 1, &b, 2, &c, -1);
            g_string_append_printf(s, "[%s] %s: %s\n", a, b, c);
            g_free(a);
            g_free(b);
            g_free(c);
        }
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), s->str, -1);
        g_string_free(s, TRUE);
    } else {
        gtk_widget_destroy(GTK_WIDGET(d));
    }
}

static void on_destroy(GtkWidget *w, Meta *m)
{
    g_object_unref(m->exif);
    g_object_unref(m->filter);
    g_free(m->path);
    g_free(m);
}

void metadata_window(GtkWindow *parent, const char *path)
{
    Meta *m = g_new0(Meta, 1);
    m->path = g_strdup(path);
    char *base = g_filename_display_basename(path);
    char *title = g_strdup_printf("Metadata – %s", base);
    m->win = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                                         "_Edit EXIF…", 1, "_Remove Metadata…", 2, "Copy _All", 3,
                                         "_Close", GTK_RESPONSE_CLOSE, NULL);
    g_free(title);
    g_free(base);
    gtk_window_set_default_size(GTK_WINDOW(m->win), 760, 620);

    GtkWidget *nb = gtk_notebook_new();
    const char *t2[] = {"Property", "Value"};
    GtkListStore *fs = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    file_rows(m, fs);
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), kv_view(GTK_TREE_MODEL(fs), 2, t2), gtk_label_new("File"));
    g_object_unref(fs);

    ExifData *ed = exif_from_file(path);
    m->exif = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    if (ed)
        exif_data_foreach_content(ed, exif_content_cb, m);
    m->filter = gtk_tree_model_filter_new(GTK_TREE_MODEL(m->exif), NULL);
    m->search = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->search), "Filter tags or values…");
    gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(m->filter), exif_visible, m, NULL);
    g_signal_connect(m->search, "search-changed", G_CALLBACK(on_search), m);
    GtkWidget *ebox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(ebox), 6);
    gtk_box_pack_start(GTK_BOX(ebox), m->search, FALSE, FALSE, 0);
    const char *t3[] = {"Section", "Tag", "Value"};
    if (ed)
        gtk_box_pack_start(GTK_BOX(ebox), kv_view(m->filter, 3, t3), TRUE, TRUE, 0);
    else
        gtk_box_pack_start(GTK_BOX(ebox), gtk_label_new("This image has no EXIF data."), TRUE, TRUE, 0);
    char *etitle = g_strdup_printf("EXIF (%d)", gtk_tree_model_iter_n_children(GTK_TREE_MODEL(m->exif), NULL));
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), ebox, gtk_label_new(etitle));
    g_free(etitle);

    gtk_notebook_append_page(GTK_NOTEBOOK(nb), gps_page(m, ed), gtk_label_new(m->has_gps ? "GPS ●" : "GPS"));
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), xmp_page(m), gtk_label_new("XMP"));
    if (ed)
        exif_data_unref(ed);

    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(m->win))), nb, TRUE, TRUE, 0);
    g_signal_connect(m->win, "response", G_CALLBACK(on_response), m);
    g_signal_connect(m->win, "destroy", G_CALLBACK(on_destroy), m);
    gtk_widget_show_all(m->win);
}

static void meta_reopen(Meta *m)
{
    GtkWindow *parent = gtk_window_get_transient_for(GTK_WINDOW(m->win));
    char *path = g_strdup(m->path);
    gtk_widget_destroy(m->win);
    metadata_window(parent, path);
    g_free(path);
}

static void meta_edit(Meta *m)
{
    gchar *head;
    gsize hl;
    gboolean jpeg = FALSE;
    if (g_file_get_contents(m->path, &head, &hl, NULL)) {
        jpeg = hl > 2 && (guchar)head[0] == 0xFF && (guchar)head[1] == 0xD8;
        g_free(head);
    }
    if (!jpeg) {
        msg(GTK_WINDOW(m->win), GTK_MESSAGE_INFO, "EXIF editing is supported for JPEG files.");
        return;
    }
    ExifData *ed = exif_from_file(m->path);
    if (!ed) {
        ed = exif_data_new();
        exif_data_set_byte_order(ed, EXIF_BYTE_ORDER_INTEL);
        exif_data_fix(ed);
    }
    struct { const char *label; ExifIfd ifd; ExifTag tag; GtkWidget *e; } f[] = {
        {"Title / description", EXIF_IFD_0, EXIF_TAG_IMAGE_DESCRIPTION, NULL},
        {"Artist", EXIF_IFD_0, EXIF_TAG_ARTIST, NULL},
        {"Copyright", EXIF_IFD_0, EXIF_TAG_COPYRIGHT, NULL},
        {"Date taken (YYYY:MM:DD HH:MM:SS)", EXIF_IFD_EXIF, EXIF_TAG_DATE_TIME_ORIGINAL, NULL},
        {"Camera make", EXIF_IFD_0, EXIF_TAG_MAKE, NULL},
        {"Camera model", EXIF_IFD_0, EXIF_TAG_MODEL, NULL},
        {"Software", EXIF_IFD_0, EXIF_TAG_SOFTWARE, NULL},
        {"User comment", EXIF_IFD_EXIF, EXIF_TAG_USER_COMMENT, NULL},
    };
    GtkWidget *d = gtk_dialog_new_with_buttons("Edit EXIF", GTK_WINDOW(m->win), GTK_DIALOG_MODAL,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 6);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);
    for (gsize i = 0; i < G_N_ELEMENTS(f); i++) {
        GtkWidget *l = gtk_label_new(f[i].label);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        f[i].e = gtk_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(f[i].e), 42);
        gtk_entry_set_activates_default(GTK_ENTRY(f[i].e), TRUE);
        char *v = get_ascii(ed, f[i].ifd, f[i].tag);
        gtk_entry_set_text(GTK_ENTRY(f[i].e), v);
        g_free(v);
        gtk_grid_attach(GTK_GRID(g), l, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(g), f[i].e, 1, i, 1, 1);
    }
    GtkWidget *note = gtk_label_new("Changes are written into the file without recompressing the image.");
    gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
    gtk_grid_attach(GTK_GRID(g), note, 0, G_N_ELEMENTS(f), 2, 1);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), g, TRUE, TRUE, 0);
    gtk_widget_show_all(d);

    gboolean saved = FALSE;
    while (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        const char *date = gtk_entry_get_text(GTK_ENTRY(f[3].e));
        if (*date && !g_regex_match_simple("^\\d{4}:\\d\\d:\\d\\d \\d\\d:\\d\\d:\\d\\d$", date, 0, 0)) {
            msg(GTK_WINDOW(d), GTK_MESSAGE_WARNING, "The date must look like 2024:07:15 18:30:00.");
            continue;
        }
        for (gsize i = 0; i < G_N_ELEMENTS(f); i++) {
            const char *v = gtk_entry_get_text(GTK_ENTRY(f[i].e));
            if (f[i].tag == EXIF_TAG_USER_COMMENT)
                set_user_comment(ed, v);
            else
                set_ascii(ed, f[i].ifd, f[i].tag, v);
        }
        GError *e = NULL;
        if (write_exif(ed, m->path, &e)) {
            saved = TRUE;
            break;
        }
        msg(GTK_WINDOW(d), GTK_MESSAGE_ERROR, "Could not write EXIF: %s", e ? e->message : "unknown error");
        g_clear_error(&e);
    }
    gtk_widget_destroy(d);
    exif_data_unref(ed);
    if (saved)
        meta_reopen(m);
}

int meta_orientation(const char *path)
{
    ExifData *ed = exif_from_file(path);
    if (!ed)
        return 1;
    ExifEntry *e = exif_content_get_entry(ed->ifd[EXIF_IFD_0], EXIF_TAG_ORIENTATION);
    int o = e && e->format == EXIF_FORMAT_SHORT ? exif_get_short(e->data, exif_data_get_byte_order(ed)) : 1;
    exif_data_unref(ed);
    return o >= 1 && o <= 8 ? o : 1;
}

/* Creation time of a QuickTime/MP4 video (moov/mvhd, seconds since 1904, UTC): what
 * phones and most cameras record when they start filming. 0 if absent. */
static gint64 video_created(const char *path)
{
    FILE *f = g_fopen(path, "rb");
    if (!f)
        return 0;
    gint64 t = 0, end = G_MAXINT64, pos = 0;
    gboolean in_moov = FALSE;
    guint8 h[16];
    for (int guard = 0; guard < 10000 && pos < end && fseeko(f, pos, SEEK_SET) == 0 && fread(h, 1, 8, f) == 8; guard++) {
        guint64 size = GUINT32_FROM_BE(*(guint32 *)h), hdr = 8;
        if (size == 1) {
            if (fread(h + 8, 1, 8, f) != 8)
                break;
            size = GUINT64_FROM_BE(*(guint64 *)(h + 8));
            hdr = 16;
        }
        if (size != 0 && size < hdr)
            break;
        if (!memcmp(h + 4, "moov", 4) && !in_moov) {
            in_moov = TRUE;   /* look inside it */
            end = size ? pos + (gint64)size : G_MAXINT64;
            pos += hdr;
            continue;
        }
        if (in_moov && !memcmp(h + 4, "mvhd", 4)) {
            guint8 m[12];
            if (fread(m, 1, 12, f) == 12) {
                guint64 c = m[0] == 1 ? GUINT64_FROM_BE(*(guint64 *)(m + 4)) : GUINT32_FROM_BE(*(guint32 *)(m + 4));
                if (c > 2082844800ULL)
                    t = (gint64)(c - 2082844800ULL);
            }
            break;
        }
        if (size == 0)
            break;
        pos += (gint64)size;
    }
    fclose(f);
    return t;
}

/* When the photo was taken: EXIF DateTimeOriginal, then DateTimeDigitized, then DateTime;
 * for videos the MP4/QuickTime creation time; the file modification time when there is
 * none (*from_exif tells whether the date came from the file's own metadata). */
GDateTime *meta_date_taken(const char *path, gboolean *from_exif)
{
    static const struct { ExifIfd ifd; ExifTag tag; } tags[] = {
        {EXIF_IFD_EXIF, EXIF_TAG_DATE_TIME_ORIGINAL}, {EXIF_IFD_EXIF, EXIF_TAG_DATE_TIME_DIGITIZED},
        {EXIF_IFD_0, EXIF_TAG_DATE_TIME},
    };
    GDateTime *dt = NULL;
    if (is_video_file(path)) {
        gint64 t = video_created(path);
        dt = t ? g_date_time_new_from_unix_local(t) : NULL;
    }
    ExifData *ed = dt || is_video_file(path) ? NULL : exif_from_file(path);
    for (gsize i = 0; ed && !dt && i < G_N_ELEMENTS(tags); i++) {
        ExifEntry *e = exif_content_get_entry(ed->ifd[tags[i].ifd], tags[i].tag);
        int Y, M, D, h, m, sec;
        if (e && e->format == EXIF_FORMAT_ASCII && e->size >= 19 &&
            sscanf((const char *)e->data, "%4d:%2d:%2d %2d:%2d:%2d", &Y, &M, &D, &h, &m, &sec) == 6 && Y > 1800)
            dt = g_date_time_new_local(Y, M, D, h, m, sec);   /* NULL if out of range */
    }
    if (ed)
        exif_data_unref(ed);
    if (from_exif)
        *from_exif = dt != NULL;
    if (!dt) {
        GStatBuf st;
        dt = g_stat(path, &st) == 0 ? g_date_time_new_from_unix_local(st.st_mtime) : g_date_time_new_now_local();
    }
    return dt;
}

/* After a lossless crop: fix the stored pixel size and drop the stale thumbnail,
 * keeping orientation and everything else. */
gboolean meta_update_dims(const char *path, int width, int height)
{
    ExifData *ed = exif_from_file(path);
    if (!ed)
        return FALSE;
    ExifByteOrder bo = exif_data_get_byte_order(ed);
    set_short_or_long(exif_content_get_entry(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_PIXEL_X_DIMENSION), bo, width);
    set_short_or_long(exif_content_get_entry(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_PIXEL_Y_DIMENSION), bo, height);
    set_ascii(ed, EXIF_IFD_0, EXIF_TAG_SOFTWARE, APP_SOFTWARE);
    free(ed->data);
    ed->data = NULL;
    ed->size = 0;
    gboolean ok = write_exif(ed, path, NULL);
    exif_data_unref(ed);
    return ok;
}
